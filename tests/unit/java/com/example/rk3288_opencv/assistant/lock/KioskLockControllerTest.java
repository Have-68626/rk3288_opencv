package com.example.rk3288_opencv.assistant.lock;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import org.junit.Before;
import org.junit.Test;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/** A4-2：Device Owner + Lock Task 主路径与无障碍强拉回降级路径。 */
public class KioskLockControllerTest {

    static final class FakeHost implements KioskLockController.Host {
        final String pkg = "com.example.rk3288_opencv";
        final boolean deviceOwner;
        boolean lockTaskPackagesSet;
        boolean setPackagesResult = true;
        final List<String> events = new ArrayList<String>();
        int startCalls;
        int stopCalls;
        int fallbackCalls;
        String fallbackReason;
        boolean systemBarsHidden;

        FakeHost(boolean deviceOwner) {
            this.deviceOwner = deviceOwner;
        }

        @Override
        public String packageName() {
            return pkg;
        }

        @Override
        public boolean isDeviceOwner() {
            return deviceOwner;
        }

        @Override
        public boolean setLockTaskPackages(String... packages) {
            events.add("setLockTaskPackages:" + Arrays.toString(packages));
            if (!setPackagesResult) {
                return false;
            }
            lockTaskPackagesSet = true;
            return true;
        }

        @Override
        public boolean startLockTask() {
            startCalls++;
            events.add("startLockTask");
            return true;
        }

        @Override
        public boolean stopLockTask() {
            stopCalls++;
            events.add("stopLockTask");
            return true;
        }

        @Override
        public void setSystemBarsHidden(boolean hidden) {
            systemBarsHidden = hidden;
            events.add("setSystemBarsHidden:" + hidden);
        }

        @Override
        public void requestAccessibilityFallback(String reason) {
            fallbackCalls++;
            fallbackReason = reason;
            events.add("accessibilityFallback:" + reason);
        }
    }

    @Before
    public void setUp() {
        KioskLockController.resetLockScreenActiveForTesting();
    }

    @Test
    public void deviceOwnerCallsStartAndStopLockTask() {
        FakeHost host = new FakeHost(true);
        KioskLockController.Outcome entered = KioskLockController.enterLockedKiosk(host);
        assertTrue(entered.kioskActive);
        assertEquals(KioskLockController.MODE_DEVICE_OWNER, entered.mode);
        assertEquals(KioskLockController.REASON_OK, entered.reason);
        assertFalse(entered.accessibilityFallback);
        assertTrue(host.lockTaskPackagesSet);
        assertEquals(1, host.startCalls);
        assertTrue("锁定态必须隐藏系统栏", host.systemBarsHidden);
        assertEquals(0, host.fallbackCalls);
        assertEquals(Arrays.asList(
                "setLockTaskPackages:[com.example.rk3288_opencv]",
                "startLockTask",
                "setSystemBarsHidden:true"), host.events);

        KioskLockController.Outcome exited = KioskLockController.exitLockedKiosk(host);
        assertFalse(exited.kioskActive);
        assertEquals(1, host.stopCalls);
        assertFalse("退出必须恢复系统栏并完整释放 Lock Task", host.systemBarsHidden);
        assertEquals("stopLockTask", host.events.get(host.events.size() - 1));
    }

    @Test
    public void nonDeviceOwnerFallsBackToAccessibilityModeWithoutCrash() {
        FakeHost host = new FakeHost(false);
        KioskLockController.Outcome outcome = null;
        try {
            outcome = KioskLockController.enterLockedKiosk(host);
        } catch (RuntimeException e) {
            throw new AssertionError("非 Device Owner 不得崩溃", e);
        }
        assertFalse(outcome.kioskActive);
        assertTrue(outcome.accessibilityFallback);
        assertEquals(KioskLockController.MODE_ACCESSIBILITY_FALLBACK, outcome.mode);
        assertEquals(KioskLockController.REASON_NOT_DEVICE_OWNER, outcome.reason);
        assertEquals(0, host.startCalls);
        assertEquals(1, host.fallbackCalls);
        assertEquals(KioskLockController.REASON_NOT_DEVICE_OWNER, host.fallbackReason);
        assertFalse("降级模式不得假装隐藏系统栏成功", host.systemBarsHidden);

        // 降级后退出也不得崩溃。
        KioskLockController.Outcome exited = KioskLockController.exitLockedKiosk(host);
        assertFalse(exited.kioskActive);
    }

    @Test
    public void doesNotStartLockTaskWhenSetPackagesFails() {
        FakeHost host = new FakeHost(true);
        host.setPackagesResult = false;
        KioskLockController.Outcome outcome = KioskLockController.enterLockedKiosk(host);
        assertEquals("setLockTaskPackages 失败时绝不调用 startLockTask", 0, host.startCalls);
        assertFalse(host.lockTaskPackagesSet);
        assertTrue("必须降级到无障碍模式", host.fallbackCalls >= 1);
        assertEquals(KioskLockController.REASON_LOCK_TASK_PACKAGES_FAILED, host.fallbackReason);
        assertFalse("失败回退后不得保持系统栏隐藏", host.systemBarsHidden);
        assertFalse(outcome.kioskActive);
        assertTrue(outcome.accessibilityFallback);
        assertEquals(KioskLockController.MODE_ACCESSIBILITY_FALLBACK, outcome.mode);
        assertEquals(KioskLockController.REASON_LOCK_TASK_PACKAGES_FAILED, outcome.reason);
        assertFalse("enterLockedKiosk 不得绕过令牌引用计数直接置锁屏态",
                KioskLockController.isLockScreenActive());
    }
}
