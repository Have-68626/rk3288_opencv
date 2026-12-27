package com.example.rk3288_opencv.assistant.lock;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import org.junit.Test;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * 运行时 EXIT_KIOSK 接收器：纯 JVM 策略、脱敏与分发行为，以及源码出口约束。
 *
 * <p>受项目未引入 Robolectric 限制，本文件仅覆盖包级逻辑与源码守卫，不替代 {@code onReceive}
 * 运行时测试；真实广播验证见真机验收（Wave 4 Task W4-4）。
 */
public class AssistantExitKioskReceiverTest {

    @Test
    public void exitPolicyAllowsOnlyWhenAllConditionsMatch() {
        String[] actions = {AssistantExitKioskReceiver.ACTION_EXIT_KIOSK, null, "wrong.action"};
        for (String action : actions) {
            for (boolean marker : new boolean[]{false, true}) {
                for (boolean lockActive : new boolean[]{false, true}) {
                    boolean expected = AssistantExitKioskReceiver.ACTION_EXIT_KIOSK.equals(action)
                            && marker && lockActive;
                    assertEquals("action=" + action + ",marker=" + marker + ",lockActive=" + lockActive,
                            expected,
                            AssistantExitKioskReceiver.ExitPolicy.shouldExit(action, marker, lockActive));
                }
            }
        }
    }

    @Test
    public void dispatchIfAllowedInvokesCallbackOnceOnlyWhenAllowedAndSanitizesReason() {
        final AtomicInteger calls = new AtomicInteger();
        final String[] captured = new String[1];
        String longReason = "manual\r\n\trequest-0123456789-0123456789-0123456789-0123456789";
        boolean allowed = AssistantExitKioskReceiver.dispatchIfAllowed(
                AssistantExitKioskReceiver.ACTION_EXIT_KIOSK, true, true, longReason,
                reason -> {
                    calls.incrementAndGet();
                    captured[0] = reason;
                });
        assertTrue(allowed);
        assertEquals(1, calls.get());
        assertTrue(captured[0].length() <= AssistantExitKioskReceiver.MAX_REASON_LENGTH);
        assertFalse(captured[0].contains("\r"));
        assertFalse(captured[0].contains("\n"));
        assertFalse(captured[0].contains("\t"));

        AtomicInteger rejectedCalls = new AtomicInteger();
        AssistantExitKioskReceiver.ExitCallback rejectedCallback = reason -> rejectedCalls.incrementAndGet();
        assertFalse(AssistantExitKioskReceiver.dispatchIfAllowed(
                "wrong.action", true, true, "manual", rejectedCallback));
        assertFalse(AssistantExitKioskReceiver.dispatchIfAllowed(
                AssistantExitKioskReceiver.ACTION_EXIT_KIOSK, false, true, "manual", rejectedCallback));
        assertFalse(AssistantExitKioskReceiver.dispatchIfAllowed(
                AssistantExitKioskReceiver.ACTION_EXIT_KIOSK, true, false, "manual", rejectedCallback));
        assertFalse(AssistantExitKioskReceiver.dispatchIfAllowed(
                AssistantExitKioskReceiver.ACTION_EXIT_KIOSK, true, true, "manual", null));
        assertEquals(0, rejectedCalls.get());

        final String[] fallbackNull = new String[1];
        assertTrue(AssistantExitKioskReceiver.dispatchIfAllowed(
                AssistantExitKioskReceiver.ACTION_EXIT_KIOSK, true, true, null,
                reason -> fallbackNull[0] = reason));
        assertEquals("unspecified", fallbackNull[0]);

        final String[] fallbackBlank = new String[1];
        assertTrue(AssistantExitKioskReceiver.dispatchIfAllowed(
                AssistantExitKioskReceiver.ACTION_EXIT_KIOSK, true, true, " \r\n\t ",
                reason -> fallbackBlank[0] = reason));
        assertEquals("unspecified", fallbackBlank[0]);
    }

