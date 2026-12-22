package com.nx.android.feature.c3

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class C3PortFailureTest {
    @Test fun theLastRedLineIsTheReason() {
        val r = C3PortFailure.of(listOf("[RED] a warning", "step", "[RED] bad keys", "The port ended"), false)
        assertEquals("bad keys", r.line)
        assertEquals("", r.hint)
    }

    @Test fun theBaseGameAloneAsksForTheUpdate() {
        val r = C3PortFailure.of(listOf("[RED] not the builds the provisional profile registers: v0: main"), false)
        assertTrue(r.hint.contains("update 1.3.0"))
    }

    @Test fun noSpaceAndNoMessageAndInterrupted() {
        assertTrue(C3PortFailure.of(listOf("[RED] not enough disk space on /: the port needs 3 GB"), false).hint.contains("free space"))
        assertTrue(C3PortFailure.of(listOf("a line"), false).hint.contains("without a message"))
        assertTrue(C3PortFailure.of(emptyList(), true).hint.contains("Android closed"))
    }
}
