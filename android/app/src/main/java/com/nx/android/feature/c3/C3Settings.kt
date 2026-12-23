package com.nx.android.feature.c3

import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import java.util.zip.ZipOutputStream

/**
 * nx2arm-c3: the game's settings.txt (in its data pack), read and written by the start page's gear. The
 * runtime reads the same file when the game starts, and the in-game menu writes it, so both stay in step.
 * Every line the gear does not know (ui= rows, wheel=, fps_*) is kept as it is.
 */
class C3SettingsFile(private val file: File) {
    val path: File get() = file
    private val lines = ArrayList<String>()

    init { if (file.isFile) lines.addAll(file.readLines()) }

    fun get(key: String): Int? = lines.firstOrNull { it.startsWith("$key=") }
        ?.substringAfter('=')?.trim()?.toIntOrNull()

    fun set(key: String, value: Int) {
        val i = lines.indexOfFirst { it.startsWith("$key=") }
        if (i >= 0) lines[i] = "$key=$value" else lines.add("$key=$value")
        save()
    }

    private fun save() {
        file.parentFile?.mkdirs()
        val tmp = File(file.parentFile, file.name + ".tmp")
        tmp.writeText(lines.joinToString("\n", postfix = "\n"))
        if (!tmp.renameTo(file)) { file.writeText(tmp.readText()); tmp.delete() }
    }
}

/** One row of the gear: a value of settings.txt stepped through its choices on a tap. */
data class C3Row(
    val en: String, val itl: String,
    val read: (C3SettingsFile) -> Int,          // the index of the current choice
    val choices: List<Pair<String, String>>,    // (en, it) labels
    val write: (C3SettingsFile, Int) -> Unit,   // stores the choice of that index
)

object C3Rows {
    const val TITLE_ID = "0100CD3010AE2000"
    private val OFF_ON = listOf("Off" to "No", "On" to "Sì")

    private fun flag(en: String, it: String, key: String, def: Int) = C3Row(en, it,
        { s -> if ((s.get(key) ?: def) != 0) 1 else 0 }, OFF_ON, { s, v -> s.set(key, v) })

    private fun steps(en: String, it: String, key: String, def: Int, values: List<Int>, labels: List<Pair<String, String>>) =
        C3Row(en, it, { s -> values.indexOf(s.get(key) ?: def).coerceAtLeast(0) }, labels, { s, v -> s.set(key, values[v]) })

    // the Crysis switches: bits of c3sw= (front_android.c C3SW_*); absent = the runtime's default set
    private const val C3SW_DEFAULT = 1 or (1 shl 2) or (1 shl 3) or (1 shl 5) or (1 shl 6)   // (c3beta1) no swipe wheel (bit 4) from the start
    private fun mask(s: C3SettingsFile) = s.get("c3sw")?.takeIf { it >= 0 } ?: C3SW_DEFAULT
    private fun bit(en: String, it: String, b: Int) = C3Row(en, it,
        { s -> mask(s) shr b and 1 }, OFF_ON,
        { s, v -> s.set("c3sw", (mask(s) and (1 shl b).inv()) or (v shl b)) })

    private val useRow = C3Row("Use button", "Tasto usa",   // pop-up or fixed only; one hand for every action is always on (2026-12-18)
        { s -> mask(s) shr 6 and 1 },
        listOf("Pop-up" to "A comparsa", "Fixed" to "Fisso"),
        { s, v -> s.set("c3sw", (mask(s) and ((1 shl 6) or (1 shl 7) or (1 shl 8)).inv()) or (v shl 6)) })

    private val pinRow = C3Row("Frame rate", "Frame rate",
        { s -> when (s.get("fps_pin")) { 40 -> 1; 60 -> 2; else -> 0 } },
        listOf("30" to "30", "40" to "40", "60" to "60"),
        { s, v -> s.set("fps_pin", listOf(30, 40, 60)[v]); s.set("fps_target", if (v == 0) 30 else 60) })

    private val TEST_ENV = listOf("DM_VK_ASYNC_PIPE", "DM_VK_ORDER_KEEP", "DM_VK_NAN_SANITIZE", "DM_C3_QVP")

