package com.nx.android.data

import org.junit.Assert.assertEquals
import org.junit.Test

/** The file manager can hand over any name: only the last segment may become a file. */
class GamespecImporterTest {

    @Test
    fun `the name comes from the last path segment and stays a zip`() {
        assertEquals("0100E8B028B54000-gamespec.zip",
            GamespecImporter.sanitizeName("/Download/nx2android/gamespec/0100E8B028B54000-gamespec.zip"))
        assertEquals("fix.zip", GamespecImporter.sanitizeName("fix"))
        assertEquals("ai-fix-package.zip", GamespecImporter.sanitizeName(null))
        assertEquals("safe.zip", GamespecImporter.sanitizeName("..\\..\\safe.zip"))
    }
}
