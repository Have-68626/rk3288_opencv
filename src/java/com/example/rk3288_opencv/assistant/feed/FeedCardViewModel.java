package com.example.rk3288_opencv.assistant.feed;

import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.AssistantTodoItem;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * 4 类基础卡片视图模型（A3-3）：待办 / 黄历 / 节假日 / 天气。
 * <ul>
 *   <li>锁屏视图严格仅保留 {@code public_lockscreen}（隐藏私有待办与私有 L1 卡片）；
 *       解锁视图包含全部卡片与未删除待办；</li>
 *   <li>未知 {@code card_type} 退化为通用「标题 + 摘要 + 键值详情」卡片；</li>
 *   <li>天气新鲜度仅由注入的 {@link ElapsedRealtimeClock} 与接收时刻的单调差计算，
 *       不使用卡片墙钟字段（{@code issuedUtcMs}）参与老化判断。</li>
 * </ul>
 */
public final class FeedCardViewModel {

    public static final String CARD_TYPE_TODO = "todo";
    public static final String CARD_TYPE_WEATHER = "weather";
    public static final String CARD_TYPE_HOLIDAY = "holiday";
    public static final String CARD_TYPE_ALMANAC = "almanac";
    public static final String VISIBILITY_PUBLIC = "public_lockscreen";
    public static final String VISIBILITY_PRIVATE = "private_unlocked";

    private static final Set<String> KNOWN_CARD_TYPES = new HashSet<>(Arrays.asList(
            CARD_TYPE_WEATHER, CARD_TYPE_HOLIDAY, CARD_TYPE_ALMANAC, CARD_TYPE_TODO, "summary", "alert", "custom"));

    public static final class ViewCard {
        public final String cardId;
        public final String cardType;
        public final String source;
        public final String visibility;
        public final int priority;
        public final String title;
        public final String summary;
        public final List<String> keyValues;
        public final boolean genericFallback;
        public final String freshnessText;
        public final boolean freshnessStale;
        public final AssistantTodoItem todo;

        ViewCard(String cardId, String cardType, String source, String visibility, int priority,
                 String title, String summary, List<String> keyValues, boolean genericFallback,
                 String freshnessText, boolean freshnessStale, AssistantTodoItem todo) {
            this.cardId = cardId;
            this.cardType = cardType;
            this.source = source;
            this.visibility = visibility;
            this.priority = priority;
            this.title = title;
            this.summary = summary;
            this.keyValues = keyValues;
            this.genericFallback = genericFallback;
            this.freshnessText = freshnessText;
            this.freshnessStale = freshnessStale;
            this.todo = todo;
        }
    }

    private final AssistantLocalStore store;
    private final ElapsedRealtimeClock clock;
    private final List<AssistantFeedCard> cards = new ArrayList<>();
    private final Map<String, Long> weatherObservedElapsedMs = new HashMap<>();
    private TraditionalAlmanacSnapshot almanacSnapshot;

    public FeedCardViewModel(AssistantLocalStore store) {
        this(store, null);
    }

    public FeedCardViewModel(AssistantLocalStore store, ElapsedRealtimeClock clock) {
        this.store = store;
        this.clock = clock;
    }

    public void setCards(List<AssistantFeedCard> newCards) {
        cards.clear();
        // 卡片集整体替换后旧接收时刻映射失效，避免新卡片沿用旧观测时间伪造新鲜度。
        weatherObservedElapsedMs.clear();
        if (newCards != null) {
            for (AssistantFeedCard c : newCards) {
                if (c != null) cards.add(c);
            }
        }
    }

    /** 登记/刷新天气卡片，并以当前单调时钟记录其接收时刻用于计算新鲜度。 */
    public void setWeatherCard(AssistantFeedCard weather) {
        if (weather == null) return;
        final String id = weather.cardId == null ? "" : weather.cardId;
        boolean replaced = false;
        for (int i = 0; i < cards.size(); i++) {
            if (cards.get(i).cardId != null && cards.get(i).cardId.equals(id)) {
                cards.set(i, weather);
                replaced = true;
                break;
            }
        }
        if (!replaced) cards.add(weather);
        if (clock != null) {
            weatherObservedElapsedMs.put(id, clock.elapsedRealtimeMs());
        }
    }

