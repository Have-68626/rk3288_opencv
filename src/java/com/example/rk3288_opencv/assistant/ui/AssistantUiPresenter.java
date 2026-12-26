package com.example.rk3288_opencv.assistant.ui;

import com.example.rk3288_opencv.assistant.AssistantTodoItem;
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
 *   <li>无有效时钟锚点时展示统一主提示并暂停黄历翻日/展开，绝不展示虚构日期；</li>
 *   <li>解锁视图的待办行对 {@code [冲突副本]} 显示独立醒目标签；</li>
 *   <li>W3-4（A-12）：天气/节假日只进入 brief 投影、不重复写入扩展卡片；待办行与黄历各有
 *       可比较的渲染签名/key，供界面只在内容变化时重建子视图或重算黄历；</li>
 *   <li>模块关闭时总入口不启动桌面助手，既有主流程零变化。</li>
 * </ul>
 */
public final class AssistantUiPresenter {

    /**
     * 未校准时界面唯一一条统一主提示（brief W3-4）：既说明时间待校准，也说明黄历暂停翻日，
     * 避免原先四处堆叠「时间待校准」。
     */
    public static final String WAIT_BANNER = "时间待校准 · 黄历暂停翻日";
    public static final String ALMANAC_PAUSED_TEXT = WAIT_BANNER;
    public static final String CONFLICT_BADGE = "冲突副本";
    /**
     * 2A 人脸识别回调尚未接线：锁定态按钮已禁用并显示「人脸解锁（待接入）」，此常量保留作为
     * 未来接线时的 10s 窗口目标文案（既有单测断言其包含 10s）。
     */
    public static final String LOCK_FACE_HINT = "点击开启 10s 人脸解锁";

    /** 时钟来源类别：界面按类别从 strings.xml 加载文案（presenter 纯 Java 不持有 Context）。 */
    public static final int CLOCK_SOURCE_UNCALIBRATED = 0;
    public static final int CLOCK_SOURCE_LAPTOP = 1;
    public static final int CLOCK_SOURCE_PEER = 2;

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

    /**
     * 轻量时钟文本（每秒 ticker 只刷新这一部分）。动态来源文案由 Activity 按
     * {@code clockSourceKind} 从字符串资源加载；presenter 保持纯 Java、无 Android Context 依赖。
     */
    public static final class ClockState {
        public final String timeText;
        public final String dateText;
        public final boolean calibrated;
        public final int clockSourceKind;

        ClockState(String timeText, String dateText, boolean calibrated, int clockSourceKind) {
            this.timeText = timeText;
            this.dateText = dateText;
            this.calibrated = calibrated;
            this.clockSourceKind = clockSourceKind;
        }
    }

    /** 解锁态卡片投影（A-12a）：天气/节假日只进 briefLines，扩展卡片互不重复。 */
    public static final class HomeCardProjection {
        public final List<String> briefLines;
        public final List<FeedCardViewModel.ViewCard> extensionCards;

        HomeCardProjection(List<String> briefLines,
                           List<FeedCardViewModel.ViewCard> extensionCards) {
            this.briefLines = briefLines;
            this.extensionCards = extensionCards;
        }
    }

    public static final class LockUiState {
        public final String timeText;
        public final String dateText;
        public final int clockSourceKind;
        public final String waitBannerText;
        public final List<FeedCardViewModel.ViewCard> publicCards;
        public final String weatherText;
        public final String holidayText;
        public final String almanacSummary;
        public final TraditionalAlmanacSnapshot almanac;

