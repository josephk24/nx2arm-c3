package com.nx.android.data

import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.ParcelFileDescriptor
import android.util.Log
import com.nx.android.domain.ChannelState
import moe.shizuku.server.IShizukuService
import rikka.shizuku.Shizuku
import rikka.shizuku.ShizukuBinderWrapper
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.io.InputStream
import kotlin.concurrent.thread

/**
 * The Shizuku channel: the same job [AdbChannels] does — run a command as the shell user, feed stdin —
 * borrowed from the player's Shizuku server instead of the App's own wireless-debugging wire.
 *
 * The rights are the same (Shizuku runs commands as the shell), so the export's streamed install
 * (`cmd package install -S`) and the data's tar move run on this channel word for word. What the
 * player gets: no pairing of the App's own key — Shizuku's permission is one tap, and the server
 * may already be running for other apps.
 *
 * The binder arrives through the manifest's ShizukuProvider (the manager calls it when its server
 * runs); [Shizuku.pingBinder] is the readiness answer. The permission is the manager's own dialog
 * ([requestPermission]), and its result is read back through a state re-probe (the dialog is a
 * trip away, and the export dialog re-probes on ON_RESUME).
 */
object ShizukuChannel : ShellChannel {
    private const val TAG = "nx2a-shizuku"
    private const val MANAGER = "moe.shizuku.privileged.api"
    private const val REQUEST_CODE = 74   // "export"
    private const val CHUNK = 64 * 1024

    /** The Shizuku manager is installed (it starts the server and shows the permission dialog). */
    fun installed(ctx: Context): Boolean = runCatching {
        ctx.packageManager.getPackageInfo(MANAGER, 0)
        true
    }.getOrDefault(false)

    /** Opens the manager: the server is started (and re-started after a reboot) there. */
    fun openManager(ctx: Context) {
        val i = ctx.packageManager.getLaunchIntentForPackage(MANAGER) ?: return
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        runCatching { ctx.startActivity(i) }
            .onFailure { Log.i(TAG, "the Shizuku manager did not open: ${it.message}") }
    }

    /** The manager's permission dialog; the answer is read back by a state re-probe (ON_RESUME). */
    fun requestPermission() {
        runCatching { Shizuku.requestPermission(REQUEST_CODE) }
            .onFailure { Log.i(TAG, "the permission request did not go out: ${it.message}") }
    }

    /** The channel's state: server off (no binder) / permission not given / ready. */
    override fun state(ctx: Context): ChannelState {
        if (!runCatching { Shizuku.pingBinder() }.getOrDefault(false)) return ChannelState.OFF
        return try {
            if (Shizuku.checkSelfPermission() == PackageManager.PERMISSION_GRANTED) ChannelState.READY
            else ChannelState.UNPAIRED
        } catch (e: Exception) {
            Log.i(TAG, "the permission check failed: ${e.message}")
            ChannelState.OFF
        }
    }

    /** Runs a command and gives back what it printed (same contract as [AdbChannels.exec]). */
    override fun exec(ctx: Context, command: String, timeoutMs: Long): String =
        run(command, null, {}, timeoutMs)

    /**
     * Runs a command, feeding [input] to its stdin, and gives back what it printed. The bytes go
     * down as they are read (the streamed install feeds the APK to `cmd package install -S`, the
     * data goes to a tar), and [onSent] reports how much has gone. stdout and stderr both ride in
     * the answer — adb's exec shares one socket, here two fds pour into one buffer.
     */
    override fun exec(ctx: Context, command: String, input: InputStream?,
             onSent: (Long) -> Unit, timeoutMs: Long): String =
        run(command, input, onSent, timeoutMs)

    /** The service, through the wrapper that asks Shizuku for permission on every transact. */
    private fun service(): IShizukuService {
        val binder = Shizuku.getBinder()
            ?: throw IOException("Shizuku's binder is not here (is the server running?)")
        return IShizukuService.Stub.asInterface(ShizukuBinderWrapper(binder))
    }

    private fun run(command: String, input: InputStream?, onSent: (Long) -> Unit, timeoutMs: Long): String {
        val remote = service().newProcess(arrayOf("sh", "-c", command), null, null)
        // The idle net (the wire's soTimeout here): when no byte has moved for a while the child is
        // killed — its pipes close, the read below gets an EOF, and the caller sees a short answer
        // and draws its own verdict (no "Success" / no DATA_OK). The clock is atomic: the readers,
        // the sender and the watchdog meet it from four threads (a torn long read would kill a
        // healthy transfer).
        val last = java.util.concurrent.atomic.AtomicLong(System.currentTimeMillis())
        val watchdog = thread(isDaemon = true, name = "nx2a-shizuku-watch") {
            try {
                while (true) {
                    Thread.sleep(5_000)
                    if (System.currentTimeMillis() - last.get() > timeoutMs) {
                        Log.i(TAG, "no byte for ${timeoutMs}ms: killing the child")
                        runCatching { remote.destroy() }
                        return@thread
                    }
                }
            } catch (_: InterruptedException) { }
        }
        try {
            val answer = ByteArrayOutputStream()
            val lock = Any()
            // stdin: fed in a thread of its own (the answer's read and the feed go at their own
            // speeds); no input means the command reads no stdin — close the fd so nothing waits on it
            val sender = input?.let { inp ->
                var sent = 0L
                thread(isDaemon = true, name = "nx2a-shizuku-send") {
                    try {
                        ParcelFileDescriptor.AutoCloseOutputStream(remote.outputStream).use { out ->
                            val buf = ByteArray(CHUNK)
                            while (true) {
                                val n = inp.read(buf)
                                if (n < 0) break
                                out.write(buf, 0, n)
                                sent += n
                                last.set(System.currentTimeMillis())
                                onSent(sent)
                            }
                        }
                    } catch (t: Throwable) {
                        Log.i(TAG, "the stdin feed stopped: ${t.message}")   // the child (or reader) is gone
                    }
                }
            } ?: run {
                runCatching { ParcelFileDescriptor.AutoCloseOutputStream(remote.outputStream).use { } }
                null
            }
            // stderr into the same buffer (guarded: two readers pour into it)
            val errors = thread(isDaemon = true, name = "nx2a-shizuku-err") {
                try {
                    ParcelFileDescriptor.AutoCloseInputStream(remote.errorStream).use { inp ->
                        pump(inp, answer, lock, last)
                    }
                } catch (_: Throwable) { }
            }
            // stdout: the answer, read on the calling thread until the child is done
            ParcelFileDescriptor.AutoCloseInputStream(remote.inputStream).use { inp ->
                pump(inp, answer, lock, last)
            }
            sender?.let { it.interrupt(); it.join(10_000) }
            errors.join(10_000)
            return synchronized(lock) { answer.toString("UTF-8") }
        } finally {
            watchdog.interrupt()
            runCatching { remote.destroy() }   // done (or dead): no child left behind on the server
        }
    }

    /** One stream into the shared answer buffer, touching the idle clock on every byte */
    private fun pump(src: InputStream, into: ByteArrayOutputStream, lock: Any,
                     last: java.util.concurrent.atomic.AtomicLong) {
        val buf = ByteArray(CHUNK)
        while (true) {
            val n = src.read(buf)
            if (n < 0) break
            synchronized(lock) { into.write(buf, 0, n) }
            last.set(System.currentTimeMillis())
        }
    }
}
