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
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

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

    // ---------------------------------------------------------------------
    // W3-4（A-12 / E-01）：解锁态卡片投影去重、渲染差分、锁屏守卫与资源体系静态断言。
    // 诚实边界：JVM 单测无 Android 资源/R 类上下文，界面行为以纯逻辑 + 源码/资源 XML
    // 静态断言覆盖；真机 1920×1080 双态截图检查见 docs/guides/rk3288-device-acceptance.md。
    // ---------------------------------------------------------------------

    private static int methodOpenBrace(String src, String signature) {
        int sig = src.indexOf(signature);
        if (sig < 0) {
            return -1;
        }
        int open = src.indexOf('{', sig);
        return open;
    }

    private static String methodBody(String src, String signature) {
        int open = methodOpenBrace(src, signature);
        if (open < 0) {
            return "";
        }
        int depth = 0;
        for (int i = open; i < src.length(); i++) {
            char c = src.charAt(i);
            if (c == '{') {
                depth++;
            } else if (c == '}') {
                depth--;
                if (depth == 0) {
                    return src.substring(open, i + 1);
                }
            }
        }
        return "";
    }

    private static String elementNode(String xml, String tag, String id) {
        Pattern p = Pattern.compile("<" + tag + "\\b[^>]*android:id=\"@\\+id/" + Pattern.quote(id) + "\"[^>]*/?>");
        Matcher m = p.matcher(xml);
        assertTrue("布局缺少 <" + tag + "> 节点 id=" + id, m.find());
        return m.group();
    }

    private static String attrValue(String node, String attr) {
        Pattern p = Pattern.compile(Pattern.quote(attr) + "=\"([^\"]*)\"");
        Matcher m = p.matcher(node);
        assertTrue("节点缺少属性 " + attr + ": " + node, m.find());
        return m.group(1);
    }

    private static String stringResource(String stringsXml, String name) {
        Pattern p = Pattern.compile("<string name=\"" + Pattern.quote(name) + "\">([^<]*)</string>");
        Matcher m = p.matcher(stringsXml);
        assertTrue("strings.xml 缺少字符串资源 " + name, m.find());
        return m.group(1);
    }

    private static String dimenResource(String dimensXml, String name) {
        Pattern p = Pattern.compile("<dimen name=\"" + Pattern.quote(name) + "\">([^<]+)</dimen>");
        Matcher m = p.matcher(dimensXml);
        assertTrue("dimens.xml 缺少尺寸资源 " + name, m.find());
        return m.group(1).trim();
    }

    private static int dpValue(String value) {
        assertTrue("尺寸必须为 dp 字面量: " + value, value.endsWith("dp"));
        return Integer.parseInt(value.substring(0, value.length() - 2).trim());
    }

    private static boolean definedColor(String colorsXml, String name) {
        return Pattern.compile("<color name=\"" + Pattern.quote(name) + "\">").matcher(colorsXml).find();
    }

    @Test
    public void unlockedCardProjectionDoesNotDuplicateWeatherOrHolidayInExtensions() throws Exception {
        AssistantLocalStore store = newStore("projection");
        FakeClock clock = new FakeClock(5_000_000L);
        MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        anchor.updateFromLaptop(ANCHOR_2026_02_17_UTC_MS);
        FeedCardViewModel feed = new FeedCardViewModel(store, clock);
        feed.setCards(Arrays.asList(
                card("weather:default", "weather", FeedCardViewModel.VISIBILITY_PUBLIC, "今日天气", "12°C 多云"),
                card("holiday:2026", "holiday", FeedCardViewModel.VISIBILITY_PUBLIC, "节假日", "今日休息"),
                card("alert:1", "alert", FeedCardViewModel.VISIBILITY_PRIVATE, "值班告警", "仅解锁可见")));
        AssistantUiPresenter presenter = new AssistantUiPresenter(feed, anchor, null);

        AssistantUiPresenter.HomeUiState home = presenter.buildHomeUiState();

        // 天气/节假日只允许进入 brief 投影。
        StringBuilder brief = new StringBuilder();
        for (String line : home.briefLines) {
            brief.append(line).append('\n');
        }
        assertTrue("brief 投影必须包含天气卡片", brief.toString().contains("今日天气") && brief.toString().contains("12°C"));
        assertTrue("brief 投影必须包含节假日卡片", brief.toString().contains("节假日") && brief.toString().contains("休息"));
        assertEquals("brief 仅应包含天气与节假日两张卡片", 2, home.briefLines.size());

        // extension 投影不得重复出现天气/节假日/黄历，其它扩展卡片（alert）不得丢失。
        boolean hasAlert = false;
        for (FeedCardViewModel.ViewCard c : home.extensionCards) {
            assertNotEquals("extension 不得重复写入 weather", "weather", c.cardType);
            assertNotEquals("extension 不得重复写入 holiday", "holiday", c.cardType);
            assertNotEquals("extension 不得写入 almanac", "almanac", c.cardType);
            if ("alert".equals(c.cardType)) {
                hasAlert = true;
            }
        }
        assertTrue("extension 投影必须保留 alert 扩展卡片", hasAlert);
        assertEquals("extension 投影仅应剩 alert 一张卡片", 1, home.extensionCards.size());
    }

    @Test
    public void lockActivityKeepsGuardedIdsAndNoUnlockedCalls() throws Exception {
        String lockSrc = readSource("src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java");
        String layout = readSource("app/src/main/res/layout/activity_assistant_lock.xml");
        String strings = readSource("app/src/main/res/values/strings.xml");

        assertTrue("锁屏仍只走 buildLockUiState", lockSrc.contains("buildLockUiState"));
        assertFalse("锁屏 Activity 不得调用 buildUnlockedCards", lockSrc.contains("buildUnlockedCards"));
        assertFalse("锁屏 Activity 不得枚举待办", lockSrc.contains("listTodos("));
        assertFalse("锁屏不得再启动未接线的人脸识别窗口流程", lockSrc.contains("openRecognitionWindow"));

        String face = elementNode(layout, "Button", "btn_face_unlock");
        assertEquals("2A 未接线时人脸按钮必须禁用", "false", attrValue(face, "android:enabled"));
        assertEquals("@string/assistant_face_unlock_disabled", attrValue(face, "android:text"));
        assertEquals("人脸解锁（待接入）", stringResource(strings, "assistant_face_unlock_disabled"));
        assertTrue("点击绑定不得再挂到虚假人脸流程",
                !lockSrc.contains("faceGate.openRecognitionWindow") && !lockSrc.contains("已开启 10 秒人脸识别窗口"));

        // 两级 PIN 入口与 et_pin 必须保留。
        assertNotNull(elementNode(layout, "Button", "btn_pin_regular"));
        assertNotNull(elementNode(layout, "Button", "btn_pin_emergency"));
        assertNotNull(elementNode(layout, "EditText", "et_pin"));
        assertTrue(lockSrc.contains("R.id.btn_pin_regular"));
        assertTrue(lockSrc.contains("R.id.btn_pin_emergency"));
    }

    @Test
    public void homeActivityUsesExplicitHomeIntentAndDiffsTodoRender() throws Exception {
        // 黄历渲染 key：同一分钟不变，跨分钟/跨日/校准状态变化必须变化。
        long minuteBase = ANCHOR_2026_02_17_UTC_MS;
        assertEquals(AssistantUiPresenter.almanacRenderKey(minuteBase, true),
                AssistantUiPresenter.almanacRenderKey(minuteBase + 30_000L, true));
        assertNotEquals(AssistantUiPresenter.almanacRenderKey(minuteBase, true),
                AssistantUiPresenter.almanacRenderKey(minuteBase + 60_000L, true));
        assertNotEquals(AssistantUiPresenter.almanacRenderKey(minuteBase, true),
                AssistantUiPresenter.almanacRenderKey(minuteBase + 24L * 3600_000L, true));
        assertNotEquals(AssistantUiPresenter.almanacRenderKey(minuteBase, true),
                AssistantUiPresenter.almanacRenderKey(minuteBase, false));

        // 待办行签名：同内容相等；标题/勾选/冲突/徽标/顺序变化必须变化。
        List<AssistantUiPresenter.TodoRow> rows = new ArrayList<AssistantUiPresenter.TodoRow>();
        rows.add(new AssistantUiPresenter.TodoRow("t1", "写报告", "备注", false, false, ""));
        rows.add(new AssistantUiPresenter.TodoRow("t2", "买快递", "", false, true,
                AssistantUiPresenter.CONFLICT_BADGE));
        List<AssistantUiPresenter.TodoRow> copy = new ArrayList<AssistantUiPresenter.TodoRow>();
        copy.add(new AssistantUiPresenter.TodoRow("t1", "写报告", "备注", false, false, ""));
        copy.add(new AssistantUiPresenter.TodoRow("t2", "买快递", "", false, true,
                AssistantUiPresenter.CONFLICT_BADGE));
        assertEquals(AssistantUiPresenter.todoSignature(rows), AssistantUiPresenter.todoSignature(copy));

        List<AssistantUiPresenter.TodoRow> titleChanged = new ArrayList<AssistantUiPresenter.TodoRow>();
        titleChanged.add(new AssistantUiPresenter.TodoRow("t1", "写周报", "备注", false, false, ""));
        titleChanged.add(rows.get(1));
        assertNotEquals("标题变化必须改变签名", AssistantUiPresenter.todoSignature(rows),
                AssistantUiPresenter.todoSignature(titleChanged));

        List<AssistantUiPresenter.TodoRow> completedChanged = new ArrayList<AssistantUiPresenter.TodoRow>();
        completedChanged.add(new AssistantUiPresenter.TodoRow("t1", "写报告", "备注", true, false, ""));
        completedChanged.add(rows.get(1));
        assertNotEquals("勾选状态变化必须改变签名", AssistantUiPresenter.todoSignature(rows),
                AssistantUiPresenter.todoSignature(completedChanged));

        List<AssistantUiPresenter.TodoRow> conflictChanged = new ArrayList<AssistantUiPresenter.TodoRow>();
        conflictChanged.add(rows.get(0));
        conflictChanged.add(new AssistantUiPresenter.TodoRow("t2", "买快递", "", false, false, ""));
        assertNotEquals("冲突状态变化必须改变签名", AssistantUiPresenter.todoSignature(rows),
                AssistantUiPresenter.todoSignature(conflictChanged));

        List<AssistantUiPresenter.TodoRow> reversed = new ArrayList<AssistantUiPresenter.TodoRow>(rows);
        Collections.reverse(reversed);
        assertNotEquals("签名必须顺序敏感", AssistantUiPresenter.todoSignature(rows),
                AssistantUiPresenter.todoSignature(reversed));

        List<AssistantUiPresenter.TodoRow> noteChanged = new ArrayList<AssistantUiPresenter.TodoRow>();
        noteChanged.add(new AssistantUiPresenter.TodoRow("t1", "写报告", "新备注", false, false, ""));
        noteChanged.add(rows.get(1));
        assertNotEquals("仅备注变化必须改变签名", AssistantUiPresenter.todoSignature(rows),
                AssistantUiPresenter.todoSignature(noteChanged));

        List<AssistantUiPresenter.TodoRow> badgeChanged = new ArrayList<AssistantUiPresenter.TodoRow>();
        badgeChanged.add(rows.get(0));
        badgeChanged.add(new AssistantUiPresenter.TodoRow("t2", "买快递", "", false, true, "其他徽标"));
        assertNotEquals("仅徽标文案变化必须改变签名", AssistantUiPresenter.todoSignature(rows),
                AssistantUiPresenter.todoSignature(badgeChanged));

        // 轻量投影（store.listTodos → TodoRow）与 feed 投影的冲突副本语义一致。
        AssistantTodoItem conflictItem = new AssistantTodoItem();
        conflictItem.todoId = "todo-c";
        conflictItem.title = "[冲突副本] 买快递";
        conflictItem.isConflictCopy = true;
        List<AssistantUiPresenter.TodoRow> projected =
                AssistantUiPresenter.todoRowsFromItems(Collections.singletonList(conflictItem));
        assertEquals(1, projected.size());
        assertTrue("轻量投影必须识别冲突副本", projected.get(0).conflictCopy);
        assertEquals(AssistantUiPresenter.CONFLICT_BADGE, projected.get(0).badgeText);

        String homeSrc = readSource("src/java/com/example/rk3288_opencv/assistant/ui/AssistantHomeActivity.java");
        // 切后台主路径使用显式 HOME Intent（含 NEW_TASK）；保留 moveTaskToBack(true) 兜底。
        assertTrue("Home 必须以 Intent.ACTION_MAIN + CATEGORY_HOME + NEW_TASK 回原桌面",
                Pattern.compile("new Intent\\(Intent\\.ACTION_MAIN\\)[\\s\\S]{0,300}?"
                        + "addCategory\\(Intent\\.CATEGORY_HOME\\)[\\s\\S]{0,200}?"
                        + "FLAG_ACTIVITY_NEW_TASK").matcher(homeSrc).find());
        assertTrue("必须保留 moveTaskToBack(true) 兜底", homeSrc.contains("moveTaskToBack(true)"));
        // 待办重建必须先过签名比较，removeAllViews 只在 diff 批准路径内。
        int sigAt = homeSrc.indexOf("todoSignature(");
        int removeAt = homeSrc.indexOf("removeAllViews()");
        assertTrue("必须用 todoSignature 做待办行差分", sigAt >= 0);
        assertTrue("必须重建待办子视图", removeAt >= 0);
        assertTrue("签名比较必须位于 removeAllViews 之前", sigAt < removeAt);

        // 每秒 ticker：轻量时钟 + 按分钟 key 的黄历检查 + 按签名差分的待办刷新；
        // 不整表构建卡片堆、不重算黄历。
        String tickBody = methodBody(homeSrc, "private void onTickRender()");
        assertTrue("必须存在轻量 onTickRender()", tickBody.length() > 0);
        assertTrue("ticker 必须刷新时钟文本", tickBody.contains("renderClock()"));
        assertTrue("ticker 黄历更新必须走 key 缓存", tickBody.contains("renderAlmanac(false)"));
        assertTrue("ticker 必须经签名差分待办刷新路径", tickBody.contains("renderTodos()"));
        assertFalse("ticker 不得调用全量 buildHomeUiState", tickBody.contains("buildHomeUiState"));
        assertFalse("ticker 不得调用 buildUnlockedCards", tickBody.contains("buildUnlockedCards"));
        assertFalse("ticker 轻量路径不得每秒钟重建卡片区", tickBody.contains("renderFeedCards"));

        // R1（W3-4）：同实例 onResume（renderedOnce 为 true）轻量路径必须补刷卡片区，
        // 使后台/视觉设置返回后 brief/扩展卡片/天气新鲜度可刷新。
        String resumeBody = methodBody(homeSrc, "protected void onResume()");
        assertTrue("必须存在 onResume()", resumeBody.length() > 0);
        int resumeElseAt = resumeBody.indexOf("} else {");
        assertTrue("onResume 必须保留 renderedOnce 的 else 分支", resumeElseAt >= 0);
        String resumeElseBody = resumeBody.substring(resumeElseAt);
        assertTrue("同实例 onResume 必须走 onTickRender()",
                resumeElseBody.contains("onTickRender()"));
        assertTrue("同实例 onResume else 分支必须补 renderFeedCards()",
                resumeElseBody.contains("renderFeedCards()"));

        // I-1：render() 不得再硬编码 force=true 绕过签名门控；待办重建只能走签名差分路径。
        assertFalse("不得保留绕过签名门控的 renderTodos(true)", homeSrc.contains("renderTodos(true)"));
        assertFalse("不得保留绕过签名门控的 renderTodos(false)", homeSrc.contains("renderTodos(false)"));
        String renderBody = methodBody(homeSrc, "private void render()");
        assertTrue("render() 必须走签名差分待办刷新", renderBody.contains("renderTodos()"));
        assertFalse("render() 不得强制重建待办", renderBody.contains("renderTodos(true)"));

        String renderTodosBody = methodBody(homeSrc, "private void renderTodos()");
        assertTrue("必须存在无参 renderTodos()", renderTodosBody.length() > 0);
        assertTrue("renderTodos 必须先比较签名再 removeAllViews",
                renderTodosBody.contains("todoSignature(")
                        && renderTodosBody.contains("equals(lastTodoSignature)")
                        && renderTodosBody.indexOf("todoSignature(")
                        < renderTodosBody.indexOf("removeAllViews()"));
        assertTrue("签名未变必须早退返回",
                renderTodosBody.indexOf("return;") > 0
                        && renderTodosBody.indexOf("return;") < renderTodosBody.indexOf("removeAllViews()"));
        assertTrue("待办数据必须取自本地存储轻量投影",
                renderTodosBody.contains("store.listTodos(false)")
                        && renderTodosBody.contains("todoRowsFromItems("));

        // 解锁态未校准：日期/时钟来源隐藏置空，仅保留黄历摘要卡单一统一主提示。
        String renderClockBody = methodBody(homeSrc, "private void renderClock()");
        assertTrue("renderClock 必须按 calibrated 收敛未校准展示",
                renderClockBody.contains("!clockState.calibrated"));
        assertTrue("未校准时日期必须隐藏", renderClockBody.contains("R.id.tv_home_date")
                && renderClockBody.contains("View.GONE"));
        assertTrue("时钟来源文案必须来自字符串资源（presenter 不持有 Context）",
                homeSrc.contains("R.string.assistant_clock_source_laptop")
                        && homeSrc.contains("R.string.assistant_clock_source_peer"));

        // 待办行可访问性：编辑/删除/勾选带行级 contentDescription。
        assertTrue("待办按钮必须设置行级 contentDescription",
                homeSrc.contains("setContentDescription(")
                        && homeSrc.contains("R.string.assistant_todo_edit_a11y")
                        && homeSrc.contains("R.string.assistant_todo_delete_a11y")
                        && homeSrc.contains("R.string.assistant_todo_check_a11y"));

        // 同步状态必须是界面内可见徽标/详情，不得仅依赖 Toast。
        String homeLayout = readSource("app/src/main/res/layout/activity_assistant_home.xml");
        assertNotNull("Home 布局必须保留同步状态可见徽标 tv_sync_status",
                elementNode(homeLayout, "TextView", "tv_sync_status"));
        assertNotNull(elementNode(homeLayout, "Button", "btn_sync_status"));
        assertTrue("Home Activity 必须把同步状态写入可见徽标", homeSrc.contains("R.id.tv_sync_status"));
        String syncBody = methodBody(homeSrc, "private void showSyncStatus()");
        assertTrue("同步详情必须弹出对话框而非仅 Toast", syncBody.contains("AlertDialog"));
        // W4-4 真机发现：同步徽标/详情必须格式化 SyncState 的可读摘要，不得把对象直接交给 getString
        // （否则界面显示 SyncState@<hash>）。
        String badgeBody = methodBody(homeSrc, "private String syncBadgeText()");
        String detailBody = methodBody(homeSrc, "private String syncDetailText()");
        assertTrue("同步徽标必须格式化 SyncState.summary()", badgeBody.contains(".summary()"));
        assertTrue("同步详情必须格式化 SyncState.summary()", detailBody.contains(".summary()"));
        assertFalse("同步徽标不得直接格式化 SyncState 对象",
                badgeBody.contains("assistant_sync_state_format, syncCoordinator.getSyncState())"));
        assertFalse("同步详情不得直接格式化 SyncState 对象",
                detailBody.contains("syncCoordinator.getSyncState(),"));

        // 待办行必须有可见编辑/删除按钮（文案资源化）。
        assertTrue("待办行必须绑定编辑按钮", homeSrc.contains("R.string.assistant_todo_edit"));
        assertTrue("待办行必须绑定删除按钮", homeSrc.contains("R.string.assistant_todo_delete"));
        assertNotNull(elementNode(homeLayout, "EditText", "et_new_todo"));
        assertNotNull(elementNode(homeLayout, "Button", "btn_add_todo"));
        assertNotNull(elementNode(homeLayout, "LinearLayout", "ll_todo_list"));
    }

    @Test
    public void lockLayoutKeepsPinInputContractAndSingleWaitPrompt() throws Exception {
        String layout = readSource("app/src/main/res/layout/activity_assistant_lock.xml");
        String homeLayout = readSource("app/src/main/res/layout/activity_assistant_home.xml");
        String strings = readSource("app/src/main/res/values/strings.xml");
        String dimens = readSource("app/src/main/res/values/dimens.xml");
        String colors = readSource("app/src/main/res/values/colors.xml");
        String styles = readSource("app/src/main/res/values/styles.xml");
        String manifest = readSource("app/src/main/AndroidManifest.xml");

        // et_pin：密文单行 + flagNoExtractUi + maxLength=64 + 防自动填充。
        String pin = elementNode(layout, "EditText", "et_pin");
        assertEquals("textPassword|textNoSuggestions", attrValue(pin, "android:inputType"));
        assertEquals("actionDone|flagNoExtractUi", attrValue(pin, "android:imeOptions"));
        assertEquals("64", attrValue(pin, "android:maxLength"));
        assertEquals("1", attrValue(pin, "android:maxLines"));
        assertEquals("no", attrValue(pin, "android:importantForAutofill"));
        assertEquals("@dimen/assistant_button_height", attrValue(pin, "android:layout_height"));

        // 关键按钮高度统一取 dimen 且 >= 64dp。
        int buttonHeightDp = dpValue(dimenResource(dimens, "assistant_button_height"));
        assertTrue("主按钮高度必须 >= 64dp", buttonHeightDp >= 64);
        for (String id : new String[]{"btn_face_unlock", "btn_pin_regular", "btn_pin_emergency"}) {
            String node = elementNode(layout, "Button", id);
            assertEquals("按钮 " + id + " 高度必须引用 dimen",
                    "@dimen/assistant_button_height", attrValue(node, "android:layout_height"));
        }
        assertEquals("32dp", dimenResource(dimens, "assistant_screen_margin"));
        assertNotNull(dimenResource(dimens, "assistant_gap_sm"));
        assertNotNull(dimenResource(dimens, "assistant_gap_md"));

        // 未校准仅一条统一主提示：布局不出现重复文案字面量，唯一 banner 引用统一字符串。
        assertFalse("锁屏布局不得硬编码提示文案", layout.contains("时间待校准"));
        assertEquals("tv_wait_banner 必须唯一", 1,
                countOccurrences(layout, "android:id=\"@+id/tv_wait_banner\""));
        assertEquals("锁屏布局只能引用一次统一主提示字符串", 1,
                countOccurrences(layout, "@string/assistant_wait_banner"));
        String waitBanner = stringResource(strings, "assistant_wait_banner");
        assertTrue("统一主提示必须包含「时间待校准」", waitBanner.contains("时间待校准"));
        assertTrue("统一主提示必须包含「黄历暂停翻日」", waitBanner.contains("黄历暂停翻日"));
        assertEquals(AssistantUiPresenter.WAIT_BANNER, waitBanner);
        assertEquals("黄历暂停文案必须复用同一唯一主提示资源", AssistantUiPresenter.ALMANAC_PAUSED_TEXT,
                waitBanner);
        assertEquals("首页黄历卡默认文案同样复用唯一主提示资源", 1,
                countOccurrences(homeLayout, "@string/assistant_wait_banner"));

        // 布局不得硬编码字号/颜色/文案（全部走资源）。
        assertNoHardcodedTextSize("activity_assistant_lock.xml", layout);
        assertNoHardcodedTextSize("activity_assistant_home.xml", homeLayout);
        assertAllTextFromResources("activity_assistant_lock.xml", layout);
        assertAllTextFromResources("activity_assistant_home.xml", homeLayout);
        assertNoHardcodedColors("activity_assistant_lock.xml", layout);
        assertNoHardcodedColors("activity_assistant_home.xml", homeLayout);

        // 颜色引用必须在 colors.xml 定义；drawable 必须存在并引用 @color。
        for (String ref : collectRefs(layout + "\n" + homeLayout, "@color/([A-Za-z0-9_]+)")) {
            assertTrue("colors.xml 缺少 " + ref, definedColor(colors, ref));
        }
        for (String name : new String[]{"bg_assistant_card", "bg_assistant_btn_primary",
                "bg_assistant_btn_secondary", "bg_assistant_btn_danger"}) {
            String path = "app/src/main/res/drawable/" + name + ".xml";
            String drawable = readSource(path);
            assertTrue(drawable.contains("@color/"));
            for (String ref : collectRefs(drawable, "@color/([A-Za-z0-9_]+)")) {
                assertTrue("drawable " + name + " 引用了未定义颜色 " + ref, definedColor(colors, ref));
            }
        }

        // Theme.VfAssistant 仅在 manifest 绑定两个助手 Activity。
        assertTrue(styles.contains("Theme.VfAssistant"));
        assertTrue("Theme.VfAssistant 必须继承 Theme.AppCompat.NoActionBar",
                Pattern.compile("<style name=\"Theme\\.VfAssistant\"\\s+parent=\"Theme\\.AppCompat\\.NoActionBar\">")
                        .matcher(styles).find());
        assertEquals("manifest 仅应为两个助手 Activity 绑定 Theme.VfAssistant", 2,
                countOccurrences(manifest, "android:theme=\"@style/Theme.VfAssistant\""));
        for (String activity : new String[]{".assistant.ui.AssistantLockActivity",
                ".assistant.ui.AssistantHomeActivity"}) {
            Pattern p = Pattern.compile("<activity\\b[^>]*android:name=\"" + Pattern.quote(activity)
                    + "\"[^>]*>");
            Matcher m = p.matcher(manifest);
            assertTrue("缺少 Activity 声明 " + activity, m.find());
            assertTrue("Activity 必须绑定 Theme.VfAssistant: " + activity,
                    m.group().contains("android:theme=\"@style/Theme.VfAssistant\""));
        }
        // 其它 Activity 不得被误绑新主题。
        Pattern mainAct = Pattern.compile("<activity\\b[^>]*android:name=\"\\.MainActivity\"[^>]*>");
        Matcher mm = mainAct.matcher(manifest);
        assertTrue(mm.find());
        assertFalse(mm.group().contains("Theme.VfAssistant"));

        // 首页布局：主/次分区与同步徽标可见。
        assertEquals("@style/Widget.VfAssistant.Button.Primary",
                attrValue(elementNode(homeLayout, "Button", "btn_lock_now"), "style"));
        assertEquals("@style/Widget.VfAssistant.Button.Secondary",
                attrValue(elementNode(homeLayout, "Button", "btn_background"), "style"));
    }

    @Test
    public void lockTickerShortCircuitsRenderByAlmanacKeyAndAnchorSource() throws Exception {
        String lockSrc = readSource(
                "src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java");
        // R2（W3-4）：锁屏 ticker 先算 key，与上次相同时跳过 render()，仍保留 render() 调用。
        String tickerBody = methodBody(lockSrc, "private final Runnable ticker");
        assertTrue("锁屏必须存在 ticker 字段", tickerBody.length() > 0);
        assertTrue("ticker 必须计算当前渲染 key", tickerBody.contains("currentLockRenderKey()"));
        assertTrue("ticker 必须与上次 key 比较短路",
                tickerBody.contains("!key.equals(lastLockRenderKey)"));
        assertTrue("ticker 仍必须调用 render()", tickerBody.contains("render();"));
        assertTrue("key 比较短路必须位于 render() 之前",
                tickerBody.indexOf("key.equals(lastLockRenderKey)")
                        < tickerBody.indexOf("render();"));
        // M-2：render(); 必须位于 if (!key.equals(lastLockRenderKey)) { ... } 块体内，
        // 删掉 if 或把 render() 移出块都会变红。
        int shortCircuitIf = tickerBody.indexOf("if (!key.equals(lastLockRenderKey))");
        assertTrue("ticker 必须以 !key.equals(lastLockRenderKey) 作为 if 条件",
                shortCircuitIf >= 0);
        int blockOpen = tickerBody.indexOf('{', shortCircuitIf);
        assertTrue("key 短路必须带代码块", blockOpen > shortCircuitIf);
        String shortCircuitBlock = braceBlock(tickerBody, blockOpen);
        assertTrue("render(); 必须位于 key 短路 if 块体内",
                shortCircuitBlock.contains("render();"));

        String keyBody = methodBody(lockSrc, "private String currentLockRenderKey()");
        assertTrue("锁屏必须提供 currentLockRenderKey()", keyBody.length() > 0);
        assertTrue("key 必须包含黄历渲染 key",
                keyBody.contains("presenter.currentAlmanacRenderKey()"));
        assertTrue("key 必须包含锚点来源", keyBody.contains("getSource().name()"));

        String renderBody = methodBody(lockSrc, "private void render()");
        assertTrue("render() 开头必须记录渲染 key",
                renderBody.contains("lastLockRenderKey = currentLockRenderKey()"));
        assertTrue("render() 必须在构建锁屏状态之前记录 key",
                renderBody.indexOf("lastLockRenderKey = currentLockRenderKey()")
                        < renderBody.indexOf("buildLockUiState()"));
        // 保留未校准统一主提示与既有锁屏守卫。
        assertTrue("未校准统一主提示必须保留", renderBody.contains("assistant_wait_banner"));
    }

    @Test
    public void conflictProjectionHandlesFlagAndTitlePrefixIndependently() {
        // R5（W3-4）：isConflictCopy 标志位与「[冲突副本]」标题前缀是两条独立判定分支。
        AssistantTodoItem flagOnly = new AssistantTodoItem();
        flagOnly.todoId = "todo-c-flag";
        flagOnly.title = "买快递";
        flagOnly.isConflictCopy = true;
        List<AssistantUiPresenter.TodoRow> byFlag =
                AssistantUiPresenter.todoRowsFromItems(Collections.singletonList(flagOnly));
        assertEquals(1, byFlag.size());
        assertTrue("仅 isConflictCopy=true（标题无前缀）必须判冲突副本", byFlag.get(0).conflictCopy);
        assertEquals(AssistantUiPresenter.CONFLICT_BADGE, byFlag.get(0).badgeText);

        AssistantTodoItem prefixOnly = new AssistantTodoItem();
        prefixOnly.todoId = "todo-c-prefix";
        prefixOnly.title = "[冲突副本] 买快递";
        prefixOnly.isConflictCopy = false;
        List<AssistantUiPresenter.TodoRow> byPrefix =
                AssistantUiPresenter.todoRowsFromItems(Collections.singletonList(prefixOnly));
        assertEquals(1, byPrefix.size());
        assertTrue("仅标题以 [冲突副本] 开头（isConflictCopy=false）必须判冲突副本",
                byPrefix.get(0).conflictCopy);
        assertEquals(AssistantUiPresenter.CONFLICT_BADGE, byPrefix.get(0).badgeText);
    }

    private static String braceBlock(String src, int openBrace) {
        if (openBrace < 0 || openBrace >= src.length() || src.charAt(openBrace) != '{') {
            return "";
        }
        int depth = 0;
        for (int i = openBrace; i < src.length(); i++) {
            char c = src.charAt(i);
            if (c == '{') {
                depth++;
            } else if (c == '}') {
                depth--;
                if (depth == 0) {
                    return src.substring(openBrace, i + 1);
                }
            }
        }
        return "";
    }

    private static int countOccurrences(String text, String needle) {
        int count = 0;
        int idx = 0;
        while ((idx = text.indexOf(needle, idx)) >= 0) {
            count++;
            idx += needle.length();
        }
        return count;
    }

    private static List<String> collectRefs(String xml, String regex) {
        List<String> out = new ArrayList<String>();
        Matcher m = Pattern.compile(regex).matcher(xml);
        while (m.find()) {
            if (!out.contains(m.group(1))) {
                out.add(m.group(1));
            }
        }
        return out;
    }

    private static void assertNoHardcodedTextSize(String label, String xml) {
        assertTrue(label + " 不得硬编码字号", !Pattern.compile("android:textSize=\"[0-9]").matcher(xml).find());
        Matcher m = Pattern.compile("android:textSize=\"([^\"]*)\"").matcher(xml);
        while (m.find()) {
            assertTrue(label + " textSize 必须引用 @dimen/: " + m.group(1),
                    m.group(1).startsWith("@dimen/"));
        }
    }

    private static void assertAllTextFromResources(String label, String xml) {
        Matcher m = Pattern.compile("android:(text|hint)=\"([^\"]*)\"").matcher(xml);
        while (m.find()) {
            String value = m.group(2);
            assertTrue(label + " 的 android:" + m.group(1) + " 必须为 @string/ 或空: " + value,
                    value.isEmpty() || value.startsWith("@string/"));
        }
    }

    private static void assertNoHardcodedColors(String label, String xml) {
        Matcher m = Pattern.compile("android:(textColor|textColorHint|background|backgroundTint|color)=\"([^\"]*)\"")
                .matcher(xml);
        while (m.find()) {
            String value = m.group(2);
            assertFalse(label + " 不得硬编码色值: " + value, value.startsWith("#"));
        }
    }
}
