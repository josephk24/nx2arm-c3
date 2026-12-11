package com.nx.android.domain.playback

import java.io.File

/** 启动前开关的三态：跟随档案/移植时的值、显式开、显式关。 */
enum class EnvSwitchChoice { FOLLOW, ON, OFF }

/** 旧名字留个别名，免得内外的调用点都要跟着改名。 */
typealias ReplayChoice = EnvSwitchChoice

data class RunOptionsSnapshot(
    val languages: List<Pair<String, String>> = emptyList(),
    val packDrivers: List<String> = emptyList(),
    val language: String? = null,
    val driver: String? = null,
    val replay: EnvSwitchChoice = EnvSwitchChoice.FOLLOW,
    val menuButton: EnvSwitchChoice = EnvSwitchChoice.FOLLOW,
    val movieFast: EnvSwitchChoice = EnvSwitchChoice.FOLLOW,
    val externalDisplay: Boolean = false,
) {
    fun driverChoices(installed: List<Pair<String, String>>): List<Pair<String, String?>> =
        listOf("" to null) + installed + packDrivers.map { it to it }
}

interface RunOptionsRepository {
    suspend fun read(pack: File): RunOptionsSnapshot
    suspend fun update(
        pack: File, language: String?, driver: String?,
        replay: EnvSwitchChoice = EnvSwitchChoice.FOLLOW,
        menuButton: EnvSwitchChoice = EnvSwitchChoice.FOLLOW,
        movieFast: EnvSwitchChoice = EnvSwitchChoice.FOLLOW,
        externalDisplay: Boolean = false,
    ): RunOptionsSnapshot
}
