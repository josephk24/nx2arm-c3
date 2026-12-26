package com.nx.android

import android.app.Activity
import android.content.Intent
import android.graphics.Typeface
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.ViewGroup
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.core.content.FileProvider
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import java.util.zip.ZipOutputStream

/**
 * nx2arm-c3: NxBridge inside the app ("C3 Patch" on the home screen, or a zip opened / shared to the app).
 *
 * A patch zip: every entry is written to the same path under the app's data folder (files/tool/..., files/ports/...);
 * an entry named _nxb.txt holds actions, one per line:
 *   delete <path>                 delete one file (e.g. files/runtimes/0100cd3010ae2000/build.json)
 *   deleteprefix <dir> <prefix>   delete the files in <dir> whose names start with <prefix>
 *   copydir <src dir> <dst dir>   copy every file of src into dst (same-size files skipped)
 *   pack <folder name>            the game's data folder under files/ports, for the logs
 *   get <path> / ls <dir>         a file / a folder listing sent along with the next "Invia log"
 * "Invia log": log.txt, log.prev.txt, rebuild.log, env.txt, shot_*.png and pass_*.ppm of the game's folder plus
 * what the patches asked for, in one zip, to the share sheet.
 *
 * The app writes its own files, so a patch can never come out as 0-byte files the way it could through the
 * documents provider while the app was running.
 */
class PatchActivity : Activity() {
    companion object {
        const val EXTRA_ACTION = "com.nx.arm.c3.ACTION"
        const val EXTRA_TEXT = "com.nx.arm.c3.TEXT"
        const val EXTRA_IT = "com.nx.arm.c3.IT"   // nx2arm-c3 (c3upd1): the start page's language (English unless Italian is chosen)
    }
    private val ui = Handler(Looper.getMainLooper())
    private lateinit var status: TextView
    private lateinit var packField: EditText
    private val prefs by lazy { getSharedPreferences("c3patch", MODE_PRIVATE) }
    private val root by lazy { File(applicationInfo.dataDir) }
    private val ital get() = prefs.getBoolean("it", false)
    private fun t(en: String, itText: String) = if (ital) itText else en

