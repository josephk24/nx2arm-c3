package com.nx.android.feature.gamedetail

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.nx.android.R
import com.nx.android.core.ui.LocalAppLocale
import com.nx.android.core.ui.components.CapsuleButton
import com.nx.android.core.ui.components.Hint
import com.nx.android.core.ui.components.QuietButton
import com.nx.android.core.ui.components.StatusDot
import com.nx.android.core.ui.theme.NxPalette

/**
 * 详情抽屉「模组」页的内容：实验性提示、冲突提示、模组列表（点选启用，「关」在前）、导入与删除。
 * 选择改完重启游戏才生效——这条说在提示里，页面上不再逐条重复。
 */
@Composable
internal fun ModRows(state: ModsState, onSelect: (String?) -> Unit, onImport: () -> Unit,
                     onDelete: (String) -> Unit) {
    val locale = LocalAppLocale.current
    var pendingDelete by remember { mutableStateOf<String?>(null) }

    Column(
        Modifier.fillMaxWidth()
            .clip(RoundedCornerShape(14.dp))
            .background(MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.35f))
            .padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        Hint(locale.str(R.string.lib_mods_hint), size = 11.sp)
        if (state.conflict) {
            WarningLine(locale.str(R.string.lib_mods_conflict))
        }
        state.failure?.takeIf { it.isNotEmpty() }?.let {
            WarningLine(locale.str(R.string.lib_mods_import_failed, it))
        }

        // 「关」排最前：点它就是收掉模组（等于列表里没有选中项）
        ModRow(
            name = locale.str(R.string.lib_mods_off),
            selected = state.selected == null,
            enabled = true,
            enabledLabel = null,
            onSelect = { onSelect(null) },
            onDelete = null,
        )
        for (mod in state.mods) {
            val available = mod.romfs != null
            ModRow(
                name = mod.name,
                selected = state.selected == mod.id,
                enabled = available && !state.importing,
                enabledLabel = if (available) null else locale.str(R.string.lib_mods_missing),
                onSelect = { onSelect(mod.id) },
                onDelete = { pendingDelete = mod.id },
                deleteEnabled = !state.importing,
            )
        }
        if (state.mods.isEmpty()) Hint(locale.str(R.string.lib_mods_empty), size = 11.sp)

        if (state.importing) {
            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                CircularProgressIndicator(modifier = Modifier.size(16.dp), strokeWidth = 2.dp)
                Hint(locale.str(R.string.lib_mods_importing), size = 12.sp)
            }
        } else {
            CapsuleButton(locale.str(R.string.lib_mods_import), onImport, Modifier.fillMaxWidth())
        }
    }

    // 删除的确认框：写明连导入的文件一起删（模组目录就是解开的 ZIP，删了要重新导入）
    pendingDelete?.let { id ->
        val mod = state.mods.firstOrNull { it.id == id }
        AlertDialog(
            onDismissRequest = { pendingDelete = null },
            title = { Text(locale.str(R.string.lib_mods_delete_title)) },
            text = { Text(locale.str(R.string.lib_mods_delete_confirm, mod?.name ?: ""), style = MaterialTheme.typography.bodyMedium) },
            confirmButton = {
                TextButton(onClick = { pendingDelete = null; onDelete(id) }) {
                    Text(locale.str(R.string.lib_mods_delete), color = NxPalette.Danger)
                }
            },
            dismissButton = {
                TextButton(onClick = { pendingDelete = null }) { Text(locale.str(R.string.common_cancel)) }
            },
        )
    }
}

/** 一行红色的提醒（冲突、失败） */
@Composable
private fun WarningLine(text: String) {
    Text(
        text,
        style = MaterialTheme.typography.bodySmall,
        color = NxPalette.Danger,
        fontSize = 11.sp,
    )
}

/** 模组列表的一行：前面的点标记选中，名字点一下就选它，右边是「删除」 */
@Composable
private fun ModRow(name: String, selected: Boolean, enabled: Boolean, enabledLabel: String?,
                   onSelect: () -> Unit, onDelete: (() -> Unit)?, deleteEnabled: Boolean = true) {
    Row(
        Modifier.fillMaxWidth().padding(vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        StatusDot(if (selected) NxPalette.Brand else Color.Transparent)
        Column(
            Modifier.weight(1f)
                .clip(RoundedCornerShape(8.dp))
                .clickable(enabled = enabled) { onSelect() }
                .padding(horizontal = 8.dp, vertical = 6.dp),
        ) {
            Text(
                name,
                style = MaterialTheme.typography.bodyMedium,
                fontWeight = if (selected) FontWeight.Bold else FontWeight.Normal,
                color = when {
                    !enabled -> MaterialTheme.colorScheme.onSurfaceVariant
                    selected -> NxPalette.Cream
                    else -> MaterialTheme.colorScheme.onSurface
                },
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            if (enabledLabel != null) {
                Text(
                    enabledLabel,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    fontSize = 10.sp,
                )
            }
        }
        if (onDelete != null) {
            QuietButton(stringResource(R.string.lib_mods_delete), onDelete, enabled = deleteEnabled)
        }
    }
}
