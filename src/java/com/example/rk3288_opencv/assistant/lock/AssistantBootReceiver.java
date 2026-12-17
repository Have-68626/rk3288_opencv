package com.example.rk3288_opencv.assistant.lock;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;

import com.example.rk3288_opencv.assistant.AssistantModuleConfig;

import java.io.File;

/**
 * 3A 开机自启锁屏（A4-2，设计规格 §6.2）：仅当助手模块总开关开启且 ADB 逃生标记文件
 * 不存在时，拉起锁屏页进入 {@code LOCKED}。绝不修改 ADB 调试端口或网络配置。
 */
public class AssistantBootReceiver extends BroadcastReceiver {

    public static final String ACTION_BOOT_COMPLETED = "android.intent.action.BOOT_COMPLETED";
    public static final String ESCAPE_MARKER_PATH = "/data/local/tmp/vf_assistant_escape";
    public static final String LOCK_ACTIVITY_CLASS_NAME =
            "com.example.rk3288_opencv.assistant.ui.AssistantLockActivity";

    /** 纯决策策略（可在 JVM 单测直接验证，不依赖 Android 运行时）。 */
    public static final class BootPolicy {
        private BootPolicy() {}

        public static boolean shouldEnterLock(boolean assistantModeEnabled, boolean escapeFilePresent) {
            return assistantModeEnabled && !escapeFilePresent;
        }
    }

    @Override
    public void onReceive(Context context, Intent intent) {
        if (context == null || intent == null) {
            return;
        }
        if (!ACTION_BOOT_COMPLETED.equals(intent.getAction())) {
            return;
        }
        boolean enabled = AssistantModuleConfig.isAssistantModeEnabled(context);
        boolean escapePresent = new File(ESCAPE_MARKER_PATH).exists();
        if (!BootPolicy.shouldEnterLock(enabled, escapePresent)) {
            return;
        }
        try {
            Intent launch = new Intent();
            launch.setClassName(context.getPackageName(), LOCK_ACTIVITY_CLASS_NAME);
            launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                    | Intent.FLAG_ACTIVITY_CLEAR_TOP
                    | Intent.FLAG_ACTIVITY_SINGLE_TOP);
            context.startActivity(launch);
        } catch (RuntimeException e) {
            Log.w("AssistantBootReceiver", "onReceive: 拉起锁屏页失败: " + e.getMessage());
        }
    }
}
