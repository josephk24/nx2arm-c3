package com.nx.android.data.library

import com.nx.android.domain.GameIdentity
import com.nx.android.domain.LibraryLogic
import com.nx.android.domain.Ported
import com.nx.android.domain.RuntimeBuildMarker
import java.io.File
import org.json.JSONObject

/**
 * What the game files and the finished data packs say about a game: its title ID, its display name, the
 * pack it was ported into. Free of Android, so the tests run on the JVM.
 */
object LibraryFileScanner {

    /** Half-written packs left by an interrupted archive operation. */
    fun partials(portsDir: File): List<File> =
        portsDir.listFiles()
            ?.filter { it.isDirectory && it.name.endsWith(".partial") }
            ?.sortedBy { it.name }
            ?: emptyList()

    /**
     * The title ID of every work folder the porter left behind: `<title ID>_build`, one per game.
     *
     * The porter names it by title ID (`pipeline.py`), so the name is the game's identity — a renamed
     * source file still finds its own workspace this way.
     */
    fun workIndex(workRoot: File): Map<String, File> {
        if (!workRoot.isDirectory) return emptyMap()
        val out = HashMap<String, File>()
        for (d in workRoot.listFiles() ?: return emptyMap()) {
            if (!d.isDirectory) continue
            val tid = GameIdentity.titleIdInWork(d.name) ?: continue
            out[tid] = d
        }
        return out
    }

    /**
     * The title ID of the work folder a build wrote during that build (the time window from..to).
     *
     * One build at a time, so there is exactly one such folder — a later build's folder is outside the
     * window and is not confused with it. Nothing in the window (the build died before creating it), or
     * more than one (should not happen), means we learn nothing.
     */
    fun workFolderIn(workRoot: File, from: Long, to: Long): String? {
        val dirs = workRoot.listFiles()?.filter { d ->
            d.isDirectory && GameIdentity.titleIdInWork(d.name) != null
        } ?: return null
        val hit = dirs.filter { it.lastModified() >= from && it.lastModified() <= to }
        return if (hit.size == 1) GameIdentity.titleIdInWork(hit[0].name) else null
    }

    /**
     * The title ID of every recognizable pack in the ports folder. A missing host does not make the
     * pack disappear: the library must keep a card so the player can rebuild or delete it.
     */
    fun outIndex(outDir: File, runtimes: File? = null): Map<String, Ported> {
        if (!outDir.isDirectory) return emptyMap()
        val out = HashMap<String, Ported>()
        for (d in outDir.listFiles() ?: return emptyMap()) {
            if (!d.isDirectory || !d.name.endsWith("-data")) continue
            portFromPack(d, runtimes)?.let {
                val id = it.titleId.uppercase()
                val chosen = LibraryLogic.preferPack(out[id], currentInternal = true, it, candidateInternal = true)
                out[id] = chosen.first
            }
        }
        return out
    }

    /**
     * The port metadata a data pack holds, or null when its manifest cannot identify a title. The host may
     * be missing (a new-format pack keeps no host: the runtime lives in the app's runtimes folder, and the
     * marker beside it says how it was built); [Ported.runnable] is the separate run-readiness check.
     *
     * [runtimes] is the app's private runtimes root: when it is given, the build marker of this game's
     * folder is read into the [Ported] (the run-readiness of a new-format pack is decided from it). The
     * pure reads (the gate's title-ID resolution) pass nothing and get none.
     */
    fun portFromPack(pack: File, runtimes: File? = null): Ported? {
        val man = try {
            JSONObject(File(pack, "nx2a-data.json").readText())
        } catch (e: Exception) {
            return null
        }
        val id = man.optString("title_id")
        if (!id.matches(Regex("[0-9A-Fa-f]{16}"))) return null
        // The host's place is a convention, not a manifest key: inside the pack at host/libdmhost.so (the
        // desktop tool's pack carries it), or in the runtime folder beside the app's runtimes (the app's layout).
        val host = File(pack, "host/libdmhost.so")
        if (!host.canonicalFile.toPath().startsWith(pack.canonicalFile.toPath())) return null
        val hostDeclared = host.isFile
        val marker = if (runtimes != null) readMarker(File(runtimes, id.lowercase())) else null
        // The profile travels with the pack (profile/<title id>/): what the game needs is read there, not from
        // the manifest. A pack without it (made before the profile travelled) falls back to the manifest's rows.
        val profile = packProfile(pack, id) ?: GameProfile(
            status = man.optString("status"),
            graphics = man.optString("graphics"),
            lan = if (man.has("lan")) man.getBoolean("lan") else false,
            requires = man.optString("requires").split(' ').filter { it.isNotEmpty() },
        )
        return Ported(pack = pack, host = host,
                      icon = File(pack, "icon.png").takeIf { it.isFile },
                      titleId = id, name = man.optString("name"),
                      status = profile.status,
                      display = man.optString("display"),
                      romfsAt = marker?.romfs?.takeIf { it.isNotEmpty() } ?: man.optString("romfs_at"),
                      graphics = profile.graphics,
                      lan = profile.lan,
                      hostDeclared = hostDeclared,
                      profileH = man.optString("profile_h"),
                      marker = marker)
    }

    /** the profile the pack carries (profile/<title id>/android.tsv), or null when it carries none */
    private fun packProfile(pack: File, id: String): GameProfile? = try {
        val text = File(pack, "profile/$id/android.tsv").takeIf { it.isFile }?.readText() ?: return null
        parseProfile(text)
    } catch (_: Exception) {
        null
    }

    /** the build marker a runtime folder carries (build.json), or null without one */
    fun readMarker(dir: File): RuntimeBuildMarker? = try {
        val o = JSONObject(File(dir, "build.json").readText())
        RuntimeBuildMarker(
            profileH = o.optString("profile_h"),
            romfs = o.optString("romfs"),
        )
    } catch (e: Exception) {
        null
    }

    /**
     * The title ID in a pack's manifest (the manifest alone: the host may be gone, and a pack without a host
     * is still a pack that has to be deleted).
     */
    fun manifestTitleId(pack: File): String? = try {
        JSONObject(File(pack, "nx2a-data.json").readText())
            .optString("title_id").takeIf { it.isNotEmpty() }
    } catch (e: Exception) {
        null
    }

    /**
     * The volume a path is on: `/storage/<卷 ID>/…` → `/storage/<卷 ID>`（the removable card's root）。
     * The card is gone when that folder is not there.
     */
    fun volumeRootOf(path: File): File? {
        val p = path.absolutePath
        if (!p.startsWith("/storage/")) return null
        val rest = p.removePrefix("/storage/")
        val id = rest.substringBefore('/')
        if (id.isEmpty()) return null
        return File("/storage/$id")
    }

}
