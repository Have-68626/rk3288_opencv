package com.example.rk3288_opencv.assistant.lock;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertTrue;

import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import org.junit.Test;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.security.GeneralSecurityException;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

/** A4-1：双级离线慢哈希 PIN（常规 + 最终保底）与认证能力自检。 */
public class OfflinePinVerifierTest {

    private static final String REGULAR_PIN = "246810";
    private static final String EMERGENCY_PIN = "emg-Pin-987654-secret";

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

    private static byte[] salt(byte fill) {
        byte[] s = new byte[16];
        for (int i = 0; i < s.length; i++) s[i] = (byte) (fill + i);
        return s;
    }

    private static final OfflinePinVerifier.PinEnvelope REGULAR_ENVELOPE =
            OfflinePinVerifier.PinEnvelope.derive(
                    REGULAR_PIN.toCharArray(), 1L, false, salt((byte) 0x10), 210_000);
    private static final OfflinePinVerifier.PinEnvelope EMERGENCY_ENVELOPE =
            OfflinePinVerifier.PinEnvelope.derive(
                    EMERGENCY_PIN.toCharArray(), 1L, true, salt((byte) 0x40), 210_000);

    @Test
    public void regularPinBackoffUsesMonotonicClockAndDoesNotBlockEmergencyPin() {
        FakeClock clock = new FakeClock(500_000L);
        List<String> audits = new ArrayList<>();
        OfflinePinVerifier verifier = new OfflinePinVerifier(
                clock, REGULAR_ENVELOPE, EMERGENCY_ENVELOPE, (event, detail) -> audits.add(event + ":" + detail));

        // 连续 5 次错误触发 15 秒单调退避；前 4 次尚未触发。
        for (int i = 0; i < 4; i++) {
            OfflinePinVerifier.VerifyResult r = verifier.verifyRegularPin("000000".toCharArray());
            assertFalse(r.accepted);
            assertFalse(r.backoffActive);
        }
        OfflinePinVerifier.VerifyResult fifth = verifier.verifyRegularPin("000000".toCharArray());
        assertFalse(fifth.accepted);
        assertTrue("第 5 次失败应触发退避", fifth.backoffActive);
        assertEquals(15_000L, fifth.remainingBackoffMs);
        assertTrue(verifier.isRegularBackoffActive());
        assertEquals(15_000L, verifier.regularRemainingBackoffMs());

        // 退避期间即使输入正确常规 PIN 也被拒绝；推进单调时钟 10 秒仍剩余 5 秒。
        clock.advance(10_000L);
        OfflinePinVerifier.VerifyResult during = verifier.verifyRegularPin(REGULAR_PIN.toCharArray());
        assertFalse(during.accepted);
        assertTrue(during.backoffActive);
        assertEquals(5_000L, during.remainingBackoffMs);

        // 常规 PIN 退避不得阻塞独立保底 PIN。
        OfflinePinVerifier.VerifyResult emergency = verifier.verifyEmergencyFallbackPin(EMERGENCY_PIN.toCharArray());
        assertTrue("常规通道退避时最终保底离线 PIN 仍须可用", emergency.accepted);
        assertFalse(emergency.backoffActive);
        assertTrue(verifier.isRegularBackoffActive());

        // 满 15 秒后退避解除；再次错误进入 30 秒退避级别（仅由单调时钟驱动）。
        clock.advance(5_000L);
        OfflinePinVerifier.VerifyResult escalated = verifier.verifyRegularPin("000000".toCharArray());
        assertFalse(escalated.accepted);
        assertTrue(escalated.backoffActive);
        assertEquals(30_000L, escalated.remainingBackoffMs);

        clock.advance(29_999L);
        assertFalse(verifier.verifyRegularPin(REGULAR_PIN.toCharArray()).accepted);
        clock.advance(1L);
        OfflinePinVerifier.VerifyResult ok = verifier.verifyRegularPin(REGULAR_PIN.toCharArray());
        assertTrue(ok.accepted);
        assertFalse(ok.backoffActive);
        assertEquals(0, verifier.regularConsecutiveFailures());
        assertFalse(verifier.isRegularBackoffActive());
        assertTrue("保底 PIN 解锁必须写入审计事件",
                audits.stream().anyMatch(s -> s.startsWith(OfflinePinVerifier.EVENT_EMERGENCY_PIN_ACCEPTED)));
    }

