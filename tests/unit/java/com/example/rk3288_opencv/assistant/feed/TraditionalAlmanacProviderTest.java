package com.example.rk3288_opencv.assistant.feed;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotEquals;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertTrue;

import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;
import com.tyme.lunar.LunarDay;
import com.tyme.lunar.LunarHour;
import com.tyme.lunar.LunarMonth;
import com.tyme.lunar.LunarYear;
import com.tyme.sixtycycle.SixtyCycleHour;
import com.tyme.solar.SolarTime;

import org.junit.Test;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

/** A3-3：传统电子黄历 Provider（tyme4j）字段完整性与零墙钟约束。 */
public class TraditionalAlmanacProviderTest {

    // 2026-02-17T04:00:00Z = UTC+8 2026-02-17 12:00（农历丙午年正月初一 午时）
    private static final long KNOWN_UTC_MS = 1_771_300_800_000L;

    static final class FakeClock implements ElapsedRealtimeClock {
        long nowMs;

        FakeClock(long start) {
            nowMs = start;
        }

        @Override
        public long elapsedRealtimeMs() {
            return nowMs;
        }
    }

    private static Path sourceRoot() {
        Path root = Paths.get(System.getProperty("user.dir")).toAbsolutePath();
        while (root != null && !Files.isRegularFile(
                root.resolve("src/java/com/example/rk3288_opencv/assistant/feed/TraditionalAlmanacProvider.java"))) {
            root = root.getParent();
        }
        if (root == null) throw new IllegalStateException("未找到 TraditionalAlmanacProvider 源码根目录");
        return root;
    }

