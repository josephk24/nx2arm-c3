package com.nx.android.data

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import com.nx.android.core.storage.AppPaths
import java.io.File
import javax.inject.Inject
import javax.inject.Singleton

/**
 * 把玩家选中的 AI 修复包递到助手读得到的地方。
 *
 * App 只复制文件、预填一句话，不解包、不派任务——解包与判断都是助手（gamespec-import skill）的事。
 * 下载目录的 zip 从 guest 那边读不到，所以落点是 app 私有、guest 可读的 nx2a/import/。
 */
@Singleton
class GamespecImporter @Inject constructor(
    private val paths: AppPaths,
) {

    /** 复制选中的包；失败时是给玩家看的一句话。 */
    fun import(context: Context, uri: Uri): Result<File> = runCatching {
        val name = displayName(context, uri)
        val dir = File(paths.nxHome, IMPORT_DIR)
        val target = File(dir, name)
        dir.mkdirs()
        context.contentResolver.openInputStream(uri)?.use { input ->
            target.outputStream().use { output -> input.copyTo(output) }
        } ?: throw IllegalStateException("the file manager did not hand over the package")
        target
    }

    private fun displayName(context: Context, uri: Uri): String {
        val raw = context.contentResolver.query(
            uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null,
        )?.use { cursor ->
            if (cursor.moveToFirst()) {
                val index = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                if (index >= 0) cursor.getString(index) else null
            } else null
        }?.takeIf { it.isNotBlank() } ?: uri.lastPathSegment.orEmpty()
        return sanitizeName(raw)
    }

    internal companion object {
        const val IMPORT_DIR = "import"

        /** 名字只取最后一段：文件管理器给什么都不能变成路径。 */
        internal fun sanitizeName(raw: String?): String {
            val base = raw.orEmpty().substringAfterLast('/').substringAfterLast('\\')
                .replace("..", "")
                .take(80)
                .ifBlank { "ai-fix-package.zip" }
            return if (base.endsWith(".zip", ignoreCase = true)) base else "$base.zip"
        }
    }
}
