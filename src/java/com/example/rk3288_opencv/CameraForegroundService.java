package com.example.rk3288_opencv;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;

import androidx.annotation.Nullable;
import androidx.core.content.ContextCompat;
import androidx.lifecycle.Lifecycle;
import androidx.lifecycle.LifecycleOwner;
import androidx.lifecycle.LifecycleRegistry;

/**
 * M4-5：相机采集前台服务。
 *
 * <p>职责边界：
 * <ul>
 *   <li>以 {@code camera|dataSync} 前台服务类型保活进程，使 Activity 退后台/熄屏后
 *       {@code ImageAnalysis}、Engine 与 RTMP 推流继续运行；</li>
 *   <li>向 CameraX 提供**长生命周期**的 {@link LifecycleOwner}：它常驻 STARTED，
 *       不随 Activity 的 ON_STOP 解绑采集（{@code bindToLifecycle} 的宿主由此从 Activity 迁出）；</li>
 *   <li>通知栏提供「恢复显示 / 停止运行」Action；「停止运行」通过静态委托回调
 *       {@code MainActivity.stopMonitoring()}（同进程，Activity 未销毁时始终有效）。</li>
 * </ul>
 *
 * <p>不引入 {@code androidx.lifecycle:lifecycle-service} 依赖：自定义 LifecycleOwner
 * 只需 {@code lifecycle-runtime} 的 {@link LifecycleRegistry}，已随 CameraX 的
 * lifecycle 组件进入编译类路径。
 */
public class CameraForegroundService extends Service implements LifecycleOwner {

    static final String ACTION_START = "com.example.rk3288_opencv.action.CAMERA_SERVICE_START";
    static final String ACTION_STOP = "com.example.rk3288_opencv.action.CAMERA_SERVICE_STOP";

    private static final String CHANNEL_ID = "rk3288_camera_capture";
    private static final int NOTIFICATION_ID = 2202;

    private static volatile Runnable stopMonitoringDelegate;
    private final Handler mainHandler = new Handler(Looper.getMainLooper());

    /**
     * 延迟持有的相机采集 LifecycleOwner：只在真正需要绑定 CameraX 时初始化，
     * 避免纯 JVM 单测仅引用外层策略类时触发 LifecycleRegistry 的主线程依赖。
     */
    private static final class LifecycleHolder {
        static final CaptureLifecycleOwner OWNER = new CaptureLifecycleOwner();
    }

    private static final class CaptureLifecycleOwner implements LifecycleOwner {
        private final LifecycleRegistry registry;

        CaptureLifecycleOwner() {
            registry = new LifecycleRegistry(this);
            // 常驻 STARTED：CameraX 的 ImageAnalysis 只在宿主 >= STARTED 时采集；
            // 显式 stop() 仍会 clearAnalyzer + unbindAll，语义不受影响。
            registry.setCurrentState(Lifecycle.State.STARTED);
        }

        @Override
        public Lifecycle getLifecycle() {
            return registry;
        }
    }

    /** CameraX 绑定的长生命周期宿主（进程内单例，主线程首次访问时创建）。 */
    public static LifecycleOwner captureLifecycle() {
        return LifecycleHolder.OWNER;
    }

    /** 注册「停止运行」通知 Action 的同进程回调；MainActivity 创建/销毁时成对设置/清除。 */
    public static void setStopDelegate(@Nullable Runnable delegate) {
        stopMonitoringDelegate = delegate;
    }

