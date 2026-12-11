package com.nx.android.feature.gamedetail

import androidx.lifecycle.SavedStateHandle
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import dagger.hilt.android.lifecycle.HiltViewModel
import com.nx.android.data.FpsTargetSettings
import com.nx.android.data.ModEntry
import com.nx.android.data.ModImport
import com.nx.android.data.ModStore
import com.nx.android.data.saves.SaveIo
import com.nx.android.domain.GameApkExportService
import com.nx.android.domain.saves.SaveRepository
import com.nx.android.domain.playback.EnvSwitchChoice
import com.nx.android.domain.playback.RunOptionsRepository
import com.nx.android.domain.playback.RunOptionsSnapshot
import javax.inject.Inject
import java.io.File
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.Job
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.launch
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.withContext

/** Only the small, restorable identity of the open detail panel belongs in its ViewModel. */
data class GameDetailUiState(
    val titleId: String? = null,
    val runOptions: RunOptionsSnapshot? = null,
    val runOptionsFailure: Throwable? = null,
    /** 帧率限制（数据包 settings.txt 的 fps_target=）：0 游戏自己的，60/30。始终显示该行 */
    val fpsTarget: Int = 0,
    /** 这局用的构建包（包记录的 built_from 文件夹名；"" = main 或旧包）：非空时管理下拉给「导出构建包」 */
    val builtCoreFolder: String = "",
    /** 模组页的状态（titleId 还没有时是 null：模组按 title ID 分目录，没有身份就没有模组） */
    val mods: ModsState? = null,
)

/** 模组页的一次快照：列表、选中、包自带 overlay 的冲突、导入的进行与失败 */
data class ModsState(
    val mods: List<ModEntry> = emptyList(),
    /** 玩家选中的模组 id；null = 关 */
    val selected: String? = null,
    /** 包的 env.txt 自己写了 DM_ROMFS_OVERLAY：选中的模组明确不套（详情页提示重启也没用） */
    val conflict: Boolean = false,
    val importing: Boolean = false,
    /** 上一次导入失败的话（成功即清） */
    val failure: String? = null,
)

