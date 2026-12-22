package com.nx.android.feature.c3

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class C3PortFailureTest {
    @Test fun theLastRedLineIsTheReason() {
        val r = C3PortFailure.of(listOf("[RED] a warning", "step", "[RED] bad keys", "The port ended"), false)
        assertEquals("bad keys", r.line)
        assertEquals("", r.hint)
        assertFalse(r.known)
    }

    @Test fun aRealFailedPortNamesTheMissingUpdate() {   // the log of a port of the base game alone, beta06
        val r = C3PortFailure.of(listOf(
            "Porting started: Crysis 3 Remastered [0100CD3010AE2000][v0].nsz",
            "[RED] provisional game profile: values guessed from the survey, the game may not start",
            "base: Crysis 3 Remastered [0100CD3010AE2000][v0].nsz",
            "[RED] no NSP for update v262144 (the game profile needs these versions: v262144)",
            "[RED] exit 1", "The port ended without an artifact: see the log"), false)
        assertTrue(r.line.startsWith("no NSP for update"))
        assertTrue(r.hint.contains("1.3.0"))
        assertTrue(r.known)
    }

    @Test fun aKilledPortAndAnotherGamesFile() {
        assertTrue(C3PortFailure.of(listOf("[RED] provisional game profile: x",
            "[RED] the port was killed by signal 9 (the system took the memory)"), false).hint.contains("memory"))
        assertTrue(C3PortFailure.otherGame("Crysis Remastered [0100E66010ADE000][v0].nsp"))
        assertFalse(C3PortFailure.otherGame("Crysis 3 Remastered [0100CD3010AE2000].nsp"))
        assertFalse(C3PortFailure.otherGame("crysis3.nsp"))
    }

    @Test fun theBaseGameAloneAsksForTheUpdate() {
        val r = C3PortFailure.of(listOf("[RED] not the builds the provisional profile registers: v0: main"), false)
        assertTrue(r.hint.contains("pdate 1.3.0"))
    }

    @Test fun noSpaceAndNoMessageAndInterrupted() {
        assertTrue(C3PortFailure.of(listOf("[RED] not enough disk space on /: the port needs 3 GB"), false).hint.contains("free space"))
        assertTrue(C3PortFailure.of(listOf("a line"), false).hint.contains("without a message"))
        assertFalse(C3PortFailure.of(listOf("a line"), false).known)
        assertTrue(C3PortFailure.of(emptyList(), true).hint.contains("Android closed"))
        assertTrue(C3PortFailure.of(emptyList(), true).known)
    }
}
