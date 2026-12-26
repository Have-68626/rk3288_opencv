package com.example.rk3288_opencv.assistant.lock;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;
import static org.junit.Assert.fail;

import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.AssistantTodoItem;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.ui.AssistantUiPresenter;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * W4-1（E-01）：2A 人脸解锁识别事件桥与按需 10s 相机窗口。
 *
 * <p>纯 JVM 单测：注入假单调时钟、假相机驱动与假调度器，验证真实状态机行为
 * （可用性 fail-closed、授权即时停采、非白名单/低分计入窗口失败、超时停采、取消幂等、
 * start 期间同步解锁/取消的竞态收尾、JSON 只取 hits 命中对象内分数），
 * 以及锁屏策略白名单持久化往返与损坏行拒绝。源码文本守卫仅作辅助，证明
 * {@code AssistantLockActivity} 在 onPause/onDestroy 调用了桥的 cancel 并保留既有守卫。
 */
public class AssistantFaceRecognitionBridgeTest {

    @Rule
    public TemporaryFolder tmp = new TemporaryFolder();

    private static final double THRESHOLD = FaceUnlockGate.DEFAULT_STRICT_THRESHOLD;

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

    static final class FakeCameraDriver implements AssistantFaceRecognitionBridge.CameraDriver {
        int starts;
        int stops;
        boolean running;

        @Override
        public void start() {
            starts++;
            running = true;
        }

        @Override
        public void stop() {
            stops++;
            running = false;
        }
    }

    /**
     * 在 start() 内部同步触发解锁/取消的驱动，用于复现 I-2「start 与解锁/取消竞态」。
     */
    static final class RacingCameraDriver implements AssistantFaceRecognitionBridge.CameraDriver {
        int starts;
        int stops;
        boolean running;
        boolean cancelDuringStart;
        AssistantFaceRecognitionBridge bridge;
        String userId = "";
        double score;
        FaceUnlockGate.Decision triggeredDecision;

        @Override
        public void start() {
            starts++;
            running = true;
            if (bridge == null) {
                return;
            }
            if (cancelDuringStart) {
                bridge.cancel();
            } else {
                triggeredDecision = bridge.onRecognitionResult(userId, score, true);
            }
        }

        @Override
        public void stop() {
            stops++;
            running = false;
        }
    }

    static final class ThrowingCameraDriver implements AssistantFaceRecognitionBridge.CameraDriver {
        int starts;
        int stops;

        @Override
        public void start() {
            starts++;
            throw new IllegalStateException("camera_driver_boom");
        }

        @Override
        public void stop() {
            stops++;
        }
    }

    /**
     * 假调度器：cancel() 不丢弃已调度任务（真实 Handler 中已入队/已取消的消息仍可能触发），
     * 由桥内 windowToken 守卫决定是否生效——这样「已取消的超时不再停采」才真正被测试覆盖。
     */
    static final class FakeScheduler implements AssistantFaceRecognitionBridge.Scheduler {
        int scheduleCount;
        int cancelCount;
        long lastDelayMs = -1L;
        final List<Runnable> tasks = new ArrayList<>();

        @Override
        public void schedule(Runnable task, long delayMs) {
            scheduleCount++;
            lastDelayMs = delayMs;
            tasks.add(task);
        }

        @Override
        public void cancel() {
            cancelCount++;
        }

        Runnable taskAt(int index) {
            return tasks.get(index);
        }

        void fireLatest() {
            if (!tasks.isEmpty()) {
                tasks.get(tasks.size() - 1).run();
            }
        }
    }

    static final class FakeAvailability implements AssistantFaceRecognitionBridge.Availability {
        final boolean model;
        final boolean templates;

        FakeAvailability(boolean model, boolean templates) {
            this.model = model;
            this.templates = templates;
        }

        @Override
        public boolean hasModel() {
            return model;
        }

        @Override
        public boolean hasTemplates() {
            return templates;
        }
    }

    static final class RecordingCallback implements AssistantFaceRecognitionBridge.Callback {
        int unlockedCount;
        String unlockedUser = "";
        double unlockedScore = -1.0;
        int endedCount;
        final List<FaceUnlockGate.Decision> failed = new ArrayList<>();
        final List<String> rejected = new ArrayList<>();

        @Override
        public void onUnlocked(String userId, double score) {
            unlockedCount++;
            unlockedUser = userId;
            unlockedScore = score;
        }

        @Override
        public void onWindowFailed(FaceUnlockGate.Decision reason) {
            failed.add(reason);
        }

        @Override
        public void onWindowEnded() {
            endedCount++;
        }

        @Override
        public void onWindowRejected(String reasonCode) {
            rejected.add(reasonCode);
        }
    }

    private static FaceUnlockGate newGate(FakeClock clock, String... authorized) {
        return new FaceUnlockGate(clock, new HashSet<>(Arrays.asList(authorized)), THRESHOLD);
    }

    private static AssistantFaceRecognitionBridge newBridge(FakeClock clock, FaceUnlockGate gate,
                                                            FakeAvailability availability,
                                                            AssistantFaceRecognitionBridge.CameraDriver driver,
                                                            FakeScheduler scheduler) {
        return new AssistantFaceRecognitionBridge(clock, gate, availability, driver, scheduler);
    }

    private void assertUnavailable(boolean model, boolean templates, String... authorized) {
        FakeClock clock = new FakeClock(1_000L);
        FaceUnlockGate gate = newGate(clock, authorized);
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(model, templates), driver, scheduler);

