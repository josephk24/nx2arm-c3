package com.nx.android.feature.c3

/**
 * nx2arm-c3 (c3fail1): why a port stopped, for the start page. The porter's last words are its `[RED]` line
 * ([line], as it wrote it); the usual causes also get a sentence that says what to do ([hint]). Free of
 * Android, so the tests run on the JVM.
 */
object C3PortFailure {
    /** [known]: the hint says it all, so the page needs neither the porter's own line nor the log */
    data class Reason(val hint: String, val hintIt: String, val line: String, val known: Boolean = false)

    private const val RED = "[RED]"
    private val EXIT = Regex("exit -?\\d+")
    private val TITLE = Regex("0100[0-9A-Fa-f]{12}")

    /** Another game's file, told by the title ID in its name; a name without one is let through (the porter reads the file) */
    fun otherGame(fileName: String): Boolean = TITLE.find(fileName)?.value?.let { !it.startsWith("0100CD3010AE", ignoreCase = true) } ?: false

    fun of(log: List<String>, interrupted: Boolean): Reason {
        if (interrupted) return Reason("Android closed the app during the port. Keep it open, close the other apps and press PORT again.",
            "Android ha chiuso l'app durante il port. Tienila aperta, chiudi le altre app e premi di nuovo PORT.", "", known = true)
        // the app adds its own "[RED] exit 1" after the porter's words, and every port of this game starts with the
        // provisional profile's warning: neither is the reason
        val line = log.map { it.substringAfter(RED, "").trim() }
            .lastOrNull { it.isNotEmpty() && !EXIT.matches(it) && !it.startsWith("provisional game profile") }.orEmpty()
        val low = line.lowercase()
        val (en, itText) = when {
            "killed by signal" in low ->
                "Android closed the port: not enough memory. Close the other apps and press PORT again." to
                    "Android ha chiuso il port: memoria insufficiente. Chiudi le altre app e premi di nuovo PORT."
            "no nsp for update" in low || "provisional profile registers" in low ->
                "Update 1.3.0 of the game was not found. Put its file (the one with [0100CD3010AE2800] in its name) in the same folder as the game file and press PORT again." to
                    "Manca l'aggiornamento 1.3.0 del gioco. Metti il suo file (quello con [0100CD3010AE2800] nel nome) nella stessa cartella del gioco e premi di nuovo PORT."
            "disk space" in low || "gb free" in low || "no space left" in low ->
                "Not enough free space on the phone." to "Spazio libero insufficiente sul telefono."
            line.isEmpty() ->
                "The port stopped without a message. The phone may be out of memory: close the other apps and try again." to
                    "Il port si è fermato senza un messaggio. Forse manca memoria: chiudi le altre app e riprova."
            else -> "" to ""
        }
        // no [RED] line: the last thing the port said (the app's own closing line comes after it)
        return Reason(en, itText, line.ifEmpty { log.dropLast(1).lastOrNull { it.isNotBlank() && !it.contains(RED) }?.trim().orEmpty() }, known = en.isNotEmpty() && line.isNotEmpty())
    }
}
