package com.nx.android.feature.c3

/**
 * nx2arm-c3 (c3fail1): why a port stopped, for the start page. The porter's last words are its `[RED]` line
 * ([line], as it wrote it); the usual causes also get a sentence that says what to do ([hint]). Free of
 * Android, so the tests run on the JVM.
 */
object C3PortFailure {
    data class Reason(val hint: String, val hintIt: String, val line: String)

    private const val RED = "[RED]"

    fun of(log: List<String>, interrupted: Boolean): Reason {
        if (interrupted) return Reason("Android closed the app during the port. Keep it open, close the other apps and press PORT again.",
            "Android ha chiuso l'app durante il port. Tienila aperta, chiudi le altre app e premi di nuovo PORT.", "")
        val line = log.lastOrNull { it.contains(RED) }?.substringAfter(RED)?.trim().orEmpty()
        val low = line.lowercase()
        val (en, itText) = when {
            "provisional profile registers" in low || "build id" in low ->
                "This game version is not supported. You need update 1.3.0: put its file in the same folder as the game file." to
                    "Questa versione del gioco non va bene. Serve l'aggiornamento 1.3.0: metti il file nella stessa cartella del gioco."
            "disk space" in low || "gb free" in low || "no space left" in low ->
                "Not enough free space on the phone." to "Spazio libero insufficiente sul telefono."
            line.isEmpty() ->
                "The port stopped without a message. The phone may be out of memory: close the other apps and try again." to
                    "Il port si è fermato senza un messaggio. Forse manca memoria: chiudi le altre app e riprova."
            else -> "" to ""
        }
        // no [RED] line: the last thing the port said (the app's own closing line comes after it)
        return Reason(en, itText, line.ifEmpty { log.dropLast(1).lastOrNull { it.isNotBlank() }?.trim().orEmpty() })
    }
}
