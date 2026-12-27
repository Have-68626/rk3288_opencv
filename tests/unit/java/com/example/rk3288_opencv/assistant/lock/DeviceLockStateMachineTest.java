package com.example.rk3288_opencv.assistant.lock;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import org.junit.Test;

import java.util.Collections;

/** A4-1：D11 设备锁状态机（解锁即停采、超时前 15 秒复核、投屏白名单暂停计时、远程强制锁定）。 */
public class DeviceLockStateMachineTest {

    private static final long FIVE_MINUTES_MS = 5L * 60_000L;
    private static final long PRE_TIMEOUT_MS = 15_000L;
    private static final String SPACEDESK = "ph.spacedesk.beta";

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

    static final class FakeCamera implements DeviceLockStateMachine.CameraWakeCallback {
        int stopCalls;
        int presenceChecks;
        boolean ownerPresent = true;

        @Override
        public void onStopCamera() {
            stopCalls++;
        }

        @Override
        public boolean onPresenceCheck() {
            presenceChecks++;
            return ownerPresent;
        }
    }

    /** W4-2：异步在座复核桩（PENDING 协议，不阻塞 tick）。 */
    static final class AsyncFakeCamera implements DeviceLockStateMachine.CameraWakeCallback {
        int stopCalls;
        int presenceChecks;
        int cancelledCalls;
        DeviceLockStateMachine.PresenceOutcome nextOutcome =
                DeviceLockStateMachine.PresenceOutcome.PENDING;

        @Override
        public void onStopCamera() {
            stopCalls++;
        }

        @Override
        public boolean onPresenceCheck() {
            presenceChecks++;
            return nextOutcome == DeviceLockStateMachine.PresenceOutcome.PRESENT;
        }

        @Override
        public DeviceLockStateMachine.PresenceOutcome onPresenceCheckRequested() {
            presenceChecks++;
            return nextOutcome;
        }

        @Override
        public void onPresenceCheckCancelled() {
            cancelledCalls++;
        }
    }

    private static DeviceLockStateMachine newMachine(FakeClock clock,
                                                     DeviceLockStateMachine.CameraWakeCallback camera) {
        return new DeviceLockStateMachine(
                clock, camera, Collections.singleton(SPACEDESK), FIVE_MINUTES_MS, PRE_TIMEOUT_MS);
    }

    @Test
    public void unlockStopsCameraAndPreTimeout15sCheckRenewsWhenOwnerPresent() {
        FakeClock clock = new FakeClock(1_000_000L);
        FakeCamera camera = new FakeCamera();
        DeviceLockStateMachine sm = newMachine(clock, camera);
        assertEquals(DeviceLockState.LOCKED, sm.getState());

        sm.unlockToAssistant();
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());
        assertEquals("解锁即通知停采", 1, camera.stopCalls);

