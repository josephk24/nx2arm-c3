package com.nx.android.data.playback

import com.nx.android.domain.playback.EnvSwitchChoice
import java.io.File

/**
 * A data pack's run options: the game's language, the Vulkan driver, the run switches and the external display,
 * as env.txt rows (most are read by the host at its start; NX2A_EXTERNAL_DISPLAY is the app's own, read when the
 * game starts). The options come from the pack's lists (languages.txt, drivers.txt); writing
 * replaces only the rows it owns, everything else (the profile's rows, the comments) stays. Free of Android, so
 * the tests run on the JVM.
 */
internal object PackEnvStore {

    /** The pack's languages (languages.txt rows of `code<TAB>name`), code first */
    fun languages(pack: File): List<Pair<String, String>> =
        text(File(pack, "languages.txt")).mapNotNull { l ->
            val (code, name) = l.split('\t', limit = 2)
            code.trim().takeIf { it.isNotEmpty() }?.let { it to (name.trim().ifEmpty { it }) }
        }

    /** The pack's Vulkan drivers (drivers.txt names, kept when the pack really carries the file) */
    fun drivers(pack: File): List<String> {
        val dir = File(pack, "drivers")
        return text(File(pack, "drivers.txt")).map { it.trim() }.filter { it.isNotEmpty() && File(dir, it).isFile }
    }

    /**
     * The driver's field: the device's own driver, the drivers the app has installed, the ones the pack carries.
     * Every choice is a value (what goes into env.txt) and a name (what the player reads): the installed drivers
     * live in the app's own folder and are named by their path, the pack's by their file name. The device's own
     * driver has no name here - the app names it in its own words, in the language the player reads.
     * Free of Android, so the tests run on the JVM.
     */
    fun driverChoices(pack: File, installed: List<Pair<String, String>>): List<Pair<String, String?>> =
        listOf("" to null) + installed + drivers(pack).map { it to it }

    /**
     * The rows' current values (DM_LANG, DM_VK_DRIVER), null when the row is absent.
     *
     * The driver's row has three states: absent (null) — the player never picked a driver, an empty value ("") —
     * the player picked the device's own driver, and a value — the player picked that driver. The host reads an
     * empty value as no driver at all (the device's own one), so the difference between absent and empty is the
     * app's own: absent is where the default goes, empty is a choice the app keeps.
     */
    fun current(pack: File): Pair<String?, String?> {
        var lang: String? = null; var drv: String? = null
        for (l in lines(pack)) {
            val (k, v) = splitRow(l)
            if (k == "DM_LANG") lang = v else if (k == "DM_VK_DRIVER") drv = v
        }
        return lang to drv
    }

    /**
     * A three-state switch row: no row means "follow the profile", `1` is on, `0` is off. Any other value
     * reads as "follow" so the panel never invents a choice the host would not understand.
     */
    private fun switch(pack: File, key: String): EnvSwitchChoice {
        for (l in lines(pack)) {
            val (k, v) = splitRow(l)
            if (k == key) return when (v.trim()) {
                "1" -> EnvSwitchChoice.ON
                "0" -> EnvSwitchChoice.OFF
                else -> EnvSwitchChoice.FOLLOW
            }
        }
        return EnvSwitchChoice.FOLLOW
    }

    fun mtReplay(pack: File): EnvSwitchChoice = switch(pack, "DM_VK_MT_REPLAY")
    fun menuButton(pack: File): EnvSwitchChoice = switch(pack, "DM_MENU_BUTTON")
    fun movieFast(pack: File): EnvSwitchChoice = switch(pack, "DM_MOVIE_FAST")

    /**
     * The external display (NX2A_EXTERNAL_DISPLAY): the row absent = off, `1` = on. Two states are enough —
     * there is no profile value to follow (the porter never writes the row, so following it would be off
     * anyway); the app reads the row itself when the game starts (which window the game draws to is the
     * app's decision). The key stays out of the DM_ namespace on purpose: the core's settings registry
     * (dm_settings.c) wants a settings.tsv row for every DM_ name and warns [RED] otherwise, and nothing
     * in the core reads this app-owned row; NX2A_ is the app's own namespace.
     */
    fun externalDisplay(pack: File): Boolean {
        for (l in lines(pack)) {
            val (k, v) = splitRow(l)
            if (k == "NX2A_EXTERNAL_DISPLAY") return v.trim() == "1"
        }
        return false
    }

