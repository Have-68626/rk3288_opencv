package com.example.rk3288_opencv.assistant.lock;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

import org.junit.Test;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

/**
 * A4-2：3A 开机自启锁屏（仅在助手模块开启且无逃生标记时进入锁定）。
 *
 * <p>受项目未引入 Robolectric 限制，本文件仅覆盖包级逻辑与源码守卫，不替代 {@code onReceive}
 * 运行时测试；真实广播验证见真机验收（Wave 4 Task W4-4）。
 */
public class AssistantBootReceiverTest {

    @Test
    public void bootEntersLockedWhenEnabledAndNoEscapeFile() throws Exception {
        assertTrue(AssistantBootReceiver.BootPolicy.shouldEnterLock(true, false));
        assertEquals("/data/local/tmp/vf_assistant_escape", AssistantBootReceiver.ESCAPE_MARKER_PATH);
        assertTrue(AssistantBootReceiver.LOCK_ACTIVITY_CLASS_NAME.endsWith(".AssistantLockActivity"));

        String src = readSource("AssistantBootReceiver.java");
        assertTrue("必须检查助手模块总开关", src.contains("AssistantModuleConfig.isAssistantModeEnabled"));
        assertTrue("必须检查 ADB 逃生标记文件", src.contains("ESCAPE_MARKER_PATH"));
        assertTrue("必须拉起锁屏 Activity", src.contains("startActivity"));
        assertTrue("必须监听系统启动完成广播", src.contains("BOOT_COMPLETED"));
        // 防变砖红线：绝不修改 ADB :5555 或网络配置。
        assertFalse("严禁触碰 ADB 5555", src.contains("5555"));
        assertFalse("严禁调用 su/adb 修改系统配置", src.contains("\"su\"") || src.contains("setprop"));
        assertFalse("严禁修改网络配置", src.contains("setWifiEnabled") || src.contains("ConnectivityManager"));
    }

    @Test
    public void bootSkipsLockWhenEscapeFilePresent() throws Exception {
        assertFalse(AssistantBootReceiver.BootPolicy.shouldEnterLock(true, true));
        String src = readSource("AssistantBootReceiver.java");
        assertTrue("必须通过 File.exists 检查逃生标记",
                src.contains(".exists()") && src.contains("new File(ESCAPE_MARKER_PATH)"));
    }

    @Test
    public void bootDoesNothingWhenAssistantModeDisabled() {
        assertFalse(AssistantBootReceiver.BootPolicy.shouldEnterLock(false, false));
        assertFalse(AssistantBootReceiver.BootPolicy.shouldEnterLock(false, true));
    }

    private static String readSource(String name) throws Exception {
        Path root = Paths.get(System.getProperty("user.dir")).toAbsolutePath();
        while (root != null && !Files.isRegularFile(
                root.resolve("src/java/com/example/rk3288_opencv/assistant/AssistantModuleConfig.java"))) {
            root = root.getParent();
        }
        if (root == null) {
            throw new IllegalStateException("未找到 assistant 源码根目录");
        }
        Path file = root.resolve("src/java/com/example/rk3288_opencv/assistant/lock").resolve(name);
        return new String(Files.readAllBytes(file), StandardCharsets.UTF_8);
    }
}