@HiltViewModel
class GameDetailViewModel @Inject constructor(
    private val savedStateHandle: SavedStateHandle,
    val saveRepository: SaveRepository,
    val saveIo: SaveIo,
    private val runOptionsRepository: RunOptionsRepository,
    /** The export of a finished port as a game of its own (an APK the player installs). */
    val exportService: GameApkExportService,
    /** 那口导出状态：活儿在前台 ExportService 里跑，界面从这口看进度与结果 */
    val exportState: com.nx.android.appstate.ExportState,
    /** 导出身份（包名/作者/邮箱/描述）按 titleId 存着，弹框打开自动预填 */
    val apkMetaStore: com.nx.android.domain.ApkMetaStore,
    /** 模组库的工厂（CoreModule 提供：prefs 壳 + mods 目录，按 title ID 分目录） */
    private val modsOf: (@JvmSuppressWildcards (String) -> ModStore?),
    // Hilt 总会提供真的 AppPaths；可空 + 默认只是为了 JVM 测试能直接构造（它们不碰构建核心）
    private val paths: com.nx.android.core.storage.AppPaths? = null,
) : ViewModel() {
    private val mutableUiState = MutableStateFlow(
        GameDetailUiState(savedStateHandle[KEY_TITLE_ID]),
    )
    val uiState: StateFlow<GameDetailUiState> = mutableUiState
    private var activePack: File? = null
    private var runOptionsJob: Job? = null
    private var modStore: ModStore? = null
    private var modJob: Job? = null

    fun open(titleId: String, pack: File?) {
        val changed = mutableUiState.value.titleId != titleId
        savedStateHandle[KEY_TITLE_ID] = titleId
        activePack = pack
        modStore = if (titleId.isBlank()) null else modsOf(titleId)
        mutableUiState.value = if (changed) {
            GameDetailUiState(titleId)
        } else {
            mutableUiState.value
        }
        refreshMods()
        if (pack != null) {
            runOptionsJob?.cancel()
            runOptionsJob = viewModelScope.launch {
                val target = FpsTargetSettings.read(pack)   // 几百字节的 settings.txt，直接在调用处读（ViewModel 测试的可控调度器不覆盖真实 IO 线程）
                val core = com.nx.android.data.Configs.builtFrom(pack)
                    .let { if (it.kind == "config") it.folder else "" }   // 同一个小 JSON，一并读出
                if (mutableUiState.value.titleId == titleId) mutableUiState.value =
                    mutableUiState.value.copy(fpsTarget = target, builtCoreFolder = core)
                runCatching { runOptionsRepository.read(pack) }.fold(
                    onSuccess = { snapshot ->
                        if (mutableUiState.value.titleId == titleId) mutableUiState.value =
                            mutableUiState.value.copy(runOptions = snapshot, runOptionsFailure = null)
                    },
                    onFailure = { failure ->
                        if (failure is CancellationException) throw failure
                        if (mutableUiState.value.titleId == titleId) mutableUiState.value =
                            mutableUiState.value.copy(runOptionsFailure = failure)
                    },
                )
            }
        }
    }

    /** 「重建运行库」弹窗的数据：全部构建包（不按这局过滤）、包记录的是哪份（被删了要说）、各有没有漂移 */
    data class BuildCoreChoice(
        val configs: List<com.nx.android.data.Configs.Entry>,
        val recorded: String,          // 包记录的构建核心（"" = main 或旧包无记录）
        val recordedMissing: Boolean,  // 记录的那份已被删除
        val drifted: Set<String>,      // 漂移的构建核心（文件夹名）
    )

    suspend fun buildCoreChoice(pack: File, titleId: String): BuildCoreChoice = withContext(Dispatchers.IO) {
        val p = paths ?: return@withContext BuildCoreChoice(emptyList(), "", false, emptySet())
        val configs = com.nx.android.data.Configs.listAll(p.configs)
        val built = com.nx.android.data.Configs.builtFrom(pack)
        val recorded = if (built.kind == "config") built.folder else ""
        val drifted = configs
            .filter { com.nx.android.data.Configs.drift(java.io.File(p.configs, it.name), p.tool).isNotEmpty() }
            .map { it.name }.toSet()
        BuildCoreChoice(configs, recorded, recorded.isNotEmpty() && configs.none { it.name == recorded }, drifted)
    }

    // 构建核心的导入与删除在 设置 → 构建核心 的管理页（BuildCoresViewModel）；这里只读列表

    private val replay: EnvSwitchChoice get() = mutableUiState.value.runOptions?.replay ?: EnvSwitchChoice.FOLLOW
    private val menuButton: EnvSwitchChoice get() = mutableUiState.value.runOptions?.menuButton ?: EnvSwitchChoice.FOLLOW
    private val movieFast: EnvSwitchChoice get() = mutableUiState.value.runOptions?.movieFast ?: EnvSwitchChoice.FOLLOW
    private val externalDisplay: Boolean get() = mutableUiState.value.runOptions?.externalDisplay ?: false

    fun selectLanguage(language: String?) = updateRunOptions(language, mutableUiState.value.runOptions?.driver, replay, menuButton, movieFast, externalDisplay)

    fun selectDriver(driver: String?) = updateRunOptions(mutableUiState.value.runOptions?.language, driver, replay, menuButton, movieFast, externalDisplay)

    fun selectReplay(value: EnvSwitchChoice) = updateRunOptions(mutableUiState.value.runOptions?.language, mutableUiState.value.runOptions?.driver, value, menuButton, movieFast, externalDisplay)

    fun selectMenuButton(value: EnvSwitchChoice) = updateRunOptions(mutableUiState.value.runOptions?.language, mutableUiState.value.runOptions?.driver, replay, value, movieFast, externalDisplay)

    fun selectMovieFast(value: EnvSwitchChoice) = updateRunOptions(mutableUiState.value.runOptions?.language, mutableUiState.value.runOptions?.driver, replay, menuButton, value, externalDisplay)

    fun selectExternalDisplay(value: Boolean) = updateRunOptions(mutableUiState.value.runOptions?.language, mutableUiState.value.runOptions?.driver, replay, menuButton, movieFast, value)

    /** 帧率限制：写数据包 settings.txt 的 fps_target=，下次启动游戏生效（宿主只在启动时读一次） */
    fun selectFpsTarget(target: Int) {
        val pack = activePack ?: return
        val titleId = mutableUiState.value.titleId ?: return
        viewModelScope.launch {
            FpsTargetSettings.write(pack, target)   // 几百字节的 settings.txt，直接在调用处写（同上）
            if (mutableUiState.value.titleId == titleId) mutableUiState.value =
                mutableUiState.value.copy(fpsTarget = target)
        }
    }

    private fun updateRunOptions(language: String?, driver: String?, replay: EnvSwitchChoice,
                                  menuButton: EnvSwitchChoice, movieFast: EnvSwitchChoice, externalDisplay: Boolean) {
        val pack = activePack ?: return
        val titleId = mutableUiState.value.titleId ?: return
        runOptionsJob?.cancel()
        runOptionsJob = viewModelScope.launch {
            runCatching { runOptionsRepository.update(pack, language, driver, replay, menuButton, movieFast, externalDisplay) }.fold(
                onSuccess = { snapshot ->
                    if (mutableUiState.value.titleId == titleId) mutableUiState.value =
                        mutableUiState.value.copy(runOptions = snapshot, runOptionsFailure = null)
                },
                onFailure = { failure ->
                    if (failure is CancellationException) throw failure
                    if (mutableUiState.value.titleId == titleId) mutableUiState.value =
                        mutableUiState.value.copy(runOptionsFailure = failure)
                },
            )
        }
    }

    // ---- 模组（详情抽屉的「模组」页）：列表与选中读 data/ModStore，导入走 data/ModImport ----

    /** 选中一个模组（null = 关）；改选后重启游戏才生效，界面照实说 */
    fun selectMod(id: String?) {
        modStore?.select(id)
        refreshMods()
    }

    /** 删一个模组（选中的是它时 store 一并清了选择） */
    fun deleteMod(id: String) {
        modStore?.remove(id)
        refreshMods()
    }

    /**
     * 导入一个模组 ZIP：活儿在 IO 线程上（解压可能几百 MB），失败的话原样带回来给界面。
     * 完成后重读列表；新导入的模组不自动选中——玩家自己挑。
     */
    fun importMod(zip: File) {
        val store = modStore ?: return
        if (mutableUiState.value.mods?.importing == true) return
        updateMods { it.copy(importing = true, failure = null) }
        modJob?.cancel()
        modJob = viewModelScope.launch {
            val titleId = mutableUiState.value.titleId
            val outcome = runCatching { withContext(Dispatchers.IO) { ModImport().import(zip, store.gameDir) } }
            // 收尾段不可取消：导入可能已经把目录发布出去了，元数据（名字与 romfs 路径）必须跟上，
            // 不然下次打开就是一个「已缺失」的幽灵条目（outcome 里的取消在 NonCancellable 里照常抛）
            withContext(NonCancellable) {
                outcome.fold(
                    onSuccess = { imported -> store.add(imported.id, zip.name, imported.rel) },
                    onFailure = { failure ->
                        if (failure is CancellationException) throw failure
                    },
                )
                if (mutableUiState.value.titleId == titleId) {
                    updateMods { it.copy(importing = false, failure = outcome.exceptionOrNull()?.message) }
                    refreshMods()
                }
            }
        }
    }

    /** 只动 mods 那一块的放法（runOptions 与别的字段不动）；字段要不要清由调用方的 copy 写明 */
    private fun updateMods(transform: (ModsState) -> ModsState) {
        mutableUiState.value = mutableUiState.value.copy(mods = transform(mutableUiState.value.mods ?: ModsState()))
    }

    /** 重读模组列表、选中与包自带 overlay 的冲突（列表是几条目录项，主线程上读不碍事） */
    private fun refreshMods() {
        val store = modStore ?: return
        val env = activePack?.let { File(it, "env.txt") }
        updateMods { it.copy(
            mods = store.list(),
            selected = store.selected(),
            conflict = store.packOverlayConflict(env),
        ) }
    }

    fun close(titleId: String) {
        if (mutableUiState.value.titleId != titleId) return
        runOptionsJob?.cancel()
        runOptionsJob = null
        modJob?.cancel()
        modJob = null
        modStore = null
        activePack = null
        savedStateHandle[KEY_TITLE_ID] = null
        mutableUiState.value = GameDetailUiState()
    }

    private companion object {
        const val KEY_TITLE_ID = "gameDetailTitleId"
    }
}
