package com.nx.android.game

import java.io.File
import java.nio.file.AtomicMoveNotSupportedException
import java.nio.file.Files
import java.nio.file.StandardCopyOption

/**
 * 插帧 DLL 的共享副本：玩家在一个游戏里导入成功后，App 把同一份 DLL 另存一份；
 * 之后启动游戏时，数据包里没有 DLL 的自动补进一份，不用再进一次文件选择器。
 * 包内已有 DLL 一律不动——按游戏覆盖是特性：想给某个游戏换新版本，就在那个游戏里重新导入。
 *
 * 这里只做摆放与廉价检查（存在、大小、MZ 头）；完整的 LSFG 着色器校验由宿主加载时执行，
 * 不合格走既有的「DLL 不可用」回退，游戏本身不受影响。
 */
object SharedLossless {

    const val FILE_NAME = "Lossless.dll"
    private const val MAX_BYTES = 32L * 1024 * 1024   // 与导入的大小上限一致
    private const val MIN_BYTES = 64L

    /** 共享副本的路径：baseDir 是 App 的外部文件目录（不可用时调用方退回 filesDir）。 */
    fun storeFile(baseDir: File): File = File(baseDir, FILE_NAME)

    /** 廉价检查：像个 DLL 才碰它；完整的着色器校验在宿主加载时。 */
    fun looksValid(file: File): Boolean {
        if (!file.isFile || file.length() !in MIN_BYTES..MAX_BYTES) return false
        return try {
            file.inputStream().use { it.read() == 'M'.code && it.read() == 'Z'.code }
        } catch (e: Exception) {
            false
        }
    }

    /**
     * 导入成功后调用：把刚发布进包内的 DLL 原子发布为共享副本。
     * 失败保留旧共享副本、不留半成品；返回是否写入。
     */
    fun store(storeFile: File, dll: File): Boolean {
        if (!looksValid(dll)) return false
        val dir = storeFile.parentFile ?: return false
        return try {
            publish(dir, dll, storeFile)
            true
        } catch (e: Exception) {
            false
        }
    }

    /**
     * 启动前只补缺：包内没有 DLL 且共享副本像样，就把共享副本原子补进包内。
     * 已有不动；返回是否补了。
     */
    fun fillIfMissing(packDir: File, storeFile: File): Boolean {
        val target = File(packDir, FILE_NAME)
        if (target.exists()) return false
        if (!looksValid(storeFile)) return false
        return try {
            publish(packDir, storeFile, target)
            true
        } catch (e: Exception) {
            false
        }
    }

    /** 同目录临时文件 + 原子改名（与导入的发布同一套）；文件系统不支持原子改名时退回普通改名。 */
    private fun publish(dir: File, source: File, target: File) {
        val tmp = File.createTempFile(".lossless-shared-", ".tmp", dir)
        try {
            source.inputStream().use { input ->
                Files.copy(input, tmp.toPath(), StandardCopyOption.REPLACE_EXISTING)
            }
            try {
                Files.move(tmp.toPath(), target.toPath(),
                    StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
            } catch (e: AtomicMoveNotSupportedException) {
                Files.move(tmp.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING)
            }
        } finally {
            tmp.delete()
        }
    }
}
