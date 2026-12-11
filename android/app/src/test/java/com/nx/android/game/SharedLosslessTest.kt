package com.nx.android.game

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.RandomAccessFile

/**
 * 共享副本的摆放规则：导入一次全局持有；启动前只补缺，包内已有 DLL 一律不动；
 * 写共享副本与补齐都是原子的，失败不留半成品。
 */
class SharedLosslessTest {

    @get:Rule val tmp = TemporaryFolder()

    private fun dll(dir: File, name: String = SharedLossless.FILE_NAME, size: Int = 4096): File {
        val f = File(dir, name)
        f.writeBytes(ByteArray(size) { i -> if (i < 2) "MZ"[i].code.toByte() else (i % 251).toByte() })
        return f
    }

    private fun sparse(dir: File, name: String, size: Long): File {
        val f = File(dir, name)
        RandomAccessFile(f, "rw").use { it.setLength(size) }
        return f
    }

    @Test
    fun `the shared copy lives under the base dir with the fixed name`() {
        val base = tmp.newFolder()
        assertEquals(File(base, "Lossless.dll"), SharedLossless.storeFile(base))
    }

    @Test
    fun `looksValid rejects missing small oversized and non MZ files`() {
        val dir = tmp.newFolder()
        assertFalse(SharedLossless.looksValid(File(dir, "none.dll")))
        assertFalse(SharedLossless.looksValid(dll(dir, "small.dll", 32)))
        assertFalse(SharedLossless.looksValid(sparse(dir, "huge.dll", 33L * 1024 * 1024)))
        val notMz = File(dir, "notmz.dll").apply { writeBytes(ByteArray(4096) { 1 }) }
        assertFalse(SharedLossless.looksValid(notMz))
        assertTrue(SharedLossless.looksValid(dll(dir)))
    }

    @Test
    fun `store publishes the imported dll as the shared copy`() {
        val pack = tmp.newFolder(); val base = tmp.newFolder()
        val source = dll(pack)
        val store = SharedLossless.storeFile(base)
        assertTrue(SharedLossless.store(store, source))
        assertArrayEquals(source.readBytes(), store.readBytes())
        assertTrue("no temp files left", base.listFiles()!!.none { it.name.startsWith(".lossless-shared-") })
    }

    @Test
    fun `store keeps the old shared copy when the source is not usable`() {
        val pack = tmp.newFolder(); val base = tmp.newFolder()
        val store = SharedLossless.storeFile(base)
        assertTrue(SharedLossless.store(store, dll(pack)))
        val before = store.readBytes()
        assertFalse(SharedLossless.store(store, File(pack, "missing.dll")))
        assertArrayEquals(before, store.readBytes())
    }

    @Test
    fun `fill copies the shared copy into a pack that has none`() {
        val pack = tmp.newFolder(); val base = tmp.newFolder()
        val store = SharedLossless.storeFile(base)
        assertTrue(SharedLossless.store(store, dll(tmp.newFolder())))
        assertTrue(SharedLossless.fillIfMissing(pack, store))
        assertArrayEquals(store.readBytes(), File(pack, SharedLossless.FILE_NAME).readBytes())
        assertTrue("no temp files left", pack.listFiles()!!.none { it.name.startsWith(".lossless-shared-") })
    }

    @Test
    fun `fill never touches a pack that has its own dll`() {
        val pack = tmp.newFolder(); val base = tmp.newFolder()
        val own = dll(pack, size = 8192)
        val store = SharedLossless.storeFile(base)
        assertTrue(SharedLossless.store(store, dll(tmp.newFolder())))
        val before = own.readBytes()
        assertFalse(SharedLossless.fillIfMissing(pack, store))
        assertArrayEquals(before, own.readBytes())
    }

    @Test
    fun `fill without a usable shared copy does nothing`() {
        val pack = tmp.newFolder(); val base = tmp.newFolder()
        assertFalse(SharedLossless.fillIfMissing(pack, SharedLossless.storeFile(base)))
        assertFalse(File(pack, SharedLossless.FILE_NAME).exists())
        val bad = sparse(base, SharedLossless.FILE_NAME, 32)   // 太小，不是 DLL
        assertFalse(SharedLossless.fillIfMissing(pack, bad))
        assertFalse(File(pack, SharedLossless.FILE_NAME).exists())
    }

    @Test
    fun `fill is idempotent`() {
        val pack = tmp.newFolder(); val base = tmp.newFolder()
        val store = SharedLossless.storeFile(base)
        assertTrue(SharedLossless.store(store, dll(tmp.newFolder())))
        assertTrue(SharedLossless.fillIfMissing(pack, store))
        assertFalse(SharedLossless.fillIfMissing(pack, store))
        assertEquals(1, pack.listFiles()!!.count { it.name == SharedLossless.FILE_NAME })
    }
}
