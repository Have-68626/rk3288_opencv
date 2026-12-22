package com.example.rk3288_opencv.assistant.lock;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import org.junit.Test;

import java.util.Arrays;
import java.util.HashSet;
import java.util.Set;

/** A4-1：2A 人脸解锁识别窗口（授权白名单 + 独立安全阈值 + 每窗口最多计 1 次失败）。 */
public class FaceUnlockGateTest {

    private static final double STRICT_THRESHOLD = 0.85;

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

    private static FaceUnlockGate newGate(FakeClock clock) {
        Set<String> authorized = new HashSet<>(Arrays.asList("owner"));
        return new FaceUnlockGate(clock, authorized, STRICT_THRESHOLD);
    }

    @Test
    public void nonWhitelistedEnrolledUserCannotUnlock() {
        FakeClock clock = new FakeClock(100_000L);
        FaceUnlockGate gate = newGate(clock);
        assertTrue(gate.openRecognitionWindow());
        FaceUnlockGate.Decision decision = gate.onRecognitionEvent("visitor", 0.99, false);
        assertFalse("非授权白名单的已注册人脸不得解锁",
                decision == FaceUnlockGate.Decision.UNLOCK_ACCEPTED);
        assertEquals(FaceUnlockGate.Decision.REJECTED_NOT_AUTHORIZED, decision);

        // 窗口过期后事件不再被接受。
        clock.advance(FaceUnlockGate.DEFAULT_WINDOW_MS);
        assertEquals(FaceUnlockGate.Decision.REJECTED_OUTSIDE_WINDOW,
                gate.onRecognitionEvent("owner", 0.99, false));
    }

    @Test
    public void eightRapidAuthFailCallbacksInOneWindowCountAsSingleFailure() {
        FakeClock clock = new FakeClock(200_000L);
        FaceUnlockGate gate = newGate(clock);
        assertTrue(gate.openRecognitionWindow());
        FaceUnlockGate.Decision first = gate.onRecognitionEvent("Unknown", 0.0, true);
        assertEquals(FaceUnlockGate.Decision.REJECTED_AUTH_FAIL, first);
        for (int i = 0; i < 7; i++) {
            clock.advance(400L);  // 8 次回调总耗时 2.8s，仍在单次 10s 窗口内
            FaceUnlockGate.Decision again = gate.onRecognitionEvent("Unknown", 0.0, true);
            assertEquals(FaceUnlockGate.Decision.FAILURE_ALREADY_COUNTED, again);
        }
        assertEquals("单次 10 秒窗口内最多只计 1 次失败", 1, gate.consecutiveFailures());
        assertFalse("单次窗口不得触发退避", gate.isBackoffActive());
    }

    @Test
    public void strictThresholdRejectsLowScoreMatch() {
        FakeClock clock = new FakeClock(300_000L);
        FaceUnlockGate gate = newGate(clock);
        assertTrue(gate.openRecognitionWindow());
        // 0.70 高于常规识别阈值但低于锁屏独立更严格阈值。
        FaceUnlockGate.Decision low = gate.onRecognitionEvent("owner", 0.70, false);
        assertEquals(FaceUnlockGate.Decision.REJECTED_LOW_SCORE, low);
        assertEquals(1, gate.consecutiveFailures());

        // 恰好达到严格阈值才允许解锁，并重置失败计数。
        FakeClock clock2 = new FakeClock(400_000L);
        FaceUnlockGate gate2 = newGate(clock2);
        assertTrue(gate2.openRecognitionWindow());
        FaceUnlockGate.Decision ok = gate2.onRecognitionEvent("owner", STRICT_THRESHOLD, false);
        assertEquals(FaceUnlockGate.Decision.UNLOCK_ACCEPTED, ok);
        assertEquals(0, gate2.consecutiveFailures());
        assertFalse(gate2.isWindowOpen());
    }

    @Test
    public void rejectedNotAuthorizedIncrementsFailureAndTriggersBackoff() {
        FakeClock clock = new FakeClock(600_000L);
        FaceUnlockGate gate = newGate(clock);
        for (int i = 0; i < 4; i++) {
            assertTrue(gate.openRecognitionWindow());
            assertEquals(FaceUnlockGate.Decision.REJECTED_NOT_AUTHORIZED,
                    gate.onRecognitionEvent("visitor", 0.99, false));
            assertEquals("白名单外已识别人脸每窗口计 1 次失败", i + 1, gate.consecutiveFailures());
            // 同一窗口内重复事件不再重复计数。
            assertEquals(FaceUnlockGate.Decision.FAILURE_ALREADY_COUNTED,
                    gate.onRecognitionEvent("visitor", 0.99, false));
            assertEquals(i + 1, gate.consecutiveFailures());
            assertFalse(gate.isBackoffActive());
        }
        assertTrue(gate.openRecognitionWindow());
        assertEquals(FaceUnlockGate.Decision.REJECTED_NOT_AUTHORIZED,
                gate.onRecognitionEvent("visitor", 0.99, false));
        assertEquals(5, gate.consecutiveFailures());
        assertTrue("累计 5 次未授权识别人脸必须触发退避", gate.isBackoffActive());
        assertEquals(15_000L, gate.remainingBackoffMs());
        assertFalse("退避期不得开启新识别窗口", gate.openRecognitionWindow());
    }

    @Test
    public void fiveWindowFailuresTriggerMonotonicExponentialBackoff() {
        FakeClock clock = new FakeClock(500_000L);
        FaceUnlockGate gate = newGate(clock);

        // 累计 5 次失败（每窗口最多计 1 次）触发首级 15s 退避。
        for (int i = 0; i < 4; i++) {
            assertTrue(gate.openRecognitionWindow());
            assertEquals(FaceUnlockGate.Decision.REJECTED_AUTH_FAIL,
                    gate.onRecognitionEvent("Unknown", 0.0, true));
            assertFalse(gate.isBackoffActive());
        }
        assertTrue(gate.openRecognitionWindow());
        assertEquals(FaceUnlockGate.Decision.REJECTED_AUTH_FAIL,
                gate.onRecognitionEvent("Unknown", 0.0, true));
        assertTrue(gate.isBackoffActive());
        assertEquals(15_000L, gate.remainingBackoffMs());
        assertFalse("退避期间不得开启新识别窗口", gate.openRecognitionWindow());
        assertEquals(FaceUnlockGate.Decision.REJECTED_BACKOFF,
                gate.onRecognitionEvent("owner", 0.99, false));

        // 退避到期后再次失败依次升级：30s → 60s → 300s（封顶）。
        long[] escalatedBackoffMs = {30_000L, 60_000L, 300_000L};
        clock.advance(15_000L);
        for (long expectedBackoffMs : escalatedBackoffMs) {
            assertFalse(gate.isBackoffActive());
            assertTrue(gate.openRecognitionWindow());
            assertEquals(FaceUnlockGate.Decision.REJECTED_AUTH_FAIL,
                    gate.onRecognitionEvent("Unknown", 0.0, true));
            assertTrue(gate.isBackoffActive());
            assertEquals(expectedBackoffMs, gate.remainingBackoffMs());
            assertFalse(gate.openRecognitionWindow());
            clock.advance(expectedBackoffMs);
        }
        assertFalse(gate.isBackoffActive());
        assertTrue(gate.openRecognitionWindow());
        assertEquals(FaceUnlockGate.Decision.UNLOCK_ACCEPTED,
                gate.onRecognitionEvent("owner", 0.99, false));
        assertEquals(0, gate.consecutiveFailures());
    }
}
