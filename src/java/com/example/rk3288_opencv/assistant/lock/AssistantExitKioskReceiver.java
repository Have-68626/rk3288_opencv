package com.example.rk3288_opencv.assistant.lock;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;

import java.io.File;

/**
 * 运行时 EXIT_KIOSK 逃生广播接收器：仅在锁屏页存活期间动态注册，校验逃生标记与锁定态后
 * 通过回调交由 AssistantLockActivity 执行退出；绝不自行拉起新 Activity。
 */
public class AssistantExitKioskReceiver extends BroadcastReceiver {

    public static final String ACTION_EXIT_KIOSK =
            "com.example.rk3288_opencv.assistant.action.EXIT_KIOSK";
    public static final String EXTRA_REASON = "reason";
    public static final int MAX_REASON_LENGTH = 64;

    private static final String TAG = "AssistantExitKiosk";

    /** 退出请求回调；由锁屏 Activity 注入以在当前实例内释放 Lock Task。 */
    public interface ExitCallback {
        void onExitRequested(String reason);
    }

    /** 纯 JVM 可测策略：仅 action 匹配、逃生标记存在且锁定态为 true 时放行。 */
    public static final class ExitPolicy {
        private ExitPolicy() {}

        public static boolean shouldExit(String action, boolean escapeMarkerPresent,
                                         boolean lockScreenActive) {
            return ACTION_EXIT_KIOSK.equals(action) && escapeMarkerPresent && lockScreenActive;
        }
    }

    private final ExitCallback callback;

    public AssistantExitKioskReceiver(ExitCallback callback) {
        this.callback = callback;
    }

    @Override
    public void onReceive(Context context, Intent intent) {
        if (intent == null) {
            Log.w(TAG, "audit exit_kiosk_ignored reason=null_intent");
            return;
        }
        boolean markerPresent = new File(AssistantBootReceiver.ESCAPE_MARKER_PATH).exists();
        boolean lockScreenActive = KioskLockController.isLockScreenActive();
        String rawReason = intent.getStringExtra(EXTRA_REASON);
        boolean accepted = dispatchIfAllowed(intent.getAction(), markerPresent, lockScreenActive,
                rawReason, callback);
        if (accepted) {
            Log.i(TAG, "audit exit_kiosk_accepted reason=" + sanitizeReason(rawReason));
        } else {
            Log.w(TAG, "audit exit_kiosk_ignored action_match="
                    + ACTION_EXIT_KIOSK.equals(intent.getAction())
                    + " marker=" + markerPresent
                    + " lock_screen_active=" + lockScreenActive
                    + " reason=" + sanitizeReason(rawReason));
        }
    }

    static boolean dispatchIfAllowed(String action, boolean escapeMarkerPresent,
                                     boolean lockScreenActive, String rawReason,
                                     ExitCallback callback) {
        if (!ExitPolicy.shouldExit(action, escapeMarkerPresent, lockScreenActive) || callback == null) {
            return false;
        }
        callback.onExitRequested(sanitizeReason(rawReason));
        return true;
    }

    static String sanitizeReason(String rawReason) {
        if (rawReason == null) {
            return "unspecified";
        }
        StringBuilder sb = new StringBuilder(rawReason.length());
        for (int i = 0; i < rawReason.length(); i++) {
            char c = rawReason.charAt(i);
            if (c < 0x20 || c == 0x7F) {
                if (sb.length() > 0 && sb.charAt(sb.length() - 1) != ' ') {
                    sb.append(' ');
                }
            } else {
                sb.append(c);
            }
        }
        String cleaned = sb.toString().trim();
        if (cleaned.isEmpty()) {
            return "unspecified";
        }
        if (cleaned.length() > MAX_REASON_LENGTH) {
            cleaned = cleaned.substring(0, MAX_REASON_LENGTH).trim();
        }
        return cleaned;
    }
}
