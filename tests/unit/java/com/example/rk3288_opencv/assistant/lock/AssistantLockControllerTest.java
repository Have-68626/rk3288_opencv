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
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.concurrent.Executor;
import java.util.concurrent.RejectedExecutionException;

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
    public void controllerLaunchTokenIsPendingUntilClaimedByLockActivity() {
        FakeClock clock = new FakeClock(7_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        AssistantLockController controller = new AssistantLockController(
                clock, launcher, new FakeTicker(), OWN_PACKAGE);
        controller.unlockToAssistant();
        controller.lockNow();
        assertEquals(1, launcher.calls);
        long token = launcher.lastToken;
        assertTrue(KioskLockController.isLockScreenTokenActive(token));

        // 模拟并发无障碍拉回覆盖 Intent：锁屏页实例拿不到 extra，只能 claim pending 令牌。
        long claimed = KioskLockController.claimPendingLockScreenActive();
        assertEquals(token, claimed);
        assertEquals("claim 不得凭空新增令牌", 1, KioskLockController.activeLockScreenCount());
        KioskLockController.releaseLockScreenActive(claimed);
        assertEquals("解锁销毁后不得残留令牌，否则无障碍会永久拉回",
                0, KioskLockController.activeLockScreenCount());
        assertFalse(KioskLockController.isLockScreenActive());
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
        assertTrue("Home onResume 必须检测 LOCKED 态并隐藏/结束本页",
                homeOnResume.contains("getState() == DeviceLockState.LOCKED")
                        && homeOnResume.contains("concealAndFinishLocked()")
                        && homeOnResume.contains("finish()"));
        String homeOnStart = methodBody(homeSrc, "protected void onStart()");
        String conceal = methodBody(homeSrc, "private void concealAndFinishLocked()");
        assertTrue("Home onStart/onResume 在 LOCKED 且控制器拉起锁屏页期间必须先隐藏私人内容再延迟 finish，"
                        + "避免同步 finish 取消待启动的锁屏 Activity",
                homeOnStart.contains("concealAndFinishLocked()")
                        && homeOnResume.contains("concealAndFinishLocked()")
                        && conceal.contains("setVisibility(View.GONE)")
                        && conceal.contains("postDelayed(lockedFinishTask"));
        int tickerStart = homeSrc.indexOf("private final Runnable ticker");
        int tickerEnd = homeSrc.indexOf("private void onTickRender()");
        assertTrue("Home ticker 字段与 onTickRender 定位失败", tickerStart >= 0 && tickerEnd > tickerStart);
        String tickerField = homeSrc.substring(tickerStart, tickerEnd);
        assertTrue("I-1：Home 每秒 ticker 在 LOCKED 态必须走 concealAndFinishLocked 不得同步 finish",
                tickerField.contains("concealAndFinishLocked()")
                        && !tickerField.contains("finish()"));
        int lockedTaskStart = homeSrc.indexOf("private final Runnable lockedFinishTask");
        assertTrue("I-2：lockedFinishTask 必须存在且仅延迟结束",
                lockedTaskStart >= 0 && lockedTaskStart < tickerStart);
        String lockedTaskField = homeSrc.substring(lockedTaskStart, tickerStart);
        assertTrue("I-2：延迟任务在 Home 仍前台且 LOCKED 时必须有限重试而非同步 finish",
                lockedTaskField.contains("inForeground")
                        && lockedTaskField.contains("lockedFinishRetries < LOCKED_FINISH_MAX_RETRIES")
                        && lockedTaskField.contains("postDelayed(this, LOCKED_FINISH_DELAY_MS)")
                        && lockedTaskField.contains("finish()"));
        assertTrue("延迟常量必须为正且重试上限有界",
                homeSrc.contains("LOCKED_FINISH_DELAY_MS = 1500L")
                        && homeSrc.contains("LOCKED_FINISH_MAX_RETRIES = 3"));
        String homeOnPause = methodBody(homeSrc, "protected void onPause()");
        String homeOnDestroy = methodBody(homeSrc, "protected void onDestroy()");
        assertTrue("Home onPause 必须清除前台标记供延迟任务判断",
                homeOnPause.contains("inForeground = false"));
        assertTrue("Home onDestroy 必须移除延迟结束回调",
                homeOnDestroy.contains("removeCallbacks(lockedFinishTask)")
                        && homeOnDestroy.contains("inForeground = false"));
        assertFalse("concealAndFinishLocked 不得同步立即 finish（会关闭任务取消锁屏拉起）",
                conceal.contains("finish();"));
        String wireBottomBar = methodBody(homeSrc, "private void wireBottomBar()");
        assertTrue("Home 一键锁屏路径必须调用 controller.lockNow() 并 finish()",
                wireBottomBar.contains("controller.lockNow()") && wireBottomBar.contains("finish()"));
    }

    // ---------------------------------------------------------------------
    // W4-2：锁前 15s 在座复核（异步、不阻塞 ticker、授权才续期）
    // ---------------------------------------------------------------------

    static final class RecordingCameraWake implements DeviceLockStateMachine.CameraWakeCallback {
        int stopCalls;
        int presenceChecks;

        @Override
        public void onStopCamera() {
            stopCalls++;
        }

        @Override
        public boolean onPresenceCheck() {
            presenceChecks++;
            return false;
        }
    }

    /** 队列执行器：tick 只提交任务不执行，便于断言 ticker 线程绝不阻塞。 */
    static final class QueueExecutor implements Executor {
        final List<Runnable> tasks = new ArrayList<Runnable>();
        int executeCalls;

        @Override
        public void execute(Runnable command) {
            executeCalls++;
            tasks.add(command);
        }

        void runAll() {
            while (!tasks.isEmpty()) {
                tasks.remove(0).run();
            }
        }

        void runNext() {
            if (!tasks.isEmpty()) {
                tasks.remove(0).run();
            }
        }
    }

    static final class ImmediateExecutor implements Executor {
        @Override
        public void execute(Runnable command) {
            command.run();
        }
    }

    static final class RejectingExecutor implements Executor {
        int executeCalls;

        @Override
        public void execute(Runnable command) {
            executeCalls++;
            throw new RejectedExecutionException("simulated_rejected");
        }
    }

    static final class FakePresenceProvider implements AssistantLockController.PresenceCheckProvider {
        boolean available = true;
        boolean throwOnStart;
        boolean authorizeOnStart;
        int startCalls;
        int cancelCalls;
        int windowStops;
        long lastDurationMs = -1L;
        boolean windowOpen;
        AssistantLockController.PresenceCallback lastCallback;
        Runnable duringIsAvailable;
        Runnable duringStart;

        @Override
        public boolean isAvailable() {
            if (duringIsAvailable != null) {
                duringIsAvailable.run();
            }
            return available;
        }

        @Override
        public void start(long durationMs, AssistantLockController.PresenceCallback callback) {
            startCalls++;
            lastDurationMs = durationMs;
            lastCallback = callback;
            if (duringStart != null) {
                Runnable hook = duringStart;
                duringStart = null;
                hook.run();
            }
            if (throwOnStart) {
                throw new RuntimeException("simulated_start_failure");
            }
            windowOpen = true;
            if (authorizeOnStart) {
                authorize("owner");
            }
        }

        @Override
        public void cancel() {
            cancelCalls++;
            if (windowOpen) {
                windowOpen = false;
                windowStops++;
            }
        }

        void authorize(String userId) {
            windowOpen = false;
            windowStops++;
            if (lastCallback != null) {
                lastCallback.onAuthorized(userId);
            }
        }

        void reject(String reasonCode) {
            windowOpen = false;
            if (lastCallback != null) {
                lastCallback.onRejected(reasonCode);
            }
        }

        void end() {
            windowOpen = false;
            windowStops++;
            if (lastCallback != null) {
                lastCallback.onEnded();
            }
        }
    }

    static final class FakeBridgeCamera implements AssistantFaceRecognitionBridge.CameraDriver {
        int starts;
        int stops;

        @Override
        public void start() {
            starts++;
        }

        @Override
        public void stop() {
            stops++;
        }
    }

    static final class FakeBridgeScheduler implements AssistantFaceRecognitionBridge.Scheduler {
        Runnable task;
        long delayMs = -1L;
        int scheduleCount;
        int cancelCount;

        @Override
        public void schedule(Runnable task, long delayMs) {
            this.task = task;
            this.delayMs = delayMs;
            this.scheduleCount++;
        }

        @Override
        public void cancel() {
            cancelCount++;
        }

        void fire() {
            Runnable task = this.task;
            this.task = null;
            if (task != null) {
                task.run();
            }
        }
    }

    static final class FakeBridgeAvailability implements AssistantFaceRecognitionBridge.Availability {
        boolean hasModel;
        boolean hasTemplates;

        FakeBridgeAvailability(boolean hasModel, boolean hasTemplates) {
            this.hasModel = hasModel;
            this.hasTemplates = hasTemplates;
        }

        @Override
        public boolean hasModel() {
            return hasModel;
        }

        @Override
        public boolean hasTemplates() {
            return hasTemplates;
        }
    }

    private static AssistantLockController newController(FakeClock clock, FakeLaunchCallback launcher,
                                                         Executor executor) {
        return new AssistantLockController(clock, launcher, new FakeTicker(), OWN_PACKAGE,
                DeviceLockStateMachine.DEFAULT_IDLE_TIMEOUT_MS,
                DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS, executor);
    }

    @Test
    public void preLockPresenceCheckTriggers15sBeforeExpiryAndRenewsOnAuthorizedFace() {
        FakeClock clock = new FakeClock(1_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        RecordingCameraWake camera = new RecordingCameraWake();
        controller.setCameraWakeCallback(camera);
        FakePresenceProvider provider = new FakePresenceProvider();
        controller.setPresenceCheckProvider(provider);

        controller.unlockToAssistant();
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertEquals(1, camera.stopCalls);

        // 距 5 分钟超时前 15s 之前 1ms：不得触发复核。
        clock.advance(DeviceLockStateMachine.DEFAULT_IDLE_TIMEOUT_MS
                - DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS - 1L);
        controller.tick();
        assertEquals("未到 15s 检查点不得提交异步任务", 0, executor.executeCalls);
        assertEquals(0, provider.startCalls);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());

        // 到达 4m45s：提交一次异步复核且 ticker 不阻塞等待 provider.start。
        clock.advance(1L);
        controller.tick();
        assertEquals("到 15s 检查点必须提交异步复核", 1, executor.executeCalls);
        assertEquals("ticker 线程不得阻塞执行 provider.start", 0, provider.startCalls);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertEquals("PENDING 不得提前拉起锁屏", 0, launcher.calls);

        executor.runAll();
        assertEquals(1, provider.startCalls);
        assertEquals("provider 接口接收 preTimeoutMs（桥适配器再钳制到门禁 10s）",
                DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS, provider.lastDurationMs);
        assertTrue(provider.windowOpen);

        // 授权结果到达：续期 + 立即停采 + 停 provider 窗口。
        int stopsBeforeAuthorized = camera.stopCalls;
        provider.authorize("owner");
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertEquals("授权后必须立即转发停采", stopsBeforeAuthorized + 1, camera.stopCalls);
        assertTrue("授权后控制器必须确保 provider 停采", provider.cancelCalls >= 1);
        assertFalse("授权后窗口不得保持开启", provider.windowOpen);

        // 到达原 5 分钟时间点不得锁屏（已续期）。
        clock.advance(DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS);
        controller.tick();
        assertEquals("授权续期后原超时点不得锁屏", DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertEquals(0, launcher.calls);

        // 续期后的新空闲窗口：4m45s 前 1ms 不重复触发，到点再次复核。
        clock.advance(DeviceLockStateMachine.DEFAULT_IDLE_TIMEOUT_MS
                - DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS - 1L
                - DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS);
        controller.tick();
        assertEquals("续期后新窗口未到点不得重复触发", 1, executor.executeCalls);
        clock.advance(1L);
        controller.tick();
        assertEquals("续期后新窗口到点必须再次触发复核", 2, executor.executeCalls);
    }

    @Test
    public void preLockPresenceCheckLocksOnTimeoutOrUnauthorizedFace() {
        // 情形 A：窗口超时结束(onEnded) → 未授权 → 到 deadline 才锁。
        FakeClock clock = new FakeClock(2_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        RecordingCameraWake camera = new RecordingCameraWake();
        controller.setCameraWakeCallback(camera);
        FakePresenceProvider provider = new FakePresenceProvider();
        controller.setPresenceCheckProvider(provider);
        controller.unlockToAssistant();
        clock.advance(285_000L);
        controller.tick();
        executor.runAll();
        assertEquals(1, provider.startCalls);

        provider.end();
        assertEquals("未授权不得提前锁屏", DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        clock.advance(10_000L);
        controller.tick();
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        clock.advance(5_000L);
        controller.tick();
        assertEquals("到 5 分钟 deadline 必须锁屏", DeviceLockState.LOCKED, controller.getState());
        assertEquals(1, launcher.calls);

        // 锁屏后晚到授权结果不得再产生停采/解锁副作用。
        int stopsAfterLock = camera.stopCalls;
        provider.lastCallback.onAuthorized("owner");
        assertEquals(DeviceLockState.LOCKED, controller.getState());
        assertEquals("锁屏后晚到授权结果不得触发停采副作用", stopsAfterLock, camera.stopCalls);

        // 情形 B：onRejected（相机失败/退避等）同样不续期、到点锁屏。
        FakeClock clock2 = new FakeClock(3_000_000L);
        FakeLaunchCallback launcher2 = new FakeLaunchCallback();
        QueueExecutor executor2 = new QueueExecutor();
        AssistantLockController controller2 = newController(clock2, launcher2, executor2);
        controller2.setCameraWakeCallback(new RecordingCameraWake());
        FakePresenceProvider provider2 = new FakePresenceProvider();
        controller2.setPresenceCheckProvider(provider2);
        controller2.unlockToAssistant();
        clock2.advance(285_000L);
        controller2.tick();
        executor2.runAll();
        provider2.reject(AssistantFaceRecognitionBridge.REJECT_CAMERA_FAILED);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller2.getState());
        clock2.advance(15_000L);
        controller2.tick();
        assertEquals(DeviceLockState.LOCKED, controller2.getState());
        assertEquals(1, launcher2.calls);

        // 情形 C：provider 一直不回报结果（窗口挂起）→ deadline 到点取消并锁屏。
        FakeClock clock3 = new FakeClock(4_000_000L);
        FakeLaunchCallback launcher3 = new FakeLaunchCallback();
        QueueExecutor executor3 = new QueueExecutor();
        AssistantLockController controller3 = newController(clock3, launcher3, executor3);
        controller3.setCameraWakeCallback(new RecordingCameraWake());
        FakePresenceProvider provider3 = new FakePresenceProvider();
        controller3.setPresenceCheckProvider(provider3);
        controller3.unlockToAssistant();
        clock3.advance(285_000L);
        controller3.tick();
        executor3.runAll();
        assertEquals(1, provider3.startCalls);
        clock3.advance(15_000L);
        controller3.tick();
        assertEquals(DeviceLockState.LOCKED, controller3.getState());
        assertEquals(1, launcher3.calls);
        assertTrue("到点必须取消进行中窗口并停采", provider3.cancelCalls >= 1);
        provider3.lastCallback.onAuthorized("owner");
        assertEquals(DeviceLockState.LOCKED, controller3.getState());
        assertEquals("挂起窗口超时后的晚到结果不得再拉起锁屏", 1, launcher3.calls);
    }

    @Test
    public void preLockPresenceCheckSkipsCameraAndLocksWhenBridgeUnavailable() {
        // 能力缺失（provider.isAvailable() == false）：不启相机，15s 检查点即回锁。
        FakeClock clock = new FakeClock(5_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        RecordingCameraWake camera = new RecordingCameraWake();
        controller.setCameraWakeCallback(camera);
        FakePresenceProvider provider = new FakePresenceProvider();
        provider.available = false;
        controller.setPresenceCheckProvider(provider);
        controller.unlockToAssistant();

        clock.advance(285_000L);
        controller.tick();
        assertEquals("能力缺失不得调用 provider.start", 0, provider.startCalls);
        assertEquals("能力缺失不得提交异步任务", 0, executor.executeCalls);
        assertEquals("能力缺失在 15s 检查点即回锁", DeviceLockState.LOCKED, controller.getState());
        assertEquals(1, launcher.calls);
        assertEquals("能力缺失不得调用 provider.cancel 误触停采", 0, provider.cancelCalls);
        assertEquals("仅解锁停采与回锁停采两次通知", 2, camera.stopCalls);

        // provider == null 同：不启相机（不触达执行器），15s 检查点即回锁。
        FakeClock clock2 = new FakeClock(6_000_000L);
        FakeLaunchCallback launcher2 = new FakeLaunchCallback();
        QueueExecutor executor2 = new QueueExecutor();
        AssistantLockController controller2 = newController(clock2, launcher2, executor2);
        controller2.setCameraWakeCallback(new RecordingCameraWake());
        controller2.unlockToAssistant();
        clock2.advance(285_000L);
        controller2.tick();
        assertEquals(0, executor2.executeCalls);
        assertEquals(DeviceLockState.LOCKED, controller2.getState());
        assertEquals(1, launcher2.calls);
    }

    @Test
    public void preLockPresenceCheckDoesNotRepeatWithinSameIdleWindow() {
        FakeClock clock = new FakeClock(7_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        controller.setCameraWakeCallback(new RecordingCameraWake());
        FakePresenceProvider provider = new FakePresenceProvider();
        controller.setPresenceCheckProvider(provider);
        controller.unlockToAssistant();

        clock.advance(285_000L);
        controller.tick();
        executor.runAll();
        assertEquals(1, provider.startCalls);

        // 未授权/窗口结束后同一次空闲窗口内不得重复触发复核。
        provider.end();
        clock.advance(5_000L);
        controller.tick();
        assertEquals("同一空闲窗口内未授权后不得重复触发", 1, executor.executeCalls);
        assertEquals(1, provider.startCalls);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        clock.advance(10_000L);
        controller.tick();
        assertEquals(DeviceLockState.LOCKED, controller.getState());
        assertEquals(1, launcher.calls);

        // 用户活动取消进行中复核：provider 被取消停采，晚到授权结果被忽略。
        FakeClock clock2 = new FakeClock(8_000_000L);
        FakeLaunchCallback launcher2 = new FakeLaunchCallback();
        QueueExecutor executor2 = new QueueExecutor();
        AssistantLockController controller2 = newController(clock2, launcher2, executor2);
        RecordingCameraWake camera2 = new RecordingCameraWake();
        controller2.setCameraWakeCallback(camera2);
        FakePresenceProvider provider2 = new FakePresenceProvider();
        controller2.setPresenceCheckProvider(provider2);
        controller2.unlockToAssistant();
        clock2.advance(285_000L);
        controller2.tick();
        executor2.runAll();
        assertEquals(1, provider2.startCalls);
        assertTrue(provider2.windowOpen);

        int stopsBeforeUserActivity = camera2.stopCalls;
        controller2.onUserActivity();
        assertTrue("用户活动必须取消进行中复核并停采", provider2.cancelCalls >= 1);
        assertFalse(provider2.windowOpen);
        provider2.lastCallback.onAuthorized("owner");
        assertEquals("取消后晚到授权结果不得续期/解锁",
                DeviceLockState.UNLOCKED_ASSISTANT, controller2.getState());
        assertEquals("取消后晚到授权结果不得产生停采副作用",
                stopsBeforeUserActivity, camera2.stopCalls);

        // 用户活动重置计时：新窗口 4m45s 前 1ms 不重复触发；到点再次触发后远程锁屏取消。
        clock2.advance(284_999L);
        controller2.tick();
        assertEquals(1, executor2.executeCalls);
        clock2.advance(1L);
        controller2.tick();
        executor2.runAll();
        assertEquals(2, provider2.startCalls);

        controller2.onRemoteLockCommand();
        assertEquals(DeviceLockState.LOCKED, controller2.getState());
        assertEquals(1, launcher2.calls);
        int cancelCallsAfterRemoteLock = provider2.cancelCalls;
        int stopsAfterRemoteLock = camera2.stopCalls;
        provider2.lastCallback.onAuthorized("owner");
        assertEquals("远程锁屏后晚到授权结果不得解锁/续期",
                DeviceLockState.LOCKED, controller2.getState());
        assertEquals("远程锁屏后晚到授权结果不得再触发停采副作用",
                stopsAfterRemoteLock, camera2.stopCalls);
        assertEquals(cancelCallsAfterRemoteLock, provider2.cancelCalls);
    }

    @Test
    public void presenceStartFailureAndExecutorRejectionDoNotBlockOrRenew() {
        // provider.start 抛异常：取消停采、按未授权处理、不阻塞 ticker、到点锁屏。
        FakeClock clock = new FakeClock(9_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        ImmediateExecutor executor = new ImmediateExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        controller.setCameraWakeCallback(new RecordingCameraWake());
        FakePresenceProvider provider = new FakePresenceProvider();
        provider.throwOnStart = true;
        controller.setPresenceCheckProvider(provider);
        controller.unlockToAssistant();
        clock.advance(285_000L);
        controller.tick();
        assertEquals(1, provider.startCalls);
        assertEquals("start 异常不得提前锁屏", DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertTrue("start 异常必须确保停采", provider.cancelCalls >= 1);
        clock.advance(15_000L);
        controller.tick();
        assertEquals(DeviceLockState.LOCKED, controller.getState());
        assertEquals(1, launcher.calls);

        // 执行器拒绝任务：catch 后按失败处理，不阻塞 ticker、不续期、到点锁屏。
        FakeClock clock2 = new FakeClock(10_000_000L);
        FakeLaunchCallback launcher2 = new FakeLaunchCallback();
        RejectingExecutor rejecting = new RejectingExecutor();
        AssistantLockController controller2 = newController(clock2, launcher2, rejecting);
        controller2.setCameraWakeCallback(new RecordingCameraWake());
        FakePresenceProvider provider2 = new FakePresenceProvider();
        controller2.setPresenceCheckProvider(provider2);
        controller2.unlockToAssistant();
        clock2.advance(285_000L);
        controller2.tick();
        assertEquals(1, rejecting.executeCalls);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller2.getState());
        assertTrue("提交失败必须确保停采", provider2.cancelCalls >= 1);
        clock2.advance(15_000L);
        controller2.tick();
        assertEquals(DeviceLockState.LOCKED, controller2.getState());
        assertEquals(1, launcher2.calls);
    }

    @Test
    public void presenceCheckWithImmediateExecutorHandlesSynchronousAuthorizedCallback() {
        FakeClock clock = new FakeClock(11_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        ImmediateExecutor executor = new ImmediateExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        RecordingCameraWake camera = new RecordingCameraWake();
        controller.setCameraWakeCallback(camera);
        FakePresenceProvider provider = new FakePresenceProvider();
        provider.authorizeOnStart = true;
        controller.setPresenceCheckProvider(provider);
        controller.unlockToAssistant();

        clock.advance(285_000L);
        controller.tick();
        assertEquals(1, provider.startCalls);
        assertEquals("同步授权回调不得死锁或误锁屏", DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertEquals("同步授权回调必须触发停采", 2, camera.stopCalls);
        assertFalse("授权后窗口不得保持开启", provider.windowOpen);

        // 已续期：原 5 分钟点不锁；且不重复触发。
        clock.advance(15_000L);
        controller.tick();
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertEquals(0, launcher.calls);
        assertEquals(1, provider.startCalls);
    }

    @Test
    public void defaultFaceBridgeAdapterRenewsOnAuthorizedFaceAndSkipsCameraWhenUnavailable() {
        // 默认桥适配：setFaceRecognitionBridge 把桥的 onUnlocked 映射为授权续期。
        FakeClock clock = new FakeClock(12_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        RecordingCameraWake camera = new RecordingCameraWake();
        controller.setCameraWakeCallback(camera);
        FaceUnlockGate gate = new FaceUnlockGate(clock,
                new HashSet<String>(Collections.singletonList("owner")),
                FaceUnlockGate.DEFAULT_STRICT_THRESHOLD);
        FakeBridgeCamera driver = new FakeBridgeCamera();
        FakeBridgeScheduler scheduler = new FakeBridgeScheduler();
        AssistantFaceRecognitionBridge bridge = new AssistantFaceRecognitionBridge(clock, gate,
                new FakeBridgeAvailability(true, true), driver, scheduler);
        controller.setFaceRecognitionBridge(bridge);
        controller.unlockToAssistant();

        clock.advance(285_000L);
        controller.tick();
        assertEquals("ticker 不得阻塞启动相机", 0, driver.starts);
        executor.runAll();
        assertEquals(1, driver.starts);
        assertEquals("适配器会把复核窗口钳制到门禁 10s（不是 preTimeoutMs=15s）",
                FaceUnlockGate.DEFAULT_WINDOW_MS, scheduler.delayMs);
        assertTrue(bridge.isWindowOpen());

        AssistantFaceRecognitionBridge.setActiveBridge(bridge);
        try {
            AssistantFaceRecognitionBridge.dispatchNativeResult("VERIFIED owner 95%");
        } finally {
            AssistantFaceRecognitionBridge.clearActiveBridge(bridge);
        }
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertTrue("授权后桥必须停采", driver.stops >= 1);
        assertEquals("授权后必须转发停采通知", 2, camera.stopCalls);

        clock.advance(15_000L);
        controller.tick();
        assertEquals("授权续期后原超时点不得锁屏", DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertEquals(0, launcher.calls);

        // 能力缺失桥：不启动相机，15s 检查点即回锁。
        FakeClock clock2 = new FakeClock(13_000_000L);
        FakeLaunchCallback launcher2 = new FakeLaunchCallback();
        QueueExecutor executor2 = new QueueExecutor();
        AssistantLockController controller2 = newController(clock2, launcher2, executor2);
        controller2.setCameraWakeCallback(new RecordingCameraWake());
        FaceUnlockGate gate2 = new FaceUnlockGate(clock2,
                new HashSet<String>(Collections.singletonList("owner")),
                FaceUnlockGate.DEFAULT_STRICT_THRESHOLD);
        FakeBridgeCamera driver2 = new FakeBridgeCamera();
        FakeBridgeScheduler scheduler2 = new FakeBridgeScheduler();
        AssistantFaceRecognitionBridge unavailableBridge = new AssistantFaceRecognitionBridge(clock2, gate2,
                new FakeBridgeAvailability(false, true), driver2, scheduler2);
        controller2.setFaceRecognitionBridge(unavailableBridge);
        controller2.unlockToAssistant();
        clock2.advance(285_000L);
        controller2.tick();
        assertEquals(0, driver2.starts);
        assertEquals(0, executor2.executeCalls);
        assertEquals(DeviceLockState.LOCKED, controller2.getState());
        assertEquals(1, launcher2.calls);
    }

    @Test
    public void clearFaceRecognitionBridgeOnlyClearsMatchingBridge() {
        FakeClock clock = new FakeClock(14_000_000L);
        FaceUnlockGate gate = new FaceUnlockGate(clock,
                new HashSet<String>(Collections.singletonList("owner")),
                FaceUnlockGate.DEFAULT_STRICT_THRESHOLD);
        FakeBridgeCamera driver = new FakeBridgeCamera();
        AssistantFaceRecognitionBridge boundBridge = new AssistantFaceRecognitionBridge(clock, gate,
                new FakeBridgeAvailability(true, true), driver, new FakeBridgeScheduler());
        AssistantFaceRecognitionBridge otherBridge = new AssistantFaceRecognitionBridge(clock, gate,
                new FakeBridgeAvailability(true, true), new FakeBridgeCamera(), new FakeBridgeScheduler());

        // 旧 Activity destroy 用错桥清理不得清掉新绑定的桥。
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        controller.setCameraWakeCallback(new RecordingCameraWake());
        controller.setFaceRecognitionBridge(boundBridge);
        controller.clearFaceRecognitionBridge(otherBridge);
        controller.unlockToAssistant();
        clock.advance(285_000L);
        controller.tick();
        executor.runAll();
        assertEquals("非匹配 clear 不得清掉当前绑定的桥", 1, driver.starts);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        boundBridge.cancel();

        // 匹配的 clear 必须解绑：此后 15s 检查点无可用桥→不启相机直接回锁。
        FakeClock clock2 = new FakeClock(15_000_000L);
        FaceUnlockGate gate2 = new FaceUnlockGate(clock2,
                new HashSet<String>(Collections.singletonList("owner")),
                FaceUnlockGate.DEFAULT_STRICT_THRESHOLD);
        FakeBridgeCamera driver2 = new FakeBridgeCamera();
        AssistantFaceRecognitionBridge boundBridge2 = new AssistantFaceRecognitionBridge(clock2, gate2,
                new FakeBridgeAvailability(true, true), driver2, new FakeBridgeScheduler());
        FakeLaunchCallback launcher2 = new FakeLaunchCallback();
        QueueExecutor executor2 = new QueueExecutor();
        AssistantLockController controller2 = newController(clock2, launcher2, executor2);
        controller2.setCameraWakeCallback(new RecordingCameraWake());
        controller2.setFaceRecognitionBridge(boundBridge2);
        controller2.clearFaceRecognitionBridge(boundBridge2);
        controller2.unlockToAssistant();
        clock2.advance(285_000L);
        controller2.tick();
        assertEquals("解绑后不得启动相机", 0, driver2.starts);
        assertEquals(0, executor2.executeCalls);
        assertEquals(DeviceLockState.LOCKED, controller2.getState());
        assertEquals(1, launcher2.calls);
    }

    // ---------------------------------------------------------------------
    // W4-2 审校修复（I-1/I-2/M-1~M-8）
    // ---------------------------------------------------------------------

    @Test
    public void queuedPresenceTaskCancelledBeforeExecutionNeverStartsCamera() {
        // 用户在任务执行前活动：已排队任务不得再启动 provider/相机窗口。
        FakeClock clock = new FakeClock(16_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        controller.setCameraWakeCallback(new RecordingCameraWake());
        FakePresenceProvider provider = new FakePresenceProvider();
        controller.setPresenceCheckProvider(provider);
        controller.unlockToAssistant();
        clock.advance(285_000L);
        controller.tick();
        assertEquals(1, executor.executeCalls);
        assertEquals(0, provider.startCalls);

        controller.onUserActivity();
        executor.runAll();
        assertEquals("取消后已排队任务不得启动 provider", 0, provider.startCalls);
        assertFalse(provider.windowOpen);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());

        // 一键/远程锁屏取消：排队任务同样不得启动窗口。
        FakeClock clock2 = new FakeClock(17_000_000L);
        FakeLaunchCallback launcher2 = new FakeLaunchCallback();
        QueueExecutor executor2 = new QueueExecutor();
        AssistantLockController controller2 = newController(clock2, launcher2, executor2);
        controller2.setCameraWakeCallback(new RecordingCameraWake());
        FakePresenceProvider provider2 = new FakePresenceProvider();
        controller2.setPresenceCheckProvider(provider2);
        controller2.unlockToAssistant();
        clock2.advance(285_000L);
        controller2.tick();
        controller2.lockNow();
        executor2.runAll();
        assertEquals("锁屏取消后已排队任务不得启动 provider", 0, provider2.startCalls);
        assertFalse(provider2.windowOpen);
        assertEquals(DeviceLockState.LOCKED, controller2.getState());
        assertEquals(1, launcher2.calls);

        // stop() 取消：排队任务同样不得启动窗口。
        FakeClock clock3 = new FakeClock(18_000_000L);
        FakeLaunchCallback launcher3 = new FakeLaunchCallback();
        QueueExecutor executor3 = new QueueExecutor();
        AssistantLockController controller3 = newController(clock3, launcher3, executor3);
        controller3.setCameraWakeCallback(new RecordingCameraWake());
        FakePresenceProvider provider3 = new FakePresenceProvider();
        controller3.setPresenceCheckProvider(provider3);
        controller3.unlockToAssistant();
        clock3.advance(285_000L);
        controller3.tick();
        controller3.stop();
        executor3.runAll();
        assertEquals("stop 取消后已排队任务不得启动 provider", 0, provider3.startCalls);
        assertFalse(provider3.windowOpen);
    }

    @Test
    public void inFlightPresenceStartCancelledDuringStartStopsOpenedWindow() {
        FakeClock clock = new FakeClock(19_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        ImmediateExecutor executor = new ImmediateExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        RecordingCameraWake camera = new RecordingCameraWake();
        controller.setCameraWakeCallback(camera);
        FakePresenceProvider provider = new FakePresenceProvider();
        controller.setPresenceCheckProvider(provider);
        controller.unlockToAssistant();
        clock.advance(285_000L);

        // 模拟 start 进行中（窗口尚未打开）主线程触发用户活动取消：取消时尚无窗口可停。
        provider.duringStart = new Runnable() {
            @Override
            public void run() {
                controller.onUserActivity();
            }
        };
        controller.tick();
        assertEquals(1, provider.startCalls);
        assertFalse("start 返回后不得遗留运行中相机窗口", provider.windowOpen);
        assertEquals("start 返回后必须补停采关闭刚打开的窗口", 1, provider.windowStops);
        assertTrue(provider.cancelCalls >= 1);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
    }

    @Test
    public void stalePresenceFailureDoesNotCancelNewGenerationWindow() {
        FakeClock clock = new FakeClock(20_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        ImmediateExecutor executor = new ImmediateExecutor();
        final AssistantLockController controller = newController(clock, launcher, executor);
        controller.setCameraWakeCallback(new RecordingCameraWake());
        final FakePresenceProvider oldProvider = new FakePresenceProvider();
        oldProvider.throwOnStart = true;
        final FakePresenceProvider newProvider = new FakePresenceProvider();
        final int[] newCancelAtHook = new int[]{-1};
        oldProvider.duringStart = new Runnable() {
            @Override
            public void run() {
                // start 进行中：替换 provider 并让新 generation 打开窗口，随后旧 start 抛异常。
                controller.setPresenceCheckProvider(newProvider);
                controller.tick();
                newCancelAtHook[0] = newProvider.cancelCalls;
            }
        };
        controller.setPresenceCheckProvider(oldProvider);
        controller.unlockToAssistant();
        clock.advance(285_000L);

        controller.tick();
        assertEquals(1, oldProvider.startCalls);
        assertEquals("替换时旧 provider 被停采一次", 1, oldProvider.cancelCalls);
        assertEquals("新 generation 必须已启动窗口", 1, newProvider.startCalls);
        assertTrue("新 generation 窗口必须保持开启", newProvider.windowOpen);
        assertTrue(newCancelAtHook[0] >= 0);
        assertEquals("stale 失败任务不得误停新 generation 窗口",
                newCancelAtHook[0], newProvider.cancelCalls);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertEquals(0, launcher.calls);
    }

    @Test
    public void clearNullClearsInjectedProviderAndCancelsPending() {
        FakeClock clock = new FakeClock(21_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        controller.setCameraWakeCallback(new RecordingCameraWake());
        FakePresenceProvider provider = new FakePresenceProvider();
        controller.setPresenceCheckProvider(provider);
        controller.unlockToAssistant();
        clock.advance(285_000L);
        controller.tick();
        executor.runAll();
        assertEquals(1, provider.startCalls);
        assertTrue(provider.windowOpen);

        // M-2：setPresenceCheckProvider 注入的 provider（boundFaceBridge==null）也能被 null 清除；
        // M-5：清除发生在 pending 中时取消窗口并清 pending，下一次 tick 无 provider 即回锁。
        controller.clearFaceRecognitionBridge(null);
        assertTrue("清除时必须停采", provider.cancelCalls >= 1);
        assertFalse(provider.windowOpen);
        assertEquals("取消 pending 不立即锁屏", DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());

        controller.tick();
        assertEquals("清除后下一次 tick 无可用 provider 即回锁", DeviceLockState.LOCKED,
                controller.getState());
        assertEquals(1, launcher.calls);
    }

    @Test
    public void providerReplacedDuringAvailabilityProbeReturnsPendingAndRetriesNextTick() {
        FakeClock clock = new FakeClock(22_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        final AssistantLockController controller = newController(clock, launcher, executor);
        controller.setCameraWakeCallback(new RecordingCameraWake());
        final FakePresenceProvider providerA = new FakePresenceProvider();
        final FakePresenceProvider providerB = new FakePresenceProvider();
        providerA.duringIsAvailable = new Runnable() {
            @Override
            public void run() {
                controller.setPresenceCheckProvider(providerB);
            }
        };
        controller.setPresenceCheckProvider(providerA);
        controller.unlockToAssistant();
        clock.advance(285_000L);

        controller.tick();
        // M-6：探测期间被替换不得按 ABSENT 在 4m45s 立即回锁，也不得启动任何 provider。
        assertEquals("探测期间被替换不得立即锁屏", DeviceLockState.UNLOCKED_ASSISTANT,
                controller.getState());
        assertEquals(0, launcher.calls);
        assertEquals(0, providerA.startCalls);
        assertEquals(0, providerB.startCalls);
        assertEquals(0, executor.executeCalls);

        // 新 provider 留在位：下一 tick 重新发起并使用 providerB。
        controller.tick();
        executor.runAll();
        assertEquals(1, providerB.startCalls);
        assertTrue(providerB.windowOpen);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
    }

    @Test
    public void settingSamePresenceProviderAgainDoesNotInvalidateInFlightCheck() {
        FakeClock clock = new FakeClock(27_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        controller.setCameraWakeCallback(new RecordingCameraWake());
        FakePresenceProvider provider = new FakePresenceProvider();
        controller.setPresenceCheckProvider(provider);
        controller.unlockToAssistant();
        clock.advance(285_000L);
        controller.tick();
        executor.runAll();
        assertEquals(1, provider.startCalls);
        assertTrue(provider.windowOpen);

        // m-3：幂等重复注入同一 provider，不得作废在途复核/取消窗口。
        controller.setPresenceCheckProvider(provider);
        assertEquals("幂等设置不得停采在途窗口", 0, provider.cancelCalls);
        assertTrue("幂等设置不得关闭在途窗口", provider.windowOpen);

        provider.authorize("owner");
        assertEquals("在途复核仍应被接受并续期", DeviceLockState.UNLOCKED_ASSISTANT,
                controller.getState());
        assertTrue("授权后必须确保 provider 停采", provider.cancelCalls >= 1);
        clock.advance(DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS);
        controller.tick();
        assertEquals("续期后原超时点不得锁屏", DeviceLockState.UNLOCKED_ASSISTANT,
                controller.getState());
        assertEquals(0, launcher.calls);
    }

    @Test
    public void stopCancelsPendingPresenceCheckAndIgnoresLateAuthorizedResult() {
        FakeClock clock = new FakeClock(23_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        FakeTicker ticker = new FakeTicker();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = new AssistantLockController(clock, launcher, ticker,
                OWN_PACKAGE, DeviceLockStateMachine.DEFAULT_IDLE_TIMEOUT_MS,
                DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS, executor);
        RecordingCameraWake camera = new RecordingCameraWake();
        controller.setCameraWakeCallback(camera);
        FakePresenceProvider provider = new FakePresenceProvider();
        controller.setPresenceCheckProvider(provider);
        controller.start();
        assertTrue(ticker.started);
        controller.unlockToAssistant();
        clock.advance(285_000L);
        controller.tick();
        executor.runAll();
        assertTrue(provider.windowOpen);

        int stopsBefore = camera.stopCalls;
        controller.stop();
        assertTrue("stop() 必须取消 ticker", ticker.canceled);
        assertTrue("stop() 必须取消进行中复核并停采", provider.cancelCalls >= 1);
        assertFalse(provider.windowOpen);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());

        // 取消后晚到授权结果必须被忽略（不续期/不解锁/不产生停采副作用）。
        provider.lastCallback.onAuthorized("owner");
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller.getState());
        assertEquals(stopsBefore, camera.stopCalls);
    }

    @Test
    public void defaultFaceBridgeClampsWindowToGate10sAndLateEventDoesNotRenew() {
        // 情形 A：第 11s 到达的授权人脸已超出 10s 门禁窗口 -> 按超窗收尾，不续期，到点锁屏。
        FakeClock clock = new FakeClock(24_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        controller.setCameraWakeCallback(new RecordingCameraWake());
        FaceUnlockGate gate = new FaceUnlockGate(clock,
                new HashSet<String>(Collections.singletonList("owner")),
                FaceUnlockGate.DEFAULT_STRICT_THRESHOLD);
        FakeBridgeCamera driver = new FakeBridgeCamera();
        FakeBridgeScheduler scheduler = new FakeBridgeScheduler();
        AssistantFaceRecognitionBridge bridge = new AssistantFaceRecognitionBridge(clock, gate,
                new FakeBridgeAvailability(true, true), driver, scheduler);
        controller.setFaceRecognitionBridge(bridge);
        controller.unlockToAssistant();
        clock.advance(285_000L);
        controller.tick();
        executor.runAll();
        assertEquals(10_000L, scheduler.delayMs);
        assertEquals(1, driver.starts);

        clock.advance(11_000L);
        AssistantFaceRecognitionBridge.setActiveBridge(bridge);
        try {
            AssistantFaceRecognitionBridge.dispatchNativeResult("VERIFIED owner 95%");
        } finally {
            AssistantFaceRecognitionBridge.clearActiveBridge(bridge);
        }
        assertEquals("超窗授权事件不得续期/解锁", DeviceLockState.UNLOCKED_ASSISTANT,
                controller.getState());
        assertTrue("超窗事件必须停采", driver.stops >= 1);
        clock.advance(4_000L);
        controller.tick();
        assertEquals("10s 窗口结束且未续期，到 5 分钟 deadline 必须锁屏",
                DeviceLockState.LOCKED, controller.getState());
        assertEquals(1, launcher.calls);

        // 情形 B：10s 超时调度任务触发 -> 窗口结束、停采、不续期，到点锁屏。
        FakeClock clock2 = new FakeClock(25_000_000L);
        FakeLaunchCallback launcher2 = new FakeLaunchCallback();
        QueueExecutor executor2 = new QueueExecutor();
        AssistantLockController controller2 = newController(clock2, launcher2, executor2);
        controller2.setCameraWakeCallback(new RecordingCameraWake());
        FaceUnlockGate gate2 = new FaceUnlockGate(clock2,
                new HashSet<String>(Collections.singletonList("owner")),
                FaceUnlockGate.DEFAULT_STRICT_THRESHOLD);
        FakeBridgeCamera driver2 = new FakeBridgeCamera();
        FakeBridgeScheduler scheduler2 = new FakeBridgeScheduler();
        AssistantFaceRecognitionBridge bridge2 = new AssistantFaceRecognitionBridge(clock2, gate2,
                new FakeBridgeAvailability(true, true), driver2, scheduler2);
        controller2.setFaceRecognitionBridge(bridge2);
        controller2.unlockToAssistant();
        clock2.advance(285_000L);
        controller2.tick();
        executor2.runAll();
        assertEquals(10_000L, scheduler2.delayMs);
        clock2.advance(10_000L);
        scheduler2.fire();
        assertFalse(bridge2.isWindowOpen());
        assertTrue("10s 超时结束必须停采", driver2.stops >= 1);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, controller2.getState());
        clock2.advance(5_000L);
        controller2.tick();
        assertEquals(DeviceLockState.LOCKED, controller2.getState());
        assertEquals(1, launcher2.calls);
    }

    @Test
    public void defaultFaceBridgeBackoffRejectionDoesNotStartCameraAndLocksAtDeadline() {
        FakeClock clock = new FakeClock(26_000_000L);
        FakeLaunchCallback launcher = new FakeLaunchCallback();
        QueueExecutor executor = new QueueExecutor();
        AssistantLockController controller = newController(clock, launcher, executor);
        controller.setCameraWakeCallback(new RecordingCameraWake());
        FaceUnlockGate gate = new FaceUnlockGate(clock,
                new HashSet<String>(Collections.singletonList("owner")),
                FaceUnlockGate.DEFAULT_STRICT_THRESHOLD,
                FaceUnlockGate.DEFAULT_WINDOW_MS, 1, new long[]{600_000L});
        // 先制造门禁退避（单次失败即进入退避，覆盖 4m45s 复核时刻）。
        assertTrue(gate.openRecognitionWindow());
        gate.onRecognitionEvent("stranger", 0.99, false);
        gate.closeRecognitionWindow();
        assertTrue(gate.isBackoffActive());

        FakeBridgeCamera driver = new FakeBridgeCamera();
        FakeBridgeScheduler scheduler = new FakeBridgeScheduler();
        AssistantFaceRecognitionBridge bridge = new AssistantFaceRecognitionBridge(clock, gate,
                new FakeBridgeAvailability(true, true), driver, scheduler);
        controller.setFaceRecognitionBridge(bridge);
        controller.unlockToAssistant();
        clock.advance(285_000L);
        controller.tick();
        executor.runAll();
        assertEquals("退避中不得启动相机", 0, driver.starts);
        assertEquals(0, scheduler.scheduleCount);
        assertEquals("退避拒绝不续期也不提前锁", DeviceLockState.UNLOCKED_ASSISTANT,
                controller.getState());
        clock.advance(15_000L);
        controller.tick();
        assertEquals(DeviceLockState.LOCKED, controller.getState());
        assertEquals(1, launcher.calls);
    }

    @Test
    public void lockAndHomeActivitiesBindDeviceFaceBridgeAndBothClearOnTeardown() throws Exception {
        String lockSrc = readRepoFile(
                "src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java");
        assertTrue("锁屏页必须经设备端工厂构造人脸桥",
                lockSrc.contains("AssistantFaceRecognitionBridge.forDevice("));
        assertTrue("锁屏页必须把桥绑定到进程级控制器",
                lockSrc.contains("controller.setFaceRecognitionBridge(faceBridge)"));
        assertFalse("锁屏页不得再自行探测模型/模板能力", lockSrc.contains("probeFaceCapability"));
        String lockPause = methodBody(lockSrc, "protected void onPause()");
        assertTrue("锁屏 onPause 必须按实例解绑控制器桥",
                lockPause.contains("controller.clearFaceRecognitionBridge(faceBridge)"));
        String lockDestroy = methodBody(lockSrc, "protected void onDestroy()");
        assertTrue("锁屏 onDestroy 必须按实例解绑控制器桥",
                lockDestroy.contains("controller.clearFaceRecognitionBridge(faceBridge)"));

        String homeSrc = readRepoFile(
                "src/java/com/example/rk3288_opencv/assistant/ui/AssistantHomeActivity.java");
        assertTrue("首页必须经设备端工厂构造人脸桥",
                homeSrc.contains("AssistantFaceRecognitionBridge.forDevice("));
        String homeOnCreate = methodBody(homeSrc, "protected void onCreate(Bundle savedInstanceState)");
        assertTrue("首页 onCreate 必须把桥绑定到进程级控制器",
                homeOnCreate.contains("setFaceRecognitionBridge(faceBridge)"));
        String homeOnDestroy = methodBody(homeSrc, "protected void onDestroy()");
        assertTrue("首页 onDestroy 必须取消进行中窗口", homeOnDestroy.contains("faceBridge.cancel()"));
        assertTrue("首页 onDestroy 必须按实例解绑控制器桥",
                homeOnDestroy.contains("clearFaceRecognitionBridge(faceBridge)"));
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
