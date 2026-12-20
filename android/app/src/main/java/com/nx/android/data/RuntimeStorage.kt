package com.nx.android.data

import com.nx.android.BuildConfig
import com.nx.android.core.storage.AppPaths
import com.nx.android.domain.Ported
import com.nx.android.domain.RuntimeBuildMarker
import org.json.JSONObject
import java.io.File
import javax.inject.Inject
import javax.inject.Singleton

/**
 * 运行库的统一目录（filesDir/runtimes/<title ID 小写>）：每游戏一份（构建选项编进宿主，不同选项编出来的
 * 宿主不是同一个东西）。目录里的 build.json 是构建标记——启动前的指纹比对只读它；移植、重建、旧包晋升
 * 三个写点都要更新它（标记最后写：没有标记的运行库会被判定为要重建，不会被半知半解地加载）。
 *
 * 共享存储 noexec：.so 必须落在私有目录才能被 dlopen。启动零拷贝——游戏直接加载目录里这一份。
 */
@Singleton
class RuntimeStorage @Inject constructor(private val paths: AppPaths) {

    companion object {
        const val MARKER_FILE = "build.json"

        // 宿主的正名（revision 9 的契约含新前端与新文件名）。libdmplay.so 是旧前端的库：见到即过时，
        // 不能再被装载或晋升（prepareRuntime 对它就地重建）。
        private const val HOST_FILE = "libdmhost.so"
        private const val LEGACY_HOST_FILE = "libdmplay.so"

        /** the managed hooks, beside the host (the loader's own library loads them) */
        val HOOKS = setOf("libhook_impl.so", "libmain_hook.so", "libfile_redirect_hook.so", "libgsl_alloc_hook.so")

    }

    /** the folder that holds this game's runtime (one per title ID; the ID is normalized to lowercase) */
    fun dir(titleId: String): File = File(paths.files, "runtimes/${titleId.lowercase()}")

    /** the build marker a folder carries, or null when there is none (a half-made or foreign runtime).
     *  Old markers carry a player_api_revision field: it is ignored — the app never judges a runtime by a version. */
    fun readMarker(dir: File): RuntimeBuildMarker? = try {
        val o = JSONObject(File(dir, MARKER_FILE).readText())
        RuntimeBuildMarker(
            profileH = o.optString("profile_h"),
            romfs = o.optString("romfs"),
        )
    } catch (_: Exception) {
        null
    }

    fun readMarker(titleId: String): RuntimeBuildMarker? = readMarker(dir(titleId))

    /** the host this folder's runtime loads (the file must be there: [complete] says whether it is) */
    fun hostOf(dir: File): File = File(dir, HOST_FILE)

    /** 旧前端的运行库（libdmplay.so）还在目录里就删掉：改名后它永远不可能再被装载，留着只会误导 */
    fun pruneLegacyHost(dir: File) {
        File(dir, LEGACY_HOST_FILE).delete()
    }

    /**
     * The folder holds a whole runtime: the host and the loader's hooks, nothing half in place.
     * A folder with only the pre-rename libdmplay.so is NOT complete: that library is the old front (no drawer,
     * no input), so the runtime is rebuilt rather than loaded.
     */
    fun complete(dir: File): Boolean =
        dir.isDirectory && hostOf(dir).isFile && HOOKS.all { File(dir, it).isFile }

    /**
     * The folder's runtime is one this pack can load: the marker is there (written last, so its presence says
     * the runtime is whole). Nothing version-shaped is compared: an app update leaves every runtime alone —
     * a rebuild happens only when the runtime is missing or the player asks for one.
     */
    fun matches(ported: Ported, marker: RuntimeBuildMarker?): Boolean {
        if (marker == null) return false
        // nx2arm-c3 (c3upd3): an app update brings new runtime sources (the environment is unpacked again and its stamp
        // file rewritten), but the runtime compiled before kept running the old code until a Port. A runtime built before
        // the environment's stamp is rebuilt in place at the next launch (the same rebuild as the player's: the RomFS
        // place is kept from the old build.json); afterwards build.json is newer and it loads at once again.
        val built = File(dir(ported.titleId), MARKER_FILE).lastModified()
        val envAt = File(paths.files, ".nx2a-payload").lastModified()
        if (built > 0 && envAt > 0 && built < envAt) return false
        return true
    }

    /** writes the marker into place (atomic; the marker goes in last, after the runtime's files) */
    fun writeMarker(dir: File, marker: RuntimeBuildMarker) {
        dir.mkdirs()
        val pending = File(dir, "$MARKER_FILE.part")
        pending.writeText(JSONObject().let { o ->
            o.put("profile_h", marker.profileH)
            o.put("romfs", marker.romfs)
            o.toString()
        })
        if (!pending.renameTo(File(dir, MARKER_FILE))) {
            pending.copyTo(File(dir, MARKER_FILE), overwrite = true)
            pending.delete()
        }
    }
}
