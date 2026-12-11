package com.nx.android.data

import com.nx.android.domain.environment.GuestProcessLauncher
import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream

class RuntimeCompilerTest {
    private fun compile(output: String, code: Int): RuntimeUpdateResult {
        val launcher = object : GuestProcessLauncher {
            override fun guestEnv() = mutableMapOf<String, String>()
            override fun guest(args: List<String>, extra: Map<String, String>): Process {
                assertEquals(listOf("-m", "porter.phone_cli", "rebuild-runtime", "/packs/Game-data", "--progress", "json"), args)
                assertTrue(extra.isEmpty())
                return object : Process() {
                    override fun getOutputStream() = ByteArrayOutputStream()
                    override fun getInputStream() = ByteArrayInputStream(output.toByteArray())
                    override fun getErrorStream() = ByteArrayInputStream(byteArrayOf())
                    override fun waitFor() = code
                    override fun exitValue() = code
                    override fun destroy() = Unit
                }
            }
        }
        return RuntimeCompiler(launcher).rebuild("/packs/Game-data") {}
    }

    @Test fun `runtime update needs both successful exit and the matching commit result`() {
        assertTrue(compile("""{"ev":"result","data":"/packs/Game-data"}""", 0).success)
        assertFalse(compile("""{"ev":"result","data":"/packs/Game-data"}""", 1).success)
        assertFalse(compile("compiler exited without a result", 0).success)
        assertFalse(compile("""{"ev":"result","data":"/packs/Other-data"}""", 0).success)
    }

    @Test fun `the porter's failure line is the reason the player sees`() {
        val failed = compile("""{"ev":"say","msg":"[RED] No game profile for this game. Port the game again from its original files."}""", 1)
        assertFalse(failed.success)
        assertEquals("No game profile for this game. Port the game again from its original files.", failed.reason)
        val worked = compile("""{"ev":"result","data":"/packs/Game-data"}""", 0)
        assertTrue(worked.success)
        assertEquals("", worked.reason)
    }

    @Test fun `runtime command follows current frame generation policy without source keys`() {
        assertFalse(RuntimeCompiler.args("/packs/Game-data").contains("--no-lsfg"))
        assertFalse(RuntimeCompiler.args("/packs/Game-data").contains("-k"))
    }
}
