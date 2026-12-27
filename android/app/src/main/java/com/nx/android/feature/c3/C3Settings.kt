package com.nx.android.feature.c3

import java.io.File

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

    /** A line of two numbers, "key=a,b"; null: not there, or not two numbers. */
    fun getPair(key: String): Pair<Int, Int>? = lines.firstOrNull { it.startsWith("$key=") }?.substringAfter('=')?.split(',')
        ?.mapNotNull { it.trim().toIntOrNull() }?.takeIf { it.size == 2 }?.let { it[0] to it[1] }

    fun setPair(key: String, a: Int, b: Int) = put(key, "$a,$b")

    fun set(key: String, value: Int) = put(key, "$value")

    private fun put(key: String, value: String) {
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

/** One row of the gear: a value of settings.txt stepped through its choices on a tap, and what it does in plain words. No choices:
 * a row that only the in-game menu can change (the game does not read it from settings.txt), here for its explanation. */
data class C3Row(
    val en: String, val itl: String,
    val helpEn: String, val helpIt: String,
    val choices: List<Pair<String, String>> = emptyList(),    // (en, it) labels
    val read: (C3SettingsFile) -> Int = { 0 },                 // the index of the current choice
    val write: (C3SettingsFile, Int) -> Unit = { _, _ -> },    // stores the choice of that index
    val counts: (C3SettingsFile) -> Boolean = { true },        // false: it depends on another row that is off now, shown grey
) {
    val isSwitch: Boolean get() = choices == C3Rows.OFF_ON
}

/** (c3appmenu1) The in-game menu's rows, tab by tab and in its order (overlay_layout.h OVM_TAB_ITEMS), with its names; tests/test_c3_app_menu.py keeps the two in step. */
object C3Rows {
    const val TITLE_ID = "0100CD3010AE2000"
    val OFF_ON = listOf("Off" to "No", "On" to "Sì")
    private val YES_NO = listOf("Yes" to "Sì", "No" to "No")

    private fun flag(en: String, it: String, key: String, def: Int, hEn: String, hIt: String) = C3Row(en, it, hEn, hIt, OFF_ON,
        { s -> if ((s.get(key) ?: def) != 0) 1 else 0 }, { s, v -> s.set(key, v) })

    private fun steps(en: String, it: String, key: String, def: Int, values: List<Int>, labels: List<Pair<String, String>>, hEn: String, hIt: String) =
        C3Row(en, it, hEn, hIt, labels, { s -> values.indexOf(s.get(key) ?: def).coerceAtLeast(0) }, { s, v -> s.set(key, values[v]) })

    // the Crysis switches: bits of c3sw= (overlay_layout.h C3SW_*); absent = the set a new port starts with (porter/mods settings.txt)
    private const val C3SW_DEFAULT = 1597
    private fun mask(s: C3SettingsFile) = s.get("c3sw")?.takeIf { it >= 0 } ?: C3SW_DEFAULT
    private fun put(s: C3SettingsFile, clear: Int, set: Int) = s.set("c3sw", (mask(s) and clear.inv()) or set)
    private fun bit(en: String, it: String, b: Int, hEn: String, hIt: String) = C3Row(en, it, hEn, hIt, OFF_ON,
        { s -> mask(s) shr b and 1 }, { s, v -> put(s, 1 shl b, v shl b) })
    private val SLOW = listOf(0, 2, 3, 5, 10)
    private val SENS = (50..200 step 10).toList()   // overlay_layout.h OV_C3_SENS_MIN..MAX
    // c3map=<place>,<key> (front_android.c): the place 0 high, 1 the game's own; the key 0 the visor, 2 none
    private fun map(s: C3SettingsFile) = s.getPair("c3map") ?: (1 to 0)
    private val mapHigh = { s: C3SettingsFile -> map(s).first == 0 }

    val tabs: List<Triple<String, String, List<C3Row>>> = listOf(
        Triple("GAME", "GIOCO", listOf(
            C3Row("Edit layout", "Modifica disposizione", "Move and resize the touch keys, for the game and for the menus.", "Sposta e ridimensiona i tasti touch, del gioco e dei menu."),
            C3Row("Opacity", "Opacità", "How see-through the touch keys are.", "Quanto sono trasparenti i tasti touch."),
            steps("Run distance", "Distanza corsa", "c3run", 200, listOf(100, 150, 200, 250, 300), listOf("1", "1.5", "2", "2.5", "3").map { it to it },
                "How far forward you push the left stick before the run starts. Higher: the run starts later.",
                "Quanto spingi in avanti la levetta sinistra prima che parta la corsa. Più alto: la corsa parte dopo."),
            flag("Show FPS, watts, battery temp.", "Mostra FPS, watt, temp. batteria", "fps", 0,
                "A small counter in a corner of the screen.", "Un piccolo contatore in un angolo dello schermo."),
            flag("Motion aiming", "Mira col giroscopio", "motion", 1,
                "Aim by moving the phone. To turn it off use this row, not Crysis 3's own options: looking around with your finger needs the game's gyroscope option on.",
                "Miri muovendo il telefono. Per spegnerlo usa questa voce, non le opzioni di Crysis 3: la visuale col dito ha bisogno del giroscopio acceso nel gioco."),
            flag("Rumble", "Vibrazione", "rumble", 1, "The game's own vibration.", "La vibrazione del gioco."),
            flag("Touch feedback", "Feedback tattile", "hapt", 1, "A short tap of vibration each time you press a touch key.", "Un piccolo colpo di vibrazione a ogni tasto premuto."),
            C3Row("Export save", "Esporta salvataggio", "Copies your saves out of the app. The start page can do it too.", "Copia i salvataggi fuori dall'app. Si può fare anche dalla pagina iniziale."),
            C3Row("Import save", "Importa salvataggio", "Brings saves back in. The start page can do it too.", "Rimette dentro i salvataggi. Si può fare anche dalla pagina iniziale."),
        )),
        Triple("GRAPHICS", "GRAFICA", listOf(
            C3Row("Profile", "Profilo FPS", "Frames per second. 30 is the tested one. 40 and 60 heat the phone more and drop in heavy places.",
                "Fotogrammi al secondo. 30 è quello provato. 40 e 60 scaldano di più e calano nelle zone pesanti.",
                listOf("30" to "30", "40" to "40", "60" to "60"),
                { s -> when (s.get("fps_pin")) { 40 -> 1; 60 -> 2; else -> 0 } },
                { s, v -> s.set("fps_pin", listOf(30, 40, 60)[v]); s.set("fps_target", if (v == 0) 30 else 60) }),
            C3Row("Dynamic resolution", "Risoluzione dinamica", "Lowers the resolution when the scene is heavy. It is off at every start.", "Abbassa la risoluzione quando la scena è pesante. A ogni avvio riparte spenta."),
            steps("Mode", "Modalità", "docked", 0, listOf(0, 1), listOf("Handheld" to "Portatile", "Docked" to "Dock"),
                "Docked: the game believes it is on the TV. More detail, heavier.", "Dock: il gioco crede di essere sulla TV. Più dettagli, più pesante."),
            flag("Super resolution", "Super risoluzione", "sr", 1, "Sharpens the picture when it is enlarged to the screen. Costs little.", "Rende più nitida l'immagine ingrandita sullo schermo. Costa poco."),
            flag("GPU turbo", "GPU turbo", "gpu_turbo", 1, "Keeps the graphics chip at full speed: fewer drops, more heat.", "Tiene il chip grafico al massimo: meno cali, più calore."),
        )),
        Triple("CRYSIS", "CRYSIS", listOf(
            C3Row("Use button", "Tasto usa", "The hand to pick up, open or grab. Pop-up: only when there is something to use. Fixed: always there.",
                "La mano per raccogliere, aprire o afferrare. A comparsa: solo quando serve. Fisso: sempre visibile.",
                listOf("Pop-up" to "A comparsa", "Fixed" to "Fisso"),
                { s -> mask(s) shr 6 and 1 }, { s, v -> put(s, (1 shl 6) or (1 shl 7) or (1 shl 8), v shl 6) }),
            bit("Automatic armour", "Armatura automatica", 0, "The suit's armour turns on by itself when you are hit.", "L'armatura della tuta si accende da sola quando vieni colpito."),
            bit("Aim: lock with a tap", "Mira: blocca con un tocco", 1, "Off: you aim while you hold the key. On: one tap aims, the next tap stops.", "No: miri finché tieni premuto. Sì: un tocco mira, il tocco dopo smette."),
            bit("Bow: aim off after the shot", "Arco: esci dalla mira dopo il tiro", 2, "After an arrow the aim is let go by itself. It counts only with \"Aim: lock with a tap\" on: when you hold the key, you aim until you lift your finger.", "Dopo una freccia la mira si toglie da sola. Vale solo con \"Mira: blocca con un tocco\" acceso: se tieni premuto, miri finché non alzi il dito.")
                .copy(counts = { s -> mask(s) shr 1 and 1 == 1 }),
            C3Row("Slow motion in the weapon menu", "Rallentatore nel menu armi", "How much the game slows down while you choose a weapon.", "Quanto rallenta il gioco mentre scegli l'arma.",
                listOf("Original (off)" to "Originale (no)", "2x" to "2x", "3x" to "3x", "5x" to "5x", "10x" to "10x"),
                { s -> if (mask(s) shr 3 and 1 == 0) 0 else SLOW.indexOf(s.get("c3slowx") ?: 5).coerceAtLeast(0) },
                { s, v -> s.set("c3slowx", SLOW[v]); put(s, 1 shl 3, (if (v > 0) 1 else 0) shl 3) }),
            C3Row("Jump / crouch", "Salto / abbassati", "Two keys: one jumps, one crouches. One key: swipe it up to jump, down to crouch. Arrows and swipe work the same, only the picture changes.",
                "Due tasti: uno salta, uno abbassa. Un tasto: scorri in su per saltare, in giù per abbassarti. Frecce e scorri funzionano uguale, cambia solo il disegno.",
                listOf("Two keys" to "Due tasti", "One key: arrows" to "Un tasto: frecce", "One key: swipe" to "Un tasto: scorri"),
                { s -> if (mask(s) shr 10 and 1 == 1) 0 else if (mask(s) shr 11 and 1 == 1) 2 else 1 },
                { s, v -> put(s, (1 shl 10) or (1 shl 11), if (v == 0) 1 shl 10 else if (v == 2) 1 shl 11 else 0) }),
            steps("Icons", "Icone", "c3icons", 0, listOf(0, 1), listOf("Colour" to "Colorate", "Nanosuit" to "Nanosuit"),
                "The look of the touch keys and of the pictures in the game's hints. The colour of the menu in the game follows it: cyan for Colour, green for Nanosuit.", "L'aspetto dei tasti touch e delle icone nei suggerimenti del gioco. Il colore del menu nel gioco lo segue: azzurro con Colorate, verde con Nanosuit."),
            bit("Direct look (beta)", "Visuale diretta (beta)", 12,
                "How your finger turns the view. On: your finger turns the camera itself, ready from the first moment. Off: your finger goes through the game's gyroscope.",
                "Come il dito gira la visuale. Sì: il dito gira direttamente la telecamera, pronta dal primo istante. No: il dito passa dal giroscopio del gioco."),
            steps("Sensitivity", "Sensibilità", "c3sens", 100, SENS, SENS.map { "$it%" to "$it%" },
                "How fast your finger turns the view when you are not aiming. Higher: faster. It does not change aiming with the phone's motion.",
                "Quanto veloce il dito gira la visuale quando non miri. Più alto: più veloce. Non cambia la mira muovendo il telefono."),
            steps("Aim sensitivity", "Sensibilità in mira", "c3sensa", 100, SENS, SENS.map { "$it%" to "$it%" },
                "The same while you aim. Lower it for finer aiming.", "La stessa cosa mentre miri. Abbassala per una mira più precisa."),
            steps("Kill distance", "Uccisione silenziosa: distanza", "c3kd", 3, listOf(2, 3), listOf("Original (2 m)" to "Originale (2 m)", "3 m" to "3 m"),
                "How close you must be for the silent kill, cloaked. Original shows it only from very close: if you no longer see it, put 3 m back.",
                "Quanto devi essere vicino per l'uccisione silenziosa col mantello. Originale: solo da molto vicino. Se non la vedi più, rimetti 3 m."),
            steps("Kill angle", "Uccisione silenziosa: angolo", "c3ka", 360, listOf(140, 180, 240, 360),
                listOf("Original (140)" to "Originale (140)", "180" to "180", "240" to "240", "360" to "360"),
                "From which side the silent kill works. Original: only from behind. 360: from any side.",
                "Da che lato funziona l'uccisione silenziosa. Originale: solo da dietro. 360: da ogni lato."),
        )),
        Triple("HUD", "HUD", listOf(
            steps("Top HUD", "HUD in alto", "c3top", 0, listOf(0, 1, 2, 3, 4),
                listOf("Tab" to "Scheda", "Bars" to "Barre", "Bars + health" to "Barre + salute", "Arcs" to "Semicerchi", "Off" to "Spento"),
                "How health and energy are drawn at the top of the screen.", "Come si vedono salute ed energia in alto."),
            steps("Ammo in the centre", "Munizioni al centro", "c3ammo", 0, listOf(0, 1), YES_NO,
                "Our ammo counter under the crosshair, in place of the game's box.", "Il nostro contatore di munizioni sotto il mirino, al posto del riquadro del gioco."),
            steps("Action cross", "Croce delle azioni", "c3act", 1, listOf(0, 1), YES_NO,
                "Groups some keys in one cross, to keep the screen free.", "Riunisce alcuni tasti in una croce, per lasciare libero lo schermo."),
            C3Row("Cloak key", "Tasto invisibilità", "The picture on the cloak key: a crossed eye, or the classic one.", "Il disegno sul tasto invisibilità: un occhio barrato, o quello classico.",
                listOf("Eye" to "Occhio", "Classic" to "Classico"), { s -> if ((s.get("c3clk") ?: 0) == 2) 1 else 0 }, { s, v -> s.set("c3clk", if (v == 1) 2 else 0) }),
            C3Row("Minimap place (beta)", "Posizione mappa (beta)", "Moves the minimap to the top. It stays there until you change it back. If its left side is cut, open Safe Area in the game's own options and bring the side borders in, a little at a time, until the whole map shows and the visor key sits on its corner.", "Sposta la minimappa in alto. Resta lì finché non la rimetti a posto. Se a sinistra è tagliata, apri l'area sicura (Safe Area) nelle opzioni del gioco e stringi i bordi laterali un po' alla volta, finché la mappa si vede intera e il visore è sul suo angolo.",
                listOf("High" to "Alto", "Original" to "Originale"), { s -> if (mapHigh(s)) 0 else 1 }, { s, v -> s.setPair("c3map", v, map(s).second) }),
            C3Row("Visor on the minimap", "Visore sulla mappa", "With the minimap at the top, a tap on it opens the visor. Off: the visor key stays in its own place.", "Con la minimappa in alto, un tocco sulla mappa apre il visore. No: il tasto visore resta al suo posto.",
                OFF_ON, { s -> if (map(s).second != 2) 1 else 0 }, { s, v -> s.setPair("c3map", map(s).first, if (v == 1) 0 else 2) }, mapHigh),
            C3Row("Minimap size", "Misura mappa", "The size of the minimap when it is at the top.", "La grandezza della minimappa quando è in alto.",
                listOf("70%" to "70%", "80%" to "80%", "90%" to "90%", "100%" to "100%"), { s -> (s.get("c3hudsz") ?: 0).coerceIn(0, 3) }, { s, v -> s.set("c3hudsz", v) }, mapHigh),
            steps("Original ammo", "Munizioni originali", "c3hudorig", 0, listOf(1, 0), YES_NO,
                "Shows the game's own ammo box, at the bottom right.", "Mostra il riquadro munizioni del gioco, in basso a destra."),
            steps("Silent kill button", "Tasto uccisione silenziosa", "c3silpop", 0, listOf(0, 1), listOf("Melee key" to "Tasto pugno", "Hand" to "Mano"),
                "Where you press for the silent kill: the melee key, which blinks, or the Use button's hand, pop-up or fixed as you set it there.",
                "Dove premi per l'uccisione silenziosa: il tasto pugno, che lampeggia, o la mano del Tasto usa, a comparsa o fissa come l'hai scelta lì."),
            flag("Game hints (beta)", "Suggerimenti (beta)", "c3hints", 1,
                "The game's help messages on screen, such as \"Hold ... to pick up\", the tutorial's too. On: you read them, and the Use button shows the hand. Off: a clean screen. The messages are hidden, the key to press still blinks, and near a weapon on the ground the Use button shows that weapon's picture. Best once you know the game. From the next start.",
                "Le scritte di aiuto del gioco, come \"Mantieni ... per raccogliere\", anche quelle del tutorial. Sì: le leggi, e il Tasto usa mostra la mano. No: schermo pulito. Le scritte sono nascoste, il tasto da premere lampeggia lo stesso e, vicino a un'arma a terra, il Tasto usa mostra il disegno di quell'arma. Consigliato quando conosci già il gioco. Dal prossimo avvio."),
        )),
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
