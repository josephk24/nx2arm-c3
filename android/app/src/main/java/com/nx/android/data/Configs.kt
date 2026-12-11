package com.nx.android.data

import com.nx.android.domain.PortablePack
import org.json.JSONObject
import java.io.File
import java.security.MessageDigest

/**
 * 构建配置（configs/ 下的一个文件夹）在 App 侧的读法：列出、读包记录、漂移检查、删除。
 * 全是纯文件读取（清单是 JSON，摘要就是 sha256），不起 guest 进程——构建页与重建弹窗都要随点随开。
 *
 * 文件夹形态（见 device-build-configs）：configs/<title ID>--<标签>/，里面 manifest.json
 * （标题、描述、逐文件 sha256、overlay 路径的基线摘要）、profile/、overlay/。
 */
object Configs {

    /** 配置档案的发布站（游戏列表、单配置下载）；构建页与管理页都链到它 */
    const val PACKAGES_URL = "https://zfitness.github.io/nx2a-config-packages/"

    /** 配置仓库（玩家提交自己修好的构建包的地方） */
    const val PACKAGES_REPO_URL = "https://github.com/zFitness/nx2a-config-packages"

    /** 一个构建配置：文件夹名是身份，标题与描述是给人看的 */
    data class Entry(
        val name: String,        // 文件夹名（<tid>--<标签>）
        val title: String,       // 清单的标题（导入的默认是导入时间）
        val description: String, // 清单的描述（可为空）
        val digest: String,      // 内容指纹（逐文件摘要算出）
        val porter: Boolean,     // 改了移植器本身（overlay 里有 porter/ 文件）：构建会跑配置里的 porter
        val base: String,        // 适配的 app 版本（清单的 base_code_version，如 0.4.1@99c66f25；"" = 没标）
        val game: String,        // 清单的 game（title ID）
        val gameName: String,    // 游戏名（name_zh 优先，其次 name_en；老清单没有就是 ""）
    )

    /** 数据包的 built_from：这包是从哪份配置（或 main）构建的 */
    data class BuiltFrom(val kind: String, val folder: String, val title: String)

    private const val MANIFEST = "manifest.json"
    private val SCHEMAS = setOf("nx2a.config.v1", "nx2a.config.v2")

    /** 某个游戏的全部配置，新的在前（文件夹名以时间戳结尾，倒序即最新） */
    fun list(configsDir: File, titleId: String): List<Entry> {
        val prefix = "$titleId--"
        return (configsDir.listFiles() ?: emptyArray())
            .filter { it.isDirectory && it.name.startsWith(prefix) }
            .sortedByDescending { it.name }
            .mapNotNull { entry(it) }
    }

    /** 全部游戏的全部配置（设置的管理页用）：按游戏名、再按新的在前 */
    fun listAll(configsDir: File): List<Entry> =
        (configsDir.listFiles() ?: emptyArray())
            .filter { it.isDirectory && it.name.contains("--") }
            .mapNotNull { entry(it) }
            .sortedWith(compareBy<Entry> { it.gameName.ifEmpty { it.game } }.thenByDescending { it.name })

    private fun entry(folder: File): Entry? {
        val man = readManifest(folder) ?: return null
        val files = man.optJSONObject("files")
        return Entry(
            name = folder.name,
            title = man.optString("title", folder.name),
            description = man.optString("description", ""),
            digest = digestOf(man),
            porter = files?.keys()?.asSequence()?.any { it.startsWith("overlay/porter/") } == true,
            base = man.optString("base_code_version", ""),
            game = man.optString("game", ""),
            gameName = man.optString("name_zh").ifEmpty { man.optString("name_en") },
        )
    }

    /** 数据包记录的那一份：没有记录（旧包）或记的是 main，都返回 kind = 对应值 */
    fun builtFrom(pack: File): BuiltFrom = runCatching {
        val man = JSONObject(File(pack, PortablePack.MANIFEST).readText())
        val built = man.optJSONObject("built_from") ?: return@runCatching BuiltFrom("", "", "")
        BuiltFrom(
            kind = built.optString("kind", ""),
            folder = built.optString("folder", ""),
            title = built.optString("title", ""),
        )
    }.getOrDefault(BuiltFrom("", "", ""))