    public void setAlmanacSnapshot(TraditionalAlmanacSnapshot snapshot) {
        this.almanacSnapshot = snapshot;
    }

    /** 锁定态：仅公开卡片（weather/holiday/almanac 等）与公开黄历，不含私有待办/私有 L1 卡片。 */
    public List<ViewCard> buildLockedCards() {
        return build(false);
    }

    /** 解锁态：全部卡片 + 未删除待办 + 黄历。 */
    public List<ViewCard> buildUnlockedCards() {
        return build(true);
    }

    private List<ViewCard> build(boolean unlocked) {
        List<ViewCard> out = new ArrayList<>();
        if (almanacSnapshot != null) {
            out.add(buildAlmanacCard(almanacSnapshot));
        }
        for (AssistantFeedCard c : cards) {
            if (!unlocked && !VISIBILITY_PUBLIC.equals(c.visibility)) continue;
            out.add(buildCard(c));
        }
        if (unlocked && store != null) {
            for (AssistantTodoItem t : store.listTodos(false)) {
                out.add(buildTodoCard(t));
            }
        }
        return out;
    }

    private ViewCard buildCard(AssistantFeedCard c) {
        final String type = c.cardType == null ? "" : c.cardType;
        final String title = c.title == null ? "" : c.title;
        final String summary = c.summary == null ? "" : c.summary;
        final boolean generic = !KNOWN_CARD_TYPES.contains(type);
        final List<String> keyValues = parseFlatPayload(c.payloadJson);
        String freshnessText = "";
        boolean stale = false;
        if (CARD_TYPE_WEATHER.equals(type) && clock != null) {
            final String id = c.cardId == null ? "" : c.cardId;
            final Long observed = weatherObservedElapsedMs.get(id);
            // 未登记接收时刻（例如经 setCards 注入的卡片）保持未知状态，不得回退为当前时间并伪造“刚刚更新”。
            if (observed != null) {
                final long ageSec = Math.max(0L, clock.elapsedRealtimeMs() - observed) / 1000L;
                stale = c.ttlSec > 0 && ageSec > c.ttlSec;
                final String ageText = formatAge(ageSec);
                freshnessText = stale ? ("数据过期（" + ageText + "）") : ageText;
            }
        }
        return new ViewCard(
                c.cardId == null ? "" : c.cardId,
                type,
                c.source == null ? "" : c.source,
                c.visibility == null ? "" : c.visibility,
                c.priority,
                (generic && title.isEmpty()) ? type : title,
                summary,
                keyValues,
                generic,
                freshnessText,
                stale,
                null);
    }

    private ViewCard buildTodoCard(AssistantTodoItem t) {
        final String note = t.note == null ? "" : t.note;
        final String summary = !note.isEmpty() ? note : (t.completed ? "已完成" : "未完成");
        List<String> keyValues = new ArrayList<>();
        keyValues.add("完成: " + (t.completed ? "是" : "否"));
        keyValues.add("版本: " + t.docRev);
        if (t.isConflictCopy) keyValues.add("类型: 冲突副本");
        return new ViewCard("todo:" + t.todoId, CARD_TYPE_TODO, "local.todo", VISIBILITY_PRIVATE, 50,
                t.title == null ? "" : t.title, summary, keyValues, false, "", false, t.copy());
    }

