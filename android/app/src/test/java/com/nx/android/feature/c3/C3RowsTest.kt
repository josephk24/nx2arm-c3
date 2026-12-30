package com.nx.android.feature.c3

import org.junit.Assert.assertEquals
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
        assertEquals("On", shown("Automatic armour")); assertEquals("Off", shown("Aim: lock with a tap"))
        assertEquals("5x", shown("Slow motion in the weapon menu")); assertEquals("Very easy (3 m, 360)", shown("Silent kill difficulty"))
        assertEquals("No", shown("Action cross"));
    }

    @Test fun theOldValues() {
        fun shown(text: String, en: String) = file(text).let { s -> rows.first { it.en == en }.let { it.choices[it.read(s)].first } }
        assertEquals("Bars", shown("c3top=2\n", "HUD")); assertEquals("Original", shown("c3top=4\n", "HUD")); assertEquals("Original", shown("c3top=1\nc3hudorig=1\n", "HUD"))
        assertEquals("Easy (3 m, 240)", shown("c3ka=180\n", "Silent kill difficulty")); assertEquals("Original (2 m, 140)", shown("c3kd=2\nc3ka=140\n", "Silent kill difficulty")); assertEquals("2x", shown("c3sw=1597\nc3slowx=3\n", "Slow motion in the weapon menu"))
        assertEquals("50", shown("overlay=1\n", "Look sensitivity")); assertEquals("20", shown("c3looka=23\n", "Aim sensitivity"))
    }

    @Test fun theMinimapsPlace() {
        val s = file("c3hudsz=3\nc3hudpos=0\n"); val place = rows.first { it.en.startsWith("Minimap place") }
        assertEquals("Original", place.choices[place.read(s)].first)   // the old builds' c3hudpos moves nobody's map
        place.write(s, 0); assertTrue(s.path.readText().contains("c3map=0,0\n")); assertEquals(0, place.read(s))
        assertEquals("High", file("c3map=0,2\n").let { place.choices[place.read(it)].first })   // (saved when the visor key could be left off it)
    }
}