        LockUiState(String timeText, String dateText, int clockSourceKind, String waitBannerText,
                    List<FeedCardViewModel.ViewCard> publicCards, String weatherText, String holidayText,
                    String almanacSummary, TraditionalAlmanacSnapshot almanac) {
            this.timeText = timeText;
            this.dateText = dateText;
            this.clockSourceKind = clockSourceKind;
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
        /** 天气/节假日 brief 投影（A-12a 去重后唯一来源）。 */
        public final List<String> briefLines;
        /** 扩展卡片投影：不含 weather/holiday/almanac，也不含待办。 */
        public final List<FeedCardViewModel.ViewCard> extensionCards;
        public final List<String> almanacDetailLines;
        public final boolean almanacPaused;
        public final String timeText;
        public final String dateText;

        HomeUiState(List<TodoRow> todos, List<String> briefLines,
                    List<FeedCardViewModel.ViewCard> extensionCards,
                    List<String> almanacDetailLines, boolean almanacPaused,
                    String timeText, String dateText) {
            this.todos = todos;
            this.briefLines = briefLines;
            this.extensionCards = extensionCards;
            this.almanacDetailLines = almanacDetailLines;
            this.almanacPaused = almanacPaused;
            this.timeText = timeText;
            this.dateText = dateText;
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

    /** 轻量时钟状态：不计算黄历，供每秒 ticker 仅刷新时间/日期/时钟来源。 */
    public ClockState buildClockState() {
        boolean calibrated = anchor != null && anchor.hasValidCalendarDate();
        return clockStateFor(calibrated);
    }

    /**
     * 黄历渲染 key（W3-4 A-12b）：同一分钟内重复渲染 key 不变（免重算）；跨分钟/跨日或
     * 校准状态变化时 key 变化（触发重算）。
     */
    public static String almanacRenderKey(long utcMs, boolean calibrated) {
        if (!calibrated) {
            return "uncalibrated";
        }
        return "calibrated:" + formatDate(utcMs) + " " + formatTime(utcMs);
    }

    /** 当前锚点对应的黄历渲染 key（无锚点/未校准为固定 uncalibrated）。 */
    public String currentAlmanacRenderKey() {
        if (anchor == null || !anchor.hasValidCalendarDate()) {
            return almanacRenderKey(0L, false);
        }
        return almanacRenderKey(anchor.currentDisplayUtcMs(), true);
    }

    /**
     * 待办行渲染签名（W3-4 A-12b）：顺序敏感地包含 todoId/title/note/completed/conflictCopy/
     * badgeText；签名不变时界面不得 removeAllViews 重建待办子视图。
     */
    public static String todoSignature(List<TodoRow> rows) {
        StringBuilder sb = new StringBuilder();
        if (rows == null) {
            return "";
        }
        sb.append(rows.size()).append('|');
        for (TodoRow row : rows) {
            if (row == null) {
                sb.append("null;");
                continue;
            }
            appendField(sb, row.todoId);
            appendField(sb, row.title);
            appendField(sb, row.note);
            sb.append(row.completed ? '1' : '0');
            sb.append(row.conflictCopy ? '1' : '0');
            appendField(sb, row.badgeText);
        }
        return sb.toString();
    }

    private static void appendField(StringBuilder sb, String value) {
        if (value == null) {
            sb.append("-1:");
            return;
        }
        sb.append(value.length()).append(':').append(value).append(';');
    }

    /** 单张卡片的一行展示文本（带新鲜度后缀）。 */
    public static String formatCardLine(FeedCardViewModel.ViewCard c) {
        if (c == null) {
            return "";
        }
        String line = (c.title == null ? "" : c.title) + ": " + (c.summary == null ? "" : c.summary);
        if (c.freshnessText != null && !c.freshnessText.isEmpty()) {
            line = line + "（" + c.freshnessText + "）";
        }
        return line;
    }

    /**
     * 解锁态卡片投影（W3-4 A-12a）：weather/holiday 只进入 brief；almanac 由黄历卡独立渲染；
     * 其余卡片（alert/custom 等）进入 extensionCards，不丢失。
     */
    public static HomeCardProjection projectHomeCards(List<FeedCardViewModel.ViewCard> cards) {
        List<String> briefLines = new ArrayList<String>();
        List<FeedCardViewModel.ViewCard> extensions = new ArrayList<FeedCardViewModel.ViewCard>();
        if (cards != null) {
            for (FeedCardViewModel.ViewCard c : cards) {
                if (c == null) {
                    continue;
                }
                if ("almanac".equals(c.cardType)) {
                    continue;
                }
                if ("weather".equals(c.cardType) || "holiday".equals(c.cardType)) {
                    briefLines.add(formatCardLine(c));
                } else {
                    extensions.add(c);
                }
            }
        }
        return new HomeCardProjection(briefLines, extensions);
    }

    public LockUiState buildLockUiState() {
        TraditionalAlmanacSnapshot almanac = currentAlmanac();
        if (feedCards != null) {
            feedCards.setAlmanacSnapshot(almanac);
        }
        boolean calibrated = isCalibrated(almanac);
        ClockState clockState = clockStateFor(calibrated);
        String waitBanner = calibrated ? "" : WAIT_BANNER;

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
        return new LockUiState(clockState.timeText, clockState.dateText, clockState.clockSourceKind,
                waitBanner, publicCards, weatherText, holidayText, almanacSummary, almanac);
    }

    public HomeUiState buildHomeUiState() {
        TraditionalAlmanacSnapshot almanac = currentAlmanac();
        if (feedCards != null) {
            feedCards.setAlmanacSnapshot(almanac);
        }
        boolean calibrated = isCalibrated(almanac);
        ClockState clockState = clockStateFor(calibrated);

        List<TodoRow> todos = new ArrayList<TodoRow>();
        List<FeedCardViewModel.ViewCard> cardPool = new ArrayList<FeedCardViewModel.ViewCard>();
        if (feedCards != null) {
            for (FeedCardViewModel.ViewCard c : feedCards.buildUnlockedCards()) {
                if (c == null) {
                    continue;
                }
                if ("todo".equals(c.cardType) && c.todo != null) {
                    todos.add(toTodoRow(c));
                } else {
                    cardPool.add(c);
                }
            }
        }
        HomeCardProjection projection = projectHomeCards(cardPool);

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
        return new HomeUiState(todos, projection.briefLines,
                projection.extensionCards, detailLines, paused,
                clockState.timeText, clockState.dateText);
    }

    /**
     * 从本地待办存储投影出的轻量待办行列表（不构建卡片堆/不重算黄历），供 Home 每秒按
     * 行签名差分决定是否重建待办子视图（A-12b，外部同步变化后最多 1 秒内可感知）。
     */
    public static List<TodoRow> todoRowsFromItems(List<AssistantTodoItem> items) {
        List<TodoRow> todos = new ArrayList<TodoRow>();
        if (items != null) {
            for (AssistantTodoItem item : items) {
                if (item == null) {
                    continue;
                }
                todos.add(todoRowFrom(item));
            }
        }
        return todos;
    }

    /** 仅构建解锁态卡片投影（供 Home 卡片区渲染，不重算待办行）。 */
    public HomeCardProjection buildHomeCardProjection() {
        TraditionalAlmanacSnapshot almanac = currentAlmanac();
        if (feedCards != null) {
            feedCards.setAlmanacSnapshot(almanac);
        }
        List<FeedCardViewModel.ViewCard> cardPool = new ArrayList<FeedCardViewModel.ViewCard>();
        if (feedCards != null) {
            for (FeedCardViewModel.ViewCard c : feedCards.buildUnlockedCards()) {
                if (c == null) {
                    continue;
                }
                if ("todo".equals(c.cardType) && c.todo != null) {
                    continue;
                }
                cardPool.add(c);
            }
        }
        return projectHomeCards(cardPool);
    }

    /** 仅构建解锁态黄历摘要文本（供 Home 按分钟 key 触发重算）。 */
    public String buildHomeAlmanacSummary() {
        TraditionalAlmanacSnapshot snap = currentAlmanac();
        if (snap == null || snap.calibrationRequired) {
            return ALMANAC_PAUSED_TEXT;
        }
        return snap.lunarDate + " · " + snap.ganZhiDay + "日\n宜: " + join(snap.recommends)
                + "\n忌: " + join(snap.avoids) + "\n冲煞: " + snap.chongSha
                + " · 值星: " + snap.dutyStar + " · 胎神: " + snap.fetalGod;
    }

    private static TodoRow toTodoRow(FeedCardViewModel.ViewCard c) {
        return todoRowFrom(c.todo);
    }

    private static TodoRow todoRowFrom(AssistantTodoItem item) {
        boolean conflict = item.isConflictCopy
                || (item.title != null && item.title.startsWith("[冲突副本]"));
        return new TodoRow(item.todoId, item.title, item.note,
                item.completed, conflict, conflict ? CONFLICT_BADGE : "");
    }

    private ClockState clockStateFor(boolean calibrated) {
        if (!calibrated) {
            return new ClockState("--:--", WAIT_BANNER, false, CLOCK_SOURCE_UNCALIBRATED);
        }
        long utcMs = anchor.currentDisplayUtcMs();
        int kind = anchor.getSource() == MonotonicClockAnchor.Source.LAPTOP
                ? CLOCK_SOURCE_LAPTOP : CLOCK_SOURCE_PEER;
        return new ClockState(formatTime(utcMs), formatDate(utcMs) + " " + weekday(utcMs),
                true, kind);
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
