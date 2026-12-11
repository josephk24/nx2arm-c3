package com.nx.android.data.playback

import com.nx.android.domain.playback.ReplayChoice
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

/** The pack's run options: the lists come from the pack, and set() rewrites only the two rows it owns */
class PackEnvTest {

    private fun pack(): File = File.createTempFile("nx2a-packenv", "").let { f -> f.delete(); f.mkdirs(); f }

    @Test
    fun `the lists come from the pack`() {
        val p = pack()
        File(p, "languages.txt").writeText("en-US\tEnglish\nja\t日本語\nzh-Hans\t简体中文\n")
        File(p, "drivers.txt").writeText("libvulkan_freedreno.so\nlibvulkan_turnip.so\n")
        File(p, "drivers").mkdirs()
        File(p, "drivers/libvulkan_freedreno.so").writeText("DRV")
        assertEquals(listOf("en-US" to "English", "ja" to "日本語", "zh-Hans" to "简体中文"), PackEnvStore.languages(p))
        // a driver the pack does not carry is not offered
        assertEquals(listOf("libvulkan_freedreno.so"), PackEnvStore.drivers(p))
        p.deleteRecursively()
    }

    @Test
    fun `set writes the two rows, the others keep their places`() {
        val p = pack()
        File(p, "env.txt").writeText("# Written by nx2android's porter\nDM_LANG=en-US\nDM_AOC_DIR=/sdcard/x/aoc\nDM_ROOT=/sdcard/x\n")
        PackEnvStore.set(p, "ja", "libvulkan_freedreno.so")
        val (lang, drv) = PackEnvStore.current(p)
        assertEquals("ja", lang); assertEquals("libvulkan_freedreno.so", drv)
        val body = File(p, "env.txt").readText()
        assertTrue(body.contains("DM_AOC_DIR=/sdcard/x/aoc"))
        assertTrue(body.contains("# Written by nx2android's porter"))
        // a removal: back to the system's driver, the language row goes too with null
        PackEnvStore.set(p, "zh-Hans", null)
        val (lang2, drv2) = PackEnvStore.current(p)
        assertEquals("zh-Hans", lang2); assertNull(drv2)
        p.deleteRecursively()
    }

    @Test
    fun `a pack without env answers empty`() {
        val (lang, drv) = PackEnvStore.current(pack())
        assertNull(lang); assertNull(drv)
        assertEquals(0, PackEnvStore.languages(pack()).size)
    }

    @Test
    fun `an empty driver row is the player's own choice, an absent row is the default's place`() {
        val p = pack()
        File(p, "env.txt").writeText("DM_VK_DRIVER=\n")
        assertEquals("", PackEnvStore.current(p).second)
        // the default does not take that choice back
        PackEnvStore.ensureDriverDefault(p, "/app/files/drivers/Turnip/libvulkan_freedreno.so")
        assertEquals("", PackEnvStore.current(p).second)
        p.deleteRecursively()
    }

    @Test
    fun `the default driver goes into a pack whose driver was never picked`() {
        val p = pack()
        File(p, "env.txt").writeText("# Written by nx2android's porter\nDM_ROOT=/sdcard/x\n")
        PackEnvStore.ensureDriverDefault(p, "/app/files/drivers/Turnip/libvulkan_freedreno.so")
        assertEquals("/app/files/drivers/Turnip/libvulkan_freedreno.so", PackEnvStore.current(p).second)
        val body = File(p, "env.txt").readText()
        assertTrue(body.contains("# Written by nx2android's porter"))
        assertTrue(body.contains("DM_ROOT=/sdcard/x"))
        // it is written once: a second call leaves the row alone
        PackEnvStore.ensureDriverDefault(p, "/other/driver.so")
        assertEquals("/app/files/drivers/Turnip/libvulkan_freedreno.so", PackEnvStore.current(p).second)
        p.deleteRecursively()
    }

    @Test
    fun `the driver's field offers the device's own, the installed and the pack's own`() {
        val p = pack()
        File(p, "drivers.txt").writeText("libvulkan_freedreno.so\n")
        File(p, "drivers").mkdirs()
        File(p, "drivers/libvulkan_freedreno.so").writeText("DRV")
        val installed = listOf("/data/user/0/com.nx.android/files/drivers/Turnip_Gen8_V39/libvulkan_freedreno.so" to "Turnip Gen8 V39")
        assertEquals(
            listOf(
                // the device's own driver has no name here: the app names it in its own words
                "" to null,
                installed[0],
                "libvulkan_freedreno.so" to "libvulkan_freedreno.so",
            ),
            PackEnvStore.driverChoices(p, installed),
        )
        p.deleteRecursively()
    }

    @Test
    fun `replay reads three states and writes only its own row`() {
        val p = pack()
        File(p, "env.txt").writeText("# Written by nx2android's porter\nDM_VK_MT_REPLAY=1\nDM_ROOT=/sdcard/x\n")
        assertEquals(ReplayChoice.ON, PackEnvStore.mtReplay(p))
        // explicit off overrides the profile value and lands after it
        PackEnvStore.set(p, null, null, ReplayChoice.OFF)
        assertEquals(ReplayChoice.OFF, PackEnvStore.mtReplay(p))
        val off = File(p, "env.txt").readText()
        assertTrue(off.contains("DM_VK_MT_REPLAY=0"))
        assertTrue(off.contains("# Written by nx2android's porter"))
        assertTrue(off.contains("DM_ROOT=/sdcard/x"))
        assertEquals(1, off.lines().count { it.startsWith("DM_VK_MT_REPLAY=") })
        // going back to the profile removes the row the panel wrote
        PackEnvStore.set(p, null, null, ReplayChoice.FOLLOW)
        assertEquals(ReplayChoice.FOLLOW, PackEnvStore.mtReplay(p))
        assertTrue(!File(p, "env.txt").readText().contains("DM_VK_MT_REPLAY"))
        p.deleteRecursively()
    }

