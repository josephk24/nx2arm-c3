package com.nx.android.data

import android.content.Context
import com.nx.android.domain.ChannelState
import java.io.IOException
import java.io.InputStream

/** nx2arm-c3 (c3shizuku1): the public build has no Shizuku channel (no library, no provider): never there, never offered. The tester build's is in src/withPatch. */
object ShizukuChannel : ShellChannel {
    fun installed(ctx: Context): Boolean = false
    fun openManager(ctx: Context) {}
    fun requestPermission() {}
    override fun state(ctx: Context): ChannelState = ChannelState.OFF
    override fun exec(ctx: Context, command: String, timeoutMs: Long): String = throw IOException("no Shizuku in this build")
    override fun exec(ctx: Context, command: String, input: InputStream?, onSent: (Long) -> Unit, timeoutMs: Long): String =
        throw IOException("no Shizuku in this build")
}
