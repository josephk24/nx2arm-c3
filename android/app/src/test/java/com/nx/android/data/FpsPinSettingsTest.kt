package com.nx.android.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

/** 帧率档位的存储：settings.txt 的 fps_pin= 与游戏内菜单同一份，env.txt 的 DM_FPS_PIN 是档案的默认 */
class FpsPinSettingsTest {

    @get:Rule val tmp = TemporaryFolder()

    private fun pack(): File = tmp.newFolder()

    @Test
    fun `nothing anywhere follows the game`() {
        assertEquals(0, FpsPinSettings.read(pack()))
    }

    @Test
    fun `the profile's env row speaks while settings has no row`() {
        val p = pack()
        File(p, "env.txt").writeText("DM_LANG=zh-Hans\nDM_FPS_PIN=40\n")
        assertEquals(40, FpsPinSettings.read(p))
    }

    @Test
    fun `the settings row wins over the env row, and an explicit follow overrides a pinned env`() {
        val p = pack()
        File(p, "env.txt").writeText("DM_FPS_PIN=60\n")
        FpsPinSettings.write(p, 0)   // 玩家显式选跟随：覆盖档案 env 里的钉档
        assertEquals(0, FpsPinSettings.read(p))
        assertTrue(File(p, "settings.txt").readText().contains("fps_pin=0"))
    }

    @Test
    fun `writing keeps the menu's other rows and replaces only its own`() {
        val p = pack()
        File(p, "settings.txt").writeText("overlay=1\nfps_pin=30\nrumble=1\n")
        FpsPinSettings.write(p, 60)
        val lines = File(p, "settings.txt").readText().lines().filter { it.isNotEmpty() }
        assertEquals(listOf("overlay=1", "rumble=1", "fps_pin=60"), lines)
    }

    @Test
    fun `an invalid value reads as follow and writes as follow`() {
        val p = pack()
        File(p, "settings.txt").writeText("fps_pin=50\n")
        assertEquals(0, FpsPinSettings.read(p))
        FpsPinSettings.write(p, 50)
        assertTrue(File(p, "settings.txt").readText().contains("fps_pin=0"))
    }

    @Test
    fun `the old prefs value migrates once and never overwrites the settings row`() {
        val p = pack()
        FpsPinSettings.migrateFromPrefs(p, "40")
        assertEquals(40, FpsPinSettings.read(p))

        val p2 = pack()
        File(p2, "settings.txt").writeText("fps_pin=30\n")
        FpsPinSettings.migrateFromPrefs(p2, "60")
        assertEquals(30, FpsPinSettings.read(p2))   // settings.txt 已有该行：不搬
    }

    @Test
    fun `fps target follows the same store and the env default`() {
        val p = pack()
        assertEquals(0, FpsTargetSettings.read(p))   // 都没有 = 游戏自己的
        File(p, "env.txt").writeText("DM_FPS_TARGET=60\n")
        assertEquals(60, FpsTargetSettings.read(p))   // 档案 env 的默认
        FpsTargetSettings.write(p, 0)   // 玩家显式选「游戏自身」：覆盖 env 的 60
        assertEquals(0, FpsTargetSettings.read(p))
        assertTrue(File(p, "settings.txt").readText().contains("fps_target=0"))
    }

    @Test
    fun `fps target keeps the menu's other rows and validates its values`() {
        val p = pack()
        File(p, "settings.txt").writeText("overlay=1\nfps_target=30\nrumble=1\n")
        FpsTargetSettings.write(p, 60)
        val lines = File(p, "settings.txt").readText().lines().filter { it.isNotEmpty() }
        assertEquals(listOf("overlay=1", "rumble=1", "fps_target=60"), lines)
        FpsTargetSettings.write(p, 45)   // 不是 0/60/30：写成 0（游戏自己的）
        assertTrue(File(p, "settings.txt").readText().contains("fps_target=0"))
    }
}
