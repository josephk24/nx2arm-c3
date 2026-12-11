package com.nx.android.data

import java.io.File

/**
 * 帧率档位（纯值，JVM 可测）：0 跟随游戏（自适应自由升降），60/40/30 钉住那一档。
 * 宿主那边是 perf_android.c 的 fps_pin：自适应帧率自己会在 60/40/30 之间切换，钉住一档就不再切。
 */
data class RatePin(val fps: Int) {

    companion object {
        /** 选项表：跟随游戏在前（0），后面是宿主的三档 */
        val PINS = intArrayOf(0, 60, 40, 30)

        /** 只有宿主认得的档位才算数（别的值等于自由自适应） */
        fun valid(v: Int) = v in PINS

        /** 选项表里的位置（-1 = 不是宿主的一档） */
        fun indexOf(v: Int) = PINS.indexOf(v)
    }
}

/** 数据包 settings.txt 的键值读写：只重写自己的那一行，其他行（菜单写的 overlay=、rumble= 等）原样保留，临时文件 + rename 原子替换 */
private object SettingsTxt {

    /** 键的值；没有该行 = null */
    fun value(pack: File, key: String): String? {
        for (l in lines(File(pack, "settings.txt"))) {
            val (k, v) = splitRow(l)
            if (k == key) return v.trim()
        }
        return null
    }

    /** 写键（0 也写：显式的值覆盖档案 env 里的同名开关）；其他行保留，原子替换 */
    fun write(pack: File, key: String, v: Int) {
        val rest = lines(File(pack, "settings.txt")).filter { splitRow(it).first != key }.toMutableList()
        rest.add("$key=$v")
        val f = File(pack, "settings.txt")
        val tmp = File(pack, "settings.txt.new")
        tmp.writeText((rest + "").joinToString("\n"), Charsets.UTF_8)   // trailing newline, as the host writes it
        if (!tmp.renameTo(f)) {
            f.writeText((rest + "").joinToString("\n"), Charsets.UTF_8)   // a replace-in-place refusal: write directly
            tmp.delete()
        }
    }

    /** env.txt 里某个 DM_ 开关的值；没有 = null */
    fun envValue(pack: File, key: String): String? {
        for (l in lines(File(pack, "env.txt"))) {
            val (k, v) = splitRow(l)
            if (k == key) return v.trim()
        }
        return null
    }

    private fun lines(f: File): List<String> =
        try { f.readText(Charsets.UTF_8).split('\n').map { it.trimEnd('\r') }.filter { it.isNotEmpty() } }
        catch (e: Exception) { emptyList() }

    private fun splitRow(l: String): Pair<String, String> {
        val i = l.indexOf('=')
        return if (i <= 0) "" to "" else l.substring(0, i) to l.substring(i + 1)
    }
}

/**
 * 一个游戏的帧率档位：数据包 settings.txt 的 fps_pin= 行——与游戏内菜单的「帧率档位」行同一份存储
 * （菜单写它，宿主的 settings_load 读它）。settings.txt 没有该行时，档案/移植写进 env.txt 的
 * DM_FPS_PIN 继续说话；都没有 = 跟随游戏。Free of Android, so the tests run on the JVM.
 */
object FpsPinSettings {

    /** 当前生效的档位：settings.txt 的 fps_pin= 优先，其次 env.txt 的 DM_FPS_PIN，都没有 = 0（跟随） */
    fun read(pack: File): Int {
        SettingsTxt.value(pack, "fps_pin")?.let { return it.toIntOrNull()?.takeIf { v -> RatePin.valid(v) } ?: 0 }
        SettingsTxt.envValue(pack, "DM_FPS_PIN")?.let { return it.toIntOrNull()?.takeIf { v -> RatePin.valid(v) } ?: 0 }
        return 0
    }

    /** 写 settings.txt 的 fps_pin=（0 也写：显式跟随覆盖档案 env 里的钉档） */
    fun write(pack: File, fps: Int) = SettingsTxt.write(pack, "fps_pin", if (RatePin.valid(fps)) fps else 0)

    /** 旧 prefs 存储（抽屉行时代的 RateSettings）的键：迁移时按它读旧值 */
    fun oldPrefsKey(titleId: String) = "rate.${titleId.lowercase()}.pin"

    /** 旧 prefs 存储的值一次性搬进 settings.txt：只在 settings.txt 还没有该行时搬（调用方搬完清掉旧键） */
    fun migrateFromPrefs(pack: File, prefsValue: String?) {
        val v = prefsValue?.toIntOrNull() ?: return
        if (!RatePin.valid(v) || SettingsTxt.value(pack, "fps_pin") != null) return
        write(pack, v)
    }
}

/**
 * 一个游戏的帧率限制：数据包 settings.txt 的 fps_target= 行（详情页的「帧率限制」行写它，宿主的
 * settings_load 在游戏启动时读它——它只在启动时读一次，所以这里改的是下次启动的值）。
 * settings.txt 没有该行时，档案/移植写进 env.txt 的 DM_FPS_TARGET 继续说话；都没有 = 游戏自己的限帧。
 * 只有部分游戏支持这个限制（不支持的改了无效）。Free of Android, so the tests run on the JVM.
 */
object FpsTargetSettings {

    /** 选项表：游戏自己的限帧在前（0），后面是 60、30 */
    val TARGETS = intArrayOf(0, 60, 30)

    fun valid(v: Int) = v in TARGETS

    /** 当前生效的限制：settings.txt 的 fps_target= 优先，其次 env.txt 的 DM_FPS_TARGET，都没有 = 0（游戏自己的） */
    fun read(pack: File): Int {
        SettingsTxt.value(pack, "fps_target")?.let { return it.toIntOrNull()?.takeIf { v -> valid(v) } ?: 0 }
        SettingsTxt.envValue(pack, "DM_FPS_TARGET")?.let { return it.toIntOrNull()?.takeIf { v -> valid(v) } ?: 0 }
        return 0
    }

    /** 写 settings.txt 的 fps_target=（0 也写：显式「游戏自己的」覆盖档案 env 里的目标） */
    fun write(pack: File, target: Int) = SettingsTxt.write(pack, "fps_target", if (valid(target)) target else 0)
}
