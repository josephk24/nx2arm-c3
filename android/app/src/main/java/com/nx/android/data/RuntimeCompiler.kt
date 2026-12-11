package com.nx.android.data

import com.nx.android.BuildConfig
import com.nx.android.domain.PortEvents
import com.nx.android.domain.environment.GuestProcessLauncher
import java.io.File
import javax.inject.Inject

/** The outcome of a runtime rebuild: whether it worked, and the reason it did not. */
data class RuntimeUpdateResult(val success: Boolean, val reason: String = "")

/**
 * Executes only rebuild-runtime; a successful process must also report the requested pack. The rebuild
 * uses the profile the pack itself carries (the porter keeps a copy in the pack), with no fingerprint
 * check and no confirmation step — the loading page carries the hint that a misbehaving game is ported
 * again.
 */
class RuntimeCompiler @Inject constructor(private val guestLauncher: GuestProcessLauncher) {
    fun rebuild(pack: String,
                config: String = "",
                log: (String) -> Unit): RuntimeUpdateResult {
        var committed = false
        var reason = ""
        return try {
            val process = guestLauncher.guest(args(pack, config))
            process.inputStream.bufferedReader().useLines { lines ->
                lines.forEach { line ->
                    val event = PortEvents.parse(line)
                    if (event?.kind == "result") {
                        committed = File(event.data).canonicalFile == File(pack).canonicalFile
                    }
                    val message = event?.message?.takeIf { it.isNotBlank() } ?: line
                    log(message)
                    // the porter's own failure line is what the player needs to see: it says why the rebuild stopped
                    if (message.startsWith("[RED] ")) reason = message.removePrefix("[RED] ")
                }
            }
            val code = process.waitFor()
            if (code != 0) log("[RED] Runtime compiler exited with code $code")
            val success = code == 0 && committed
            val why = when {
                success -> ""
                reason.isNotEmpty() -> reason
                code != 0 -> "Runtime compiler exited with code $code"
                else -> "The runtime rebuild did not report this pack"
            }
            RuntimeUpdateResult(success, why)
        } catch (error: Exception) {
            log("[RED] Runtime rebuild failed: ${error.message}")
            RuntimeUpdateResult(false, error.message.orEmpty())
        }
    }

    companion object {
        /** config：构建核心（configs/ 下的文件夹名）；空 = 沿用数据包记录的那一份（porter 自己解析） */
        fun args(pack: String, config: String = ""): List<String> {
            val args = mutableListOf("-m", "porter.phone_cli", "rebuild-runtime", pack, "--progress", "json")
            if (config.isNotBlank()) args += listOf("--config", config.trim())
            return args
        }
    }
}
