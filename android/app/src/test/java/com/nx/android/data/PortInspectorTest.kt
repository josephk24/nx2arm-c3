package com.nx.android.data

import com.nx.android.domain.GameRead
import com.nx.android.domain.environment.EnvironmentSetup
import com.nx.android.domain.environment.GuestProcessLauncher
import java.io.ByteArrayInputStream
import java.io.InputStream
import java.io.OutputStream
import java.util.concurrent.TimeUnit
import kotlinx.coroutines.test.runTest
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class PortInspectorTest {

    @Test
    fun `an environment that is not ready is its own failure, and the guest never starts`() = runTest {
        val launcher = FakeLauncher("")
        val inspector = PortInspector(launcher, FakeEnvironment(ready = false))

        val read = inspector.inspect("/games/one.nsp", "")

        assertEquals(GameRead.Failed("", GameRead.Kind.ENV_NOT_READY), read)
        assertEquals(0, launcher.calls)
    }

    @Test
    fun `the porter's error document comes back with its message`() = runTest {
        val inspector = PortInspector(FakeLauncher("""{"error": "no game found"}"""), FakeEnvironment(ready = true))

        assertEquals(GameRead.Failed("no game found"), inspector.inspect("/games/one.nsp", ""))
    }

    @Test
    fun `output that is no report comes back as a failure with its last line`() = runTest {
        val output = "Traceback (most recent call last):\n  File \"x.py\", line 1\nBuildError: no readable title ID"
        val inspector = PortInspector(FakeLauncher(output), FakeEnvironment(ready = true))

        val read = inspector.inspect("/games/one.nsp", "")
        assertEquals(GameRead.Failed("BuildError: no readable title ID", GameRead.Kind.NO_ANSWER), read)
    }

    @Test
    fun `a guest that prints nothing is a failure, not a hang`() = runTest {
        val inspector = PortInspector(FakeLauncher(""), FakeEnvironment(ready = true))

        assertEquals(GameRead.Failed("", GameRead.Kind.NO_ANSWER), inspector.inspect("/games/one.nsp", ""))
    }

    @Test
    fun `a guest that never finishes is a timeout`() = runTest {
        val inspector = PortInspector(FakeLauncher("", hang = true), FakeEnvironment(ready = true))
        inspector.timeoutMs = 20

        assertEquals(GameRead.Failed("", GameRead.Kind.TIMEOUT), inspector.inspect("/games/one.nsp", ""))
    }

    @Test
    fun `a report reads as a report`() = runTest {
        val inspector = PortInspector(FakeLauncher("""{"title_id": "0100AAAA00000000", "base": "one.nsp"}"""), FakeEnvironment(ready = true))

        val read = inspector.inspect("/games/one.nsp", "")
        assertTrue(read is GameRead.Report)
        assertEquals("0100AAAA00000000", (read as GameRead.Report).info.titleId)
    }

    private class FakeEnvironment(override val ready: Boolean) : EnvironmentSetup {
        override val lastCheck: String = ""
        override fun needsRebuild(): Boolean = false
        override fun rebuild(onProgress: (Int) -> Unit) {}
        override fun patchInterpreters() {}
    }

    /** A guest that answers [output] at once, or one that hangs when [hang] is set. */
    private class FakeLauncher(private val output: String, private val hang: Boolean = false) : GuestProcessLauncher {
        var calls = 0

        override fun guestEnv(): MutableMap<String, String> = mutableMapOf()

        override fun guest(args: List<String>, extra: Map<String, String>): Process {
            calls++
            return FakeProcess(output, hang)
        }
    }

    private class FakeProcess(output: String, private val hang: Boolean) : Process() {
        private val stream = ByteArrayInputStream(output.toByteArray())

        override fun getOutputStream(): OutputStream = OutputStream.nullOutputStream()
        override fun getInputStream(): InputStream = stream
        override fun getErrorStream(): InputStream = InputStream.nullInputStream()
        override fun waitFor(): Int = 0
        override fun waitFor(timeout: Long, unit: TimeUnit): Boolean = !hang
        override fun exitValue(): Int = 0
        override fun destroy() {}
    }
}