    private ViewCard buildAlmanacCard(TraditionalAlmanacSnapshot s) {
        List<String> keyValues = new ArrayList<>();
        if (s.calibrationRequired) {
            keyValues.add("状态: 时间待校准");
            return new ViewCard("almanac:today", CARD_TYPE_ALMANAC, "builtin.almanac", VISIBILITY_PUBLIC, 60,
                    "今日黄历", "时间待校准，暂停翻日", keyValues, false, "", false, null);
        }
        keyValues.add("宜: " + join(s.recommends));
        keyValues.add("忌: " + join(s.avoids));
        keyValues.add("冲煞: " + s.chongSha);
        keyValues.add("值星: " + s.dutyStar);
        keyValues.add("胎神: " + s.fetalGod);
        keyValues.add("彭祖百忌: " + s.pengZuTaboo);
        return new ViewCard("almanac:today", CARD_TYPE_ALMANAC, "builtin.almanac", VISIBILITY_PUBLIC, 60,
                "今日黄历", s.lunarDate + " " + s.ganZhiDay + "日", keyValues, false, "", false, null);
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

    private static String formatAge(long ageSec) {
        if (ageSec <= 0L) return "刚刚更新";
        if (ageSec < 60L) return "更新于 " + ageSec + " 秒前";
        if (ageSec < 3600L) return "更新于 " + (ageSec / 60L) + " 分钟前";
        if (ageSec < 86400L) return "更新于 " + (ageSec / 3600L) + " 小时前";
        return "更新于 " + (ageSec / 86400L) + " 天前";
    }

    /** 解析扁平 JSON 对象的顶层键值 → "key: value" 列表（用于通用卡片详情）。 */
    private static List<String> parseFlatPayload(String json) {
        List<String> out = new ArrayList<>();
        if (json == null) return out;
        String s = json.trim();
        if (!s.startsWith("{") || !s.endsWith("}")) return out;
        s = s.substring(1, s.length() - 1);
        int i = 0;
        final int n = s.length();
        while (i < n) {
            while (i < n && (Character.isWhitespace(s.charAt(i)) || s.charAt(i) == ',')) i++;
            if (i >= n) break;
            if (s.charAt(i) != '"') {
                int comma = s.indexOf(',', i);
                if (comma < 0) break;
                i = comma + 1;
                continue;
            }
            StringBuilder key = new StringBuilder();
            i = parseJsonString(s, i, key);
            while (i < n && Character.isWhitespace(s.charAt(i))) i++;
            if (i >= n || s.charAt(i) != ':') continue;
            i++;
            while (i < n && Character.isWhitespace(s.charAt(i))) i++;
            final String value;
            if (i < n && s.charAt(i) == '"') {
                StringBuilder v = new StringBuilder();
                i = parseJsonString(s, i, v);
                value = v.toString();
            } else if (i < n && (s.charAt(i) == '{' || s.charAt(i) == '[')) {
                final int start = i;
                int depth = 0;
                boolean inStr = false;
                while (i < n) {
                    char c = s.charAt(i);
                    if (inStr) {
                        if (c == '\\') {
                            i++;
                        } else if (c == '"') {
                            inStr = false;
                        }
                    } else if (c == '"') {
                        inStr = true;
                    } else if (c == '{' || c == '[') {
                        depth++;
                    } else if (c == '}' || c == ']') {
                        depth--;
                        if (depth == 0) {
                            i++;
                            break;
                        }
                    }
                    i++;
                }
                value = s.substring(start, Math.min(i, n)).trim();
            } else {
                final int start = i;
                while (i < n && s.charAt(i) != ',') i++;
                value = s.substring(start, i).trim();
            }
            out.add(key + ": " + value);
            while (i < n && s.charAt(i) != ',') i++;
            if (i < n) i++;
        }
        return out;
    }

    /** 解析 JSON 字符串（idx 指向起始引号），返回结束引号后一位下标。 */
    private static int parseJsonString(String s, int idx, StringBuilder out) {
        final int n = s.length();
        idx++;  // skip opening quote
        while (idx < n) {
            char c = s.charAt(idx++);
            if (c == '\\' && idx < n) {
                char e = s.charAt(idx++);
                switch (e) {
                    case 'n': out.append('\n'); break;
                    case 'r': out.append('\r'); break;
                    case 't': out.append('\t'); break;
                    case '"': out.append('"'); break;
                    case '\\': out.append('\\'); break;
                    default: out.append(e); break;
                }
            } else if (c == '"') {
                break;
            } else {
                out.append(c);
            }
        }
        return idx;
    }
}
