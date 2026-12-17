package com.example.rk3288_opencv.assistant;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import org.junit.Test;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

/** A3-1：单调时钟锚点模型（设计规格 §5.1）。 */
public class MonotonicClockAnchorTest {

    private static final long ANCHOR_2026_UTC_MS = 1_797_518_400_000L;

    static final class FakeClock implements ElapsedRealtimeClock {
        long nowMs;

        FakeClock(long startMs) {
            this.nowMs = startMs;
        }

        @Override
        public long elapsedRealtimeMs() {
            return nowMs;
        }
    }

    private static Path sourceRoot() {
        Path root = Paths.get(System.getProperty("user.dir")).toAbsolutePath();
        while (root != null && !Files.isRegularFile(
                root.resolve("src/java/com/example/rk3288_opencv/assistant/MonotonicClockAnchor.java"))) {
            root = root.getParent();
        }
        if (root == null) throw new IllegalStateException("未找到 MonotonicClockAnchor 源码根目录");
        return root;
    }

    @Test
    public void anchorIgnoresSystemWallClockRewindTo2017() throws Exception {
        FakeClock clock = new FakeClock(1_000_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        anchor.updateFromLaptop(ANCHOR_2026_UTC_MS);
        assertEquals(MonotonicClockAnchor.Source.LAPTOP, anchor.getSource());
        assertTrue(anchor.hasValidCalendarDate());
        assertEquals(ANCHOR_2026_UTC_MS, anchor.currentDisplayUtcMs());

        // 墙钟回退到 2017 与逻辑无关：显示时间只由单调 elapsedRealtime 增量推进。
        clock.nowMs += 5_000L;
        assertEquals(ANCHOR_2026_UTC_MS + 5_000L, anchor.currentDisplayUtcMs());
        clock.nowMs += 24L * 3600L * 1000L;
        assertEquals(ANCHOR_2026_UTC_MS + 5_000L + 24L * 3600L * 1000L, anchor.currentDisplayUtcMs());
        assertTrue(anchor.hasValidCalendarDate());

        // 结构守卫：锚点实现不得引用系统墙钟 API。
        Path source = sourceRoot().resolve("src/java/com/example/rk3288_opencv/assistant/MonotonicClockAnchor.java");
        String text = new String(Files.readAllBytes(source), StandardCharsets.UTF_8);
        assertFalse("不得调用 System.currentTimeMillis", text.contains("System.currentTimeMillis"));
        assertFalse("不得使用 Calendar.getInstance", text.contains("Calendar.getInstance"));
        assertFalse("不得构造 new Date(", text.contains("new Date("));
        assertTrue("必须经 ElapsedRealtimeClock 注入单调时钟", text.contains("ElapsedRealtimeClock"));
    }

    @Test
    public void peerAnchorDoesNotOverwriteLaptopAnchor() {
        FakeClock clock = new FakeClock(2_000_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        anchor.updateFromLaptop(ANCHOR_2026_UTC_MS);
        clock.nowMs += 1_000L;
        assertFalse("已有 LAPTOP 有效锚点时不得被邻机估算覆盖",
                anchor.updateFromPeer(ANCHOR_2026_UTC_MS + 86_400_000L));
        assertEquals(MonotonicClockAnchor.Source.LAPTOP, anchor.getSource());
        assertEquals(ANCHOR_2026_UTC_MS + 1_000L, anchor.currentDisplayUtcMs());
    }

    @Test
    public void laptopAnchorOverwritesPeerAnchor() {
        FakeClock clock = new FakeClock(3_000_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        long peerUtc = ANCHOR_2026_UTC_MS - 10_000L;
        assertTrue(anchor.updateFromPeer(peerUtc));
        assertEquals(MonotonicClockAnchor.Source.PEER_ESTIMATED, anchor.getSource());
        assertTrue(anchor.hasValidCalendarDate());
        clock.nowMs += 500L;
        assertEquals(peerUtc + 500L, anchor.currentDisplayUtcMs());

        // 笔记本重连：权威锚点立即覆盖邻机估算并重新起算。
        clock.nowMs += 1_000L;
        anchor.updateFromLaptop(ANCHOR_2026_UTC_MS);
        assertEquals(MonotonicClockAnchor.Source.LAPTOP, anchor.getSource());
        assertEquals(ANCHOR_2026_UTC_MS, anchor.currentDisplayUtcMs());
        clock.nowMs += 250L;
        assertEquals(ANCHOR_2026_UTC_MS + 250L, anchor.currentDisplayUtcMs());
    }

    @Test
    public void uncalibratedReturnsFalseForCalendarDate() {
        FakeClock clock = new FakeClock(4_000_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        assertEquals(MonotonicClockAnchor.Source.UNCALIBRATED, anchor.getSource());
        assertFalse("无锚点降级态不得据此计算公历日期/黄历", anchor.hasValidCalendarDate());
        assertEquals(0L, anchor.currentDisplayUtcMs());

        // 无效输入不产生锚点。
        assertFalse(anchor.updateFromPeer(0L));
        assertEquals(MonotonicClockAnchor.Source.UNCALIBRATED, anchor.getSource());
        assertFalse(anchor.hasValidCalendarDate());

        // 邻机中继锚点可用后转为有效（PEER_ESTIMATED）。
        assertTrue(anchor.updateFromPeer(ANCHOR_2026_UTC_MS));
        assertEquals(MonotonicClockAnchor.Source.PEER_ESTIMATED, anchor.getSource());
        assertTrue(anchor.hasValidCalendarDate());
    }
}
