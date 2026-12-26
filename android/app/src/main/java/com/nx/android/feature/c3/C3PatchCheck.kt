package com.nx.android.feature.c3

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File
import java.net.HttpURLConnection
import java.net.URL

/**
 * nx2arm-c3 (c3upd1): "Patch available" on the start page. The fork's releases tagged c3p-<version>-NN each carry
 * patch-c3p-<version>-NN.zip (cumulative: the newest holds every earlier one). The releases' Atom feed is a plain
 * page (no API, no rate limit); the newest NN above the one applied (files/c3patch.txt, written by PatchActivity
 * after a patch downloaded from here applied cleanly) is offered with the first lines of its notes.
 * (c3upd3) A patch replaces whole source files, so it is made for one version of the app: only the patches whose tag
 * names this app's own version are offered, and a number applied on another version does not count. The older apps
 * (up to 0.4.1-beta09) look for c3-patch-NN, which knows no version: that tag is never to be used. Such a release is
 * published as a pre-release, or the update check would take it for the newest version.
 */
object C3PatchCheck {
    const val REPO = "https://github.com/josephk24/nx2arm-c3"
    private const val FEED = "$REPO/releases.atom"
    private val VERSION = com.nx.android.BuildConfig.C3_VERSION
    private val TAG = Regex("/releases/tag/(c3p-" + Regex.escape(VERSION) + "-(\\d+))(?!\\d)")

    data class Patch(val n: Int, val tag: String, val date: String, val notes: String) {
        val url get() = "$REPO/releases/download/$tag/patch-$tag.zip"
    }

    fun applied(ctx: Context): Int =
        runCatching { File(ctx.filesDir, "c3patch.txt").readText().trim().split(" ").let { if (it.size == 2 && it[0] == VERSION) it[1].toInt() else 0 } }.getOrDefault(0)

    fun setApplied(ctx: Context, n: Int) = File(ctx.filesDir, "c3patch.txt").writeText("$VERSION $n\n")

    /** Only the fork's own releases: PatchActivity can be opened by another app, with an address of its choice */
    fun ours(url: String): Boolean = url.startsWith("$REPO/releases/download/c3p-") && !url.contains("..")

    /** The newest patch not applied yet, or null (none, no network, the page answered something else) */
    suspend fun newest(ctx: Context): Patch? = withContext(Dispatchers.IO) {
        runCatching {
            val conn = (URL(FEED).openConnection() as HttpURLConnection).apply {
                connectTimeout = 15000; readTimeout = 15000; setRequestProperty("User-Agent", "nx2arm")
            }
            val body = try {
                if (conn.responseCode != 200) return@runCatching null
                conn.inputStream.use { it.readBytes().toString(Charsets.UTF_8) }
            } finally { conn.disconnect() }
            val have = applied(ctx)
            body.split("<entry>").drop(1).mapNotNull { e ->
                val m = TAG.find(e) ?: return@mapNotNull null
                val n = m.groupValues[2].toIntOrNull() ?: return@mapNotNull null
                val date = Regex("""<updated>(\d{4})-(\d{2})-(\d{2})""").find(e)?.let { d -> "${d.groupValues[3]}/${d.groupValues[2]}" } ?: ""
                val html = Regex("""<content[^>]*>([\s\S]*?)</content>""").find(e)?.groupValues?.get(1) ?: ""
                val text = html.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&#39;", "'")
                    .replace(Regex("<[^>]+>"), "\n").replace("&amp;", "&")
                    .lines().map { it.trim() }.filter { it.isNotEmpty() }.take(2).joinToString(" ")
                Patch(n, m.groupValues[1], date, text)
            }.filter { it.n > have }.maxByOrNull { it.n }
        }.getOrNull()
    }
}
