package com.nx.android.core.storage

import android.content.Context
import dagger.hilt.android.qualifiers.ApplicationContext
import java.io.File
import javax.inject.Inject
import javax.inject.Singleton

/** The app-private paths shared by the porter, library and storage features. */
@Singleton
class AppPaths @Inject constructor(
    @ApplicationContext context: Context,
) {
    val files = context.filesDir
    val rootfs = File(files, "rootfs")
    val tool = File(files, "tool")

    /** 构建配置：一个游戏一个文件夹（清单 + profile/ + overlay/）。在 payload 替换区之外，环境重建不动它 */
    val configs = File(files, "configs")
    val home = File(files, "home")
    val nxHome = File(files, "nx2a")
    val tmp = File(files, "tmp")
    val ports = File(files, "ports")
    val work = File(files, "work")
    val runtimes = File(files, "runtimes")   // the games' runtimes, one folder per title ID (the launch loads it in place)
    val mods = File(files, "mods")   // the games' RomFS mods, one folder per title ID (data/Mods.kt), overlaid at the launch

    /**
     * The assistant's own folder, inside the player's nx2android folder ([nxHome]): the engine, its own
     * home, the models and the conversations.
     *
     * It lives there because the environment's rebuild throws away [rootfs], [tool] and the engine's own
     * folder ([agentRuntime]) and nothing else: what the player has (the imported profiles, the build
     * products, the NuGet cache) stays, and the assistant's data belongs beside it.
     */
    val agent = AgentLayout.agentDir(nxHome)
    val agentRuntime = AgentLayout.runtimeDir(agent)   // the engine binary and the manifest that says which one it is
    val agentWorkspace = AgentLayout.workspaceDir(agent) // the rendered conversations, the memory
    val agentModels = AgentLayout.modelsFile(agent) // the model profiles (the keys are encrypted)
}
