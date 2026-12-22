package com.example.rk3288_opencv.assistant.lock;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.AccessibilityServiceInfo;
import android.content.Intent;
import android.util.Log;
import android.view.accessibility.AccessibilityEvent;

import java.util.HashSet;
import java.util.Set;

/**
 * 无障碍防逃逸服务（A4-2，设计规格 §6.1/§6.2）：
 * <ul>
 *   <li>仅监听 {@code TYPE_WINDOW_STATE_CHANGED}（不读取窗口内容，零 QUERY_ALL_PACKAGES）；</li>
 *   <li>锁定态发现非本 App 前台立即拉回锁屏页（Device Owner 不可用时的降级强控）；</li>
 *   <li>解锁后台态识别 {@code spacedesk} 白名单包名，并通过可选 {@link ForegroundListener}
 *       向前台状态机转发包名与用户交互心跳。</li>
 * </ul>
 */
public class AssistantLockAccessibilityService extends AccessibilityService {

    public static final Set<String> DEFAULT_MIRROR_WHITELIST_PACKAGES;
    private static final String TAG = "AssistantLockA11y";

    static {
        Set<String> set = new HashSet<String>();
        set.add("ph.spacedesk.beta");
        DEFAULT_MIRROR_WHITELIST_PACKAGES = java.util.Collections.unmodifiableSet(set);
    }

    /** 可选前台包名监听器（由 UI 侧注册以驱动 DeviceLockStateMachine）。 */
    public interface ForegroundListener {
        void onForegroundPackage(String packageName, boolean mirrorWhitelisted);
    }

    private static volatile ForegroundListener foregroundListener;
    private volatile String lastForegroundPackage = "";

    /** 纯策略：锁定态且前台不是本 App 时是否需要强拉回锁屏页。 */
    public static final class AccessibilityPolicy {
        private AccessibilityPolicy() {}

        public static boolean shouldPullBack(boolean lockScreenActive, String ownPackage,
                                              String foregroundPackage) {
            if (!lockScreenActive) {
                return false;
            }
            if (foregroundPackage == null || foregroundPackage.isEmpty()) {
                return false;
            }
            return ownPackage == null || !foregroundPackage.equals(ownPackage);
        }

        public static boolean isMirrorWhitelistPackage(String foregroundPackage, Set<String> whitelist) {
            return foregroundPackage != null
                    && whitelist != null
                    && whitelist.contains(foregroundPackage);
        }
    }

    public static void setForegroundListener(ForegroundListener listener) {
        foregroundListener = listener;
    }

    public String getLastForegroundPackage() {
        return lastForegroundPackage;
    }

    @Override
    protected void onServiceConnected() {
        super.onServiceConnected();
        try {
            AccessibilityServiceInfo info = getServiceInfo();
            if (info != null) {
                info.eventTypes = AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED;
                info.feedbackType = AccessibilityServiceInfo.FEEDBACK_GENERIC;
                info.notificationTimeout = 100L;
                setServiceInfo(info);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "onServiceConnected: 配置无障碍服务信息失败: " + e.getMessage());
        }
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event) {
        if (event == null || event.getEventType() != AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED) {
            return;
        }
        CharSequence pkgSeq = event.getPackageName();
        String pkg = pkgSeq == null ? "" : pkgSeq.toString();
        handleForegroundPackage(pkg);
    }

    private void handleForegroundPackage(String pkg) {
        if (pkg == null || pkg.isEmpty()) {
            return;
        }
        String own = getPackageName();
        if (own != null && own.equals(pkg)) {
            // 自身窗口切换不是切后台，仅记录最近包名且不转发给前台监听器。
            lastForegroundPackage = pkg;
            return;
        }
        if (!AccessibilityPolicy.shouldPullBack(KioskLockController.isLockScreenActive(), own, pkg)) {
            lastForegroundPackage = pkg;
            boolean mirror = AccessibilityPolicy.isMirrorWhitelistPackage(pkg, DEFAULT_MIRROR_WHITELIST_PACKAGES);
            ForegroundListener listener = foregroundListener;
            if (listener != null) {
                listener.onForegroundPackage(pkg, mirror);
            }
            return;
        }
        pullBackToLockScreen();
    }

    private void pullBackToLockScreen() {
        try {
            Intent lock = new Intent();
            lock.setClassName(getPackageName(), AssistantBootReceiver.LOCK_ACTIVITY_CLASS_NAME);
            lock.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                    | Intent.FLAG_ACTIVITY_CLEAR_TOP
                    | Intent.FLAG_ACTIVITY_SINGLE_TOP);
            startActivity(lock);
        } catch (RuntimeException e) {
            Log.w(TAG, "pullBack: 拉回锁屏页失败: " + e.getMessage());
        }
    }

    @Override
    public void onInterrupt() {
        // 无需处理中断；保持空实现以满足 AccessibilityService 契约。
    }
}
