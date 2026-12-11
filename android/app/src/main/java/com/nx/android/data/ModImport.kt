package com.nx.android.data

import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.InputStream
import java.util.UUID
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream

/** 一次模组导入的产出：模组目录的 id 与 romfs 相对路径（元数据由 ModStore.add 落地） */
data class ImportedMod(val id: String, val rel: String)

/**
 * 模组 ZIP 的导入：原样解开压缩包的目录结构（不重排、不纠正——模组作者给的层级就是生效的层级），
 * 解到 staging 目录校验通过后一步改名发布。校验与防护照上游 #591 的约定：
 *
 * - ZIP 路径：绝对路径、反斜杠、NUL、`.`/`..`、超 64 层、重名条目、同名文件与目录冲突，一律拒绝；
 * - 尺寸：单文件 512 MiB、总量 2 GiB、最多 100 000 条目（上限可注入，测试用小值）；
 * - 目录条目带数据、目标逃出 staging，拒绝；
 * - 解开后有且只有一个 romfs 目录（ModStore.findRomfs），途径上不许有符号链接；
 * - 任何一步失败：staging 连根清理，绝不留下半个模组。
 *
 * 纯 JVM，测试跑在桌面 JVM 上。
 */
class ModImport(
    private val fileLimit: Long = 512L * 1024 * 1024,
    private val totalLimit: Long = 2L * 1024 * 1024 * 1024,
) {

    /**
     * 把 [zip] 导进 [gameDir]（mods/<titleId>/）。返回 (id, romfs 相对路径)；显示名用压缩包的
     * 文件名。id 是随机的 UUID，发布后 staging 改名成它。
     */
    fun import(zip: File, gameDir0: File): ImportedMod {
        // 一律落在规范化路径下：macOS 的 /var/folders、Android 的 FUSE 路径都可能带着符号链接，
        // 而 staging 的防逃逸与 romfs 的找法都按「绝对路径 == 规范路径」把关（上游也先 getCanonicalFile）
        val gameDir = gameDir0.canonicalFile
        if (!gameDir.isDirectory && !gameDir.mkdirs()) throw IOException("cannot create ${gameDir.path}")
        val id = UUID.randomUUID().toString()
        val stage = File(gameDir, ".$id.part")
        val destination = File(gameDir, id)
        if (!stage.mkdir()) throw IOException("cannot create the staging directory")
        var renamed = false
        try {
            val rel = extract(zip, stage)
            if (destination.exists() || !stage.renameTo(destination)) {
                throw IOException("cannot publish the import")
            }
            renamed = true
            return ImportedMod(id, rel)
        } finally {
            // 发布没成（或发布后又出错）：把留下的目录清干净，游戏侧只见整只的模组
            if (!renamed) {
                deleteRecursively(stage)
                if (destination.exists()) deleteRecursively(destination)
            }
        }
    }

    /** 解开并校验，返回 romfs 相对 staging 的路径；失败时抛 IOException / IllegalArgumentException */
    private fun extract(zip: File, stage: File): String {
        val prefix = stage.canonicalPath + File.separator
        val paths = HashMap<String, Boolean>()   // 已出现的路径 → 是目录（同名文件与目录冲突在这里抓）
        val entries = HashSet<String>()          // 重名的条目
        var total = 0L
        var count = 0
        zip.inputStream().use { source ->
            ZipInputStream(bounded(source)).use { z ->
                while (true) {
                    val entry = z.nextEntry ?: break
                    if (++count > 100_000) throw IOException("the archive has too many entries")
                    var name = entry.name
                    if (name.startsWith("/") || name.contains('\\') || name.contains('\u0000')) {
                        throw IOException("an unsafe path in the archive")
                    }
                    val directory = entry.isDirectory
                    if (directory) name = name.removeSuffix("/")
                    val parts = name.split("/")
                    if (parts.size > 64) throw IOException("a path deeper than 64 levels in the archive")
                    for ((i, part) in parts.withIndex()) {
                        if (part.isEmpty() || part == "." || part == "..") throw IOException("an unsafe path in the archive")
                        val path = parts.take(i + 1).joinToString("/")
                        val dir = i < parts.size - 1 || directory
                        val previous = paths.putIfAbsent(path, dir)
                        if (previous != null && previous != dir) throw IOException("a file and a folder share a path in the archive")
                    }
                    if (!entries.add(name)) throw IOException("a duplicate entry in the archive")
                    val target = File(stage, name)
                    if (!target.canonicalPath.startsWith(prefix)) throw IOException("a path escapes the staging directory in the archive")
                    if (directory) {
                        if (z.read() != -1) throw IOException("a folder entry with data in the archive")
                        if (!target.isDirectory && !target.mkdirs()) throw IOException("cannot create ${target.path}")
                    } else {
                        target.parentFile?.let { if (!it.isDirectory && !it.mkdirs()) throw IOException("cannot create ${it.path}") }
                        if (!target.createNewFile()) throw IOException("a duplicate file in the archive")
                        var size = 0L
                        FileOutputStream(target).use { out ->
                            val buffer = ByteArray(64 * 1024)
                            while (true) {
                                val n = z.read(buffer)
                                if (n == -1) break
                                size += n
                                total += n
                                if (size > fileLimit || total > totalLimit) throw IOException("the archive is over the size limit")
                                out.write(buffer, 0, n)
                            }
                        }
                    }
                }
            }
        }
        if (count == 0) throw IOException("the archive has no entries")
        return ModStore.findRomfs(stage)
    }

    /** 总量的截流：读满 totalLimit 还没到头就停（解一个改名的“无限”ZIP 时不吃满磁盘） */
    private fun bounded(source: InputStream): InputStream = object : InputStream() {
        private var read = 0L
        override fun read(): Int {
            val n = source.read()
            if (n >= 0 && ++read > totalLimit) throw IOException("the archive is over the size limit")
            return n
        }
        override fun read(b: ByteArray, off: Int, len: Int): Int {
            val n = source.read(b, off, len)
            if (n > 0 && read.let { it + n }.also { read = it } > totalLimit) throw IOException("the archive is over the size limit")
            return n
        }
        override fun close() = source.close()
    }

    private fun deleteRecursively(f: File) {
        if (f.isDirectory) f.listFiles()?.forEach { deleteRecursively(it) }
        f.delete()
    }
}