    /**
     * The default driver: writes [driver] into the pack's row when the row is not there at all (the player never
     * picked one). An empty row — the player picked the device's own driver — is left alone: the default never
     * takes that choice back.
     */
    fun ensureDriverDefault(pack: File, driver: String) {
        val (lang, drv) = current(pack)
        if (drv != null) return
        set(pack, lang, driver)
    }

    /** Sets the language and driver rows, leaving the switch rows as they were. */
    fun set(pack: File, lang: String?, driver: String?) =
        set(pack, lang, driver, mtReplay(pack), menuButton(pack), movieFast(pack), externalDisplay(pack))

    /** Sets all rows; a caller that only changes one switch keeps the current values of the others. */
    fun set(pack: File, lang: String?, driver: String?, replay: EnvSwitchChoice) =
        set(pack, lang, driver, replay, menuButton(pack), movieFast(pack), externalDisplay(pack))

    /** The three switches without the external display: the panel's older callers (tests, defaults). */
    fun set(pack: File, lang: String?, driver: String?, replay: EnvSwitchChoice,
            menuButton: EnvSwitchChoice, movieFast: EnvSwitchChoice) =
        set(pack, lang, driver, replay, menuButton, movieFast, externalDisplay(pack))

    /**
     * Sets the rows (null removes one, an empty driver writes an empty row); the file's other lines keep their
     * places. A switch row is dropped when it follows the profile, and appended as `1`/`0` for an explicit choice
     * so it overrides an earlier profile row in the host's sequential env parsing. The external display is a plain
     * boolean: on writes `1`, off drops the row (the row's absence is off — nothing else writes it).
     */
    fun set(pack: File, lang: String?, driver: String?, replay: EnvSwitchChoice,
            menuButton: EnvSwitchChoice, movieFast: EnvSwitchChoice, external: Boolean) {
        val owned = setOf("DM_LANG", "DM_VK_DRIVER", "DM_VK_MT_REPLAY", "DM_MENU_BUTTON", "DM_MOVIE_FAST", "NX2A_EXTERNAL_DISPLAY")
        val rest = lines(pack).filter { l -> splitRow(l).first !in owned }.toMutableList()
        lang?.let { rest.add("DM_LANG=$it") }
        driver?.let { rest.add("DM_VK_DRIVER=$it") }
        for ((key, value) in listOf(
            "DM_VK_MT_REPLAY" to replay, "DM_MENU_BUTTON" to menuButton, "DM_MOVIE_FAST" to movieFast,
        )) {
            when (value) {
                EnvSwitchChoice.ON -> rest.add("$key=1")
                EnvSwitchChoice.OFF -> rest.add("$key=0")
                EnvSwitchChoice.FOLLOW -> Unit
            }
        }
        if (external) rest.add("NX2A_EXTERNAL_DISPLAY=1")
        val env = File(pack, "env.txt")
        val tmp = File(pack, "env.txt.new")
        tmp.writeText((rest + "").joinToString("\n"), Charsets.UTF_8)   // trailing newline, as the porter wrote it
        if (!tmp.renameTo(env)) {
            env.writeText((rest + "").joinToString("\n"), Charsets.UTF_8)   // a replace-in-place refusal: write directly
            tmp.delete()
        }
    }

    private fun lines(pack: File): List<String> =   // env.txt: the rows and the porter's comments, both (set() only rewrites its own rows)
        try { File(pack, "env.txt").readText(Charsets.UTF_8).split('\n').map { it.trimEnd('\r') }.filter { it.isNotEmpty() } }
        catch (e: Exception) { emptyList() }

    private fun text(f: File): List<String> =
        try { f.readText(Charsets.UTF_8).split('\n').map { it.trimEnd('\r') }.filter { it.isNotEmpty() && !it.startsWith("#") } }
        catch (e: Exception) { emptyList() }

    private fun splitRow(l: String): Pair<String, String> {
        val i = l.indexOf('=')
        return if (i <= 0) "" to "" else l.substring(0, i) to l.substring(i + 1)
    }
}
