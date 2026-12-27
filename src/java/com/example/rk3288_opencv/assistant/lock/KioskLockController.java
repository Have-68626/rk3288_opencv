package com.example.rk3288_opencv.assistant.lock;

import android.app.Activity;
import android.app.admin.DevicePolicyManager;
import android.content.ComponentName;
import android.content.Context;
import android.os.Build;
import android.util.Log;
import android.view.View;
import android.view.Window;
import android.view.WindowInsetsController;

import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * 桌面助手 Kiosk 锁定控制器（A4-2，设计规格 §6.1）：
 * <ul>
 *   <li>Device Owner 主路径：{@code setLockTaskPackages} + {@code startLockTask()} + 隐藏系统栏；</li>
 *   <li>非 Device Owner 降级路径：不崩溃，记录原因并交由无障碍强拉回模式；</li>
 *   <li>退出时 {@code stopLockTask()} 完整释放回工控机原有桌面与应用列表并恢复系统栏。</li>
 * </ul>
 */
public final class KioskLockController {

    public static final String MODE_DEVICE_OWNER = "device_owner_lock_task";
    public static final String MODE_ACCESSIBILITY_FALLBACK = "accessibility_fallback";
    public static final String MODE_RELEASED = "released";
    public static final String REASON_OK = "ok";
    public static final String REASON_NOT_DEVICE_OWNER = "not_device_owner";
    public static final String REASON_LOCK_TASK_PACKAGES_FAILED = "lock_task_packages_failed";
    public static final String REASON_LOCK_TASK_START_FAILED = "lock_task_start_failed";
    public static final String REASON_HOST_NULL = "host_null";
    private static final String TAG = "KioskLockController";

    // 锁屏活跃态改用实例令牌引用计数：锁屏页走 onCreate→onDestroy 重叠切换时，
    // 旧实例销毁只释放自己的令牌，不会误清掉新实例仍在展示的锁屏标记。
    // value=true 表示由控制器拉起前预登记、尚未被锁屏页接管的 pending 令牌；锁屏页接管时
    // 转为 false（或直接移除）。无障碍拉回等并发拉起可能覆盖携带令牌的 Intent，此时无
    // extra 的新实例必须认领 pending 令牌，绝不能凭空再 acquire 一个造成泄漏。
    private static final Map<Long, Boolean> activeLockScreenTokens =
            new LinkedHashMap<Long, Boolean>();
    private static long nextLockScreenToken;

    private KioskLockController() {}

    /** 与 Android 框架解耦的宿主接口，便于纯 JVM 单测驱动并避免依赖真实 Activity。 */
    public interface Host {
        String packageName();

        boolean isDeviceOwner();

        boolean setLockTaskPackages(String... packages);

        boolean startLockTask();

        boolean stopLockTask();

        void setSystemBarsHidden(boolean hidden);

        void requestAccessibilityFallback(String reason);
    }

    public static final class Outcome {
        public final boolean kioskActive;
        public final String mode;
        public final String reason;
        public final boolean accessibilityFallback;

        Outcome(boolean kioskActive, String mode, String reason, boolean accessibilityFallback) {
            this.kioskActive = kioskActive;
            this.mode = mode;
            this.reason = reason;
            this.accessibilityFallback = accessibilityFallback;
        }
    }

    public static Outcome enterLockedKiosk(Activity activity) {
        return enterLockedKiosk(new ActivityHost(activity));
    }

