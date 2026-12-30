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
    private val SLOW = listOf(0, 2, 5, 10)
    private val SENS = listOf(1) + (10..100 step 10)   // the in-game slider goes one by one (overlay_layout.h OV_C3_SENS_*): the nearest is shown
    private fun sens(en: String, it: String, key: String, hEn: String, hIt: String) = C3Row(en, it, hEn, hIt, SENS.map { "$it" to "$it" },
        { s -> val v = s.get(key) ?: 50; SENS.indices.minBy { i -> kotlin.math.abs(SENS[i] - v) } }, { s, v -> s.set(key, SENS[v]) })

    val tabs: List<Triple<String, String, List<C3Row>>> = listOf(
        Triple("GAME", "GIOCO", listOf(
            C3Row("Edit layout", "Modifica disposizione", "Move and resize the touch keys, for the game and for the menus.", "Sposta e ridimensiona i tasti touch, del gioco e dei menu."),
            C3Row("Opacity", "Opacità", "How see-through the touch keys are.", "Quanto sono trasparenti i tasti touch."),
            steps("Run distance", "Distanza corsa", "c3run", 200, listOf(100, 150, 200, 250, 300), listOf("1", "1.5", "2", "2.5", "3").map { it to it },
                "How far forward you push the left stick before the run starts. Higher: the run starts later.",
                "Quanto spingi in avanti la levetta sinistra prima che parta la corsa. Più alto: la corsa parte dopo."),
            sens("Look sensitivity", "Sensibilità visuale", "c3look",
                "How fast your finger turns the view when you are not aiming: 1 the slowest, 50 normal, 100 twice as fast. The menu in the game sets it one by one. It does not change aiming with the phone's motion.",
                "Quanto veloce il dito gira la visuale quando non miri: 1 la più lenta, 50 normale, 100 il doppio. Dal menu nel gioco la regoli di uno in uno. Non cambia la mira muovendo il telefono."),
            sens("Aim sensitivity", "Sensibilità in mira", "c3looka",
                "The same while you aim. Lower it for finer aiming.", "La stessa cosa mentre miri. Abbassala per una mira più precisa."),
            flag("Motion aiming", "Mira col giroscopio", "motion", 1,
                "Aim by moving the phone. To turn it off use this row, not Crysis 3's own options: in a vehicle, looking around with your finger needs the game's gyroscope option on.",
                "Miri muovendo il telefono. Per spegnerlo usa questa voce, non le opzioni di Crysis 3: in un veicolo la visuale col dito ha bisogno del giroscopio acceso nel gioco."),
            sens("Gyro sensitivity", "Sensibilità giroscopio", "c3gyro",
                "How fast moving the phone turns the view: 1 the slowest, 50 normal, 100 twice as fast. It counts only with Motion aiming on.",
                "Quanto veloce gira la visuale muovendo il telefono: 1 la più lenta, 50 normale, 100 il doppio. Conta solo con la mira col giroscopio accesa.")
                .copy(counts = { s -> (s.get("motion") ?: 1) != 0 }),
            sens("Gyro aim sensitivity", "Giroscopio in mira", "c3gyroa",
                "The same while you aim. Lower it for finer aiming.", "La stessa cosa mentre miri. Abbassala per una mira più precisa.")
                .copy(counts = { s -> (s.get("motion") ?: 1) != 0 }),
            flag("Rumble", "Vibrazione", "rumble", 1, "The game's own vibration.", "La vibrazione del gioco."),
            flag("Touch feedback", "Feedback tattile", "hapt", 1, "A short tap of vibration each time you press a touch key.", "Un piccolo colpo di vibrazione a ogni tasto premuto."),
            C3Row("Export save", "Esporta salvataggio", "Copies your saves out of the app. The start page can do it too.", "Copia i salvataggi fuori dall'app. Si può fare anche dalla pagina iniziale."),
            C3Row("Import save", "Importa salvataggio", "Brings saves back in. The start page can do it too.", "Rimette dentro i salvataggi. Si può fare anche dalla pagina iniziale."),
        )),
        Triple("GRAPHICS", "GRAFICA", listOf(
            flag("Show FPS, watts, battery temp.", "Mostra FPS, watt, temp. batteria", "fps", 0,
                "A small counter in a corner of the screen.", "Un piccolo contatore in un angolo dello schermo."),
            C3Row("Profile", "Profilo FPS", "Frames per second. 30 is the tested one. 40 and 60 heat the phone more and drop in heavy places.",
                "Fotogrammi al secondo. 30 è quello provato. 40 e 60 scaldano di più e calano nelle zone pesanti.",
                listOf("30" to "30", "40" to "40", "60" to "60"),
                { s -> when (s.get("fps_pin")) { 40 -> 1; 60 -> 2; else -> 0 } },
                { s, v -> s.set("fps_pin", listOf(30, 40, 60)[v]); s.set("fps_target", if (v == 0) 30 else 60) }),
            C3Row("Dynamic resolution", "Risoluzione dinamica", "Lowers the resolution when the scene is heavy. It is off at every start.", "Abbassa la risoluzione quando la scena è pesante. A ogni avvio riparte spenta."),
            flag("GPU turbo", "GPU turbo", "gpu_turbo", 1, "Keeps the graphics chip at full speed: fewer drops, more heat.", "Tiene il chip grafico al massimo: meno cali, più calore."),
            steps("Mode", "Modalità", "docked", 0, listOf(0, 1), listOf("Handheld" to "Portatile", "Docked" to "Dock"),
                "Docked: the game believes it is on the TV. More detail, heavier.", "Dock: il gioco crede di essere sulla TV. Più dettagli, più pesante."),
            flag("Super resolution", "Super risoluzione", "sr", 1, "Sharpens the picture when it is enlarged to the screen. Costs little.", "Rende più nitida l'immagine ingrandita sullo schermo. Costa poco."),
            steps("Sharpness", "Nitidezza", "sharpness", 0, listOf(0, 25, 50, 75, 100), listOf(0, 25, 50, 75, 100).map { "$it%" to "$it%" },
                "How much Super resolution sharpens the picture. It counts only with it on.", "Quanto la Super risoluzione rende nitida l'immagine. Vale solo con quella accesa."),
        )),
        Triple("ASSIST", "AIUTI", listOf(
            bit("Aim: lock with a tap", "Mira: blocca con un tocco", 1, "Off: you aim while you hold the key. On: one tap aims, the next tap stops.", "No: miri finché tieni premuto. Sì: un tocco mira, il tocco dopo smette."),
            bit("Bow: aim off after the shot", "Arco: esci dalla mira dopo il tiro", 2, "After an arrow the aim is let go by itself. It counts only with \"Aim: lock with a tap\" on: when you hold the key, you aim until you lift your finger.", "Dopo una freccia la mira si toglie da sola. Vale solo con \"Mira: blocca con un tocco\" acceso: se tieni premuto, miri finché non alzi il dito.")
                .copy(counts = { s -> mask(s) shr 1 and 1 == 1 }),
            flag("Bow: quick arrow choice", "Arco: scelta rapida frecce", "c3arr", 1, "Hold the bow key and slide to an arrow. The dots on the key show which arrows you have.", "Tieni premuto il tasto arco e scorri verso una freccia. I pallini sul tasto mostrano quali frecce hai."),
            bit("Automatic armour", "Armatura automatica", 0, "The suit's armour turns on by itself when you are hit.", "L'armatura della tuta si accende da sola quando vieni colpito."),
            C3Row("Slow motion in the weapon menu", "Rallentatore nel menu armi", "How much the game slows down while you choose a weapon.", "Quanto rallenta il gioco mentre scegli l'arma.",
                listOf("Original (off)" to "Originale (no)", "2x" to "2x", "5x" to "5x", "10x" to "10x"),
                { s -> if (mask(s) shr 3 and 1 == 0) 0 else when (s.get("c3slowx") ?: 5) { 0 -> 0; 2, 3 -> 1; 10 -> 3; else -> 2 } },
                { s, v -> s.set("c3slowx", SLOW[v]); put(s, 1 shl 3, (if (v > 0) 1 else 0) shl 3) }),
            steps("Silent kill button", "Tasto uccisione silenziosa", "c3silpop", 0, listOf(0, 1), listOf("Original (melee key)" to "Originale (tasto pugno)", "Hand pop-up" to "Mano a comparsa"),
                "Where you press for the silent kill. Original: the melee key, which blinks. Hand pop-up: a hand by the fire key. On the hand the edge beats: light blue for the silent kill, red to grab.",
                "Dove premi per l'uccisione silenziosa. Originale: il tasto pugno, che lampeggia. Mano a comparsa: una mano vicino al tasto fuoco. Sulla mano lampeggia il bordo: celeste per l'uccisione silenziosa, rosso per afferrare."),
            C3Row("Silent kill difficulty", "Difficoltà uccisione silenziosa", "How close you must be, and from which side, for the silent kill, cloaked. Original: 2 m, from behind. Easy: 3 m, from behind and beside. Very easy: 3 m, from every side. From the next start.",
                "Quanto devi essere vicino, e da che lato, per l'uccisione silenziosa col mantello. Originale: 2 m, da dietro. Facile: 3 m, da dietro e di lato. Molto facile: 3 m, da ogni lato. Dal prossimo avvio.",
                listOf("Original (2 m, 140)" to "Originale (2 m, 140)", "Easy (3 m, 240)" to "Facile (3 m, 240)", "Very easy (3 m, 360)" to "Molto facile (3 m, 360)"),
                { s -> val a = s.get("c3ka") ?: 360; if (a == 360) 2 else if (a == 140 && (s.get("c3kd") ?: 3) == 2) 0 else 1 },
                { s, v -> s.set("c3kd", if (v == 0) 2 else 3); s.set("c3ka", listOf(140, 240, 360)[v]) }),
        )),
        Triple("HUD", "HUD", listOf(
            C3Row("HUD", "HUD", "How health, energy and ammo are drawn. Tab, Bars, Arcs: ours. Original: the game's own, with ours off. Chosen here it counts from the next start; in the game's menu it can change at once.",
                "Come si vedono salute, energia e munizioni. Scheda, Barre, Semicerchi: i nostri. Originale: quello del gioco, dal prossimo avvio, con i nostri spenti.",
                listOf("Tab" to "Scheda", "Bars" to "Barre", "Arcs" to "Semicerchi", "Original" to "Originale"),
                { s -> if (s.get("c3hudorig") == 1 || s.get("c3top") == 4) 3 else when (s.get("c3top") ?: 0) { 1, 2 -> 1; 3 -> 2; else -> 0 } },
                { s, v -> s.set("c3hudorig", if (v == 3) 1 else 0); if (v < 3) s.set("c3top", listOf(0, 1, 3)[v]) else if (s.get("c3top") == 4) s.set("c3top", 0) }),
            C3Row("Minimap place", "Posizione mappa",
                "High: the minimap goes to the top left corner, always in the same place, whatever the game's Safe Area and the picture's shape. A tap on it opens the visor, and the messages the game shows in that corner go right under it.",
                "Alto: la minimappa va nell'angolo in alto a sinistra, sempre nello stesso posto, qualunque sia l'Area sicura del gioco e il formato dell'immagine. Un tocco sulla mappa apre il visore, e i messaggi che il gioco mostra in quell'angolo vanno subito sotto.",
                // c3map=<place>,0 (front_android.c): 0 high, 1 the game's own; the second number is an old choice, no longer used
                listOf("High" to "Alto", "Original" to "Originale"), { s -> if (s.getPair("c3map")?.first == 0) 0 else 1 }, { s, v -> s.setPair("c3map", v, 0) }),
            steps("Action cross", "Croce delle azioni", "c3act", 1, listOf(0, 1), YES_NO,
                "Groups some keys in one cross, to keep the screen free.", "Riunisce alcuni tasti in una croce, per lasciare libero lo schermo."),
            C3Row("Use button", "Tasto USA", "The hand to pick up, use and grab. Pop-up: it comes only when there is something to take or use. Fixed: always in its place, dimmed, and it lights up then.",
                "La mano per raccogliere, usare e afferrare. A comparsa: appare solo quando c'è qualcosa da prendere o usare. Fisso: è sempre al suo posto, chiara, e si accende in quel momento.",
                listOf("Pop-up" to "A comparsa", "Fixed" to "Fisso"),
                { s -> mask(s) shr 6 and 1 }, { s, v -> put(s, 1 shl 6, v shl 6) }),
            flag("Written hints", "Suggerimenti scritti", "c3hints", 1,
                "Only the game's help sentences, such as \"Hold ... to pick up\", the tutorial's too. The keys to press blink always, with Off too. Off: a clean screen, and near a weapon on the ground the use key shows that weapon's picture. Best once you know the game. From the next start.",
                "Solo le frasi di aiuto del gioco, come \"Mantieni ... per raccogliere\", anche quelle del tutorial. I tasti da premere lampeggiano sempre, anche con No. No: schermo pulito e, vicino a un'arma a terra, il tasto usa mostra il disegno di quell'arma. Consigliato quando conosci già il gioco. Dal prossimo avvio."),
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
