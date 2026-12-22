package com.example.rk3288_opencv.assistant.feed;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.AssistantTodoItem;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/** A3-3：4 类基础卡片视图模型（锁屏/解锁可见性过滤、未知类型退化、天气单调老化）。 */
public class FeedCardViewModelTest {

    @Rule
    public TemporaryFolder tmp = new TemporaryFolder();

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

    private static AssistantFeedCard card(String id, String type, String visibility, String title, String summary) {
        AssistantFeedCard c = new AssistantFeedCard();
        c.cardId = id;
        c.cardType = type;
        c.source = "ext.test";
        c.visibility = visibility;
        c.title = title;
        c.summary = summary;
        c.payloadJson = "{}";
        return c;
    }

    private static Path sourceRoot() {
        Path root = Paths.get(System.getProperty("user.dir")).toAbsolutePath();
        while (root != null && !Files.isRegularFile(
                root.resolve("src/java/com/example/rk3288_opencv/assistant/feed/FeedCardViewModel.java"))) {
            root = root.getParent();
        }
        if (root == null) throw new IllegalStateException("未找到 FeedCardViewModel 源码根目录");
        return root;
    }

    @Test
    public void lockedModeHidesPrivateTodoAndPrivateL1Cards() throws Exception {
        AssistantLocalStore store = new AssistantLocalStore(new File(tmp.newFolder("store"), "store.txt"));
        store.load();
        AssistantTodoItem draft = new AssistantTodoItem();
        draft.todoId = "todo-private";
        draft.title = "私人待办";
        draft.note = "仅解锁可见";
        draft.lastWriter = "laptop";
        store.upsertLocal(draft, "laptop");

        FeedCardViewModel vm = new FeedCardViewModel(store, new FakeClock(1_000L));
        AssistantFeedCard privateL1 = card("alert:1", "alert", "private_unlocked", "私人告警", "仅解锁可见");
        AssistantFeedCard holiday = card("holiday:2026", "holiday", "public_lockscreen", "节假日", "今日休");
        vm.setCards(Arrays.asList(privateL1, holiday));
        AssistantFeedCard weather = card("weather:北京", "weather", "public_lockscreen", "今日天气", "12.0°C 多云");
        weather.ttlSec = 900;
        weather.issuedUtcMs = 1_500_000_000_000L;  // 忽略墙钟字段
        vm.setWeatherCard(weather);

        List<FeedCardViewModel.ViewCard> locked = vm.buildLockedCards();
        List<String> lockedTypes = new ArrayList<>();
        for (FeedCardViewModel.ViewCard vc : locked) {
            lockedTypes.add(vc.cardType);
            assertEquals("锁屏视图不得包含私有可见性卡片", "public_lockscreen", vc.visibility);
            assertFalse("锁屏视图不得出现待办", "todo".equals(vc.cardType));
            assertFalse("锁屏视图不得出现私有 L1 卡片", "alert:1".equals(vc.cardId));
        }
        assertTrue(lockedTypes.contains("holiday"));
        assertTrue(lockedTypes.contains("weather"));

        List<FeedCardViewModel.ViewCard> unlocked = vm.buildUnlockedCards();
        boolean sawPrivateL1 = false;
        boolean sawTodo = false;
        for (FeedCardViewModel.ViewCard vc : unlocked) {
            if ("alert:1".equals(vc.cardId)) {
                sawPrivateL1 = true;
                assertEquals("private_unlocked", vc.visibility);
                assertEquals("私人告警", vc.title);
            }
            if ("todo".equals(vc.cardType)) {
                sawTodo = true;
                assertNotNull(vc.todo);
                assertEquals("私人待办", vc.title);
                assertEquals("private_unlocked", vc.visibility);
            }
        }
        assertTrue("解锁视图必须包含私有 L1 卡片", sawPrivateL1);
        assertTrue("解锁视图必须包含待办卡片", sawTodo);
        assertEquals(4, unlocked.size());  // holiday + weather + alert + todo
    }

    @Test
    public void unknownCardTypeRendersGenericFallbackCard() throws Exception {
        AssistantLocalStore store = new AssistantLocalStore(new File(tmp.newFolder("store2"), "store.txt"));
        FeedCardViewModel vm = new FeedCardViewModel(store, new FakeClock(2_000L));
        AssistantFeedCard unknown = card("future:1", "future_widget_v9", "public_lockscreen", "未来卡片", "来自未来");
        unknown.payloadJson = "{\"k\":\"v\",\"n\":42,\"flag\":true}";
        AssistantFeedCard known = card("holiday:2026", "holiday", "public_lockscreen", "节假日", "今日休");
        vm.setCards(Arrays.asList(unknown, known));

        List<FeedCardViewModel.ViewCard> locked = vm.buildLockedCards();
        FeedCardViewModel.ViewCard generic = null;
        FeedCardViewModel.ViewCard holiday = null;
        for (FeedCardViewModel.ViewCard vc : locked) {
            if ("future:1".equals(vc.cardId)) generic = vc;
            if ("holiday:2026".equals(vc.cardId)) holiday = vc;
        }
        assertNotNull(generic);
        assertTrue("未知 card_type 必须退化为通用标题/摘要/键值卡片", generic.genericFallback);
        assertEquals("future_widget_v9", generic.cardType);
        assertEquals("未来卡片", generic.title);
        assertEquals("来自未来", generic.summary);
        assertTrue(generic.keyValues.contains("k: v"));
        assertTrue(generic.keyValues.contains("n: 42"));
        assertTrue(generic.keyValues.contains("flag: true"));
        assertNotNull(holiday);
        assertFalse(holiday.genericFallback);
    }

