package com.example.rk3288_opencv.assistant.ui;

import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;
import com.example.rk3288_opencv.assistant.feed.FeedCardViewModel;
import com.example.rk3288_opencv.assistant.feed.TraditionalAlmanacProvider;
import com.example.rk3288_opencv.assistant.feed.TraditionalAlmanacSnapshot;
import com.example.rk3288_opencv.assistant.lock.DeviceLockStateMachine;

import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/**
 * 1920×1080 锁定态/解锁态双态界面视图模型（A4-3）。纯 Java，可在 JVM 单测直接验证：
 * <ul>
 *   <li>锁屏视图严格只暴露 {@code public_lockscreen} 公开卡片与黄历摘要，绝不包含私人待办；</li>
 *   <li>无有效时钟锚点时展示「时间待校准」并暂停黄历翻日/展开，绝不展示虚构日期；</li>
 *   <li>解锁视图的待办行对 {@code [冲突副本]} 显示独立醒目标签；</li>
 *   <li>模块关闭时总入口不启动桌面助手，既有主流程零变化。</li>
 * </ul>
 */
public final class AssistantUiPresenter {

    public static final String WAIT_BANNER = "时间待校准";
    public static final String ALMANAC_PAUSED_TEXT = "时间待校准，暂停翻日";
    public static final String CONFLICT_BADGE = "冲突副本";
    public static final String LOCK_FACE_HINT = "点击开启 10s 人脸解锁";

