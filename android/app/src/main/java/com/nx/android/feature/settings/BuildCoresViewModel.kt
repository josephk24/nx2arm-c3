package com.nx.android.feature.settings

import android.content.Context
import android.net.Uri
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import com.nx.android.core.storage.AppPaths
import com.nx.android.data.ConfigImporter
import com.nx.android.data.Configs
import dagger.hilt.android.lifecycle.HiltViewModel
import java.io.File
import javax.inject.Inject
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * 设置 → 构建核心 的管理页：全部游戏的配置（列表、导入、删除）。
 *
 * 删除只删 configs/ 下的那个文件夹——永不触发重建：已编好的运行库照常加载；
 * 运行库记录的配置没了这件事，只在下次构建时按回退 main 处理（事件日志留一句）。
 */
@HiltViewModel
class BuildCoresViewModel @Inject constructor(
    private val paths: AppPaths,
    private val importer: ConfigImporter,
    private val exporter: com.nx.android.agent.runtime.GamespecExporter,
) : ViewModel() {

    /** 一行配置 + 它有没有漂移（漂移检查要读 tool 树，放 IO） */
    data class Row(val entry: Configs.Entry, val drifted: Boolean)

    var rows by mutableStateOf<List<Row>>(emptyList())
        private set
    var importing by mutableStateOf(false)
        private set

    init {
        refresh()
    }

    fun refresh() {
        viewModelScope.launch {
            rows = withContext(Dispatchers.IO) {
                Configs.listAll(paths.configs).map {
                    Row(it, Configs.drift(File(paths.configs, it.name), paths.tool).isNotEmpty())
                }
            }
        }
    }

    /** 删除一份配置（只动它自己的文件夹，别的游戏、别的配置与主代码树都不受影响） */
    fun delete(name: String) {
        viewModelScope.launch {
            withContext(Dispatchers.IO) { Configs.delete(File(paths.configs, name)) }
            refresh()
        }
    }

    /** 导入一个配置档案包（zip）：并存落成新配置；结果一句话给界面 Toast */
    fun import(context: Context, uri: Uri, onDone: (Result<ConfigImporter.Imported>) -> Unit) {
        importing = true
        viewModelScope.launch {
            val result = withContext(Dispatchers.IO) { importer.import(context, uri) }
            importing = false
            refresh()
            onDone(result)
        }
    }

    /** 导出一份配置成配置档案包（zip 落下载目录 gamespec/）；主线程回调结果 */
    fun export(context: Context, entry: Configs.Entry, onDone: (Result<File>) -> Unit) {
        viewModelScope.launch {
            val result = withContext(Dispatchers.IO) {
                exporter.exportBuildCore(context, entry.game, entry.name)
            }
            onDone(result)
        }
    }
}
