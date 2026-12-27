package com.example.rk3288_opencv.assistant.ui;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotEquals;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.AssistantTodoItem;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;
import com.example.rk3288_opencv.assistant.feed.AssistantFeedCard;
import com.example.rk3288_opencv.assistant.feed.FeedCardViewModel;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.Arrays;

/** A4-3：1920×1080 锁定态/解锁态双态界面 Presenter 与总开关入口。 */
public class AssistantUiPresenterTest {

    private static final long ANCHOR_2026_02_17_UTC_MS = 1_771_329_600_000L;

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

    private AssistantLocalStore newStore(String name) throws Exception {
        AssistantLocalStore store = new AssistantLocalStore(new File(tmp.newFolder(name), "store.txt"));
        store.load();
        return store;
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

    private static Path repoRoot() {
        Path root = Paths.get(System.getProperty("user.dir")).toAbsolutePath();
        while (root != null && !Files.isRegularFile(
                root.resolve("src/java/com/example/rk3288_opencv/assistant/feed/FeedCardViewModel.java"))) {
            root = root.getParent();
        }
        if (root == null) throw new IllegalStateException("未找到仓库根目录");
        return root;
    }

    private static String readSource(String relative) throws Exception {
        Path p = repoRoot().resolve(relative);
        assertTrue("缺少文件: " + relative, Files.isRegularFile(p));
        return new String(Files.readAllBytes(p), StandardCharsets.UTF_8);
    }

    @Test
    public void lockedStateNeverExposesPrivateTodos() throws Exception {
        AssistantLocalStore store = newStore("locked");
        AssistantTodoItem privateTodo = new AssistantTodoItem();
        privateTodo.todoId = "todo-private";
        privateTodo.title = "私人待办";
        privateTodo.note = "秘密备注";
        privateTodo.lastWriter = "laptop";
        store.upsertLocal(privateTodo, "laptop");

        FakeClock clock = new FakeClock(5_000_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        anchor.updateFromLaptop(ANCHOR_2026_02_17_UTC_MS);
        FeedCardViewModel feed = new FeedCardViewModel(store, clock);
        feed.setCards(Arrays.asList(
                card("alert:1", "alert", FeedCardViewModel.VISIBILITY_PRIVATE, "私人告警", "仅解锁可见"),
                card("holiday:2026", "holiday", FeedCardViewModel.VISIBILITY_PUBLIC, "节假日", "今日休息")));
        AssistantFeedCard weather = card("weather:default", "weather",
                FeedCardViewModel.VISIBILITY_PUBLIC, "今日天气", "12°C 多云");
        weather.ttlSec = 900;
        feed.setWeatherCard(weather);

        AssistantUiPresenter presenter = new AssistantUiPresenter(feed, anchor, null);
        AssistantUiPresenter.LockUiState state = presenter.buildLockUiState();

        assertFalse("锁屏必须至少展示公开卡片", state.publicCards.isEmpty());
        for (FeedCardViewModel.ViewCard c : state.publicCards) {
            assertEquals("锁屏只允许 public_lockscreen 卡片", FeedCardViewModel.VISIBILITY_PUBLIC, c.visibility);
            assertNotEquals("锁屏绝不出现待办卡片", "todo", c.cardType);
            assertNotEquals("锁屏绝不出现私有 L1 卡片", "alert:1", c.cardId);
            assertNull(c.todo);
            assertFalse(c.title.contains("私人"));
        }
        assertTrue(state.weatherText.contains("12°C"));
        assertTrue(state.holidayText.contains("休息"));
        assertTrue("底栏人脸入口文案必须包含 10s 窗口", AssistantUiPresenter.LOCK_FACE_HINT.contains("10s"));

        // 锁屏 Activity 源码守卫：只走 buildLockUiState，不触碰待办/解锁接口。
        String lockSrc = readSource("src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java");
        assertTrue(lockSrc.contains("buildLockUiState"));
        assertTrue("锁屏 Activity 必须保留人脸解锁按钮与两级 PIN 入口",
                lockSrc.contains("btn_face_unlock") && lockSrc.contains("btn_pin_regular")
                        && lockSrc.contains("btn_pin_emergency"));
        assertFalse("锁屏 Activity 不得调用 buildUnlockedCards", lockSrc.contains("buildUnlockedCards"));
        assertFalse("锁屏 Activity 不得枚举待办", lockSrc.contains("listTodos("));
    }

    @Test
    public void uncalibratedClockShowsWaitBannerAndPausesAlmanac() throws Exception {
        AssistantLocalStore store = newStore("uncalibrated");
        FakeClock clock = new FakeClock(1_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);  // 无锚点
        FeedCardViewModel feed = new FeedCardViewModel(store, clock);
        AssistantUiPresenter presenter = new AssistantUiPresenter(feed, anchor, null);

        AssistantUiPresenter.LockUiState lock = presenter.buildLockUiState();
        assertEquals(AssistantUiPresenter.WAIT_BANNER, lock.waitBannerText);
        assertEquals("--:--", lock.timeText);
        assertTrue(lock.dateText.contains(AssistantUiPresenter.WAIT_BANNER));
        assertEquals(AssistantUiPresenter.ALMANAC_PAUSED_TEXT, lock.almanacSummary);
        assertTrue(presenter.currentAlmanac().calibrationRequired);

        AssistantUiPresenter.HomeUiState home = presenter.buildHomeUiState();
        assertTrue("无锚点必须暂停黄历展开", home.almanacPaused);
        assertTrue("无锚点时不得输出任何虚构黄历条目", home.almanacDetailLines.isEmpty());
    }

    @Test
    public void conflictCopyTodoDisplaysDistinctBadge() throws Exception {
        AssistantLocalStore store = newStore("conflict");
        AssistantTodoItem normal = new AssistantTodoItem();
        normal.todoId = "todo-normal";
        normal.title = "完成文档复核";
        normal.lastWriter = "laptop";
        store.upsertLocal(normal, "laptop");

        AssistantTodoItem conflict = new AssistantTodoItem();
        conflict.todoId = "todo-conflict";
        conflict.title = "买快递";
        conflict.isConflictCopy = true;
        conflict.lastWriter = "laptop";
        store.upsertLocal(conflict, "laptop");

        FakeClock clock = new FakeClock(6_000_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        anchor.updateFromLaptop(ANCHOR_2026_02_17_UTC_MS);
        FeedCardViewModel feed = new FeedCardViewModel(store, clock);
        AssistantUiPresenter presenter = new AssistantUiPresenter(feed, anchor, null);

        AssistantUiPresenter.HomeUiState home = presenter.buildHomeUiState();
        AssistantUiPresenter.TodoRow normalRow = null;
        AssistantUiPresenter.TodoRow conflictRow = null;
        for (AssistantUiPresenter.TodoRow row : home.todos) {
            if ("完成文档复核".equals(row.title)) normalRow = row;
            if ("买快递".equals(row.title)) conflictRow = row;
        }
        assertNotNull(normalRow);
        assertNotNull(conflictRow);
        assertFalse(normalRow.conflictCopy);
        assertTrue("普通待办无冲突徽标", normalRow.badgeText.isEmpty());
        assertTrue("冲突副本必须显式标记", conflictRow.conflictCopy);
        assertEquals(AssistantUiPresenter.CONFLICT_BADGE, conflictRow.badgeText);
        assertNotEquals(normalRow.badgeText, conflictRow.badgeText);
        assertFalse("有锚点时黄历应可展开", home.almanacPaused);
        assertFalse("有锚点时黄历详情不得为空", home.almanacDetailLines.isEmpty());
    }

    @Test
    public void disabledAssistantModeKeepsLegacyMainFlow() throws Exception {
        assertFalse("默认关闭时不得进入桌面助手", AssistantUiPresenter.shouldLaunchAssistant(false));
        assertTrue(AssistantUiPresenter.shouldLaunchAssistant(true));

        String main = readSource("src/java/com/example/rk3288_opencv/MainActivity.java");
        assertTrue(main.contains("AssistantModuleConfig.isAssistantModeEnabled(this)"));
        assertTrue(main.contains("AssistantUiPresenter.shouldLaunchAssistant("));
        assertTrue("必须新增桌面助手模块开关与入口绑定方法",
                main.contains("bindAssistantModuleEntry"));
        assertTrue("既有主流程入口必须保留", main.contains("setContentView(R.layout.activity_main)"));
        assertTrue(main.contains("bindMainScreen(true)"));
        assertTrue(main.contains("bindBackgroundPrivacyControls()"));
        int legacy = main.indexOf("bindBackgroundPrivacyControls();");
        int assistant = main.indexOf("bindAssistantModuleEntry();", legacy);
        assertTrue("桌面助手入口绑定必须在既有主流程绑定之后且以独立方法接入", assistant > legacy);

        // 两个横屏 Activity 与布局均已声明。
        String manifest = readSource("app/src/main/AndroidManifest.xml");
        assertTrue(manifest.contains(".assistant.ui.AssistantLockActivity"));
        assertTrue(manifest.contains(".assistant.ui.AssistantHomeActivity"));
        String home = readSource("src/java/com/example/rk3288_opencv/assistant/ui/AssistantHomeActivity.java");
        assertTrue(home.contains("moveTaskToBack(true)"));
        assertTrue("解锁态应含完整黄历弹窗入口",
                home.contains("showAlmanacDialog") && home.contains("dialog_almanac_detail"));
        assertTrue(Files.isRegularFile(repoRoot().resolve("app/src/main/res/layout/activity_assistant_lock.xml")));
        assertTrue(Files.isRegularFile(repoRoot().resolve("app/src/main/res/layout/activity_assistant_home.xml")));
        assertTrue(Files.isRegularFile(repoRoot().resolve("app/src/main/res/layout/dialog_almanac_detail.xml")));
    }
}
