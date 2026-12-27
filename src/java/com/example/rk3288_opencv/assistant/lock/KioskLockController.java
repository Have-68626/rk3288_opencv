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
    public static final String REASON_LOCK_TASK_START_FAILED = "lock_task_start_failed";
    public static final String REASON_HOST_NULL = "host_null";
    private static final String TAG = "KioskLockController";

    private static volatile boolean lockScreenActive;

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
            lockScreenActive = true;
            return new Outcome(false, MODE_ACCESSIBILITY_FALLBACK, REASON_HOST_NULL, true);
        }
        if (host.isDeviceOwner()) {
            boolean packagesSet = host.setLockTaskPackages(host.packageName());
            boolean started = host.startLockTask();
            if (packagesSet && started) {
                host.setSystemBarsHidden(true);
                lockScreenActive = true;
                return new Outcome(true, MODE_DEVICE_OWNER, REASON_OK, false);
            }
            host.setSystemBarsHidden(false);
            host.requestAccessibilityFallback(REASON_LOCK_TASK_START_FAILED);
            lockScreenActive = true;
            return new Outcome(false, MODE_ACCESSIBILITY_FALLBACK, REASON_LOCK_TASK_START_FAILED, true);
        }
        host.requestAccessibilityFallback(REASON_NOT_DEVICE_OWNER);
        lockScreenActive = true;
        return new Outcome(false, MODE_ACCESSIBILITY_FALLBACK, REASON_NOT_DEVICE_OWNER, true);
    }

    public static Outcome exitLockedKiosk(Activity activity) {
        return exitLockedKiosk(new ActivityHost(activity));
    }

    public static Outcome exitLockedKiosk(Host host) {
        lockScreenActive = false;
        if (host == null) {
            return new Outcome(false, MODE_RELEASED, REASON_HOST_NULL, false);
        }
        host.setSystemBarsHidden(false);
        boolean stopped = host.stopLockTask();
        return new Outcome(false, MODE_RELEASED, stopped ? REASON_OK : REASON_LOCK_TASK_START_FAILED, false);
    }

    /** 当前是否处于锁定态（供无障碍防逃逸服务判断是否强拉回锁屏页）。 */
    public static boolean isLockScreenActive() {
        return lockScreenActive;
    }

    /** 测试与进程内同步：显式标记锁定态（默认关闭的助手模块不激活时保持 false）。 */
    public static void setLockScreenActive(boolean active) {
        lockScreenActive = active;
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
