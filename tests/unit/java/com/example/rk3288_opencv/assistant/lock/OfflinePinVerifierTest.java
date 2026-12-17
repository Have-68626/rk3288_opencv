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
import java.util.ArrayList;
import java.util.List;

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