        // 距超时前 15 秒前 1ms 不得唤醒相机。
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS - 1L);
        sm.tick();
        assertEquals(0, camera.presenceChecks);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());

        // 达到超时前 15 秒窗口：唤醒相机复核一次，机主在座则重置计时并立即停采。
        clock.advance(1L);
        sm.tick();
        assertEquals(1, camera.presenceChecks);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());
        assertEquals("复核命中后立即停采", 2, camera.stopCalls);

        // 续期后 60 秒内不再重复唤醒。
        clock.advance(60_000L);
        sm.tick();
        assertEquals(1, camera.presenceChecks);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());

        // 距续期后超时前 15 秒再次复核。
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS - 60_000L);
        sm.tick();
        assertEquals(2, camera.presenceChecks);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());

        // 机主不在座：立即回锁（即使尚未满 5 分钟超时）。
        camera.ownerPresent = false;
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS);
        sm.tick();
        assertEquals(3, camera.presenceChecks);
        assertEquals(DeviceLockState.LOCKED, sm.getState());
    }

    @Test
    public void spacedeskForegroundPausesAutoLockTimer() {
        FakeClock clock = new FakeClock(2_000_000L);
        FakeCamera camera = new FakeCamera();
        DeviceLockStateMachine sm = newMachine(clock, camera);
        sm.unlockToAssistant();
        clock.advance(30_000L);

        sm.switchToBackground(SPACEDESK);
        assertEquals(DeviceLockState.UNLOCKED_MIRROR_WHITELIST, sm.getState());

        // 白名单投屏前台 10 分钟（远超 5 分钟）：暂停计时且不唤醒相机、不回锁。
        clock.advance(10L * 60_000L);
        sm.tick();
        assertEquals(DeviceLockState.UNLOCKED_MIRROR_WHITELIST, sm.getState());
        assertEquals(0, camera.presenceChecks);
        assertEquals(1, camera.stopCalls);

        // 切离白名单后恢复计时：重新起算 5 分钟无操作窗口。
        sm.onForegroundPackageChanged("com.android.launcher3");
        assertEquals(DeviceLockState.UNLOCKED_BACKGROUND, sm.getState());
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS - 1L);
        sm.tick();
        assertEquals(0, camera.presenceChecks);
        clock.advance(1L);
        sm.tick();
        assertEquals("切离白名单后恢复自动回锁计时", 1, camera.presenceChecks);
        assertEquals(DeviceLockState.UNLOCKED_BACKGROUND, sm.getState());
    }

    @Test
    public void remoteLockCommandForcesLockedImmediately() {
        FakeClock clock = new FakeClock(3_000_000L);
        FakeCamera camera = new FakeCamera();
        DeviceLockStateMachine sm = newMachine(clock, camera);
        sm.unlockToAssistant();
        sm.onRemoteLockCommand();
        assertEquals(DeviceLockState.LOCKED, sm.getState());

        sm.unlockToAssistant();
        sm.switchToBackground(SPACEDESK);
        assertEquals(DeviceLockState.UNLOCKED_MIRROR_WHITELIST, sm.getState());
        sm.onRemoteLockCommand();
        assertEquals("投屏白名单态同样必须服从远程锁屏", DeviceLockState.LOCKED, sm.getState());

        // 锁定后 tick 不再唤醒相机。
        int checksBefore = camera.presenceChecks;
        clock.advance(10L * 60_000L);
        sm.tick();
        assertEquals(checksBefore, camera.presenceChecks);
    }

    // ---------------------------------------------------------------------
    // W4-2：异步在座复核协议（PENDING / deliverPresenceResult / cancel）
    // ---------------------------------------------------------------------

    @Test
    public void pendingPresenceCheckDoesNotBlockOrLockAndAuthorizedResultRenews() {
        FakeClock clock = new FakeClock(4_000_000L);
        AsyncFakeCamera camera = new AsyncFakeCamera();
        camera.nextOutcome = DeviceLockStateMachine.PresenceOutcome.PENDING;
        DeviceLockStateMachine sm = newMachine(clock, camera);
        sm.unlockToAssistant();

        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS - 1L);
        sm.tick();
        assertEquals("距超时前 15s 之前不得触发复核", 0, camera.presenceChecks);

        clock.advance(1L);
        sm.tick();
        assertEquals("到 15s 检查点必须发起一次异步复核", 1, camera.presenceChecks);
        assertEquals("PENDING 不得立刻锁定", DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());

        // pending 期间继续 tick（尚未到 deadline）：不得重复触发也不得提前锁。
        clock.advance(5_000L);
        sm.tick();
        assertEquals(1, camera.presenceChecks);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());

        // 授权结果到达：续期 + 立即停采。
        int stopsBefore = camera.stopCalls;
        assertTrue("pending 期间授权结果必须被接受", sm.deliverPresenceResult(true));
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());
        assertEquals("授权后必须立即停采", stopsBefore + 1, camera.stopCalls);

        // 原 5 分钟时间点不得锁屏（已续期）。
        clock.advance(10_000L);
        sm.tick();
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());
        assertEquals(1, camera.presenceChecks);

        // 续期后新的空闲窗口：4m45s 前 1ms 不触发，到点再次复核。
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS - 1L - 10_000L);
        sm.tick();
        assertEquals(1, camera.presenceChecks);
        clock.advance(1L);
        sm.tick();
        assertEquals(2, camera.presenceChecks);
    }

    @Test
    public void unauthorizedPresenceResultLocksOnlyAtDeadline() {
        FakeClock clock = new FakeClock(1_000_000L);
        AsyncFakeCamera camera = new AsyncFakeCamera();
        camera.nextOutcome = DeviceLockStateMachine.PresenceOutcome.PENDING;
        DeviceLockStateMachine sm = newMachine(clock, camera);
        sm.unlockToAssistant();
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS);
        sm.tick();
        assertEquals(1, camera.presenceChecks);

        assertTrue(sm.deliverPresenceResult(false));
        assertEquals("未授权不得立刻锁屏（等 5 分钟 deadline）",
                DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());

        // 同一空闲窗口内不得重复触发复核。
        clock.advance(10_000L);
        sm.tick();
        assertEquals(1, camera.presenceChecks);
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());

        // 到点必须锁屏；此后晚到授权结果一律忽略。
        clock.advance(5_000L);
        sm.tick();
        assertEquals(DeviceLockState.LOCKED, sm.getState());
        assertFalse("已锁定后晚到授权结果必须被忽略", sm.deliverPresenceResult(true));
        assertEquals(DeviceLockState.LOCKED, sm.getState());
    }

    @Test
    public void pendingPresenceCheckAtDeadlineCancelsAndLocks() {
        FakeClock clock = new FakeClock(2_000_000L);
        AsyncFakeCamera camera = new AsyncFakeCamera();
        camera.nextOutcome = DeviceLockStateMachine.PresenceOutcome.PENDING;
        DeviceLockStateMachine sm = newMachine(clock, camera);
        sm.unlockToAssistant();
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS);
        sm.tick();
        assertEquals(1, camera.presenceChecks);

        clock.advance(PRE_TIMEOUT_MS);
        sm.tick();
        assertEquals("pending 到点必须锁屏", DeviceLockState.LOCKED, sm.getState());
        assertEquals("到点取消 pending 必须通知停采", 1, camera.cancelledCalls);
        assertFalse("取消后晚到结果不得续期/解锁", sm.deliverPresenceResult(true));
        assertEquals(DeviceLockState.LOCKED, sm.getState());
    }

    @Test
    public void userActivityRemoteLockAndUnlockCancelPendingAndIgnoreLateResult() {
        // 用户活动取消 pending 并重置计时。
        FakeClock clock = new FakeClock(3_000_000L);
        AsyncFakeCamera camera = new AsyncFakeCamera();
        camera.nextOutcome = DeviceLockStateMachine.PresenceOutcome.PENDING;
        DeviceLockStateMachine sm = newMachine(clock, camera);
        sm.unlockToAssistant();
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS);
        sm.tick();
        sm.onUserActivity();
        assertEquals("用户活动必须取消 pending 并通知停采", 1, camera.cancelledCalls);
        assertFalse(sm.deliverPresenceResult(true));
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS - 1L);
        sm.tick();
        assertEquals(1, camera.presenceChecks);
        clock.advance(1L);
        sm.tick();
        assertEquals(2, camera.presenceChecks);

        // 远程锁屏取消 pending 并锁定。
        sm.onRemoteLockCommand();
        assertEquals(DeviceLockState.LOCKED, sm.getState());
        assertEquals(2, camera.cancelledCalls);
        assertFalse(sm.deliverPresenceResult(true));
        assertEquals(DeviceLockState.LOCKED, sm.getState());

        // 解锁路径同样取消 pending。
        sm.unlockToAssistant();
        camera.nextOutcome = DeviceLockStateMachine.PresenceOutcome.PENDING;
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS);
        sm.tick();
        assertEquals(3, camera.presenceChecks);
        sm.unlockToAssistant();
        assertEquals(3, camera.cancelledCalls);
        assertFalse(sm.deliverPresenceResult(true));
        assertEquals(DeviceLockState.UNLOCKED_ASSISTANT, sm.getState());

        // 投屏白名单切换同样取消 pending。
        clock.advance(FIVE_MINUTES_MS - PRE_TIMEOUT_MS);
        sm.tick();
        assertEquals(4, camera.presenceChecks);
        sm.switchToBackground(SPACEDESK);
        assertEquals(DeviceLockState.UNLOCKED_MIRROR_WHITELIST, sm.getState());
        assertEquals(4, camera.cancelledCalls);
        assertFalse(sm.deliverPresenceResult(true));
        assertEquals(DeviceLockState.UNLOCKED_MIRROR_WHITELIST, sm.getState());
    }
}
