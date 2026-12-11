package com.nx.android.agent.runtime

import android.content.Context
import android.content.Intent
import android.net.Uri
import com.nx.android.core.storage.AppPaths
import com.nx.android.data.SaveShare
import com.nx.android.domain.UpdateVersion
import com.nx.android.domain.environment.GuestProcessLauncher
import java.io.File
import javax.inject.Inject
import javax.inject.Singleton

/**
 * 导出一局的攻关档案：在环境里跑打包器，把 zip 放进下载目录。
 *
 * 档案本身不动——导出是快照，导出完了还能继续往里记。玩家拿去提 issue 用的是这个包。
 */
@Singleton
class GamespecExporter @Inject constructor(
    private val paths: AppPaths,
    private val guest: GuestProcessLauncher,
) {

    /**
     * 导出一局用的构建包（配置档案包）：这局不是 main 构建的时候才有这个入口。
     * （旧格式的 gamespec 打包入口已随「导出AI修复包」下线：配置包就是唯一的沉淀载体。）
     *
     * @param configFolder 构建包的文件夹名（包记录的 built_from）
     */
    suspend fun exportBuildCore(context: Context, titleId: String, configFolder: String): Result<File> {
        if (configFolder.isBlank()) return Result.failure(IllegalArgumentException("no config"))
        return pack(context, titleId, "config_pack.py", listOf("--config", configFolder), "$titleId-config.zip")
    }

    /** 在环境里跑打包器，把 zip 放进下载目录（导出是快照，档案与配置本身不动） */
    private suspend fun pack(context: Context, titleId: String, tool: String,
                             extraArgs: List<String>, targetName: String): Result<File> {
        if (titleId.isBlank()) return Result.failure(IllegalArgumentException("no title id"))
        val tmp = File(paths.tmp, targetName)
        val failure = runCatching {
            val script = File(File(paths.tool, "tools"), tool)
            if (!script.isFile) return@runCatching "the packer is not on this phone"
            val process = guest.guest(listOf(script.absolutePath, "--game", titleId, "--out", tmp.absolutePath) + extraArgs)
            val output = process.inputStream.bufferedReader().readText()
            val code = process.waitFor()
            if (code != 0) {
                output.lineSequence().map { it.trim() }.filter { it.isNotEmpty() }.lastOrNull()
                    ?: "the packer exited with code $code"
            } else null
        }.getOrElse { it.message ?: "the export failed" }
        if (failure != null) return Result.failure(IllegalStateException(failure))

        // 分享出去的与下载目录里的是同一份：玩家在文件管理器里也能找到
        val dir = File(SaveShare.packagesDir(context), "gamespec")
        val target = File(dir, targetName)
        runCatching {
            dir.mkdirs()
            tmp.copyTo(target, overwrite = true)
        }.onFailure { return Result.failure(it) }
        return Result.success(target)
    }

    companion object {
        /**
         * 提 issue 的页面：玩家拿着导出的包去那里说问题。
         *
         * 直接落在「Case file」那个模板上：包、机型、版本、附件都在表单里，玩家不用自己挑模板。
         */
        const val ISSUE_URL = "${UpdateVersion.REPO_URL}/issues/new?template=case_file.yml"
    }
}

/**
 * 打开提 issue 的页面：导出成功之后把玩家送到那儿，包他自己在表单里附上。
 *
 * 没有浏览器就安静地过去——App 里没有别的路可以走到那里。
 */
fun openGamespecIssue(context: Context) {
    try {
        context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(GamespecExporter.ISSUE_URL)))
    } catch (e: Exception) {
        // 没有浏览器：App 里没有别的路可以走到那里，安静地过去
    }
}
