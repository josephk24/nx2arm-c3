package com.nx.android.feature.builds

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import com.nx.android.domain.GameInfo
import com.nx.android.domain.GameInspector
import com.nx.android.domain.GameRead
import java.io.File
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch

/**
 * The builds page's reading of what the selected game file holds.
 *
 * Every read inspects the file again: the game folder can change between two rounds (an update NSP
 * renamed in, another one taken out), and a kept answer would show the player a game folder that no
 * longer exists. A read that arrives after the player picked another file is dropped — that answer
 * belongs to the file it was asked about.
 */
class GameInfoReader(
    private val inspector: GameInspector,
    private val scope: CoroutineScope,
) {

    /** What the selected file holds (null until the read comes back, and when it could not be read) */
    var info by mutableStateOf<GameInfo?>(null)
        private set

    /** Why the read failed (null while reading, on success, and before the first read) */
    var error by mutableStateOf<GameRead.Failed?>(null)
        private set

    /** A read is running */
    var reading by mutableStateOf(false)
        private set

    /** Counts every finished read: the page reacts to each of them. */
    var reads by mutableStateOf(0)
        private set

    private var job: Job? = null

    @Volatile private var current: String = ""

    /** Reads the file. */
    fun read(file: File, keys: String) {
        val path = file.absolutePath
        current = path
        job?.cancel()
        info = null
        error = null
        reading = true
        job = scope.launch {
            val result = runCatching { inspector.inspect(path, keys) }.getOrNull()
            if (path != current) return@launch   // the player picked another file: this answer is late
            when (result) {
                is GameRead.Report -> info = result.info
                is GameRead.Failed -> error = result
                null -> error = GameRead.Failed("", GameRead.Kind.NO_ANSWER)
            }
            reading = false
            reads++
        }
    }

    /** Nothing is selected any more. */
    fun clear() {
        current = ""
        job?.cancel()
        info = null
        error = null
        reading = false
    }
}
