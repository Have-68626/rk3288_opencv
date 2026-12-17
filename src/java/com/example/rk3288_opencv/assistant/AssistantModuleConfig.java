package com.example.rk3288_opencv.assistant;

import android.content.Context;
import android.content.SharedPreferences;

/**
 * 助手隔离模块总开关（A3-1，设计规格 §4.2）：显式开关 {@code assistant_mode_enabled}
 * 默认关闭（false）；关闭状态下原有视觉识别 App 行为零变化。
 * 任何读取失败（null Context / SharedPreferences 不可用）均 fail-closed 返回 false。
 */
public final class AssistantModuleConfig {

    public static final String PREFS_NAME = "assistant_mode";
    public static final String KEY_ASSISTANT_MODE_ENABLED = "assistant_mode_enabled";

    private AssistantModuleConfig() {}

    public static boolean isAssistantModeEnabled(Context context) {
        if (context == null) {
            return false;
        }
        try {
            Context app = context.getApplicationContext();
            Context target = app != null ? app : context;
            SharedPreferences prefs = target.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
            return prefs != null && prefs.getBoolean(KEY_ASSISTANT_MODE_ENABLED, false);
        } catch (RuntimeException e) {
            return false;
        }
    }

    /** 写入开关值；返回是否成功提交。 */
    public static boolean setAssistantModeEnabled(Context context, boolean enabled) {
        if (context == null) {
            return false;
        }
        try {
            Context app = context.getApplicationContext();
            Context target = app != null ? app : context;
            SharedPreferences prefs = target.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE);
            return prefs != null
                    && prefs.edit().putBoolean(KEY_ASSISTANT_MODE_ENABLED, enabled).commit();
        } catch (RuntimeException e) {
            return false;
        }
    }
}
