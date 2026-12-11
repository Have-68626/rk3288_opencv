package com.example.rk3288_opencv;

import org.junit.Test;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

/**
 * M4-5：真后台运行的前台服务契约与生命周期策略。
 *
 * <p>纯 JVM 单测（无 Robolectric）覆盖两部分：
 * <ol>
 *   <li>{@link CameraForegroundService.BackgroundPolicy} 的纯决策真值表；</li>
 *   <li>源码/Manifest 结构锚：服务声明 camera 前台类型、StatusService 无权限不再自杀、
 *       MainActivity 的 onStop/onPause 走策略、CameraX 绑定服务级 LifecycleOwner。</li>
 * </ol>
 * 结构判据只证明形态存在，不证明运行时行为；真机退后台/熄屏采流仍需上机复验。
 */
public class CameraForegroundServiceTest {

    @Test
    public void stopMonitoringOnActivityStopOnlyWhenBackgroundDisabled() {
        assertTrue(CameraForegroundService.BackgroundPolicy.shouldStopMonitoringOnActivityStop(false));
        assertFalse(CameraForegroundService.BackgroundPolicy.shouldStopMonitoringOnActivityStop(true));
    }

    @Test
    public void releaseCameraOnPauseOnlyWhenBackgroundDisabled() {
        assertTrue(CameraForegroundService.BackgroundPolicy.shouldReleaseCameraOnPause(false));
        assertFalse(CameraForegroundService.BackgroundPolicy.shouldReleaseCameraOnPause(true));
    }

    @Test
    public void previewUpdaterPrunedWhenHiddenOrBackgroundStopped() {
        // 前台可见、未开启后台、未隐藏 ⇒ 保留预览帧循环。
        assertFalse(CameraForegroundService.BackgroundPolicy
                .shouldPrunePreviewUpdater(false, false, false));
        // 隐藏预览 ⇒ 任何情况下都剪枝（无本机像素消费端，省掉合成/拷贝）。
        assertTrue(CameraForegroundService.BackgroundPolicy
                .shouldPrunePreviewUpdater(false, false, true));
        assertTrue(CameraForegroundService.BackgroundPolicy
                .shouldPrunePreviewUpdater(true, false, true));
        // 后台运行 + Activity 已停止 ⇒ 剪枝；Activity 仍在前台 ⇒ 保留。
        assertTrue(CameraForegroundService.BackgroundPolicy
                .shouldPrunePreviewUpdater(true, true, false));
        assertFalse(CameraForegroundService.BackgroundPolicy
                .shouldPrunePreviewUpdater(true, false, false));
    }

    @Test
    public void manifestDeclaresCameraForegroundService() throws IOException {
        String manifest = readRepoFile("app/src/main/AndroidManifest.xml");
        assertTrue("缺少 FOREGROUND_SERVICE_CAMERA 权限",
                manifest.contains("android.permission.FOREGROUND_SERVICE_CAMERA"));
        assertTrue("缺少 CameraForegroundService 声明",
                manifest.contains("android:name=\".CameraForegroundService\""));
        assertTrue("CameraForegroundService 必须声明 camera 前台服务类型",
                manifest.matches("(?s).*android:name=\"\\.CameraForegroundService\"[^>]*"
                        + "android:foregroundServiceType=\"camera\\|dataSync\".*"));
    }

    @Test
    public void statusServiceDoesNotSelfStopWithoutOverlayPermission() throws IOException {
        String source = readRepoFile("src/java/com/example/rk3288_opencv/StatusService.java");
        int start = source.indexOf("public void onCreate()");
        int end = source.indexOf("public int onStartCommand", start);
        assertTrue("StatusService.onCreate 缺失", start >= 0 && end > start);
        String onCreate = source.substring(start, end);
        assertTrue("缺少无悬浮窗权限的受控分支", onCreate.contains("shouldDrawOverlay("));
        assertFalse("无悬浮窗权限时不得 stopSelf()（会失去后台保活通道）",
                onCreate.contains("stopSelf()"));
    }

    @Test
    public void mainActivityDelegatesLifecycleAndCameraHostToBackgroundPolicy() throws IOException {
        String source = readRepoFile("src/java/com/example/rk3288_opencv/MainActivity.java");
        assertTrue("onStop 必须按后台运行策略决定是否停止监控",
                source.contains("shouldStopMonitoringOnActivityStop(backgroundRunEnabled)"));
        assertTrue("onPause 必须按后台运行策略决定是否释放采集",
                source.contains("shouldReleaseCameraOnPause(backgroundRunEnabled)"));
        assertTrue("CameraX 必须绑定服务级长生命周期宿主",
                source.contains("CameraForegroundService.captureLifecycle()"));
    }

