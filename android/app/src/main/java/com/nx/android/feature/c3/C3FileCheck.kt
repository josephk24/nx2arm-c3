package com.nx.android.feature.c3

import java.io.File

/**
 * nx2arm-c3 (c3check1): what the start page can tell about the chosen files before PORT: the base game, update
 * 1.3.0 beside it, the free space. By file names and sizes only, so it is instant; the porter reads the files
 * themselves and has the last word, so nothing here blocks PORT (a merged dump holds the update under any name).
 */
object C3FileCheck {
    data class Dump(val name: String, val size: Long)
    data class Result(val base: Boolean, val update: Boolean, val needGb: Int, val freeGb: Int) {
        val space get() = freeGb >= needGb
    }

    private const val BASE_ID = "0100CD3010AE2000"
    private const val UPDATE_ID = "0100CD3010AE2800"
    private const val GB = 1L shl 30
    private val EXTS = setOf("nsp", "xci", "nsz", "xcz")

    /** The dumps the porter would look at: the picked file's folder and its first-level subfolders */
    fun list(picked: File): List<Dump> {
        val dir = picked.parentFile ?: return listOf(Dump(picked.name, picked.length()))
        val here = dir.listFiles().orEmpty()
        return (here.asSequence() + here.asSequence().filter { it.isDirectory }.flatMap { it.listFiles().orEmpty().asSequence() })
            .filter { it.isFile && it.extension.lowercase() in EXTS && it.length() > 0 }.map { Dump(it.name, it.length()) }.toList()
    }

    fun of(picked: Dump, dumps: List<Dump>, freeBytes: Long): Result {
        val upd = dumps.firstOrNull { isUpdate(it.name) }
        val base = if (isUpdate(picked.name)) dumps.firstOrNull { it.name.contains(BASE_ID, true) } else picked
        // the port takes the unpacked game once, plus 1 GB; an NSZ / XCZ is about a fifth smaller than its NSP and is unpacked beside it first
        val need = listOfNotNull(base, upd).sumOf { d -> if (d.name.lowercase().let { it.endsWith("z") }) d.size * 12 / 10 * 2 else d.size } + GB
        return Result(base != null, upd != null, ((need + GB - 1) / GB).toInt(), (freeBytes / GB).toInt())
    }

    private fun isUpdate(name: String) = name.contains(UPDATE_ID, true) || (name.contains("crysis", true) && name.contains("v262144", true))
}
