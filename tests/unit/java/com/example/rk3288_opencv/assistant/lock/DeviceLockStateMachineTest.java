package com.example.rk3288_opencv.assistant.lock;

import static org.junit.Assert.assertEquals;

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

    private static DeviceLockStateMachine newMachine(FakeClock clock, FakeCamera camera) {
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
}