    @Test
    public void onStartCommandReturnsNotStickyInBothStopAndDefaultBranches() throws IOException {
        String source = stripJavaComments(
                readRepoFile("src/java/com/example/rk3288_opencv/CameraForegroundService.java"));
        String onStartCommand = extractMethodBlock(source, "public int onStartCommand(");
        String stopBranch = extractIfBlock(onStartCommand, "if (ACTION_STOP.equals(action))");

        assertTrue("ACTION_STOP 分支必须调用 stopSelf()",
                stopBranch.contains("stopSelf();"));
        assertTrue("ACTION_STOP 分支必须返回 START_NOT_STICKY",
                stopBranch.contains("return START_NOT_STICKY;"));

        String defaultBranch = onStartCommand.replace(stopBranch, "");
        assertTrue("默认启动分支必须返回 START_NOT_STICKY（进程被杀后不自动复活僵尸通知服务）",
                defaultBranch.contains("return START_NOT_STICKY;"));
        assertFalse("onStartCommand 不得包含 START_STICKY",
                onStartCommand.matches("(?s).*\\bSTART_STICKY\\b.*"));
    }

    private static String extractMethodBlock(String source, String signaturePrefix) {
        int start = source.indexOf(signaturePrefix);
        assertTrue("未找到方法: " + signaturePrefix, start >= 0);
        int openBrace = source.indexOf('{', start);
        assertTrue("方法缺少左花括号: " + signaturePrefix, openBrace >= 0);
        return sliceBalancedBraces(source, start, openBrace);
    }

    private static String extractIfBlock(String body, String ifPrefix) {
        int start = body.indexOf(ifPrefix);
        assertTrue("未找到分支: " + ifPrefix, start >= 0);
        int openBrace = body.indexOf('{', start);
        assertTrue("分支缺少左花括号: " + ifPrefix, openBrace >= 0);
        return sliceBalancedBraces(body, start, openBrace);
    }

    private static String sliceBalancedBraces(String text, int start, int openBrace) {
        int depth = 0;
        for (int i = openBrace; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c == '{') {
                depth++;
            } else if (c == '}') {
                depth--;
                if (depth == 0) {
                    return text.substring(start, i + 1);
                }
            }
        }
        throw new AssertionError("花括号未闭合: " + text.substring(start, Math.min(text.length(), start + 80)));
    }

    private static String stripJavaComments(String source) {
        StringBuilder out = new StringBuilder(source.length());
        int n = source.length();
        boolean inString = false;
        boolean inChar = false;
        boolean inLineComment = false;
        boolean inBlockComment = false;
        for (int i = 0; i < n; i++) {
            char c = source.charAt(i);
            char next = i + 1 < n ? source.charAt(i + 1) : '\0';
            if (inLineComment) {
                if (c == '\n') {
                    inLineComment = false;
                    out.append(c);
                }
            } else if (inBlockComment) {
                if (c == '*' && next == '/') {
                    inBlockComment = false;
                    out.append(' ');
                    i++;
                } else if (c == '\n') {
                    out.append('\n');
                }
            } else if (inString) {
                out.append(c);
                if (c == '\\' && i + 1 < n) {
                    out.append(next);
                    i++;
                } else if (c == '"') {
                    inString = false;
                }
            } else if (inChar) {
                out.append(c);
                if (c == '\\' && i + 1 < n) {
                    out.append(next);
                    i++;
                } else if (c == '\'') {
                    inChar = false;
                }
            } else if (c == '/' && next == '/') {
                inLineComment = true;
                i++;
            } else if (c == '/' && next == '*') {
                inBlockComment = true;
                i++;
            } else {
                if (c == '"') {
                    inString = true;
                } else if (c == '\'') {
                    inChar = true;
                }
                out.append(c);
            }
        }
        return out.toString();
    }

    private static String readRepoFile(String relativePath) throws IOException {
        File file = new File(findRepoRoot(), relativePath);
        assertTrue("源文件应存在: " + file.getPath(), file.isFile());
        return new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8);
    }

    /** 从 user.dir 向上定位仓库根（以 Camera2CaptureController.java 为锚点）。 */
    private static File findRepoRoot() {
        File dir = new File(System.getProperty("user.dir", "."));
        while (dir != null) {
            if (new File(dir, "src/java/com/example/rk3288_opencv/Camera2CaptureController.java").isFile()) {
                return dir;
            }
            dir = dir.getParentFile();
        }
        throw new AssertionError("无法从 user.dir 定位仓库根: " + System.getProperty("user.dir"));
    }
}
