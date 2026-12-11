package com.nx.android.data

import android.content.Context
import android.net.Uri
import com.nx.android.core.storage.AppPaths
import com.nx.android.domain.environment.GuestProcessLauncher
import org.json.JSONObject
import java.io.File
import java.util.zip.ZipFile
import javax.inject.Inject
import javax.inject.Singleton

/**
 * 导入构建核心：玩家选中的配置档案包（zip，manifest.json 在根）先复制进 guest 读得到的
 * import/ 暂存（与 AI 修复包同一个落点），再在环境里跑 config_unpack.py——校验、并存，
 * 不合并、不覆盖，取消或失败零残留。
 *
 * 包格式靠 zip 根有没有 manifest.json 分辨：修复包（gamespec）没有它，那条路走 AI 助手。
 */
@Singleton
class ConfigImporter @Inject constructor(
    private val paths: AppPaths,
    private val guest: GuestProcessLauncher,
    private val staging: GamespecImporter,
) {

    /** 一次导入的结果：result = parked（并存落成新配置）/ same（本机已有内容相同的，没动） */
    data class Imported(val game: String, val result: String, val config: String, val title: String)

    /** zip 根有 manifest.json 才是配置档案包（修复包的根是 files/ 或 <tid>/ 包装） */
    fun isConfigPackage(zip: File): Boolean = runCatching {
        ZipFile(zip).use { zf -> zf.getEntry("manifest.json") != null }
    }.getOrDefault(false)

    /** 复制选中的包并在环境里跑导入器；失败返回一句话（给玩家看的） */
    suspend fun import(context: Context, uri: Uri): Result<Imported> {
        val zip = staging.import(context, uri).getOrElse { return Result.failure(it) }
        if (!isConfigPackage(zip)) {
            zip.delete()   // 不是配置包：不留暂存（修复包该走助手面板那条路）
            return Result.failure(IllegalArgumentException("not a config package"))
        }
        return runCatching {
            val script = File(File(paths.tool, "tools"), "config_unpack.py")
            if (!script.isFile) throw IllegalStateException("the importer is not on this phone")
            val process = guest.guest(listOf(script.absolutePath, zip.absolutePath, "--json"))
            val output = process.inputStream.bufferedReader().readText()
            val code = process.waitFor()
            if (code != 0) {
                throw IllegalStateException(
                    output.lineSequence().map { it.trim() }.filter { it.isNotEmpty() }.lastOrNull()
                        ?: "the importer exited with code $code")
            }
            val json = JSONObject(output.trim())
            Imported(
                game = json.optString("game", ""),
                result = json.optString("result", ""),
                config = json.optString("config", ""),
                title = json.optString("title", ""),
            )
        }
    }
}
