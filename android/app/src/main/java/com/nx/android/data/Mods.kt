package com.nx.android.data

import java.io.File
import java.util.UUID

/**
 * 一个游戏的 RomFS 模组库：导入的模组按 title ID 各住一个目录（mods/<titleId>/<uuid>/，解开的 ZIP，
 * 里面有且只有一个 romfs 目录），玩家的选择按 title ID 记在 prefs 里。选中后重启游戏，启动时把
 * 模组的 romfs 目录经 DM_ROMFS_OVERLAY 交给宿主（GameActivity 的 env 行；宿主侧 hle_fs.c 的
 * base+overlay 两层挂载读它）。只有 RomFS 文件替换：ExeFS/IPS/.pchtxt 一概不适用。
 *
 * 纯 JVM（prefs 壳同 RateSettings）：测试跑在桌面 JVM 上。
 */
data class ModEntry(
    val id: String,
    val name: String,
    val dir: File,
    /** 模组的 romfs 目录；null = 元数据丢了或目录没了（这一条不可用） */
    val romfs: File?,
)

/** 启动时的决定：套哪个 romfs，为什么不套（off = 没选；conflict = 包自带 overlay；missing = 模组没了） */
data class OverlayChoice(val romfs: File? = null, val reason: String? = null) {
    val ok: Boolean get() = romfs != null
}

class ModStore(private val prefs: PrefsStore, private val titleId: String, modsRoot: File) {

    private val base = "mods.${titleId.lowercase()}"
    /** 这个游戏的模组目录：mods/<titleId>/<uuid>/（规范化，与导入侧同一约定，防 /var 类符号链接路径） */
    val gameDir = File(modsRoot, titleId.lowercase()).canonicalFile

    /** 已导入的模组（按名字排；romfs 没了的条目还在，界面上标成不可用） */
    fun list(): List<ModEntry> {
        val ids = gameDir.listFiles()?.filter { it.isDirectory && isModId(it.name) }?.map { it.name } ?: emptyList()
        return ids.map { id ->
            val dir = File(gameDir, id)
            val rel = prefs.str("$base.$id.path")
            ModEntry(id, prefs.str("$base.$id.name").ifEmpty { "Mod ${id.take(8)}" }, dir, safeRomfs(dir, rel))
        }.sortedBy { it.name.lowercase() }
    }

    /** 玩家选中的模组 id；null = 关（不套任何模组） */
    fun selected(): String? = prefs.str("$base.selected").ifEmpty { null }

    fun select(id: String?) = prefs.put("$base.selected", id)

    /** 导入完成后的元数据（rel 是 romfs 相对模组目录的路径，ModImport.findRomfs 给的） */
    fun add(id: String, name: String, rel: String) {
        prefs.put("$base.$id.name", name)
        prefs.put("$base.$id.path", rel)
    }

    /** 删一个模组：目录连根删，元数据与选中一并清掉（选中的是它时） */
    fun remove(id: String) {
        File(gameDir, id).deleteRecursively()
        prefs.put("$base.$id.name", null)
        prefs.put("$base.$id.path", null)
        if (selected() == id) select(null)
    }

    /**
     * 启动时该套的 overlay：包的 env.txt 自己写了 DM_ROMFS_OVERLAY 时不碰（包的自带行赢过启动
     * env 行——jni_android.c 的顺序如此——所以选中的模组明确不套，reason=conflict）；其余按
     * 选中给出 romfs，模组没了则 reason=missing。
     */
    fun launchOverlay(packEnvTxt: File?): OverlayChoice =
        resolveOverlay(selected(), { id -> list().firstOrNull { it.id == id }?.romfs }, packEnvTxt)

    /** 包的 env.txt 里有没有 DM_ROMFS_OVERLAY（详情抽屉的提示与启动用同一判断） */
    fun packOverlayConflict(packEnvTxt: File?): Boolean =
        selected() != null && packEnvTxt != null && envRow(packEnvTxt, "DM_ROMFS_OVERLAY") != null

    companion object {
        /**
         * 模组目录名必须是规范的 UUID 字符串：staging（`.<uuid>.part`）、进程中途被杀留下的半截
         * 目录、玩家的杂物，都进不了列表（上游 ModManager 的同一条门）。
         */
        fun isModId(name: String): Boolean =
            try { UUID.fromString(name).toString() == name } catch (e: IllegalArgumentException) { false }

        /**
         * prefs 里存的 romfs 相对路径落到真目录才算数：名字就叫 romfs、规范路径含在模组目录里、
         * 不是符号链接。prefs 被写坏或外部篡改时这里返回 null（条目标「已缺失」，启动 reason=missing），
         * 绝不把 app 私有目录下的任意目录交给 DM_ROMFS_OVERLAY。
         */
        fun safeRomfs(dir: File, rel: String): File? {
            if (rel.isEmpty()) return null
            val romfs = File(dir, rel)
            return romfs.takeIf {
                it.isDirectory && it.name == "romfs" &&
                    it.canonicalPath == it.absolutePath &&
                    it.canonicalPath.startsWith(dir.canonicalPath + File.separator)
            }
        }

        /**
         * 启动时的决定（纯 JVM，测试直接打这里）：选中为空 = off；包自带 overlay = conflict；
         * 选中的模组找不到 romfs = missing；其余给出 romfs 路径。
         */
        fun resolveOverlay(selected: String?, romfsOf: (String) -> File?, packEnvTxt: File?): OverlayChoice {
            val id = selected ?: return OverlayChoice(reason = "off")
            if (packEnvTxt != null && envRow(packEnvTxt, "DM_ROMFS_OVERLAY") != null) return OverlayChoice(reason = "conflict")
            val romfs = romfsOf(id) ?: return OverlayChoice(reason = "missing")
            return OverlayChoice(romfs = romfs)
        }

        /**
         * 在解包目录里找唯一的 romfs 目录：模组作者给的层级不重排，romfs 在根下或前三层目录里。
         * 途径上的符号链接、名字里的冒号、零个或多个 romfs 都拒绝（抛 IllegalArgumentException）。
         * 返回 romfs 相对解包目录的路径（/ 分隔），发布后存进元数据。
         */
        fun findRomfs(root: File): String {
            val found = ArrayList<File>()
            scan(root, 0, found)
            if (found.size != 1) {
                throw IllegalArgumentException(
                    if (found.isEmpty()) "no romfs folder in the archive" else "more than one romfs folder in the archive")
            }
            return root.toPath().relativize(found[0].toPath()).toString()
        }

        /** env.txt 的一行值（KEY=VALUE，容忍 \r 与注释行）；没有该行时 null */
        internal fun envRow(env: File, key: String): String? =
            try {
                env.readText(Charsets.UTF_8).split('\n')
                    .map { it.trim().trimEnd('\r') }
                    .firstOrNull { it.startsWith("$key=") }
                    ?.substringAfter('=')
                    ?.takeIf { it.isNotEmpty() }
            } catch (e: Exception) {
                null
            }

        private fun scan(dir: File, depth: Int, found: MutableList<File>) {
            require(dir.canonicalPath == dir.absolutePath) { "a link in the mod's path: ${dir.name}" }
            val children = dir.listFiles() ?: throw IllegalArgumentException("cannot read ${dir.path}")
            for (child in children) {
                require(child.canonicalPath == child.absolutePath) { "a link in the mod: ${child.name}" }
                require(!child.name.contains(':')) { "an unsafe name in the mod: ${child.name}" }
                if (!child.isDirectory) continue
                if (child.name == "romfs") found.add(child)
                else if (depth < 3) scan(child, depth + 1, found)
            }
        }
    }
}