    // every row the code knows, kept so a patch can bring one back; the gear shows only [tabs] (the beta's short list)
    val allTabs: List<Triple<String, String, List<C3Row>>> = listOf(
        Triple("GAME", "GIOCO", listOf(
            flag("FPS counter", "Contatore FPS", "fps", 0),
            flag("Motion aim", "Mira col giroscopio", "motion", 1),   // on from the start (the runtime already is: g_motion_on)
            flag("Rumble", "Vibrazione", "rumble", 1),
            flag("Touch feedback", "Feedback tattile", "hapt", 1),
        )),
        Triple("GRAPHICS", "GRAFICA", listOf(
            pinRow,
            flag("Super resolution", "Super risoluzione", "sr", 1),
            flag("Docked mode", "Modalità dock", "docked", 0),
            flag("GPU turbo", "GPU turbo", "gpu_turbo", 0),
        )),
        Triple("HUD", "HUD", listOf(   // (c3app1) the in-game menu's HUD rows, now also on the start page (same settings.txt keys)
            steps("Top HUD", "HUD in alto", "c3top", 4, listOf(0, 1, 2, 3, 4),
                listOf("Tab" to "Scheda", "Bars" to "Barre", "Bars + health" to "Barre + salute", "Arcs" to "Semicerchi", "Off" to "Spento")),
            steps("Ammo in the centre", "Munizioni al centro", "c3ammo", 0, listOf(0, 1), listOf("Yes" to "Sì", "No" to "No")),
            steps("Cloak key", "Tasto invisibilità", "c3clk", 0, listOf(0, 2), listOf("Eye" to "Occhio", "Classic" to "Classica")),
            steps("Game hints (beta)", "Suggerimenti del gioco (beta)", "c3hints", 1, listOf(1, 0), listOf("Yes" to "Sì", "No" to "No")),   // (c3hints1)
            steps("Silent kill button", "Tasto uccisione silenziosa", "c3silpop", 0, listOf(0, 1), listOf("Melee key" to "Tasto pugno", "By the fire key" to "Vicino allo sparo")),   // (c3silpop1)
        )),
        Triple("CRYSIS", "CRYSIS", listOf(
            useRow,
            bit("Auto armour", "Armatura automatica", 0),
            C3Row("Aim", "Mira",   // (c3app1) plain words: no button names. Hold = aim while pressed; Tap = a tap switches the aim on, the next tap off (bit 1 of c3sw)
                { s -> mask(s) shr 1 and 1 },
                listOf("Hold" to "Tieni premuto", "Tap to switch" to "Tocca per attivare"),
                { s, v -> s.set("c3sw", (mask(s) and (1 shl 1).inv()) or (v shl 1)) }),
            bit("Bow: aim off after shot", "Arco: esci dalla mira dopo il tiro", 2),
            C3Row("Slow motion in weapon menu", "Rallentatore nel menu armi",
                { s -> listOf(0, 2, 3, 5, 10).indexOf(s.get("c3slowx") ?: 10).let { i -> if (i < 0) 4 else i } },
                listOf("Off" to "No", "2x" to "2x", "3x" to "3x", "5x" to "5x", "10x" to "10x"),
                { s, v -> s.set("c3slowx", listOf(0, 2, 3, 5, 10)[v]); s.set("c3sw", (mask(s) and (1 shl 3).inv()) or ((if (v > 0) 1 else 0) shl 3)) }),
            bit("Action swipe wheel", "Ruota azioni a scorrimento", 4),
            bit("Press outline", "Contorno alla pressione", 5),
            C3Row("Silent kill: distance", "Uccisione silenziosa: distanza",
                { s -> if (s.get("c3kd") == 2) 0 else 1 },
                listOf("Original (2 m)" to "Originale (2 m)", "3 m" to "3 m"),
                { s, v -> s.set("c3kd", if (v == 0) 2 else 3); C3Kill.apply(s) }),
            C3Row("Silent kill: angle", "Uccisione silenziosa: angolo",
                { s -> listOf(140, 180, 240, 360).indexOf(s.get("c3ka") ?: 360).let { i -> if (i < 0) 3 else i } },
                listOf("Original (140)" to "Originale (140)", "180" to "180", "240" to "240", "360" to "360"),
                { s, v -> s.set("c3ka", listOf(140, 180, 240, 360)[v]); C3Kill.apply(s) }),
        )),
    )

    private fun row(en: String) = allTabs.flatMap { it.third }.first { it.en == en }

