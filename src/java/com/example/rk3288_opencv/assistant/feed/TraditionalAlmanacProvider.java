package com.example.rk3288_opencv.assistant.feed;

import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;
import com.tyme.culture.Taboo;
import com.tyme.culture.pengzu.PengZu;
import com.tyme.culture.star.twelve.TwelveStar;
import com.tyme.culture.star.twentyeight.TwentyEightStar;
import com.tyme.lunar.LunarDay;
import com.tyme.lunar.LunarHour;
import com.tyme.lunar.LunarMonth;
import com.tyme.lunar.LunarYear;
import com.tyme.sixtycycle.EarthBranch;
import com.tyme.sixtycycle.HeavenStem;
import com.tyme.sixtycycle.SixtyCycle;
import com.tyme.sixtycycle.SixtyCycleDay;
import com.tyme.sixtycycle.SixtyCycleHour;
import com.tyme.solar.SolarTime;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;

/**
 * 传统电子黄历 Provider（A3-3）：基于 MIT 库 tyme4j 按单调时钟锚点的显示 UTC 时间计算
 * 完整传统黄历字段。零墙钟依赖：日期时间仅由 {@link MonotonicClockAnchor#currentDisplayUtcMs()}
 * 推导；黄历按固定 UTC+8（与 {@code AssistantUiPresenter} 显示时间一致，不依赖系统默认时区
 * 数据库）换算公历日期与时辰，锚点未校准时返回 {@code calibrationRequired = true}。
 */
public final class TraditionalAlmanacProvider {

    /** 固定显示偏移 UTC+8：与界面时间一致，跨 UTC 日界（本地 00:00–07:59）黄历才不翻错日。 */
    private static final long DISPLAY_UTC_OFFSET_MS = 8L * 3_600_000L;

    private TraditionalAlmanacProvider() {}

    public static TraditionalAlmanacSnapshot compute(MonotonicClockAnchor anchor) {
        TraditionalAlmanacSnapshot snap = new TraditionalAlmanacSnapshot();
        if (anchor == null || !anchor.hasValidCalendarDate()) {
            snap.calibrationRequired = true;
            return snap;
        }
        final long displayUtcMs = anchor.currentDisplayUtcMs();
        final long localMs = displayUtcMs + DISPLAY_UTC_OFFSET_MS;
        final long days = Math.floorDiv(localMs, 86_400_000L);
        final long msOfDay = Math.floorMod(localMs, 86_400_000L);
        final int[] ymd = civilFromDays(days);
        final int year = ymd[0];
        final int month = ymd[1];
        final int day = ymd[2];
        final int hour = (int) (msOfDay / 3_600_000L);
        final int minute = (int) ((msOfDay % 3_600_000L) / 60_000L);
        final int second = (int) ((msOfDay % 60_000L) / 1000L);

        snap.calibrationRequired = false;
        snap.solarDate = String.format(Locale.ROOT, "%04d-%02d-%02d", year, month, day);

        final SolarTime solarTime = SolarTime.fromYmdHms(year, month, day, hour, minute, second);
        final LunarHour lunarHour = solarTime.getLunarHour();
        final LunarDay lunarDay = lunarHour.getLunarDay();
        final LunarMonth lunarMonth = lunarDay.getLunarMonth();
        final LunarYear lunarYear = lunarMonth.getLunarYear();
        snap.lunarDate = lunarYear.getName() + lunarMonth.getName() + lunarDay.getName();

        final SixtyCycleHour sixtyCycleHour = SixtyCycleHour.fromSolarTime(solarTime);
        snap.ganZhiYear = sixtyCycleHour.getYear().getName();
        snap.ganZhiMonth = sixtyCycleHour.getMonth().getName();
        snap.ganZhiDay = sixtyCycleHour.getDay().getName();
        snap.ganZhiHour = sixtyCycleHour.getSixtyCycle().getName();
        snap.zodiac = lunarYear.getSixtyCycle().getEarthBranch().getZodiac().getName();
        snap.solarTerm = solarTime.getTerm().getName();

        final SixtyCycleDay sixtyCycleDay = sixtyCycleHour.getSixtyCycleDay();
        snap.recommends = names(sixtyCycleDay.getRecommends());
        snap.avoids = names(sixtyCycleDay.getAvoids());

        snap.twelveHourFortune = new ArrayList<>();
        for (SixtyCycleHour h : sixtyCycleDay.getHours()) {
            final String branchName = h.getSixtyCycle().getEarthBranch().getName();
            final TwelveStar star = h.getTwelveStar();
            final String luck = star.getEcliptic().getLuck().getName();
            snap.twelveHourFortune.add(branchName + "时 " + luck + "(" + star.getName() + "/"
                    + star.getEcliptic().getName() + ")");
        }

        final SixtyCycle dayCycle = sixtyCycleDay.getSixtyCycle();
        final EarthBranch dayBranch = dayCycle.getEarthBranch();
        snap.chongSha = "冲" + dayBranch.getOpposite().getZodiac().getName() + "煞" + dayBranch.getOminous().getName();

        final HeavenStem dayStem = dayCycle.getHeavenStem();
        snap.auspiciousDirections = new LinkedHashMap<>();
        snap.auspiciousDirections.put("喜神", dayStem.getJoyDirection().getName());
        snap.auspiciousDirections.put("福神", dayStem.getMascotDirection().getName());
        snap.auspiciousDirections.put("财神", dayStem.getWealthDirection().getName());
        snap.auspiciousDirections.put("贵神", dayStem.getYangDirection().getName());

        snap.dutyStar = sixtyCycleDay.getDuty().getName();
        final TwentyEightStar star28 = sixtyCycleDay.getTwentyEightStar();
        snap.twentyEightStar = star28.getName();
        snap.twentyEightStarLuck = star28.getLuck().getName();
        snap.fetalGod = sixtyCycleDay.getFetusDay().getName();
        snap.pengZuTaboo = PengZu.fromSixtyCycle(dayCycle).getName();
        return snap;
    }

    private static List<String> names(List<Taboo> items) {
        List<String> out = new ArrayList<>();
        if (items == null) return out;
        for (Taboo t : items) {
            out.add(t.getName());
        }
        return out;
    }

    /** 自 1970-01-01 起的天数 → 本地（UTC+8）公历年月日（纯公历算法，零时区/墙钟依赖）。 */
    private static int[] civilFromDays(long daysSinceEpoch) {
        final long z = daysSinceEpoch + 719468L;
        final long era = (z >= 0 ? z : z - 146096L) / 146097L;
        final long doe = z - era * 146097L;
        final long yoe = (doe - doe / 1460L + doe / 36524L - doe / 146096L) / 365L;
        long y = yoe + era * 400L;
        final long doy = doe - (365L * yoe + yoe / 4L - yoe / 100L);
        final long mp = (5L * doy + 2L) / 153L;
        final long d = doy - (153L * mp + 2L) / 5L + 1L;
        final long m = mp + (mp < 10L ? 3L : -9L);
        y += (m <= 2L) ? 1L : 0L;
        return new int[] {(int) y, (int) m, (int) d};
    }
}
