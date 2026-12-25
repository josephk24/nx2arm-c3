package com.nx.android.domain

import org.junit.Assert.assertEquals
import org.junit.Test

/** 导出的通道选择（ExportChannel.of）：prefs 里认 id，认不出一律回 ADB */
class ExportChannelTest {

    @Test
    fun `known ids resolve`() {
        assertEquals(ExportChannel.ADB, ExportChannel.of("adb"))
        assertEquals(ExportChannel.SHIZUKU, ExportChannel.of("shizuku"))
    }

    @Test
    fun `nothing stored or unrecognized falls back to adb`() {
        assertEquals(ExportChannel.ADB, ExportChannel.of(null))
        assertEquals(ExportChannel.ADB, ExportChannel.of(""))
        assertEquals(ExportChannel.ADB, ExportChannel.of("wireless"))   // 旧版本的手改残留
        assertEquals(ExportChannel.ADB, ExportChannel.of("ADB"))        // 大小写按存的原样认，不猜
    }

    @Test
    fun `ids round-trip through the prefs value`() {
        for (c in ExportChannel.entries) assertEquals(c, ExportChannel.of(c.id))
    }
}