    /** The beta's short list: four rows on one page (the language is the start page's EN/IT chip). */
    val tabs: List<Triple<String, String, List<C3Row>>> = listOf(   // (c3app1) three pages: GAME, HUD, CRYSIS
        Triple("GAME", "GIOCO", listOf(row("Motion aim"), row("Touch feedback"), row("Frame rate"), row("Aim"), row("Use button"))),
        Triple("HUD", "HUD", listOf(row("Top HUD"), row("Ammo in the centre"), row("Cloak key"), row("Game hints (beta)"), row("Silent kill button"))),
        Triple("CRYSIS", "CRYSIS", listOf(row("Auto armour"), row("Bow: aim off after shot"), row("Slow motion in weapon menu"), row("Silent kill: distance"), row("Silent kill: angle"), row("Press outline"))),
    )
}

/**
 * nx2arm-c3: the picture's shape. The port writes 20:9 into the rewritten main (every 16:9 float becomes
 * 2.2222, porter/mods mods.json pack_replace); this puts 20:9, 16:9 or 16:10 at those same places. The places are
 * found once on the port's own output and kept in mods/aspect.txt (a new port of the same game gives the same
 * file, so they stay right); the loader reads the main at every start, so no rebuild is needed. 20:9 fills the
 * screen, the other two are fitted (stretch=0) with bars at the sides.
 */
object C3Aspect {
    val NAMES = listOf("20:9", "16:9", "16:10")
    private val FLOATS = listOf(2.2222223f, 1.7777778f, 1.6f)

    fun current(pack: File): Int = File(pack, "mods/aspect.txt").takeIf { it.isFile }
        ?.readLines()?.firstOrNull { it.startsWith("cur=") }?.substringAfter('=')?.toIntOrNull()?.coerceIn(0, 2) ?: 0

    /** Puts aspect [a] into the pack's main; returns an error text, or "" when done. */
    fun apply(pack: File, a: Int): String {
        val bin = File(pack, "mods/main.patched.bin")
        if (!bin.isFile) return "mods/main.patched.bin missing: port the game first"
        val rec = File(pack, "mods/aspect.txt")
        var offsets: List<Long> = emptyList()
        if (rec.isFile) {
            val l = rec.readLines()
            val size = l.firstOrNull { it.startsWith("size=") }?.substringAfter('=')?.toLongOrNull()
            if (size == bin.length()) offsets = l.firstOrNull { it.startsWith("at=") }?.substringAfter('=')
                ?.split(',')?.mapNotNull { it.trim().toLongOrNull() } ?: emptyList()
        }
        val data = bin.readBytes()
        if (offsets.isEmpty()) {   // the port's own output: every 20:9 float is one of ours
            val pat = le(FLOATS[0]); val found = ArrayList<Long>()
            var i = 0
            while (i <= data.size - 4) {
                if (data[i] == pat[0] && data[i + 1] == pat[1] && data[i + 2] == pat[2] && data[i + 3] == pat[3]) { found.add(i.toLong()); i += 4 } else i++
            }
            if (found.isEmpty()) return "no 20:9 value in the main: port the game again"
            offsets = found
        }
        val b = le(FLOATS[a])
        for (o in offsets) for (k in 0..3) data[(o + k).toInt()] = b[k]
        val tmp = File(bin.parentFile, bin.name + ".aspect")   // a new file: the pack's copy may be a link to the build folder's
        tmp.writeBytes(data)
        if (!tmp.renameTo(bin)) { tmp.delete(); return "could not replace the main" }
        rec.writeText("cur=$a\nsize=${bin.length()}\nat=${offsets.joinToString(",")}\n")
        C3SettingsFile(File(pack, "settings.txt")).run { set("stretch", if (a == 0) 1 else 0); set("aspect", a) }   // the runtime draws a 16:9 / 16:10 box (its targets are 16:10)
        return ""
    }

    private fun le(f: Float): ByteArray { val v = java.lang.Float.floatToIntBits(f)
        return byteArrayOf(v.toByte(), (v shr 8).toByte(), (v shr 16).toByte(), (v shr 24).toByte()) }
}

/**
 * nx2arm-c3: the silent kill (the cloaked stealth kill) distance and angle. They live in one line of
 * Scripts/Entities/actor/Parameters/Player_Params.xml inside the game's scripts.pak (maxDist, angleRange). The
 * pak is rewritten here with its entries in the same order and compression; the new values take effect at the next
 * game start. Default 3 m / 360 (the game's own cloaked values are 2 m / 140). The pak is the user's own copy
 * in the build folder; scripts.pak.bak beside it stays untouched.
 */
