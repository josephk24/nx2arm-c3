package com.nx.android.feature.c3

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
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.Density
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.hilt.lifecycle.viewmodel.compose.hiltViewModel
import androidx.lifecycle.compose.LifecycleResumeEffect
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.nx.android.PatchActivity
import com.nx.android.app.AppActions
import com.nx.android.appstate.LibraryState
import com.nx.android.appstate.PortState
import com.nx.android.core.ui.elapsedSecs
import com.nx.android.data.PrefsStore
import com.nx.android.domain.GAME_FILE_EXTENSIONS
import com.nx.android.domain.drivers.DriverRepository
import com.nx.android.domain.porting.PortPhase
import com.nx.android.feature.filepicker.PickerMode
import com.nx.android.feature.filepicker.PickerRequest
import com.nx.android.feature.gamedetail.GameDetailViewModel
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File

private val BG = Color(0xFF07090C)
private val PANEL = Color(0xFF10151B)
private val LINE = Color(0xFF243039)
private val CYAN = Color(0xFF35E0FF)
private val TEXT = Color(0xFFE8F1F5)
private val DIM = Color(0xFF8A9AA6)
private val OK = Color(0xFF40D678)
private val RED = Color(0xFFFF4D4D)
private val WARN = Color(0xFFFFB84D)

/**
 * nx2arm-c3: the one start page. Setup on the left (keys, the game file, firmware, driver), the game on the
 * right (PORT with one progress line and its time, PLAY), the tools under it (saves, patch, log, ask Claude),
 * and a gear with every setting of the in-game menu (the same settings.txt), explained. nx2Arm's own pages stay behind
 * the gear's "Advanced" entry, for the cases this page does not cover.
 */