    @Test
    public void emergencyPinEmitsAuditEventAndWipesCharBuffer() {
        FakeClock clock = new FakeClock(1_000L);
        List<String> audits = new ArrayList<>();
        OfflinePinVerifier verifier = new OfflinePinVerifier(
                clock, REGULAR_ENVELOPE, EMERGENCY_ENVELOPE, (event, detail) -> audits.add(event + ":" + detail));

        char[] buffer = EMERGENCY_PIN.toCharArray();
        OfflinePinVerifier.VerifyResult ok = verifier.verifyEmergencyFallbackPin(buffer);
        assertTrue(ok.accepted);
        assertTrue(ok.auditEmitted);
        for (int i = 0; i < buffer.length; i++) {
            assertEquals("保底 PIN char[] 用后必须清零", '\0', buffer[i]);
        }
        assertTrue(audits.stream().anyMatch(s -> s.startsWith(OfflinePinVerifier.EVENT_EMERGENCY_PIN_ACCEPTED)));

        char[] wrong = "wrong-emergency".toCharArray();
        OfflinePinVerifier.VerifyResult bad = verifier.verifyEmergencyFallbackPin(wrong);
        assertFalse(bad.accepted);
        for (int i = 0; i < wrong.length; i++) {
            assertEquals("失败路径同样必须清零 char[]", '\0', wrong[i]);
        }
        assertTrue(audits.stream().anyMatch(s -> s.startsWith(OfflinePinVerifier.EVENT_EMERGENCY_PIN_REJECTED)));

        // 常规 PIN 输入缓冲同样清零。
        char[] regular = REGULAR_PIN.toCharArray();
        assertTrue(verifier.verifyRegularPin(regular).accepted);
        for (int i = 0; i < regular.length; i++) {
            assertEquals('\0', regular[i]);
        }

        // 低于硬底线的 KDF 参数一律拒绝构造，绝不降级验签。
        boolean rejectedWeak = false;
        try {
            OfflinePinVerifier.PinEnvelope.derive(
                    REGULAR_PIN.toCharArray(), 1L, false, salt((byte) 0x70), 1_000);
        } catch (IllegalArgumentException expected) {
            rejectedWeak = true;
        }
        assertTrue("iterations 低于 210000 必须拒绝", rejectedWeak);
        OfflinePinVerifier unconfigured = new OfflinePinVerifier(clock, null, null, null);
        assertFalse(unconfigured.verifyRegularPin(REGULAR_PIN.toCharArray()).accepted);
    }

    @Test
    public void pinVerificationWorksWhenWallClockIs2017() throws Exception {
        // 单调时钟从很小的开机计时起步（与墙钟 2017/2026 无任何关联）仍正常工作。
        FakeClock clock = new FakeClock(12_345L);
        OfflinePinVerifier verifier = new OfflinePinVerifier(
                clock, REGULAR_ENVELOPE, EMERGENCY_ENVELOPE, null);
        assertTrue(verifier.verifyRegularPin(REGULAR_PIN.toCharArray()).accepted);
        assertTrue(verifier.verifyEmergencyFallbackPin(EMERGENCY_PIN.toCharArray()).accepted);

        // 结构守卫：锁类实现不得引用系统墙钟 API。
        Path dir = sourceRoot().resolve("src/java/com/example/rk3288_opencv/assistant/lock");
        String[] files = {
                "OfflinePinVerifier.java", "FaceUnlockGate.java", "DeviceLockState.java",
                "DeviceLockStateMachine.java", "AuthCapabilitySelfCheck.java"
        };
        for (String name : files) {
            Path file = dir.resolve(name);
            assertTrue("缺少实现文件 " + name, Files.isRegularFile(file));
            String text = new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
            assertFalse(name + " 不得调用 System.currentTimeMillis", text.contains("System.currentTimeMillis"));
            assertFalse(name + " 不得调用 currentTimeMillis", text.contains("currentTimeMillis"));
            assertFalse(name + " 不得构造 new Date(", text.contains("new Date("));
            assertFalse(name + " 不得使用 Calendar.getInstance", text.contains("Calendar.getInstance"));
        }
        String verifierText = new String(
                Files.readAllBytes(dir.resolve("OfflinePinVerifier.java")), StandardCharsets.UTF_8);
        assertTrue(verifierText.contains("ElapsedRealtimeClock"));
        assertTrue(verifierText.contains("210_000"));
    }