        assertFalse("缺模型/模板/白名单任一即必须不可用（model=" + model + ", templates=" + templates
                + ", users=" + authorized.length + "）", bridge.isAvailable());

        RecordingCallback cb = new RecordingCallback();
        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals("不可用时绝不启动相机", 0, driver.starts);
        assertEquals("不可用时不得调度超时任务", 0, scheduler.scheduleCount);
        assertFalse("不可用时不得打开门禁窗口", gate.isWindowOpen());
        assertTrue("不可用时必须回调拒绝且原因明确",
                cb.rejected.contains(AssistantFaceRecognitionBridge.REJECT_UNAVAILABLE));
        assertEquals(0, cb.unlockedCount);

        FaceUnlockGate.Decision decision = bridge.onRecognitionResult("owner", 0.99, true);
        assertEquals(FaceUnlockGate.Decision.REJECTED_OUTSIDE_WINDOW, decision);
        assertEquals("不可用时绝不解锁（哪怕命中白名单与高分）", 0, cb.unlockedCount);
        assertEquals(0, driver.stops);
    }

    @Test
    public void unavailableWhenModelOrTemplatesOrWhitelistMissing() {
        assertUnavailable(false, true, "owner");
        assertUnavailable(true, false, "owner");
        assertUnavailable(true, true);
        assertUnavailable(false, false);
    }

    @Test
    public void authorizedEventUnlocksAndStopsCameraImmediately() {
        FakeClock clock = new FakeClock(100_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        assertTrue(bridge.isAvailable());

        RecordingCallback cb = new RecordingCallback();
        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals("按需开启窗口才启动相机一次", 1, driver.starts);
        assertEquals(1, scheduler.scheduleCount);
        assertEquals(FaceUnlockGate.DEFAULT_WINDOW_MS, scheduler.lastDelayMs);
        assertTrue(bridge.isWindowOpen());
        assertTrue(gate.isWindowOpen());
        assertEquals(0, driver.stops);

        clock.advance(2_000L);
        FaceUnlockGate.Decision decision = bridge.onRecognitionResult("owner", 0.90, true);
        assertEquals(FaceUnlockGate.Decision.UNLOCK_ACCEPTED, decision);
        assertEquals("授权成功必须立即停采，不等 10s 超时", 1, driver.stops);
        assertEquals("授权成功必须取消超时任务", 1, scheduler.cancelCount);
        assertFalse("授权成功后桥窗口必须关闭", bridge.isWindowOpen());
        assertFalse("授权成功后门禁窗口必须关闭", gate.isWindowOpen());
        assertEquals(1, cb.unlockedCount);
        assertEquals("owner", cb.unlockedUser);
        assertEquals(0.90, cb.unlockedScore, 1e-9);
        assertEquals("解锁不算超时结束", 0, cb.endedCount);

        // 已取消的超时任务即使被触发（走 token 守卫）也不得再次停采或回调 ended。
        clock.advance(FaceUnlockGate.DEFAULT_WINDOW_MS * 2);
        scheduler.fireLatest();
        assertEquals(1, driver.stops);
        assertEquals(0, cb.endedCount);

        // 窗口关闭后再次事件不再处理。
        assertEquals(FaceUnlockGate.Decision.REJECTED_OUTSIDE_WINDOW,
                bridge.onRecognitionResult("owner", 0.99, true));
        assertEquals(1, driver.stops);
        assertEquals(1, cb.unlockedCount);
    }

    @Test
    public void unauthorizedEventCountsFailureAndTimeoutStopsCamera() {
        FakeClock clock = new FakeClock(200_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        RecordingCallback cb = new RecordingCallback();

        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals(1, driver.starts);

        FaceUnlockGate.Decision notAuthorized = bridge.onRecognitionResult("visitor", 0.99, true);
        assertEquals(FaceUnlockGate.Decision.REJECTED_NOT_AUTHORIZED, notAuthorized);
        assertEquals("非白名单已识别人脸每窗口只计 1 次失败", 1, gate.consecutiveFailures());
        assertEquals("失败后窗口继续、相机继续运行", 0, driver.stops);
        assertTrue(bridge.isWindowOpen());
        assertTrue(cb.failed.contains(FaceUnlockGate.Decision.REJECTED_NOT_AUTHORIZED));

        // 同一窗口内再次 AUTH_FAIL / 低分不重复计数，也不停机。
        clock.advance(1_200L);
        assertEquals(FaceUnlockGate.Decision.FAILURE_ALREADY_COUNTED,
                bridge.onRecognitionResult("", 0.0, false));
        assertEquals(FaceUnlockGate.Decision.FAILURE_ALREADY_COUNTED,
                bridge.onRecognitionResult("owner", 0.70, true));
        assertEquals(1, gate.consecutiveFailures());
        assertEquals(0, driver.stops);

        // 假时钟 + 假调度器推到超时：停采一次并关闭窗口。
        clock.advance(FaceUnlockGate.DEFAULT_WINDOW_MS);
        scheduler.fireLatest();
        assertEquals("超时必须停采一次", 1, driver.stops);
        assertFalse(bridge.isWindowOpen());
        assertFalse(gate.isWindowOpen());
        assertEquals(1, cb.endedCount);
        assertEquals(0, cb.unlockedCount);

        // 窗口关闭后事件被拒绝，且不再停采/解锁。
        assertEquals(FaceUnlockGate.Decision.REJECTED_OUTSIDE_WINDOW,
                bridge.onRecognitionResult("owner", 0.99, true));
        assertEquals(1, driver.stops);
        assertEquals(0, cb.unlockedCount);
    }

    @Test
    public void lowScoreAndAuthFailCountedThroughBridgeWithoutStoppingCamera() {
        FakeClock clock = new FakeClock(250_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        RecordingCallback cb = new RecordingCallback();

        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals(FaceUnlockGate.Decision.REJECTED_LOW_SCORE,
                bridge.onRecognitionResult("owner", 0.70, true));
        assertEquals("低分也经门禁计 1 次失败", 1, gate.consecutiveFailures());
        assertEquals(0, driver.stops);
        assertTrue(cb.failed.contains(FaceUnlockGate.Decision.REJECTED_LOW_SCORE));

        clock.advance(FaceUnlockGate.DEFAULT_WINDOW_MS);
        scheduler.fireLatest();
        assertEquals(1, driver.stops);

        // matched=false 以 isAuthFail 语义计入下一次窗口失败。
        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals(2, driver.starts);
        assertEquals(FaceUnlockGate.Decision.REJECTED_AUTH_FAIL,
                bridge.onRecognitionResult("owner", 0.99, false));
        assertEquals(2, gate.consecutiveFailures());
        assertEquals(1, driver.stops);
        assertTrue(cb.failed.contains(FaceUnlockGate.Decision.REJECTED_AUTH_FAIL));
    }

    @Test
    public void backoffWindowRejectsStartWithoutStartingCamera() {
        FakeClock clock = new FakeClock(260_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        RecordingCallback cb = new RecordingCallback();

        // 连续 5 个窗口失败（每窗口 1 次）触发 15s 退避。
        for (int i = 0; i < FaceUnlockGate.DEFAULT_MAX_FAILURES; i++) {
            bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
            assertEquals(FaceUnlockGate.Decision.REJECTED_AUTH_FAIL,
                    bridge.onRecognitionResult("", 0.0, false));
            clock.advance(FaceUnlockGate.DEFAULT_WINDOW_MS);
            scheduler.fireLatest();
        }
        assertEquals(5, driver.starts);
        assertEquals(5, driver.stops);
        assertTrue(gate.isBackoffActive());

        int rejectedBefore = cb.rejected.size();
        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals("退避中不得再次启动相机", 5, driver.starts);
        assertEquals("退避拒绝不得调度超时任务", 5, scheduler.scheduleCount);
        assertTrue("退避拒绝必须带 REJECTED_BACKOFF 原因",
                cb.rejected.size() == rejectedBefore + 1
                        && cb.rejected.contains(AssistantFaceRecognitionBridge.REJECT_BACKOFF));

        // 退避到期后恢复可开启。
        clock.advance(15_000L);
        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals(6, driver.starts);
    }

    @Test
    public void cancelOnPauseOrDestroyAlwaysStopsCamera() throws Exception {
        FakeClock clock = new FakeClock(300_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        RecordingCallback cb = new RecordingCallback();

        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals(1, driver.starts);
        assertEquals(0, driver.stops);

        // 模拟 onPause / onDestroy：调用 cancel() 必须立刻停采并关闭窗口。
        bridge.cancel();
        assertEquals(1, driver.stops);
        assertEquals(1, scheduler.cancelCount);
        assertFalse(bridge.isWindowOpen());
        assertFalse(gate.isWindowOpen());
        assertEquals(FaceUnlockGate.Decision.REJECTED_OUTSIDE_WINDOW,
                bridge.onRecognitionResult("owner", 0.99, true));
        assertEquals(0, cb.unlockedCount);

        // 幂等：重复 cancel 不重复停采。
        bridge.cancel();
        bridge.cancel();
        assertEquals("重复 cancel 不得重复 stop", 1, driver.stops);

        // 超时任务已被取消：即使晚到触发（走 token 守卫）也不会再 stop 或回调 ended。
        scheduler.fireLatest();
        assertEquals(1, driver.stops);
        assertEquals(0, cb.endedCount);

        // 源码守卫（辅助）：锁屏页生命周期必须停采并保留既有锁屏边界。
        String lockSrc = readRepoFile(
                "src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java");
        assertTrue("锁屏仍只走 buildLockUiState", lockSrc.contains("buildLockUiState"));
        assertTrue("锁屏必须保留人脸按钮与两级 PIN 入口",
                lockSrc.contains("btn_face_unlock") && lockSrc.contains("btn_pin_regular")
                        && lockSrc.contains("btn_pin_emergency"));
        assertFalse("锁屏不得调用 buildUnlockedCards", lockSrc.contains("buildUnlockedCards"));
        assertFalse("锁屏不得枚举待办", lockSrc.contains("listTodos("));
        assertFalse("锁屏不得再直接自证窗口流程", lockSrc.contains("openRecognitionWindow"));
        assertTrue("锁屏必须构造识别事件桥", lockSrc.contains("AssistantFaceRecognitionBridge"));
        assertTrue("人脸按钮必须按能力可用/不可用分支处理",
                lockSrc.contains("R.string.assistant_face_unlock_available")
                        && lockSrc.contains("R.string.assistant_face_unlock_unavailable"));
        assertTrue("startWindow 意外异常必须有兜底提示",
                lockSrc.contains("R.string.assistant_face_unlock_error"));
        // R-1：startWindow catch 必须先幂等 cancel 桥，再恢复按钮与提示。
        String clickBody = methodBody(lockSrc, "private void onFaceUnlockClicked()");
        int faceCatchAt = clickBody.indexOf("catch (RuntimeException e)");
        assertTrue("onFaceUnlockClicked 必须保留 startWindow 异常兜底", faceCatchAt >= 0);
        String faceCatchBody = clickBody.substring(faceCatchAt);
        assertTrue("startWindow 异常兜底必须先幂等取消桥",
                faceCatchBody.contains("faceBridge.cancel()"));
        assertTrue("取消桥必须先于恢复按钮与异常提示",
                faceCatchBody.indexOf("faceBridge.cancel()")
                        < faceCatchBody.indexOf("applyFaceUnlockButtonState()")
                        && faceCatchBody.indexOf("faceBridge.cancel()")
                        < faceCatchBody.indexOf("R.string.assistant_face_unlock_error"));
        assertTrue("异常兜底仍必须显示失败提示",
                faceCatchBody.contains("R.string.assistant_face_unlock_error"));

        int resumeIdx = lockSrc.indexOf("protected void onResume()");
        int pauseIdx = lockSrc.indexOf("protected void onPause()");
        int destroyIdx = lockSrc.indexOf("protected void onDestroy()");
        assertTrue(resumeIdx >= 0 && pauseIdx > resumeIdx && destroyIdx > pauseIdx);
        String resumeBody = lockSrc.substring(resumeIdx, pauseIdx);
        String pauseBody = lockSrc.substring(pauseIdx, destroyIdx);
        String destroyBody = lockSrc.substring(destroyIdx);
        assertTrue("onResume 必须重新登记活动识别桥", resumeBody.contains("setActiveBridge(faceBridge)"));
        assertTrue("onPause 必须取消窗口停采", pauseBody.contains("faceBridge.cancel()"));
        assertTrue("onPause 必须清空活动桥登记", pauseBody.contains("clearActiveBridge(faceBridge)"));
        assertTrue("onDestroy 必须取消窗口停采", destroyBody.contains("faceBridge.cancel()"));
        assertTrue("onDestroy 必须清空活动桥登记", destroyBody.contains("clearActiveBridge(faceBridge)"));

        String strings = readRepoFile("app/src/main/res/values/strings.xml");
        assertEquals("可用文案必须与既有 10s 窗口提示一致",
                AssistantUiPresenter.LOCK_FACE_HINT, stringResource(strings, "assistant_face_unlock_available"));
        assertEquals("缺失能力文案必须明确说明缺模型、模板或授权白名单",
                "人脸解锁不可用（缺模型、模板或授权白名单）",
                stringResource(strings, "assistant_face_unlock_unavailable"));
        assertTrue(stringResource(strings, "assistant_face_unlock_window") != null);
    }

    @Test
    public void repeatedStartWhileWindowOpenDoesNotStackCamera() {
        FakeClock clock = new FakeClock(320_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        RecordingCallback cb = new RecordingCallback();

        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals("窗口内重复点击不得叠相机", 1, driver.starts);
        assertEquals("重复点击不得叠超时任务", 1, scheduler.scheduleCount);
        assertTrue(cb.rejected.contains(AssistantFaceRecognitionBridge.REJECT_ALREADY_OPEN));
        assertTrue(bridge.isWindowOpen());
    }

    @Test
    public void nonPositiveDurationFallsBackToDefaultWindow() {
        FakeClock clock = new FakeClock(330_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        RecordingCallback cb = new RecordingCallback();

        bridge.startWindow(0L, cb);
        assertEquals("非正时长必须回落到默认 10s 窗口", FaceUnlockGate.DEFAULT_WINDOW_MS,
                scheduler.lastDelayMs);
        assertEquals(1, driver.starts);
        assertTrue(bridge.isWindowOpen());
    }

    @Test
    public void stalePreviousWindowTimeoutDoesNotAffectNewWindow() {
        FakeClock clock = new FakeClock(340_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        RecordingCallback cb = new RecordingCallback();

        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals(1, driver.starts);
        clock.advance(FaceUnlockGate.DEFAULT_WINDOW_MS);  // 旧窗口按单调时钟到期但超时未执行
        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals("旧窗口收尾停采一次", 1, driver.stops);
        assertEquals("新窗口重新启采", 2, driver.starts);
        assertEquals(2, scheduler.scheduleCount);
        assertTrue(bridge.isWindowOpen());

        // 旧窗口的超时任务晚到：token 已失效，不得停新窗口相机或回调 ended。
        scheduler.taskAt(0).run();
        assertEquals("旧窗口超时任务不得停采新窗口", 1, driver.stops);
        assertEquals(0, cb.endedCount);
        assertTrue(bridge.isWindowOpen());

        // 新窗口自己的超时正常收尾。
        clock.advance(FaceUnlockGate.DEFAULT_WINDOW_MS);
        scheduler.fireLatest();
        assertEquals(2, driver.stops);
        assertEquals(1, cb.endedCount);
        assertFalse(bridge.isWindowOpen());
    }

    @Test
    public void cameraStartRaceWithSynchronousUnlockStillStopsCamera() {
        FakeClock clock = new FakeClock(350_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        RacingCameraDriver driver = new RacingCameraDriver();
        driver.userId = "owner";
        driver.score = 0.95;
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        driver.bridge = bridge;
        RecordingCallback cb = new RecordingCallback();

        // start() 内同步到达原生线程的 UNLOCK_ACCEPTED：解锁先调用 stop()，
        // start 返回后桥必须复核窗口已关闭并补 stop，绝不留运行中的相机。
        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals(1, driver.starts);
        assertEquals(FaceUnlockGate.Decision.UNLOCK_ACCEPTED, driver.triggeredDecision);
        assertEquals(1, cb.unlockedCount);
        assertTrue("start 返回后必须至少 stop 一次", driver.stops >= 1);
        assertFalse("解锁后不得留下运行中的相机", driver.running);
        assertFalse(bridge.isWindowOpen());
        assertFalse(gate.isWindowOpen());

        int stopsAfterStart = driver.stops;
        bridge.cancel();
        assertEquals("窗口已关后 cancel 为幂等空操作", stopsAfterStart, driver.stops);
    }

    @Test
    public void cancelDuringCameraStartStillStopsCamera() {
        FakeClock clock = new FakeClock(360_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        RacingCameraDriver driver = new RacingCameraDriver();
        driver.cancelDuringStart = true;
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        driver.bridge = bridge;
        RecordingCallback cb = new RecordingCallback();

        // start() 期间（如 onPause）发生 cancel()：start 返回后必须补 stop，最终停采。
        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals(1, driver.starts);
        assertEquals(0, cb.unlockedCount);
        assertTrue("start 期间取消后必须至少 stop 一次", driver.stops >= 1);
        assertFalse("取消后不得留下运行中的相机", driver.running);
        assertFalse(bridge.isWindowOpen());
        assertFalse(gate.isWindowOpen());
    }

    @Test
    public void cameraStartFailureRejectsAndClosesWindow() {
        FakeClock clock = new FakeClock(370_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        ThrowingCameraDriver driver = new ThrowingCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        RecordingCallback cb = new RecordingCallback();

        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        assertEquals(1, driver.starts);
        assertEquals("start 抛异常后保守停采", 1, driver.stops);
        assertFalse(bridge.isWindowOpen());
        assertFalse(gate.isWindowOpen());
        assertEquals(1, scheduler.cancelCount);
        assertTrue(cb.rejected.contains(AssistantFaceRecognitionBridge.REJECT_CAMERA_FAILED));
        assertEquals(0, cb.unlockedCount);

        // 异常后窗口已关：迟到事件被拒绝，不触发解锁。
        assertEquals(FaceUnlockGate.Decision.REJECTED_OUTSIDE_WINDOW,
                bridge.onRecognitionResult("owner", 0.99, true));
        assertEquals(0, cb.unlockedCount);
    }

    @Test
    public void dispatchNativeResultRoutesVerifiedAndAuthFailTextSafely() {
        FakeClock clock = new FakeClock(400_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        RecordingCallback cb = new RecordingCallback();

        // 无活动桥时安全忽略，不抛异常。
        AssistantFaceRecognitionBridge.clearActiveBridge(bridge);
        bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
        AssistantFaceRecognitionBridge.dispatchNativeResult("VERIFIED owner 95%");
        assertEquals("无活动桥登记时不得解锁", 0, cb.unlockedCount);

        AssistantFaceRecognitionBridge.setActiveBridge(bridge);
        try {
            // 非终态结果忽略。
            AssistantFaceRecognitionBridge.dispatchNativeResult("NO_FACE");
            AssistantFaceRecognitionBridge.dispatchNativeResult("RECOGNIZING");
            AssistantFaceRecognitionBridge.dispatchNativeResult("FACES 2 T1=owner(91%) T2=Unknown");
            assertEquals(0, cb.unlockedCount);
            assertEquals(0, gate.consecutiveFailures());
            assertTrue(bridge.isWindowOpen());

            // 畸形/缺失 personId/缺分数/非法分数一律忽略：不计窗口失败、不抛异常。
            AssistantFaceRecognitionBridge.dispatchNativeResult(null);
            AssistantFaceRecognitionBridge.dispatchNativeResult("");
            AssistantFaceRecognitionBridge.dispatchNativeResult("VERIFIED");
            AssistantFaceRecognitionBridge.dispatchNativeResult("VERIFIED owner");
            AssistantFaceRecognitionBridge.dispatchNativeResult("VERIFIED owner abc%");
            AssistantFaceRecognitionBridge.dispatchNativeResult("VERIFIED owner %");
            AssistantFaceRecognitionBridge.dispatchNativeResult("{not json");
            assertEquals(0, cb.unlockedCount);
            assertEquals("缺/非法分数不得按 0 分计入窗口失败", 0, gate.consecutiveFailures());
            assertEquals(0, driver.stops);

            // VERIFIED <personId> <pct>% 转为 0..1 分数并解锁。
            AssistantFaceRecognitionBridge.dispatchNativeResult("VERIFIED owner 92%");
            assertEquals(1, cb.unlockedCount);
            assertEquals("owner", cb.unlockedUser);
            assertEquals(0.92, cb.unlockedScore, 1e-9);
            assertEquals(1, driver.stops);
        } finally {
            AssistantFaceRecognitionBridge.clearActiveBridge(bridge);
        }
    }

    @Test
    public void dispatchNativeResultCountsAuthFailWithoutStoppingCamera() {
        FakeClock clock = new FakeClock(430_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        FakeScheduler scheduler = new FakeScheduler();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, scheduler);
        RecordingCallback cb = new RecordingCallback();
        AssistantFaceRecognitionBridge.setActiveBridge(bridge);
        try {
            bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
            AssistantFaceRecognitionBridge.dispatchNativeResult("AUTH_FAIL Unknown");
            assertEquals("AUTH_FAIL 计入一次窗口失败", 1, gate.consecutiveFailures());
            assertEquals(0, driver.stops);
            assertEquals(0, cb.unlockedCount);
        } finally {
            AssistantFaceRecognitionBridge.clearActiveBridge(bridge);
        }
    }

    @Test
    public void dispatchNativeResultJsonUsesHitScoreNotFaceDetectorScore() {
        // ① 真实 FaceInferOutcomeJson 布局：face.score（检测置信度）出现在 hits 之前。
        //    检测分 0.99 但 hit 相似度 0.60 → 必须 REJECTED_LOW_SCORE，绝不解锁。
        FakeClock clock1 = new FakeClock(440_000L);
        FaceUnlockGate gate1 = newGate(clock1, "owner");
        FakeCameraDriver driver1 = new FakeCameraDriver();
        AssistantFaceRecognitionBridge bridge1 =
                newBridge(clock1, gate1, new FakeAvailability(true, true), driver1, new FakeScheduler());
        RecordingCallback cb1 = new RecordingCallback();
        AssistantFaceRecognitionBridge.setActiveBridge(bridge1);
        try {
            bridge1.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb1);
            AssistantFaceRecognitionBridge.dispatchNativeResult(
                    "{\"ok\":true,\"face\":{\"hasFace\":true,\"bbox\":{\"x\":1,\"y\":2,\"w\":3,\"h\":4},"
                            + "\"score\":0.99,\"hasKeypoints5\":true},"
                            + "\"TopK\":{\"k\":1,\"hits\":[{\"rank\":1,\"id\":\"owner\",\"index\":0,"
                            + "\"score\":0.60,\"personId\":\"owner\"}]},\"decision\":{\"threshold\":0.5}}");
            assertEquals("检测分 0.99 不得当相似度解锁", 0, cb1.unlockedCount);
            assertEquals(1, gate1.consecutiveFailures());
            assertTrue("hit 相似度 0.60 必须经门禁判为 REJECTED_LOW_SCORE",
                    cb1.failed.contains(FaceUnlockGate.Decision.REJECTED_LOW_SCORE));
            assertEquals(0, driver1.stops);
            assertTrue(bridge1.isWindowOpen());
        } finally {
            AssistantFaceRecognitionBridge.clearActiveBridge(bridge1);
        }

        // ② 检测分 0.10 + hit 相似度 0.95 且白名单命中 → 解锁且分数取 hit.score。
        FakeClock clock2 = new FakeClock(441_000L);
        FaceUnlockGate gate2 = newGate(clock2, "owner");
        FakeCameraDriver driver2 = new FakeCameraDriver();
        AssistantFaceRecognitionBridge bridge2 =
                newBridge(clock2, gate2, new FakeAvailability(true, true), driver2, new FakeScheduler());
        RecordingCallback cb2 = new RecordingCallback();
        AssistantFaceRecognitionBridge.setActiveBridge(bridge2);
        try {
            bridge2.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb2);
            AssistantFaceRecognitionBridge.dispatchNativeResult(
                    "{\"face\":{\"hasFace\":true,\"score\":0.10},"
                            + "\"TopK\":{\"k\":1,\"hits\":[{\"rank\":1,\"id\":\"owner\",\"index\":0,"
                            + "\"score\":0.95,\"personId\":\"owner\"}]}}");
            assertEquals(1, cb2.unlockedCount);
            assertEquals("owner", cb2.unlockedUser);
            assertEquals(0.95, cb2.unlockedScore, 1e-9);
            assertEquals(1, driver2.stops);
        } finally {
            AssistantFaceRecognitionBridge.clearActiveBridge(bridge2);
        }

        // ③ 无 face 段的旧夹具仍正确。
        FakeClock clock3 = new FakeClock(442_000L);
        FaceUnlockGate gate3 = newGate(clock3, "owner");
        FakeCameraDriver driver3 = new FakeCameraDriver();
        AssistantFaceRecognitionBridge bridge3 =
                newBridge(clock3, gate3, new FakeAvailability(true, true), driver3, new FakeScheduler());
        RecordingCallback cb3 = new RecordingCallback();
        AssistantFaceRecognitionBridge.setActiveBridge(bridge3);
        try {
            bridge3.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb3);
            AssistantFaceRecognitionBridge.dispatchNativeResult(
                    "{\"TopK\":{\"k\":1,\"hits\":[{\"rank\":1,\"id\":\"owner\",\"index\":0,"
                            + "\"score\":0.93,\"personId\":\"owner\"}]}}");
            assertEquals(1, cb3.unlockedCount);
            assertEquals(0.93, cb3.unlockedScore, 1e-9);
        } finally {
            AssistantFaceRecognitionBridge.clearActiveBridge(bridge3);
        }
    }

    @Test
    public void dispatchNativeResultIgnoresJsonWithoutHitPersonIdOrHitScore() {
        FakeClock clock = new FakeClock(450_000L);
        FaceUnlockGate gate = newGate(clock, "owner");
        FakeCameraDriver driver = new FakeCameraDriver();
        AssistantFaceRecognitionBridge bridge =
                newBridge(clock, gate, new FakeAvailability(true, true), driver, new FakeScheduler());
        RecordingCallback cb = new RecordingCallback();
        AssistantFaceRecognitionBridge.setActiveBridge(bridge);
        try {
            bridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, cb);
            // 空命中列表：忽略。
            AssistantFaceRecognitionBridge.dispatchNativeResult(
                    "{\"face\":{\"score\":0.99},\"TopK\":{\"k\":0,\"hits\":[]}}");
            // hit 缺 personId：忽略（不得拿 face.score 当相似度）。
            AssistantFaceRecognitionBridge.dispatchNativeResult(
                    "{\"face\":{\"score\":0.99},\"TopK\":{\"k\":1,\"hits\":[{\"rank\":1,"
                            + "\"id\":\"owner\",\"index\":0,\"score\":0.99}]}}");
            // hit 缺 score：忽略（只用 hits 内分数，绝不回退到 face.score 或 similarity 等臆造字段）。
            AssistantFaceRecognitionBridge.dispatchNativeResult(
                    "{\"face\":{\"score\":0.99},\"TopK\":{\"k\":1,\"hits\":[{\"rank\":1,"
                            + "\"personId\":\"owner\"}]}}");
            // 顶层只有 score 与 personId（非真实契约）：忽略。
            AssistantFaceRecognitionBridge.dispatchNativeResult("{\"score\":0.99,\"personId\":\"owner\"}");
            assertEquals(0, cb.unlockedCount);
            assertEquals("缺字段 JSON 不得计入失败", 0, gate.consecutiveFailures());
            assertEquals(0, driver.stops);
            assertTrue(bridge.isWindowOpen());
        } finally {
            AssistantFaceRecognitionBridge.clearActiveBridge(bridge);
        }
    }

    @Test
    public void gateExposesAuthorizedUsersAsReadOnlyCopy() {
        FakeClock clock = new FakeClock(500_000L);
        FaceUnlockGate empty = new FaceUnlockGate(clock, null, THRESHOLD);
        assertFalse(empty.hasAuthorizedUsers());
        assertTrue(empty.authorizedUserIds().isEmpty());

        FaceUnlockGate gate = newGate(clock, "owner", "alice");
        assertTrue(gate.hasAuthorizedUsers());
        assertEquals(new HashSet<>(Arrays.asList("owner", "alice")), gate.authorizedUserIds());
        Set<String> copy = gate.authorizedUserIds();
        copy.add("intruder");
        assertFalse("返回的必须是只读副本，不得反向污染门禁白名单",
                gate.authorizedUserIds().contains("intruder"));
        assertTrue(gate.openRecognitionWindow());
        assertEquals(FaceUnlockGate.Decision.REJECTED_NOT_AUTHORIZED,
                gate.onRecognitionEvent("intruder", 0.99, false));
    }

    @Test
    public void authorizedUserIdsPersistRoundTripInAssistantLocalStore() throws Exception {
        File dir = tmp.newFolder("store-roundtrip");
        File file = new File(dir, "assistant_store.txt");
        AssistantLocalStore store = new AssistantLocalStore(file);
        store.load();
        assertTrue("缺文件加载后白名单为空", store.getAuthorizedUserIds().isEmpty());

        AssistantTodoItem draft = new AssistantTodoItem();
        draft.todoId = "todo-1";
        draft.title = "待办";
        draft.lastWriter = "laptop";
        store.upsertLocal(draft, "laptop");
        store.setAuthorizedUserIds(Arrays.asList("  owner  ", "", "owner", null, "alice", "bob\twith\ttab"));
        store.save();

        String text = readFile(file);
        String[] lines = text.split("\n", -1);
        assertEquals(AssistantLocalStore.FILE_HEADER, lines[0]);
        assertTrue("既有 TODO 行仍为 9 字段", lines[1].startsWith("TODO\t")
                && lines[1].split("\t", -1).length == 9);
        assertTrue("POLICY 行需转义防注入", lines[2].startsWith("POLICY\t")
                && lines[2].split("\t", -1).length == 2);

        AssistantLocalStore reloaded = new AssistantLocalStore(file);
        reloaded.load();
        assertEquals(Arrays.asList("owner", "alice", "bob\twith\ttab"), reloaded.getAuthorizedUserIds());
        assertEquals(1, reloaded.listTodos(false).size());

        // 返回只读副本：外部修改不影响存储。
        List<String> copy = reloaded.getAuthorizedUserIds();
        copy.clear();
        assertFalse(reloaded.getAuthorizedUserIds().isEmpty());

        // 清空后不再写 POLICY 行，仍是可读的既有格式。
        reloaded.setAuthorizedUserIds(null);
        reloaded.save();
        assertFalse(readFile(file).contains("POLICY\t"));
        AssistantLocalStore cleared = new AssistantLocalStore(file);
        cleared.load();
        assertTrue(cleared.getAuthorizedUserIds().isEmpty());
        assertEquals(1, cleared.listTodos(false).size());
    }

    @Test
    public void setAuthorizedUserIdsRejectsOversizeAndKeepsPreviousValue() throws Exception {
        File dir = tmp.newFolder("store-limits");
        AssistantLocalStore store = new AssistantLocalStore(new File(dir, "assistant_store.txt"));
        store.load();
        store.setAuthorizedUserIds(Arrays.asList("owner"));

        List<String> tooMany = new ArrayList<>();
        for (int i = 0; i < AssistantLocalStore.MAX_AUTHORIZED_USER_IDS + 1; i++) {
            tooMany.add("user-" + i);
        }
        try {
            store.setAuthorizedUserIds(tooMany);
            fail("超过条目上限必须 fail-closed 拒绝");
        } catch (IllegalArgumentException expected) {
            // expected
        }
        assertEquals(Arrays.asList("owner"), store.getAuthorizedUserIds());

        StringBuilder longId = new StringBuilder();
        for (int i = 0; i < AssistantLocalStore.MAX_AUTHORIZED_USER_ID_LENGTH + 1; i++) {
            longId.append('a');
        }
        try {
            store.setAuthorizedUserIds(Arrays.asList(longId.toString()));
            fail("超长 userId 必须 fail-closed 拒绝");
        } catch (IllegalArgumentException expected) {
            // expected
        }
        assertEquals(Arrays.asList("owner"), store.getAuthorizedUserIds());
    }

    @Test
    public void legacyStoreWithoutPolicyLoadsWithEmptyWhitelist() throws Exception {
        File dir = tmp.newFolder("store-legacy");
        File file = new File(dir, "assistant_store.txt");
        // 旧格式：仅有 TODO 行，无 POLICY 行。
        Files.write(file.toPath(), ("VF_ASSISTANT_STORE_V1\n"
                + "TODO\ttodo-1\t1\tlaptop\t0\t0\t0\t"
                + "e5be85e58a9e\t\n").getBytes(StandardCharsets.UTF_8));
        AssistantLocalStore store = new AssistantLocalStore(file);
        store.load();
        assertEquals(1, store.listTodos(false).size());
        assertTrue("旧文件缺 POLICY 行时白名单必须为空（fail-closed）",
                store.getAuthorizedUserIds().isEmpty());
    }

    @Test
    public void policyLineTrimsAndDeduplicatesUserIds() throws Exception {
        File dir = tmp.newFolder("store-policy-trim");
        File file = new File(dir, "assistant_store.txt");
        Files.write(file.toPath(), ("VF_ASSISTANT_STORE_V1\nPOLICY\t"
                + hex("  alice  ") + "," + hex("alice") + "," + hex("bob") + "\n")
                .getBytes(StandardCharsets.UTF_8));
        AssistantLocalStore store = new AssistantLocalStore(file);
        store.load();
        assertEquals(Arrays.asList("alice", "bob"), store.getAuthorizedUserIds());
    }

    @Test
    public void corruptPolicyLineRejectedFailClosed() throws Exception {
        assertCorruptPolicyRejected("VF_ASSISTANT_STORE_V1\nPOLICY\tzz\n");
        assertCorruptPolicyRejected("VF_ASSISTANT_STORE_V1\nPOLICY\tabc\n");
        assertCorruptPolicyRejected("VF_ASSISTANT_STORE_V1\nPOLICY\n");
        assertCorruptPolicyRejected("VF_ASSISTANT_STORE_V1\nPOLICY\t\n");
        assertCorruptPolicyRejected("VF_ASSISTANT_STORE_V1\nPOLICY\t6f776e6572,,\n");
        assertCorruptPolicyRejected("VF_ASSISTANT_STORE_V1\nPOLICY\t6f776e6572\tdeadbeef\n");
        // 空白 userId（hex 编码的空格）拒绝。
        assertCorruptPolicyRejected("VF_ASSISTANT_STORE_V1\nPOLICY\t" + hex("   ") + "\n");
        // 重复 POLICY 行拒绝。
        assertCorruptPolicyRejected("VF_ASSISTANT_STORE_V1\nPOLICY\t" + hex("owner") + "\n"
                + "POLICY\t" + hex("alice") + "\n");
        // 超长 userId 拒绝。
        StringBuilder longId = new StringBuilder();
        for (int i = 0; i < AssistantLocalStore.MAX_AUTHORIZED_USER_ID_LENGTH + 1; i++) {
            longId.append('a');
        }
        assertCorruptPolicyRejected("VF_ASSISTANT_STORE_V1\nPOLICY\t" + hex(longId.toString()) + "\n");
        // 条目过多拒绝。
        StringBuilder tooMany = new StringBuilder();
        for (int i = 0; i < AssistantLocalStore.MAX_AUTHORIZED_USER_IDS + 1; i++) {
            if (i > 0) {
                tooMany.append(',');
            }
            tooMany.append(hex("user-" + i));
        }
        assertCorruptPolicyRejected("VF_ASSISTANT_STORE_V1\nPOLICY\t" + tooMany + "\n");
    }

    private void assertCorruptPolicyRejected(String content) throws Exception {
        File dir = tmp.newFolder();
        File file = new File(dir, "assistant_store.txt");
        Files.write(file.toPath(), content.getBytes(StandardCharsets.UTF_8));
        AssistantLocalStore store = new AssistantLocalStore(file);
        try {
            store.load();
            fail("损坏 POLICY 行必须抛 IOException 且不得静默当空库: " + content);
        } catch (IOException expected) {
            // 预期：fail-closed 抛 IOException。
        }
    }

    private static String hex(String s) {
        byte[] bytes = s.getBytes(StandardCharsets.UTF_8);
        StringBuilder sb = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) {
            sb.append(String.format(Locale.ROOT, "%02x", b & 0xFF));
        }
        return sb.toString();
    }

    private static String readFile(File file) throws IOException {
        return new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8);
    }

    private static String stringResource(String xml, String name) {
        Matcher m = Pattern.compile("<string name=\"" + Pattern.quote(name) + "\">([^<]*)</string>")
                .matcher(xml);
        return m.find() ? m.group(1) : null;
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
                    return src.substring(open, i + 1);
                }
            }
        }
        return "";
    }

    private static String readRepoFile(String relativePath) throws IOException {
        Path dir = Paths.get(System.getProperty("user.dir")).toAbsolutePath();
        while (dir != null && !Files.isRegularFile(
                dir.resolve("src/java/com/example/rk3288_opencv/assistant/AssistantModuleConfig.java"))) {
            dir = dir.getParent();
        }
        if (dir == null) {
            throw new IllegalStateException("未找到仓库根目录");
        }
        return new String(Files.readAllBytes(dir.resolve(relativePath)), StandardCharsets.UTF_8);
    }
}
