package com.nx.android.feature.gamedetail

import android.content.ActivityNotFoundException
import android.content.Intent
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Android
import androidx.compose.material.icons.filled.Build
import androidx.compose.material.icons.filled.KeyboardArrowDown
import androidx.compose.material.icons.filled.CleaningServices
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.DeleteForever
import androidx.compose.material.icons.filled.Description
import androidx.compose.material.icons.filled.FolderOpen
import androidx.compose.material.icons.filled.GridView
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.IosShare
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.SdCard
import androidx.compose.material.icons.filled.Tune
import androidx.compose.material.icons.filled.ViewAgenda
import androidx.compose.material.icons.outlined.VideogameAsset
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.BlurredEdgeTreatment
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.blur
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.rotate
import androidx.compose.ui.draw.scale
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.hilt.lifecycle.viewmodel.compose.hiltViewModel
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.nx.android.R
import com.nx.android.agent.ui.AgentEntry
import com.nx.android.app.GameShortcuts
import com.nx.android.appstate.LibraryState
import com.nx.android.appstate.PortState
import com.nx.android.domain.drivers.Driver
import com.nx.android.data.GameIcon
import com.nx.android.data.GameLog
import com.nx.android.ExportService
import com.nx.android.data.AdbPairing
import com.nx.android.data.ShizukuChannel
import com.nx.android.appstate.ExportState
import com.nx.android.data.LogBundle
import com.nx.android.data.SaveShare
import com.nx.android.data.StorageVolumes
import com.nx.android.domain.GameIdentity
import com.nx.android.domain.GAME_FILE_EXTENSIONS
import com.nx.android.domain.GameCleanup
import com.nx.android.domain.GameEntry
import com.nx.android.domain.GameApkExport
import com.nx.android.domain.GameStatus
import com.nx.android.domain.ChannelState
import com.nx.android.domain.ExportChannel
import com.nx.android.domain.GameApkExportService
import com.nx.android.domain.ApkMeta
import com.nx.android.domain.GameRef
import com.nx.android.domain.LibraryLogic
import com.nx.android.domain.PackMover
import com.nx.android.domain.PortablePack
import com.nx.android.domain.Ported
import com.nx.android.domain.saves.SaveRepository
import com.nx.android.domain.saves.SaveSource
import com.nx.android.domain.saves.SaveTarget
import com.nx.android.data.saves.SaveIo
import com.nx.android.domain.playback.EnvSwitchChoice
import com.nx.android.domain.playback.RunOptionsSnapshot
import com.nx.android.app.AppActions
import com.nx.android.core.ui.LocalAppLocale
import com.nx.android.core.ui.components.CapsuleButton
import com.nx.android.core.ui.components.Hint
import com.nx.android.feature.filepicker.PickerMode
import com.nx.android.feature.filepicker.PickerRequest
import com.nx.android.core.ui.components.PickRow
import com.nx.android.core.ui.components.SwitchRow
import com.nx.android.core.ui.components.QuietButton
import com.nx.android.core.ui.components.StatusDot
import com.nx.android.core.ui.components.rememberPageScroll
import com.nx.android.core.ui.components.rememberGameIcon
import com.nx.android.core.ui.components.sizeText
import com.nx.android.core.ui.nav.NavKey
import com.nx.android.core.ui.nav.OnNavKey
import com.nx.android.core.ui.failureText
import com.nx.android.core.ui.theme.NxPalette
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File


@Composable
private fun statusLabel(s: GameStatus): String = when (s) {
    GameStatus.NOT_PORTED -> stringResource(R.string.common_not_ported)
    GameStatus.PORTING -> stringResource(R.string.common_porting)
    GameStatus.DONE -> stringResource(R.string.common_done)
}

@Composable
private fun experimentalTag(ported: Ported?): String? =
    if (ported?.status == "experimental") stringResource(R.string.lib_experimental) else null

private fun versionTag(ported: Ported?): String? =
    ported?.display?.trim()?.takeIf { it.isNotEmpty() }

private enum class Removal { CACHE, DELETE, FORGET }

/** 配置抽屉的分页：概览、运行、存档、模组；管理动作仍在头部的下拉里。 */
private enum class DetailTab { OVERVIEW, RUN, SAVES, MODS }