    private static final long DISPLAY_UTC_OFFSET_MS = 8L * 3600_000L;
    private static final String[] WEEKDAYS = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};

    public static final class TodoRow {
        public final String todoId;
        public final String title;
        public final String note;
        public final boolean completed;
        public final boolean conflictCopy;
        public final String badgeText;

        TodoRow(String todoId, String title, String note, boolean completed,
                boolean conflictCopy, String badgeText) {
            this.todoId = todoId == null ? "" : todoId;
            this.title = title == null ? "" : title;
            this.note = note == null ? "" : note;
            this.completed = completed;
            this.conflictCopy = conflictCopy;
            this.badgeText = badgeText == null ? "" : badgeText;
        }
    }

    public static final class LockUiState {
        public final String timeText;
        public final String dateText;
        public final String clockSourceText;
        public final String waitBannerText;
        public final List<FeedCardViewModel.ViewCard> publicCards;
        public final String weatherText;
        public final String holidayText;
        public final String almanacSummary;
        public final TraditionalAlmanacSnapshot almanac;

        LockUiState(String timeText, String dateText, String clockSourceText, String waitBannerText,
                    List<FeedCardViewModel.ViewCard> publicCards, String weatherText, String holidayText,
                    String almanacSummary, TraditionalAlmanacSnapshot almanac) {
            this.timeText = timeText;
            this.dateText = dateText;
            this.clockSourceText = clockSourceText;
            this.waitBannerText = waitBannerText;
            this.publicCards = publicCards;
            this.weatherText = weatherText;
            this.holidayText = holidayText;
            this.almanacSummary = almanacSummary;
            this.almanac = almanac;
        }
    }

    public static final class HomeUiState {
        public final List<TodoRow> todos;
        public final List<FeedCardViewModel.ViewCard> extensionCards;
        public final List<String> almanacDetailLines;
        public final boolean almanacPaused;
        public final String timeText;
        public final String dateText;
        public final String clockSourceText;

        HomeUiState(List<TodoRow> todos, List<FeedCardViewModel.ViewCard> extensionCards,
                    List<String> almanacDetailLines, boolean almanacPaused,
                    String timeText, String dateText, String clockSourceText) {
            this.todos = todos;
            this.extensionCards = extensionCards;
            this.almanacDetailLines = almanacDetailLines;
            this.almanacPaused = almanacPaused;
            this.timeText = timeText;
            this.dateText = dateText;
            this.clockSourceText = clockSourceText;
        }
    }

    private final FeedCardViewModel feedCards;
    private final MonotonicClockAnchor anchor;
    private final DeviceLockStateMachine lockStateMachine;

    public AssistantUiPresenter(FeedCardViewModel feedCards, MonotonicClockAnchor anchor,
                                DeviceLockStateMachine lockStateMachine) {
        this.feedCards = feedCards;
        this.anchor = anchor;
        this.lockStateMachine = lockStateMachine;
    }

    public DeviceLockStateMachine getLockStateMachine() {
        return lockStateMachine;
    }

    /** 模块总开关关闭时总入口不启动桌面助手，保持既有主流程零变化。 */
    public static boolean shouldLaunchAssistant(boolean assistantModeEnabled) {
        return assistantModeEnabled;
    }

    public TraditionalAlmanacSnapshot currentAlmanac() {
        if (anchor == null) {
            TraditionalAlmanacSnapshot missing = new TraditionalAlmanacSnapshot();
            missing.calibrationRequired = true;
            return missing;
        }
        return TraditionalAlmanacProvider.compute(anchor);
    }

    public LockUiState buildLockUiState() {
        TraditionalAlmanacSnapshot almanac = currentAlmanac();
        if (feedCards != null) {
            feedCards.setAlmanacSnapshot(almanac);
        }
        boolean calibrated = isCalibrated(almanac);
        String timeText;
        String dateText;
        String clockSourceText;
        String waitBanner;
        if (!calibrated) {
            timeText = "--:--";
            dateText = WAIT_BANNER;
            clockSourceText = "时钟来源：" + WAIT_BANNER;
            waitBanner = WAIT_BANNER;
        } else {
            long utcMs = anchor.currentDisplayUtcMs();
            timeText = formatTime(utcMs);
            dateText = formatDate(utcMs) + " " + weekday(utcMs);
            clockSourceText = anchor.getSource() == MonotonicClockAnchor.Source.LAPTOP
                    ? "时钟来源：笔记本已校准" : "时钟来源：邻机估算";
            waitBanner = "";
        }

        List<FeedCardViewModel.ViewCard> publicCards = new ArrayList<FeedCardViewModel.ViewCard>();
        String weatherText = "";
        String holidayText = "";
        String almanacSummary = calibrated ? "" : ALMANAC_PAUSED_TEXT;
        if (feedCards != null) {
            for (FeedCardViewModel.ViewCard c : feedCards.buildLockedCards()) {
                if (c == null) {
                    continue;
                }
                // 二次防线：锁屏绝不暴露私有卡片/待办。
                if (!FeedCardViewModel.VISIBILITY_PUBLIC.equals(c.visibility)) {
                    continue;
                }
                if ("todo".equals(c.cardType) || c.todo != null) {
                    continue;
                }
                publicCards.add(c);
                if ("weather".equals(c.cardType)) {
                    weatherText = c.summary == null ? "" : c.summary;
                    if (c.freshnessText != null && !c.freshnessText.isEmpty()) {
                        weatherText = weatherText + "（" + c.freshnessText + "）";
                    }
                } else if ("holiday".equals(c.cardType)) {
                    holidayText = c.summary == null ? "" : c.summary;
                } else if ("almanac".equals(c.cardType) && calibrated) {
                    almanacSummary = c.summary == null ? "" : c.summary;
                }
            }
        }
        if (almanacSummary.isEmpty() && calibrated) {
            almanacSummary = almanac.lunarDate + " " + almanac.ganZhiDay + "日";
        }
        return new LockUiState(timeText, dateText, clockSourceText, waitBanner,
                publicCards, weatherText, holidayText, almanacSummary, almanac);
    }

    public HomeUiState buildHomeUiState() {
        TraditionalAlmanacSnapshot almanac = currentAlmanac();
        if (feedCards != null) {
            feedCards.setAlmanacSnapshot(almanac);
        }
        boolean calibrated = isCalibrated(almanac);
        String timeText = "--:--";
        String dateText = WAIT_BANNER;
        String clockSourceText = "时钟来源：" + WAIT_BANNER;
        if (calibrated) {
            long utcMs = anchor.currentDisplayUtcMs();
            timeText = formatTime(utcMs);
            dateText = formatDate(utcMs) + " " + weekday(utcMs);
            clockSourceText = anchor.getSource() == MonotonicClockAnchor.Source.LAPTOP
                    ? "时钟来源：笔记本已校准" : "时钟来源：邻机估算";
        }

        List<TodoRow> todos = new ArrayList<TodoRow>();
        List<FeedCardViewModel.ViewCard> extensionCards = new ArrayList<FeedCardViewModel.ViewCard>();
        if (feedCards != null) {
            for (FeedCardViewModel.ViewCard c : feedCards.buildUnlockedCards()) {
                if (c == null) {
                    continue;
                }
                if ("todo".equals(c.cardType) && c.todo != null) {
                    boolean conflict = c.todo.isConflictCopy
                            || (c.todo.title != null && c.todo.title.startsWith("[冲突副本]"));
                    todos.add(new TodoRow(c.todo.todoId, c.todo.title, c.todo.note,
                            c.todo.completed, conflict, conflict ? CONFLICT_BADGE : ""));
                } else {
                    extensionCards.add(c);
                }
            }
        }

        List<String> detailLines = new ArrayList<String>();
        boolean paused = !calibrated;
        if (!paused) {
            detailLines.add("公历: " + almanac.solarDate);
            detailLines.add("农历: " + almanac.lunarDate + " · 生肖" + almanac.zodiac);
            detailLines.add("干支: " + almanac.ganZhiYear + "年 " + almanac.ganZhiMonth + "月 "
                    + almanac.ganZhiDay + "日 " + almanac.ganZhiHour + "时");
            detailLines.add("节气: " + almanac.solarTerm);
            detailLines.add("宜: " + join(almanac.recommends));
            detailLines.add("忌: " + join(almanac.avoids));
            detailLines.add("十二时辰吉凶: " + join(almanac.twelveHourFortune));
            detailLines.add("冲煞: " + almanac.chongSha);
            detailLines.add("吉神方位: " + formatDirections(almanac.auspiciousDirections));
            detailLines.add("值星: " + almanac.dutyStar);
            detailLines.add("二十八宿: " + almanac.twentyEightStar + "（" + almanac.twentyEightStarLuck + "）");
            detailLines.add("胎神: " + almanac.fetalGod);
            detailLines.add("彭祖百忌: " + almanac.pengZuTaboo);
        }
        return new HomeUiState(todos, extensionCards, detailLines, paused,
                timeText, dateText, clockSourceText);
    }

    private boolean isCalibrated(TraditionalAlmanacSnapshot almanac) {
        return anchor != null && almanac != null && !almanac.calibrationRequired
                && anchor.hasValidCalendarDate();
    }

    private static String join(List<String> items) {
        StringBuilder sb = new StringBuilder();
        if (items != null) {
            for (int i = 0; i < items.size(); i++) {
                if (i > 0) sb.append('、');
                sb.append(items.get(i));
            }
        }
        return sb.toString();
    }

    private static String formatDirections(Map<String, String> directions) {
        StringBuilder sb = new StringBuilder();
        if (directions != null) {
            for (Map.Entry<String, String> e : directions.entrySet()) {
                if (sb.length() > 0) sb.append(" · ");
                sb.append(e.getKey()).append(e.getValue());
            }
        }
        return sb.toString();
    }

    static String formatTime(long utcMs) {
        long localMs = utcMs + DISPLAY_UTC_OFFSET_MS;
        long days = floorDiv(localMs, 86_400_000L);
        long msOfDay = localMs - days * 86_400_000L;
        int hour = (int) (msOfDay / 3_600_000L);
        int minute = (int) ((msOfDay % 3_600_000L) / 60_000L);
        return pad2(hour) + ":" + pad2(minute);
    }

    static String formatDate(long utcMs) {
        long localMs = utcMs + DISPLAY_UTC_OFFSET_MS;
        long days = floorDiv(localMs, 86_400_000L);
        int[] ymd = civilFromDays(days);
        return pad4(ymd[0]) + "-" + pad2(ymd[1]) + "-" + pad2(ymd[2]);
    }

    static String weekday(long utcMs) {
        long localMs = utcMs + DISPLAY_UTC_OFFSET_MS;
        long days = floorDiv(localMs, 86_400_000L);
        int idx = (int) ((days + 4L) % 7L);
        if (idx < 0) idx += 7;
        return WEEKDAYS[idx];
    }

    private static long floorDiv(long a, long b) {
        long q = a / b;
        if ((a % b != 0L) && ((a ^ b) < 0L)) {
            q--;
        }
        return q;
    }

    private static int[] civilFromDays(long z) {
        z += 719468L;
        long era = (z >= 0L ? z : z - 146096L) / 146097L;
        long doe = z - era * 146097L;
        long yoe = (doe - doe / 1460L + doe / 36524L - doe / 146096L) / 365L;
        long y = yoe + era * 400L;
        long doy = doe - (365L * yoe + yoe / 4L - yoe / 100L);
        long mp = (5L * doy + 2L) / 153L;
        long d = doy - (153L * mp + 2L) / 5L + 1L;
        long m = mp + (mp < 10L ? 3L : -9L);
        y += (m <= 2L ? 1L : 0L);
        return new int[]{(int) y, (int) m, (int) d};
    }

    private static String pad2(int v) {
        return v < 10 ? "0" + v : String.valueOf(v);
    }

    private static String pad4(int v) {
        String s = String.valueOf(v);
        while (s.length() < 4) {
            s = "0" + s;
        }
        return s;
    }
}