    @Test
    public void weatherFreshnessUsesMonotonicElapsedOnly() throws Exception {
        FakeClock clock = new FakeClock(100_000L);
        AssistantLocalStore store = new AssistantLocalStore(new File(tmp.newFolder("store3"), "store.txt"));
        FeedCardViewModel vm = new FeedCardViewModel(store, clock);
        AssistantFeedCard weather = card("weather:default", "weather", "public_lockscreen", "今日天气", "12.0°C 多云");
        weather.ttlSec = 900;
        // 墙钟字段故意设为 2017 年（死电池回退场景），不得影响新鲜度文案。
        weather.issuedUtcMs = 1_484_000_000_000L;
        vm.setWeatherCard(weather);

        FeedCardViewModel.ViewCard fresh = findType(vm.buildLockedCards(), "weather");
        assertNotNull(fresh);
        assertEquals("刚刚更新", fresh.freshnessText);
        assertFalse(fresh.freshnessStale);

        clock.nowMs += 120_000L;  // +2 分钟
        FeedCardViewModel.ViewCard twoMin = findType(vm.buildLockedCards(), "weather");
        assertNotNull(twoMin);
        assertEquals("更新于 2 分钟前", twoMin.freshnessText);
        assertFalse(twoMin.freshnessStale);

        clock.nowMs += 781_000L;  // 累计 901 秒 > ttl 900
        FeedCardViewModel.ViewCard stale = findType(vm.buildLockedCards(), "weather");
        assertNotNull(stale);
        assertTrue(stale.freshnessStale);
        assertEquals("数据过期（更新于 15 分钟前）", stale.freshnessText);

        // 另一张 issuedUtcMs 完全不同的天气卡片在同一单调时刻下文案一致（证明未使用墙钟字段）。
        FakeClock clock2 = new FakeClock(100_000L);
        FeedCardViewModel vm2 = new FeedCardViewModel(store, clock2);
        AssistantFeedCard weather2 = card("weather:default", "weather", "public_lockscreen", "今日天气", "12.0°C 多云");
        weather2.ttlSec = 900;
        weather2.issuedUtcMs = 0L;
        vm2.setWeatherCard(weather2);
        clock2.nowMs += 120_000L;
        FeedCardViewModel.ViewCard twoMin2 = findType(vm2.buildLockedCards(), "weather");
        assertNotNull(twoMin2);
        assertEquals("更新于 2 分钟前", twoMin2.freshnessText);

        Path source = sourceRoot().resolve("src/java/com/example/rk3288_opencv/assistant/feed/FeedCardViewModel.java");
        String text = new String(Files.readAllBytes(source), StandardCharsets.UTF_8);
        assertFalse(text.contains("System.currentTimeMillis"));
        assertFalse(text.contains("new Date("));
        assertFalse(text.contains("Calendar.getInstance"));
    }

    @Test
    public void unknownReceivedTimestampDoesNotFakeJustNow() throws Exception {
        FakeClock clock = new FakeClock(100_000L);
        AssistantLocalStore store = new AssistantLocalStore(new File(tmp.newFolder("store4"), "store.txt"));
        FeedCardViewModel vm = new FeedCardViewModel(store, clock);
        AssistantFeedCard weather = card("weather:default", "weather", "public_lockscreen", "今日天气", "12.0°C 多云");
        weather.ttlSec = 900;

        // 直接经 setCards 注入：从未登记接收时刻，不得伪造“刚刚更新”。
        vm.setCards(Arrays.asList(weather));
        FeedCardViewModel.ViewCard unknown = findType(vm.buildLockedCards(), "weather");
        assertNotNull(unknown);
        assertEquals("未知接收时刻必须保持空新鲜度文本", "", unknown.freshnessText);
        assertFalse(unknown.freshnessStale);
        assertEquals("今日天气", unknown.title);
        assertEquals("12.0°C 多云", unknown.summary);
        assertTrue(unknown.keyValues.isEmpty());

        // setWeatherCard 登记接收时刻后恢复既有新鲜度语义。
        vm.setWeatherCard(weather);
        FeedCardViewModel.ViewCard fresh = findType(vm.buildLockedCards(), "weather");
        assertNotNull(fresh);
        assertEquals("刚刚更新", fresh.freshnessText);
        assertFalse(fresh.freshnessStale);

        // 再次整体替换卡片集必须清空旧观测映射，避免沿用过期接收时刻。
        vm.setCards(Arrays.asList(weather));
        FeedCardViewModel.ViewCard afterReplace = findType(vm.buildLockedCards(), "weather");
        assertNotNull(afterReplace);
        assertEquals("", afterReplace.freshnessText);
        assertFalse(afterReplace.freshnessStale);
    }

    private static FeedCardViewModel.ViewCard findType(List<FeedCardViewModel.ViewCard> cards, String type) {
        for (FeedCardViewModel.ViewCard vc : cards) {
            if (type.equals(vc.cardType)) return vc;
        }
        return null;
    }
}