object C3Kill {
    private const val ENTRY = "Scripts/Entities/actor/Parameters/Player_Params.xml"

    /** Finds the pak from the pack's settings.txt (files/ports/<game>-data/settings.txt -> files/work/<id>_build/...). */
    private fun findPak(settings: File): File? {
        val files = settings.absoluteFile.parentFile?.parentFile?.parentFile ?: return null
        val extract = File(files, "work/${C3Rows.TITLE_ID}_build/extract")
        return extract.listFiles()?.map { File(it, "RomFS/c3/scripts.pak") }?.firstOrNull { it.isFile }
    }

    /** Puts the chosen values into the pak; returns an error text, or "" when done (or nothing to do yet). */
    fun apply(s: C3SettingsFile, settings: File = s.path): String {
        val dist = if (s.get("c3kd") == 2) "2.0" else "3.0"
        val angle = (s.get("c3ka") ?: 360).toString()
        val pak = findPak(settings) ?: return ""   // not ported yet: the port applies the default
        return try { edit(pak, dist, angle) } catch (e: Exception) { "silent kill: " + (e.message ?: e.javaClass.simpleName) }
    }

    private fun setAttr(line: String, name: String, value: String): String =
        Regex("""\b$name="[^"]*"""").replace(line, "$name=\"$value\"")

    private fun edit(pak: File, dist: String, angle: String): String {
        val tmp = File(pak.parentFile, pak.name + ".c3kill")
        var done = false; var same = false
        ZipFile(pak).use { zf ->
            ZipOutputStream(tmp.outputStream().buffered()).use { out ->
                val en = zf.entries()
                while (en.hasMoreElements()) {
                    val e = en.nextElement()
                    var data = zf.getInputStream(e).use { it.readBytes() }
                    if (e.name.replace('\\', '/') == ENTRY && !done) {
                        val text = String(data, Charsets.ISO_8859_1)   // one byte per char: the rest of the file is untouched
                        val lines = text.split("\n").toMutableList()
                        val i = lines.indexOfFirst { it.contains("impulseBone=\"Bip01 Spine2\"") && it.contains("requiresCloak=\"1\"") }
                        if (i < 0) { tmp.delete(); return "silent kill: line not found in Player_Params.xml" }
                        val n = setAttr(setAttr(lines[i], "maxDist", dist), "angleRange", angle)
                        if (n == lines[i]) same = true
                        lines[i] = n
                        data = lines.joinToString("\n").toByteArray(Charsets.ISO_8859_1)
                        done = true
                    }
                    val ne = ZipEntry(e.name)
                    ne.method = ZipEntry.DEFLATED
                    if (e.time != -1L) ne.time = e.time
                    out.putNextEntry(ne); out.write(data); out.closeEntry()
                }
            }
        }
        if (!done) { tmp.delete(); return "silent kill: Player_Params.xml not found" }
        if (same) { tmp.delete(); return "" }
        if (!tmp.renameTo(pak)) { tmp.delete(); return "silent kill: could not replace scripts.pak" }
        return ""
    }
}