    public static Outcome enterLockedKiosk(Host host) {
        if (host == null) {
            return new Outcome(false, MODE_ACCESSIBILITY_FALLBACK, REASON_HOST_NULL, true);
        }
        if (host.isDeviceOwner()) {
            boolean packagesSet = host.setLockTaskPackages(host.packageName());
            if (!packagesSet) {
                // Lock Task 白名单设置失败时 startLockTask 只会立刻失败或抛出异常，
                // 必须直接降级到无障碍强拉回并恢复系统栏。
                host.setSystemBarsHidden(false);
                host.requestAccessibilityFallback(REASON_LOCK_TASK_PACKAGES_FAILED);
                return new Outcome(false, MODE_ACCESSIBILITY_FALLBACK,
                        REASON_LOCK_TASK_PACKAGES_FAILED, true);
            }
            boolean started = host.startLockTask();
            if (started) {
                host.setSystemBarsHidden(true);
                return new Outcome(true, MODE_DEVICE_OWNER, REASON_OK, false);
            }
            host.setSystemBarsHidden(false);
            host.requestAccessibilityFallback(REASON_LOCK_TASK_START_FAILED);
            return new Outcome(false, MODE_ACCESSIBILITY_FALLBACK, REASON_LOCK_TASK_START_FAILED, true);
        }
        host.requestAccessibilityFallback(REASON_NOT_DEVICE_OWNER);
        return new Outcome(false, MODE_ACCESSIBILITY_FALLBACK, REASON_NOT_DEVICE_OWNER, true);
    }

    public static Outcome exitLockedKiosk(Activity activity) {
        return exitLockedKiosk(new ActivityHost(activity));
    }

    public static Outcome exitLockedKiosk(Host host) {
        if (host == null) {
            return new Outcome(false, MODE_RELEASED, REASON_HOST_NULL, false);
        }
        host.setSystemBarsHidden(false);
        boolean stopped = host.stopLockTask();
        return new Outcome(false, MODE_RELEASED, stopped ? REASON_OK : REASON_LOCK_TASK_START_FAILED, false);
    }

    /** 当前是否处于锁定态（供无障碍防逃逸服务判断是否强拉回锁屏页）。 */
    public static synchronized boolean isLockScreenActive() {
        return !activeLockScreenTokens.isEmpty();
    }

    /** 登记一个活跃锁屏实例并返回唯一令牌（token 从 1 起递增，绝不返回 0）。 */
    public static synchronized long acquireLockScreenActive() {
        return acquireLockScreenToken(false);
    }

    /** 控制器拉起锁屏页前预登记 pending 令牌；锁屏页（无论 Intent 是否仍携带 extra）接管它。 */
    public static synchronized long acquirePendingLockScreenActive() {
        return acquireLockScreenToken(true);
    }

    private static long acquireLockScreenToken(boolean pending) {
        long token = ++nextLockScreenToken;
        if (token == 0L) {
            token = ++nextLockScreenToken;
        }
        activeLockScreenTokens.put(token, Boolean.valueOf(pending));
        return token;
    }

    /**
     * 认领一个尚未被接管的 pending 令牌并转为普通活跃令牌；没有则返回 0。
     * 供未携带 extra 令牌（如无障碍拉回覆盖了控制器 Intent）的新锁屏实例使用。
     */
    public static synchronized long claimPendingLockScreenActive() {
        Long latestPending = null;
        for (Map.Entry<Long, Boolean> entry : activeLockScreenTokens.entrySet()) {
            if (Boolean.TRUE.equals(entry.getValue())) {
                latestPending = entry.getKey();
            }
        }
        if (latestPending == null) {
            return 0L;
        }
        // 存在多个 pending 时只认领最新一次拉起的令牌，其余被覆盖的旧 pending 一并回收。
        Iterator<Map.Entry<Long, Boolean>> it = activeLockScreenTokens.entrySet().iterator();
        while (it.hasNext()) {
            Map.Entry<Long, Boolean> entry = it.next();
            if (Boolean.TRUE.equals(entry.getValue()) && !entry.getKey().equals(latestPending)) {
                it.remove();
            }
        }
        activeLockScreenTokens.put(latestPending, Boolean.FALSE);
        return latestPending;
    }

    /** 把指定活跃令牌标记为已接管（清除 pending 标记）；令牌不存在时返回 false。 */
    public static synchronized boolean confirmLockScreenActive(long token) {
        if (!activeLockScreenTokens.containsKey(token)) {
            return false;
        }
        activeLockScreenTokens.put(token, Boolean.FALSE);
        return true;
    }

    /** 仅释放对应实例自己的令牌；重复释放或未知 token 无副作用。 */
    public static synchronized void releaseLockScreenActive(long token) {
        activeLockScreenTokens.remove(token);
    }