    @Test
    public void sanitizeReasonHandlesBoundaryLengthsAndControlChars() {
        assertEquals("manual_exit", AssistantExitKioskReceiver.sanitizeReason("manual_exit"));
        assertEquals("a b c", AssistantExitKioskReceiver.sanitizeReason("a\r\n\tb\nc"));
        assertFalse(AssistantExitKioskReceiver.sanitizeReason("a\u0001b\u007Fc").contains("\u0001"));
        assertFalse(AssistantExitKioskReceiver.sanitizeReason("a\u0001b\u007Fc").contains("\u007F"));

        String exact64 = repeat('x', 64);
        assertEquals(exact64, AssistantExitKioskReceiver.sanitizeReason(exact64));

        String over64 = repeat('y', 70);
        String truncated = AssistantExitKioskReceiver.sanitizeReason(over64);
        assertEquals(AssistantExitKioskReceiver.MAX_REASON_LENGTH, truncated.length());
        assertEquals(repeat('y', 64), truncated);
    }

    @Test
    public void sanitizeReasonStripsUnicodeLineSeparators() {
        String raw = "line1\u2028line2\u2029line3\u0085line4\u0000line5\u009Fend";
        String cleaned = AssistantExitKioskReceiver.sanitizeReason(raw);
        assertFalse(cleaned.contains("\n"));
        assertFalse(cleaned.contains("\r"));
        assertFalse(cleaned.contains("\t"));
        assertTrue(cleaned.length() <= AssistantExitKioskReceiver.MAX_REASON_LENGTH);
        for (int i = 0; i < cleaned.length(); i++) {
            char c = cleaned.charAt(i);
            assertFalse("不得含 C0/C1 控制符: " + (int) c, c < 0x20 || (c >= 0x7F && c <= 0x9F));
            assertFalse("不得含 Unicode 行分隔符/段分隔符: " + (int) c,
                    c == '\u2028' || c == '\u2029');
        }
        assertEquals("unspecified", AssistantExitKioskReceiver.sanitizeReason("\u2028\u2029\u0001\u0085"));
        assertEquals("unspecified", AssistantExitKioskReceiver.sanitizeReason("   \u2028 \u2029  "));

        String longWithSeparator = "a\u2028" + repeat('z', 80);
        String truncated = AssistantExitKioskReceiver.sanitizeReason(longWithSeparator);
        assertFalse(truncated.contains("\u2028"));
        assertTrue(truncated.length() <= AssistantExitKioskReceiver.MAX_REASON_LENGTH);
    }

    @Test
    public void receiverSourceChecksMarkerAndLockStateWithoutStartActivity() throws Exception {
        String src = readSource("AssistantExitKioskReceiver.java");
        assertTrue("必须复用开机逃生标记路径", src.contains("AssistantBootReceiver.ESCAPE_MARKER_PATH"));
        assertTrue("必须检查当前锁定态", src.contains("KioskLockController.isLockScreenActive()"));
        assertTrue("必须经纯 JVM 可分发的 dispatchIfAllowed 守卫", src.contains("dispatchIfAllowed"));
        assertFalse("接收器绝不自行 startActivity 转发", src.contains("startActivity"));
    }

    @Test
    public void lockLayoutAcceptsAlphanumericPinWithoutForcedCapsOrExtractUi() throws Exception {
        String layout = readRepoFile("app/src/main/res/layout/activity_assistant_lock.xml");
        int idAt = layout.indexOf("android:id=\"@+id/et_pin\"");
        assertTrue("布局必须包含 et_pin", idAt >= 0);
        int tagStart = layout.lastIndexOf("<EditText", idAt);
        int tagEnd = layout.indexOf("/>", idAt);
        assertTrue("et_pin 必须位于 EditText 节点内", tagStart >= 0 && tagEnd > idAt);
        String node = layout.substring(tagStart, tagEnd + 2);
        assertFalse("不得继续使用只能输入数字的 numberPassword", node.contains("numberPassword"));
        assertFalse("不得强制锁定大写 textCapCharacters", node.contains("textCapCharacters"));
        assertTrue(node.contains("textPassword"));
        assertTrue(node.contains("textNoSuggestions"));
        assertTrue(node.contains("android:maxLength=\"64\""));
        assertTrue(node.contains("android:maxLines=\"1\""));
        assertTrue(node.contains("flagNoExtractUi"));
        assertTrue(node.contains("android:importantForAutofill=\"no\""));
    }

