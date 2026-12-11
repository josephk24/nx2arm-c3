package com.nx.android.feature.builds

import com.nx.android.domain.GameInfo
import com.nx.android.domain.GameInspector
import com.nx.android.domain.GameRead
import java.io.File
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.test.runCurrent
import kotlinx.coroutines.test.runTest
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class GameInfoReaderTest {

    @Test
    fun `the same file is read again, so a changed game folder is seen`() = runTest {
        val inspector = FakeInspector()
        inspector.answers["/games/one.nsp"] = GameRead.Report(GameInfo(titleId = "0100AAAA00000000", packVersion = "v0"))
        val reader = GameInfoReader(inspector, backgroundScope)

        reader.read(File("/games/one.nsp"), "")
        runCurrent()
        assertEquals(1, inspector.calls.size)
        assertEquals("v0", reader.info?.packVersion)

        // the folder changed under it (an update NSP renamed in): the reading is taken again
        inspector.answers["/games/one.nsp"] = GameRead.Report(GameInfo(titleId = "0100AAAA00000000", packVersion = "v65536"))
        reader.read(File("/games/one.nsp"), "")
        runCurrent()
        // no cache: the guest ran again, and the fresh answer is what the page sees
        assertEquals(2, inspector.calls.size)
        assertEquals(2, reader.reads)
        assertEquals("v65536", reader.info?.packVersion)
    }

    @Test
    fun `an answer that arrives after another file was picked is dropped`() = runTest {
        val inspector = FakeInspector()
        val gate = CompletableDeferred<GameRead>()
        inspector.gates["/games/one.nsp"] = gate
        inspector.answers["/games/two.nsp"] = GameRead.Report(GameInfo(titleId = "0100BBBB00000000"))
        val reader = GameInfoReader(inspector, backgroundScope)

        reader.read(File("/games/one.nsp"), "")
        runCurrent()
        reader.read(File("/games/two.nsp"), "")
        runCurrent()
        gate.complete(GameRead.Report(GameInfo(titleId = "0100AAAA00000000")))
        runCurrent()

        // the late answer belongs to the file the player left behind
        assertEquals("0100BBBB00000000", reader.info?.titleId)
    }

    @Test
    fun `a failure is kept as the error, and the next read clears it`() = runTest {
        val inspector = FakeInspector()
        inspector.answers["/games/bad.xci"] = GameRead.Failed("no prod.keys to read the title ID from the NCA headers")
        inspector.answers["/games/one.nsp"] = GameRead.Report(GameInfo(titleId = "0100AAAA00000000"))
        val reader = GameInfoReader(inspector, backgroundScope)

        reader.read(File("/games/bad.xci"), "")
        runCurrent()
        assertNull(reader.info)
        assertEquals("no prod.keys to read the title ID from the NCA headers", reader.error?.message)
        assertEquals(false, reader.reading)

        // picking another file clears the failure while it reads, and the success leaves no error behind
        reader.read(File("/games/one.nsp"), "")
        assertNull(reader.error)
        runCurrent()
        assertEquals("0100AAAA00000000", reader.info?.titleId)
        assertNull(reader.error)
    }

    @Test
    fun `a late failure does not cover the answer the page moved on to`() = runTest {
        val inspector = FakeInspector()
        val gate = CompletableDeferred<GameRead>()
        inspector.gates["/games/one.nsp"] = gate
        inspector.answers["/games/two.nsp"] = GameRead.Report(GameInfo(titleId = "0100BBBB00000000"))
        val reader = GameInfoReader(inspector, backgroundScope)

        reader.read(File("/games/one.nsp"), "")
        runCurrent()
        reader.read(File("/games/two.nsp"), "")
        runCurrent()
        gate.complete(GameRead.Failed("too late"))
        runCurrent()

        assertEquals("0100BBBB00000000", reader.info?.titleId)
        assertNull(reader.error)
    }

    @Test
    fun `clearing the target puts the answer away`() = runTest {
        val inspector = FakeInspector()
        inspector.answers["/games/one.nsp"] = GameRead.Failed("no game found")
        val reader = GameInfoReader(inspector, backgroundScope)

        reader.read(File("/games/one.nsp"), "")
        runCurrent()
        assertEquals("no game found", reader.error?.message)

        reader.clear()
        assertNull(reader.info)
        assertNull(reader.error)
        assertEquals(false, reader.reading)
    }

    private class FakeInspector : GameInspector {
        val calls = mutableListOf<String>()
        val answers = HashMap<String, GameRead>()
        val gates = HashMap<String, CompletableDeferred<GameRead>>()

        override suspend fun inspect(gameFile: String, keys: String): GameRead {
            calls += gameFile
            gates[gameFile]?.let { return it.await() }
            return answers[gameFile] ?: GameRead.Failed("", GameRead.Kind.NO_ANSWER)
        }
    }
}