@Composable
fun C3Home(
    prefs: PrefsStore,
    port: PortState,
    library: LibraryState,
    drivers: DriverRepository,
    envReady: Boolean,
    actions: AppActions,
    onRequest: (PickerRequest) -> Unit,
    onDrivers: () -> Unit,
    onAdvanced: () -> Unit,
    onExportApk: () -> Unit = {},
) {
    val ctx = LocalContext.current
    val scope = rememberCoroutineScope()

    val entry = library.games.firstOrNull { e -> e.titleId.equals(C3Rows.TITLE_ID, true) && e.pack != null }
    val packDir: File? = entry?.pack?.pack
    // (c3beta1) English only, unless the player turned Italian on in settings.txt (italian=1): then the EN / IT chip shows
    val italOk = remember(packDir) { packDir?.let { d -> C3SettingsFile(File(d, "settings.txt")).get("italian") == 1 } == true }
    var ital by remember { mutableStateOf(italOk && prefs.bool(KEY_IT)) }
    fun t(en: String, itText: String) = if (ital) itText else en
    var gameFile by remember { mutableStateOf(prefs.str(KEY_NSP).ifEmpty { entry?.sourcePath ?: "" }) }
    val src = File(gameFile)
    val keys = prefs.keys
    val firmware = actions.firmware()

    // the driver and the saves: the game page's own view model (the same per-pack run options file)
    val detail: GameDetailViewModel = hiltViewModel()
    val detailState by detail.uiState.collectAsStateWithLifecycle()
    LaunchedEffect(packDir?.absolutePath) { if (entry != null) detail.open(entry.titleId, packDir) }
    val installed by drivers.drivers.collectAsStateWithLifecycle()
    val driverPath = detailState.runOptions?.driver
    val driverName = installed.firstOrNull { d -> d.library.absolutePath == driverPath }?.let { d -> "${d.name} ${d.version}".trim() }
        ?: if (driverPath.isNullOrEmpty()) t("System", "Sistema") else File(driverPath).parentFile?.name ?: driverPath

    var gearOpen by remember { mutableStateOf(false) }
    var driverPick by remember { mutableStateOf(false) }
    var note by remember { mutableStateOf("") }

    val exportLauncher = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri ->
        if (uri != null && entry != null) scope.launch {
            val r = detail.saveRepository.export(entry.titleId, entry.label, detail.saveIo.target(uri))
            note = if (r.isSuccess) t("Saves exported.", "Salvataggi esportati.") else t("Export failed.", "Esportazione non riuscita.")
            actions.onToast(note)
        }
    }
    var pendingImport by remember { mutableStateOf<android.net.Uri?>(null) }
    val importLauncher = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> pendingImport = uri }

    fun patch(action: String, text: String = "") = ctx.startActivity(
        Intent(ctx, PatchActivity::class.java).putExtra(PatchActivity.EXTRA_ACTION, action)
            .putExtra(PatchActivity.EXTRA_TEXT, text).putExtra(PatchActivity.EXTRA_IT, ital).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))

    // nx2arm-c3 (c3upd1): a newer patch on the fork's releases, offered once per opening
    var avail by remember { mutableStateOf<C3PatchCheck.Patch?>(null) }
    LaunchedEffect(Unit) { avail = C3PatchCheck.newest(ctx) }

    // (c3check1) counts the returns to this page: the files may have been moved meanwhile in a file manager
    var resumed by remember { mutableIntStateOf(0) }
    LifecycleResumeEffect(Unit) { resumed++; onPauseOrDispose { } }

    val running = port.running
    val failed = port.phase == PortPhase.FAILED || port.phase == PortPhase.INTERRUPTED
    val otherGame = src.isFile && C3PortFailure.otherGame(src.name)   // (c3fail2) Crysis 1's file was ported here by mistake
    val canPort = envReady && actions.storageOk() && keys.isNotBlank() && src.isFile && !otherGame && !running
    val secs = elapsedSecs(if (running) port.startedAt else 0L)

    val dens = LocalDensity.current
    CompositionLocalProvider(LocalDensity provides Density(dens.density, 1f)) {
    Box(Modifier.fillMaxSize().background(BG)) {
        Column(Modifier.fillMaxSize().padding(horizontal = 24.dp, vertical = 10.dp)) {
            // top bar: name, free space, language, gear
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text("CRYSIS 3", color = TEXT, fontSize = 22.sp, fontWeight = FontWeight.Black)
                Text("  REMASTERED · nx2Arm C3", color = CYAN, fontSize = 13.sp, fontWeight = FontWeight.Bold)
                Text("  " + com.nx.android.BuildConfig.C3_VERSION, color = DIM, fontSize = 12.sp)
                Spacer(Modifier.weight(1f))
                val free = remember(running) { ctx.filesDir.usableSpace / (1L shl 30) }
                Text(t("Free", "Liberi") + " $free GB", color = DIM, fontSize = 13.sp)
                Spacer(Modifier.width(16.dp))
                if (italOk) {
                    Chip(if (ital) "IT" else "EN") {
                        ital = !ital; prefs.put(KEY_IT, ital)
                        packDir?.let { d -> C3SettingsFile(File(d, "settings.txt")).set("lang_it", if (ital) 1 else 0) }
                    }
                    Spacer(Modifier.width(10.dp))
                }
                Chip("⚙") { gearOpen = true }
            }
            Spacer(Modifier.height(8.dp))
            avail?.let { p ->   // (c3upd1) Patch available: Apply downloads and applies it (then Run as always), Later hides it until the next opening
                Row(Modifier.fillMaxWidth().clip(RoundedCornerShape(12.dp)).background(Color(0xFF123A3A)).border(1.dp, CYAN, RoundedCornerShape(12.dp))
                    .padding(horizontal = 14.dp, vertical = 8.dp), verticalAlignment = Alignment.CenterVertically) {
                    Column(Modifier.weight(1f)) {
                        Text(t("Patch available", "Patch disponibile") + "  ·  ${p.tag}" + (if (p.date.isNotEmpty()) "  ·  ${p.date}" else ""), color = CYAN, fontSize = 15.sp, fontWeight = FontWeight.Bold)
                        if (p.notes.isNotEmpty()) Text(p.notes, color = TEXT, fontSize = 12.sp, maxLines = 2, overflow = TextOverflow.Ellipsis)
                    }
                    Spacer(Modifier.width(10.dp))
                    SmallButton(t("Apply", "Applica"), !running, Modifier.width(110.dp)) { avail = null; patch("url", "${p.url}|${p.n}") }
                    Spacer(Modifier.width(8.dp))
                    SmallButton(t("Later", "Dopo"), true, Modifier.width(90.dp)) { avail = null }
                }
                Spacer(Modifier.height(8.dp))
            }
            Row(Modifier.fillMaxSize(), horizontalArrangement = Arrangement.spacedBy(14.dp)) {
                // setup
                Panel(Modifier.weight(1f).fillMaxHeight().verticalScroll(rememberScrollState())) {
                    Heading(t("SETUP", "PREPARAZIONE"))
                    SetupRow(t("Keys", "Chiavi"), if (keys.isBlank()) t("missing", "mancanti") else File(keys).name, keys.isNotBlank(), t("Choose", "Scegli")) {
                        onRequest(PickerRequest(PickerMode.FILE, emptySet(), null, t("Choose prod.keys", "Scegli prod.keys"),
                            onPicked = { f -> actions.onSetKeys(f.path) }))
                    }
                    SetupRow(t("Game file", "File del gioco"), if (src.isFile) src.name else t("NSP / NSZ not chosen", "NSP / NSZ non scelto"), src.isFile, t("Choose", "Scegli")) {
                        onRequest(PickerRequest(PickerMode.FILE, GAME_FILE_EXTENSIONS, File("/storage"), t("Choose the game file", "Scegli il file del gioco"),
                            onPicked = { f -> gameFile = f.absolutePath; prefs.put(KEY_NSP, gameFile) }))
                    }
                    SetupRow(t("Firmware", "Firmware"), firmware.ifEmpty { t("none (optional)", "nessuno (facoltativo)") }, firmware.isNotEmpty(), t("Import", "Importa")) {
                        onRequest(PickerRequest(PickerMode.FILE, setOf("zip"), null, t("Choose the firmware zip", "Scegli lo zip del firmware"),
                            onPicked = { f -> actions.onImportFirmware(f) }))
                    }
                    SetupRow(t("Driver", "Driver"), driverName, true, t("Change", "Cambia")) { driverPick = true }
                    if (!envReady) Text(t("Preparing the tools… wait a moment.", "Preparo gli strumenti… attendi."), color = DIM, fontSize = 12.sp)
                }
                // the game
                Panel(Modifier.weight(1.25f).fillMaxHeight()) {
                    Heading(t("GAME", "GIOCO"))
                    // the screen's shape (restart-only: here, not in the game's menu)
                    var aspect by remember(packDir?.absolutePath) { mutableIntStateOf(packDir?.let { d -> C3Aspect.current(d) } ?: 0) }
                    var aspectBusy by remember { mutableStateOf(false) }
                    // (c3fail1) this part scrolls when the screen is short; the buttons under it always stay in full view
                    Column(Modifier.weight(1f).fillMaxWidth().verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(5.dp)) {
                    val status = when {
                        running -> t("Porting…", "Port in corso…")
                        failed -> t("Port failed", "Port non riuscito")
                        entry != null -> t("Ready to play", "Pronto per giocare")
                        else -> t("Not ported yet", "Port non ancora fatto")
                    }
                    Text(status, color = if (failed) RED else if (entry != null && !running) OK else TEXT, fontSize = 16.sp, fontWeight = FontWeight.Bold)
                    if (failed) {   // (c3fail1) why it stopped, on the page itself: a screenshot is enough to help
                        val why = remember(port.log, port.phase) { C3PortFailure.of(port.log, port.phase == PortPhase.INTERRUPTED) }
                        if (why.hint.isNotEmpty()) Text(t(why.hint, why.hintIt), color = TEXT, fontSize = 13.sp)
                        if (!why.known && why.line.isNotEmpty()) Text(why.line, color = RED, fontSize = 12.sp, maxLines = 5, overflow = TextOverflow.Ellipsis)
                        if (!why.known) Text(t("Press Send log and attach it to an issue on GitHub.", "Premi Invia log e allegalo a una segnalazione su GitHub."), color = DIM, fontSize = 12.sp)
                    }
                    // (c3fail2) the screen's shape works on a ported game only: shown when there is one
                    if (!failed && entry != null) Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        Text(t("Screen", "Schermo"), color = TEXT, fontSize = 14.sp, modifier = Modifier.width(80.dp))
                        C3Aspect.NAMES.forEachIndexed { i, name ->
                            Box(Modifier.clip(RoundedCornerShape(8.dp)).background(if (i == aspect) CYAN else Color.Transparent)
                                .border(1.dp, if (i == aspect) CYAN else LINE, RoundedCornerShape(8.dp))
                                .clickable(enabled = packDir != null && !aspectBusy && !running && i != aspect) {
                                    val d = packDir ?: return@clickable
                                    aspectBusy = true
                                    scope.launch {
                                        val err = withContext(Dispatchers.IO) { runCatching { C3Aspect.apply(d, i) }.getOrElse { e -> e.toString() } }
                                        aspectBusy = false
                                        if (err.isEmpty()) aspect = i else actions.onToast(err)
                                    }
                                }.padding(horizontal = 14.dp, vertical = 6.dp)) {
                                Text(name, color = if (i == aspect) BG else TEXT, fontSize = 14.sp, fontWeight = FontWeight.Bold)
                            }
                        }
                    }
                    // the port: one line and the time
                    if (running) {
                        Spacer(Modifier.height(8.dp))
                        LinearProgressIndicator(progress = { port.progress.coerceIn(0f, 1f) },
                            modifier = Modifier.fillMaxWidth().height(6.dp).clip(RoundedCornerShape(3.dp)),
                            color = CYAN, trackColor = LINE)
                        Spacer(Modifier.height(4.dp))
                        Row {
                            Text("${(port.progress * 100).toInt()}%", color = DIM, fontSize = 12.sp)
                            Spacer(Modifier.weight(1f))
                            Text("%d:%02d".format(secs / 60, secs % 60), color = DIM, fontSize = 12.sp)
                        }
                        Text(t("About 7 minutes on a Snapdragon 8 Gen 1, more on slower phones. Keep the app open.", "Circa 7 minuti su uno Snapdragon 8 Gen 1, di più sui telefoni più lenti. Tieni l'app aperta."), color = DIM, fontSize = 12.sp)
                    }
                    // (c3check1) before the first port, and after a failed one: are the files and the space there? Read again when the page comes back or a file is chosen
                    if ((entry == null || failed) && !running) {
                        val check by produceState<C3FileCheck.Result?>(null, gameFile, port.phase, resumed) {
                            value = if (!src.isFile || otherGame) null else withContext(Dispatchers.IO) {
                                runCatching { C3FileCheck.of(C3FileCheck.Dump(src.name, src.length()), C3FileCheck.list(src), ctx.filesDir.usableSpace) }.getOrNull()
                            }
                        }
                        val c = check
                        if (c == null) {
                            if (!failed) Text(t("You need the base game and update 1.3.0, both files in the same folder.", "Servono il gioco base e l'aggiornamento 1.3.0, tutti e due i file nella stessa cartella."), color = DIM, fontSize = 12.sp)
                        } else {
                            CheckRow(c.base, t("Base game", "Gioco base"), t("not found: choose the file with [0100CD3010AE2000]", "non trovato: scegli il file con [0100CD3010AE2000]"))
                            CheckRow(c.update, t("Update 1.3.0", "Aggiornamento 1.3.0"), t("not seen in this folder: put the file with [0100CD3010AE2800] here", "non visto in questa cartella: metti qui il file con [0100CD3010AE2800]"))
                            // a game already ported has its files in place: the estimate is for the first port only
                            if (entry == null) CheckRow(c.space, t("Free space", "Spazio libero") + (if (c.space) " (${c.freeGb} GB)" else ""), t("about ${c.needGb} GB needed, ${c.freeGb} GB free", "servono circa ${c.needGb} GB, liberi ${c.freeGb} GB"))
                        }
                    }
                    if (!canPort && !running) {
                        val why = when {
                            keys.isBlank() -> t("Choose the keys first.", "Scegli prima le chiavi.")
                            !src.isFile -> t("Choose the game file first.", "Scegli prima il file del gioco.")
                            otherGame -> t("This is another game's file: choose Crysis 3 Remastered.", "Questo è il file di un altro gioco: scegli Crysis 3 Remastered.")
                            !actions.storageOk() -> t("Allow file access in the settings.", "Concedi l'accesso ai file.")
                            else -> ""
                        }
                        if (why.isNotEmpty()) Text(why, color = DIM, fontSize = 12.sp, modifier = Modifier.padding(top = 6.dp))
                    }
                    }
                    Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                        if (running) BigButton(t("STOP", "FERMA"), RED, true, Modifier.weight(1f)) { actions.onCancelPort() }
                        else BigButton("PORT", CYAN, canPort, Modifier.weight(1f)) {
                            // (c3exp1) Crysis 3 has no nx2Arm profile: its own one (porter/mods/<title ID>/game.tsv) is used by the
                            // experimental port, so a fresh install must start it that way (the nx2Arm library ticks it itself)
                            actions.onStartPort(src, library.configOf(src).copy(experimental = true))
                        }
                        BigButton(t("PLAY", "GIOCA"), OK, entry != null && !running, Modifier.weight(1.4f)) {
                            entry?.pack?.let { p ->
                                // a new port writes 20:9 again: the chosen shape goes back in first (same places, nothing if 20:9)
                                scope.launch {
                                    if (aspect != 0) withContext(Dispatchers.IO) { runCatching { C3Aspect.apply(p.pack, aspect) } }
                                    actions.onRun(p.pack, entry.label)
                                }
                            }
                        }
                    }
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        SmallButton(t("Export saves", "Esporta salvataggi"), entry != null, Modifier.weight(1f)) {
                            entry?.let { e -> exportLauncher.launch(detail.saveRepository.suggestedPackageName(e.titleId, e.label)) }
                        }
                        SmallButton(t("Import saves", "Importa salvataggi"), entry != null, Modifier.weight(1f)) {
                            importLauncher.launch(arrayOf("application/zip", "application/octet-stream"))
                        }
                    }
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        // the manual zip picker is for the maintainer's tester build only; the public build keeps the "Patch available" banner above
                        if (com.nx.android.BuildConfig.WITH_PATCH) SmallButton(t("Apply patch", "Applica patch"), true, Modifier.weight(1f)) { patch("pick") }
                        // (c3expapk1) the ported game as an app of its own on this phone (nx2Arm's Export APK)
                        SmallButton(t("Export APK", "Esporta APK"), entry != null && !running, Modifier.weight(1f)) { onExportApk() }
                        SmallButton(t("Send log", "Invia log"), true, Modifier.weight(1f)) {
                            // (c3fail1) the failed port's own log: PortState clears buildId when the port ends, so the newest record is the one to send
                            val last = port.history.firstOrNull()
                            if (failed && last != null && last.id.isNotEmpty() && last.logAvailable) actions.onShareBuildLog(last.id) else patch("send")
                        }
                    }
                    if (note.isNotEmpty()) Text(note, color = DIM, fontSize = 12.sp, modifier = Modifier.padding(top = 4.dp))
                }
            }
        }

        if (gearOpen) {
            BackHandler { gearOpen = false }
            C3Gear(ital, packDir, onAdvanced = { gearOpen = false; onAdvanced() }) { gearOpen = false }   // (c3adv1) ADVANCED back: nx2Arm's own library, the other games (Crysis 1)
        }
    }
    }

    if (driverPick) {
        AlertDialog(onDismissRequest = { driverPick = false },
            title = { Text(t("Driver", "Driver")) },
            text = {
                Column(Modifier.verticalScroll(rememberScrollState())) {
                    DialogChoice(t("System", "Sistema"), driverPath.isNullOrEmpty()) { detail.selectDriver(""); driverPick = false }
                    installed.forEach { d ->
                        DialogChoice("${d.name} ${d.version}".trim(), d.library.absolutePath == driverPath) {
                            detail.selectDriver(d.library.absolutePath); driverPick = false
                        }
                    }
                    Text(t("Takes effect at the next start.", "Vale dal prossimo avvio."), color = DIM, fontSize = 12.sp)
                }
            },
            confirmButton = { TextButton(onClick = { driverPick = false; onDrivers() }) { Text(t("Install a driver", "Installa un driver")) } },
            dismissButton = { TextButton(onClick = { driverPick = false }) { Text(t("Close", "Chiudi")) } },
        )
    }

    pendingImport?.let { uri ->
        AlertDialog(onDismissRequest = { pendingImport = null },
            title = { Text(t("Replace the saves?", "Sostituire i salvataggi?")) },
            text = { Text(t("The current progress is replaced by the chosen file.", "I progressi attuali vengono sostituiti dal file scelto.")) },
            confirmButton = { TextButton(onClick = {
                pendingImport = null
                if (entry != null) scope.launch {
                    val r = detail.saveRepository.import(entry.titleId, detail.saveIo.source(uri))
                    note = if (r.isSuccess) t("Saves imported.", "Salvataggi importati.") else t("Import failed.", "Importazione non riuscita.")
                    actions.onToast(note)
                }
            }) { Text(t("Replace", "Sostituisci"), color = RED) } },
            dismissButton = { TextButton(onClick = { pendingImport = null }) { Text(t("Cancel", "Annulla")) } },
        )
    }
}

