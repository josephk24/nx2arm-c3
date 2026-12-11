package com.nx.android.feature.settings

import android.content.Intent
import android.net.Uri
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.FileUpload
import androidx.compose.material.icons.filled.OpenInNew
import androidx.compose.material.icons.filled.Share
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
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
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.hilt.lifecycle.viewmodel.compose.hiltViewModel
import com.nx.android.R
import com.nx.android.data.AppVersion
import com.nx.android.data.Configs

/**
 * 设置 → 构建核心：全部游戏的构建配置都在这页管——导入配置档案包、删除、去发布站看看。
 * 重建运行库的弹窗只是选择器；增删只在这里。
 */
@Composable
fun BuildCoresSection(viewModel: BuildCoresViewModel = hiltViewModel()) {
    val context = LocalContext.current
    val appVersion = remember { AppVersion.of(context) }
    var deleteCandidate by remember { mutableStateOf<Configs.Entry?>(null) }
    val sameWord = stringResource(R.string.build_core_import_same)
    val pickConfig = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        viewModel.import(context, uri) { result ->
            result
                .onSuccess { imported ->
                    val word = if (imported.result == "parked") {
                        context.getString(R.string.build_core_imported, imported.title)
                    } else sameWord
                    Toast.makeText(context, word, Toast.LENGTH_SHORT).show()
                }
                .onFailure {
                    val reason = if (it is IllegalArgumentException) {
                        context.getString(R.string.build_core_import_not_package)
                    } else it.message.orEmpty()
                    Toast.makeText(context,
                        context.getString(R.string.build_core_import_failed, reason),
                        Toast.LENGTH_SHORT).show()
                }
        }
    }

    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
        // 头部：导入 + 发布站
        Row(verticalAlignment = Alignment.CenterVertically) {
            TextButton(
                enabled = !viewModel.importing,
                onClick = { pickConfig.launch(arrayOf("application/zip", "application/octet-stream")) },
            ) {
                if (viewModel.importing) {
                    CircularProgressIndicator(Modifier.size(16.dp), strokeWidth = 2.dp)
                } else {
                    Icon(Icons.Filled.FileUpload, null, Modifier.size(16.dp))
                }
                Spacer(Modifier.width(6.dp))
                Text(stringResource(R.string.build_core_import))
            }
            Spacer(Modifier.weight(1f))
            TextButton(onClick = {
                runCatching {
                    context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(Configs.PACKAGES_URL)))
                }
            }) {
                Text(stringResource(R.string.build_core_browse_all))
                Spacer(Modifier.width(4.dp))
                Icon(Icons.Filled.OpenInNew, null, Modifier.size(14.dp))
            }
        }
        Text(
            stringResource(R.string.build_core_manage_hint),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            fontSize = 11.sp,
        )
        // 欢迎投稿：玩家修好的构建包提到配置仓库，帮到更多玩家
        Text(
            stringResource(R.string.build_core_submit_hint),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.primary,
            fontSize = 11.sp,
            modifier = Modifier
                .clickable {
                    runCatching {
                        context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(Configs.PACKAGES_REPO_URL)))
                    }
                }
                .padding(vertical = 2.dp),
        )
        HorizontalDivider(Modifier.fillMaxWidth())

        if (viewModel.rows.isEmpty()) {
            Text(
                stringResource(R.string.build_core_manage_empty),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.fillMaxWidth(),
            )
        }
        var lastGame = ""
        for (row in viewModel.rows) {
            val e = row.entry
            val gameLabel = e.gameName.ifEmpty { e.game }
            if (gameLabel != lastGame) {
                lastGame = gameLabel
                Text(
                    gameLabel,
                    style = MaterialTheme.typography.titleSmall,
                    fontWeight = FontWeight.Bold,
                    modifier = Modifier.fillMaxWidth().padding(top = 10.dp),
                )
            }
            // 一条配置：标题 / 描述（两行）/ 徽标行 / 导出与删除
            Row(verticalAlignment = Alignment.Top, modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp)) {
                Column(Modifier.weight(1f)) {
                    Text(e.title, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium,
                        maxLines = 1, overflow = TextOverflow.Ellipsis)
                    if (e.description.isNotEmpty()) {
                        Text(e.description, style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            fontSize = 12.sp, maxLines = 2, overflow = TextOverflow.Ellipsis,
                            modifier = Modifier.padding(top = 2.dp))
                    }
                    val badge = when {
                        row.drifted -> stringResource(R.string.build_core_drift)
                        e.porter -> stringResource(R.string.build_core_porter)
                        e.base.isNotEmpty() && !Configs.fitsApp(e.base, appVersion) ->
                            stringResource(R.string.build_core_base_version, e.base)
                        else -> ""
                    }
                    if (badge.isNotEmpty()) {
                        Text(badge, style = MaterialTheme.typography.bodySmall,
                            color = if (row.drifted) MaterialTheme.colorScheme.error
                                    else MaterialTheme.colorScheme.tertiary,
                            fontSize = 11.sp, maxLines = 1, overflow = TextOverflow.Ellipsis,
                            modifier = Modifier.padding(top = 2.dp))
                    }
                }
                IconButton(onClick = {
                    viewModel.export(context, e) { result ->
                        result
                            .onSuccess {
                                Toast.makeText(context,
                                    context.getString(R.string.build_core_exported, it.absolutePath),
                                    Toast.LENGTH_LONG).show()
                            }
                            .onFailure {
                                Toast.makeText(context,
                                    context.getString(R.string.build_core_export_failed, it.message.orEmpty()),
                                    Toast.LENGTH_SHORT).show()
                            }
                    }
                }, modifier = Modifier.size(36.dp)) {
                    Icon(Icons.Filled.Share, stringResource(R.string.build_core_export),
                        Modifier.size(16.dp), tint = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                IconButton(onClick = { deleteCandidate = e }, modifier = Modifier.size(36.dp)) {
                    Icon(Icons.Filled.Delete, stringResource(R.string.common_delete),
                        Modifier.size(16.dp), tint = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
        }
    }

    // 删除二次确认：写明删的是哪个文件夹与后果；只删那个配置文件夹，已编好的运行库不动，下次构建回落 main
    deleteCandidate?.let { entry ->
        AlertDialog(
            onDismissRequest = { deleteCandidate = null },
            title = { Text(stringResource(R.string.build_core_delete_title)) },
            text = {
                Column {
                    Text(stringResource(R.string.build_core_delete_confirm))
                    Text(
                        entry.name,
                        style = MaterialTheme.typography.bodySmall,
                        fontFamily = androidx.compose.ui.text.font.FontFamily.Monospace,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        fontSize = 11.sp,
                        modifier = Modifier.padding(top = 6.dp),
                    )
                }
            },
            confirmButton = {
                TextButton(onClick = {
                    deleteCandidate = null
                    viewModel.delete(entry.name)
                }) {
                    Text(stringResource(R.string.build_core_delete_confirm_button),
                        color = MaterialTheme.colorScheme.error)
                }
            },
            dismissButton = {
                TextButton(onClick = { deleteCandidate = null }) { Text(stringResource(R.string.common_cancel)) }
            },
        )
    }
}