    public static synchronized boolean isLockScreenTokenActive(long token) {
        return activeLockScreenTokens.containsKey(token);
    }

    public static synchronized int activeLockScreenCount() {
        return activeLockScreenTokens.size();
    }

    /** 仅测试用：清空进程内锁屏令牌集合，避免用例相互污染。 */
    static synchronized void resetLockScreenActiveForTesting() {
        activeLockScreenTokens.clear();
    }

    /** 生产宿主：委托 Activity / DevicePolicyManager 真实 API，所有失败均安全降级不抛异常。 */
    static final class ActivityHost implements Host {
        private final Activity activity;

        ActivityHost(Activity activity) {
            this.activity = activity;
        }

        @Override
        public String packageName() {
            return activity == null ? "" : String.valueOf(activity.getPackageName());
        }

        @Override
        public boolean isDeviceOwner() {
            if (activity == null) {
                return false;
            }
            try {
                if (Build.VERSION.SDK_INT < Build.VERSION_CODES.LOLLIPOP) {
                    return false;
                }
                DevicePolicyManager dpm = (DevicePolicyManager) activity.getSystemService(
                        Context.DEVICE_POLICY_SERVICE);
                return dpm != null && dpm.isDeviceOwnerApp(packageName());
            } catch (RuntimeException e) {
                Log.w(TAG, "isDeviceOwner: 查询 Device Owner 失败: " + e.getMessage());
                return false;
            }
        }

        @Override
        public boolean setLockTaskPackages(String... packages) {
            if (activity == null) {
                return false;
            }
            try {
                DevicePolicyManager dpm = (DevicePolicyManager) activity.getSystemService(
                        Context.DEVICE_POLICY_SERVICE);
                if (dpm == null) {
                    return false;
                }
                ComponentName admin = new ComponentName(activity, AssistantDeviceAdminReceiver.class);
                dpm.setLockTaskPackages(admin, packages);
                return true;
            } catch (RuntimeException e) {
                Log.w(TAG, "setLockTaskPackages: 设置 Lock Task 白名单失败: " + e.getMessage());
                return false;
            }
        }

        @Override
        public boolean startLockTask() {
            if (activity == null) {
                return false;
            }
            try {
                activity.startLockTask();
                return true;
            } catch (RuntimeException e) {
                Log.w(TAG, "startLockTask: 进入 Lock Task 失败: " + e.getMessage());
                return false;
            }
        }

        @Override
        public boolean stopLockTask() {
            if (activity == null) {
                return false;
            }
            try {
                activity.stopLockTask();
                return true;
            } catch (RuntimeException e) {
                Log.w(TAG, "stopLockTask: 退出 Lock Task 失败: " + e.getMessage());
                return false;
            }
        }

        @Override
        @SuppressWarnings("deprecation")
        public void setSystemBarsHidden(boolean hidden) {
            if (activity == null) {
                return;
            }
            try {
                Window window = activity.getWindow();
                if (window == null) {
                    return;
                }
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    WindowInsetsController controller = window.getInsetsController();
                    if (controller != null) {
                        if (hidden) {
                            controller.hide(android.view.WindowInsets.Type.systemBars());
                            controller.setSystemBarsBehavior(
                                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                        } else {
                            controller.show(android.view.WindowInsets.Type.systemBars());
                        }
                    }
                } else {
                    View decor = window.getDecorView();
                    if (decor != null) {
                        if (hidden) {
                            decor.setSystemUiVisibility(
                                    View.SYSTEM_UI_FLAG_FULLSCREEN
                                            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                                            | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                                            | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
                        } else {
                            decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_VISIBLE);
                        }
                    }
                }
            } catch (RuntimeException e) {
                Log.w(TAG, "setSystemBarsHidden: 切换系统栏失败: " + e.getMessage());
            }
        }

        @Override
        public void requestAccessibilityFallback(String reason) {
            Log.w(TAG, "fallback: 非 Device Owner，降级为无障碍强拉回模式，原因: " + reason);
        }
    }
}