    @Test
    public void computesCompleteTraditionalFieldsForKnownDate() throws Exception {
        FakeClock clock = new FakeClock(50_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        anchor.updateFromLaptop(KNOWN_UTC_MS);

        TraditionalAlmanacSnapshot snap = TraditionalAlmanacProvider.compute(anchor);
        assertFalse(snap.calibrationRequired);

        // 公历/农历与干支（2026-02-17 春节，立春后 庚寅月，午时）。
        assertEquals("2026-02-17", snap.solarDate);
        assertEquals("农历丙午年正月初一", snap.lunarDate);
        assertEquals("丙午", snap.ganZhiYear);
        assertEquals("庚寅", snap.ganZhiMonth);
        assertEquals("壬戌", snap.ganZhiDay);
        assertEquals("丙午", snap.ganZhiHour);
        assertEquals("马", snap.zodiac);
        assertEquals("立春", snap.solarTerm);

        // 宜/忌（与 tyme4j 1.5.5 输出一致且非空）。
        assertTrue(snap.recommends.contains("祭祀"));
        assertTrue(snap.recommends.contains("破土"));
        assertTrue(snap.avoids.contains("嫁娶"));
        assertTrue(snap.avoids.contains("入宅"));
        assertFalse(snap.avoids.contains("无"));

        // 十二时辰吉凶：12 项、子时起、时辰与黄道/黑道吉凶准确。
        assertEquals(12, snap.twelveHourFortune.size());
        assertEquals("子时 凶(天牢/黑道)", snap.twelveHourFortune.get(0));
        assertEquals("午时 凶(天刑/黑道)", snap.twelveHourFortune.get(6));
        assertEquals("亥时 吉(玉堂/黄道)", snap.twelveHourFortune.get(11));

        // 冲煞：戌日冲辰龙、煞北。
        assertEquals("冲龙煞北", snap.chongSha);

        // 吉神方位：喜神/福神/财神/阳贵神。
        assertEquals("南", snap.auspiciousDirections.get("喜神"));
        assertEquals("西北", snap.auspiciousDirections.get("福神"));
        assertEquals("南", snap.auspiciousDirections.get("财神"));
        assertEquals("东", snap.auspiciousDirections.get("贵神"));

        // 建除十二值星、二十八星宿、胎神、彭祖百忌。
        assertEquals("成", snap.dutyStar);
        assertEquals("室", snap.twentyEightStar);
        assertEquals("吉", snap.twentyEightStarLuck);
        assertEquals("仓库栖 外东南", snap.fetalGod);
        assertNotNull(snap.pengZuTaboo);
        assertTrue(snap.pengZuTaboo.contains("壬不泱水"));
        assertTrue(snap.pengZuTaboo.contains("戌不吃犬"));

        // 全部核心字段非空。
        for (String field : new String[] {snap.solarDate, snap.lunarDate, snap.ganZhiYear, snap.ganZhiMonth,
                snap.ganZhiDay, snap.ganZhiHour, snap.zodiac, snap.solarTerm, snap.chongSha, snap.dutyStar,
                snap.twentyEightStar, snap.fetalGod, snap.pengZuTaboo}) {
            assertFalse("字段不得为空", field == null || field.isEmpty());
        }

        // 单调时钟推进 2 小时后时辰应随时辰变化（11:00→13:00 仍午→未？12:00 午时，+2h=14:00 未时）。
        clock.nowMs += 2L * 3600L * 1000L;
        TraditionalAlmanacSnapshot later = TraditionalAlmanacProvider.compute(anchor);
        assertEquals("丁未", later.ganZhiHour);

        // 结构守卫：Provider 不得读取系统墙钟。
        Path source = sourceRoot().resolve(
                "src/java/com/example/rk3288_opencv/assistant/feed/TraditionalAlmanacProvider.java");
        String text = new String(Files.readAllBytes(source), StandardCharsets.UTF_8);
        assertFalse(text.contains("new Date("));
        assertFalse(text.contains("Calendar.getInstance"));
        assertFalse(text.contains("System.currentTimeMillis"));
    }

    @Test
    public void returnsCalibrationRequiredWhenAnchorUncalibrated() {
        FakeClock clock = new FakeClock(10_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        TraditionalAlmanacSnapshot snap = TraditionalAlmanacProvider.compute(anchor);
        assertTrue("无有效锚点必须返回 calibrationRequired=true", snap.calibrationRequired);
        assertTrue(snap.recommends.isEmpty());
        assertTrue(snap.avoids.isEmpty());
        assertTrue(snap.twelveHourFortune.isEmpty());
        assertTrue(snap.solarDate == null || snap.solarDate.isEmpty());
        assertTrue(snap.lunarDate == null || snap.lunarDate.isEmpty());

        // 邻机中继锚点有效后即可正常计算。
        anchor.updateFromPeer(KNOWN_UTC_MS);
        TraditionalAlmanacSnapshot calibrated = TraditionalAlmanacProvider.compute(anchor);
        assertFalse(calibrated.calibrationRequired);
        assertEquals("2026-02-17", calibrated.solarDate);
    }

    @Test
    public void crossUtcDayBoundaryUsesUtcPlus8ForDateAndHourPillar() throws Exception {
        FakeClock clock = new FakeClock(10_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        // 2026-12-20T18:00:00Z 在 UTC+8 已是 2026-12-21 02:00（丑时），跨 UTC 日界。
        anchor.updateFromLaptop(1_797_789_600_000L);

        TraditionalAlmanacSnapshot snap = TraditionalAlmanacProvider.compute(anchor);
        assertFalse(snap.calibrationRequired);
        assertEquals("跨 UTC 日界必须按 UTC+8 翻日", "2026-12-21", snap.solarDate);

        SolarTime expectedSolar = SolarTime.fromYmdHms(2026, 12, 21, 2, 0, 0);
        LunarHour expectedLunarHour = expectedSolar.getLunarHour();
        LunarDay expectedLunarDay = expectedLunarHour.getLunarDay();
        LunarMonth expectedLunarMonth = expectedLunarDay.getLunarMonth();
        LunarYear expectedLunarYear = expectedLunarMonth.getLunarYear();
        assertEquals("农历必须按本地 2026-12-21 计算",
                expectedLunarYear.getName() + expectedLunarMonth.getName() + expectedLunarDay.getName(),
                snap.lunarDate);

        SixtyCycleHour expectedHour = SixtyCycleHour.fromSolarTime(expectedSolar);
        assertEquals("日柱必须按本地 2026-12-21 计算", expectedHour.getDay().getName(), snap.ganZhiDay);
        assertEquals("时辰柱必须对应 UTC+8 本地 02:00 丑时",
                expectedHour.getSixtyCycle().getName(), snap.ganZhiHour);

        // 与按 UTC 18:00（酉时）计算的结果区分，防止回退成 UTC 时分。
        SixtyCycleHour wrongUtcHour = SixtyCycleHour.fromSolarTime(
                SolarTime.fromYmdHms(2026, 12, 20, 18, 0, 0));
        assertNotEquals("不得按 UTC 18:00 生成时辰柱",
                wrongUtcHour.getSixtyCycle().getName(), snap.ganZhiHour);

        assertEquals(12, snap.twelveHourFortune.size());

        // 结构守卫：不得依赖系统默认时区。
        Path source = sourceRoot().resolve(
                "src/java/com/example/rk3288_opencv/assistant/feed/TraditionalAlmanacProvider.java");
        String text = new String(Files.readAllBytes(source), StandardCharsets.UTF_8);
        assertFalse("黄历不得依赖系统默认时区", text.contains("TimeZone.getDefault"));
        assertFalse(text.contains("ZoneId.systemDefault"));
    }
}