    @Test
    public void pinEnvelopeMatchesCrossLanguagePbkdf2Vector() {
        // Python hashlib.pbkdf2_hmac('sha256', '246810', 10..1f, 210000, 32) 固定向量：
        // 确保 Android 本地校验与笔记本/配对脚本（Python/C++）派生的信封字节级互通。
        StringBuilder hex = new StringBuilder();
        for (byte b : REGULAR_ENVELOPE.hash) {
            hex.append(String.format("%02x", b & 0xff));
        }
        assertEquals("4c0b9fec8a3e933fb5de9edd629ee2a8f15ec0bf066645b80a4a172d6ef4300c", hex.toString());

        OfflinePinVerifier.PinEnvelope fromB64 = OfflinePinVerifier.PinEnvelope.fromBase64(
                1L, OfflinePinVerifier.KDF_PBKDF2_HMAC_SHA256, 210_000,
                "EBESExQVFhcYGRobHB0eHw==", "TAuf7Io+kz+13p7dYp7iqPFewL8GZkW4CkoXLW70MAw=", false);
        FakeClock clock = new FakeClock(7_000L);
        OfflinePinVerifier verifier = new OfflinePinVerifier(clock, fromB64, null, null);
        assertTrue(verifier.verifyRegularPin(REGULAR_PIN.toCharArray()).accepted);
    }

    @Test
    public void authCapabilitySelfCheckReportsFingerprintBuildDisabledAndPinConfiguredState() {
        List<AuthCapabilitySelfCheck.Capability> caps =
                AuthCapabilitySelfCheck.check(true, "CameraForegroundService+Engine", true, false);
        AuthCapabilitySelfCheck.Capability fingerprint = null;
        AuthCapabilitySelfCheck.Capability face = null;
        AuthCapabilitySelfCheck.Capability regular = null;
        AuthCapabilitySelfCheck.Capability emergency = null;
        for (AuthCapabilitySelfCheck.Capability c : caps) {
            if ("fingerprint".equals(c.key)) fingerprint = c;
            if ("face_unlock".equals(c.key)) face = c;
            if ("regular_pin".equals(c.key)) regular = c;
            if ("emergency_pin".equals(c.key)) emergency = c;
        }
        assertNotNull(fingerprint);
        assertNotNull(face);
        assertNotNull(regular);
        assertNotNull(emergency);

        assertFalse(fingerprint.effective);
        assertEquals("build_disabled", fingerprint.reason);
        assertTrue(fingerprint.evidence != null && !fingerprint.evidence.isEmpty());
        assertTrue(AuthCapabilitySelfCheck.formatLine(fingerprint).contains("reason=build_disabled"));

        assertTrue(face.requested);
        assertTrue(face.effective);
        assertEquals("ok", face.reason);
        assertEquals("CameraForegroundService+Engine", face.evidence);

        assertTrue(regular.requested);
        assertTrue(regular.effective);
        assertEquals("ok", regular.reason);

        assertTrue(emergency.requested);
        assertFalse("未配置保底 PIN 必须如实报 false", emergency.effective);
        assertNotNull(emergency.reason);
        assertFalse(emergency.reason.isEmpty());
        assertTrue(emergency.evidence.contains("not_configured") || emergency.evidence.contains("未配置"));
    }