    override fun onCreate(b: Bundle?) {
        super.onCreate(b)
        if (intent.hasExtra(EXTRA_IT)) prefs.edit().putBoolean("it", intent.getBooleanExtra(EXTRA_IT, false)).apply()
        val pad = (16 * resources.displayMetrics.density).toInt()
        val col = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(pad, pad, pad, pad) }
        col.addView(TextView(this).apply { text = if (com.nx.android.BuildConfig.WITH_PATCH) "C3 Patch" else "Crysis 3"; textSize = 24f; typeface = Typeface.DEFAULT_BOLD })
        // nx2arm-c3 (c3pub1): the public build shows the log and a way back to the game only; the folder field and the zip picker are the tester build's
        val tester = com.nx.android.BuildConfig.WITH_PATCH
        packField = EditText(this).apply { setText(prefs.getString("pack", "Crysis3Remastered-data")); isSingleLine = true }
        if (tester) {
            col.addView(TextView(this).apply { text = t("Game folder (in files/ports):", "Cartella del gioco (in files/ports):") })
            col.addView(packField)
            col.addView(button(t("Apply patch (choose a zip)", "Applica patch (scegli zip)")) { pickZip() })
        }
        col.addView(button(if (tester) t("Send log to Claude", "Invia log a Claude") else t("Send log", "Invia log")) { bg { sendLogs() } })
        col.addView(button(t("Back to the game", "Torna al gioco")) { startActivity(Intent(this, MainActivity::class.java)); finish() })
        status = TextView(this).apply { typeface = Typeface.MONOSPACE; textSize = 12f; setPadding(0, pad, 0, 0) }
        col.addView(status)
        setContentView(ScrollView(this).apply { addView(col) })
        say(t("Ready. Close the game before applying a patch.", "Pronto. Chiudi il gioco prima di applicare una patch."))
        handle(intent)
    }

    override fun onNewIntent(i: Intent) { super.onNewIntent(i); setIntent(i); handle(i) }

    private fun button(t: String, f: () -> Unit) = Button(this).apply {
        text = t; isAllCaps = false; setOnClickListener { f() }
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
    }

    private fun handle(i: Intent?) {
        i ?: return
        // nx2arm-c3: the start page's buttons (Apply patch / Send log / Ask Claude) open this page with an action
        val act = i.getStringExtra(EXTRA_ACTION)
        if (act != null) {
            i.removeExtra(EXTRA_ACTION)   // not done twice on rotation
            when (act) {
                "pick" -> pickZip()
                "send" -> bg { sendLogs() }
                "url" -> { val a = (i.getStringExtra(EXTRA_TEXT) ?: "").split("|"); if (a.size == 2 && com.nx.android.feature.c3.C3PatchCheck.ours(a[0])) bg { fromUrl(a[0], a[1].toIntOrNull() ?: 0) } }   // (c3upd1) the start page's "Patch available"
            }
            return
        }
        val u: Uri? = when (i.action) {
            Intent.ACTION_VIEW -> i.data
            Intent.ACTION_SEND -> streamOf(i)
            else -> null
        }
        u ?: return
        i.action = Intent.ACTION_MAIN   // not applied twice on rotation
        bg { apply(u) }
    }

    @Suppress("DEPRECATION")
    private fun streamOf(i: Intent): Uri? = i.getParcelableExtra(Intent.EXTRA_STREAM)

    private fun pickZip() {
        startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE); type = "*/*"
            putExtra(Intent.EXTRA_MIME_TYPES, arrayOf("application/zip", "application/x-zip-compressed", "application/octet-stream"))
        }, 2)
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(req: Int, res: Int, data: Intent?) {
        super.onActivityResult(req, res, data)
        val u = data?.data
        if (req == 2 && res == RESULT_OK && u != null) bg { apply(u) }
    }

    // ---------------- patch ----------------
    private fun safe(rel: String): File? =
        if (rel.contains("..") || rel.startsWith("/")) null else File(root, rel)

    // nx2arm-c3 (c3upd1): a patch from the fork's releases: downloaded, applied, its number kept (the start page then stops offering it)
    private fun fromUrl(url: String, n: Int) {
        say(t("Downloading the patch...", "Scarico la patch..."))
        val f = File(cacheDir, "patch-dl.zip")
        try {
            var u = url; var hops = 0
            while (true) {   // GitHub's download answers with a redirect to its storage
                val conn = (java.net.URL(u).openConnection() as java.net.HttpURLConnection).apply { instanceFollowRedirects = true; connectTimeout = 20000; readTimeout = 60000; setRequestProperty("User-Agent", "nx2arm") }
                val c = conn.responseCode
                if (c in 300..399 && hops++ < 5) { val loc = conn.getHeaderField("Location"); conn.disconnect(); if (loc == null) throw java.io.IOException("HTTP $c"); u = loc; continue }
                if (c != 200) { conn.disconnect(); throw java.io.IOException("HTTP $c") }
                conn.inputStream.use { i -> f.outputStream().use { i.copyTo(it) } }
                conn.disconnect(); break
            }
        } catch (e: Exception) { say(t("[!] Download failed: ", "[!] Download non riuscito: ") + e.message); return }
        if (apply(Uri.fromFile(f)) && n > 0) com.nx.android.feature.c3.C3PatchCheck.setApplied(this, n)
    }

    private fun apply(zipUri: Uri): Boolean {
        val tmp = File(cacheDir, "patch.zip")
        try { contentResolver.openInputStream(zipUri)!!.use { i -> tmp.outputStream().use { i.copyTo(it) } } }
        catch (e: Exception) { say(t("[!] Cannot read the zip: ", "[!] Non riesco a leggere lo zip: ") + e.message); return false }
        val rep = StringBuilder("== Patch ==\n")
        try {
            ZipFile(tmp).use { z ->
                z.getEntry("_nxb.txt")?.let { act ->
                    z.getInputStream(act).bufferedReader().readLines().forEach { raw ->
                        val line = raw.trim()
                        if (line.isEmpty() || line.startsWith("#")) return@forEach
                        val p = line.split(Regex("\\s+"))
                        when {
                            p[0] == "delete" && p.size >= 2 -> {
                                val f = safe(p[1])
                                rep.append(if (f == null) t("[!] path refused ", "[!] percorso rifiutato ") else if (!f.exists()) t("(already gone) ", "(già assente) ") else if (f.delete()) t("deleted ", "cancellato ") else t("[!] NOT deleted ", "[!] NON cancellato ")).append(p[1]).append('\n')
                            }
                            p[0] == "deleteprefix" && p.size >= 3 -> {
                                var k = 0
                                safe(p[1])?.listFiles()?.forEach { if (it.isFile && it.name.startsWith(p[2]) && it.delete()) k++ }
                                rep.append(t("deleted $k files ${p[2]}* in ${p[1]}\n", "cancellati $k file ${p[2]}* in ${p[1]}\n"))
                            }
                            p[0] == "copydir" && p.size >= 3 -> {
                                val s = safe(p[1]); val d = safe(p[2]); var k = 0; var same = 0
                                if (s != null && d != null) {
                                    d.mkdirs()
                                    s.listFiles()?.filter { it.isFile }?.forEach { f ->
                                        val t = File(d, f.name)
                                        if (t.isFile && t.length() == f.length()) same++ else { f.copyTo(t, true); k++ }
                                    }
                                }
                                rep.append(t("copied $k files ($same already there) from ${p[1]} to ${p[2]}\n", "copiati $k file ($same già presenti) da ${p[1]} a ${p[2]}\n"))
                            }
                            (p[0] == "getpak" || p[0] == "lspak") && p.size >= 2 -> {   // nx2arm-c3: inside a .pak (a zip): lspak <pak> lists it, getpak <pak> <part> [<part>...] sends the entries whose name has a part
                                val want = LinkedHashSet(prefs.getString("want", "")!!.split("\n").filter { it.isNotEmpty() })
                                want.add(p.joinToString(" ")); prefs.edit().putString("want", want.joinToString("\n")).apply()
                                rep.append(t("to send with the logs: ", "da inviare con i log: ") + p.joinToString(" ") + "\n")
                            }
                            (p[0] == "get" || p[0] == "ls") && p.size >= 2 -> {
                                val want = LinkedHashSet(prefs.getString("want", "")!!.split("\n").filter { it.isNotEmpty() })
                                want.add("${p[0]} ${p[1]}"); prefs.edit().putString("want", want.joinToString("\n")).apply()
                                rep.append(t("to send with the logs: ", "da inviare con i log: ") + "${p[0]} ${p[1]}\n")
                            }
                            p[0] == "pack" && p.size >= 2 -> {
                                prefs.edit().putString("pack", p[1]).apply(); ui.post { packField.setText(p[1]) }
                                rep.append(t("game folder: ", "cartella gioco: ") + p[1] + "\n")
                            }
                            else -> rep.append(t("[?] unknown action: ", "[?] azione sconosciuta: ") + line + "\n")
                        }
                    }
                }
                for (e in z.entries()) {
                    if (e.isDirectory || e.name == "_nxb.txt") continue
                    val f = safe(e.name)
                    if (f == null) { rep.append(t("[!] path refused: ", "[!] percorso rifiutato: ") + e.name + "\n"); continue }
                    try {
                        f.parentFile?.mkdirs()
                        val part = File(f.path + ".part")
                        z.getInputStream(e).use { i -> part.outputStream().use { i.copyTo(it) } }
                        if (!part.renameTo(f)) { f.delete(); part.renameTo(f) }
                        rep.append(if (f.length() == e.size) "ok " else t("[!] different size ", "[!] dimensione diversa ")).append(e.name)
                            .append(String.format(Locale.ITALY, "  %.2fK\n", f.length() / 1024.0))
                    } catch (ex: Exception) { rep.append("[!] ${e.name}: ${ex.message}\n") }
                }
            }
        } catch (e: Exception) { rep.append(t("[!] not a valid zip: ", "[!] zip non valido: ") + e.message + "\n") }
        rep.append(t("Done. Now open nx2Arm C3: Run, or the Port if the patch says so.", "Fatto. Ora apri nx2Arm C3: Run, oppure il Port se la patch lo dice."))
        say(rep.toString())
        return !rep.contains("[!]")
    }

    // ---------------- logs ----------------
    private fun sendLogs(request: String = "") {
        val pk = packField.text.toString().trim().also { prefs.edit().putString("pack", it).apply() }
        val dir = File(root, "files/ports/$pk")
        val outDir = File(cacheDir, "shared-logs").apply { mkdirs() }
        outDir.listFiles()?.forEach { it.delete() }
        val out = File(outDir, "nx-log-" + SimpleDateFormat("HHmmss", Locale.ITALY).format(Date()) + ".zip")
        var n = 0
        try {
            ZipOutputStream(out.outputStream()).use { zo ->
                dir.listFiles()?.filter { f ->
                    f.isFile && (f.name in setOf("log.txt", "log.prev.txt", "rebuild.log", "env.txt", "settings.txt", "pixel_history.tsv")   // nx2arm-c3 (c3upd2): settings.txt too, a copy of the player's layout in every log
                        || (f.name.startsWith("pass_") && f.name.endsWith(".ppm")) || (f.name.startsWith("shot_") && f.name.endsWith(".png")))
                }?.forEach { f -> zo.putNextEntry(ZipEntry(f.name)); f.inputStream().use { it.copyTo(zo) }; zo.closeEntry(); n++ }
                val ls = StringBuilder()
                prefs.getString("want", "")!!.split("\n").filter { it.contains(' ') }.forEach { w ->
                    val kind = w.substringBefore(' '); val path = w.substringAfter(' '); val f = safe(path)
                    if (kind == "lspak" || kind == "getpak") {
                        val pp = path.split(' ').filter { it.isNotEmpty() }; val pf = safe(pp[0]); val parts = pp.drop(1).map { it.lowercase(Locale.ROOT) }
                        if (pf == null || !pf.isFile) ls.append("[!] $kind ${pp[0]}: non trovato\n") else try {
                            java.util.zip.ZipFile(pf).use { zf ->
                                if (kind == "lspak") ls.append("== ${pp[0]}\n")
                                for (e in zf.entries()) {
                                    val name = e.name.replace('\\', '/')
                                    if (kind == "lspak") { ls.append(String.format(Locale.ROOT, "%10d ", e.size)).append(name).append('\n'); continue }
                                    if (e.isDirectory || parts.none { name.lowercase(Locale.ROOT).contains(it) }) continue
                                    zo.putNextEntry(ZipEntry("getpak/${pf.name}/$name")); zf.getInputStream(e).use { it.copyTo(zo) }; zo.closeEntry(); n++
                                }
                            }
                        } catch (e: Exception) { ls.append("[!] $kind ${pp[0]}: $e\n") }
                    } else if (kind == "ls") {
                        ls.append("== $path\n")
                        f?.listFiles()?.sortedBy { it.name }?.forEach { c -> ls.append(if (c.isDirectory) "[dir] " else String.format(Locale.ROOT, "%10d ", c.length())).append(c.name).append('\n') }
                            ?: ls.append("[!] non trovato\n")
                    } else if (f != null && f.isFile) {
                        zo.putNextEntry(ZipEntry("get/$path")); f.inputStream().use { it.copyTo(zo) }; zo.closeEntry(); n++
                    } else ls.append("[!] get $path: non trovato\n")
                }
                if (ls.isNotEmpty()) { zo.putNextEntry(ZipEntry("listing.txt")); zo.write(ls.toString().toByteArray()); zo.closeEntry(); n++ }
                if (request.isNotEmpty()) { zo.putNextEntry(ZipEntry("richiesta.txt")); zo.write(request.toByteArray()); zo.closeEntry(); n++ }
            }
        } catch (e: Exception) { say("[!] ${e.message}"); return }
        prefs.edit().remove("want").apply()
        if (n == 0) { say(t("[!] No log in files/ports/", "[!] Nessun log in files/ports/") + pk); return }
        say(String.format(Locale.ITALY, "== Log ==\n%d file, %.1f MB", n, out.length() / 1048576.0))
        val u = FileProvider.getUriForFile(this, "$packageName.fileprovider", out)
        val s = Intent(Intent.ACTION_SEND).setType("application/zip").putExtra(Intent.EXTRA_STREAM, u).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        if (request.isNotEmpty()) s.putExtra(Intent.EXTRA_TEXT, request)
        if (request.isNotEmpty()) runOnUiThread {   // nx2arm-c3: the Claude app takes the zip but not the text beside it: the request goes on the clipboard, to paste in the chat
            (getSystemService(CLIPBOARD_SERVICE) as android.content.ClipboardManager).setPrimaryClip(android.content.ClipData.newPlainText("Richiesta", request))
            android.widget.Toast.makeText(this, t("Request copied: paste it in the chat with Claude (long press > Paste)", "Richiesta copiata: incollala nella chat di Claude (tieni premuto > Incolla)"), android.widget.Toast.LENGTH_LONG).show()
        }
        // straight to the Claude app when it is installed (the request as the message's text, the zip attached); the share sheet otherwise
        val claude = Intent(s).setPackage("com.anthropic.claude")
        ui.post {
            // (c3log1) only the tester build goes straight to Claude; the public build always opens the share sheet
            if (!com.nx.android.BuildConfig.WITH_PATCH) { startActivity(Intent.createChooser(s, t("Send log", "Invia log"))); finish(); return@post }   // (c3pub2) the public build: the share sheet only, this page closes behind it
            try { startActivity(claude) } catch (e: Exception) { startActivity(Intent.createChooser(s, t("Send log", "Invia log"))) }
        }
    }

    private fun bg(f: () -> Unit) = Thread { try { f() } catch (e: Exception) { say("[!] $e") } }.start()
    private fun say(s: String) = ui.post { status.text = s }
}
