package com.nx.android.data

import android.content.Context
import com.nx.android.domain.ChannelState
import java.io.InputStream

/**
 * The export's one seam (the razor's cut): run a command as the shell user, feed stdin. [AdbChannels]
 * (the App's own wireless-debugging wire) and [ShizukuChannel] (the player's Shizuku server) are the
 * same rights and the same commands — the export's pick ([GameApkExportServiceImpl.sel]) decides
 * which object runs them, and nothing above this line changes.
 */
interface ShellChannel {
    /** The channel's three states: ready / the server off / the permission not given */
    fun state(ctx: Context): ChannelState

    /** Runs a command and gives back what it printed */
    fun exec(ctx: Context, command: String, timeoutMs: Long = 30_000): String

    /** Runs a command, feeding [input] to its stdin; [onSent] reports how much has gone */
    fun exec(ctx: Context, command: String, input: InputStream?,
             onSent: (Long) -> Unit = {}, timeoutMs: Long = 30_000): String
}
