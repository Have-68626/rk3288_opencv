package com.example.rk3288_opencv.assistant.lock;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertTrue;

import android.content.Intent;

import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import org.junit.After;
import org.junit.Before;
import org.junit.Test;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.List;

/** W1-5：进程级锁控制器（后台定时自动回锁、锁屏令牌引用计数与自身包名过滤）。 */
public class AssistantLockControllerTest {

    private static final String OWN_PACKAGE = "com.example.rk3288_opencv";

    static final class FakeClock implements ElapsedRealtimeClock {
        long nowMs;

        FakeClock(long startMs) {
            this.nowMs = startMs;
        }

        void advance(long deltaMs) {
            nowMs += deltaMs;
        }

        @Override
        public long elapsedRealtimeMs() {
            return nowMs;
        }
    }

    static final class FakeTicker implements AssistantLockController.Ticker {
        Runnable task;
        long periodMs;
        boolean started;
        boolean canceled;
        int startCalls;

        @Override
        public void start(Runnable task, long periodMs) {
            this.task = task;
            this.periodMs = periodMs;
            this.started = true;
            this.startCalls++;
        }

        @Override
        public void cancel() {
            this.canceled = true;
            this.task = null;
        }
    }

    static final class FakeLaunchCallback implements AssistantLockController.LockLaunchCallback {
        int calls;
        int successCalls;
        int failTimes;
        long lastToken;
        boolean lockScreenActiveAtCall;
        int activeCountAtCall;
        final List<Long> tokens = new ArrayList<Long>();

        @Override
        public void launchLockActivity(long lockScreenToken) {
            calls++;
            lastToken = lockScreenToken;
            tokens.add(lockScreenToken);
            if (failTimes > 0) {
                failTimes--;
                throw new RuntimeException("simulated_launch_failure");
            }
            successCalls++;
            lockScreenActiveAtCall = KioskLockController.isLockScreenActive();
            activeCountAtCall = KioskLockController.activeLockScreenCount();
        }
    }

    @Before
    public void setUp() {
        KioskLockController.resetLockScreenActiveForTesting();
        AssistantLockController.resetSingletonForTesting();
    }

    @After
    public void tearDown() {
        KioskLockController.resetLockScreenActiveForTesting();
        AssistantLockController.resetSingletonForTesting();
    }

    @Test
    public void autoLocksAfterIdleEvenWhenHomeActivityPausedOrDestroyed() {
        FakeClock clock = new FakeClock(1_000_000L);
        FakeTicker ticker = new FakeTicker();
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        AssistantLockController controller = new AssistantLockController(clock, launcher, ticker, OWN_PACKAGE);

        AssistantLockController.UiListener listener = state -> { };
        controller.attachUiListener(listener);
        controller.start();
        assertTrue(ticker.started);
        assertNotNull(ticker.task);
        assertEquals(1000L, ticker.periodMs);
        controller.unlockToAssistant();
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());