    @Test
    public void lockActivityWiresDynamicExitReceiverAndAsyncPinGuard() throws Exception {
        String src = readRepoFile("src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java");
        assertTrue(src.contains("ContextCompat.registerReceiver"));
        assertTrue(src.contains("ContextCompat.RECEIVER_EXPORTED"));
        assertTrue(src.contains("unregisterReceiver"));
        assertTrue(src.contains("ExecutorService"));
        assertTrue(src.contains("RejectedExecutionException"));
        assertTrue(src.contains("Arrays.fill"));
        assertTrue(src.contains("verifyingPin"));
        assertTrue(src.contains("exitLockedKiosk"));
        assertTrue(src.contains("Intent.CATEGORY_HOME"));
        assertTrue(src.contains("finishAndRemoveTask()"));

        String onDestroy = methodBody(src, "protected void onDestroy()");
        assertTrue("onDestroy 必须注销接收器", onDestroy.contains("unregisterReceiver"));
        assertTrue("onDestroy 必须关闭 PIN 线程池", onDestroy.contains("shutdownNow()"));
        assertTrue("onDestroy 必须只释放本实例锁屏令牌，旧实例不得清掉新实例活跃标记",
                onDestroy.contains("KioskLockController.releaseLockScreenActive(lockScreenToken)"));
        assertFalse("onDestroy 不得再调用绕过引用计数的全局清零 setLockScreenActive",
                onDestroy.contains("setLockScreenActive"));

        String onCreate = methodBody(src, "protected void onCreate(Bundle savedInstanceState)");
        assertTrue("onCreate 必须先接管/登记锁屏令牌",
                onCreate.contains("adoptOrAcquireLockToken(getIntent())"));
        assertTrue("onCreate 必须先登记令牌再切 LOCKED，避免 tick 兜底重复拉起",
                onCreate.indexOf("adoptOrAcquireLockToken(getIntent())")
                        < onCreate.indexOf("controller.startLocked()"));

        String adopt = methodBody(src, "private void adoptOrAcquireLockToken(Intent intent)");
        assertTrue("令牌接管必须从 Intent 取回控制器下发的锁屏令牌",
                adopt.contains("EXTRA_LOCK_SCREEN_TOKEN"));
        assertTrue("无有效令牌时必须自行登记锁屏引用计数",
                adopt.contains("KioskLockController.acquireLockScreenActive()"));
        assertTrue("extra 丢失的并发拉起必须先认领控制器 pending 令牌避免旧令牌泄漏",
                adopt.contains("KioskLockController.claimPendingLockScreenActive()")
                        && adopt.contains("KioskLockController.confirmLockScreenActive(extraToken)"));
        assertTrue("新活跃令牌必须替换旧令牌并释放本实例旧令牌",
                adopt.contains("KioskLockController.isLockScreenTokenActive(extraToken)")
                        && adopt.contains("KioskLockController.releaseLockScreenActive(lockScreenToken)"));
        String onNewIntent = methodBody(src, "protected void onNewIntent(Intent intent)");
        assertTrue("onNewIntent 必须重新接管活跃令牌",
                onNewIntent.contains("setIntent(intent)") && onNewIntent.contains("adoptOrAcquireLockToken(intent)"));

        String readAndClearPin = methodBody(src, "private static char[] readAndClearPin(EditText input)");
        assertTrue("PIN 输入必须逐字符拷入 char[] 并原地清空 Editable",
                readAndClearPin.contains("getChars(") && readAndClearPin.contains("clear()"));
        assertFalse("PIN 输入不得生成不可擦除的 String 副本",
                readAndClearPin.contains("toString()"));

        String onResume = methodBody(src, "protected void onResume()");
        assertTrue("onResume 必须具备 exiting || isFinishing() 守卫",
                onResume.contains("exiting || isFinishing()"));

        String unlock = methodBody(src, "private void unlockAndEnterHome()");
        assertTrue("unlockAndEnterHome 必须与 exitToLauncher 共用 exiting 互斥守卫",
                unlock.contains("if (exiting)"));

        String exit = methodBody(src, "private void exitToLauncher(String reason)");
        assertTrue("exitToLauncher 必须释放 Lock Task", exit.contains("KioskLockController.exitLockedKiosk"));
        assertTrue("exitToLauncher 必须回系统 Launcher", exit.contains("Intent.CATEGORY_HOME"));
        assertTrue("exitToLauncher 必须结束并移除锁屏任务", exit.contains("finishAndRemoveTask()"));
    }

    private static String readSource(String name) throws Exception {
        return readRepoFile("src/java/com/example/rk3288_opencv/assistant/lock/" + name);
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
        Path file = root.resolve(relativePath);
        return new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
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

    private static String repeat(char c, int count) {
        StringBuilder sb = new StringBuilder(count);
        for (int i = 0; i < count; i++) {
            sb.append(c);
        }
        return sb.toString();
    }
}