    public static void start(Context context) {
        try {
            Intent intent = new Intent(context.getApplicationContext(), CameraForegroundService.class);
            intent.setAction(ACTION_START);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                context.startForegroundService(intent);
            } else {
                context.startService(intent);
            }
        } catch (Throwable t) {
            AppLog.w("CameraForegroundService", "start", "前台服务启动失败: " + t.getMessage());
        }
    }

    public static void stop(Context context) {
        try {
            // stopService 只触发 onDestroy，不经过 ACTION_STOP 委托，避免「停止监控 → 停服务 →
            // 委托再次 stopMonitoring」的递归。通知栏「停止运行」仍走 ACTION_STOP。
            context.getApplicationContext().stopService(
                    new Intent(context.getApplicationContext(), CameraForegroundService.class));
        } catch (Throwable t) {
            AppLog.w("CameraForegroundService", "stop", "前台服务停止请求失败: " + t.getMessage());
        }
    }

    @Override
    public Lifecycle getLifecycle() {
        return captureLifecycle().getLifecycle();
    }

    @Override
    public void onCreate() {
        AppLog.enter("CameraForegroundService", "onCreate");
        super.onCreate();
        ensureNotificationChannel();
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        enterForegroundSafely();
        String action = intent == null ? null : intent.getAction();
        if (ACTION_STOP.equals(action)) {
            final Runnable delegate = stopMonitoringDelegate;
            if (delegate != null) {
                mainHandler.post(delegate);
            }
            stopSelf();
            return START_NOT_STICKY;
        }
        // 进程被杀后不自动复活无 Activity/Engine/采集的僵尸通知服务，应由用户重新启动应用。
        return START_NOT_STICKY;
    }

    private void enterForegroundSafely() {
        try {
            Notification notification = buildNotification();
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                int type = ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC;
                if (ContextCompat.checkSelfPermission(this, android.Manifest.permission.CAMERA)
                        == PackageManager.PERMISSION_GRANTED) {
                    type |= ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA;
                }
                startForeground(NOTIFICATION_ID, notification, type);
            } else {
                startForeground(NOTIFICATION_ID, notification);
            }
        } catch (Throwable t) {
            // API 34 下类型/权限不匹配会抛 SecurityException；这里必须可见而不是静默吞掉。
            AppLog.e("CameraForegroundService", "enterForeground", "前台服务启动失败: " + t.getMessage(), t);
        }
    }

    private void ensureNotificationChannel() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) return;
        try {
            NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
            if (nm == null || nm.getNotificationChannel(CHANNEL_ID) != null) return;
            NotificationChannel channel = new NotificationChannel(
                    CHANNEL_ID,
                    "相机后台采集",
                    NotificationManager.IMPORTANCE_LOW);
            channel.setShowBadge(false);
            nm.createNotificationChannel(channel);
        } catch (Throwable ignored) {
        }
    }

    private Notification buildNotification() {
        Intent open = new Intent(this, MainActivity.class);
        open.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        int piFlags = PendingIntent.FLAG_UPDATE_CURRENT;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) piFlags |= PendingIntent.FLAG_IMMUTABLE;
        PendingIntent openPi = PendingIntent.getActivity(this, 0, open, piFlags);

        Intent stop = new Intent(this, CameraForegroundService.class);
        stop.setAction(ACTION_STOP);
        PendingIntent stopPi = PendingIntent.getService(this, 1, stop, piFlags);

        Notification.Builder builder = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);
        builder.setContentTitle("RK3288 相机后台运行中")
                .setContentText("采集、识别与推流持续运行；可在通知栏恢复显示或停止运行")
                .setSmallIcon(android.R.drawable.stat_notify_more)
                .setContentIntent(openPi)
                .setOngoing(true)
                .addAction(android.R.drawable.ic_menu_view, "恢复显示", openPi)
                .addAction(android.R.drawable.ic_menu_close_clear_cancel, "停止运行", stopPi);
        return builder.build();
    }

    @Override
    public void onDestroy() {
        AppLog.enter("CameraForegroundService", "onDestroy");
        try {
            stopForeground(true);
        } catch (Throwable ignored) {
        }
        super.onDestroy();
    }

    @Nullable
    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    // ==================== 可单测的纯决策策略 ====================

    /**
     * 后台运行/隐藏预览决策（纯函数，供 {@code CameraForegroundServiceTest} 直测）。
     * 与 Activity 状态解耦，避免测试构造 {@code MainActivity} 或 Android 运行时。
     */
    public static final class BackgroundPolicy {
        private BackgroundPolicy() {}

        /** Activity 进入 onStop 时是否仍应按原策略停止监控。 */
        public static boolean shouldStopMonitoringOnActivityStop(boolean backgroundRunEnabled) {
            return !backgroundRunEnabled;
        }

        /** Activity 进入 onPause 时是否应释放采集会话（后台运行开启时保留采集）。 */
        public static boolean shouldReleaseCameraOnPause(boolean backgroundRunEnabled) {
            return !backgroundRunEnabled;
        }

        /** 是否应停止 UI 预览帧循环（隐藏预览，或后台运行且 Activity 已停止）。 */
        public static boolean shouldPrunePreviewUpdater(boolean backgroundRunEnabled,
                                                        boolean activityStopped,
                                                        boolean hiddenPreviewEnabled) {
            return hiddenPreviewEnabled || (backgroundRunEnabled && activityStopped);
        }
    }

    /**
     * 隐藏预览遮蔽策略：隐藏时两条预览路径全部不可见、识别面板清空/隐藏、
     * 状态栏只保留通用「后台隐身运行中」文案，并按偏好设置 FLAG_SECURE；
     * RTMP 叠加消费端是否活跃只取决于推流本身，与是否隐藏预览无关。
     */
    public static final class HiddenPreviewPolicy {
        private HiddenPreviewPolicy() {}

        public static final String MASKED_STATUS_TEXT = "后台隐身运行中";

        public interface Ui {
            void setPreviewVisible(boolean visible);

            void setRecognitionPanelVisible(boolean visible);

            void setOverlayVisible(boolean visible);

            void setStatusText(String text);

            void setFlagSecure(boolean enabled);
        }

        public static void apply(boolean hidden,
                                 boolean flagSecureEnabled,
                                 String normalStatusText,
                                 @Nullable Ui ui) {
            if (ui == null) return;
            ui.setPreviewVisible(!hidden);
            ui.setRecognitionPanelVisible(!hidden);
            ui.setOverlayVisible(!hidden);
            ui.setStatusText(hidden
                    ? MASKED_STATUS_TEXT
                    : (normalStatusText == null ? "" : normalStatusText));
            ui.setFlagSecure(hidden && flagSecureEnabled);
        }

        /** RTMP 推流活跃期间，隐藏预览不得关闭带框叠加帧的消费端。 */
        public static boolean isRtmpOverlayConsumerActive(boolean rtmpPushActive) {
            return rtmpPushActive;
        }
    }
}