/** The gear: the in-game menu's four tabs on the same settings.txt, each row with what it does under its name; a tap steps a row to its next value. Before the first PORT there is
 * no settings.txt: the rows can only be read. Advanced with advanced=1, Close. */
@Composable
private fun C3Gear(ital: Boolean, packDir: File?, onAdvanced: () -> Unit, onClose: () -> Unit) {
    fun t(en: String, itText: String) = if (ital) itText else en
    var tab by remember { mutableIntStateOf(0) }
    var ver by remember { mutableIntStateOf(0) }
    val file = remember(packDir, ver) { packDir?.let { d -> C3SettingsFile(File(d, "settings.txt")) } }
    // nx2arm-c3: drawn like the in-game menu (gfx_vk_present.c): a dark panel with cyan bracket corners, the tabs as boxes (the open one cyan),
    // a switch for an on/off row and the value in a pill for the others, a red / cyan pair of buttons at the bottom
    Box(Modifier.fillMaxSize().background(Color(0xE6000000)).clickable(enabled = false) {}, contentAlignment = Alignment.Center) {
        Column(Modifier.fillMaxWidth(0.74f).fillMaxHeight(0.92f).background(Color(0xF20A0E12)).drawBehind {
                val k = 26.dp.toPx(); val w = 3.dp.toPx(); val c = CYAN
                // the four bracket corners and a thin frame
                drawRect(c.copy(alpha = 0.35f), style = androidx.compose.ui.graphics.drawscope.Stroke(1.dp.toPx()))
                listOf(Offset(0f, 0f) to Offset(1f, 1f), Offset(size.width, 0f) to Offset(-1f, 1f), Offset(0f, size.height) to Offset(1f, -1f), Offset(size.width, size.height) to Offset(-1f, -1f)).forEach { (o, d) ->
                    drawLine(c, o, Offset(o.x + d.x * k, o.y), w); drawLine(c, o, Offset(o.x, o.y + d.y * k), w)
                }
            }.padding(horizontal = 22.dp, vertical = 16.dp)) {
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                C3Rows.tabs.forEachIndexed { i, (en, itName, _) ->
                    Box(Modifier.weight(1f).height(36.dp).background(if (i == tab) CYAN else Color(0xFF121A20))
                        .border(1.dp, if (i == tab) CYAN else LINE).clickable { tab = i }, contentAlignment = Alignment.Center) {
                        Text(if (ital) itName else en, color = if (i == tab) BG else TEXT, fontWeight = FontWeight.Black, fontSize = 14.sp, letterSpacing = 1.5.sp)
                    }
                }
            }
            if (file == null) Text(t("You can change these after the first PORT.", "Si possono cambiare dopo il primo PORT."), color = WARN, fontSize = 13.sp, modifier = Modifier.padding(start = 6.dp, top = 6.dp))
            Spacer(Modifier.height(4.dp))
            key(tab) { Column(Modifier.weight(1f).verticalScroll(rememberScrollState())) {   // (key: each tab starts at its top)
                C3Rows.tabs[tab].third.forEach { row ->
                    val counts = file == null || row.counts(file); val live = file != null && counts && row.choices.isNotEmpty()
                    Row(Modifier.fillMaxWidth().clickable(enabled = live) { file?.let { f -> row.write(f, (row.read(f) + 1) % row.choices.size); ver++ } }
                        .padding(horizontal = 6.dp, vertical = 8.dp), verticalAlignment = Alignment.CenterVertically) {
                        Column(Modifier.weight(1f).padding(end = 14.dp)) {   // (a row that does not count now: grey, its explanation readable)
                            Text(if (ital) row.itl else row.en, color = if (counts) TEXT else DIM.copy(alpha = 0.6f), fontSize = 16.sp)
                            Text(if (ital) row.helpIt else row.helpEn, color = DIM, fontSize = 12.5.sp, lineHeight = 16.sp)
                        }
                        if (row.choices.isEmpty()) Text(t("Change it while playing", "Si cambia giocando"), color = DIM, fontSize = 13.sp)
                        else if (file != null) {
                            val cur = row.read(file)
                            if (row.isSwitch) {   // the in-game switch: a track, the knob right and cyan when on
                                val on = cur == 1
                                Box(Modifier.alpha(if (counts) 1f else 0.35f).width(54.dp).height(26.dp).clip(RoundedCornerShape(13.dp)).background(if (on) CYAN.copy(alpha = 0.35f) else Color(0xFF26303A)),
                                    contentAlignment = if (on) Alignment.CenterEnd else Alignment.CenterStart) {
                                    Box(Modifier.padding(3.dp).size(20.dp).clip(RoundedCornerShape(10.dp)).background(if (on) CYAN else Color(0xFF8A9AA6)))
                                }
                            } else Box(Modifier.alpha(if (counts) 1f else 0.35f).clip(RoundedCornerShape(14.dp)).border(1.5.dp, CYAN, RoundedCornerShape(14.dp)).padding(horizontal = 14.dp, vertical = 4.dp)) {
                                Text(row.choices[cur].let { (en, itL) -> if (ital) itL else en }, color = CYAN, fontSize = 14.sp, fontWeight = FontWeight.Bold)
                            }
                        }
                    }
                    Box(Modifier.fillMaxWidth().height(1.dp).background(LINE.copy(alpha = 0.7f)))
                }
            } }
            Spacer(Modifier.height(10.dp))
            Row(horizontalArrangement = Arrangement.spacedBy(12.dp), verticalAlignment = Alignment.CenterVertically) {
                if (file?.get("advanced") == 1) {   // (c3beta1) the nx2Arm library button shows only with advanced=1 in settings.txt
                Box(Modifier.weight(1f).height(46.dp).border(1.5.dp, Color(0xFFFF4D4D)).clickable(onClick = onAdvanced), contentAlignment = Alignment.Center) {
                    Text(t("ADVANCED (nx2Arm)", "AVANZATE (nx2Arm)"), color = Color(0xFFFF6B6B), fontSize = 15.sp, fontWeight = FontWeight.Black, letterSpacing = 1.sp)
                }
                }
                Box(Modifier.weight(1f).height(46.dp).background(CYAN).clickable(onClick = onClose), contentAlignment = Alignment.Center) {
                    Text(t("CLOSE", "CHIUDI"), color = BG, fontSize = 16.sp, fontWeight = FontWeight.Black, letterSpacing = 2.sp)
                }
            }
        }
    }
}