    @Test
    public void backoffPersistsAcrossVerifierRecreationAndBootAwareAnchor() throws Exception {
        final AtomicReference<String> storage = new AtomicReference<String>();
        OfflinePinVerifier.StatePersistence persistence = new OfflinePinVerifier.StatePersistence() {
            @Override
            public String loadState() {
                return storage.get();
            }

            @Override
            public void saveState(String state) {
                storage.set(state);
            }
        };
        FakeClock clock = new FakeClock(500_000L);
        OfflinePinVerifier a = new OfflinePinVerifier(
                clock, REGULAR_ENVELOPE, EMERGENCY_ENVELOPE, null, persistence);
        for (int i = 0; i < 5; i++) {
            assertFalse(a.verifyRegularPin("000000".toCharArray()).accepted);
        }
        assertEquals(5, a.regularConsecutiveFailures());
        assertTrue(a.isRegularBackoffActive());
        assertEquals(15_000L, a.regularRemainingBackoffMs());
        assertNotNull("触发退避后必须写入持久化状态", storage.get());

        // (a) 同一开机周期内重建实例：按保存的 elapsedRealtime 锚点扣除已流逝时间。
        clock.advance(3_000L);
        OfflinePinVerifier b = new OfflinePinVerifier(
                clock, REGULAR_ENVELOPE, EMERGENCY_ENVELOPE, null, persistence);
        assertEquals(5, b.regularConsecutiveFailures());
        assertTrue(b.isRegularBackoffActive());
        assertEquals(12_000L, b.regularRemainingBackoffMs());
        OfflinePinVerifier.VerifyResult duringB = b.verifyRegularPin(REGULAR_PIN.toCharArray());
        assertFalse("重建后退避未到期时正确 PIN 仍必须被拒", duringB.accepted);
        assertTrue(duringB.backoffActive);
        assertEquals(12_000L, duringB.remainingBackoffMs);

        // (b) 设备重启导致 elapsedRealtime 归零（now < 保存时锚点）：失败计数与退避保留，
        //     剩余退避毫秒从新的 now 重新计时。
        FakeClock rebooted = new FakeClock(1_000L);
        OfflinePinVerifier c = new OfflinePinVerifier(
                rebooted, REGULAR_ENVELOPE, EMERGENCY_ENVELOPE, null, persistence);
        assertEquals(5, c.regularConsecutiveFailures());
        assertTrue("重启后不得清零退避", c.isRegularBackoffActive());
        assertEquals(15_000L, c.regularRemainingBackoffMs());
        assertFalse("重启后退避期内正确 PIN 必须被拒",
                c.verifyRegularPin(REGULAR_PIN.toCharArray()).accepted);
        rebooted.advance(15_000L);
        assertFalse(c.isRegularBackoffActive());
        assertTrue(c.verifyRegularPin(REGULAR_PIN.toCharArray()).accepted);
        assertEquals(0, c.regularConsecutiveFailures());

        // (c) 无活跃退避时重建仅恢复失败计数，不误激活退避。
        final AtomicReference<String> plainStorage = new AtomicReference<String>();
        OfflinePinVerifier.StatePersistence plainPersistence = new OfflinePinVerifier.StatePersistence() {
            @Override
            public String loadState() {
                return plainStorage.get();
            }

            @Override
            public void saveState(String state) {
                plainStorage.set(state);
            }
        };
        FakeClock plainClock = new FakeClock(100_000L);
        OfflinePinVerifier d = new OfflinePinVerifier(
                plainClock, REGULAR_ENVELOPE, EMERGENCY_ENVELOPE, null, plainPersistence);
        assertFalse(d.verifyRegularPin("000000".toCharArray()).accepted);
        assertFalse(d.verifyRegularPin("000000".toCharArray()).accepted);
        assertEquals(2, d.regularConsecutiveFailures());
        assertFalse(d.isRegularBackoffActive());
        OfflinePinVerifier e = new OfflinePinVerifier(
                plainClock, REGULAR_ENVELOPE, EMERGENCY_ENVELOPE, null, plainPersistence);
        assertEquals(2, e.regularConsecutiveFailures());
        assertFalse(e.isRegularBackoffActive());
        assertEquals(0L, e.regularRemainingBackoffMs());

        // 慢哈希计算（PBKDF2）不得在校验期间持有状态监控锁，只读查询必须立即返回。
        FakeClock slowClock = new FakeClock(10_000L);
        final OfflinePinVerifier blocking = new OfflinePinVerifier(slowClock, REGULAR_ENVELOPE, null, null);
        final CountDownLatch entered = new CountDownLatch(1);
        final CountDownLatch release = new CountDownLatch(1);
        blocking.setKdfRunnerForTesting(new OfflinePinVerifier.KdfRunner() {
            @Override
            public byte[] derive(byte[] password, byte[] salt, int iterations, int dkLen)
                    throws GeneralSecurityException {
                entered.countDown();
                try {
                    if (!release.await(5, TimeUnit.SECONDS)) {
                        throw new IllegalStateException("kdf_release_timeout");
                    }
                } catch (InterruptedException interrupted) {
                    Thread.currentThread().interrupt();
                    throw new IllegalStateException("kdf_interrupted", interrupted);
                }
                return OfflinePinVerifier.pbkdf2HmacSha256(password, salt, iterations, dkLen);
            }
        });
        final OfflinePinVerifier.VerifyResult[] workerResult = new OfflinePinVerifier.VerifyResult[1];
        Thread worker = new Thread(new Runnable() {
            @Override
            public void run() {
                workerResult[0] = blocking.verifyRegularPin("000000".toCharArray());
            }
        });
        worker.start();
        try {
            assertTrue("后台校验线程必须进入阻塞 KDF", entered.await(3, TimeUnit.SECONDS));
            long startNanos = System.nanoTime();
            assertFalse(blocking.isRegularBackoffActive());
            assertFalse(blocking.isEmergencyBackoffActive());
            assertEquals(0, blocking.regularConsecutiveFailures());
            assertEquals(0, blocking.emergencyConsecutiveFailures());
            assertEquals(0L, blocking.regularRemainingBackoffMs());
            assertEquals(0L, blocking.emergencyRemainingBackoffMs());
            long elapsedMs = (System.nanoTime() - startNanos) / 1_000_000L;
            assertTrue("只读状态查询不得等待 PBKDF2 完成，实际耗时 " + elapsedMs + "ms", elapsedMs < 200L);
        } finally {
            release.countDown();
            worker.join(5_000L);
        }
        assertFalse(worker.isAlive());
        assertNotNull(workerResult[0]);
        assertFalse(workerResult[0].accepted);
        assertEquals(1, blocking.regularConsecutiveFailures());
    }

