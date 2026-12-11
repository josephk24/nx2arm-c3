package com.nx.android.feature.gamedetail

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.DialogProperties
import com.nx.android.R
import com.nx.android.data.AppVersion
import com.nx.android.data.Configs
import java.io.File

/**
 * 「重建运行库」前的构建核心选择：内置 main 与这局的全部配置，默认选中包记录的那一份（被删了标出来
 * 并回落 main），漂移的给一句提示。
 *
 * 纯选择列表：导入与删除都在 设置 → 构建核心 的管理页，这里只读不写。
 * 选中值通过 [onConfirm] 交回："" = main，否则是 configs/ 下的文件夹名。
 */
@Composable
fun BuildCoreDialog(
    viewModel: GameDetailViewModel,
    pack: File,
    titleId: String,
    onConfirm: (String) -> Unit,
    onDismiss: () -> Unit,
) {
    val context = LocalContext.current
    val appVersion = remember { AppVersion.of(context) }
    var choice by remember { mutableStateOf<GameDetailViewModel.BuildCoreChoice?>(null) }
    var selected by remember { mutableStateOf<String?>(null) }   // null = 还没读出来

    LaunchedEffect(Unit) {
        val loaded = viewModel.buildCoreChoice(pack, titleId)
        choice = loaded
        selected = if (loaded.recorded.isNotEmpty() && !loaded.recordedMissing) loaded.recorded else ""
    }

    AlertDialog(
        onDismissRequest = onDismiss,
        // 全部构建包都列在这：弹窗占满宽度（平台默认宽度上限 560dp 会把 fillMaxWidth 钳回去，
        // 必须关掉它宽度才生效），列表长了就地滚
        modifier = Modifier.fillMaxWidth(0.92f),
        properties = DialogProperties(usePlatformDefaultWidth = false),
        title = { Text(stringResource(R.string.build_core_title)) },
        text = {
            val c = choice
            if (c == null) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    CircularProgressIndicator(Modifier.size(18.dp), strokeWidth = 2.dp)
                }
            } else {
                Column(Modifier.heightIn(max = 300.dp).verticalScroll(rememberScrollState())) {
                    // main：不用任何配置，纯主代码（排障的对照组）
                    CoreRow(
                        title = stringResource(R.string.build_core_main),
                        selected = selected == "",
                        onClick = { selected = "" },
                    )
                    if (c.recordedMissing) {
                        Text(
                            stringResource(R.string.build_core_deleted) + ": " + c.recorded,
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.error,
                            fontSize = 11.sp,
                        )
                    }
                    for (entry in c.configs) {
                        CoreRow(
                            title = entry.title,
                            detail = entry.description,
                            // 全部构建包都列：别家游戏的包带上游戏名，免得认不出
                            game = if (entry.game != titleId) entry.gameName.ifEmpty { entry.game } else "",
                            drift = entry.name in c.drifted,
                            porter = entry.porter,
                            base = entry.base.takeUnless { Configs.fitsApp(it, appVersion) } ?: "",
                            selected = selected == entry.name,
                            onClick = { selected = entry.name },
                        )
                    }
                }
            }
        },
        confirmButton = {
            TextButton(
                enabled = selected != null,
                onClick = { onConfirm(selected.orEmpty()) },
            ) { Text(stringResource(R.string.common_ok)) }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) { Text(stringResource(R.string.common_cancel)) }
        },
    )
}

/** 一行一个核心：单选圈 + 标题（单行省略）+ 一行小字（徽标与描述，同样单行省略） */
@Composable
private fun CoreRow(
    title: String,
    detail: String = "",
    game: String = "",
    drift: Boolean = false,
    porter: Boolean = false,
    base: String = "",   // 与本机版本不符的适配版本（一致的传 ""，不吵）
    selected: Boolean,
    onClick: () -> Unit,
) {
    Row(
        verticalAlignment = Alignment.CenterVertically,
        modifier = Modifier.fillMaxWidth().clickable { onClick() },
    ) {
        RadioButton(selected = selected, onClick = onClick)
        Column(Modifier.weight(1f)) {
            Text(title, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium,
                maxLines = 1, overflow = TextOverflow.Ellipsis)
            val sub = when {
                drift -> stringResource(R.string.build_core_drift)
                porter -> stringResource(R.string.build_core_porter)
                base.isNotEmpty() -> stringResource(R.string.build_core_base_version, base)
                else -> detail
            }.let { if (game.isNotEmpty()) listOf(game, it).filter { s -> s.isNotEmpty() }.joinToString(" · ") else it }
            if (sub.isNotEmpty()) {
                Text(
                    sub,
                    style = MaterialTheme.typography.bodySmall,
                    color = if (drift) MaterialTheme.colorScheme.error
                            else MaterialTheme.colorScheme.onSurfaceVariant,
                    fontSize = 11.sp,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }
    }
}