private const val KEY_IT = "c3_lang_it"
private const val KEY_NSP = "c3_game_file"

@Composable
private fun Panel(modifier: Modifier, content: @Composable () -> Unit) {
    Column(modifier.clip(RoundedCornerShape(14.dp)).background(PANEL).border(1.dp, LINE, RoundedCornerShape(14.dp)).padding(horizontal = 14.dp, vertical = 10.dp),
        verticalArrangement = Arrangement.spacedBy(5.dp)) { content() }
}

/** (c3check1) one line of the check before PORT: a tick, or a mark with what to do */
@Composable
private fun CheckRow(ok: Boolean, name: String, fix: String) =
    Text(if (ok) "✓  $name" else "!  $name: $fix", color = if (ok) OK else WARN, fontSize = 13.sp)

@Composable
private fun Heading(text: String) = Text(text, color = CYAN, fontSize = 12.sp, fontWeight = FontWeight.Bold, letterSpacing = 2.sp)

@Composable
private fun SetupRow(name: String, value: String, ok: Boolean, action: String, onClick: () -> Unit) {
    Row(Modifier.fillMaxWidth().padding(vertical = 1.dp), verticalAlignment = Alignment.CenterVertically) {
        Box(Modifier.size(9.dp).clip(RoundedCornerShape(5.dp)).background(if (ok) OK else RED))
        Spacer(Modifier.width(10.dp))
        Column(Modifier.weight(1f)) {
            Text(name, color = TEXT, fontSize = 14.sp, fontWeight = FontWeight.Bold)
            Text(value, color = DIM, fontSize = 12.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
        SmallButton(action, true, Modifier.width(96.dp), onClick)
    }
}

@Composable
private fun Chip(text: String, onClick: () -> Unit) {
    Box(Modifier.clip(RoundedCornerShape(8.dp)).border(1.dp, CYAN, RoundedCornerShape(8.dp)).clickable(onClick = onClick)
        .padding(horizontal = 12.dp, vertical = 5.dp)) { Text(text, color = CYAN, fontSize = 15.sp, fontWeight = FontWeight.Bold) }
}

@Composable
private fun BigButton(text: String, color: Color, enabled: Boolean, modifier: Modifier, onClick: () -> Unit) {
    Box(modifier.height(50.dp).clip(RoundedCornerShape(10.dp)).background(if (enabled) color else LINE)
        .clickable(enabled = enabled, onClick = onClick), contentAlignment = Alignment.Center) {
        Text(text, color = if (enabled) BG else DIM, fontSize = 20.sp, fontWeight = FontWeight.Black, letterSpacing = 2.sp)
    }
}

@Composable
private fun SmallButton(text: String, enabled: Boolean, modifier: Modifier, onClick: () -> Unit) {
    Box(modifier.height(36.dp).clip(RoundedCornerShape(8.dp)).border(1.dp, if (enabled) CYAN.copy(alpha = 0.7f) else LINE, RoundedCornerShape(8.dp))
        .clickable(enabled = enabled, onClick = onClick).padding(horizontal = 8.dp), contentAlignment = Alignment.Center) {
        Text(text, color = if (enabled) TEXT else DIM, fontSize = 12.sp, fontWeight = FontWeight.Bold, maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
}

@Composable
private fun DialogChoice(text: String, selected: Boolean, onClick: () -> Unit) {
    Text((if (selected) "● " else "○ ") + text, color = if (selected) CYAN else TEXT, fontSize = 15.sp,
        modifier = Modifier.fillMaxWidth().clickable(onClick = onClick).padding(vertical = 10.dp))
}