    @Test
    public void corruptPersistedStateFailsClosedWithConservativeBackoff() {
        String[] corruptStates = {
                "not-a-valid-state",
                "v1|oops",
                "v2|0|0|0|0|0|0|0|0|0",
                "v1|1000|-1|0|0|0|0|0|0|0",
                "v1|1000|1|0|2|0|1|0|0|0",
        };
        for (String corrupt : corruptStates) {
            final AtomicReference<String> storage = new AtomicReference<String>(corrupt);
            List<String> audits = new ArrayList<String>();
            OfflinePinVerifier.StatePersistence persistence = new OfflinePinVerifier.StatePersistence() {
                @Override
                public String loadState() {
                    return storage.get();
                }

                @Override
                public void saveState(String state) {
                    storage.set(state);
                }
            };
            FakeClock clock = new FakeClock(50_000L);
            OfflinePinVerifier verifier = new OfflinePinVerifier(
                    clock, REGULAR_ENVELOPE, EMERGENCY_ENVELOPE,
                    (event, detail) -> audits.add(event + ":" + detail), persistence);
            assertTrue("损坏状态必须让常规通道进入保守退避: " + corrupt, verifier.isRegularBackoffActive());
            assertTrue("损坏状态必须让保底通道进入保守退避: " + corrupt, verifier.isEmergencyBackoffActive());
            assertEquals(15_000L, verifier.regularRemainingBackoffMs());
            assertEquals(60_000L, verifier.emergencyRemainingBackoffMs());
            assertEquals(OfflinePinVerifier.DEFAULT_MAX_FAILURES, verifier.regularConsecutiveFailures());
            assertEquals(OfflinePinVerifier.DEFAULT_MAX_FAILURES, verifier.emergencyConsecutiveFailures());
            assertTrue("损坏状态必须写审计事件且不含原文",
                    audits.stream().anyMatch(s -> s.startsWith(OfflinePinVerifier.EVENT_STATE_CORRUPT)));
            assertTrue("修复后的状态必须写回持久化", storage.get().startsWith("v1|"));

            OfflinePinVerifier.VerifyResult regular = verifier.verifyRegularPin(REGULAR_PIN.toCharArray());
            assertFalse("退避期内正确常规 PIN 必须被拒", regular.accepted);
            assertTrue(regular.backoffActive);
            OfflinePinVerifier.VerifyResult emergency =
                    verifier.verifyEmergencyFallbackPin(EMERGENCY_PIN.toCharArray());
            assertFalse("退避期内正确保底 PIN 必须被拒", emergency.accepted);
            assertTrue(emergency.backoffActive);

            clock.advance(15_000L);
            assertFalse(verifier.isRegularBackoffActive());
            assertTrue("常规通道退避到期后正确 PIN 可接受",
                    verifier.verifyRegularPin(REGULAR_PIN.toCharArray()).accepted);
            assertTrue("保底通道仍处于 60s 保守退避中", verifier.isEmergencyBackoffActive());
            clock.advance(45_000L);
            assertFalse(verifier.isEmergencyBackoffActive());
            assertTrue(verifier.verifyEmergencyFallbackPin(EMERGENCY_PIN.toCharArray()).accepted);
        }
    }