/** nx2arm-c3: the "?" of a gear row: what the option does, in a few words (EN, IT), by the row's English name. */
object C3Help {
    private val H = mapOf(
        "Controls opacity" to ("How see-through the touch controls are." to "Quanto sono trasparenti i comandi touch."),
        "FPS counter" to ("Shows FPS, chip and battery temperature and power use in a corner." to "Mostra in un angolo FPS, temperatura di chip e batteria e consumo."),
        "Motion aim" to ("Aim by moving the phone (its gyroscope), sitting or lying down. On from the start: switch it off here, not in the game menu." to "Miri muovendo il telefono (giroscopio), seduto o sdraiato. Acceso di partenza: spegnilo qui, non dal menu di gioco."),
        "Rumble" to ("The game's vibration. Off also turns off the touch feedback." to "La vibrazione del gioco. Spenta, spegne anche il feedback tattile."),
        "Touch feedback" to ("A short tap of vibration on each press of a touch button." to "Un piccolo colpo di vibrazione a ogni pressione di un tasto touch."),
        "Menu language" to ("The language of these menus (the game keeps its own)." to "La lingua di questi menu (il gioco tiene la sua)."),
        "Frame rate" to ("30 is steady; 40 and 60 are smoother but heat the phone more and can drop in heavy places." to "30 è stabile; 40 e 60 sono più fluidi ma scaldano di più e possono calare nelle zone pesanti."),
        "Super resolution" to ("Sharpens the picture when it is enlarged to the screen. Costs little." to "Rende più nitida l'immagine ingrandita sullo schermo. Costa poco."),
        "Docked mode" to ("The game believes it is on the TV dock: sometimes more detail, heavier. Next start." to "Il gioco crede di essere sulla base TV: a volte più dettagli, più pesante. Dal prossimo avvio."),
        "GPU turbo" to ("Keeps the graphics chip at full speed: fewer drops, more heat and battery." to "Tiene il chip grafico al massimo: meno cali, più calore e batteria."),
        "Use button" to ("How the Use button shows up: only when there is something to use, or always (the three beta ones)." to "Come appare il tasto Usa: solo quando c'è qualcosa da usare, o sempre (i tre in beta)."),
        "Auto armour" to ("Turns the armour on by itself when you take hits (touch only)." to "Accende da sola l'armatura quando vieni colpito (solo touch)."),
        "Aim" to ("Hold: you aim while you press the aim button. Tap: one tap turns the aim on, the next tap turns it off (touch only). The binoculars have their own key." to "Tieni premuto: miri finché premi il tasto mira. Tocca per attivare: un tocco accende la mira, il tocco dopo la spegne (solo touch). Il binocolo ha il suo tasto."),
        "Top HUD" to ("The health and energy bars at the top: a tab, bars, bars with health, arcs, or none." to "Le barre di salute ed energia in alto: scheda, barre, barre con salute, semicerchi o niente."),
        "Ammo in the centre" to ("Our own ammo counter under the crosshair, in place of the game's box." to "Il nostro contatore munizioni sotto il mirino, al posto della scatola del gioco."),
        "Cloak key" to ("How the cloak button looks: a crossed eye in a ring, or the classic icon of the theme." to "Come appare il tasto invisibilità: un occhio barrato in un anello, o l'icona classica del tema."),
        "Bow: aim off after shot" to ("After a bow shot the aim is let go by itself (touch only)." to "Dopo un tiro con l'arco la mira si toglie da sola (solo touch)."),
        "Slow motion in weapon menu" to ("Slows the game while the weapon menu is open: 2x to 10x slower (touch only)." to "Rallenta il gioco mentre il menu armi è aperto: da 2 a 10 volte (solo touch)."),
        "Action swipe wheel" to ("Swipe on the wheel button to pick an action without opening it." to "Scorri sul tasto ruota per scegliere un'azione senza aprirla."),
        "Game hints (beta)" to ("The game's written hints at the bottom. No: a clean screen, the keys still blink when the game asks for them. Next game start." to "Le scritte di aiuto del gioco in basso. No: schermo pulito, i tasti lampeggiano lo stesso quando servono. Dal prossimo avvio."),
        "Silent kill button" to ("Where the silent kill shows: on the melee key, which blinks, or as a picture by the fire key." to "Dove compare l'uccisione silenziosa: sul tasto pugno, che lampeggia, o come un'icona vicino allo sparo."),
        "Silent kill: distance" to ("How close you must be to silently kill a guard while cloaked. Original (2 m) is the game's own: it shows only when you are very close. If you no longer see it, put 3 m back. Next game start." to "A che distanza puoi uccidere in silenzio una guardia col mantello. Originale (2 m) è come nel gioco: compare solo da molto vicino. Se non la vedi più, rimetti 3 m. Dal prossimo avvio."),
        "Silent kill: angle" to ("From how wide an angle around the guard the silent kill works (360 = any side). Original (140) is the game's own: only from behind. If you no longer see it, put 360 back. Next game start." to "Da quanto largo è l'angolo attorno alla guardia per l'uccisione silenziosa (360 = ogni lato). Originale (140) è come nel gioco: solo da dietro. Se non la vedi più, rimetti 360. Dal prossimo avvio."),
        "Press outline" to ("A cyan outline round a button while you press it." to "Un contorno ciano attorno al tasto mentre lo premi."),
    )
    fun of(en: String, ital: Boolean): String? = H[en]?.let { (e, i) -> if (ital) i else e }
}