/** 等宽下划线页签：选中的一页文字亮起并带强调色下划线；没有胶囊、没有分割线。 */
@Composable
private fun DetailTabStrip(current: DetailTab, labels: List<String>, shoulderHint: String,
                           onChange: (DetailTab) -> Unit) {
    Row(
        Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        for (tab in DetailTab.values()) {
            val selected = tab == current
            Column(
                Modifier.weight(1f).clickable { onChange(tab) },
                horizontalAlignment = Alignment.CenterHorizontally,
            ) {
                Text(
                    labels[tab.ordinal],
                    fontSize = 13.sp,
                    fontWeight = if (selected) FontWeight.Bold else FontWeight.Normal,
                    color = if (selected) NxPalette.Cream else MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.height(8.dp))
                Box(
                    Modifier.fillMaxWidth().height(2.dp)
                        .background(if (selected) NxPalette.Brand else Color.Transparent),
                )
            }
        }
        Text(shoulderHint, fontSize = 10.sp, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

/** 一次破坏性动作的请求：做什么、要删哪些东西、哪些够不着（卡不在时） */
private data class RemovalRequest(val kind: Removal, val plan: GameCleanup.Plan,
                                  val unreachable: List<File> = emptyList())

/** 导出 APK 的说明框里要说清的事：数据多大（后台统计，出来前是 null）、进哪。APK 不落任何地方。 */
private data class ApkExportPlan(
    val gameDir: String,       // 导出游戏自己的目录（数据最后搬进这里）
    val packageName: String,   // 导出游戏的包名
    val packBytes: Long? = null,   // 数据包有多大（不含散装游戏文件）
    val romfsBytes: Long? = null,  // 散装游戏文件有多大（work 里的 RomFS，或包内 RomFS 那一份）
)

/**
 * 导出 APK 失败的原因：服务给的是代码，这里翻成玩家看得懂的话。
 */
@Composable
private fun apkFailureText(failure: String?): String {
    val locale = LocalAppLocale.current
    return when (failure) {
                "no_space" -> locale.str(R.string.lib_apk_export_err_space)
        "no_romfs" -> locale.str(R.string.lib_apk_export_err_romfs)
        "no_manifest", "no_package", "no_pack" -> locale.str(R.string.lib_apk_export_err_pack)
        "build_failed", "no_font" -> locale.str(R.string.lib_apk_export_err_build)
        "no_channel" -> locale.str(R.string.lib_apk_export_err_channel)
        null, "" -> locale.str(R.string.common_error_unknown_reason)
        else -> failure
    }
}

/**
 * 移植配置面板：文件路径、状态与该游戏自己的选项，开始移植与安装也从这里走。
 * 由页面的根在最上层画（MainScreen），它的遮罩要盖住顶栏。
 */
@Composable
fun GameDetailRoute(lib: LibraryState, port: PortState,
                    e: GameEntry, installedDrivers: List<Driver>, actions: AppActions, onGoBuilds: () -> Unit,
                    onRequest: (PickerRequest) -> Unit, onClose: () -> Unit, navActive: Boolean = false,
                    onOpenAgent: () -> Unit = {}, agentVisible: Boolean = true,
                     onExportBuildCore: ((String, String) -> Unit)? = null, exportApk: Boolean = false) {
    val viewModel: GameDetailViewModel = hiltViewModel(key = "game-detail-${e.key}")
    val uiState by viewModel.uiState.collectAsStateWithLifecycle()
    LaunchedEffect(e.titleId, e.pack?.pack) { viewModel.open(e.titleId, e.pack?.pack) }
    DisposableEffect(viewModel, e.titleId) {
        onDispose { viewModel.close(e.titleId) }
    }
    // 「重建运行库」先弹构建包选择（main、全局 edge 与本游戏自己的构建包），选完才走重建那扇门
    var rebuildCoreFor by remember { mutableStateOf<Pair<File, String>?>(null) }
    rebuildCoreFor?.let { (pack, label) ->
        BuildCoreDialog(
            viewModel = viewModel, pack = pack, titleId = e.titleId,
            onConfirm = { config ->
                rebuildCoreFor = null
                actions.onRunRebuild(pack, label, config)
            },
            onDismiss = { rebuildCoreFor = null },
        )
    }
    GameDetailScreen(lib, port, e, installedDrivers, viewModel.saveRepository, viewModel.saveIo,
        viewModel.exportService, viewModel.exportState, viewModel.apkMetaStore,
        uiState, viewModel::selectLanguage, viewModel::selectDriver, viewModel::selectReplay,
        viewModel::selectFpsTarget, viewModel::selectMenuButton, viewModel::selectMovieFast,
        viewModel::selectExternalDisplay,
        viewModel::selectMod, viewModel::importMod, viewModel::deleteMod,
        actions, onGoBuilds, onRequest, onClose,
        navActive = navActive, onOpenAgent = onOpenAgent, agentVisible = agentVisible,
        onExportBuildCore = onExportBuildCore, exportApk = exportApk,
        onRebuildRequest = { pack, label -> rebuildCoreFor = pack to label })
}

@Composable
private fun GameDetailScreen(lib: LibraryState, port: PortState,
                        e: GameEntry, installedDrivers: List<Driver>, saveRepository: SaveRepository,
                        saveIo: SaveIo, exportService: GameApkExportService, exportState: ExportState,
                        apkMetaStore: com.nx.android.domain.ApkMetaStore,
                        detailState: GameDetailUiState,
                        onSelectLanguage: (String?) -> Unit, onSelectDriver: (String?) -> Unit,
                        onSelectReplay: (EnvSwitchChoice) -> Unit,
                        onSelectFpsTarget: (Int) -> Unit,
                        onSelectMenuButton: (EnvSwitchChoice) -> Unit,
                        onSelectMovieFast: (EnvSwitchChoice) -> Unit,
                        onSelectExternalDisplay: (Boolean) -> Unit,
                        onSelectMod: (String?) -> Unit, onImportMod: (File) -> Unit,
                        onDeleteMod: (String) -> Unit,
                        actions: AppActions, onGoBuilds: () -> Unit,
                        onRequest: (PickerRequest) -> Unit, onClose: () -> Unit,
                        navActive: Boolean = false, onOpenAgent: () -> Unit = {},
                        agentVisible: Boolean = true,
                        onExportBuildCore: ((String, String) -> Unit)? = null,
                        exportApk: Boolean = false,   // nx2arm-c3 (c3expapk1): opened by the start page's Export APK: straight to its two steps, and closed with them
                        onRebuildRequest: (File, String) -> Unit = { _, _ -> }) {
    val locale = LocalAppLocale.current
    val status = lib.statusOf(e)
    // Title ID：游戏的身份（还没构建过的还没有）
    val titleId = detailState.titleId ?: e.titleId
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var tab by rememberSaveable { mutableIntStateOf(DetailTab.OVERVIEW.ordinal) }
    var menuOpen by remember { mutableStateOf(false) }
    // 导出构建包：这局不是 main 构建的才给这个条目，二次确认后导出配置档案包
    var exportCoreConfirm by remember { mutableStateOf(false) }
    if (exportCoreConfirm) {
        AlertDialog(
            onDismissRequest = { exportCoreConfirm = false },
            title = { Text(locale.str(R.string.lib_export_build_core)) },
            text = {
                Text(locale.str(R.string.lib_export_build_core_confirm),
                    style = MaterialTheme.typography.bodyMedium)
            },
            confirmButton = {
                TextButton(onClick = {
                    exportCoreConfirm = false
                    if (titleId.isNotBlank()) onExportBuildCore?.invoke(titleId, detailState.builtCoreFolder)
                }) { Text(locale.str(R.string.common_export)) }
            },
            dismissButton = {
                TextButton(onClick = { exportCoreConfirm = false }) {
                    Text(locale.str(R.string.common_cancel))
                }
            },
        )
    }
    // 分页各自保留滚动位置：切回去时不从头开始
    val overviewScroll = rememberPageScroll()
    val runScroll = rememberPageScroll()
    val savesScroll = rememberPageScroll()
    val modsScroll = rememberPageScroll()
    var removal by remember { mutableStateOf<RemovalRequest?>(null) }
    // 删除存档：等玩家确认（删的是游戏自己的进度，不可恢复）
    var pendingDelete by remember { mutableStateOf(false) }
    // 可移动卡（SD 卡）上 App 自己的端口目录：插着才有
    val cardDirs = remember { StorageVolumes.removablePortsDirs(context) }
    // 搬移：等玩家确认的目标目录（null = 没有要搬的）
    var moveTarget by remember { mutableStateOf<File?>(null) }
    var choosingVolume by remember { mutableStateOf(false) }
    var moving by remember { mutableStateOf(false) }
    // 搬移进度：卡上写入很慢，玩家要看得见还在动
    var moveProgress by remember { mutableStateOf<PackMover.Progress?>(null) }
    // 删除/清缓存正在进行（遮罩挡着，不让乱点）
    var removing by remember { mutableStateOf(false) }
    // 导出：把这个移植变成一个文件夹（卡上写入很慢，玩家要看得见还在动）
    var exporting by remember { mutableStateOf(false) }
    var exportProgress by remember { mutableStateOf<PortablePack.Progress?>(null) }
    // 导出 APK：把这个移植变成一个可以自己安装的游戏。两步弹框：先通无线调试，再填身份确认构建
    var apkPlan by remember { mutableStateOf<ApkExportPlan?>(null) }
    var apkStep by remember { mutableStateOf(0) }   // 0 = 数据通道，1 = 构建确认
    var apkPackage by remember { mutableStateOf("") }
    var apkVersion by remember { mutableStateOf("1.0.0") }
    var apkAuthor by remember { mutableStateOf("") }
    var apkEmail by remember { mutableStateOf("") }
    // 通道三态（就绪 / 无线调试没开 / 未配对）：说明框打开时查一次；从设置回来（ON_RESUME）与配对完成
    // 都再查一次（null = 还在查）。查的是所选通道（无线调试或 Shizuku，见 apkUsing）。
    var apkChannel by remember { mutableStateOf<ChannelState?>(null) }
    // 所选通道：弹框开着读一次 prefs；切换在「改用」按钮处落 prefs，探测回来顺带重读
    var apkUsing by remember { mutableStateOf<ExportChannel?>(null) }
    var apkProbe by remember { mutableStateOf(0) }
    var apkAsked by remember { mutableStateOf(false) }     // nx2arm-c3 (c3expapk1): the start page's request was made
    var apkStarted by remember { mutableStateOf(false) }   // the work was handed to the service, which has not begun yet
    // 进度与结果在 exportState 那口里：活儿跑在前台 ExportService 里，App 退到后台也不死
    // 正在搬移/删除时：返回键不做事（别把进行中的动作打断，面板也别关）
    BackHandler(enabled = moving || removing || exporting || exportState.running || apkPlan != null) { }
    BackHandler(enabled = !(moving || removing || exporting || exportState.running || apkPlan != null)) { onClose() }
    // 手柄的返回键：跟系统的返回键一条路（正在搬移/删除时同样不做事）
    OnNavKey(enabled = navActive && !moving && !removing && !exporting && !exportState.running && apkPlan == null) { key ->
        when (key) {
            NavKey.Back -> onClose()
            NavKey.TabLeft -> tab = (tab + DetailTab.values().size - 1) % DetailTab.values().size
            NavKey.TabRight -> tab = (tab + 1) % DetailTab.values().size
            else -> {}
        }
    }
    // 弹框开着：从设置回来（拿到码输完、开了无线调试）自动重查通道，不用手动刷新
    val lifecycleOwner = LocalLifecycleOwner.current
    DisposableEffect(lifecycleOwner) {
        val observer = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_RESUME && apkPlan != null && apkStep == 0) apkProbe++
        }
        lifecycleOwner.lifecycle.addObserver(observer)
        onDispose { lifecycleOwner.lifecycle.removeObserver(observer) }
    }
    // 所选通道（读在后台：prefs 第一次读要进盘）
    LaunchedEffect(apkPlan, apkStep, apkProbe) {
        if (apkPlan == null || apkStep != 0) { apkUsing = null; return@LaunchedEffect }
        apkUsing = withContext(Dispatchers.IO) { exportService.usingChannel() }
    }
    // 查通道（查在后台）；配对在跑的时候不打扰
    LaunchedEffect(apkPlan, apkStep, apkProbe, AdbPairing.state) {
        if (apkPlan == null || apkStep != 0) { apkChannel = null; return@LaunchedEffect }
        if (AdbPairing.state is AdbPairing.State.Working || AdbPairing.state is AdbPairing.State.Waiting) {
            return@LaunchedEffect
        }
        if (AdbPairing.state is AdbPairing.State.Done) AdbPairing.cancel(context)
        apkChannel = null
        apkChannel = withContext(Dispatchers.IO) { exportService.channel() }
    }

    /**
     * 开始构建：源文件在就直接带过去；不在了（玩家把它挪走腾空间去了）就请他重新选一个。
     */
    fun build() {
        val src = e.source
        if (src != null) {
            lib.buildsTarget = src
            onClose()
            onGoBuilds()
        } else {
            onRequest(PickerRequest(PickerMode.FILE, GAME_FILE_EXTENSIONS, File("/storage"),
                locale.str(R.string.builds_choose_game_file),
                onPicked = { f ->
                    if (LibraryLogic.sourceMatchesTitle(f.name, e.titleId)) {
                        lib.buildsTarget = f; onClose(); onGoBuilds()
                    } else {
                        actions.onToast(locale.str(R.string.lib_source_mismatch))
                    }
                }))
        }
    }
    // 完成的移植：数据包里带着宿主写的运行日志（log.txt）
    val ported = e.pack
    // 这个游戏的包现在在哪：私有目录，还是卡上
    val packOnCard = ported?.pack?.parentFile?.let { p ->
        cardDirs.firstOrNull { it.second.absolutePath == p.absolutePath }
    }
    // 数据包里的存档（packs 的 saves/）：删包时它们会一起消失
    val packHasSaves = ported?.let {
        val s = File(it.pack, "saves")
        s.isDirectory && s.listFiles()?.isNotEmpty() == true
    } == true
    // 数据包读的是工作区里的 RomFS：工作区是游戏的一部分，清构建缓存会让它跑不起来——那种卡不摆这个按钮
    val cacheLocked = e.romfsSharedWithWorkspace

    /**
     * 破坏性动作：正在构建 / 正在运行就说清楚为什么，不能动；能动就把要删的东西算出来给确认框。
     * 清缓存不动数据包，删游戏连数据包与存档一起删——两个动作的确认框各自写清影响。
     */
    fun askRemoval(kind: Removal) {
        val blocked = lib.removalBlocked(e)
        if (blocked != null) {
            actions.onToast(locale.str(removeBlockedText(blocked)))
            return
        }
        scope.launch {
            val p = withContext(Dispatchers.IO) {
                when (kind) {
                    Removal.CACHE -> lib.planCache(e)
                    // 移出导入的包：什么都不删（那个文件夹是玩家的文件），只是把它从库里拿掉
                    Removal.FORGET -> GameCleanup.Plan(emptyList(), workspaceKnown = true)
                    else -> lib.planRemoval(e)
                }
            }
            // 卡不在时够不着的包：先说清楚（不然玩家以为全删干净了）
            val unreachable = withContext(Dispatchers.IO) { lib.unreachablePacks(e) }
            removal = RemovalRequest(kind, p, unreachable)
        }
    }

    /** 确认之后真的做 */
    fun doRemoval() {
        val req = removal ?: return
        removal = null
        removing = true
        scope.launch {
            val r = withContext(Dispatchers.IO) {
                when (req.kind) {
                    Removal.CACHE -> lib.clearCache(e)
                    Removal.FORGET -> {
                        // 只忘路径：那个文件夹里的文件原地不动
                        if (lib.forgetImported(e)) GameCleanup.Result(GameCleanup.Outcome.DONE)
                        else GameCleanup.Result(GameCleanup.Outcome.FAILED)
                    }
                    else -> lib.remove(e)
                }
            }
            removing = false
            // 游戏从库里删除：它的桌面图标置灰，点下去不再启动（清构建缓存不动桌面图标）
            if (r.outcome == GameCleanup.Outcome.DONE && (req.kind == Removal.DELETE || req.kind == Removal.FORGET)) {
                GameShortcuts.disable(context, e.titleId, locale.str(R.string.shortcut_disabled))
            }
            actions.onToast(
                when (r.outcome) {
                    GameCleanup.Outcome.DONE -> {
                        // 游戏没了，这个抽屉也就没有意义了
                        if (req.kind == Removal.DELETE || req.kind == Removal.FORGET) onClose()
                        val done = when (req.kind) {
                            Removal.CACHE -> locale.str(R.string.lib_remove_cache_done)
                            Removal.FORGET -> locale.str(R.string.lib_forget_done)
                            else -> locale.str(R.string.lib_remove_done)
                        }
                        if (r.workspaceKnown) done else locale.str(
                            if (req.kind == Removal.CACHE) R.string.lib_remove_cache_workspace_unknown
                            else R.string.lib_remove_workspace_unknown)
                    }
                    GameCleanup.Outcome.FAILED -> {
                        // 卡上那份够不着：说清楚是卡上的那一份没删成（不能只说「删除失败」）
                        val onCard = r.failed.filter { it.absolutePath.startsWith("/storage/") &&
                                                       !it.absolutePath.startsWith("/storage/emulated") }
                        if (onCard.isNotEmpty())
                            locale.str(R.string.lib_remove_failed_card, onCard.joinToString { it.absolutePath })
                        else
                            locale.str(R.string.lib_remove_failed_files, r.failed.joinToString { it.name })
                    }
                    GameCleanup.Outcome.BUSY_PORTING -> locale.str(R.string.lib_remove_busy_porting)
                    GameCleanup.Outcome.BUSY_RUNNING -> locale.str(R.string.lib_remove_busy_running)
                    GameCleanup.Outcome.BUSY_MOVING -> locale.str(R.string.lib_pack_busy_moving)
                    GameCleanup.Outcome.WORKSPACE_IN_USE -> locale.str(R.string.lib_remove_cache_workspace_in_use)
                }
            )
        }
    }

    /**
     * 搬移数据包：到可移动卡上，或者搬回内部存储。
     *
     * 正在构建 / 正在运行 / 正在搬都不能搬（说清楚为什么）；没有卡时那个动作不可用。
     * 搬完之前要确认：卡上写入很慢，拔卡就把这次搬移弄坏了。
     */
    fun askMove() {
        val blocked = lib.moveBlocked(e)
        if (blocked != null) {
            actions.onToast(locale.str(removeBlockedText(blocked)))
            return
        }
        when {
            packOnCard != null -> moveTarget = lib.internalPortsDir()          // 搬回内部存储
            cardDirs.isEmpty() -> actions.onToast(locale.str(R.string.lib_pack_no_card))
            cardDirs.size == 1 -> moveTarget = cardDirs[0].second
            else -> choosingVolume = true                                       // 多张卡：先问哪一张
        }
    }

    /** 确认之后真的搬（后台线程，卡上写入很慢） */
    fun doMove(target: File) {
        moveTarget = null
        moving = true
        moveProgress = null
        scope.launch {
            val r = withContext(Dispatchers.IO) { lib.movePack(e, target) { moveProgress = it } }
            moving = false
            moveProgress = null
            actions.onToast(
                if (r.ok) locale.str(R.string.lib_pack_moved)
                else locale.str(R.string.lib_pack_move_failed, r.failure ?: "")
            )
        }
    }

    /** 确认之后真的删存档：删掉活存档与设备存档（删掉了没有由存档那边说了算） */
    fun doDeleteSave() {
        // 存档按数据包清单里的 title id 分着（导出、导入用的是同一个）
        val id = ported?.titleId ?: titleId
        scope.launch {
            val r = saveRepository.erase(id)
            r.onSuccess { removed ->
                actions.onToast(
                    if (removed) locale.str(R.string.lib_deleted) else locale.str(R.string.lib_no_saves))
            }.onFailure {
                actions.onToast(locale.str(R.string.lib_delete_failed, failureText(locale, it)))
            }
        }
    }

    /** 真的导出（后台线程：卡上写入很慢） */
    fun doExport(target: File) {
        exporting = true
        exportProgress = null
        scope.launch {
            val r = withContext(Dispatchers.IO) { lib.exportPack(e, target) { exportProgress = it } }
            exporting = false
            exportProgress = null
            actions.onToast(
                if (r.ok) locale.str(R.string.lib_pack_export_done, r.folder)
                else locale.str(R.string.lib_pack_export_failed, r.failure ?: "")
            )
        }
    }

    /**
     * 导出：玩家选一个落点，App 把这个移植写成一个文件夹（数据包 + 散装的游戏文件）。
     *
     * 导出不动 App 里的任何东西：这个游戏照常能玩。
     */
    fun askExport() {
        onRequest(PickerRequest(PickerMode.DIR, emptySet(), File("/storage"),
            locale.str(R.string.lib_pack_export_pick),
            onPicked = { target -> doExport(target) }))
    }

    /**
     * 打开第一步（数据通道）。数据大小不在主线程数（几万个文件的 stat 会把弹框卡住）：弹框先出来显示
     * 「统计中」，后台算完回填，并把构成拆开（数据包 / 散装游戏文件），work 里的 RomFS 算没算一眼可见。
     */
    fun askExportApk() {
        val pack = e.pack ?: return
        val manifest = PortablePack.readManifest(pack.pack)
        // nx2arm-c3 (c3apkname2): a name of our own. With the plain one (org.nx2a.t<title ID>) the phone refuses the game when the original nx2Arm, whose key is
        // another, has already installed it under that very name
        val plainName = manifest?.optString("package").orEmpty()
        val packageName = if (plainName.startsWith("org.nx2a.t")) "org.nx2a.c3." + plainName.removePrefix("org.nx2a.") else plainName
        if (packageName.isEmpty()) { actions.onToast(locale.str(R.string.lib_apk_export_err_pack)); return }
        val romfs = if (pack.romfsAt.isNotEmpty()) File(pack.romfsAt) else File(pack.pack, PortablePack.ROMFS)
        if (!romfs.isDirectory) { actions.onToast(locale.str(R.string.lib_apk_export_err_romfs)); return }
        val romfsInside = romfs.parentFile?.absolutePath == pack.pack.absolutePath
        apkPlan = ApkExportPlan(
            gameDir = GameApkExport.gameFilesDir(packageName),
            packageName = packageName,
        )
        apkStep = 0
        val saved = apkMetaStore.read(e.titleId)
        apkPackage = saved?.packageName?.takeIf { it.isNotBlank() && it != plainName } ?: packageName
        apkVersion = com.nx.android.data.AppVersion.of(context).ifBlank { "1.0.0" }   // nx2arm-c3 (c3apkname1): the app's own version, so an exported game says which release made it
        apkAuthor = saved?.author?.takeIf { it.isNotBlank() } ?: "josephk24"   // (c3apkname1) the port's author, until the player writes another
        apkEmail = saved?.email.orEmpty()
        scope.launch {
            val (packBytes, romfsBytes) = withContext(Dispatchers.IO) {
                val whole = GameApkExport.treeBytes(pack.pack)
                val gameFiles = GameApkExport.treeBytes(romfs)
                if (romfsInside) (whole - gameFiles) to gameFiles   // 包内 RomFS：从包的体积里拆出来单算
                else whole to gameFiles
            }
            // 数字只回给还开着的这次导出（弹框可能已被关掉，或换了个游戏又开）
            if (apkPlan?.packageName == packageName) {
                apkPlan = apkPlan?.copy(packBytes = packBytes, romfsBytes = romfsBytes) ?: return@launch
            }
        }
    }

    /** 关掉两步弹框（配对在进行时不撤通知） */
    fun closeApkDialogs() {
        apkPlan = null
        if (AdbPairing.state !is AdbPairing.State.Working) AdbPairing.cancel(context)
    }

    /** 导出要用的游戏身份：给服务与实现的一把钥匙 */
    fun gameRef(): GameRef? {
        val pack = e.pack ?: return null
        return GameRef(e.titleId, e.label, pack.pack, pack.romfsAt)
    }

    /** 第二步确认（「安装」）：身份先存（下次预填），活儿交给前台 ExportService；后台起不了时就地跑 */
    fun doExportApk() {
        val ref = gameRef() ?: return
        // 描述写死：不多解释，跟着数据走
        val meta = ApkMeta(packageName = apkPackage.trim(), versionName = apkVersion.trim(),
            author = apkAuthor.trim(), email = apkEmail.trim(), description = "power by nx2arm")
        if (meta.packageName.isBlank()) return
        apkMetaStore.write(e.titleId, meta)
        apkMetaStore.recordUsed(e.titleId, meta.versionName)
        apkStarted = true
        apkPlan = null
        try {
            ExportService.start(context, ref, meta)
        } catch (err: Exception) {
            // 从后台起前台服务被系统拒（罕见路径）：就地跑，App 在前台时没有区别
            exportState.begin(e.label)
            scope.launch {
                val r = withContext(Dispatchers.IO) {
                    exportService.export(ref, meta, { p -> exportState.onProgress(p) }, { })
                }
                exportState.finish(r)
            }
        }
    }

    /**
     * 配对：码输进系统通知（PhantomFix 同一条路）——玩家去设置里拿码，App 退到后台也不丢，输完立即配。
     * 配好**不自动开工**：回到说明框重新查通道，主按钮亮起，玩家点了才开始。
     */
    fun startPairing() {
        AdbPairing.begin(context)
        AdbPairing.openDeveloperOptions(context)
    }

    /**
     * 通道切换（无线调试 / Shizuku）：选择落进 prefs（一次导出从头到尾走同一条），重查通道。
     * 离开无线调试时把还在跑的配对收掉——Shizuku 用不上那条通知。
     */
    fun switchChannel(c: ExportChannel) {
        if (exportService.usingChannel() == c) return
        exportService.useChannel(c)
        if (c == ExportChannel.SHIZUKU && AdbPairing.state !is AdbPairing.State.Idle) AdbPairing.cancel(context)
        apkProbe++
    }

    /** 数据再搬一次（重试）：三态各走各的——没开就去开、没配对就配、就绪直接交给前台服务 */
    fun moveAgain() {
        val r = exportState.result ?: return
        val ref = gameRef() ?: return
        scope.launch {
            val using = withContext(Dispatchers.IO) { exportService.usingChannel() }
            when (withContext(Dispatchers.IO) { exportService.channel() }) {
                ChannelState.READY -> try {
                    ExportService.startMove(context, ref, r.packageName)
                } catch (err: Exception) {
                    exportState.begin(e.label)
                    withContext(Dispatchers.IO) {
                        val moved = exportService.moveData(ref, r.packageName, { p -> exportState.onProgress(p) })
                        exportState.finish(if (moved) r.copy(ok = true, failure = null, installed = true, moved = true)
                                           else r.copy(ok = false, failure = "move_failed"))
                    }
                }
                ChannelState.OFF -> {
                    actions.onToast(locale.str(if (using == ExportChannel.SHIZUKU) R.string.lib_apk_channel_shizuku_off
                                               else R.string.lib_apk_channel_off))
                    if (using == ExportChannel.SHIZUKU) ShizukuChannel.openManager(context)
                    else AdbPairing.openDeveloperOptions(context)
                }
                ChannelState.UNPAIRED ->
                    if (using == ExportChannel.SHIZUKU) ShizukuChannel.requestPermission() else startPairing()
            }
        }
    }

    /** 游戏运行日志：宿主把它写在了数据包里（上一轮的在 log.prev.txt），打成日志包再发出去 */
    fun shareGameLog(target: Ported) {
        if (!actions.storageOk()) { actions.onToast(locale.str(R.string.lib_log_needs_storage)); return }
        val game = e.label
        val facts = GameLog.facts(game, target.titleId, target.display, target.status)
        scope.launch {
            val r = withContext(Dispatchers.IO) {
                runCatching {
                    GameLog.bundle(LogBundle.deviceText(context), game, facts, target.pack, SaveShare.packagesDir(context))
                }
            }
            r.onSuccess { bundle ->
                if (bundle == null) {
                    actions.onToast(locale.str(R.string.lib_no_runtime_log))
                } else {
                    runCatching {
                        context.startActivity(
                            Intent.createChooser(SaveShare.intent(context, bundle), locale.str(R.string.main_share_log)))
                    }.onFailure { e ->
                        actions.onToast(if (e is ActivityNotFoundException) locale.str(R.string.lib_no_receiver)
                        else locale.str(R.string.lib_share_failed, failureText(locale, e)))
                    }
                }
            }.onFailure {
                actions.onToast(locale.str(R.string.lib_log_export_failed, failureText(locale, it)))
            }
        }
    }

    // nx2arm-c3 (c3expapk1): from the start page: the steps open by themselves; closed, or the result read, the page goes too
    LaunchedEffect(exportApk) {
        if (exportApk && !apkAsked) {
            if (!exportState.running && exportState.result == null) askExportApk()
            apkAsked = true
        }
    }
    LaunchedEffect(apkAsked, apkPlan != null, apkStarted, exportState.running, exportState.result != null) {
        if (!exportApk || !apkAsked) return@LaunchedEffect
        if (exportState.running || exportState.result != null) apkStarted = false
        else if (apkPlan == null && !apkStarted) onClose()
    }

    Box(
        Modifier.fillMaxSize()
            // 遮罩：左边留出游戏自己的画面，往右渐渐暗下去接到面板（不是一块死黑）
            .background(
                Brush.horizontalGradient(
                    0f to Color.Transparent,
                    0.28f to Color(0x8C0E0E0F),
                    0.44f to Color(0xD90E0E0F),
                    1f to Color(0xF20E0E0F),
                )
            )
            .clickable { onClose() },
        contentAlignment = Alignment.CenterEnd,
    ) {
        Box(
            Modifier
                .width(460.dp)
                .fillMaxHeight()
                .background(NxPalette.Surface),
        ) {
            Column(Modifier.fillMaxSize().clickable(enabled = false) {}) {
                Column(Modifier.fillMaxWidth().padding(start = 24.dp, end = 24.dp, top = 24.dp)) {
                // 头部固定：标题与元信息；管理动作留在原来的下拉里
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    Column(Modifier.weight(1f)) {
                        Text(
                            e.label,
                            style = MaterialTheme.typography.titleLarge, maxLines = 1, overflow = TextOverflow.Ellipsis,
                        )
                        Text(
                            (listOfNotNull(titleId, versionTag(ported), statusLabel(status), experimentalTag(ported)) +
                                com.nx.android.feature.library.needsTags(lib.profileOf(titleId), ported)).joinToString("  ·  "),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                    // 管理动作仍走原来的下拉：不占一整页，页面也就不挤
                    Box {
                        QuietButton(locale.str(R.string.lib_manage), onClick = { menuOpen = !menuOpen },
                            modifier = Modifier.width(112.dp),
                            trailing = { Icon(Icons.Filled.KeyboardArrowDown, null, Modifier.size(18.dp)) })
                        DropdownMenu(expanded = menuOpen, onDismissRequest = { menuOpen = false }) {
                            // 构建入口搬到这里，抽屉里不再摆运行/构建按钮
                            DropdownMenuItem(
                                text = { Text(locale.str(R.string.lib_rebuild_port_action)) },
                                leadingIcon = { Icon(Icons.Filled.Build, null, Modifier.size(18.dp)) },
                                onClick = { menuOpen = false; build() },
                            )
                            if (status == GameStatus.DONE) {
                                DropdownMenuItem(
                                    text = { Text(locale.str(R.string.main_share_log)) },
                                    leadingIcon = { Icon(Icons.Filled.Description, null, Modifier.size(18.dp)) },
                                    onClick = {
                                        menuOpen = false
                                        val p = ported
                                        if (p == null) actions.onToast(locale.str(R.string.lib_artifact_missing))
                                        else shareGameLog(p)
                                    },
                                )
                                DropdownMenuItem(
                                    text = { Text(locale.str(R.string.lib_pin_shortcut)) },
                                    leadingIcon = { Icon(Icons.Filled.Home, null, Modifier.size(18.dp)) },
                                    onClick = { menuOpen = false; actions.onSendToDesktop(e) },
                                )
                                if (!e.isImported && (packOnCard != null || cardDirs.isNotEmpty())) {
                                    DropdownMenuItem(
                                        text = { Text(locale.str(if (packOnCard != null) R.string.lib_pack_move_back else R.string.lib_pack_move_to_card)) },
                                        leadingIcon = { Icon(Icons.Filled.SdCard, null, Modifier.size(18.dp)) },
                                        onClick = { menuOpen = false; askMove() },
                                    )
                                }
                                if (e.exportable) {
                                    DropdownMenuItem(
                                        text = { Text(locale.str(R.string.lib_pack_export_action)) },
                                        leadingIcon = { Icon(Icons.Filled.FolderOpen, null, Modifier.size(18.dp)) },
                                        onClick = { menuOpen = false; askExport() },
                                    )
                                    DropdownMenuItem(
                                        text = { Text(locale.str(R.string.lib_apk_export_action)) },
                                        leadingIcon = { Icon(Icons.Filled.Android, null, Modifier.size(18.dp)) },
                                        onClick = { menuOpen = false; askExportApk() },
                                    )
                                }
                                // 这局不是 main 构建的：把它用的构建包导成配置档案包
                                if (detailState.builtCoreFolder.isNotEmpty() && onExportBuildCore != null) {
                                    DropdownMenuItem(
                                        text = { Text(locale.str(R.string.lib_export_build_core)) },
                                        leadingIcon = { Icon(Icons.Filled.IosShare, null, Modifier.size(18.dp)) },
                                        onClick = { menuOpen = false; exportCoreConfirm = true },
                                    )
                                }
                                DropdownMenuItem(
                                    text = { Text(locale.str(R.string.lib_rebuild_runtime_action)) },
                                    leadingIcon = { Icon(Icons.Filled.Build, null, Modifier.size(18.dp)) },
                                    onClick = {
                                        menuOpen = false
                                        val p = ported
                                        if (p == null) actions.onToast(locale.str(R.string.lib_artifact_missing))
                                        else onRebuildRequest(p.pack, e.label)
                                    },
                                )
                                if (!cacheLocked && !e.isImported) {
                                    DropdownMenuItem(
                                        text = { Text(locale.str(R.string.lib_remove_cache_action)) },
                                        leadingIcon = { Icon(Icons.Filled.CleaningServices, null, Modifier.size(18.dp)) },
                                        onClick = { menuOpen = false; askRemoval(Removal.CACHE) },
                                    )
                                }
                                DropdownMenuItem(
                                    text = { Text(locale.str(R.string.lib_delete_saves), color = NxPalette.Danger) },
                                    leadingIcon = { Icon(Icons.Filled.DeleteForever, null, Modifier.size(18.dp), tint = NxPalette.Danger) },
                                    onClick = { menuOpen = false; pendingDelete = true },
                                )
                                if (e.isImported) {
                                    DropdownMenuItem(
                                        text = { Text(locale.str(R.string.lib_forget_action), color = NxPalette.Danger) },
                                        leadingIcon = { Icon(Icons.Filled.Delete, null, Modifier.size(18.dp), tint = NxPalette.Danger) },
                                        onClick = { menuOpen = false; askRemoval(Removal.FORGET) },
                                    )
                                } else {
                                    DropdownMenuItem(
                                        text = { Text(locale.str(R.string.lib_remove_action), color = NxPalette.Danger) },
                                        leadingIcon = { Icon(Icons.Filled.Delete, null, Modifier.size(18.dp), tint = NxPalette.Danger) },
                                        onClick = { menuOpen = false; askRemoval(Removal.DELETE) },
                                    )
                                }
                            } else if (e.isImported) {
                                DropdownMenuItem(
                                    text = { Text(locale.str(R.string.lib_forget_action), color = NxPalette.Danger) },
                                    leadingIcon = { Icon(Icons.Filled.Delete, null, Modifier.size(18.dp), tint = NxPalette.Danger) },
                                    onClick = { menuOpen = false; askRemoval(Removal.FORGET) },
                                )
                            } else {
                                if (!cacheLocked) {
                                    DropdownMenuItem(
                                        text = { Text(locale.str(R.string.lib_remove_cache_action)) },
                                        leadingIcon = { Icon(Icons.Filled.CleaningServices, null, Modifier.size(18.dp)) },
                                        onClick = { menuOpen = false; askRemoval(Removal.CACHE) },
                                    )
                                }
                                DropdownMenuItem(
                                    text = { Text(locale.str(R.string.lib_remove_action), color = NxPalette.Danger) },
                                    leadingIcon = { Icon(Icons.Filled.Delete, null, Modifier.size(18.dp), tint = NxPalette.Danger) },
                                    onClick = { menuOpen = false; askRemoval(Removal.DELETE) },
                                )
                            }
                        }
                    }
                }
                }
                Column(Modifier.fillMaxWidth().padding(start = 24.dp, end = 24.dp, top = 18.dp)) {
                DetailTabStrip(
                    current = DetailTab.values()[tab],
                    labels = listOf(
                        stringResource(R.string.lib_tab_overview),
                        stringResource(R.string.lib_tab_run),
                        stringResource(R.string.lib_tab_saves),
                        stringResource(R.string.lib_tab_mods),
                    ),
                    shoulderHint = stringResource(R.string.lib_tab_shoulder_hint),
                    onChange = { tab = it.ordinal },
                )
                }
                // 每个分页有自己的滚动位置，切回来时还在原处
                val contentScroll = when (DetailTab.values()[tab]) {
                    DetailTab.OVERVIEW -> overviewScroll
                    DetailTab.RUN -> runScroll
                    DetailTab.SAVES -> savesScroll
                    DetailTab.MODS -> modsScroll
                }
                Column(
                    Modifier
                        .fillMaxWidth()
                        .weight(1f)
                        .verticalScroll(contentScroll)
                        // 底部多留一截：右下角那个入口占着的地方，滚到最后一项时不被它压住
                        .padding(start = 24.dp, end = 24.dp, top = 18.dp, bottom = 90.dp),
                    verticalArrangement = Arrangement.spacedBy(14.dp),
                ) {
                    when (DetailTab.values()[tab]) {
                        DetailTab.OVERVIEW -> {
                          Column(
                            Modifier
                                .fillMaxWidth()
                                .clip(RoundedCornerShape(14.dp))
                                .background(MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.35f))
                                .padding(16.dp),
                            verticalArrangement = Arrangement.spacedBy(10.dp),
                          ) {
                            e.sourcePath?.let {
                                Hint(it, size = 11.sp)
                                if (e.source == null) Hint(locale.str(R.string.lib_source_missing), size = 11.sp)
                            }
                            e.work?.let { Hint(locale.str(R.string.lib_work_dir, it.absolutePath), size = 11.sp) }
                            when {
                                status == GameStatus.PORTING -> {
                                    Hint(locale.str(R.string.lib_porting_see_builds))
                                    Spacer(Modifier.height(6.dp))
                                    CapsuleButton(locale.str(R.string.lib_view_builds), {
                                        lib.buildsTarget = e.source ?: port.gameFile.takeIf { port.running }?.let { File(it) }
                                        onClose()
                                        onGoBuilds()
                                    }, modifier = Modifier.fillMaxWidth())
                                }
                                status == GameStatus.DONE -> {
                                    if (e.isImported) Hint(locale.str(R.string.lib_pack_imported_hint), size = 11.sp)
                                    if (ported == null) {
                                        Hint(locale.str(R.string.lib_artifact_missing_state))
                                    } else {
                                        Hint(locale.str(R.string.builds_artifact_path, ported.pack.absolutePath), size = 11.sp)
                                    }
                                }
                                else -> {
                                    if (e.isImported && ported == null) {
                                        Hint(locale.str(R.string.lib_pack_imported_unreachable), size = 11.sp)
                                    } else {
                                        Hint(if (e.work != null && e.pack == null) locale.str(R.string.lib_residual_hint)
                                             else locale.str(R.string.lib_needs_build_hint))
                                    }
                                }
                            }
                          }
                        }
                        DetailTab.RUN -> {
                            if (status == GameStatus.DONE && ported != null) {
                                RunOptions(installedDrivers, detailState.runOptions, detailState.runOptionsFailure,
                                    detailState.fpsTarget,
                                    onSelectLanguage, onSelectDriver, onSelectFpsTarget, onSelectReplay,
                                    onSelectMenuButton, onSelectMovieFast,
                                    detailState.runOptions?.externalDisplay ?: false, onSelectExternalDisplay)
                            } else {
                                Hint(locale.str(R.string.lib_run_options_unavailable), size = 11.sp)
                            }
                        }
                        DetailTab.SAVES -> {
                            if (ported != null) {
                                SaveRows(ported, e.label, saveRepository, saveIo, actions.onToast,
                                    showHeading = false)
                            } else {
                                Hint(locale.str(R.string.lib_saves_unavailable), size = 11.sp)
                            }
                        }
                        DetailTab.MODS -> {
                            if (titleId.isBlank()) {
                                Hint(locale.str(R.string.lib_mods_unavailable), size = 11.sp)
                            } else {
                                detailState.mods?.let { mods ->
                                    ModRows(mods,
                                        onSelect = onSelectMod,
                                        onImport = {
                                            onRequest(PickerRequest(PickerMode.FILE, setOf("zip"), File("/storage"),
                                                locale.str(R.string.lib_mods_import),
                                                onPicked = { f -> onImportMod(f) }))
                                        },
                                        onDelete = onDeleteMod)
                                }
                            }
                        }
                    }
                }
            }
            // 助手的入口：贴在面板自己的右下角，不拖（面板盖住了页面的那一角，入口得由面板带）
            Box(Modifier.align(Alignment.BottomEnd).padding(24.dp)) {
                if (agentVisible) {
                    AgentEntry(onClick = onOpenAgent)
                }
            }
        }
    }

    // 删除存档的确认框：写明后果（不可恢复），并指向导出入口
    if (pendingDelete) {
        AlertDialog(
            onDismissRequest = { pendingDelete = false },
            title = { Text(locale.str(R.string.lib_delete_confirm)) },
            text = { Text(locale.str(R.string.lib_delete_confirm_body), style = MaterialTheme.typography.bodyMedium) },
            confirmButton = {
                TextButton(onClick = { pendingDelete = false; doDeleteSave() }) {
                    Text(locale.str(R.string.lib_delete_saves), color = NxPalette.Danger)
                }
            },
            dismissButton = {
                TextButton(onClick = { pendingDelete = false }) { Text(locale.str(R.string.common_cancel)) }
            },
        )
    }

    // 搬移的确认框：写明后果（拔卡后不能玩、卸载会连同删掉它）
    moveTarget?.let { target ->
        AlertDialog(
            onDismissRequest = { moveTarget = null },
            title = { Text(locale.str(if (packOnCard != null) R.string.lib_pack_move_back_title else R.string.lib_pack_move_title)) },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(
                        locale.str(if (packOnCard != null) R.string.lib_pack_move_back_text else R.string.lib_pack_move_text),
                        style = MaterialTheme.typography.bodyMedium,
                    )
                    Text("· ${target.absolutePath}", style = MaterialTheme.typography.bodySmall,
                         color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            },
            confirmButton = {
                TextButton(onClick = { doMove(target) }) {
                    Text(locale.str(R.string.lib_pack_move_confirm))
                }
            },
            dismissButton = {
                TextButton(onClick = { moveTarget = null }) {
                    Text(locale.str(R.string.common_cancel))
                }
            },
        )
    }

    // 多张卡：问搬到哪一张
    if (choosingVolume) {
        AlertDialog(
            onDismissRequest = { choosingVolume = false },
            title = { Text(locale.str(R.string.lib_pack_choose_volume_title)) },
            text = {
                Column {
                    cardDirs.forEach { (name, dir) ->
                        TextButton(
                            onClick = { choosingVolume = false; moveTarget = dir },
                            modifier = Modifier.fillMaxWidth(),
                        ) { Text(name) }
                    }
                }
            },
            confirmButton = {
                TextButton(onClick = { choosingVolume = false }) {
                    Text(locale.str(R.string.common_cancel))
                }
            },
        )
    }

    removal?.let { req ->
        // 要删的东西，一样一行：数据包（带存档）、工作区、半成品包
        val items = req.plan.targets.map { t ->
            when (t.kind) {
                GameCleanup.Kind.PACK ->
                    if (packHasSaves) locale.str(R.string.lib_remove_item_pack_saves)
                    else locale.str(R.string.lib_remove_item_pack)
                GameCleanup.Kind.WORKSPACE -> locale.str(R.string.lib_remove_item_workspace)
                GameCleanup.Kind.PARTIAL -> locale.str(R.string.lib_remove_item_partial)
                GameCleanup.Kind.RUNTIME -> locale.str(R.string.lib_remove_item_runtime)
            }
        }
        AlertDialog(
            onDismissRequest = { removal = null },
            title = {
                Text(locale.str(when (req.kind) {
                    Removal.CACHE -> R.string.lib_remove_cache_confirm_title
                    Removal.FORGET -> R.string.lib_forget_confirm_title
                    else -> R.string.lib_remove_confirm_title
                }))
            },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(
                        when {
                            req.kind == Removal.FORGET -> locale.str(R.string.lib_forget_what)
                            req.kind == Removal.CACHE && req.plan.workspaceInUse -> locale.str(R.string.lib_remove_cache_workspace_in_use)
                            req.kind == Removal.CACHE && items.isEmpty() -> locale.str(R.string.lib_remove_cache_nothing)
                            req.kind == Removal.CACHE && status == GameStatus.DONE -> locale.str(R.string.lib_remove_cache_what_done)
                            req.kind == Removal.CACHE -> locale.str(R.string.lib_remove_cache_what_failed)
                            items.isEmpty() -> locale.str(R.string.lib_remove_what_empty)
                            status == GameStatus.DONE -> locale.str(R.string.lib_remove_what_done)
                            else -> locale.str(R.string.lib_remove_what_failed)
                        },
                        style = MaterialTheme.typography.bodyMedium,
                    )
                    items.forEach {
                        Text("· $it", style = MaterialTheme.typography.bodySmall,
                             color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                    // 移出导入的包：那个文件夹在哪，写清楚（文件留在原地）
                    if (req.kind == Removal.FORGET) {
                        e.imported?.let {
                            Text(locale.str(R.string.lib_forget_path, it.path),
                                 style = MaterialTheme.typography.bodySmall,
                                 color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                    }
                    // 卡不在：卡上那份这次删不到，先说清楚
                    if (req.unreachable.isNotEmpty()) {
                        Text(locale.str(R.string.lib_remove_unreachable_card),
                             style = MaterialTheme.typography.bodySmall,
                             color = MaterialTheme.colorScheme.onSurfaceVariant)
                        req.unreachable.forEach {
                            Text("· ${it.absolutePath}", style = MaterialTheme.typography.bodySmall,
                                 color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                    }
                }
            },
            confirmButton = {
                TextButton(onClick = { doRemoval() }) {
                    Text(locale.str(when (req.kind) {
                        Removal.CACHE -> R.string.common_clear
                        Removal.FORGET -> R.string.lib_forget_confirm_action
                        else -> R.string.common_delete
                    }),
                         color = NxPalette.Danger)
                }
            },
            dismissButton = {
                TextButton(onClick = { removal = null }) {
                    Text(locale.str(R.string.common_cancel))
                }
            },
        )
    }

    /** 导出用的卡片（同环境检查那套：scrim + 圆角卡）。整体限屏高 85%，内容区占满剩余空间并滚动，
     *  按钮钉在底部永远可见；宽度由调用方给（窄内容窄卡片）。 */
    @Composable
    fun ExportCard(title: String, maxWidth: Dp, onClose: () -> Unit,
                   content: @Composable () -> Unit, buttons: @Composable () -> Unit) {
        val maxCardHeight = (LocalConfiguration.current.screenHeightDp * 0.85f).dp
        Box(
            Modifier.fillMaxSize().background(Color(0xB30E0E0F)).clickable { onClose() },
            contentAlignment = Alignment.Center,
        ) {
            Box(
                Modifier.fillMaxWidth(0.9f).widthIn(max = maxWidth)
                    .heightIn(max = maxCardHeight)
                    .clip(RoundedCornerShape(20.dp))
                    .border(1.dp, MaterialTheme.colorScheme.outlineVariant, RoundedCornerShape(20.dp))
                    .background(NxPalette.Surface)
                    .clickable(enabled = false) {},
            ) {
                Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        Text(title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold,
                             modifier = Modifier.weight(1f))
                        QuietButton(locale.str(R.string.common_cancel), onClose)
                    }
                    HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant)
                    Column(
                        Modifier.weight(1f, fill = false).verticalScroll(rememberScrollState()),
                        verticalArrangement = Arrangement.spacedBy(10.dp),
                    ) { content() }
                    buttons()
                }
            }
        }
    }

    // 第一步：数据通道。所选通道（无线调试 / Shizuku）的三态：没开（去开）/ 未配对未授权（收码或授权）/
    // 就绪（下一步）。配好/授权不自动走——「下一步」亮起，点了才进第二步
    if (apkPlan != null && apkStep == 0) {
        val shizuku = apkUsing == ExportChannel.SHIZUKU
        // Shizuku 的「改用」按钮只在管理器装着时才有意义（服务与授权弹窗都是它的）
        val shizukuThere = remember(apkProbe) { ShizukuChannel.installed(context) }
        ExportCard(
            title = locale.str(R.string.lib_apk_channel_title),
            maxWidth = 320.dp,
            onClose = { closeApkDialogs() },
            content = {
                Text(locale.str(if (shizuku) R.string.lib_apk_channel_shizuku_body
                                else R.string.lib_apk_channel_body),
                     style = MaterialTheme.typography.bodySmall,
                     color = MaterialTheme.colorScheme.onSurfaceVariant)
                // 状态行 + 手动「刷新」（点了就重查；配对在跑时刷新不起作用）
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    when (val st = AdbPairing.state) {
                        is AdbPairing.State.Working -> Row(verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            CircularProgressIndicator(Modifier.size(16.dp), strokeWidth = 2.dp)
                            Text(st.step, style = MaterialTheme.typography.bodySmall)
                        }
                        is AdbPairing.State.Waiting -> Text(
                            locale.str(if (st.pairPort != null) R.string.phantom_waiting_port else R.string.phantom_waiting,
                                st.pairPort ?: 0),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant)
                        is AdbPairing.State.Failed -> Text(st.message,
                            style = MaterialTheme.typography.bodySmall, color = NxPalette.Danger)
                        else -> when (apkChannel) {
                            ChannelState.OFF -> Text(locale.str(if (shizuku) R.string.lib_apk_channel_shizuku_off
                                                                else R.string.lib_apk_channel_off),
                                style = MaterialTheme.typography.bodySmall, color = NxPalette.Danger)
                            ChannelState.UNPAIRED -> Text(locale.str(if (shizuku) R.string.lib_apk_channel_shizuku_unpaired
                                                                     else R.string.lib_apk_channel_unpaired),
                                style = MaterialTheme.typography.bodySmall, color = NxPalette.Danger)
                            ChannelState.READY -> Text(locale.str(R.string.lib_apk_channel_ready),
                                style = MaterialTheme.typography.bodySmall, color = NxPalette.Ready)
                            null -> Text(locale.str(R.string.lib_apk_check_channel),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                    }
                    QuietButton(locale.str(R.string.lib_apk_refresh), onClick = { apkProbe++ })
                }
                // 通道切换：装着 Shizuku 才有另一条路；在用的不摆自己的按钮
                if (apkUsing != null && (shizuku || shizukuThere)) {
                    QuietButton(locale.str(if (shizuku) R.string.lib_apk_use_wireless
                                           else R.string.lib_apk_use_shizuku),
                        onClick = { switchChannel(if (shizuku) ExportChannel.ADB else ExportChannel.SHIZUKU) })
                }
                // 重新配对只弹收码通知（码输进通知里）：这里不再摆手输表单，只提醒通知权限
                if (AdbPairing.state is AdbPairing.State.Waiting &&
                    !remember { AdbPairing.prepareNotifications(context) }) {
                    Text(locale.str(R.string.phantom_notifications_off),
                         style = MaterialTheme.typography.bodySmall, color = NxPalette.Danger)
                }
            },
            buttons = {
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                    // 重新配对：弹收码通知，同时跳到无线调试页去拿码（Shizuku 通道没有配对这回事）
                    if (!shizuku) {
                        QuietButton(locale.str(R.string.lib_apk_repair), onClick = { startPairing() },
                            enabled = AdbPairing.state !is AdbPairing.State.Working)
                    }
                    when (apkChannel) {
                        null -> CapsuleButton(locale.str(R.string.lib_apk_check_channel), onClick = {}, enabled = false)
                        ChannelState.OFF -> if (shizuku) {
                            CapsuleButton(locale.str(R.string.lib_apk_open_shizuku),
                                onClick = { ShizukuChannel.openManager(context) })
                        } else {
                            CapsuleButton(locale.str(R.string.lib_apk_open_wireless),
                                onClick = { AdbPairing.openDeveloperOptions(context) })
                        }
                        ChannelState.UNPAIRED -> if (shizuku) {
                            CapsuleButton(locale.str(R.string.lib_apk_grant),
                                onClick = { ShizukuChannel.requestPermission() })
                        } else {
                            CapsuleButton(locale.str(R.string.lib_apk_pair_first),
                                onClick = { startPairing() })
                        }
                        else -> CapsuleButton(locale.str(R.string.lib_apk_next), onClick = { apkStep = 1 })
                    }
                }
            },
        )
    }

    // 第二步：构建确认（身份预填，数据多大写明）。「安装」点了才开工
    if (apkPlan != null && apkStep == 1) {
        val plan = apkPlan ?: return
        ExportCard(
            title = locale.str(R.string.lib_apk_export_title),
            maxWidth = 400.dp,
            onClose = { closeApkDialogs() },
            content = {
                Text(
                    when {
                        plan.packBytes == null || plan.romfsBytes == null ->
                            locale.str(R.string.lib_apk_export_statting)
                        else -> locale.str(R.string.lib_apk_export_data,
                            GameApkExport.sizeText(plan.packBytes), GameApkExport.sizeText(plan.romfsBytes))
                    },
                    style = MaterialTheme.typography.bodyMedium)
                // 抽屉里选的语言与驱动原样带上（就写在数据包的 env 里）
                detailState.runOptions?.let { opt ->
                    val lang = opt.language ?: ""
                    val drv = opt.driver?.substringAfterLast('/') ?: ""
                    if (lang.isNotEmpty() || drv.isNotEmpty()) {
                        Text(locale.str(R.string.lib_apk_export_carries, lang, drv),
                             style = MaterialTheme.typography.bodySmall,
                             color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                }
                OutlinedTextField(apkPackage, { apkPackage = it.trim() }, Modifier.fillMaxWidth(), singleLine = true,
                    label = { Text(locale.str(R.string.lib_apk_field_package)) })
                // 版本（显示用）与作者/邮箱一行两列：卡片矮一截，视线也顺
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    OutlinedTextField(apkVersion, { apkVersion = it.trim() }, Modifier.weight(1f), singleLine = true,
                        label = { Text(locale.str(R.string.lib_apk_field_version)) })
                    OutlinedTextField(apkAuthor, { apkAuthor = it }, Modifier.weight(1f), singleLine = true,
                        label = { Text(locale.str(R.string.lib_apk_field_author)) })
                }
                OutlinedTextField(apkEmail, { apkEmail = it }, Modifier.fillMaxWidth(), singleLine = true,
                    label = { Text(locale.str(R.string.lib_apk_field_email)) })
                // 这个版本号导出用过：提醒一句（覆盖装没问题，玩家可能想换个号区分）
                if (apkVersion.isNotBlank() && apkVersion in apkMetaStore.usedVersions(e.titleId)) {
                    Text(locale.str(R.string.lib_apk_version_used),
                         style = MaterialTheme.typography.bodySmall, color = NxPalette.Danger)
                }
            },
            buttons = {
                Row(horizontalArrangement = Arrangement.spacedBy(10.dp), verticalAlignment = Alignment.CenterVertically) {
                    QuietButton(locale.str(R.string.common_cancel), onClick = { apkStep = 0 })
                    CapsuleButton(locale.str(R.string.lib_apk_export_confirm),
                        onClick = { doExportApk() }, enabled = apkPackage.isNotBlank())
                }
            },
        )
    }

    // 导出之后：装上了没有、数据到了没有（两件事各自能成，各自能败）
    exportState.result?.let { r ->
        AlertDialog(
            onDismissRequest = { if (!exportState.running) exportState.clear() },
            title = { Text(locale.str(when {
                r.ok -> R.string.lib_apk_export_done_title
                r.failure == "install_failed" -> R.string.lib_apk_install_failed_title
                r.failure == "move_failed" -> R.string.lib_apk_move_failed_title
                else -> R.string.lib_apk_export_failed_title
            })) },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    if (r.ok) {
                        Text(locale.str(R.string.lib_apk_export_done), style = MaterialTheme.typography.bodyMedium)
                    } else {
                        val why = r.detail?.trim()?.lineSequence()?.lastOrNull().orEmpty()
                        when (r.failure) {
                            "install_failed" -> Text(locale.str(R.string.lib_apk_export_err_install, why),
                                 style = MaterialTheme.typography.bodyMedium)
                            "move_failed" -> Text(locale.str(R.string.lib_apk_export_err_move),
                                 style = MaterialTheme.typography.bodyMedium)
                            else -> Text(locale.str(R.string.lib_apk_export_failed, apkFailureText(r.failure)),
                                 style = MaterialTheme.typography.bodyMedium)
                        }
                    }
                }
            },
            confirmButton = {
                when {
                    r.ok -> TextButton(onClick = { exportState.clear() }) {
                        Text(locale.str(R.string.common_ok))
                    }
                    r.failure == "move_failed" ->
                        TextButton(onClick = { moveAgain() }, enabled = !exportState.running) {
                            Text(locale.str(R.string.lib_apk_move_again))
                        }
                    else -> TextButton(onClick = { exportState.clear() }) {
                        // 安装失败：没有「搬数据」可给（游戏没装上），关掉就好
                        Text(locale.str(R.string.lib_apk_close))
                    }
                }
            },
            dismissButton = {
                // 只给会重试的失败留取消；其余一个「关闭」就够，别摆两个一样的按钮
                if (r.failure == "move_failed") {
                    TextButton(onClick = { exportState.clear() }) { Text(locale.str(R.string.lib_apk_close)) }
                }
            },
        )
    }

    // 全屏遮罩：搬移/删除/导出进行中挡住整个屏幕——这些动作要一分钟上下，不能让人乱点
    if (moving || removing || exporting || exportState.running) {
        Box(
            Modifier
                .fillMaxSize()
                .background(Color(0xCC0E0E0F))
                .clickable(enabled = false) {},   // 吃掉所有点击：下面那些按钮都按不到
            contentAlignment = Alignment.Center,
        ) {
            Column(
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                if (exportState.running) {
                    // 导出跑在前台服务里：构建（没有进度可言）、安装与搬运（按已送的字节走）
                    val p = exportState.progress
                    if (p != null && p.stage != GameApkExport.Stage.BUILD) {
                        LinearProgressIndicator(
                            progress = { p.fraction },
                            modifier = Modifier.width(220.dp),
                        )
                    } else {
                        CircularProgressIndicator()
                    }
                    Text(locale.str(when (p?.stage) {
                        GameApkExport.Stage.INSTALL -> R.string.lib_apk_export_stage_install
                        GameApkExport.Stage.MOVE -> R.string.lib_apk_export_stage_move
                        else -> R.string.lib_apk_export_stage_build
                    }),
                         style = MaterialTheme.typography.bodyMedium)
                    if (p != null && p.stage == GameApkExport.Stage.MOVE) {
                        Text(locale.str(R.string.lib_apk_export_stage_move_hint),
                             style = MaterialTheme.typography.bodySmall,
                             color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                } else if (exporting) {
                    val p = exportProgress
                    if (p != null) {
                        LinearProgressIndicator(
                            progress = { p.fraction },
                            modifier = Modifier.width(220.dp),
                        )
                    } else {
                        CircularProgressIndicator()
                    }
                    Text(locale.str(R.string.lib_pack_export_working),
                         style = MaterialTheme.typography.bodyMedium)
                    p?.let {
                        Text(locale.str(R.string.lib_pack_export_progress,
                                        sizeText(it.bytes), sizeText(it.totalBytes)),
                             style = MaterialTheme.typography.bodySmall,
                             color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                } else if (moving) {
                    val p = moveProgress
                    if (p != null) {
                        LinearProgressIndicator(
                            progress = { p.fraction },
                            modifier = Modifier.width(220.dp),
                        )
                    } else {
                        CircularProgressIndicator()
                    }
                    Text(locale.str(R.string.lib_pack_moving),
                         style = MaterialTheme.typography.bodyMedium)
                    // 已搬多少 / 一共多少
                    p?.let {
                        Text(locale.str(R.string.lib_pack_move_progress,
                                        sizeText(it.bytes), sizeText(it.totalBytes)),
                             style = MaterialTheme.typography.bodySmall,
                             color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                } else {
                    CircularProgressIndicator()
                    Text(locale.str(R.string.lib_cleanup_working),
                         style = MaterialTheme.typography.bodyMedium)
                }
            }
        }
    }
}

/** 删不了的时候说清楚为什么 */
private fun removeBlockedText(outcome: GameCleanup.Outcome): Int = when (outcome) {
    GameCleanup.Outcome.BUSY_PORTING -> R.string.lib_remove_busy_porting
    GameCleanup.Outcome.BUSY_RUNNING -> R.string.lib_remove_busy_running
    GameCleanup.Outcome.BUSY_MOVING -> R.string.lib_pack_busy_moving
    else -> R.string.lib_remove_failed
}

/**
 * 运行前配置（数据包的 env.txt，下次运行生效）：游戏语言与 Vulkan 驱动，选项来自包内的清单文件。
 * 驱动有两个来源：数据包自己带的（写在 drivers.txt 里，宿主在自己旁边找它）和玩家装在 App 里的
 * （在 App 的私有目录里，按绝对路径写进 env.txt）。
 */
@Composable
private fun RunOptions(
    installed: List<Driver>,
    options: RunOptionsSnapshot?,
    failure: Throwable?,
    fpsTarget: Int,
    onSelectLanguage: (String?) -> Unit,
    onSelectDriver: (String?) -> Unit,
    onSelectFpsTarget: (Int) -> Unit,
    onSelectReplay: (EnvSwitchChoice) -> Unit,
    onSelectMenuButton: (EnvSwitchChoice) -> Unit,
    onSelectMovieFast: (EnvSwitchChoice) -> Unit,
    externalDisplay: Boolean,
    onSelectExternalDisplay: (Boolean) -> Unit,
) {
    val systemDriver = stringResource(R.string.driver_system_default)
    val follow = stringResource(R.string.lib_replay_follow)
    val switchChoices = listOf(
        "" to follow,
        "1" to stringResource(R.string.lib_replay_on),
        "0" to stringResource(R.string.lib_replay_off),
    )
    fun valueOf(choice: EnvSwitchChoice) = when (choice) {
        EnvSwitchChoice.ON -> "1"
        EnvSwitchChoice.OFF -> "0"
        EnvSwitchChoice.FOLLOW -> ""
    }
    fun choiceOf(value: String) = when (value) {
        "1" -> EnvSwitchChoice.ON
        "0" -> EnvSwitchChoice.OFF
        else -> EnvSwitchChoice.FOLLOW
    }
    if (options != null) {
        PickRow(stringResource(R.string.lib_section_language), options.languages, options.language,
            onSelect = onSelectLanguage, fallback = systemDriver)
        PickRow(stringResource(R.string.driver_section),
            options.driverChoices(installed.map { it.library.absolutePath to it.label })
                .map { (value, name) -> value to (name ?: systemDriver) }, options.driver,
            // the device's own driver is an empty value, not the absence of the row: the app keeps that choice
            // (an absent row is where the default driver goes)
            onSelect = { value -> onSelectDriver(value) }, fallback = systemDriver,
            hint = stringResource(R.string.driver_pick_hint))
        // 帧率限制：写数据包 settings.txt 的 fps_target=，下次启动生效。只有部分游戏支持（描述里说明）
        PickRow(stringResource(R.string.lib_fps_target),
            listOf("0" to stringResource(R.string.lib_fps_target_game), "60" to "60", "30" to "30"),
            fpsTarget.toString(),
            onSelect = { onSelectFpsTarget(it.toIntOrNull() ?: 0) }, fallback = stringResource(R.string.lib_fps_target_game),
            hint = stringResource(R.string.lib_fps_target_hint))
        PickRow(stringResource(R.string.lib_mt_replay), switchChoices, valueOf(options.replay),
            onSelect = { onSelectReplay(choiceOf(it)) }, fallback = follow,
            hint = stringResource(R.string.lib_mt_replay_hint))
        PickRow(stringResource(R.string.lib_menu_button), switchChoices, valueOf(options.menuButton),
            onSelect = { onSelectMenuButton(choiceOf(it)) }, fallback = follow,
            hint = stringResource(R.string.lib_menu_button_hint))
        PickRow(stringResource(R.string.lib_movie_fast), switchChoices, valueOf(options.movieFast),
            onSelect = { onSelectMovieFast(choiceOf(it)) }, fallback = follow,
            hint = stringResource(R.string.lib_movie_fast_hint))
        // 外接屏：两态开关（它没有档案值可跟随）。开了之后游戏画上插着的显示器，本机变手柄；
        // 旧运行库的游戏要先「重新构建」一次（游戏页），运行库不支持时开了也只是不开。
        SwitchRow(stringResource(R.string.drawer_external_display), options.externalDisplay,
            note = stringResource(R.string.lib_external_display_hint),
            onChange = onSelectExternalDisplay)
    } else {
        CircularProgressIndicator(modifier = Modifier.size(18.dp), strokeWidth = 2.dp)
    }
    failure?.let { Hint(failureText(LocalAppLocale.current, it), size = 11.sp) }
}

    /**
     * 存档（库页侧）：导出成一个 zip 交给系统文件管理器选地方，导入从系统文件管理器选一个 zip 换进去。
     *
     * 活存档是应用自己的文件（宿主把它挂在 filesDir/save/<titleId>），所以这里直接动它：不写请求文件，
     * 也不用等下次启动游戏。回到库页时游戏已经退出，它不再往存档里写。
     */
    @Composable
    private fun SaveRows(ported: Ported, gameName: String, repository: SaveRepository, io: SaveIo,
                         onToast: (String) -> Unit, showHeading: Boolean = true) {
        val locale = LocalAppLocale.current
        val scope = rememberCoroutineScope()
        val titleId = ported.titleId

        var busy by remember { mutableStateOf(false) }
        var note by remember { mutableStateOf("") }          // 上一次做了什么（留在面板里，不只弹一下）
        var pendingImport by remember { mutableStateOf<SaveSource?>(null) }

        fun doExport(target: SaveTarget) {
            busy = true
            scope.launch {
                val r = repository.export(titleId, gameName, target)
                busy = false
                r.onSuccess {
                    note = locale.str(R.string.lib_exported)
                    onToast(note)
                }.onFailure {
                    note = locale.str(R.string.lib_export_failed, failureText(locale, it))
                    onToast(note)
                }
            }
        }

        fun doImport(source: SaveSource) {
            busy = true
            scope.launch {
                val r = repository.import(titleId, source)
                busy = false
                r.onSuccess {
                    note = locale.str(R.string.lib_imported)
                    onToast(note)
                }.onFailure {
                    note = locale.str(R.string.lib_pack_import_failed, failureText(locale, it))
                    onToast(note)
                }
            }
        }

        // 导出：系统文件管理器（"另存为"）让玩家挑地方，包直接写进去，中间没有放包的地方
        val exportLauncher = rememberLauncherForActivityResult(
            ActivityResultContracts.CreateDocument("application/zip")) { uri ->
            if (uri != null) doExport(io.target(uri))
        }

        // 导入：系统文件管理器让玩家挑一个包（哪儿来的都行）
        val importLauncher = rememberLauncherForActivityResult(
            ActivityResultContracts.OpenDocument()) { uri ->
            if (uri == null) return@rememberLauncherForActivityResult
            val source = io.source(uri)
            val other = repository.titleIdInPackage(source.name)
            if (other != null && !other.equals(titleId, ignoreCase = true)) {
                onToast(locale.str(R.string.lib_other_games_save, other))
            } else {
                pendingImport = source
            }
        }

        if (showHeading) {
            HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.5f))
            Text(locale.str(R.string.lib_section_saves), style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
        }
        Row(horizontalArrangement = Arrangement.spacedBy(10.dp), modifier = Modifier.fillMaxWidth()) {
            QuietButton(locale.str(R.string.lib_export_saves), onClick = {
                exportLauncher.launch(repository.suggestedPackageName(titleId, gameName))
            }, modifier = Modifier.weight(1f), enabled = !busy)
            QuietButton(locale.str(R.string.lib_import_saves), onClick = {
                importLauncher.launch(arrayOf("application/zip", "application/octet-stream"))
            }, modifier = Modifier.weight(1f), enabled = !busy)
        }
        if (note.isNotEmpty()) Hint(note, size = 11.sp)

        // 换进去就是换掉现在的进度：没有备份可退，先问一遍
        pendingImport?.let { source ->
            AlertDialog(
                onDismissRequest = { pendingImport = null },
                title = { Text(locale.str(R.string.lib_import_confirm)) },
                text = { Text(locale.str(R.string.lib_import_confirm_body, source.name)) },
                confirmButton = {
                    TextButton(onClick = {
                        pendingImport = null
                        doImport(source)
                    }) { Text(locale.str(R.string.common_import), color = NxPalette.Building) }
                },
                dismissButton = { TextButton(onClick = { pendingImport = null }) { Text(locale.str(R.string.common_cancel)) } },
            )
        }
    }