    @Test
    fun `a fresh port puts the replay value back to the port's own value`() {
        val p = pack()
        File(p, "env.txt").writeText("DM_VK_MT_REPLAY=0\n")
        PackEnvStore.set(p, null, null, ReplayChoice.ON)
        assertEquals(ReplayChoice.ON, PackEnvStore.mtReplay(p))
        // re-porting regenerates env.txt; the old panel choice is gone and the new port's value applies
        File(p, "env.txt").writeText("# Written by nx2android's porter\nDM_VK_MT_REPLAY=1\n")
        assertEquals(ReplayChoice.ON, PackEnvStore.mtReplay(p))
        p.deleteRecursively()
    }

    @Test
    fun `the menu button and movie fast switches keep their own three states`() {
        val p = pack()
        File(p, "env.txt").writeText("DM_MENU_BUTTON=0\nDM_MOVIE_FAST=1\nDM_ROOT=/sdcard/x\n")
        assertEquals(ReplayChoice.OFF, PackEnvStore.menuButton(p))
        assertEquals(ReplayChoice.ON, PackEnvStore.movieFast(p))
        // changing one leaves the other and the unrelated rows alone
        PackEnvStore.set(p, null, null, ReplayChoice.FOLLOW, ReplayChoice.ON, ReplayChoice.ON)
        assertEquals(ReplayChoice.ON, PackEnvStore.menuButton(p))
        assertEquals(ReplayChoice.ON, PackEnvStore.movieFast(p))
        val body = File(p, "env.txt").readText()
        assertTrue(body.contains("DM_MENU_BUTTON=1"))
        assertTrue(body.contains("DM_MOVIE_FAST=1"))
        assertTrue(body.contains("DM_ROOT=/sdcard/x"))
        // going back to follow removes only that row
        PackEnvStore.set(p, null, null, ReplayChoice.FOLLOW, ReplayChoice.FOLLOW, ReplayChoice.ON)
        assertTrue(!File(p, "env.txt").readText().contains("DM_MENU_BUTTON"))
        assertEquals(ReplayChoice.ON, PackEnvStore.movieFast(p))
        p.deleteRecursively()
    }

    @Test
    fun `the external display is a plain boolean row, off by absence`() {
        val p = pack()
        File(p, "env.txt").writeText("# Written by nx2android's porter\nDM_ROOT=/sdcard/x\n")
        assertEquals(false, PackEnvStore.externalDisplay(p))
        // on writes its own row; the other rows keep their places
        PackEnvStore.set(p, null, null, ReplayChoice.FOLLOW, ReplayChoice.FOLLOW, ReplayChoice.FOLLOW, true)
        assertEquals(true, PackEnvStore.externalDisplay(p))
        val body = File(p, "env.txt").readText()
        assertTrue(body.contains("NX2A_EXTERNAL_DISPLAY=1"))
        assertTrue(body.contains("DM_ROOT=/sdcard/x"))
        assertTrue(body.contains("# Written by nx2android's porter"))
        // another switch's edit keeps the boolean (the shorter overloads preserve it; only an explicit off drops the row)
        PackEnvStore.set(p, null, null, ReplayChoice.ON, ReplayChoice.FOLLOW, ReplayChoice.FOLLOW)
        assertEquals(true, PackEnvStore.externalDisplay(p))
        assertEquals(ReplayChoice.ON, PackEnvStore.mtReplay(p))
        // an explicit off drops the row: absence is off
        PackEnvStore.set(p, null, null, ReplayChoice.FOLLOW, ReplayChoice.FOLLOW, ReplayChoice.FOLLOW, false)
        assertEquals(false, PackEnvStore.externalDisplay(p))
        assertTrue(!File(p, "env.txt").readText().contains("NX2A_EXTERNAL_DISPLAY"))
        // a stray value reads as off
        File(p, "env.txt").writeText("NX2A_EXTERNAL_DISPLAY=yes\n")
        assertEquals(false, PackEnvStore.externalDisplay(p))
        p.deleteRecursively()
    }

    @Test
    fun `an installed driver and a pack's own may carry the same name and stay two choices`() {
        val p = pack()
        File(p, "drivers.txt").writeText("libvulkan_freedreno.so\n")
        File(p, "drivers").mkdirs()
        File(p, "drivers/libvulkan_freedreno.so").writeText("DRV")
        val choices = PackEnvStore.driverChoices(p, listOf("/app/files/drivers/x/libvulkan_freedreno.so" to "Turnip Gen8 V39"))
        assertEquals(3, choices.size)
        assertEquals("/app/files/drivers/x/libvulkan_freedreno.so", choices[1].first)
        assertEquals("libvulkan_freedreno.so", choices[2].first)
        p.deleteRecursively()
    }
}
