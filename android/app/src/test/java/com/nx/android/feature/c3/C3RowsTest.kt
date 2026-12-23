package com.nx.android.feature.c3

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

class C3RowsTest {
    private val rows = C3Rows.tabs.flatMap { it.third }
    private fun file(text: String) = C3SettingsFile(File.createTempFile("c3rows", ".txt").apply { deleteOnExit(); writeText(text) })

    @Test fun everyChoiceReadsBackAndKeepsTheOtherRows() {
        val start = "overlay=1\nc3sw=1597\nc3clk=0\nui=phone,a,1,2,3,0\n"
        for (row in rows) for (v in row.choices.indices) {
            val s = file(start); val before = rows.map { it.read(s) }
            row.write(s, v)
            val again = C3SettingsFile(s.path)
            assertEquals(row.en, v, row.read(again))
            rows.forEachIndexed { i, o -> if (o !== row) assertEquals("${row.en} changed ${o.en}", before[i], o.read(again)) }
            assertTrue(again.path.readText().contains("ui=phone,a,1,2,3,0"))
        }
    }

    @Test fun everyRowIsExplained() = rows.forEach { assertTrue(it.en, it.helpEn.length > 10 && it.helpIt.length > 10) }

    @Test fun aNewPortsSettings() {
        val s = file("c3sw=1597\nc3slowx=5\nc3kd=3\nc3ka=360\nc3act=1\nc3top=0\n")
        fun shown(en: String) = rows.first { it.en == en }.let { it.choices[it.read(s)].first }
        assertEquals("On", shown("Automatic armour")); assertEquals("Off", shown("Aim: lock with a tap")); assertEquals("Two keys", shown("Jump / crouch"))
        assertEquals("5x", shown("Slow motion in the weapon menu")); assertEquals("3 m", shown("Kill distance")); assertEquals("360", shown("Kill angle"))
        assertEquals("No", shown("Action cross")); assertEquals("Off", shown("Direct look (beta)")); assertEquals("Pop-up", shown("Use button"))
    }

    @Test fun theMinimapsRows() {
        val s = file("c3hudsz=3\nc3hudpos=0\n"); fun row(en: String) = rows.first { it.en == en }
        val place = rows.first { it.en.startsWith("Minimap place") }; val visor = row("Visor on the minimap"); val size = row("Minimap size")
        assertEquals("Original", place.choices[place.read(s)].first)   // the old builds' c3hudpos moves nobody's map
        assertFalse(visor.counts(s)); assertFalse(size.counts(s)); assertEquals("100%", size.choices[size.read(s)].first)
        place.write(s, 0); assertTrue(visor.counts(s) && size.counts(s)); assertEquals(1, visor.read(s)); visor.write(s, 0)
        assertTrue(s.path.readText().contains("c3map=0,2\n"))
    }
}