    /**
     * 漂移：配置 overlay 覆盖的共享文件，自它记录 exact 基线以来被 APK 更新动过——这份配置可能不再适合新代码。
     * exact 基线：树文件消失或摘要变了算漂移；absent（overlay 新增文件）只在树凭空长出同路径文件时算
     * （新增开始遮挡真实树文件）；unknown（老包没有 orig，见 unknownBases）永远不算。
     * 纯档案表（没有 overlay）的配置永远不会漂移。v1 清单的纯摘要字符串按 exact 读（空串 = absent）。
     */
    fun drift(configFolder: File, toolDir: File): List<String> {
        val man = readManifest(configFolder) ?: return emptyList()
        val refs = man.optJSONObject("base_refs") ?: return emptyList()
        return refs.keys().asSequence().filter { path ->
            val (state, digest) = baseRef(refs, path)
            val target = File(toolDir, path)
            when (state) {
                "exact" -> !target.isFile || sha256(target) != digest
                // overlay 新增的文件（树里本来没有，合法）：树后来凭空长出同路径文件才算漂移——
                // 新增文件开始遮挡一个真实的树文件；树仍没有它就一直不算
                "absent" -> target.isFile
                else -> false
            }
        }.toList()
    }

    /** 没有基线可比的 overlay 路径（老包没带 orig）：只进信息区，永远不进漂移告警 */
    fun unknownBases(configFolder: File): List<String> {
        val man = readManifest(configFolder) ?: return emptyList()
        val refs = man.optJSONObject("base_refs") ?: return emptyList()
        return refs.keys().asSequence().filter { baseRef(refs, it).first == "unknown" }.toList()
    }

    /** base_refs 的一项读成 (state, digest)：v2 是对象，v1 是纯摘要字符串（非空 = exact，空 = absent） */
    private fun baseRef(refs: JSONObject, path: String): Pair<String, String> {
        val v = refs.opt(path)
        return when (v) {
            is JSONObject -> v.optString("state", "unknown") to v.optString("digest", "")
            is String -> if (v.isEmpty()) "absent" to "" else "exact" to v
            else -> "unknown" to ""
        }
    }

    /** 删除一个配置文件夹（只动它自己，别的游戏、别的配置与主代码树都不受影响） */
    fun delete(configFolder: File): Boolean = configFolder.deleteRecursively()

    /**
     * 配置的适配版本与本机 app 版本是否一致（没标 base 或拿不到 app 版本时不妄断，按一致算——
     * 提示只给确知不一致的）。base 形如 0.4.1@99c66f25，app 的 versionName 形如 0.4.1-alpha03。
     */
    fun fitsApp(base: String, appVersion: String): Boolean {
        val want = base.substringBefore('@').trim()
        if (want.isEmpty() || appVersion.isBlank()) return true
        return appVersion.substringBefore('-').trim() == want
    }

    private fun readManifest(folder: File): JSONObject? = runCatching {
        val man = JSONObject(File(folder, MANIFEST).readText())
        if (man.optString("schema") in SCHEMAS) man else null
    }.getOrNull()

    /** 清单的逐文件摘要算出配置指纹（与 porter 的 config_store.digest_of 同一算法） */
    private fun digestOf(man: JSONObject): String {
        val files = man.optJSONObject("files") ?: return ""
        val h = MessageDigest.getInstance("SHA-256")
        for (path in files.keys().asSequence().sorted()) {
            h.update(path.toByteArray(Charsets.UTF_8)); h.update(0.toByte())
            h.update(files.optString(path).toByteArray(Charsets.UTF_8)); h.update(0.toByte())
        }
        return h.digest().hex()
    }

    private fun sha256(file: File): String {
        val h = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buf = ByteArray(1 shl 20)
            while (true) {
                val n = input.read(buf)
                if (n < 0) break
                h.update(buf, 0, n)
            }
        }
        return h.digest().hex()
    }

    private fun ByteArray.hex(): String = joinToString("") { "%02x".format(it.toInt() and 0xff) }
}
