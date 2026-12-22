package com.nx.android.feature.c3

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class C3FileCheckTest {
    private val gb = 1L shl 30
    private val base = C3FileCheck.Dump("Crysis 3 Remastered [0100CD3010AE2000][v0].nsz", 8_900_000_000)
    private val upd = C3FileCheck.Dump("Crysis 3 Remastered [0100CD3010AE2800][v262144].nsz", 563_000_000)

    @Test fun bothFilesAndTheSpace() {
        val r = C3FileCheck.of(base, listOf(base, upd), 30 * gb)
        assertTrue(r.base && r.update && r.space)
        assertEquals(23, r.needGb)
        assertFalse(C3FileCheck.of(base, listOf(base, upd), 13 * gb).space)
    }

    @Test fun theBaseAlone() = assertFalse(C3FileCheck.of(base, listOf(base), 30 * gb).update)

    @Test fun theUpdatePickedInstead() {
        assertTrue(C3FileCheck.of(upd, listOf(base, upd), 30 * gb).base)
        assertFalse(C3FileCheck.of(upd, listOf(upd), 30 * gb).base)
    }
}