        // 模拟 Home 暂停/销毁：UI 取消订阅不得停掉进程级后台定时器。
        controller.detachUiListener(listener);
        assertFalse("detachUiListener 绝不得取消后台定时器", ticker.canceled);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());

        controller.onForegroundPackage("com.android.launcher3", false);
        assertEquals(DeviceLockState.UNLOCKED_BACKGROUND, controller.getState());

        clock.advance(300_000L);
        Runnable tickTask = ticker.task;
        assertNotNull("后台定时器必须持有周期 tick 任务", tickTask);
        tickTask.run();

        assertEquals(DeviceLockState.LOCKED, controller.getState());
        assertEquals("达到 5 分钟超时必须拉起锁屏页一次", 1, launcher.calls);
        assertTrue("拉起锁屏页前必须先递增锁屏引用计数", launcher.lockScreenActiveAtCall);
        assertTrue("拉起前锁屏引用计数至少为 1", launcher.activeCountAtCall >= 1);
        assertFalse("自动回锁不得取消后台定时器", ticker.canceled);
        assertTrue(KioskLockController.isLockScreenTokenActive(launcher.lastToken));
        assertEquals(1, KioskLockController.activeLockScreenCount());

        // 已处于 LOCKED 时再次 tick 不得重复拉起。
        controller.tick();
        assertEquals("锁屏态重复 tick 不得重复拉起", 1, launcher.calls);
        assertEquals(1, KioskLockController.activeLockScreenCount());
    }

    @Test
    public void oldLockActivityDestroyDoesNotClearNewInstanceActiveFlag() {
        long old = KioskLockController.acquireLockScreenActive();
        long neu = KioskLockController.acquireLockScreenActive();
        assertTrue("token 必须唯一", old != neu);
        KioskLockController.releaseLockScreenActive(old);
        assertTrue("旧实例销毁不得清掉新实例的活跃锁屏标记", KioskLockController.isLockScreenActive());
        assertEquals(1, KioskLockController.activeLockScreenCount());
        assertFalse(KioskLockController.isLockScreenTokenActive(old));
        assertTrue(KioskLockController.isLockScreenTokenActive(neu));
        KioskLockController.releaseLockScreenActive(neu);
        assertFalse(KioskLockController.isLockScreenActive());
        assertEquals(0, KioskLockController.activeLockScreenCount());
        // 重复释放与未知 token 无副作用。
        KioskLockController.releaseLockScreenActive(neu);
        KioskLockController.releaseLockScreenActive(0L);
        assertEquals(0, KioskLockController.activeLockScreenCount());
    }

    @Test
    public void ownPackageEventDoesNotMarkBackgroundState() {
        FakeClock clock = new FakeClock(2_000_000L);
        AssistantLockController controller = new AssistantLockController(
                clock, new FakeLaunchCallback(), new FakeTicker(), OWN_PACKAGE);
        controller.unlockToAssistant();
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());

        controller.onForegroundPackage(OWN_PACKAGE, false);
        assertEquals("自身包名事件不得误判为切后台",
                DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        controller.onForegroundPackage("", false);
        controller.onForegroundPackage(null, false);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());

        controller.onForegroundPackage("com.android.launcher3", false);
        assertEquals(DeviceLockState.UNLOCKED_BACKGROUND, controller.getState());
    }

    @Test
    public void appMovedToBackgroundEntersBackgroundAndAutoLocks() {
        FakeClock clock = new FakeClock(3_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        AssistantLockController controller = new AssistantLockController(
                clock, launcher, new FakeTicker(), OWN_PACKAGE);
        controller.unlockToAssistant();
        controller.onAppMovedToBackground();
        assertEquals(DeviceLockState.UNLOCKED_BACKGROUND, controller.getState());

        clock.advance(300_000L);
        controller.tick();
        assertEquals(DeviceLockState.LOCKED, controller.getState());
        assertEquals(1, launcher.calls);
    }

    @Test
    public void lockActivityFlagsMatchContract() {
        assertEquals(
                Intent.FLAG_ACTIVITY_NEW_TASK
                        | Intent.FLAG_ACTIVITY_SINGLE_TOP
                        | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT,
                AssistantLockController.LOCK_ACTIVITY_FLAGS);
    }

    @Test
    public void startLockedDoesNotLaunchOrAcquireToken() {
        FakeClock clock = new FakeClock(4_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        AssistantLockController controller = new AssistantLockController(
                clock, launcher, new FakeTicker(), OWN_PACKAGE);
        controller.unlockToAssistant();
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());

        controller.startLocked();
        assertEquals(DeviceLockState.LOCKED, controller.getState());
        assertEquals("startLocked 只做状态迁移，绝不触发拉起回调", 0, launcher.calls);
        assertEquals("startLocked 不得自行 acquire 令牌", 0, KioskLockController.activeLockScreenCount());
        assertFalse(KioskLockController.isLockScreenActive());
    }

    @Test
    public void launchFailureReleasesTokenAndNextTickRetries() {
        FakeClock clock = new FakeClock(5_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        launcher.failTimes = 1;
        AssistantLockController controller = new AssistantLockController(
                clock, launcher, new FakeTicker(), OWN_PACKAGE);
        controller.unlockToAssistant();
        controller.lockNow();
        assertEquals(DeviceLockState.LOCKED, controller.getState());
        assertEquals(1, launcher.calls);
        assertEquals("拉起失败必须释放锁屏令牌", 0, KioskLockController.activeLockScreenCount());
        assertFalse(KioskLockController.isLockScreenActive());

        controller.tick();
        assertEquals("下一次 tick 必须可重试拉起", 2, launcher.calls);
        assertEquals(1, launcher.successCalls);
        assertEquals(1, KioskLockController.activeLockScreenCount());
        assertTrue(KioskLockController.isLockScreenActive());
        assertTrue(launcher.lockScreenActiveAtCall);
        assertTrue(KioskLockController.isLockScreenTokenActive(launcher.lastToken));
    }

    @Test
    public void lockedWithoutActiveTokenTickRelaunchesOnlyWhenTokenMissing() {
        FakeClock clock = new FakeClock(6_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        AssistantLockController controller = new AssistantLockController(
                clock, launcher, new FakeTicker(), OWN_PACKAGE);
        controller.unlockToAssistant();
        controller.lockNow();
        assertEquals(1, launcher.calls);
        long token = launcher.lastToken;
        assertTrue(KioskLockController.isLockScreenTokenActive(token));

        controller.tick();
        assertEquals("已持有活跃锁屏令牌时不得重复拉起", 1, launcher.calls);

        // 模拟锁屏页被系统回收/意外释放令牌：LOCKED 且无活跃令牌时 tick 补拉起一次。
        KioskLockController.releaseLockScreenActive(token);
        assertEquals(0, KioskLockController.activeLockScreenCount());
        controller.tick();
        assertEquals(2, launcher.calls);
        assertEquals(1, KioskLockController.activeLockScreenCount());
        assertTrue(KioskLockController.isLockScreenActive());

        controller.tick();
        assertEquals("补拉起后已有活跃令牌，不得继续重复拉起", 2, launcher.calls);
    }

    @Test
    public void lockActivitiesHaveBackAndLockedStateSourceGuards() throws Exception {
        String lockSrc = readRepoFile("src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java");
        assertTrue("锁屏页必须覆盖 onBackPressed 拦截返回键", lockSrc.contains("void onBackPressed()"));
        String backBody = methodBody(lockSrc, "void onBackPressed()");
        assertFalse("onBackPressed 不得调用 super.onBackPressed()", backBody.contains("super.onBackPressed"));
        assertFalse("onBackPressed 不得 finish 锁屏页", backBody.contains("finish()"));
        assertTrue("锁屏页必须支持 onNewIntent 重新接管令牌",
                lockSrc.contains("void onNewIntent(Intent intent)"));
        assertTrue("锁屏页必须经 adoptOrAcquireLockToken 管理令牌",
                lockSrc.contains("adoptOrAcquireLockToken"));

        String homeSrc = readRepoFile(
                "src/java/com/example/rk3288_opencv/assistant/ui/AssistantHomeActivity.java");
        String homeOnCreate = methodBody(homeSrc, "protected void onCreate(Bundle savedInstanceState)");
        assertFalse("Home onCreate 不得无条件 unlockToAssistant", homeOnCreate.contains("unlockToAssistant"));
        assertTrue("Home onCreate 必须检测 LOCKED 态并 finish",
                homeOnCreate.contains("getState() == DeviceLockState.LOCKED")
                        && homeOnCreate.contains("finish()"));
        String homeOnResume = methodBody(homeSrc, "protected void onResume()");
        assertTrue("Home onResume 必须检测 LOCKED 态并 finish",
                homeOnResume.contains("getState() == DeviceLockState.LOCKED")
                        && homeOnResume.contains("finish()"));
        String wireBottomBar = methodBody(homeSrc, "private void wireBottomBar()");
        assertTrue("Home 一键锁屏路径必须调用 controller.lockNow() 并 finish()",
                wireBottomBar.contains("controller.lockNow()") && wireBottomBar.contains("finish()"));
    }

    private static String readRepoFile(String relativePath) throws Exception {
        Path root = Paths.get(System.getProperty("user.dir")).toAbsolutePath();
        while (root != null && !Files.isRegularFile(
                root.resolve("src/java/com/example/rk3288_opencv/assistant/AssistantModuleConfig.java"))) {
            root = root.getParent();
        }
        if (root == null) {
            throw new IllegalStateException("未找到 assistant 源码根目录");
        }
        return new String(Files.readAllBytes(root.resolve(relativePath)), StandardCharsets.UTF_8);
    }

    private static String methodBody(String src, String signature) {
        int sig = src.indexOf(signature);
        if (sig < 0) {
            return "";
        }
        int open = src.indexOf('{', sig);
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
                    return src.substring(open + 1, i);
                }
            }
        }
        return "";
    }
}