    @Test
    public void persistenceLoadFailureFailsClosedWithConservativeBackoff() {
        final AtomicReference<String> saved = new AtomicReference<String>();
        OfflinePinVerifier.StatePersistence throwingPersistence = new OfflinePinVerifier.StatePersistence() {
            @Override
            public String loadState() {
                throw new IllegalStateException("load_failed");
            }

            @Override
            public void saveState(String state) {
                saved.set(state);
            }
        };
        List<String> audits = new ArrayList<String>();
        FakeClock clock = new FakeClock(80_000L);
        OfflinePinVerifier verifier = new OfflinePinVerifier(
                clock, REGULAR_ENVELOPE, EMERGENCY_ENVELOPE,
                (event, detail) -> audits.add(event + ":" + detail), throwingPersistence);
        assertTrue("持久化 load 异常必须让常规通道进入保守退避", verifier.isRegularBackoffActive());
        assertTrue("持久化 load 异常必须让保底通道进入保守退避", verifier.isEmergencyBackoffActive());
        assertEquals(15_000L, verifier.regularRemainingBackoffMs());
        assertEquals(60_000L, verifier.emergencyRemainingBackoffMs());
        assertTrue("必须写回修复后的状态", saved.get() != null && saved.get().startsWith("v1|"));
        assertTrue("必须记录 state_corrupt 审计事件",
                audits.stream().anyMatch(s -> s.startsWith(OfflinePinVerifier.EVENT_STATE_CORRUPT)));
        assertFalse(verifier.verifyRegularPin(REGULAR_PIN.toCharArray()).accepted);
        assertFalse(verifier.verifyEmergencyFallbackPin(EMERGENCY_PIN.toCharArray()).accepted);
    }

    private static Path sourceRoot() {
        Path root = Paths.get(System.getProperty("user.dir")).toAbsolutePath();
        while (root != null && !Files.isRegularFile(
                root.resolve("src/java/com/example/rk3288_opencv/assistant/MonotonicClockAnchor.java"))) {
            root = root.getParent();
        }
        if (root == null) throw new IllegalStateException("未找到 assistant 源码根目录");
        return root;
    }
}
