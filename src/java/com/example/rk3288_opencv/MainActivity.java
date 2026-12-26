package com.example.rk3288_opencv;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.app.ActivityManager;
import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.hardware.usb.UsbManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.Looper;
import android.os.SystemClock;
import android.provider.Settings;
import android.animation.ValueAnimator;
import android.view.GestureDetector;
import android.view.Gravity;
import android.view.LayoutInflater;
import android.view.MotionEvent;
import android.view.View;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.view.animation.LinearInterpolator;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CompoundButton;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.RadioGroup;
import android.widget.Spinner;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;
import android.database.Cursor;
import android.provider.OpenableColumns;
import android.app.ProgressDialog;
import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.appcompat.app.AppCompatActivity;
import androidx.core.app.ActivityCompat;
import androidx.core.content.ContextCompat;
import androidx.core.content.FileProvider;
import androidx.recyclerview.widget.LinearLayoutManager;
import androidx.recyclerview.widget.RecyclerView;
import androidx.window.layout.WindowMetrics;
import androidx.window.layout.WindowMetricsCalculator;
import com.google.android.material.floatingactionbutton.FloatingActionButton;
import com.example.rk3288_opencv.assistant.AssistantModuleConfig;
import com.example.rk3288_opencv.assistant.lock.AssistantFaceRecognitionBridge;
import com.example.rk3288_opencv.assistant.ui.AssistantLockActivity;
import com.example.rk3288_opencv.assistant.ui.AssistantUiPresenter;
import android.provider.MediaStore;
import android.media.MediaMetadataRetriever;
import android.util.Range;
import android.util.Size;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.ThreadFactory;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;

import androidx.lifecycle.ViewModelProvider;

public class MainActivity extends AppCompatActivity implements CaptureObserver {

    // Load native library
    static {
        System.loadLibrary("native-lib");
    }

    private static final String PREFS_NAME = "RK3288_Prefs";
    private static final String PREF_CAMERA_ID = "pref_camera_id";
    private static final String PREF_EVENTS_VISIBLE = "pref_events_visible";
    private static final String PREF_CAPTURE_AUTO = "pref_capture_auto";
    private static final String PREF_CAPTURE_SCHEME = "pref_capture_scheme";
    private static final String PREF_LAST_PREFLIGHT = "pref_last_preflight";
    private static final String PREF_OVERLAY_ENABLED = "pref_overlay_enabled";
    private static final String PREF_OVERLAY_RUNNING = "pref_overlay_running";
    // M4-5：正式后台运行与隐藏预览偏好（持久化；隐藏预览遮蔽识别文字见 CameraForegroundService.HiddenPreviewPolicy）。
    private static final String PREF_BACKGROUND_RUN_ENABLED = "pref_background_run_enabled";
    private static final String PREF_HIDDEN_PREVIEW_ENABLED = "pref_hidden_preview_enabled";
    private static final String PREF_HIDDEN_PREVIEW_FLAG_SECURE = "pref_hidden_preview_flag_secure";
    private static final String PREF_FLIP_X_PREFIX = "pref_flip_x_";
    private static final String PREF_FLIP_Y_PREFIX = "pref_flip_y_";
    private static final String PREF_ACCEL_OPENCL = "pref_accel_opencl";
    private static final String PREF_ACCEL_LIBYUV = "pref_accel_libyuv";
    private static final String PREF_ACCEL_MPP = "pref_accel_mpp";
    private static final String PREF_ACCEL_QUALCOMM = "pref_accel_qualcomm";
    private static final String PREF_DETECTION_THROTTLE_MODE = "pref_detection_throttle_mode";
    private static final String PREF_DETECTION_INTERVAL_MS = "pref_detection_interval_ms";
    private static final String PREF_INFERENCE_THROTTLE_MODE = "pref_inference_throttle_mode";
    private static final String PREF_INFERENCE_INTERVAL_MS = "pref_inference_interval_ms";
    /**
     * 【历史】任务18 的 personId → 显示名明文映射前缀。**任务 B 起不再写入**。
     *
     * <p>前缀与「检测/清除」策略见 {@link LegacyDisplayNames}（那边有完整的保护边界说明）。
     * 保护边界摘要：注册表（`face_registry_v1.dat`）只存 userId 等元数据、**不含显示名**；
     * 显示名自任务 B 起由 {@link PersonDisplayNameStore} **加密**存于 `files/face_names/`；
     * 模板向量加密存于 `files/face_templates/`。另注：`userId` 本身是**可逆 hex 编码**（非加密），
     * 故**不得**宣称「人员 PII 全部加密」。
     */
    private static final String PREF_PERSON_NAME_PREFIX = LegacyDisplayNames.PREF_PREFIX;

    /** 任务 B：旧明文显示名是否已迁移完毕（迁移成功才置位；失败保留原值下次重试）。 */
    private static final String PREF_NAME_MIGRATED = "pref_person_name_migrated_v1";
    private static final String TAG = "MainActivity";

    /** Sentinel: no real camera device, external frame input only */
    private static final String NO_CAMERA_ID = null;

    private static final int DETECTION_INTERVAL_DEFAULT_MS = 150;
    private static final int DETECTION_INTERVAL_MIN_MS = 80;
    private static final int DETECTION_INTERVAL_MAX_MS = 500;

    private static final int INFERENCE_INTERVAL_DEFAULT_MS = 650;
    private static final int INFERENCE_INTERVAL_MIN_MS = 80;
    private static final int INFERENCE_INTERVAL_MAX_MS = 2000;

    // 任务15：模型来源与加速能力状态的刷新间隔（低频，避免逐帧查询 JNI）。
    // FPS/CAP/LAT/CPU/MEM 仍沿用各自的 500ms 节流，不受此常量影响。
    private static final long RUNTIME_STATUS_REFRESH_INTERVAL_MS = 2000L;
    // 标准 Gradle 构建在 app/build.gradle 显式传入 -DRK_ENABLE_LIBYUV=OFF，
    // 因此 libyuv 在编译期即被禁用（compiled=false），不能仅凭 requested 标为生效。
    private static final boolean LIBYUV_COMPILED_IN_BUILD = false;

    private ImageView monitorView;
    private SurfaceView previewSurface;
    private TextView tvFps, tvCpu, tvMemory, tvStatus, tvOverlayStatus;
    private TextView tvLatency;
    private TextView tvCaptureStrategyInfo;
    private TextView tvDiagnostics;
    // 任务15：模型来源/加速能力状态缓存文本与上次刷新时间（低频刷新，事件驱动 + 2s 节流）。
    private String runtimeCapabilityText = "";
    private long lastRuntimeStatusRefreshMs = 0L;
    // 模型状态刷新的「在途门 + 单调序号」随 Task 2.1a 迁入 EnrollmentAndModelUiController
    //（两处触发点——状态区刷新与周期快照刷新——现在都经控制器提交，门因此唯一）。

    private View recognitionTitle;
    private Button btnStartStop, btnViewLogs;
    private Button btnNavPlayback, btnNavSettings, btnNavAbout;
    private Button btnExit;
    private Button btnHotRestart;
    private RadioGroup rgMode;
    private Switch switchCaptureAuto;
    private RadioGroup rgCaptureScheme;
    private RadioGroup rgDetectionThrottle;
    private RadioGroup rgInferenceThrottle;
    private Spinner spinnerCameras;
    private Switch switchFlipX;
    private Switch switchFlipY;
    private Switch switchAccelOpenCL;
    private Switch switchAccelMpp;
    private Switch switchAccelQualcomm;
    private Switch switchOverlay;
    // M4-5：后台运行 / 隐藏预览 / 防截屏三个开关。
    private Switch switchBackgroundRun;
    private Button assistantEntryButton;
    private Switch switchHiddenPreview;
    private Switch switchHiddenPreviewFlagSecure;
    private boolean backgroundRunEnabled = false;
    private boolean hiddenPreviewEnabled = false;
    private boolean hiddenPreviewFlagSecure = false;
    // 预览帧循环是否在跑（隐藏预览/后台停止时剪枝，恢复时重新投递，防重复循环）。
    private volatile boolean frameUpdaterRunning = false;
    // 隐藏预览遮蔽恢复时用的最近一次正常状态文案与 RTMP 叠加可见性语义。
    private String lastMonitoringStatusText = "Status: Stopped";
    private boolean lastOverlaySemanticVisible = false;
    private View panelSettings;
    private View videoWrapper;
    private EditText etDetectionIntervalMs;
    private TextView tvDetectionIntervalEffective;
    private EditText etInferenceIntervalMs;
    private TextView tvInferenceIntervalEffective;
    private EditText etMockUrl;
    private Button btnSetMockUrl;
    private EditText etRtmpUrl;
    private Button btnPushRtmp;
    private Button btnStopRtmp;
    /** Task 2.1b：RTMP 推流状态/相机输入/UI 统计迁入协调器（见 RtmpStreamCoordinator）。 */
    private final RtmpStreamCoordinator rtmpStream = new RtmpStreamCoordinator(new RtmpStreamCoordinator.Host() {
        @Override public boolean isFinishing() { return MainActivity.this.isFinishing(); }
        @Override public boolean isDestroyed() { return MainActivity.this.isDestroyed(); }
        @Override public void runOnUiThread(Runnable callback) { MainActivity.this.runOnUiThread(callback); }
        @Override public void showToast(String message, boolean longDuration) {
            Toast.makeText(MainActivity.this, message,
                    longDuration ? Toast.LENGTH_LONG : Toast.LENGTH_SHORT).show();
        }
        @Override public String rtmpUrl() {
            if (etRtmpUrl == null || etRtmpUrl.getText() == null) return "";
            return etRtmpUrl.getText().toString().trim();
        }
        @Override public String selectedCameraId() { return selectedCameraId; }
        @Override public String mockFilePath() { return mockFilePath; }
        @Override public boolean engineInitialized() { return engineInitialized; }
        @Override public boolean isRunning() { return isRunning; }
        @Override public boolean nativeGetRtmpFrame(Bitmap bitmap) { return MainActivity.this.nativeGetRtmpFrame(bitmap); }
    });

    // 任务18 / #1 的视图与状态（按钮/TextView/未决替换 profileId/注册采集会话等）已随
    // Task 2.1a 迁入 EnrollmentAndModelUiController；Activity 只保留与其余区段共享的字段。
    /**
     * #3-High（第三波审查）：UI 线程（{@code statusSnapshot()}）与后台刷新线程（{@code status()}）
     * 首次会几乎同时调用 {@link #modelManager()}。字段必须 volatile 配合双检锁，保证二者共享
     * <b>同一</b>实例——否则会各建一个 {@link FaceModelManager}、各自独立的 statusCache，UI 侧
     * 实例从未被调用 status() 时其 statusSnapshot() 将永久返回占位「未导入」。
     */
    private volatile FaceModelManager faceModelManager;
    /** 当前图库空间（控制器经 HostBridge 读写；单图识别用它作废跨空间迟到结果）。 */
    private volatile String templateSpaceId = "";
    private final AtomicLong singleImageGeneration = new AtomicLong();

    // Delegate helpers (preliminary split P1.7)
    private CameraFragment cameraFragment;
    private EngineViewModel engineViewModel;

    private View panelRecognitionEvents;
    private RecyclerView rvRecognitionEvents;
    private FloatingActionButton fabToggleEvents;
    private RecognitionEventAdapter recognitionEventAdapter;
    private boolean recognitionEventsVisible = true;
    private boolean isFullscreen = false;
    private GestureDetector monitorGestureDetector;

    private boolean isRunning = false;
    private boolean engineInitialized = false;
    private volatile boolean cancelInitMock = false;
    private boolean firstFrameReceived = false;
    private boolean lastReadyVisible = false;
    private volatile boolean restartMonitoringOnStart = false;
    private volatile boolean pendingResumeStart = false;
    // 生命周期停止门：onStop 置位、onStart 复位。
    // 消除"后台未销毁 + isRunning==false 时 onStart 轮询到期误启动监控"窗口（RW5 遗留；
    // 代次门拦不住因为轮询续排发生在代次递增之后）。
    private volatile boolean isStopped = false;
    private int surfaceCreatedCount = 0;
    private PermissionStateMachine permissionStateMachine;
    private final MonitoringCoordinator monitoringCoordinator = new MonitoringCoordinator();
    private Bitmap frameBitmap;
    private Bitmap backBitmap;
    private final Object bitmapSwapLock = new Object();
    private volatile boolean previewSurfaceReady = false;
    private volatile long lastPreviewRenderOkRealtimeMs = 0L;
    private volatile int previewRenderFailStreak = 0;
    private volatile int previewRecoveryCount = 0;
    private volatile long lastPreviewRecoveryRealtimeMs = 0L;
    private Runnable previewWatchdog;
    private final SurfaceHolder.Callback previewSurfaceCallback = new SurfaceHolder.Callback() {
        @Override
        public void surfaceCreated(@NonNull SurfaceHolder holder) {
            try {
                nativeSetPreviewSurface(holder.getSurface());
                previewSurfaceReady = true;
                lastPreviewRenderOkRealtimeMs = SystemClock.elapsedRealtime();
                surfaceCreatedCount++;
                AppLog.d("MainActivity", "surfaceCreated",
                    "count=" + surfaceCreatedCount + " pendingResume=" + pendingResumeStart +
                    " engineInit=" + engineInitialized + " isRunning=" + isRunning);
                if (monitorView != null) monitorView.setVisibility(View.GONE);
                // Auto-recover: if Engine is ready but monitoring stopped, restart
                if (pendingResumeStart && engineInitialized && !isRunning && selectedCameraId != null) {
                    pendingResumeStart = false;
                    AppLog.i("MainActivity", "surfaceCreated",
                        "Surface ready, resuming monitoring (delay 100ms)");
                    scheduleStartMonitoring(100);
                }
            } catch (Throwable ignored) {
            }
        }

        @Override
        public void surfaceChanged(@NonNull SurfaceHolder holder, int format, int width, int height) {
        }

        @Override
        public void surfaceDestroyed(@NonNull SurfaceHolder holder) {
            previewSurfaceReady = false;
            try {
                nativeSetPreviewSurface(null);
            } catch (Throwable ignored) {
            }
            // 隐藏预览时不能让 surface 销毁回调反向拉起 Bitmap 预览。
            if (monitorView != null && !hiddenPreviewEnabled) monitorView.setVisibility(View.VISIBLE);
        }
    };

    private final CompoundButton.OnCheckedChangeListener overlaySwitchListener = (buttonView, isChecked) -> {
        handleOverlayToggle(isChecked);
    };
    private final CompoundButton.OnCheckedChangeListener flipXSwitchListener = (buttonView, isChecked) -> {
        flipXEnabled = isChecked;
        flipXHasOverride = true;
        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        prefs.edit().putBoolean(PREF_FLIP_X_PREFIX + cameraFragment.getFlipSourceKey(), isChecked).apply();
        applyFlipToNative();
    };
    private final CompoundButton.OnCheckedChangeListener flipYSwitchListener = (buttonView, isChecked) -> {
        flipYEnabled = isChecked;
        flipYHasOverride = true;
        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        prefs.edit().putBoolean(PREF_FLIP_Y_PREFIX + cameraFragment.getFlipSourceKey(), isChecked).apply();
        applyFlipToNative();
    };
    private Handler handler = new Handler(Looper.getMainLooper());
    private HandlerThread frameThread;
    private Handler frameHandler;
    private Runnable frameUpdater;
    private Runnable statsUpdater;
    private Runnable captureWatchdog;

    private String selectedCameraId = "0";
    private List<CameraFragment.CameraInfo> availableCameras = new ArrayList<>();
    private ArrayAdapter<String> cameraAdapter;
    private boolean isSpinnerInitialized = false;

    private boolean captureAutoEnabled = true;
    private CaptureScheme preferredCaptureScheme = CaptureScheme.CAMERA2;

    private String detectionThrottleMode = "auto";
    private int detectionIntervalMs = DETECTION_INTERVAL_DEFAULT_MS;
    private int effectiveDetectionIntervalMs = DETECTION_INTERVAL_DEFAULT_MS;

    private String inferenceThrottleMode = "auto";
    private int inferenceIntervalMs = INFERENCE_INTERVAL_DEFAULT_MS;
    private int effectiveInferenceIntervalMs = INFERENCE_INTERVAL_DEFAULT_MS;
    private InferenceThrottleAutoTuner inferenceAutoTuner = new InferenceThrottleAutoTuner(INFERENCE_INTERVAL_DEFAULT_MS);
    private Runnable inferenceAutoUpdater;
    private long lastInferenceAutoHeartbeatMs = 0L;

    private CaptureController camera2Capture;
    private CaptureController cameraXCapture;
    /** Task 2.1b：双采集控制器的选择/启动门槛/停止迁入协调器（activeCapture 已由其持有）。 */
    private CameraSessionCoordinator cameraSession;

    private volatile boolean captureEverPushed = false;
    private volatile long lastPushOkRealtimeMs = 0L;
    private volatile int pushFailStreak = 0;

    // Mock fallback tracking
    private static final long MOCK_FALLBACK_TIMEOUT_MS = 5000;
    private final android.os.Handler mockFallbackHandler = new android.os.Handler(Looper.getMainLooper());
    private final Runnable mockFallbackRunnable = this::performMockFallback;
    private volatile boolean flipXEnabled = false;
    private volatile boolean flipYEnabled = false;
    private volatile boolean flipXHasOverride = false;
    private volatile boolean flipYHasOverride = false;

    // Camera Info Wrapper
    private static class CameraInfo {
        String id;
        String description;
        int facing;

        CameraInfo(String id, String description, int facing) {
            this.id = id;
            this.description = description;
            this.facing = facing;
        }

        @Override
        public String toString() {
            return description; // For Spinner display
        }
    }

    private final MainScreenBinder.Callbacks mainScreenCallbacks = new MainScreenBinder.Callbacks() {
        @Override
        public void onStartStopClicked() {
            dispatchMonitoringDecision(monitoringCoordinator.onToggleStartStopClicked(snapshotMonitoringInputs()));
        }

        @Override
        public void onViewLogsClicked() {
            Intent intent = new Intent(MainActivity.this, LogViewerActivity.class);
            startActivity(intent);
        }

        @Override
        public void onNavPlaybackClicked() {
            pickMediaFile();
        }

        @Override
        public void onNavSettingsClicked() {
            toggleSettingsPanel();
        }

        @Override
        public void onNavAboutClicked() {
            showAboutDialog();
        }

        @Override
        public void onExitClicked() {
            showExitDialog();
        }

        @Override
        public void onSetMockUrlClicked() {
            applyMockUrl();
        }

        @Override
        public void onPushRtmpClicked() {
            rtmpStream.startRtmpPush();
        }

        @Override
        public void onStopRtmpClicked() {
            rtmpStream.stopRtmpPush();
        }

        @Override
        public void onHotRestartClicked() {
            performHotRestartWithPrefsPersist();
        }

        @Override
        public void onModeChanged(int checkedId) {
            int mode = (checkedId == R.id.rb_continuous) ? 0 : 1;
            nativeSetMode(mode);
        }

        @Override
        public void onToggleRecognitionPanelClicked() {
            toggleRecognitionPanel();
        }

        @Override
        public boolean isCameraSpinnerInitialized() {
            return isSpinnerInitialized;
        }

        @Override
        public void setCameraSpinnerInitialized(boolean initialized) {
            isSpinnerInitialized = initialized;
        }

        @Override
        public void onCameraSpinnerItemSelected(int position) {
            handleCameraSpinnerSelection(position);
        }

        @Override
        public void onCaptureAutoChanged(boolean enabled) {
            handleCaptureAutoChanged(enabled);
        }

        @Override
        public void onCaptureSchemeChanged(@NonNull CaptureScheme scheme) {
            handleCaptureSchemeChanged(scheme);
        }
    };

    private void bindMainScreen(boolean resetSpinnerInit) {
        MainScreenBinder.Binding b = MainScreenBinder.bindViews(this);

        monitorView = b.monitorView;
        previewSurface = b.previewSurface;
        videoWrapper = b.videoWrapper;
        tvFps = b.tvFps;
        tvCpu = b.tvCpu;
        tvMemory = b.tvMemory;
        tvLatency = b.tvLatency;
        tvCaptureStrategyInfo = b.tvCaptureStrategyInfo;
        tvDiagnostics = b.tvDiagnostics;
        tvStatus = b.tvStatus;
        tvOverlayStatus = b.tvOverlayStatus;
        recognitionTitle = b.recognitionTitle;

        btnStartStop = b.btnStartStop;
        btnViewLogs = b.btnViewLogs;
        btnNavPlayback = b.btnNavPlayback;
        btnNavSettings = b.btnNavSettings;
        btnNavAbout = b.btnNavAbout;
        btnExit = b.btnExit;
        btnHotRestart = b.btnHotRestart;

        rgMode = b.rgMode;
        rgCaptureScheme = b.rgCaptureScheme;
        rgDetectionThrottle = b.rgDetectionThrottle;
        rgInferenceThrottle = b.rgInferenceThrottle;
        switchCaptureAuto = b.switchCaptureAuto;
        spinnerCameras = b.spinnerCameras;
        switchFlipX = b.switchFlipX;
        switchFlipY = b.switchFlipY;
        switchAccelOpenCL = b.switchAccelOpenCL;
        switchAccelMpp = b.switchAccelMpp;
        switchAccelQualcomm = b.switchAccelQualcomm;
        switchOverlay = b.switchOverlay;

        panelSettings = b.panelSettings;

        etDetectionIntervalMs = b.etDetectionIntervalMs;
        tvDetectionIntervalEffective = b.tvDetectionIntervalEffective;
        etInferenceIntervalMs = b.etInferenceIntervalMs;
        tvInferenceIntervalEffective = b.tvInferenceIntervalEffective;

        etMockUrl = b.etMockUrl;
        btnSetMockUrl = b.btnSetMockUrl;

        etRtmpUrl = b.etRtmpUrl;
        btnPushRtmp = b.btnPushRtmp;
        btnStopRtmp = b.btnStopRtmp;

        panelRecognitionEvents = b.panelRecognitionEvents;
        rvRecognitionEvents = b.rvRecognitionEvents;
        fabToggleEvents = b.fabToggleEvents;

        if (tvOverlayStatus != null) {
            tvOverlayStatus.setVisibility(View.GONE);
        }

        MainScreenBinder.bindStaticListeners(b, mainScreenCallbacks);
        MainScreenBinder.bindCaptureControls(b, captureAutoEnabled, preferredCaptureScheme, mainScreenCallbacks);
        bindInferenceThrottleControls();

        if (cameraAdapter != null) {
            MainScreenBinder.bindCameraSpinner(b, cameraAdapter, resetSpinnerInit, mainScreenCallbacks);
        }

        if (switchOverlay != null) {
            switchOverlay.setOnCheckedChangeListener(overlaySwitchListener);
            syncOverlaySwitchState();
        }
        if (switchFlipX != null) switchFlipX.setOnCheckedChangeListener(flipXSwitchListener);
        if (switchFlipY != null) switchFlipY.setOnCheckedChangeListener(flipYSwitchListener);
        refreshFlipFromPrefs(false);
        syncMonitoringUiAfterRebind();
        modelUi.bindModelManagementUi();
    }

    private MonitoringCoordinator.Inputs snapshotMonitoringInputs() {
        boolean runtimeGranted = permissionStateMachine != null && permissionStateMachine.isRuntimeGranted();
        return new MonitoringCoordinator.Inputs(selectedCameraId, mockFilePath, runtimeGranted);
    }

    private void syncMonitoringUiAfterRebind() {
        renderMonitoringUi(monitoringCoordinator.snapshot(snapshotMonitoringInputs()).uiState);
    }

    private void dispatchMonitoringDecision(@NonNull MonitoringCoordinator.Decision d) {
        MonitoringCoordinator.Decision next = applyMonitoringEffects(d);
        renderMonitoringUi(next.uiState);
    }

    private void renderMonitoringUi(@NonNull MonitoringCoordinator.UiState s) {
        if (btnStartStop != null) {
            btnStartStop.setText(s.startStopText);
            btnStartStop.setEnabled(s.startStopEnabled);
            btnStartStop.setBackgroundColor(s.startStopBackgroundColorArgb);
        }
        if (tvStatus != null) {
            // M4-5：隐藏预览时无论状态机给出什么文案，界面只保留通用隐身状态，绝不显示人名/得分。
            lastMonitoringStatusText = s.statusText;
            tvStatus.setText(hiddenPreviewEnabled
                    ? CameraForegroundService.HiddenPreviewPolicy.MASKED_STATUS_TEXT
                    : s.statusText);
        }
        if (tvCaptureStrategyInfo != null) {
            tvCaptureStrategyInfo.setText(s.captureStrategyInfoText);
        }
        if (tvOverlayStatus != null) {
            lastOverlaySemanticVisible = s.overlayVisible;
            tvOverlayStatus.setVisibility(
                    !hiddenPreviewEnabled && s.overlayVisible ? View.VISIBLE : View.GONE);
        }
        if (rgCaptureScheme != null) {
            rgCaptureScheme.setEnabled(s.captureSchemeGroupEnabled);
            rgCaptureScheme.setAlpha(s.captureSchemeGroupAlpha);
            for (int i = 0; i < rgCaptureScheme.getChildCount(); i++) {
                View c = rgCaptureScheme.getChildAt(i);
                if (c != null) {
                    c.setEnabled(s.captureSchemeGroupEnabled);
                    c.setAlpha(s.captureSchemeGroupAlpha);
                }
            }
        }
        // 任务15：监控状态变更属低频事件，强制刷新一次模型/加速能力状态块。
        refreshRuntimeStatusIfDue(true);
        updateDiagnosticsText();
    }

    // 任务3：构建/相机诊断信息 —— 状态页展示 Git commit/构建时间/ABI/source epoch/
    // flip generation/cameraId，仅在状态渲染时刷新（非逐帧写日志），用于直接判断设备
    // 是否安装旧 APK，并定位频繁切源或配置变更。
    // 任务15：在其后追加「模型来源 + 每能力 compiled/installed/requested/effective/
    // reason/evidence + 最近推理耗时或 p95」状态块（数据源见 buildRuntimeCapabilityText）。
    private void updateDiagnosticsText() {
        if (tvDiagnostics == null) return;
        String cam = selectedCameraId != null ? selectedCameraId : "?";
        long srcEpoch = cameraSession != null ? cameraSession.sourceEpoch() : 0L;
        long flipGen = nativeGetFlipGeneration();
        String abi = Build.SUPPORTED_ABIS.length > 0 ? Build.SUPPORTED_ABIS[0] : "?";
        // 双保险：本方法也会被低频统计循环调用，这里再走一次 2s 节流（非强制）。
        refreshRuntimeStatusIfDue(false);
        tvDiagnostics.setText(
                "git=" + BuildConfig.BUILD_GIT_COMMIT +
                " time=" + BuildConfig.BUILD_TIME +
                " abi=" + abi +
                "\ncam=" + cam + " srcEpoch=" + srcEpoch + " flipGen=" + flipGen +
                "\n" + runtimeCapabilityText);
    }

    /**
     * 任务15：按需刷新模型/加速能力状态文本。
     *
     * <p>刷新策略：事件驱动（监控状态渲染、能力开关变化等）时 {@code force=true} 立即刷新；
     * 低频统计循环里 {@code force=false}，由 {@link #RUNTIME_STATUS_REFRESH_INTERVAL_MS}
     * 节流（默认 2s），避免逐帧调用 JNI / 逐帧写 UI。日志不写入任何模板或向量内容。
     *
     * <p>#3（第三波审查）：本方法自身在主线程执行，只做「触发后台刷新 + 读无锁快照组装文本」，
     * 绝不在此调用 {@link FaceModelManager#status()}（其持目录锁并含文件 IO/native，导入/切换
     * 持锁期间会整段阻塞 UI -> ANR）。快照由后台线程刷新，展示文本可能落后一个刷新周期。
     *
     * @return 本次是否真正刷新了展示文本
     */
    private boolean refreshRuntimeStatusIfDue(boolean force) {
        long now = SystemClock.elapsedRealtime();
        if (!force && now - lastRuntimeStatusRefreshMs < RUNTIME_STATUS_REFRESH_INTERVAL_MS) {
            return false;
        }
        lastRuntimeStatusRefreshMs = now;
        // 触发后台刷新模型状态快照（renderMonitoringUi 等事件驱动点由此落到后台线程）。
        requestModelStatusSnapshotRefresh();
        runtimeCapabilityText = buildRuntimeCapabilityText();
        return true;
    }

    /**
     * #3-High（第三波审查）：线程安全的懒加载单例（volatile 字段 + 双检锁）。
     *
     * <p>UI 线程（{@code buildRuntimeCapabilityText} 读 {@code statusSnapshot()}）与后台刷新线程
     * （{@code status()}）会在首帧几乎同时进入本方法；若不加锁，两次「判空-赋值」会竞态各建一个
     * {@link FaceModelManager}。UI 侧持有的实例若从未被调用 {@code status()}，其 statusCache 恒为
     * null，{@code statusSnapshot()} 便永久返回占位，模型状态永不刷新（#3 回归）。本地双检锁保证
     * 全进程仅创建一个实例、两条路径共用同一 statusCache。Task 2.1a 后控制器经 HostBridge 复用本单例。
     */
    @NonNull
    private FaceModelManager modelManager() {
        FaceModelManager mgr = faceModelManager;
        if (mgr == null) {
            synchronized (this) {
                mgr = faceModelManager;
                if (mgr == null) {
                    mgr = FaceModelManager.forDefault(getApplicationContext());
                    faceModelManager = mgr;
                }
            }
        }
        return mgr;
    }

    /**
     * #3（第三波审查）：在后台线程刷新 {@link FaceModelManager} 的状态快照。
     *
     * <p>{@code status()} 持目录锁且内部做文件 IO 与 native {@code getRuntimeStatus}；导入/切换在持锁
     * 期间还会执行 native 自检与基准推理，故绝不能在 UI 线程调用。此处在后台线程调用 {@code status()}，
     * 其内部把结果写入 volatile 快照，UI 线程随后经 {@link FaceModelManager#statusSnapshot()} 无锁读取。
     * 失败静默：UI 继续显示上一帧快照或首帧占位。
     */
    private void requestModelStatusSnapshotRefresh() {
        // Task 2.1a：在途门与执行体都在控制器内（与 refreshModelManagementStatus 共用同一门），
        // 此处保留原方法名以维持调用点零改动。
        modelUi.requestStatusSnapshotRefresh();
    }

    /**
     * 任务15：构造模型来源 + 各加速能力的状态行。
     *
     * <p>数据来源：
     * <ul>
     *   <li>{@code FaceModelManager.status()}（任务14，P1-6）：模型来源标签「用户导入/未导入/
     *       不可用」、profileId/维度/许可与缺失原因。</li>
     *   <li>{@code NativeFaceBridge.getRuntimeStatus()} 返回的 JSON（任务11/13）：读取顶层
     *       {@code ok/profileValidated/profileLoaded/profileId/embeddingDim/galleryLoaded/
     *       galleryCount/galleryDim/enrollmentState}，以及
     *       {@code effective/reason}（**native 已输出**，见 {@code jni/bridge_runtime.cpp} 的
     *       {@code bridge_getRuntimeStatus}）。
     *       ⚠️ 同处更正（A1 审计指出）：此处原写「（若 native 侧后续暴露）{@code requested/
     *       effective/reason/evidence/benchmarkP95Ms}」，其中 {@code effective/reason} 早已输出，
     *       该措辞会让人误以为管道级字段尚未可用。
     *       仍旧**未暴露**的是 {@code requested/evidence/benchmarkP95Ms}，与嵌套
     *       {@code accelerators.<cap>.{compiled,installed,requested,effective,reason,evidence}}
     *       —— 后者由 {@link JsonText#capObject} 做前向兼容，现行数据下恒为 null。</li>
     *   <li>Java 侧既有事实：能力开关与偏好（与 initEngine 的 VF_USE_* 与 RK_USE_* 一致）、
     *       {@link BuildConfig} 构建信息、{@link StatsRepository} 最近推理耗时。</li>
     * </ul>
     *
     * <p>规则：compiled/installed 不等于 effective；OpenCL/Qualcomm 即使编译进来，未经
     * native 明确置 effective=true 一律显示为未生效。模型未导入时显式给出 {@code missing_model}
     * 缺失原因，绝不静默回退 LBP。native 未暴露的字段以 {@code ?}/“未暴露”如实展示，不臆测。
     */
    private String buildRuntimeCapabilityText() {
        String json = null;
        try {
            json = NativeFaceBridge.getRuntimeStatus();
        } catch (Throwable t) {
            // 动态注册缺失（jni-sync 未同步）时记下状态不可用，但仍继续展示模型来源
            // （FaceModelManager 会自行降级），不中断状态区渲染。
            json = null;
        }
        boolean nativeOk = json != null && !json.isEmpty() && jsonGetBool(json, "ok", true);
        String nativeNote = (json == null || json.isEmpty())
                ? "native 状态不可用"
                : (nativeOk ? "" : "native 返回 ok=false");

        boolean profileLoaded = jsonGetBool(json, "profileLoaded", false);
        String profileId = jsonGetString(json, "profileId", "");
        long dim = jsonGetLong(json, "embeddingDim", 0);
        long galleryCount = jsonGetLong(json, "galleryCount", 0);
        String enrollState = jsonGetString(json, "enrollmentState", "?");

        // 管道级（任务11 快照）字段：native 尚未暴露时为 null/空，下游按保守值回退。
        // 兼容顶层 flat 与 accelerators 嵌套两种形态。
        String pipelineReason = jsonGetString(json, "reason", "");
        String pipelineEvidence = jsonGetString(json, "evidence", "");
        Boolean pipelineEffective = hasJsonKey(json, "effective")
                ? jsonGetBool(json, "effective", false) : null;
        double p95 = jsonGetDouble(json, "benchmarkP95Ms", -1.0);

        // 模型来源（P1-6）：优先使用任务14 的 FaceModelManager 状态（其内部已合并 native
        // getRuntimeStatus 的 profileLoaded），给出「用户导入/未导入/不可用」；未导入时显式
        // 展示缺失原因（默认 missing_model），绝不静默回退 LBP。
        // #3（第三波审查）：此处为 UI 线程调用点，改用无锁的 statusSnapshot() 读取后台快照，
        // 绝不在 UI 线程调用持目录锁的 status()（导入/切换持锁期间会整段阻塞 -> ANR）。
        String modelLabel;
        boolean modelImported;
        // #3-Low-1（第三波审查）：状态快照尚未产出（LOADING）时置 true，用于抑制「未导入/缺失模型」
        // 结论，避免能力行与「正在读取模型状态…」自相矛盾（待状态读取完成后再判定缺失模型）。
        boolean modelLoading = false;
        String modelDetail = "";
        try {
            FaceRuntimeStatus rs = modelManager().statusSnapshot();
            modelLabel = rs.sourceLabel();
            modelImported = rs.isUserImported();
            if (rs.isReady()) {
                modelDetail = " profile=" + rs.profileId + " dim=" + rs.nativeEmbeddingDim
                        + (rs.importedProfileCount > 1 ? " imported=" + rs.importedProfileCount : "");
            } else if (rs.state == FaceRuntimeStatus.State.ERROR) {
                // 已导入但校验失败：直接展示管理器的中文原因，便于定位高精度路径不兼容。
                modelDetail = " 缺失原因=" + (rs.message.isEmpty() ? "runtime_init_failed" : rs.message);
            } else if (rs.isLoading()) {
                // #3-Low-1（第三波审查）：首帧占位（后台快照尚未产出）显式标「加载中」，
                // 绝不臆测为「未导入」——否则冷启动最多 2s 会误显「模型来源=未导入」。
                modelDetail = " 正在读取模型状态…";
                modelLoading = true;
            } else {
                modelDetail = " 缺失原因=" + jsonGetString(json, "missingReason", "missing_model");
            }
        } catch (Throwable t) {
            // 模型管理器不可用（文件/依赖异常）时退回 native profileLoaded 判定，行为保守。
            modelImported = jsonGetBool(json, "modelImported", profileLoaded);
            modelLabel = modelImported ? "用户导入" : "未导入";
            if (modelImported) {
                modelDetail = (profileId.isEmpty() ? "" : " profile=" + profileId) + " dim=" + dim;
            } else {
                modelDetail = " 缺失原因=" + jsonGetString(json, "missingReason", "missing_model");
            }
        }

        StringBuilder sb = new StringBuilder();
        if (!nativeNote.isEmpty()) {
            sb.append(nativeNote).append('\n');
        }
        sb.append("模型来源=").append(modelLabel).append(modelDetail);
        if (!modelImported && !modelLoading) {
            // 无模型时显式给出缺失原因，不静默回退 LBP；加载中不臆断缺失（见上）。
            sb.append("（不静默回退 LBP）");
        }
        sb.append(" gallery=").append(galleryCount).append(" enroll=").append(enrollState);

        // requested 一律取 UI/偏好，与 initEngine 写入的 VF_USE_*/RK_USE_* 环境变量保持一致。
        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        boolean reqOpencl = switchAccelOpenCL != null
                ? switchAccelOpenCL.isChecked() : prefs.getBoolean(PREF_ACCEL_OPENCL, false);
        boolean reqMpp = switchAccelMpp != null
                ? switchAccelMpp.isChecked() : prefs.getBoolean(PREF_ACCEL_MPP, false);
        boolean reqQualcomm = switchAccelQualcomm != null
                ? switchAccelQualcomm.isChecked() : prefs.getBoolean(PREF_ACCEL_QUALCOMM, false);
        // libyuv 无 UI 开关，initEngine 默认按 true 传入 VF_USE_LIBYUV/RK_USE_LIBYUV，但编译期已 OFF。
        boolean reqLibyuv = prefs.getBoolean(PREF_ACCEL_LIBYUV, true);

        // ncnn：主推（首推）检测后端 —— 规则「ncnn 首推才 effective」：仅主推后端可标为生效，
        // 且只有用户导入模型已激活时才生效。若 native 显式暴露 effective（管道级或 accelerators
        // 嵌套），则以 native 为准（capLine 内部优先级：嵌套 > 派生）。
        // #3-Low-1（第三波审查）：后台状态快照尚未产出（modelLoading）时不能断言「无用户导入模型」，
        // 否则与「模型来源=加载中」自相矛盾；此时 installed 标 ?、reason=loading，待状态读取完成再判定。
        Boolean ncnnEffective;
        String ncnnReason;
        String ncnnEvidence;
        if (modelLoading) {
            // native 若已显式报告管道级 effective 仍以其为准；否则保持未知（不派生）。
            ncnnEffective = pipelineEffective;
            ncnnReason = "loading";
            ncnnEvidence = "模型状态加载中";
        } else {
            ncnnEffective = (pipelineEffective != null) ? pipelineEffective : modelImported;
            if (!modelImported) {
                ncnnReason = "missing_model";
            } else if (!pipelineReason.isEmpty()) {
                ncnnReason = pipelineReason;
            } else {
                ncnnReason = "ok";
            }
            ncnnEvidence = !modelImported
                    ? "无用户导入模型"
                    : (pipelineEvidence.isEmpty() ? "首推后端；模型已激活" : pipelineEvidence);
        }
        sb.append('\n').append(capLine(json, "ncnn", "ncnn", true,
                null, modelLoading ? null : Boolean.valueOf(modelImported),
                ncnnEffective, ncnnReason, ncnnEvidence));
        // MPP：仅标注编码文件路径作为 evidence；不因 compiled=true 就标 effective。
        String mppPath = jsonGetCapString(json, "mpp", "evidence", null);
        if (mppPath == null || mppPath.isEmpty()) {
            mppPath = jsonGetCapString(json, "mpp", "encoderFile", null);
        }
        sb.append('\n').append(capLine(json, "mpp", "MPP", reqMpp,
                null, false, null, "missing_dependency",
                (mppPath == null || mppPath.isEmpty()) ? "编码文件=未暴露" : mppPath));
        // libyuv：标准 Gradle 构建 -DRK_ENABLE_LIBYUV=OFF，编译期禁用 -> build_disabled。
        sb.append('\n').append(capLine(json, "libyuv", "libyuv", reqLibyuv,
                LIBYUV_COMPILED_IN_BUILD, LIBYUV_COMPILED_IN_BUILD, null, "build_disabled",
                "Gradle -DRK_ENABLE_LIBYUV=OFF"));
        // OpenCL / Qualcomm：编译进来也不等于生效，默认 missing_dependency。
        sb.append('\n').append(capLine(json, "opencl", "OpenCL", reqOpencl,
                null, false, null, "missing_dependency", "未暴露"));
        sb.append('\n').append(capLine(json, "qualcomm", "Qualcomm", reqQualcomm,
                null, false, null, "missing_dependency", "未暴露"));

        // 最近推理耗时或 p95：优先 native 基准 p95；缺失时回退 StatsRepository 最近一次延迟。
        Double recentLatency = null;
        try {
            recentLatency = StatsRepository.getInstance().getSnapshot().latencyMs;
        } catch (Throwable ignored) {
        }
        sb.append('\n').append("推理: ");
        if (p95 >= 0.0) {
            sb.append(String.format(Locale.US, "p95=%.0fms", p95));
        } else if (recentLatency != null) {
            sb.append(String.format(Locale.US, "最近耗时=%.0fms", recentLatency));
        } else {
            sb.append("耗时=--");
        }
        if (p95 >= 0.0 && recentLatency != null) {
            sb.append(String.format(Locale.US, " 最近=%.0fms", recentLatency));
        }

        // 高精度路径不兼容/基准失败：显式给出原因，并说明保留轻量后端。
        if (modelImported && !pipelineReason.isEmpty() && !"ok".equals(pipelineReason)) {
            sb.append("\n提示: 高精度路径未生效 reason=").append(pipelineReason)
              .append("，保留轻量后端");
        }
        return sb.toString();
    }

    /**
     * 生成单条能力状态行（薄包装，调用点零改动）。
     *
     * <p>实现见 {@link JsonText#capLine}：判别逻辑集中在静态嵌套类内，以便纯 JVM 单测直接覆盖
     * 「未知({@code ?}) vs 未生效({@code N})」的区分——本方法所在的外层类一旦被触到即执行
     * {@code System.loadLibrary("native-lib")}，单测无法调用它。
     */
    private static String capLine(String json, String cap, String label, boolean requested,
                                  Boolean compiledDerived, Boolean installedDerived,
                                  Boolean effectiveDerived, String reasonDerived, String evidenceDerived) {
        return JsonText.capLine(json, cap, label, requested, compiledDerived, installedDerived,
                effectiveDerived, reasonDerived, evidenceDerived);
    }

    /** 判断 flat JSON 中是否存在某顶层键。实现见 {@link JsonText#hasJsonKey}。 */
    private static boolean hasJsonKey(String json, String key) {
        return JsonText.hasJsonKey(json, key);
    }

    // ---------- 轻量 JSON 读取（仅用于解析 getRuntimeStatus 的扁平小对象） ----------
    // 实现已全部下沉到 {@link JsonText}（纯 JVM 可测）；此处只保留同名薄包装，调用点零改动。

    /** 读取字符串字段；缺失或非法返回 def。非字符串 token 按字面返回。实现见 {@link JsonText#jsonGetString}。 */
    private static String jsonGetString(String json, String key, String def) {
        return JsonText.jsonGetString(json, key, def);
    }

    /** 实现见 {@link JsonText#jsonGetBool}。 */
    private static boolean jsonGetBool(String json, String key, boolean def) {
        return JsonText.jsonGetBool(json, key, def);
    }

    /** 实现见 {@link JsonText#jsonGetLong}。 */
    private static long jsonGetLong(String json, String key, long def) {
        return JsonText.jsonGetLong(json, key, def);
    }

    /** 实现见 {@link JsonText#jsonGetDouble}。 */
    private static double jsonGetDouble(String json, String key, double def) {
        return JsonText.jsonGetDouble(json, key, def);
    }

    /** 读取 accelerators.<cap>.<key>（或顶层 <cap>.<key>）字符串；缺失返回 def。实现见 {@link JsonText#jsonGetCapString}。 */
    private static String jsonGetCapString(String json, String cap, String key, String def) {
        return JsonText.jsonGetCapString(json, cap, key, def);
    }

    /**
     * 兼容壳（Task 2.1a）：实现已迁至顶层 {@link com.example.rk3288_opencv.JsonText}。
     *
     * <p>保留同名静态委托方法，使 {@code MainActivityJsonTextTest} 的
     * {@code MainActivity.JsonText.*} 调用与包名/签名**不变**；本类仍不引用任何 MainActivity 成员，
     * 纯 JVM 单测引用它不会触发外层类的静态初始化（JLS 12.4.1），故不会加载 native-lib。
     */
    static final class JsonText {

        private JsonText() {
        }

        static String extractRawValue(String json, String key) {
            return com.example.rk3288_opencv.JsonText.extractRawValue(json, key);
        }

        static String extractObject(String json, String key) {
            return com.example.rk3288_opencv.JsonText.extractObject(json, key);
        }

        static String capObject(String json, String cap) {
            return com.example.rk3288_opencv.JsonText.capObject(json, cap);
        }

        static String jsonUnescape(String s) {
            return com.example.rk3288_opencv.JsonText.jsonUnescape(s);
        }

        static boolean hasJsonKey(String json, String key) {
            return com.example.rk3288_opencv.JsonText.hasJsonKey(json, key);
        }

        static String jsonGetString(String json, String key, String def) {
            return com.example.rk3288_opencv.JsonText.jsonGetString(json, key, def);
        }

        static boolean jsonGetBool(String json, String key, boolean def) {
            return com.example.rk3288_opencv.JsonText.jsonGetBool(json, key, def);
        }

        static long jsonGetLong(String json, String key, long def) {
            return com.example.rk3288_opencv.JsonText.jsonGetLong(json, key, def);
        }

        static double jsonGetDouble(String json, String key, double def) {
            return com.example.rk3288_opencv.JsonText.jsonGetDouble(json, key, def);
        }

        static String jsonGetCapString(String json, String cap, String key, String def) {
            return com.example.rk3288_opencv.JsonText.jsonGetCapString(json, cap, key, def);
        }

        static Boolean jsonGetCapBool(String json, String cap, String key) {
            return com.example.rk3288_opencv.JsonText.jsonGetCapBool(json, cap, key);
        }

        static String yn(boolean v) {
            return com.example.rk3288_opencv.JsonText.yn(v);
        }

        static String sanitizeStatusDetail(String s) {
            return com.example.rk3288_opencv.JsonText.sanitizeStatusDetail(s);
        }

        static String capLine(String json, String cap, String label, boolean requested,
                              Boolean compiledDerived, Boolean installedDerived,
                              Boolean effectiveDerived, String reasonDerived, String evidenceDerived) {
            return com.example.rk3288_opencv.JsonText.capLine(json, cap, label, requested,
                    compiledDerived, installedDerived, effectiveDerived, reasonDerived, evidenceDerived);
        }
    }

    private MonitoringCoordinator.Decision applyMonitoringEffects(@NonNull MonitoringCoordinator.Decision d) {
        if (d.effects == null || d.effects.isEmpty()) return d;

        MonitoringCoordinator.Inputs in = snapshotMonitoringInputs();
        MonitoringCoordinator.Decision current = d;

        for (MonitoringCoordinator.Effect effect : d.effects) {
            if (effect instanceof MonitoringCoordinator.ShowToast) {
                MonitoringCoordinator.ShowToast t = (MonitoringCoordinator.ShowToast) effect;
                Toast.makeText(this, t.text, t.longDuration ? Toast.LENGTH_LONG : Toast.LENGTH_SHORT).show();
                continue;
            }
            if (effect instanceof MonitoringCoordinator.RequestRuntimePermission) {
                if (permissionStateMachine != null) {
                    permissionStateMachine.requestWithUserConfirmation();
                }
                continue;
            }
            if (effect instanceof MonitoringCoordinator.MaybeShowGoToSettingsDialog) {
                if (permissionStateMachine != null) {
                    permissionStateMachine.showGoToSettingsDialogIfNeeded();
                }
                continue;
            }
            if (effect instanceof MonitoringCoordinator.RunPreflight) {
                MonitoringCoordinator.RunPreflight p = (MonitoringCoordinator.RunPreflight) effect;
                String preflight = runInputPreflight(p.wantCamera, p.wantMock);
                if (preflight != null && !preflight.isEmpty()) {
                    getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().putString(PREF_LAST_PREFLIGHT, preflight).apply();
                    AppLog.i("MainActivity", "preflight", preflight.replace('\n', ' '));
                    if (p.wantMock) {
                        AppLog.i("MockMode", "runMockPreflight", "Result: " + preflight.replace('\n', ' '));
                    }
                }
                current = monitoringCoordinator.onPreflightFinished(in, preflight);
                continue;
            }
            if (effect instanceof MonitoringCoordinator.InitEngine) {
                MonitoringCoordinator.InitEngine ie = (MonitoringCoordinator.InitEngine) effect;
                MonitoringCoordinator.Decision after = performInitEngineEffect(ie.wantMock);
                if (after != null) {
                    current = after;
                }
                continue;
            }
            if (effect instanceof MonitoringCoordinator.ScheduleInitEngine) {
                MonitoringCoordinator.ScheduleInitEngine se = (MonitoringCoordinator.ScheduleInitEngine) effect;
                final int scheduledGen = se.generation;
                handler.postDelayed(() -> {
                    // 取消门：代次已变（Activity 停止/撤权/销毁）则陈旧任务不执行
                    if (!monitoringCoordinator.isCurrentGeneration(scheduledGen)) return;
                    // isStopped 门补充：重启/恢复排程在 onStop 后到期不得后台启动（R2-6 双审 P2）
                    if (isStopped) return;
                    if (isFinishing()) return;
                    initEngine();
                    if (!se.wantMock) {
                        dispatchMonitoringDecision(monitoringCoordinator.onEngineInitResult(snapshotMonitoringInputs(), engineInitialized, false));
                    }
                }, Math.max(0L, se.delayMs));
                continue;
            }
            if (effect instanceof MonitoringCoordinator.StartMonitoringFlow) {
                MonitoringCoordinator.StartMonitoringFlow s = (MonitoringCoordinator.StartMonitoringFlow) effect;
                MonitoringCoordinator.Decision after = performStartMonitoringFlowEffect(s);
                if (after != null) {
                    current = after;
                }
                continue;
            }
            if (effect instanceof MonitoringCoordinator.StopMonitoringFlow) {
                performStopMonitoringFlowEffect();
                continue;
            }
            if (effect instanceof MonitoringCoordinator.ScheduleStart) {
                MonitoringCoordinator.ScheduleStart ss = (MonitoringCoordinator.ScheduleStart) effect;
                final int scheduledGen = ss.generation;
                handler.postDelayed(() -> {
                    // 取消门：代次已变（Activity 停止/撤权/销毁）则陈旧任务不执行
                    if (!monitoringCoordinator.isCurrentGeneration(scheduledGen)) return;
                    // isStopped 门补充：重启/恢复排程在 onStop 后到期不得后台启动（R2-6 双审 P2）
                    if (isStopped) return;
                    if (isFinishing()) return;
                    dispatchMonitoringDecision(monitoringCoordinator.onStartRequested(snapshotMonitoringInputs(), null));
                }, Math.max(0L, ss.delayMs));
                continue;
            }
        }
        return current;
    }

    private MonitoringCoordinator.Decision performInitEngineEffect(boolean wantMock) {
        if (wantMock) {
            initEngine();
            return null;
        }
        initEngine();
        return monitoringCoordinator.onEngineInitResult(snapshotMonitoringInputs(), engineInitialized, false);
    }

    private MonitoringCoordinator.Decision performStartMonitoringFlowEffect(@NonNull MonitoringCoordinator.StartMonitoringFlow s) {
        boolean wantCamera = s.wantCamera;
        boolean wantMock = s.wantMock;
        // 启动时统一同步 CameraFragment 相机选择（覆盖启动恢复/mock 回退等路径，
        // 而不仅 onItemSelected），确保翻转预置 key（getFlipSourceKey）与 MainActivity 一致
        if (cameraFragment != null) {
            cameraFragment.setSelectedCameraId(selectedCameraId);
        }

        firstFrameReceived = false;
        updateSystemReadyUi("开始监控");

        if (wantCamera) {
            captureEverPushed = false;
            pushFailStreak = 0;
            lastPushOkRealtimeMs = 0L;

            nativeConfigureExternalInput(true, 0, 1);
            boolean started = cameraSession.start(selectedCameraId, s.schemeOrNull);
            if (!started) {
                String capName = cameraSession.activeName();
                nativeConfigureExternalInput(false, 0, 1);
                cameraSession.reset();
                updateSystemReadyUi("采集启动失败");
                return monitoringCoordinator.onMonitoringStartFailed(snapshotMonitoringInputs(), "启动采集失败: " + capName);
            }
        }

        nativeStart();
        // 暂停时 native stopAndJoinEngineThreadIfRunning 已释放 g_previewWindow；
        // 恢复 start 必须重新注册预览 surface，否则渲染线程恒失败 → 预览卡在暂停帧（回归修复）
        if (previewSurfaceReady && previewSurface != null) {
            nativeSetPreviewSurface(previewSurface.getHolder().getSurface());
        }
        isRunning = true;
        // M4-5：后台运行开启时启动相机前台服务保活；预览帧循环按隐藏/后台状态决定是否运行。
        if (backgroundRunEnabled) {
            CameraForegroundService.start(this);
        }
        ensureFrameUpdater();
        if (wantCamera) {
            startCaptureWatchdog();
        } else if (wantMock) {
            AppLog.i("MockMode", "performStartMonitoringFlowEffect",
                "Mock monitoring started, scheduling fallback check in " + MOCK_FALLBACK_TIMEOUT_MS + "ms");
            mockFallbackHandler.postDelayed(mockFallbackRunnable, MOCK_FALLBACK_TIMEOUT_MS);
        }
        startPreviewWatchdog();
        updateSystemReadyUi("已启动监控");

        return monitoringCoordinator.onMonitoringStarted(
                snapshotMonitoringInputs(),
                wantCamera,
                cameraSession.hasActive() ? cameraSession.activeName() : null,
                cameraSession.scheme()
        );
    }

    private void performStopMonitoringFlowEffect() {
        isRunning = false;
        firstFrameReceived = false;
        // M4-5：停止监控时同步退出相机前台服务并剪枝预览帧循环。
        pruneFrameUpdater();
        CameraForegroundService.stop(this);
        mockFallbackHandler.removeCallbacks(mockFallbackRunnable);
        stopCaptureWatchdog();
        stopPreviewWatchdog();
        cameraSession.stop();
        if (engineInitialized) {
            try {
                nativeConfigureExternalInput(false, 0, 1);
            } catch (Exception ignored) {
            }
        }
        if (frameHandler != null) {
            frameHandler.removeCallbacks(frameUpdater);
        }
        nativeStop();
        rtmpStream.onMonitoringStopped();
        updateSystemReadyUi("停止监控");
    }

    private void performMockFallback() {
        if (!isRunning || firstFrameReceived) return;
        AppLog.w("MockMode", "performMockFallback",
            "Mock source not responding after " + MOCK_FALLBACK_TIMEOUT_MS + "ms, falling back to camera");
        Toast.makeText(this, "Mock 源无响应，自动切换到相机模式", Toast.LENGTH_LONG).show();
        selectedCameraId = "0";
        mockFilePath = null;
        isSpinnerInitialized = true;
        refreshFlipFromPrefs(true);
        if (isRunning) {
            stopMonitoring();
            scheduleStartMonitoring(500);
        } else {
            initEngine();
        }
    }

    private void handleCaptureAutoChanged(boolean enabled) {
        captureAutoEnabled = enabled;
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putBoolean(PREF_CAPTURE_AUTO, captureAutoEnabled)
                .apply();
        dispatchMonitoringDecision(monitoringCoordinator.onCapturePolicyChanged(
                snapshotMonitoringInputs(),
                captureAutoEnabled,
                preferredCaptureScheme,
                "切换自动模式"
        ));
    }

    private void handleCaptureSchemeChanged(@NonNull CaptureScheme scheme) {
        if (scheme == preferredCaptureScheme) return;
        preferredCaptureScheme = scheme;
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit()
                .putString(PREF_CAPTURE_SCHEME, preferredCaptureScheme.name())
                .apply();
        dispatchMonitoringDecision(monitoringCoordinator.onCapturePolicyChanged(
                snapshotMonitoringInputs(),
                captureAutoEnabled,
                preferredCaptureScheme,
                "切换采集方案"
        ));
    }

    private void handleCameraSpinnerSelection(int position) {
        if (availableCameras == null || position < 0 || position >= availableCameras.size()) return;

        CameraFragment.CameraInfo info = availableCameras.get(position);
        if ("-1".equals(info.id)) {
            AppLog.i("MainActivity", "onItemSelected", "Selected Mock Source");
            pickMediaFile();
            return;
        }
        if ("-2".equals(info.id)) {
            AppLog.i("MainActivity", "onItemSelected", "Selected System Camera Mock");
            dispatchTakePictureIntent();
            return;
        }

        try {
            int newId = Integer.parseInt(info.id);
            if (info.id.equals(selectedCameraId)) return;

            selectedCameraId = String.valueOf(newId);
            mockFilePath = null;
            // 同步 CameraFragment 的相机选择，使翻转预置 key（getFlipSourceKey）随相机切换
            if (cameraFragment != null) {
                cameraFragment.setSelectedCameraId(selectedCameraId);
            }
            refreshFlipFromPrefs(true);
            AppLog.i("MainActivity", "onItemSelected", "切换 Camera ID: " + selectedCameraId);

            getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                    .edit()
                    .putInt(PREF_CAMERA_ID, Integer.parseInt(selectedCameraId))
                    .apply();

            if (isRunning) {
                stopMonitoring();
                scheduleStartMonitoring(500);
            } else {
                initEngine();
                dispatchMonitoringDecision(monitoringCoordinator.onEngineInitResult(snapshotMonitoringInputs(), engineInitialized, false));
            }
        } catch (NumberFormatException e) {
            AppLog.e("MainActivity", "onItemSelected", "Camera ID 非法: " + info.id, e);
        }
    }

    private void performHotRestartWithPrefsPersist() {
        SharedPreferences.Editor ed = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit();
        if (switchAccelOpenCL != null) ed.putBoolean(PREF_ACCEL_OPENCL, switchAccelOpenCL.isChecked());
        if (switchAccelMpp != null) ed.putBoolean(PREF_ACCEL_MPP, switchAccelMpp.isChecked());
        if (switchAccelQualcomm != null) ed.putBoolean(PREF_ACCEL_QUALCOMM, switchAccelQualcomm.isChecked());
        ed.putString(PREF_DETECTION_THROTTLE_MODE, normalizeInferenceThrottleMode(detectionThrottleMode));
        ed.putInt(PREF_DETECTION_INTERVAL_MS, clampDetectionIntervalMs(detectionIntervalMs));
        ed.putString(PREF_INFERENCE_THROTTLE_MODE, normalizeInferenceThrottleMode(inferenceThrottleMode));
        ed.putInt(PREF_INFERENCE_INTERVAL_MS, clampInferenceIntervalMs(inferenceIntervalMs));
        ed.apply();
        performHotRestart();
    }

    private void loadInferenceThrottleSettings(SharedPreferences prefs) {
        String detMode = null;
        Integer detInterval = null;
        String recMode = null;
        Integer recInterval = null;
        if (prefs != null) {
            detMode = prefs.getString(PREF_DETECTION_THROTTLE_MODE, null);
            if (prefs.contains(PREF_DETECTION_INTERVAL_MS)) {
                detInterval = prefs.getInt(PREF_DETECTION_INTERVAL_MS, DETECTION_INTERVAL_DEFAULT_MS);
            }
            recMode = prefs.getString(PREF_INFERENCE_THROTTLE_MODE, null);
            if (prefs.contains(PREF_INFERENCE_INTERVAL_MS)) {
                recInterval = prefs.getInt(PREF_INFERENCE_INTERVAL_MS, INFERENCE_INTERVAL_DEFAULT_MS);
            }
        }

        detectionThrottleMode = normalizeInferenceThrottleMode(detMode);
        detectionIntervalMs = clampDetectionIntervalMs(detInterval == null ? DETECTION_INTERVAL_DEFAULT_MS : detInterval);
        effectiveDetectionIntervalMs = detectionIntervalMs;

        inferenceThrottleMode = normalizeInferenceThrottleMode(recMode);
        inferenceIntervalMs = clampInferenceIntervalMs(recInterval == null ? INFERENCE_INTERVAL_DEFAULT_MS : recInterval);
        effectiveInferenceIntervalMs = inferenceIntervalMs;
        inferenceAutoTuner.reset(inferenceIntervalMs);
    }

    private void bindInferenceThrottleControls() {
        if (rgDetectionThrottle != null) {
            rgDetectionThrottle.setOnCheckedChangeListener(null);
            String mode = normalizeInferenceThrottleMode(detectionThrottleMode);
            if ("off".equals(mode)) {
                rgDetectionThrottle.check(R.id.rb_detection_off);
            } else if ("manual".equals(mode)) {
                rgDetectionThrottle.check(R.id.rb_detection_manual);
            } else {
                rgDetectionThrottle.check(R.id.rb_detection_auto);
            }

            if (etDetectionIntervalMs != null) {
                etDetectionIntervalMs.setText(String.valueOf(clampDetectionIntervalMs(detectionIntervalMs)));
                etDetectionIntervalMs.setEnabled(!"off".equals(mode));
                etDetectionIntervalMs.setOnFocusChangeListener((v, hasFocus) -> {
                    if (hasFocus) return;
                    onDetectionThrottleIntervalEdited();
                });
            }

            rgDetectionThrottle.setOnCheckedChangeListener((group, checkedId) -> {
                if (checkedId == R.id.rb_detection_off) {
                    detectionThrottleMode = "off";
                } else if (checkedId == R.id.rb_detection_manual) {
                    detectionThrottleMode = "manual";
                } else {
                    detectionThrottleMode = "auto";
                }
                updateInferenceThrottleFromUi(true);
            });
        }

        if (rgInferenceThrottle != null) {
            rgInferenceThrottle.setOnCheckedChangeListener(null);

            String mode = normalizeInferenceThrottleMode(inferenceThrottleMode);
            if ("off".equals(mode)) {
                rgInferenceThrottle.check(R.id.rb_inference_off);
            } else if ("manual".equals(mode)) {
                rgInferenceThrottle.check(R.id.rb_inference_manual);
            } else {
                rgInferenceThrottle.check(R.id.rb_inference_auto);
            }

            if (etInferenceIntervalMs != null) {
                etInferenceIntervalMs.setText(String.valueOf(clampInferenceIntervalMs(inferenceIntervalMs)));
                etInferenceIntervalMs.setEnabled(!"off".equals(mode));
                etInferenceIntervalMs.setOnFocusChangeListener((v, hasFocus) -> {
                    if (hasFocus) return;
                    onInferenceThrottleIntervalEdited();
                });
            }

            rgInferenceThrottle.setOnCheckedChangeListener((group, checkedId) -> {
                if (checkedId == R.id.rb_inference_off) {
                    inferenceThrottleMode = "off";
                } else if (checkedId == R.id.rb_inference_manual) {
                    inferenceThrottleMode = "manual";
                } else {
                    inferenceThrottleMode = "auto";
                }
                updateInferenceThrottleFromUi(true);
            });
        }

        updateInferenceThrottleFromUi(false);
    }

    private void onDetectionThrottleIntervalEdited() {
        if (etDetectionIntervalMs == null) return;
        String raw = etDetectionIntervalMs.getText() == null ? "" : etDetectionIntervalMs.getText().toString();
        int v = DETECTION_INTERVAL_DEFAULT_MS;
        try {
            String t = raw == null ? "" : raw.trim();
            if (!t.isEmpty()) v = Integer.parseInt(t);
        } catch (Exception ignored) {
        }
        int clamped = clampDetectionIntervalMs(v);
        detectionIntervalMs = clamped;
        etDetectionIntervalMs.setText(String.valueOf(clamped));
        updateInferenceThrottleFromUi(true);
    }

    private void onInferenceThrottleIntervalEdited() {
        if (etInferenceIntervalMs == null) return;
        String raw = etInferenceIntervalMs.getText() == null ? "" : etInferenceIntervalMs.getText().toString();
        int v = INFERENCE_INTERVAL_DEFAULT_MS;
        try {
            String t = raw == null ? "" : raw.trim();
            if (!t.isEmpty()) v = Integer.parseInt(t);
        } catch (Exception ignored) {
        }
        int clamped = clampInferenceIntervalMs(v);
        inferenceIntervalMs = clamped;
        etInferenceIntervalMs.setText(String.valueOf(clamped));
        updateInferenceThrottleFromUi(true);
    }

    private void updateInferenceThrottleFromUi(boolean persist) {
        String detMode = normalizeInferenceThrottleMode(detectionThrottleMode);
        if (etDetectionIntervalMs != null) {
            etDetectionIntervalMs.setEnabled(!"off".equals(detMode));
        }
        int detBase = clampDetectionIntervalMs(detectionIntervalMs);
        effectiveDetectionIntervalMs = detBase;

        String recMode = normalizeInferenceThrottleMode(inferenceThrottleMode);
        if (etInferenceIntervalMs != null) {
            etInferenceIntervalMs.setEnabled(!"off".equals(recMode));
        }
        int recBase = clampInferenceIntervalMs(inferenceIntervalMs);
        if ("auto".equals(recMode)) {
            inferenceAutoTuner.reset(recBase);
            effectiveInferenceIntervalMs = inferenceAutoTuner.getIntervalMs();
        } else {
            effectiveInferenceIntervalMs = recBase;
        }

        if (persist) {
            SharedPreferences.Editor ed = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit();
            ed.putString(PREF_DETECTION_THROTTLE_MODE, detMode);
            ed.putInt(PREF_DETECTION_INTERVAL_MS, detBase);
            ed.putString(PREF_INFERENCE_THROTTLE_MODE, recMode);
            ed.putInt(PREF_INFERENCE_INTERVAL_MS, recBase);
            ed.apply();
        }

        applyInferenceThrottleToNative();
        updateInferenceThrottleEffectiveUi();
    }

    private void updateInferenceThrottleEffectiveUi() {
        String detMode = normalizeInferenceThrottleMode(detectionThrottleMode);
        if (tvDetectionIntervalEffective != null) {
            if ("off".equals(detMode)) {
                tvDetectionIntervalEffective.setText("检测节流：关闭");
            } else {
                tvDetectionIntervalEffective.setText(String.format(Locale.US, "检测节流：%s %dms",
                        "manual".equals(detMode) ? "手动" : "自动",
                        clampDetectionIntervalMs(effectiveDetectionIntervalMs)));
            }
        }

        if (tvInferenceIntervalEffective != null) {
            String recMode = normalizeInferenceThrottleMode(inferenceThrottleMode);
            if ("off".equals(recMode)) {
                tvInferenceIntervalEffective.setText("识别节流：关闭");
            } else if ("manual".equals(recMode)) {
                tvInferenceIntervalEffective.setText(String.format(Locale.US, "识别节流：手动 %dms", clampInferenceIntervalMs(inferenceIntervalMs)));
            } else {
                tvInferenceIntervalEffective.setText(String.format(Locale.US, "识别节流：自动 生效 %dms", clampInferenceIntervalMs(effectiveInferenceIntervalMs)));
            }
        }
    }

    private void applyInferenceThrottleToNative() {
        if (!engineInitialized) return;
        String detMode = normalizeInferenceThrottleMode(detectionThrottleMode);
        int detInterval = clampDetectionIntervalMs(effectiveDetectionIntervalMs);
        String recMode = normalizeInferenceThrottleMode(inferenceThrottleMode);
        int recInterval = clampInferenceIntervalMs("auto".equals(recMode) ? effectiveInferenceIntervalMs : inferenceIntervalMs);
        try {
            NativeBridge.nativeSetInferenceThrottle(recMode, recInterval);
            // 兼容入口会同时更新两级节流，恢复界面单独设置的检测间隔。
            NativeBridge.nativeSetDetectionThrottle(detMode, detInterval);
        } catch (Throwable t) {
            AppLog.e("MainActivity", "applyInferenceThrottleToNative", "nativeSetInferenceThrottle 失败", t);
        }

        if (!"auto".equals(recMode)) {
            if (inferenceAutoUpdater != null) handler.removeCallbacks(inferenceAutoUpdater);
            inferenceAutoUpdater = null;
            lastInferenceAutoHeartbeatMs = 0L;
            return;
        }

        if (inferenceAutoUpdater == null) {
            inferenceAutoUpdater = new Runnable() {
                @Override
                public void run() {
                    if (!isRunning || !engineInitialized) return;
                    String m = normalizeInferenceThrottleMode(inferenceThrottleMode);
                    if (!"auto".equals(m)) return;
                    long nowMs = SystemClock.elapsedRealtime();
                    StatsSnapshot s = StatsRepository.getInstance().getSnapshot();
                    boolean changed = inferenceAutoTuner.update(s);
                    int next = clampInferenceIntervalMs(inferenceAutoTuner.getIntervalMs());
                    if (changed && next != effectiveInferenceIntervalMs) {
                        int from = effectiveInferenceIntervalMs;
                        effectiveInferenceIntervalMs = next;
                        try {
                            NativeBridge.nativeSetRecognitionThrottle("auto", next);
                        } catch (Throwable ignored) {
                        }
                        updateInferenceThrottleEffectiveUi();
                        String cpu = (s == null || s.cpuPercent == null) ? "--" : String.format(Locale.US, "%.1f", s.cpuPercent);
                        String lat = (s == null || s.latencyMs == null) ? "--" : String.format(Locale.US, "%.0f", s.latencyMs);
                        String fps = (s == null || s.fps == null) ? "--" : String.format(Locale.US, "%.1f", s.fps);
                        String action = next >= from ? "step_up" : "step_down";
                        AppLog.i("MainActivity", "inferenceAutoTune",
                                String.format(Locale.US,
                                        "action=%s mode=auto base_ms=%d from_ms=%d to_ms=%d cpu=%s lat_ms=%s ui_fps=%s",
                                        action,
                                        clampInferenceIntervalMs(inferenceIntervalMs),
                                        from,
                                        next,
                                        cpu,
                                        lat,
                                        fps));
                    } else if (lastInferenceAutoHeartbeatMs > 0 && (nowMs - lastInferenceAutoHeartbeatMs) >= 30_000) {
                        String cpu = (s == null || s.cpuPercent == null) ? "--" : String.format(Locale.US, "%.1f", s.cpuPercent);
                        String lat = (s == null || s.latencyMs == null) ? "--" : String.format(Locale.US, "%.0f", s.latencyMs);
                        String fps = (s == null || s.fps == null) ? "--" : String.format(Locale.US, "%.1f", s.fps);
                        AppLog.i("MainActivity", "inferenceAutoTune",
                                String.format(Locale.US,
                                        "action=heartbeat mode=auto base_ms=%d effective_ms=%d cpu=%s lat_ms=%s ui_fps=%s",
                                        clampInferenceIntervalMs(inferenceIntervalMs),
                                        clampInferenceIntervalMs(effectiveInferenceIntervalMs),
                                        cpu,
                                        lat,
                                        fps));
                        lastInferenceAutoHeartbeatMs = nowMs;
                    }
                    handler.postDelayed(this, 1000);
                }
            };
        }
        handler.removeCallbacks(inferenceAutoUpdater);
        lastInferenceAutoHeartbeatMs = SystemClock.elapsedRealtime();
        handler.postDelayed(inferenceAutoUpdater, 800);
    }

    private static String normalizeInferenceThrottleMode(String raw) {
        String v = raw == null ? "" : raw.trim().toLowerCase(Locale.US);
        if ("0".equals(v) || "false".equals(v) || "off".equals(v) || "disable".equals(v) || "disabled".equals(v)) return "off";
        if ("1".equals(v) || "manual".equals(v) || "fixed".equals(v)) return "manual";
        if ("2".equals(v) || "auto".equals(v) || "adaptive".equals(v)) return "auto";
        return "auto";
    }

    private static int clampInferenceIntervalMs(int v) {
        if (v < INFERENCE_INTERVAL_MIN_MS) return INFERENCE_INTERVAL_MIN_MS;
        if (v > INFERENCE_INTERVAL_MAX_MS) return INFERENCE_INTERVAL_MAX_MS;
        return v;
    }

    private static int clampDetectionIntervalMs(int v) {
        if (v < DETECTION_INTERVAL_MIN_MS) return DETECTION_INTERVAL_MIN_MS;
        if (v > DETECTION_INTERVAL_MAX_MS) return DETECTION_INTERVAL_MAX_MS;
        return v;
    }

    private final BroadcastReceiver usbReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            String action = intent.getAction();
            if (UsbManager.ACTION_USB_DEVICE_ATTACHED.equals(action)) {
                Toast.makeText(context, "USB Device Attached", Toast.LENGTH_SHORT).show();
                discoverCameras(); // Refresh list
            } else if (UsbManager.ACTION_USB_DEVICE_DETACHED.equals(action)) {
                Toast.makeText(context, "USB Device Detached", Toast.LENGTH_SHORT).show();
                discoverCameras(); // Refresh list
            }
        }
    };

    // Native methods
    public native String stringFromJNI();
    public native boolean nativeInit(String cameraId, String cascadePath, String storagePath);
    public native boolean nativeInitFile(String filePath, String cascadePath, String storagePath);
    public native void nativeStart();
    public native void nativeStop();
    public native void nativeRequestCancelInit();
    public native void nativeSetMode(int mode);
    public native void nativeSetFlip(boolean flipX, boolean flipY);
    public native long nativeGetFlipGeneration();
    public native boolean nativeGetFrame(Bitmap bitmap);
    public native boolean nativeGetRtmpFrame(Bitmap bitmap);
    public native void nativeSetPreviewSurface(Surface surface);
    public native boolean nativeRenderFrameToSurface();
    public native void nativeConfigureExternalInput(boolean enabled, int backpressureMode, int queueCapacity);
    public native boolean nativePushFrameYuv420888(ByteBuffer yBuffer,
                                                   int yRowStride,
                                                   ByteBuffer uBuffer,
                                                   int uRowStride,
                                                   int uPixelStride,
                                                   ByteBuffer vBuffer,
                                                   int vRowStride,
                                                   int vPixelStride,
                                                   int width,
                                                   int height,
                                                   long timestampNs,
                                                   int rotationDegrees,
                                                   boolean mirrored);
    public native boolean nativePushFrameYuv420888Bytes(byte[] yBytes,
                                                        int yRowStride,
                                                        byte[] uBytes,
                                                        int uRowStride,
                                                        int uPixelStride,
                                                        byte[] vBytes,
                                                        int vRowStride,
                                                        int vPixelStride,
                                                        int width,
                                                        int height,
                                                        long timestampNs,
                                                        int rotationDegrees,
                                                        boolean mirrored);

    private static final int REQUEST_CODE_PICK_MEDIA = 2001;
    private static final int REQUEST_CODE_TAKE_PHOTO = 1003;
    /** 任务18 的 SAF 导入请求码已随 Task 2.1a 迁至 {@link EnrollmentAndModelUiController}。 */
    private String mockFilePath = null;
    private String currentPhotoPath;
    // 拍照输出 URI：授予跨 UID 相机后，消费完成须及时撤销（Q-CQ-B07-009）
    private Uri currentPhotoUri;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        AppLog.enter("MainActivity", "onCreate");
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);
        try {
            WindowMetrics m = WindowMetricsCalculator.getOrCreate().computeCurrentWindowMetrics(this);
            AppLog.i("MainActivity", "onCreate", "WindowMetrics=" + m.getBounds().toShortString());
        } catch (Throwable ignored) {
        }

        DeviceProfile profile = DeviceRuntime.get().getProfile();
        DeviceClass deviceClass = DeviceRuntime.get().getDeviceClass();

        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        selectedCameraId = String.valueOf(prefs.getInt(PREF_CAMERA_ID, 0));
        recognitionEventsVisible = prefs.getBoolean(PREF_EVENTS_VISIBLE, true);
        captureAutoEnabled = prefs.getBoolean(PREF_CAPTURE_AUTO, true);
        String schemeRaw = prefs.getString(PREF_CAPTURE_SCHEME, CaptureScheme.CAMERA2.name());
        preferredCaptureScheme = EngineViewModel.parseCaptureScheme(schemeRaw, CaptureScheme.CAMERA2);
        loadInferenceThrottleSettings(prefs);
        backgroundRunEnabled = prefs.getBoolean(PREF_BACKGROUND_RUN_ENABLED, false);
        hiddenPreviewEnabled = prefs.getBoolean(PREF_HIDDEN_PREVIEW_ENABLED, false);
        hiddenPreviewFlagSecure = prefs.getBoolean(PREF_HIDDEN_PREVIEW_FLAG_SECURE, false);

        cameraAdapter = new ArrayAdapter<>(this, android.R.layout.simple_spinner_item, new ArrayList<>());
        cameraAdapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);

        // cameraFragment 必须先于 bindMainScreen 初始化：bindMainScreen → refreshFlipFromPrefs
        // 会访问 cameraFragment.getFlipSourceKey()，此处若为 null 则启动即 NPE 闪退（bf9b009 引入）
        cameraFragment = new CameraFragment();
        getSupportFragmentManager().beginTransaction()
            .add(cameraFragment, "camera_fragment")
            .commitNow();

        bindMainScreen(true);
        bindBackgroundPrivacyControls();
        bindAssistantModuleEntry();
        // 「停止运行」通知 Action 的同进程回调（服务销毁/Activity 销毁时清除）。
        CameraForegroundService.setStopDelegate(this::stopMonitoring);

        if (switchAccelOpenCL != null) {
            switchAccelOpenCL.setChecked(prefs.getBoolean(PREF_ACCEL_OPENCL, false));
        }
        if (switchAccelMpp != null) {
            switchAccelMpp.setChecked(prefs.getBoolean(PREF_ACCEL_MPP, false));
        }
        if (switchAccelQualcomm != null) {
            switchAccelQualcomm.setChecked(prefs.getBoolean(PREF_ACCEL_QUALCOMM, false));
        }

        frameThread = new HandlerThread("FrameWorker");
        frameThread.start();
        frameHandler = new Handler(frameThread.getLooper());
        ExternalFrameSink sink = this::pushExternalYuv420888;
        camera2Capture = new Camera2CaptureController(this, sink, this, () -> getDeviceRotationDegrees());
        // M4-5：CameraX 绑定到 CameraForegroundService 的长生命周期 LifecycleOwner，
        // Activity ON_STOP 不再自动解绑采集；显式停止仍走 cameraSession.stop()。
        cameraXCapture = new CameraXCaptureController(
                this, CameraForegroundService.captureLifecycle(), sink, this, () -> getDeviceRotationDegrees());
        cameraSession = new CameraSessionCoordinator(camera2Capture, cameraXCapture);

        cameraFragment.setCallback(new CameraFragment.Callback() {
            @Override
            public void onCameraChanged() {
                refreshFlipFromPrefs(true);
                if (isRunning) {
                    stopMonitoring();
                    scheduleStartMonitoring(500);
                } else {
                    initEngine();
                }
            }
            @Override
            public void onInitEngine() { initEngine(); }
            @Override
            public void onStopMonitoring() { stopMonitoring(); }
            @Override
            public void onStartMonitoring(long delayMs) {
                scheduleStartMonitoring(delayMs);
            }
            @Override
            public void onCameraSpinnerInitialized(boolean initialized) {
                isSpinnerInitialized = initialized;
            }
        });
        engineViewModel = new ViewModelProvider(this).get(EngineViewModel.class);

        if (previewSurface == null) {
            frameBitmap = Bitmap.createBitmap(640, 480, Bitmap.Config.ARGB_8888);
            backBitmap = Bitmap.createBitmap(640, 480, Bitmap.Config.ARGB_8888);
            monitorView.setImageBitmap(frameBitmap);
        } else {
            try {
                previewSurface.getHolder().addCallback(previewSurfaceCallback);
            } catch (Throwable ignored) {
            }
        }
        monitorGestureDetector = new GestureDetector(this, new GestureDetector.SimpleOnGestureListener() {
            @Override
            public boolean onDoubleTap(MotionEvent e) {
                toggleFullscreen();
                return true;
            }
        });
        if (previewSurface != null) {
            previewSurface.setOnTouchListener((v, event) -> monitorGestureDetector != null && monitorGestureDetector.onTouchEvent(event));
        }
        if (monitorView != null) {
            monitorView.setOnTouchListener((v, event) -> monitorGestureDetector != null && monitorGestureDetector.onTouchEvent(event));
        }

        rvRecognitionEvents.setLayoutManager(new LinearLayoutManager(this));
        recognitionEventAdapter = new RecognitionEventAdapter();
        rvRecognitionEvents.setAdapter(recognitionEventAdapter);
        setRecognitionPanelVisible(recognitionEventsVisible, false);

        // Register USB Receiver
        IntentFilter filter = new IntentFilter();
        filter.addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED);
        filter.addAction(UsbManager.ACTION_USB_DEVICE_DETACHED);
        registerReceiver(usbReceiver, filter);

        // Discover Cameras
        discoverCameras();

        permissionStateMachine = new PermissionStateMachine(this, this::onPermissionStateChanged);
        permissionStateMachine.evaluate();
        if (!permissionStateMachine.isRuntimeGranted()) {
            permissionStateMachine.requestWithUserConfirmation();
        }

        // Frame Update Loop
        frameUpdater = new Runnable() {
            @Override
            public void run() {
                if (!isRunning || hiddenPreviewEnabled) {
                    frameUpdaterRunning = false;
                    return;
                }
                boolean ok;
                if (previewSurfaceReady) {
                    ok = nativeRenderFrameToSurface();
                } else {
                    Bitmap target;
                    synchronized (bitmapSwapLock) {
                        target = backBitmap;
                    }
                    ok = nativeGetFrame(target);
                }
                if (!ok) {
                    previewRenderFailStreak = Math.min(10_000, previewRenderFailStreak + 1);
                    if (frameHandler != null) {
                        frameHandler.postDelayed(this, 33);
                    }
                    return;
                }
                previewRenderFailStreak = 0;
                lastPreviewRenderOkRealtimeMs = SystemClock.elapsedRealtime();
                StatsRepository.getInstance().reportRenderTimeNs(System.nanoTime());

                handler.post(() -> {
                    if (!isRunning) return;
                    if (hiddenPreviewEnabled) {
                        frameUpdaterRunning = false;
                        return;
                    }
                    if (!previewSurfaceReady) {
                        synchronized (bitmapSwapLock) {
                            Bitmap tmp = frameBitmap;
                            frameBitmap = backBitmap;
                            backBitmap = tmp;
                        }
                        if (monitorView != null && frameBitmap != null) {
                            monitorView.setImageBitmap(frameBitmap);
                        }
                    }
                    if (!firstFrameReceived) {
                        firstFrameReceived = true;
                        mockFallbackHandler.removeCallbacks(mockFallbackRunnable);
                        if (frameBitmap != null) {
                            applyMonitorLayoutRule(frameBitmap.getWidth(), frameBitmap.getHeight());
                        } else {
                            applyMonitorLayoutRule(640, 480);
                        }
                        updateSystemReadyUi("首帧到达");
                        dispatchMonitoringDecision(monitoringCoordinator.onFirstFrameArrived(snapshotMonitoringInputs()));
                    }
                    if (frameHandler != null) {
                        frameHandler.postDelayed(frameUpdater, 16);
                    }
                });
            }
        };

        statsUpdater = new Runnable() {
            @Override
            public void run() {
                StatsSnapshot s = StatsRepository.getInstance().getSnapshot();
                String fpsText = (s.fps == null) ? "--" : String.format(Locale.US, "%.1f", s.fps);
                String capText = (s.captureFps == null) ? "--" : String.format(Locale.US, "%.1f", s.captureFps);
                tvFps.setText(String.format(Locale.US, "FPS: %s | CAP: %s", fpsText, capText));
                if (s.cpuPercent == null) {
                    tvCpu.setText("CPU: --");
                } else {
                    tvCpu.setText(String.format(Locale.US, "CPU: %.1f%%", s.cpuPercent));
                }
                if (s.memPssMb == null) {
                    tvMemory.setText("MEM: --");
                } else {
                    tvMemory.setText(String.format(Locale.US, "MEM: %.0fMB", s.memPssMb));
                }
                if (tvLatency != null) {
                    if (s.latencyMs == null) {
                        tvLatency.setText("LAT: --ms");
                    } else {
                        tvLatency.setText(String.format(Locale.US, "LAT: %.0fms", s.latencyMs));
                    }
                }
                // 任务15：沿用本循环 500ms 节奏，但能力状态只按 2s 节流刷新（p95/最近耗时保持新鲜，
                // 又不逐帧查询 JNI）；FPS/CAP/LAT/CPU/MEM 的既有节流不变。
                if (refreshRuntimeStatusIfDue(false)) {
                    updateDiagnosticsText();
                }
                handler.postDelayed(this, 500);
            }
        };
        handler.post(statsUpdater);

        // #1（第二波审查）：启动恢复已导入并激活的模型 profile，使实时管线在重启后生效。
        // 全程后台线程执行、失败不阻塞启动；结果只更新状态区文本。
        modelUi.restoreActiveProfileOnStartup();
    }

    @Override
    public void onConfigurationChanged(@NonNull Configuration newConfig) {
        super.onConfigurationChanged(newConfig);
        View root = getWindow().getDecorView();
        root.animate().alpha(0f).setDuration(150).setInterpolator(new LinearInterpolator()).withEndAction(() -> {
            setContentView(R.layout.activity_main);
            rebindViewsAfterConfigChange();
            View root2 = getWindow().getDecorView();
            root2.setAlpha(0f);
            root2.animate().alpha(1f).setDuration(150).setInterpolator(new LinearInterpolator()).start();
        }).start();
    }

    private void rebindViewsAfterConfigChange() {
        bindMainScreen(true);
        bindBackgroundPrivacyControls();
        bindAssistantModuleEntry();
        // 「停止运行」通知 Action 的同进程回调（服务销毁/Activity 销毁时清除）。
        CameraForegroundService.setStopDelegate(this::stopMonitoring);

        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        if (switchAccelOpenCL != null) {
            switchAccelOpenCL.setChecked(prefs.getBoolean(PREF_ACCEL_OPENCL, false));
        }
        if (switchAccelMpp != null) {
            switchAccelMpp.setChecked(prefs.getBoolean(PREF_ACCEL_MPP, false));
        }
        if (switchAccelQualcomm != null) {
            switchAccelQualcomm.setChecked(prefs.getBoolean(PREF_ACCEL_QUALCOMM, false));
        }

        if (frameBitmap != null) {
            monitorView.setImageBitmap(frameBitmap);
        }
        if (previewSurface != null) {
            try {
                previewSurface.getHolder().removeCallback(previewSurfaceCallback);
            } catch (Throwable ignored) {
            }
            try {
                previewSurface.getHolder().addCallback(previewSurfaceCallback);
            } catch (Throwable ignored) {
            }
        }
        monitorGestureDetector = new GestureDetector(this, new GestureDetector.SimpleOnGestureListener() {
            @Override
            public boolean onDoubleTap(MotionEvent e) {
                toggleFullscreen();
                return true;
            }
        });
        if (previewSurface != null) {
            previewSurface.setOnTouchListener((v, event) -> monitorGestureDetector != null && monitorGestureDetector.onTouchEvent(event));
        }
        monitorView.setOnTouchListener((v, event) -> monitorGestureDetector != null && monitorGestureDetector.onTouchEvent(event));

        if (rvRecognitionEvents != null) {
            rvRecognitionEvents.setLayoutManager(new LinearLayoutManager(this));
            if (recognitionEventAdapter != null) {
                rvRecognitionEvents.setAdapter(recognitionEventAdapter);
            }
        }
        setRecognitionPanelVisible(recognitionEventsVisible, false);

        if (isFullscreen) {
            if (recognitionTitle != null) recognitionTitle.setVisibility(View.GONE);
            if (panelSettings != null) panelSettings.setVisibility(View.GONE);
            if (panelRecognitionEvents != null) panelRecognitionEvents.setVisibility(View.GONE);
            if (videoWrapper != null) {
                FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) videoWrapper.getLayoutParams();
                lp.width = ViewGroup.LayoutParams.MATCH_PARENT;
                lp.height = ViewGroup.LayoutParams.MATCH_PARENT;
                videoWrapper.setLayoutParams(lp);
            }
            if (monitorView != null) monitorView.setScaleType(ImageView.ScaleType.CENTER_CROP);
        } else {
            if (recognitionTitle != null) recognitionTitle.setVisibility(View.VISIBLE);
            setRecognitionPanelVisible(recognitionEventsVisible, false);
            if (monitorView != null) monitorView.setScaleType(ImageView.ScaleType.FIT_CENTER);
            if (videoWrapper != null && frameBitmap != null) {
                videoWrapper.post(() -> applyMonitorLayoutRule(frameBitmap.getWidth(), frameBitmap.getHeight()));
            }
        }

        discoverCameras();
    }

    private void pickMediaFile() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        String[] mimetypes = {"image/*", "video/*"};
        intent.putExtra(Intent.EXTRA_MIME_TYPES, mimetypes);
        startActivityForResult(intent, REQUEST_CODE_PICK_MEDIA);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQUEST_CODE_PICK_MEDIA && resultCode == RESULT_OK) {
            if (data != null) {
                Uri uri = data.getData();
                if (uri != null) {
                    handleMockFileSelection(uri);
                }
            }
        } else if (requestCode == REQUEST_CODE_TAKE_PHOTO) {
            if (resultCode == RESULT_OK) {
                handleSystemCameraResult();
            }
            // 无论拍照成功与否，使用后都及时撤销跨 UID 授权（Q-CQ-B07-009）
            revokePhotoUriPermission();
        } else if (requestCode == 1002) {
            syncOverlaySwitchState();
        } else if (requestCode == EnrollmentAndModelUiController.REQUEST_CODE_IMPORT_MODEL && resultCode == RESULT_OK) {
            // 任务18 / #1：SAF 选择模型 ZIP 包 -> 后台导入（不在 UI 线程做重 IO）。
            if (data != null && data.getData() != null) {
                modelUi.importModelZip(data.getData());
            }
        }
    }

    private void dispatchTakePictureIntent() {
        Intent takePictureIntent = new Intent(MediaStore.ACTION_IMAGE_CAPTURE);
        if (takePictureIntent.resolveActivity(getPackageManager()) != null) {
            File photoFile = null;
            try {
                photoFile = createImageFile();
            } catch (IOException ex) {
                Toast.makeText(this, "Error creating file", Toast.LENGTH_SHORT).show();
                AppLog.e("MainActivity", "dispatchTakePictureIntent", "Create file failed", ex);
            }
            if (photoFile != null) {
                Uri photoURI = FileProvider.getUriForFile(this,
                        BuildConfig.APPLICATION_ID + ".fileprovider",
                        photoFile);
                currentPhotoUri = photoURI; // 记录 URI，消费完成后撤销（Q-CQ-B07-009）
                // WHY 单一来源：授权组装（flags + ClipData + EXTRA_OUTPUT）收敛到 PhotoUriGrant.applyTakePictureGrant
                PhotoUriGrant.applyTakePictureGrant(takePictureIntent, photoURI);
                startActivityForResult(takePictureIntent, REQUEST_CODE_TAKE_PHOTO);
            }
        } else {
             Toast.makeText(this, "No Camera App Found", Toast.LENGTH_SHORT).show();
        }
    }

    private File createImageFile() throws IOException {
        String timeStamp = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
        String imageFileName = "mock_capture_" + timeStamp + "_";
        File storageDir = new File(getCacheDir(), "captured_images");
        if (!storageDir.isDirectory() && !storageDir.mkdirs()) {
            throw new IOException("无法创建拍照缓存目录");
        }
        File image = File.createTempFile(
            imageFileName,  /* prefix */
            ".jpg",         /* suffix */
            storageDir      /* directory */
        );
        currentPhotoPath = image.getAbsolutePath();
        return image;
    }

    private void handleSystemCameraResult() {
        if (currentPhotoPath == null) return;

        mockFilePath = currentPhotoPath;
        selectedCameraId = null; // Mock Flag

        AppLog.i("MainActivity", "handleSystemCameraResult", "Photo captured: " + mockFilePath);
        Toast.makeText(this, "Photo Captured", Toast.LENGTH_SHORT).show();

        inferSelectedImage(mockFilePath);
        revokePhotoUriPermission(); // 消费完成，及时撤销跨 UID 授权（Q-CQ-B07-009）
    }

    /**
     * 撤销跨 UID 拍照授权：幂等，以与授予一致的掩码回收读写权限，避免授权残留（Q-CQ-B07-009）。
     */
    private void revokePhotoUriPermission() {
        if (currentPhotoUri == null) return;
        try {
            // WHY 单一来源：撤销调用收敛到 PhotoUriGrant.revoke，掩码与授予一致（Q-CQ-B07-009）
            PhotoUriGrant.revoke(this, currentPhotoUri);
        } catch (Exception ex) {
            AppLog.e("MainActivity", "revokePhotoUriPermission", "Revoke failed", ex);
        } finally {
            currentPhotoUri = null; // 无论成败都清空引用，保证只撤销一次
        }
    }

    /** 图像经单次管线识别；代次、媒体路径和模型空间共同作废迟到结果。 */
    private void inferSelectedImage(@NonNull String path) {
        if (isRunning) stopMonitoring();
        final long generation = singleImageGeneration.incrementAndGet();
        final String space = templateSpaceId;
        Toast.makeText(this, "正在识别图片…", Toast.LENGTH_SHORT).show();
        submitNamed(miscIoExecutor, "FaceImageInfer", () -> {
            String summary;
            try {
                String json = NativeBridge.nativeInferFaceFromImage(path, 5);
                summary = SingleImageResult.summary(json);
            } catch (Throwable t) {
                summary = "图片识别不可用，请先启动预览并激活模型";
            }
            final String result = summary;
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed() || isStopped || generation != singleImageGeneration.get()
                        || !path.equals(mockFilePath) || !space.equals(templateSpaceId)) return;
                new AlertDialog.Builder(this).setTitle("图片识别结果").setMessage(result)
                        .setPositiveButton("确定", null).show();
            });
        });
    }

    private void handleMockFileSelection(Uri uri) {
        if (uri == null) return;

        ProgressDialog progressDialog = new ProgressDialog(this);
        progressDialog.setTitle("加载 Mock 文件");
        progressDialog.setProgressStyle(ProgressDialog.STYLE_HORIZONTAL);
        progressDialog.setIndeterminate(true);
        progressDialog.setCancelable(true);
        progressDialog.setMessage("准备读取…");
        progressDialog.show();

        final java.util.concurrent.atomic.AtomicBoolean cancelled = new java.util.concurrent.atomic.AtomicBoolean(false);
        progressDialog.setOnCancelListener(d -> cancelled.set(true));

        submitNamed(miscIoExecutor, "MockFileLoad", () -> {
            try {
                String displayName = "mock_source";
                long totalBytes = -1L;
                try (Cursor c = getContentResolver().query(uri, null, null, null, null)) {
                    if (c != null && c.moveToFirst()) {
                        int nameIndex = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                        if (nameIndex >= 0) {
                            String n = c.getString(nameIndex);
                            if (n != null && !n.trim().isEmpty()) displayName = n.trim();
                        }
                        int sizeIndex = c.getColumnIndex(OpenableColumns.SIZE);
                        if (sizeIndex >= 0) {
                            long s = c.getLong(sizeIndex);
                            if (s > 0) totalBytes = s;
                        }
                    }
                } catch (Throwable ignored) {
                }

                String ext = "";
                try {
                    int dot = displayName.lastIndexOf('.');
                    if (dot >= 0 && dot < displayName.length() - 1) {
                        ext = displayName.substring(dot + 1);
                    }
                } catch (Throwable ignored) {
                }
                ext = CameraFragment.sanitizeExtension(ext);

                // ---- Magic number pre-check ----
                String magicCheckErr = null;
                try (java.io.InputStream magicIs = getContentResolver().openInputStream(uri)) {
                    if (magicIs != null) {
                        byte[] magic = new byte[16];
                        int magicN = magicIs.read(magic);
                        String hexMagic = CameraFragment.bytesToHex(magic, Math.max(0, magicN));
                        AppLog.i("MockMode", "handleMockFileSelection", "Magic bytes: " + hexMagic + " ext=" + ext);
                        if (!CameraFragment.isValidMagicNumber(magic, magicN, ext)) {
                            magicCheckErr = "不支持的文件格式或文件已损坏（魔数校验失败）";
                            AppLog.w("MockMode", "handleMockFileSelection",
                                "Magic check REJECTED: " + hexMagic + " ext=" + ext);
                        } else {
                            AppLog.i("MockMode", "handleMockFileSelection",
                                "Magic check PASSED: " + hexMagic + " ext=" + ext);
                        }
                    }
                } catch (Throwable t) {
                    AppLog.w("MockMode", "handleMockFileSelection", "Magic read error: " + t.getMessage());
                }
                if (magicCheckErr != null) {
                    String finalErrMsg = magicCheckErr;
                    runOnUiThread(() -> {
                        try { progressDialog.dismiss(); } catch (Throwable ignored) {}
                        Toast.makeText(MainActivity.this, finalErrMsg, Toast.LENGTH_LONG).show();
                    });
                    return;
                }

                java.io.File root = null;
                try {
                    root = getExternalCacheDir();
                } catch (Throwable ignored) {
                }
                if (root == null) root = getCacheDir();

                String timeStamp = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
                String saveName = "mock_source_" + timeStamp + (ext.isEmpty() ? ".dat" : ("." + ext));
                java.io.File outFile = new java.io.File(root, saveName);

                long copied = 0L;
                long startMs = SystemClock.elapsedRealtime();
                final long[] lastUiMs = {0L};
                boolean ok = false;
                String err = null;

                AppLog.i("MockMode", "handleMockFileSelection",
                    "Copy start: name=" + saveName + " ext=" + ext +
                    " totalBytes=" + totalBytes + " dest=" + outFile.getAbsolutePath());

                // totalBytes 在查询块内被重赋值，故为进度回调取一份 final 快照（仅用于展示）。
                final long totalForProgress = totalBytes;
                try (java.io.InputStream is = getContentResolver().openInputStream(uri)) {
                    if (is == null) throw new IOException("无法打开输入流");
                    try (java.io.BufferedInputStream bis = new java.io.BufferedInputStream(is, 1024 * 1024);
                         java.io.FileOutputStream fos = new java.io.FileOutputStream(outFile)) {

                        if (totalBytes > 0) {
                            final int maxKb = (int) Math.min(Integer.MAX_VALUE, Math.max(1L, totalBytes / 1024L));
                            int finalMaxKb = maxKb;
                            runOnUiThread(() -> {
                                progressDialog.setIndeterminate(false);
                                progressDialog.setMax(finalMaxKb);
                            });
                        }

                        byte[] buffer = new byte[1024 * 1024];
                        CameraFragment.BoundedStreamCopy.Result r = CameraFragment.BoundedStreamCopy.copy(
                                bis, fos, buffer,
                                CameraFragment.MAX_MOCK_IMPORT_BYTES,
                                CameraFragment.MAX_MOCK_IMPORT_MILLIS,
                                cancelled::get,
                                SystemClock::elapsedRealtime,
                                p -> {
                                    long nowMs = SystemClock.elapsedRealtime();
                                    if (nowMs - lastUiMs[0] >= 350) {
                                        lastUiMs[0] = nowMs;
                                        long elapsedMs = Math.max(1L, nowMs - startMs);
                                        double speed = (p.bytesCopied / 1024.0) / (elapsedMs / 1000.0);
                                        String msg = "已复制 " + CameraFragment.formatBytes(p.bytesCopied) +
                                                (totalForProgress > 0 ? (" / " + CameraFragment.formatBytes(totalForProgress)) : "") +
                                                "  速度 " + String.format(Locale.US, "%.1f", speed) + " KB/s";
                                        int progressKb = (int) Math.min(Integer.MAX_VALUE, Math.max(0L, p.bytesCopied / 1024L));
                                        runOnUiThread(() -> {
                                            try {
                                                progressDialog.setMessage(msg);
                                                if (!progressDialog.isIndeterminate()) {
                                                    progressDialog.setProgress(progressKb);
                                                }
                                            } catch (Throwable ignored) {
                                            }
                                        });
                                    }
                                });

                        fos.flush();
                        copied = r.bytesCopied;
                        if (r.status == CameraFragment.BoundedStreamCopy.Status.OK) {
                            ok = true;
                        } else {
                            err = CameraFragment.BoundedStreamCopy.messageFor(r.status);
                        }
                    }
                } catch (Throwable t) {
                    err = t.getMessage();
                }

                long elapsedMs = Math.max(1L, SystemClock.elapsedRealtime() - startMs);

                boolean finalOk = ok;
                String finalErr = err;
                long finalCopied = copied;
                String finalDisplayName = displayName;
                String finalOutPath = outFile.getAbsolutePath();
                BitmapFactory.Options imageBounds = new BitmapFactory.Options();
                imageBounds.inJustDecodeBounds = true;
                BitmapFactory.decodeFile(finalOutPath, imageBounds);
                final boolean stillImage = imageBounds.outWidth > 0 && imageBounds.outHeight > 0;
                runOnUiThread(() -> {
                    try { progressDialog.dismiss(); } catch (Throwable ignored) {}
                    if (!finalOk) {
                        try { if (outFile.exists()) outFile.delete(); } catch (Throwable ignored) {}
                        AppLog.e("MockMode", "handleMockFileSelection",
                            "Copy FAILED: err=" + finalErr + " copied=" + finalCopied + " elapsedMs=" + elapsedMs);
                        Toast.makeText(MainActivity.this, "加载失败: " + finalErr, Toast.LENGTH_LONG).show();
                        return;
                    }

                    AppLog.i("MockMode", "handleMockFileSelection",
                        "Copy COMPLETE: path=" + finalOutPath + " copied=" + finalCopied +
                        " elapsedMs=" + elapsedMs + " speedKBps=" + (finalCopied / 1024L * 1000L / elapsedMs));

                    mockFilePath = finalOutPath;
                    selectedCameraId = null;
                    isSpinnerInitialized = true;
                    refreshFlipFromPrefs(true);

                    AppLog.i("MainActivity", "handleMockFileSelection",
                            "Mock file ready: " + finalOutPath + " copied=" + finalCopied + " name=" + finalDisplayName);
                    Toast.makeText(MainActivity.this, "Mock 源已就绪: " + finalDisplayName, Toast.LENGTH_SHORT).show();

                    if (stillImage) {
                        inferSelectedImage(finalOutPath);
                    } else if (isRunning) {
                        stopMonitoring();
                        scheduleStartMonitoring(500);
                    } else {
                        initEngine();
                    }
                });
            } catch (Throwable mainThreadCrash) {
                AppLog.e("MainActivity", "handleMockFileSelection", "未捕获的 Mock 文件加载异常", mainThreadCrash);
                runOnUiThread(() -> {
                    try { progressDialog.dismiss(); } catch (Throwable ignored) {}
                    Toast.makeText(MainActivity.this, "加载文件遇到严重异常: " + mainThreadCrash.getMessage(), Toast.LENGTH_LONG).show();
                });
            }
        });
    }

    private static String sanitizeExtension(String ext) {
        if (ext == null) return "";
        String s = ext.trim();
        if (s.isEmpty()) return "";
        if (s.length() > 10) s = s.substring(0, 10);
        if (!s.matches("^[A-Za-z0-9]+$")) return "";
        return s.toLowerCase(Locale.ROOT);
    }

    private static String bytesToHex(byte[] bytes, int len) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < len && i < bytes.length; i++) {
            sb.append(String.format(Locale.US, "%02X", bytes[i] & 0xFF));
            if ((i + 1) % 4 == 0 && i < len - 1) sb.append(' ');
        }
        return sb.toString();
    }

    private static boolean isValidMagicNumber(byte[] magic, int len, String ext) {
        if (len < 2) return false;
        // Common file format magic signatures
        // JPEG: FF D8 FF
        if (len >= 3 && (magic[0] & 0xFF) == 0xFF && (magic[1] & 0xFF) == 0xD8 && (magic[2] & 0xFF) == 0xFF) return true;
        // PNG: 89 50 4E 47
        if (len >= 4 && (magic[0] & 0xFF) == 0x89 && magic[1] == 0x50 && magic[2] == 0x4E && magic[3] == 0x47) return true;
        // BMP: 42 4D
        if (len >= 2 && magic[0] == 0x42 && magic[1] == 0x4D) return true;
        // WEBP (RIFF....WEBP): 52 49 46 46 xx xx xx xx 57 45 42 50
        if (len >= 12 && magic[0] == 0x52 && magic[1] == 0x49 && magic[2] == 0x46 && magic[3] == 0x46
            && magic[8] == 0x57 && magic[9] == 0x45 && magic[10] == 0x42 && magic[11] == 0x50) return true;
        // MP4/M4V (ftyp): xx xx xx xx 66 74 79 70
        if (len >= 8 && magic[4] == 0x66 && magic[5] == 0x74 && magic[6] == 0x79 && magic[7] == 0x70) return true;
        // AVI (RIFF....AVI ): 52 49 46 46 xx xx xx xx 41 56 49 20
        if (len >= 12 && magic[0] == 0x52 && magic[1] == 0x49 && magic[2] == 0x46 && magic[3] == 0x46
            && magic[8] == 0x41 && magic[9] == 0x56 && magic[10] == 0x49 && magic[11] == 0x20) return true;
        // Fallback: if the extension is known but magic unknown, accept anyway (allow extension-only check)
        String knownExts = "jpg,jpeg,png,bmp,webp,mp4,m4v,avi,mov,3gp,mkv,wmv,flv,dat";
        return knownExts.contains(ext);
    }

    private static String formatBytes(long bytes) {
        if (bytes < 0) return "--";
        double b = bytes;
        if (b < 1024) return String.format(Locale.US, "%.0fB", b);
        b /= 1024.0;
        if (b < 1024) return String.format(Locale.US, "%.1fKB", b);
        b /= 1024.0;
        if (b < 1024) return String.format(Locale.US, "%.1fMB", b);
        b /= 1024.0;
        return String.format(Locale.US, "%.2fGB", b);
    }

    private void startMonitoring() {
        AppLog.enter("MainActivity", "startMonitoring");
        dispatchMonitoringDecision(monitoringCoordinator.onStartRequested(snapshotMonitoringInputs(), null));
    }

    // 统一入口：延迟启动监控（stop 后重启 / Surface 恢复 / 相机切换 / Mock 切换等），携代次排程。
    // 调度前先拦截 Activity 已销毁/正在结束的无效调度；回调内取消门：
    // 代次已变（用户 STOP/撤权/Activity 停止/销毁）则陈旧触发不执行。
    private void scheduleStartMonitoring(long delayMs) {
        if (isFinishing() || isDestroyed() || isStopped) return;
        final int scheduledGen = monitoringCoordinator.currentGeneration();
        handler.postDelayed(() -> {
            // 取消门：代次已变（Activity 停止/撤权/销毁）则陈旧任务不执行
            if (!monitoringCoordinator.isCurrentGeneration(scheduledGen)) return;
            if (isFinishing() || isDestroyed() || isStopped) return;
            startMonitoring();
        }, Math.max(0L, delayMs));
    }

    private String runInputPreflight(boolean wantCamera, boolean wantMock) {
        if (wantCamera) {
            return runCameraPreflight();
        }
        if (wantMock) {
            return runMockPreflight();
        }
        return "";
    }

    private String runCameraPreflight() {
        try {
            CameraManager mgr = (CameraManager) getSystemService(CAMERA_SERVICE);
            if (mgr == null) return "相机预检失败：CameraManager 不可用";
            CameraCharacteristics chars = mgr.getCameraCharacteristics(selectedCameraId);
            StreamConfigurationMap map = chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
            Size[] sizes = map != null ? map.getOutputSizes(ImageFormat.YUV_420_888) : null;
            Range<Integer>[] fpsRanges = chars.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES);

            Size chosen = CameraFragment.chooseBestSizeNoMoreThan1080p(sizes);
            Range<Integer> fps = CameraFragment.chooseBestFpsNoMoreThan60(fpsRanges);

            StringBuilder sb = new StringBuilder();
            sb.append("相机预检: Cam ").append(selectedCameraId);
            sb.append("\n输出: ").append(chosen == null ? "未知" : (chosen.getWidth() + "x" + chosen.getHeight()));
            sb.append("\n帧率: ").append(fps == null ? "未知" : (fps.getLower() + "-" + fps.getUpper()));
            sb.append("\n策略: 输入≤1080p60；推理固定640x480");
            return sb.toString();
        } catch (Throwable t) {
            return "相机预检失败: " + t.getMessage();
        }
    }

    private String runMockPreflight() {
        try {
            String path = mockFilePath;
            if (path == null || path.isEmpty()) return "Mock预检失败：未选择输入";
            Uri parsed = Uri.parse(path);
            String scheme = parsed.getScheme();
            if (scheme != null && !scheme.isEmpty() && !"file".equalsIgnoreCase(scheme)) {
                return "Mock预检: URL 源（无法预读元数据，运行时将自动降档到≤1080p60，推理640x480）";
            }

            File f = toSafeAppFile(path);
            if (f == null) return "Mock预检失败：文件路径不受信任";
            if (!f.exists()) return "Mock预检: 文件不存在";

            Integer w = null;
            Integer h = null;
            Integer rot = null;
            Integer bitrate = null;
            Float fps = null;

            try {
                MediaMetadataRetriever mmr = new MediaMetadataRetriever();
                mmr.setDataSource(f.getAbsolutePath());
                String sw = mmr.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_WIDTH);
                String sh = mmr.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_HEIGHT);
                String sr = mmr.extractMetadata(MediaMetadataRetriever.METADATA_KEY_VIDEO_ROTATION);
                String sb = mmr.extractMetadata(MediaMetadataRetriever.METADATA_KEY_BITRATE);
                String sfps = mmr.extractMetadata(MediaMetadataRetriever.METADATA_KEY_CAPTURE_FRAMERATE);
                if (sw != null) w = Integer.parseInt(sw);
                if (sh != null) h = Integer.parseInt(sh);
                if (sr != null) rot = Integer.parseInt(sr);
                if (sb != null) bitrate = Integer.parseInt(sb);
                if (sfps != null) fps = Float.parseFloat(sfps);
                mmr.release();
            } catch (Throwable t) {
                AppLog.w("MockMode", "runMockPreflight", "MediaMetadataRetriever failed: " + t.getMessage());
            }

            if (w == null || h == null) {
                try {
                    BitmapFactory.Options opt = new BitmapFactory.Options();
                    opt.inJustDecodeBounds = true;
                    BitmapFactory.decodeFile(f.getAbsolutePath(), opt);
                    if (opt.outWidth > 0 && opt.outHeight > 0) {
                        w = opt.outWidth;
                        h = opt.outHeight;
                    }
                } catch (Throwable t) {
                    AppLog.w("MockMode", "runMockPreflight", "BitmapFactory decodeBounds failed: " + t.getMessage());
                }
            }

            boolean oversize = (w != null && h != null) && (Math.max(w, h) > 1920 || Math.min(w, h) > 1080);
            boolean overFps = fps != null && fps > 60.5f;

            StringBuilder sb = new StringBuilder();
            sb.append("Mock预检: ").append(f.getName());
            sb.append("\n尺寸: ").append(w == null ? "未知" : (w + "x" + h));
            if (rot != null) sb.append(" rot=").append(rot);
            if (fps != null) sb.append("\n帧率: ").append(String.format(Locale.US, "%.2f", fps));
            if (bitrate != null) sb.append("\n码率: ").append(bitrate);
            if (oversize || overFps) {
                sb.append("\n提示: 输入超规格，将自动降档到≤1080p60，推理640x480");
            } else {
                sb.append("\n策略: 输入≤1080p60；推理固定640x480");
            }
            return sb.toString();
        } catch (Throwable t) {
            return "Mock预检失败: " + t.getMessage();
        }
    }

    private File toSafeAppFile(String path) {
        try {
            File f = new File(path);
            File canonical = f.getCanonicalFile();
            File cacheDir = getCacheDir() == null ? null : getCacheDir().getCanonicalFile();
            File filesDir = getFilesDir() == null ? null : getFilesDir().getCanonicalFile();
            if (isUnderDir(canonical, cacheDir) || isUnderDir(canonical, filesDir)) {
                return canonical;
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    private boolean isUnderDir(File target, File base) {
        if (target == null || base == null) return false;
        try {
            String basePath = base.getCanonicalPath();
            String targetPath = target.getCanonicalPath();
            return targetPath.equals(basePath) || targetPath.startsWith(basePath + File.separator);
        } catch (Throwable ignored) {
            return false;
        }
    }

    private static Size chooseBestSizeNoMoreThan1080p(Size[] sizes) {
        if (sizes == null || sizes.length == 0) return null;
        Size best = null;
        long bestArea = -1;
        for (Size s : sizes) {
            if (s == null) continue;
            int w = s.getWidth();
            int h = s.getHeight();
            boolean ok = (w <= 1920 && h <= 1080) || (w <= 1080 && h <= 1920);
            if (!ok) continue;
            long area = (long) w * (long) h;
            if (area > bestArea) {
                bestArea = area;
                best = s;
            }
        }
        if (best != null) return best;
        for (Size s : sizes) {
            if (s == null) continue;
            int w = s.getWidth();
            int h = s.getHeight();
            long area = (long) w * (long) h;
            if (area > bestArea) {
                bestArea = area;
                best = s;
            }
        }
        return best;
    }

    private static Range<Integer> chooseBestFpsNoMoreThan60(Range<Integer>[] ranges) {
        if (ranges == null || ranges.length == 0) return null;
        Range<Integer> best = null;
        for (Range<Integer> r : ranges) {
            if (r == null) continue;
            Integer lower = r.getLower();
            Integer upper = r.getUpper();
            if (lower == null || upper == null) continue;
            if (upper > 60) continue;
            if (best == null) {
                best = r;
                continue;
            }
            int bestUpper = best.getUpper();
            int bestLower = best.getLower();
            if (upper > bestUpper) {
                best = r;
            } else if (upper == bestUpper && lower < bestLower) {
                best = r;
            }
        }
        if (best != null) return best;
        for (Range<Integer> r : ranges) {
            if (r == null) continue;
            Integer upper = r.getUpper();
            if (upper != null && upper <= 60) return r;
        }
        return ranges[0];
    }

    private void handleOverlayToggle(boolean enabled) {
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().putBoolean(PREF_OVERLAY_ENABLED, enabled).apply();
        if (enabled) {
            boolean granted = Build.VERSION.SDK_INT < 23 || Settings.canDrawOverlays(this);
            if (granted) {
                startService(new Intent(this, StatusService.class));
            } else {
                getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().putBoolean(PREF_OVERLAY_ENABLED, false).apply();
                if (Build.VERSION.SDK_INT < 23) {
                    Toast.makeText(this, "当前系统版本不支持悬浮窗权限设置入口", Toast.LENGTH_SHORT).show();
                    setOverlaySwitchCheckedSilently(false);
                    return;
                }
                Intent intent = new Intent(Settings.ACTION_MANAGE_OVERLAY_PERMISSION, Uri.parse("package:" + getPackageName()));
                new AlertDialog.Builder(this)
                        .setTitle("需要悬浮窗权限")
                        .setMessage("开启悬浮窗将显示 FPS/CPU/MEM 指标，需要在系统设置授予“在其他应用上层显示”。")
                        .setPositiveButton("打开设置", (d, w) -> startActivityForResult(intent, 1002))
                        .setNegativeButton("取消", null)
                        .show();
                setOverlaySwitchCheckedSilently(false);
                return;
            }
        } else {
            stopService(new Intent(this, StatusService.class));
        }
        handler.postDelayed(this::syncOverlaySwitchState, 200);
    }

    // ==================== A4-3：桌面助手模块开关与入口 ====================

    /**
     * 仅在设置面板末尾追加“桌面助手模块”开关与进入按钮；默认关闭时既有主流程零变化。
     */
    private void bindAssistantModuleEntry() {
        View settings = findViewById(R.id.panel_settings);
        if (!(settings instanceof ViewGroup)) {
            return;
        }
        ViewGroup group = (ViewGroup) settings;
        if (group.getChildCount() == 0 || !(group.getChildAt(0) instanceof LinearLayout)) {
            return;
        }
        LinearLayout container = (LinearLayout) group.getChildAt(0);
        Switch toggle = new Switch(this);
        toggle.setText("桌面助手模块");
        toggle.setTextColor(0xFFFFFFFF);
        toggle.setChecked(AssistantModuleConfig.isAssistantModeEnabled(this));
        assistantEntryButton = new Button(this);
        assistantEntryButton.setText("进入桌面助手");
        applyAssistantEntryEnabled(AssistantModuleConfig.isAssistantModeEnabled(this));
        toggle.setOnCheckedChangeListener((buttonView, isChecked) -> {
            AssistantModuleConfig.setAssistantModeEnabled(MainActivity.this, isChecked);
            applyAssistantEntryEnabled(isChecked);
        });
        assistantEntryButton.setOnClickListener(v -> {
            boolean enabled = AssistantModuleConfig.isAssistantModeEnabled(MainActivity.this);
            if (!AssistantUiPresenter.shouldLaunchAssistant(enabled)) {
                Toast.makeText(MainActivity.this, "请先开启桌面助手模块", Toast.LENGTH_SHORT).show();
                return;
            }
            startActivity(new Intent(MainActivity.this, AssistantLockActivity.class));
        });
        container.addView(toggle);
        container.addView(assistantEntryButton);
    }

    private void applyAssistantEntryEnabled(boolean enabled) {
        if (assistantEntryButton != null) {
            assistantEntryButton.setEnabled(enabled);
            assistantEntryButton.setAlpha(enabled ? 1f : 0.5f);
        }
    }

    // ==================== M4-5：后台运行与隐藏预览 ====================

    private void bindBackgroundPrivacyControls() {
        switchBackgroundRun = findViewById(R.id.switch_background_run);
        switchHiddenPreview = findViewById(R.id.switch_hidden_preview);
        switchHiddenPreviewFlagSecure = findViewById(R.id.switch_hidden_preview_flag_secure);

        if (switchBackgroundRun != null) {
            switchBackgroundRun.setOnCheckedChangeListener(null);
            switchBackgroundRun.setChecked(backgroundRunEnabled);
            switchBackgroundRun.setOnCheckedChangeListener((v, checked) -> handleBackgroundRunToggle(checked));
        }
        if (switchHiddenPreview != null) {
            switchHiddenPreview.setOnCheckedChangeListener(null);
            switchHiddenPreview.setChecked(hiddenPreviewEnabled);
            switchHiddenPreview.setOnCheckedChangeListener((v, checked) -> handleHiddenPreviewToggle(checked));
        }
        if (switchHiddenPreviewFlagSecure != null) {
            switchHiddenPreviewFlagSecure.setOnCheckedChangeListener(null);
            switchHiddenPreviewFlagSecure.setChecked(hiddenPreviewFlagSecure);
            switchHiddenPreviewFlagSecure.setOnCheckedChangeListener((v, checked) -> handleHiddenFlagSecureToggle(checked));
        }
        applyHiddenPreviewState();
    }

    private void handleBackgroundRunToggle(boolean enabled) {
        backgroundRunEnabled = enabled;
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putBoolean(PREF_BACKGROUND_RUN_ENABLED, enabled).apply();
        if (isRunning) {
            if (enabled) CameraForegroundService.start(this);
            else CameraForegroundService.stop(this);
        }
    }

    private void handleHiddenPreviewToggle(boolean enabled) {
        hiddenPreviewEnabled = enabled;
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putBoolean(PREF_HIDDEN_PREVIEW_ENABLED, enabled).apply();
        applyHiddenPreviewState();
    }

    private void handleHiddenFlagSecureToggle(boolean enabled) {
        hiddenPreviewFlagSecure = enabled;
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                .putBoolean(PREF_HIDDEN_PREVIEW_FLAG_SECURE, enabled).apply();
        applyHiddenPreviewState();
    }

    private void applyHiddenPreviewState() {
        CameraForegroundService.HiddenPreviewPolicy.apply(
                hiddenPreviewEnabled,
                hiddenPreviewFlagSecure,
                lastMonitoringStatusText,
                new CameraForegroundService.HiddenPreviewPolicy.Ui() {
                    @Override
                    public void setPreviewVisible(boolean visible) {
                        if (previewSurface != null) {
                            previewSurface.setVisibility(visible ? View.VISIBLE : View.GONE);
                        }
                        if (monitorView != null) {
                            monitorView.setVisibility(visible && !previewSurfaceReady ? View.VISIBLE : View.GONE);
                        }
                    }

                    @Override
                    public void setRecognitionPanelVisible(boolean visible) {
                        if (panelRecognitionEvents != null) {
                            panelRecognitionEvents.setVisibility(
                                    visible && recognitionEventsVisible ? View.VISIBLE : View.GONE);
                        }
                        if (!visible && rvRecognitionEvents != null) {
                            // 换一个新适配器即清空已有人名/得分条目，恢复时不回放旧识别结果。
                            recognitionEventAdapter = new RecognitionEventAdapter();
                            rvRecognitionEvents.setAdapter(recognitionEventAdapter);
                        } else if (visible && rvRecognitionEvents != null && recognitionEventAdapter != null) {
                            rvRecognitionEvents.setAdapter(recognitionEventAdapter);
                        }
                    }

                    @Override
                    public void setOverlayVisible(boolean visible) {
                        if (tvOverlayStatus != null) {
                            tvOverlayStatus.setVisibility(
                                    visible && lastOverlaySemanticVisible ? View.VISIBLE : View.GONE);
                        }
                    }

                    @Override
                    public void setStatusText(String text) {
                        lastMonitoringStatusText = text;
                        if (tvStatus != null) tvStatus.setText(text);
                    }

                    @Override
                    public void setFlagSecure(boolean enabled) {
                        if (enabled) {
                            getWindow().setFlags(WindowManager.LayoutParams.FLAG_SECURE,
                                    WindowManager.LayoutParams.FLAG_SECURE);
                        } else {
                            getWindow().clearFlags(WindowManager.LayoutParams.FLAG_SECURE);
                        }
                    }
                });

        if (CameraForegroundService.BackgroundPolicy.shouldPrunePreviewUpdater(
                backgroundRunEnabled, isStopped, hiddenPreviewEnabled)) {
            pruneFrameUpdater();
        } else if (isRunning) {
            ensureFrameUpdater();
        }
    }

    private void ensureFrameUpdater() {
        if (!isRunning || hiddenPreviewEnabled || frameHandler == null || frameUpdater == null) return;
        if (frameUpdaterRunning) return;
        frameUpdaterRunning = true;
        frameHandler.post(frameUpdater);
    }

    private void pruneFrameUpdater() {
        frameUpdaterRunning = false;
        if (frameHandler != null && frameUpdater != null) {
            frameHandler.removeCallbacks(frameUpdater);
        }
    }

    /** 隐藏预览只停本机渲染；相机 RTMP 推流活跃时带框叠加帧消费端仍活跃。 */
    boolean isRtmpOverlayConsumerActive() {
        return CameraForegroundService.HiddenPreviewPolicy.isRtmpOverlayConsumerActive(
                rtmpStream.isRtmpOverlayConsumerActive());
    }

    private void syncOverlaySwitchState() {
        if (switchOverlay == null) return;
        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        boolean desired = prefs.getBoolean(PREF_OVERLAY_ENABLED, false);
        boolean granted = Build.VERSION.SDK_INT < 23 || Settings.canDrawOverlays(this);
        boolean running = isServiceRunning(StatusService.class);

        if (!running && prefs.getBoolean(PREF_OVERLAY_RUNNING, false)) {
            prefs.edit().putBoolean(PREF_OVERLAY_RUNNING, false).apply();
        }
        if (running && !desired) {
            desired = true;
            prefs.edit().putBoolean(PREF_OVERLAY_ENABLED, true).apply();
        }

        if (!granted) {
            if (running) {
                stopService(new Intent(this, StatusService.class));
                running = false;
            }
            if (desired) {
                prefs.edit().putBoolean(PREF_OVERLAY_ENABLED, false).apply();
                desired = false;
            }
        } else {
            if (desired && !running) {
                startService(new Intent(this, StatusService.class));
                handler.postDelayed(this::syncOverlaySwitchState, 200);
            } else if (!desired && running) {
                stopService(new Intent(this, StatusService.class));
                running = false;
            }
        }

        setOverlaySwitchCheckedSilently(running);
    }

    private void setOverlaySwitchCheckedSilently(boolean checked) {
        if (switchOverlay == null) return;
        switchOverlay.setOnCheckedChangeListener(null);
        switchOverlay.setChecked(checked);
        switchOverlay.setOnCheckedChangeListener(overlaySwitchListener);
    }

    private boolean isServiceRunning(Class<?> serviceClass) {
        try {
            ActivityManager am = (ActivityManager) getSystemService(Context.ACTIVITY_SERVICE);
            if (am == null) return false;
            List<ActivityManager.RunningServiceInfo> services = am.getRunningServices(Integer.MAX_VALUE);
            if (services == null) return false;
            String target = serviceClass.getName();
            for (ActivityManager.RunningServiceInfo s : services) {
                ComponentName cn = s.service;
                if (cn != null && target.equals(cn.getClassName())) {
                    return true;
                }
            }
        } catch (Throwable ignored) {
        }
        return false;
    }

    private void showExitDialog() {
        new AlertDialog.Builder(this)
                .setTitle("退出")
                .setMessage("请选择退出方式：\n\n安全退出（推荐）：释放资源并从最近任务移除，但系统不保证立刻杀死进程。\n强退（不推荐）：在安全退出基础上强制结束进程，可能影响未完成的后台工作。")
                .setPositiveButton("安全退出(推荐)", (d, w) -> performExit(false))
                .setNeutralButton("强退(不推荐)", (d, w) -> {
                    new AlertDialog.Builder(this)
                            .setTitle("强退确认")
                            .setMessage("强退会在清理资源后强制结束进程。\n\n可能风险：\n- 未写完的日志/文件被截断\n- 正在执行的后台任务被中断\n\n仍要继续吗？")
                            .setPositiveButton("继续强退", (d2, w2) -> performExit(true))
                            .setNegativeButton("取消", null)
                            .show();
                })
                .setNegativeButton("取消", null)
                .show();
    }

    private void performExit(boolean forceQuit) {
        try {
            if (isRunning) {
                stopMonitoring();
            }
        } catch (Throwable ignored) {
        }
        try {
            getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().putBoolean(PREF_OVERLAY_ENABLED, false).apply();
            stopService(new Intent(this, StatusService.class));
        } catch (Throwable ignored) {
        }
        try {
            finishAndRemoveTask();
        } catch (Throwable ignored) {
            try {
                finishAffinity();
            } catch (Throwable ignored2) {
                finish();
            }
        }
        if (forceQuit) {
            try {
                Handler h = new Handler(Looper.getMainLooper());
                h.postDelayed(() -> {
                    try {
                        android.os.Process.killProcess(android.os.Process.myPid());
                    } catch (Throwable ignored) {
                    }
                    try {
                        System.exit(0);
                    } catch (Throwable ignored) {
                    }
                }, 350);
            } catch (Throwable ignored) {
            }
        }
    }

    private void stopMonitoring() {
        singleImageGeneration.incrementAndGet();
        AppLog.enter("MainActivity", "stopMonitoring");
        dispatchMonitoringDecision(monitoringCoordinator.onStopRequested(snapshotMonitoringInputs(), null));
    }

    private void initEngine() {
        AppLog.enter("MainActivity", "initEngine");

        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        try {
            // M2-2c：VF_USE_* 为主键；RK_USE_* 同步写入以兼容旧版核心（C++ 侧 VF 优先、RK 回退）。
            android.system.Os.setenv("VF_USE_OPENCL", prefs.getBoolean(PREF_ACCEL_OPENCL, false) ? "1" : "0", true);
            android.system.Os.setenv("VF_USE_LIBYUV", prefs.getBoolean(PREF_ACCEL_LIBYUV, true) ? "1" : "0", true);
            android.system.Os.setenv("VF_USE_MPP", prefs.getBoolean(PREF_ACCEL_MPP, false) ? "1" : "0", true);
            android.system.Os.setenv("VF_USE_QUALCOMM", prefs.getBoolean(PREF_ACCEL_QUALCOMM, false) ? "1" : "0", true);
            android.system.Os.setenv("RK_USE_OPENCL", prefs.getBoolean(PREF_ACCEL_OPENCL, false) ? "1" : "0", true);
            android.system.Os.setenv("RK_USE_LIBYUV", prefs.getBoolean(PREF_ACCEL_LIBYUV, true) ? "1" : "0", true);
            android.system.Os.setenv("RK_USE_MPP", prefs.getBoolean(PREF_ACCEL_MPP, false) ? "1" : "0", true);
            android.system.Os.setenv("RK_USE_QUALCOMM", prefs.getBoolean(PREF_ACCEL_QUALCOMM, false) ? "1" : "0", true);
        } catch (Exception e) {
            AppLog.e("MainActivity", "initEngine", "Failed to setenv for acceleration", e);
        }

        boolean wantCamera = (selectedCameraId != null && mockFilePath == null);
        boolean wantMock = (selectedCameraId == null && mockFilePath != null);
        if (wantCamera && permissionStateMachine != null && !permissionStateMachine.isRuntimeGranted()) {
            engineInitialized = false;
            firstFrameReceived = false;
            updateSystemReadyUi("权限不足，禁止初始化引擎");
            return;
        }

        String cascadePath = engineViewModel.copyAssetToCache("lbpcascade_frontalface.xml");
        String storagePath = engineViewModel.getAppStoragePath();

        if (wantMock) {
            ProgressDialog dialog = new ProgressDialog(this);
            dialog.setMessage("正在初始化 Mock 源…");
            dialog.setCancelable(true);
            dialog.show();
            cancelInitMock = false;
            dialog.setOnCancelListener(d -> {
                cancelInitMock = true;
                try {
                    nativeRequestCancelInit();
                } catch (Throwable ignored) {
                }
            });
            submitNamed(miscIoExecutor, "NativeInitFile", () -> {
                boolean ok = false;
                try {
                    ok = !cancelInitMock && nativeInitFile(mockFilePath, cascadePath, storagePath);
                } catch (Throwable t) {
                    AppLog.e("MainActivity", "initEngine", "nativeInitFile 异常", t);
                }
                final boolean result = ok && !cancelInitMock;
                runOnUiThread(() -> {
                    try { dialog.dismiss(); } catch (Throwable ignored) {}
                    engineInitialized = result;
                    if (engineInitialized) {
                        applyFlipToNative();
                        applyInferenceThrottleToNative();
                        updateSystemReadyUi("引擎初始化成功 (Mock)");
                    } else {
                        updateSystemReadyUi("引擎初始化失败 (Mock)");
                    }
                    dispatchMonitoringDecision(monitoringCoordinator.onEngineInitResult(snapshotMonitoringInputs(), engineInitialized, true));
                });
            });
        } else if (wantCamera) {
            engineInitialized = nativeInit(NO_CAMERA_ID, cascadePath, storagePath);
            if (engineInitialized) {
                applyFlipToNative();
                applyInferenceThrottleToNative();
                updateSystemReadyUi("引擎初始化成功 (外部采集)");
            } else {
                updateSystemReadyUi("引擎初始化失败");
            }
        } else {
            engineInitialized = false;
            updateSystemReadyUi("未选择输入源");
        }
    }

    private String getAppStoragePath() {
        File f = getExternalFilesDir(null);
        if (f != null) return f.getAbsolutePath() + "/";
        return getFilesDir().getAbsolutePath() + "/";
    }

    private String copyAssetToCache(String fileName) {
        File cacheFile = new File(getFilesDir(), fileName);
        if (!cacheFile.exists()) {
            try (java.io.InputStream is = getAssets().open(fileName);
                 java.io.FileOutputStream fos = new java.io.FileOutputStream(cacheFile)) {
                byte[] buffer = new byte[1024];
                int size;
                while ((size = is.read(buffer)) != -1) {
                    fos.write(buffer, 0, size);
                }
            } catch (IOException e) {
                AppLog.e(TAG, "copyAssetToCache", "Failed to copy asset: " + fileName, e);
                return "";
            }
        }
        return cacheFile.getAbsolutePath();
    }

    private static CaptureScheme parseCaptureScheme(String raw, CaptureScheme fallback) {
        if (raw == null || raw.trim().isEmpty()) return fallback;
        try {
            return CaptureScheme.valueOf(raw.trim());
        } catch (Exception ignored) {
            return fallback;
        }
    }

    private int getDeviceRotationDegrees() {
        try {
            int rot = getWindowManager().getDefaultDisplay().getRotation();
            if (rot == android.view.Surface.ROTATION_90) return 90;
            if (rot == android.view.Surface.ROTATION_180) return 180;
            if (rot == android.view.Surface.ROTATION_270) return 270;
            return 0;
        } catch (Exception ignored) {
            return 0;
        }
    }

    private void refreshFlipFromPrefs(boolean applyToNativeIfReady) {
        SharedPreferences prefs = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String sourceKey = cameraFragment.getFlipSourceKey();
        String kx = PREF_FLIP_X_PREFIX + sourceKey;
        String ky = PREF_FLIP_Y_PREFIX + sourceKey;

        boolean hasX = prefs.contains(kx);
        boolean hasY = prefs.contains(ky);

        boolean defaultX = false;
        if (selectedCameraId != null && mockFilePath == null) {
            defaultX = cameraFragment.isFrontCamera(selectedCameraId);
        }
        boolean nextX = hasX ? prefs.getBoolean(kx, defaultX) : defaultX;
        boolean nextY = hasY ? prefs.getBoolean(ky, false) : false;

        flipXHasOverride = hasX;
        flipYHasOverride = hasY;
        flipXEnabled = nextX;
        flipYEnabled = nextY;

        if (switchFlipX != null) {
            switchFlipX.setOnCheckedChangeListener(null);
            switchFlipX.setChecked(flipXEnabled);
            switchFlipX.setOnCheckedChangeListener(flipXSwitchListener);
        }
        if (switchFlipY != null) {
            switchFlipY.setOnCheckedChangeListener(null);
            switchFlipY.setChecked(flipYEnabled);
            switchFlipY.setOnCheckedChangeListener(flipYSwitchListener);
        }

        if (applyToNativeIfReady) {
            applyFlipToNative();
        }
    }

    private boolean isFrontCamera(String camId) {
        try {
            android.hardware.camera2.CameraManager mgr = (android.hardware.camera2.CameraManager) getSystemService(Context.CAMERA_SERVICE);
            if (mgr == null) return false;
            android.hardware.camera2.CameraCharacteristics chars = mgr.getCameraCharacteristics(camId);
            Integer facing = chars.get(android.hardware.camera2.CameraCharacteristics.LENS_FACING);
            return facing != null && facing == android.hardware.camera2.CameraCharacteristics.LENS_FACING_FRONT;
        } catch (Throwable ignored) {
            return false;
        }
    }

    private void applyFlipToNative() {
        if (!engineInitialized) return;
        try {
            nativeSetFlip(flipXEnabled, flipYEnabled);
        } catch (Throwable ignored) {
        }
        // 任务3 诊断：翻转开关变化即刷新 flipGen 展示（renderMonitoringUi 事件驱动不覆盖此场景）
        updateDiagnosticsText();
    }

    private boolean pushExternalYuv420888(ByteBuffer yBuffer,
                                          int yRowStride,
                                          ByteBuffer uBuffer,
                                          int uRowStride,
                                          int uPixelStride,
                                          ByteBuffer vBuffer,
                                          int vRowStride,
                                          int vPixelStride,
                                          int width,
                                          int height,
                                          long timestampNs,
                                          int rotationDegrees,
                                          boolean mirrored) {
        if (!engineInitialized) return false;
        long ts = timestampNs > 0 ? timestampNs : System.nanoTime();
        int chromaW = (width + 1) / 2;
        int chromaH = (height + 1) / 2;
        int yNeed = (yRowStride > 0 && height > 0) ? (yRowStride * (height - 1) + width) : 0;
        int uNeed = (uRowStride > 0 && uPixelStride > 0 && chromaW > 0 && chromaH > 0)
                ? (uRowStride * (chromaH - 1) + (chromaW - 1) * uPixelStride + 1)
                : 0;
        int vNeed = (vRowStride > 0 && vPixelStride > 0 && chromaW > 0 && chromaH > 0)
                ? (vRowStride * (chromaH - 1) + (chromaW - 1) * vPixelStride + 1)
                : 0;
        try {
            if (yBuffer != null) yBuffer.rewind();
            if (uBuffer != null) uBuffer.rewind();
            if (vBuffer != null) vBuffer.rewind();
            if (yBuffer != null && yBuffer.isDirect()
                    && uBuffer != null && uBuffer.isDirect()
                    && vBuffer != null && vBuffer.isDirect()) {
                if (yNeed > 0 && yBuffer.remaining() < yNeed) throw new IllegalStateException("Y缓冲区不足");
                if (uNeed > 0 && uBuffer.remaining() < uNeed) throw new IllegalStateException("U缓冲区不足");
                if (vNeed > 0 && vBuffer.remaining() < vNeed) throw new IllegalStateException("V缓冲区不足");
                boolean ok = nativePushFrameYuv420888(
                        yBuffer, yRowStride,
                        uBuffer, uRowStride, uPixelStride,
                        vBuffer, vRowStride, vPixelStride,
                        width, height,
                        ts, rotationDegrees, mirrored);
                if (ok) return true;
            }
        } catch (Exception ignored) {
        }

        try {
            byte[] yBytes = copyPlaneBytes(yBuffer, yNeed);
            byte[] uBytes = (uNeed > 0) ? copyPlaneBytes(uBuffer, uNeed) : null;
            byte[] vBytes = (vNeed > 0) ? copyPlaneBytes(vBuffer, vNeed) : null;
            if (yBytes == null) return false;
            return nativePushFrameYuv420888Bytes(
                    yBytes, yRowStride,
                    uBytes, uRowStride, uPixelStride,
                    vBytes, vRowStride, vPixelStride,
                    width, height,
                    ts, rotationDegrees, mirrored);
        } catch (Exception ignored) {
            return false;
        }
    }

    private static byte[] copyPlaneBytes(ByteBuffer buffer, int need) {
        if (buffer == null) return null;
        if (need <= 0) return new byte[0];
        ByteBuffer dup = buffer.duplicate();
        dup.rewind();
        if (dup.remaining() < need) return null;
        byte[] out = new byte[need];
        dup.get(out, 0, need);
        return out;
    }

    @Override
    public void onFramePushed(boolean ok, long timestampNs) {
        if (!ok) {
            pushFailStreak = Math.min(10_000, pushFailStreak + 1);
            return;
        }
        boolean first = !captureEverPushed;
        pushFailStreak = 0;
        captureEverPushed = true;
        lastPushOkRealtimeMs = SystemClock.elapsedRealtime();
        long ts = timestampNs > 0 ? timestampNs : System.nanoTime();
        StatsRepository.getInstance().reportCaptureFrameTimestampNs(ts);
        if (first) {
            String src = cameraSession != null ? cameraSession.activeName() : "N/A";
            AppLog.i("MainActivity", "capture", "首帧推入 ok tsNs=" + ts + " src=" + src + " camId=" + (selectedCameraId != null ? selectedCameraId : "null"));
        }
    }

    @Override
    public void onError(String stage, String message) {
        AppLog.e("MainActivity", "captureError", stage + ": " + message);
        handler.post(() -> handleCaptureFailure(stage + ": " + message));
    }

    private void startCaptureWatchdog() {
        stopCaptureWatchdog();
        long startMs = SystemClock.elapsedRealtime();
        lastPushOkRealtimeMs = startMs;
        captureEverPushed = false;
        captureWatchdog = new Runnable() {
            @Override
            public void run() {
                if (!isRunning) return;
                if (cameraSession == null || !cameraSession.hasActive()) return;
                long now = SystemClock.elapsedRealtime();
                if (!captureEverPushed && now - startMs > 2500) {
                    handleCaptureFailure("首帧超时");
                    return;
                }
                if (captureEverPushed && now - lastPushOkRealtimeMs > 2000) {
                    handleCaptureFailure("出帧停滞");
                    return;
                }
                if (pushFailStreak >= 30) {
                    handleCaptureFailure("推帧失败过多");
                    return;
                }
                handler.postDelayed(this, 300);
            }
        };
        handler.postDelayed(captureWatchdog, 300);
    }

    private void stopCaptureWatchdog() {
        if (captureWatchdog != null) {
            handler.removeCallbacks(captureWatchdog);
            captureWatchdog = null;
        }
    }

    private void startPreviewWatchdog() {
        stopPreviewWatchdog();
        lastPreviewRenderOkRealtimeMs = SystemClock.elapsedRealtime();
        previewRenderFailStreak = 0;
        previewRecoveryCount = 0;
        lastPreviewRecoveryRealtimeMs = 0L;
        previewWatchdog = new Runnable() {
            @Override
            public void run() {
                if (!isRunning) return;
                long now = SystemClock.elapsedRealtime();
                boolean wantCamera = (selectedCameraId != null && mockFilePath == null);
                boolean wantMock = (selectedCameraId == null && mockFilePath != null);
                boolean captureOk = !wantCamera || (captureEverPushed && now - lastPushOkRealtimeMs < 1200);
                boolean renderStalled = firstFrameReceived && now - lastPreviewRenderOkRealtimeMs > 2200;

                if (wantCamera && previewSurfaceReady && captureOk && renderStalled && previewRenderFailStreak >= 60) {
                    attemptRecoverPreview("渲染停滞");
                }
                handler.postDelayed(this, 500);
            }
        };
        handler.postDelayed(previewWatchdog, 500);
    }

    private void stopPreviewWatchdog() {
        if (previewWatchdog != null) {
            handler.removeCallbacks(previewWatchdog);
            previewWatchdog = null;
        }
    }

    private void attemptRecoverPreview(String reason) {
        long now = SystemClock.elapsedRealtime();
        if (now - lastPreviewRecoveryRealtimeMs < 1800) return;
        lastPreviewRecoveryRealtimeMs = now;
        previewRecoveryCount = Math.min(10_000, previewRecoveryCount + 1);

        String diag = buildPreviewDiag(reason);
        AppLog.e("MainActivity", "previewRecovery", diag);
        Toast.makeText(this, "预览恢复: " + reason, Toast.LENGTH_SHORT).show();

        if (previewRecoveryCount >= 3) {
            previewSurfaceReady = false;
            if (monitorView != null) monitorView.setVisibility(View.VISIBLE);
            if (previewSurface != null) previewSurface.setVisibility(View.GONE);
            return;
        }

        try {
            previewSurfaceReady = false;
            if (monitorView != null) monitorView.setVisibility(View.VISIBLE);
            nativeSetPreviewSurface(null);
        } catch (Throwable ignored) {
        }

        handler.postDelayed(() -> {
            if (!isRunning) return;
            if (previewSurface == null) return;
            try {
                Surface s = previewSurface.getHolder().getSurface();
                if (s != null && s.isValid()) {
                    nativeSetPreviewSurface(s);
                    previewSurfaceReady = true;
                    if (monitorView != null) monitorView.setVisibility(View.GONE);
                    previewSurface.setVisibility(View.VISIBLE);
                } else {
                    previewSurfaceReady = false;
                    if (monitorView != null) monitorView.setVisibility(View.VISIBLE);
                }
            } catch (Throwable ignored) {
            }
        }, 220);
    }

    private String buildPreviewDiag(String reason) {
        long now = SystemClock.elapsedRealtime();
        long capAge = lastPushOkRealtimeMs > 0 ? (now - lastPushOkRealtimeMs) : -1L;
        long rendAge = lastPreviewRenderOkRealtimeMs > 0 ? (now - lastPreviewRenderOkRealtimeMs) : -1L;
        String src = cameraSession != null ? cameraSession.activeName() : "N/A";
        return "reason=" + reason +
                " previewSurfaceReady=" + previewSurfaceReady +
                " renderFailStreak=" + previewRenderFailStreak +
                " recoveryCount=" + previewRecoveryCount +
                " captureEverPushed=" + captureEverPushed +
                " capAgeMs=" + capAge +
                " renderAgeMs=" + rendAge +
                " scheme=" + src +
                " camId=" + (selectedCameraId != null ? selectedCameraId : "null") +
                " mock=" + (mockFilePath != null);
    }

    private void performHotRestart() {
        String diag = buildPreviewDiag("手动热重启");
        AppLog.i("MainActivity", "hotRestart", diag);

        ProgressDialog dialog = new ProgressDialog(this);
        dialog.setMessage("正在应用设置并重启引擎...");
        dialog.setCancelable(false);
        dialog.show();

        if (isRunning) {
            restartMonitoring("手动热重启", 350);
        } else {
            startMonitoring();
        }

        // 延迟关闭对话框
        handler.postDelayed(() -> {
            try {
                if (dialog.isShowing()) dialog.dismiss();
            } catch (Exception e) {
                // 窗口可能已销毁（Activity 结束/配置变更）：如实记录，不静默吞掉。
                AppLog.w("MainActivity", "hotRestart", "对话框关闭失败: " + e.getClass().getSimpleName());
            }
        }, 1500);
    }

    private void handleCaptureFailure(String reason) {
        updateSystemReadyUi("采集异常: " + reason);
        dispatchMonitoringDecision(monitoringCoordinator.onCaptureFailure(snapshotMonitoringInputs(), reason));
    }

    private void restartMonitoring(String reason) {
        restartMonitoring(reason, 450);
    }

    private void restartMonitoring(String reason, long delayMs) {
        dispatchMonitoringDecision(monitoringCoordinator.onRestartRequested(snapshotMonitoringInputs(), reason, delayMs));
    }

    private void updateSystemReadyUi(String reason) {
        boolean runtimeGranted = permissionStateMachine != null && permissionStateMachine.isRuntimeGranted();
        boolean permissionOk = runtimeGranted || (selectedCameraId == null && mockFilePath != null);
        boolean ready = permissionOk && engineInitialized && isRunning && firstFrameReceived;
        if (ready) {
            if (!lastReadyVisible) {
                AppLog.i("MainActivity", "updateSystemReadyUi", "SYSTEM READY permissionOk=" + permissionOk + " engineInitialized=" + engineInitialized + " firstFrameReceived=" + firstFrameReceived);
            }
            lastReadyVisible = true;
            return;
        }

        if (lastReadyVisible) {
            AppLog.e("MainActivity", "updateSystemReadyUi", "SYSTEM NOT READY: " + reason);
        } else if (reason != null && !reason.isEmpty()) {
            // Distinguish errors from progress updates
            if (reason.contains("失败") || reason.contains("不足") || reason.contains("FAILED") || reason.contains("Error")) {
                AppLog.e("MainActivity", "updateSystemReadyUi", "SYSTEM NOT READY (Error): " + reason);
            } else {
                AppLog.i("MainActivity", "updateSystemReadyUi", "System initializing... (" + reason + ")");
            }
        }
        lastReadyVisible = false;
    }

    public void onNativeResult(@NonNull String result) {
        try {
            // W4-1（E-01）：转发给 2A 人脸解锁识别事件桥；异常绝不影响下方既有 UI 回调。
            AssistantFaceRecognitionBridge.dispatchNativeResult(result);
        } catch (RuntimeException ignored) {
            // 识别事件桥故障静默隔离，不改变既有识别事件面板行为。
        }
        final String display = formatRecognitionResult(result);
        runOnUiThread(() -> {
            // M4-5：隐藏预览期间不把识别结果（含人名/置信度）写入界面事件列表。
            if (hiddenPreviewEnabled) return;
            if (recognitionEventAdapter == null) return;
            recognitionEventAdapter.prepend(new RecognitionEvent(System.currentTimeMillis(), display));
            if (rvRecognitionEvents != null) {
                rvRecognitionEvents.scrollToPosition(0);
            }
        });
    }

    /**
     * 任务18：把原生识别结果格式化为可读文本并回填 displayName。
     *
     * <p>兼容两种契约：
     * <ul>
     *   <li>实时路径纯文本（{@code ResultPublisher}）：{@code VERIFIED <personId> <pct>%} /
     *       {@code RECOGNIZING} / {@code AUTH_FAIL Unknown} / {@code NO_FACE} / {@code FACES n ...}。</li>
     *   <li>JSON 结果（FaceInferOutcomeJson 契约，含 {@code TopK.hits[].personId/displayName}）：
     *       优先取 hits 的 displayName，缺失时用 personId 映射本地展示名。</li>
     * </ul>
     * 无法识别时原样返回，绝不臆造身份。展示名映射仅存于 SharedPreferences，不含模板。
     */
    @NonNull
    private String formatRecognitionResult(@Nullable String raw) {
        if (raw == null) return "";
        String s = raw.trim();
        if (s.isEmpty()) return s;

        if (s.charAt(0) == '{') {
            // JSON 契约：displayName 优先（native 可能留空），否则按 personId 映射本地展示名。
            // #6：容忍字段缺失——native 未知时省略 personId/displayName，jsonFirstStringField 返回空串，
            // 两者皆缺则原样返回不再臆造身份；personId 缺失时仅展示 displayName，不拼接 id 后缀。
            String personId = jsonFirstStringField(s, "personId");
            String displayName = jsonFirstStringField(s, "displayName");
            if (personId.isEmpty() && displayName.isEmpty()) {
                return s;
            }
            String shown = !displayName.isEmpty() ? displayName
                    : (personId.isEmpty() ? "" : displayNameFor(personId));
            if (shown.isEmpty()) return s;
            return "识别: " + shown + (personId.isEmpty() ? "" : ("（" + personId + "）"));
        }

        if (s.startsWith("VERIFIED ")) {
            String[] t = s.split("\\s+");
            if (t.length >= 2 && !t[1].isEmpty()) {
                String suffix = (t.length >= 3) ? (" " + t[2]) : "";
                return "识别: " + displayNameFor(t[1]) + suffix;
            }
            return s;
        }
        if ("RECOGNIZING".equals(s)) return "识别中";
        if (s.startsWith("AUTH_FAIL")) return "未识别（Unknown）";
        if ("NO_FACE".equals(s)) return "无人脸";
        if (s.startsWith("FACES ")) {
            return "多人脸（" + s.substring(6).trim() + "）";
        }
        return s;
    }

    /**
     * 在 JSON 文本中查找首个任意深度的 {@code "key":"value"} 字符串字段；缺失/非法返回空串。
     * 仅用于读取状态型小对象（结果 JSON），不构造对象、不依赖字段顺序。
     */
    @NonNull
    private static String jsonFirstStringField(@Nullable String json, @NonNull String key) {
        if (json == null || key.isEmpty()) return "";
        String needle = "\"" + key + "\"";
        int idx = json.indexOf(needle);
        if (idx < 0) return "";
        int i = idx + needle.length();
        while (i < json.length() && Character.isWhitespace(json.charAt(i))) i++;
        if (i >= json.length() || json.charAt(i) != ':') return "";
        i++;
        while (i < json.length() && Character.isWhitespace(json.charAt(i))) i++;
        if (i >= json.length() || json.charAt(i) != '"') return "";
        StringBuilder sb = new StringBuilder();
        int j = i + 1;
        while (j < json.length()) {
            char c = json.charAt(j);
            if (c == '\\' && j + 1 < json.length()) {
                sb.append(json.charAt(j + 1));
                j += 2;
                continue;
            }
            if (c == '"') break;
            sb.append(c);
            j++;
        }
        return sb.toString();
    }

    private void toggleRecognitionPanel() {
        setRecognitionPanelVisible(!recognitionEventsVisible, true);
    }

    private void setRecognitionPanelVisible(boolean visible, boolean animate) {
        recognitionEventsVisible = visible;
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().putBoolean(PREF_EVENTS_VISIBLE, visible).apply();

        if (panelRecognitionEvents == null) return;
        int target = visible ? dpToPx(180) : 0;
        ViewGroup.LayoutParams lp = panelRecognitionEvents.getLayoutParams();
        if (lp == null) return;

        if (!animate) {
            lp.height = target;
            panelRecognitionEvents.setLayoutParams(lp);
            panelRecognitionEvents.setVisibility(visible ? View.VISIBLE : View.GONE);
            return;
        }

        int start = panelRecognitionEvents.getHeight();
        panelRecognitionEvents.setVisibility(View.VISIBLE);
        ValueAnimator animator = ValueAnimator.ofInt(start, target);
        animator.setDuration(300);
        animator.addUpdateListener(a -> {
            int h = (int) a.getAnimatedValue();
            ViewGroup.LayoutParams p = panelRecognitionEvents.getLayoutParams();
            if (p != null) {
                p.height = h;
                panelRecognitionEvents.setLayoutParams(p);
            }
        });
        animator.start();
        animator.addListener(new android.animation.AnimatorListenerAdapter() {
            @Override
            public void onAnimationEnd(android.animation.Animator animation) {
                panelRecognitionEvents.setVisibility(target == 0 ? View.GONE : View.VISIBLE);
            }
        });
    }

    private int dpToPx(int dp) {
        float density = getResources().getDisplayMetrics().density;
        return Math.round(dp * density);
    }

    private void applyMonitorLayoutRule(int frameW, int frameH) {
        if (videoWrapper == null) return;
        View parent = (View) videoWrapper.getParent();
        if (parent == null) return;
        int pw = parent.getWidth();
        int ph = parent.getHeight();
        if (pw <= 0 || ph <= 0 || frameW <= 0 || frameH <= 0) return;

        float ar = frameW / (float) frameH;
        float containerAr = pw / (float) ph;

        ViewGroup.LayoutParams rawLp = videoWrapper.getLayoutParams();
        if (!(rawLp instanceof FrameLayout.LayoutParams)) return;
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) rawLp;
        lp.gravity = Gravity.CENTER;

        if (ar >= containerAr) {
            // Video is wider than container -> Fit width, letterbox height
            int h = Math.round(pw / ar);
            lp.width = pw;
            lp.height = h;
        } else {
            // Video is taller than container -> Fit height, pillarbox width
            int w = Math.round(ph * ar);
            lp.width = w;
            lp.height = ph;
        }
        videoWrapper.setLayoutParams(lp);
    }

    private void toggleSettingsPanel() {
        if (panelSettings == null) return;
        boolean show = panelSettings.getVisibility() != View.VISIBLE;
        if (show) {
            panelSettings.setAlpha(0f);
            panelSettings.setVisibility(View.VISIBLE);
            panelSettings.animate().alpha(1f).setDuration(300).start();
        } else {
            panelSettings.animate().alpha(0f).setDuration(300).withEndAction(() -> {
                panelSettings.setVisibility(View.GONE);
                panelSettings.setAlpha(1f);
            }).start();
        }
    }

    private void showAboutDialog() {
        DeviceProfile p = DeviceRuntime.get().getProfile();
        DeviceClass c = DeviceRuntime.get().getDeviceClass();
        new AlertDialog.Builder(this)
                .setTitle("关于")
                .setMessage("RK3288 AI Engine\\n\\n设备分类: " + c + "\\n" + p.toShortString() +
                        "\\n\\n退出说明：\\n" +
                        "- 安全退出：释放资源并从最近任务移除，但系统不保证立刻杀死进程\\n" +
                        "- 强退：在安全退出基础上强制结束进程（不推荐）")
                .setPositiveButton("关闭", null)
                .show();
    }

    private void applyMockUrl() {
        if (etMockUrl == null) return;
        String url = etMockUrl.getText() == null ? "" : etMockUrl.getText().toString().trim();
        if (url.isEmpty()) {
            Toast.makeText(this, "请输入 Mock URL", Toast.LENGTH_SHORT).show();
            return;
        }
        Uri parsed = Uri.parse(url);
        String scheme = parsed.getScheme();
        if (scheme == null
                || (!"http".equalsIgnoreCase(scheme)
                    && !"https".equalsIgnoreCase(scheme)
                    && !"rtsp".equalsIgnoreCase(scheme)
                    && !"rtmp".equalsIgnoreCase(scheme))) {
            Toast.makeText(this, "仅支持 http/https/rtsp/rtmp URL", Toast.LENGTH_SHORT).show();
            return;
        }
        mockFilePath = url;
        selectedCameraId = null;
        isSpinnerInitialized = true;
        refreshFlipFromPrefs(true);
        initEngine();
    }

    // RTMP 推流实现已迁入 RtmpStreamCoordinator（Task 2.1b）；入口见 mainScreenCallbacks。

    private void toggleFullscreen() {
        isFullscreen = !isFullscreen;
        if (isFullscreen) {
            if (recognitionTitle != null) recognitionTitle.setVisibility(View.GONE);
            if (panelSettings != null) panelSettings.setVisibility(View.GONE);
            if (panelRecognitionEvents != null) {
                ViewGroup.LayoutParams lp = panelRecognitionEvents.getLayoutParams();
                if (lp != null) {
                    lp.height = 0;
                    panelRecognitionEvents.setLayoutParams(lp);
                }
                panelRecognitionEvents.setVisibility(View.GONE);
            }
            // Reset wrapper to match parent for fullscreen
            if (videoWrapper != null) {
                 FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) videoWrapper.getLayoutParams();
                 lp.width = ViewGroup.LayoutParams.MATCH_PARENT;
                 lp.height = ViewGroup.LayoutParams.MATCH_PARENT;
                 videoWrapper.setLayoutParams(lp);
            }
            if (monitorView != null) monitorView.setScaleType(ImageView.ScaleType.CENTER_CROP);
        } else {
            if (recognitionTitle != null) recognitionTitle.setVisibility(View.VISIBLE);
            setRecognitionPanelVisible(recognitionEventsVisible, false);
            // Restore aspect ratio logic
            if (frameBitmap != null) {
                applyMonitorLayoutRule(frameBitmap.getWidth(), frameBitmap.getHeight());
            }
            if (monitorView != null) monitorView.setScaleType(ImageView.ScaleType.FIT_CENTER);
        }
    }

    // ==================== 任务18 / #1：模型管理与人员注册（Task 2.1a 已迁出） ====================
    //
    // 实现迁至 EnrollmentAndModelUiController。此处只保留：
    // - Activity 侧 HostBridge 接线（视图查找、主线程投递、生命周期判定、IO 线程池提交）；
    // - displayNameFor / requestModelStatusSnapshotRefresh 两处薄委托（调用点零改动）；
    // - onDestroy -> modelUi.onHostDestroyed()（见 onDestroy）。
    // 设计语义（后台 IO、模板红线、图库失败不覆盖）见控制器类注释。

    /** 模型/仓库 IO 单线程执行器：原任务18 的每任务 {@code new Thread} 已收敛（Task 2.1a）。 */
    private final ExecutorService modelIoExecutor =
            Executors.newSingleThreadExecutor(r -> new Thread(r, "FaceModelIO"));

    /** 常规杂项 IO（图片识别 / Mock 文件加载 / Mock 初始化 / 缓存清理）；双线程保留原并发度。 */
    private final ExecutorService miscIoExecutor = Executors.newFixedThreadPool(2, new ThreadFactory() {
        private int seq = 0;

        @Override
        public Thread newThread(@NonNull Runnable r) {
            return new Thread(r, "FaceMiscIO-" + (++seq));
        }
    });

    /** 命名提交：线程名随任务短暂切换，保持原「每任务一个可辨认线程名」的日志可读性。 */
    static void submitNamed(@NonNull ExecutorService executor, @NonNull String name, @NonNull Runnable task) {
        executor.execute(() -> {
            Thread t = Thread.currentThread();
            String prev = t.getName();
            t.setName(name);
            try {
                task.run();
            } finally {
                t.setName(prev);
            }
        });
    }

    /** Task 2.1a：模型管理与人员注册控制器（唯一实例，Activity 生命周期内复用）。 */
    private final EnrollmentAndModelUiController modelUi =
            new EnrollmentAndModelUiController(new EnrollmentAndModelUiController.HostBridge() {
                @Override public Activity activity() { return MainActivity.this; }
                @Override public void runOnUiThread(Runnable action) { MainActivity.this.runOnUiThread(action); }
                @Override public boolean isHostFinishing() { return isFinishing(); }
                @Override public boolean isHostDestroyed() { return isDestroyed(); }
                @Override public String getString(int resId) { return MainActivity.this.getString(resId); }
                @Override public <T extends View> T findViewById(int id) { return MainActivity.this.findViewById(id); }
                @Override public LayoutInflater layoutInflater() { return LayoutInflater.from(MainActivity.this); }
                @Override public ContentResolver contentResolver() { return getContentResolver(); }
                @Override public void startActivityForResult(Intent intent, int requestCode) {
                    MainActivity.this.startActivityForResult(intent, requestCode);
                }
                @Override public SharedPreferences prefs() { return getSharedPreferences(PREFS_NAME, MODE_PRIVATE); }
                @Override public File filesDir() { return getFilesDir(); }
                @Override public FaceModelManager modelManager() { return MainActivity.this.modelManager(); }
                @Override public void submitModelIo(String name, Runnable task) { submitNamed(modelIoExecutor, name, task); }
                @Override public String templateSpaceId() { return templateSpaceId; }
                @Override public void setTemplateSpaceId(String space) { templateSpaceId = space; }
                @Override public void invalidateSingleImageWork() { singleImageGeneration.incrementAndGet(); }
                @Override public void onModelDataChanged() { refreshRuntimeStatusIfDue(true); updateDiagnosticsText(); }
                @Override public String legacyDisplayNamePrefix() { return PREF_PERSON_NAME_PREFIX; }
                @Override public String nameMigratedPrefKey() { return PREF_NAME_MIGRATED; }
            });

    /** 单图识别结果标签仍按显示名展示（实现在控制器内，UI 线程只读其内存缓存）。 */
    @NonNull
    private String displayNameFor(@Nullable String personId) {
        return modelUi.displayNameFor(personId);
    }

    private void onPermissionStateChanged(@NonNull PermissionStateMachine.State state, @NonNull List<String> missingRuntimePermissions) {
        AppLog.enter("MainActivity", "onPermissionStateChanged");
        boolean granted = (state == PermissionStateMachine.State.GRANTED);
        if (!granted && selectedCameraId != null) {
            engineInitialized = false;
            firstFrameReceived = false;
        }
        dispatchMonitoringDecision(monitoringCoordinator.onPermissionStateChanged(
                snapshotMonitoringInputs(),
                granted,
                missingRuntimePermissions,
                state.name()
        ));
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, @NonNull String[] permissions, @NonNull int[] grantResults) {
        AppLog.enter("MainActivity", "onRequestPermissionsResult");
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (permissionStateMachine != null) {
            permissionStateMachine.onRequestPermissionsResult(requestCode, permissions, grantResults);
        }
    }

    private void discoverCameras() {
        AppLog.enter("MainActivity", "discoverCameras");
        CameraManager manager = (CameraManager) getSystemService(Context.CAMERA_SERVICE);
        availableCameras.clear();
        List<String> displayNames = new ArrayList<>();
        int selectionIndex = 0;

        try {
            if (manager == null) return;
            String[] cameraIds = manager.getCameraIdList();

            for (int i = 0; i < cameraIds.length; i++) {
                String id = cameraIds[i];
                try {
                    CameraCharacteristics chars = manager.getCameraCharacteristics(id);
                    Integer facing = chars.get(CameraCharacteristics.LENS_FACING);

                    String facingStr = "Unknown";
                    if (facing != null) {
                        if (facing == CameraCharacteristics.LENS_FACING_BACK) facingStr = "Back";
                        else if (facing == CameraCharacteristics.LENS_FACING_FRONT) facingStr = "Front";
                        else if (facing == CameraCharacteristics.LENS_FACING_EXTERNAL) facingStr = "External/USB";
                    }

                    String desc = String.format("Cam %s (%s)", id, facingStr);
                    availableCameras.add(new CameraFragment.CameraInfo(id, desc, facing != null ? facing : -1));
                    displayNames.add(desc);

                    // Check if this matches selected ID
                    try {
                        if (id.equals(selectedCameraId)) {
                            selectionIndex = i;
                        }
                    } catch (NumberFormatException e) {
                        AppLog.w("MainActivity", "discoverCameras", "Invalid camera ID format: " + id, e);
                    }

                } catch (Exception e) {
                    AppLog.e("MainActivity", "discoverCameras", "查询相机失败 id=" + id, e);
                }
            }
        } catch (Exception e) {
            AppLog.e("MainActivity", "discoverCameras", "发现相机失败", e);
            Toast.makeText(this, "Failed to discover cameras: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }

        // Add Mock Option
        availableCameras.add(new CameraFragment.CameraInfo("-1", "Mock Source (File Picker)", -1));
        displayNames.add("Mock Source (File Picker)");

        availableCameras.add(new CameraFragment.CameraInfo("-2", "Mock Camera (System App)", -1));
        displayNames.add("Mock Camera (System App)");

        // If current selection is -1 (Mock), set index to last
        if (selectedCameraId == null) {
            selectionIndex = availableCameras.size() - 1;
        }

        // Update UI
        int finalSelectionIndex = selectionIndex;
        runOnUiThread(() -> {
            cameraAdapter.clear();
            cameraAdapter.addAll(displayNames);
            cameraAdapter.notifyDataSetChanged();
            if (!availableCameras.isEmpty()) {
                spinnerCameras.setSelection(finalSelectionIndex);
            }
        });
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (permissionStateMachine != null) {
            permissionStateMachine.evaluate();
        }
        syncOverlaySwitchState();
        // M4-5：恢复前台时重新应用遮蔽态（隐藏预览/防截屏），必要时重启预览帧循环。
        applyHiddenPreviewState();

        // Issue 42 Fix: Restore native preview surface if it was already ready but native lost it
        if (!hiddenPreviewEnabled && previewSurfaceReady && previewSurface != null) {
            try {
                Surface surface = previewSurface.getHolder().getSurface();
                if (surface != null && surface.isValid()) {
                    nativeSetPreviewSurface(surface);
                }
            } catch (Throwable ignored) {
            }
        }
    }

    @Override
    protected void onPause() {
        super.onPause();
        // Release camera resources but keep Engine initialized.
        // M4-5：开启后台运行时不释放采集会话（CameraX 已绑定服务级 LifecycleOwner）。
        if (CameraForegroundService.BackgroundPolicy.shouldReleaseCameraOnPause(backgroundRunEnabled)
                && cameraSession != null && cameraSession.hasActive()) {
            cameraSession.stop();
            AppLog.d("MainActivity", "onPause", "Camera released, Engine kept initialized");
        }
        pendingResumeStart = (isRunning && selectedCameraId != null && !backgroundRunEnabled);
    }

    @Override
    protected void onStart() {
        super.onStart();
        // 复位停止门：回到前台后允许轮询与排程重新生效
        isStopped = false;
        // M4-5：后台运行期间预览帧循环被剪枝；回到前台且未隐藏预览时恢复。
        if (isRunning) ensureFrameUpdater();
        // M4-5：后台运行期间预览帧循环被剪枝；回到前台且未隐藏预览时恢复。
        if (isRunning) ensureFrameUpdater();
        try {
            Intent i = new Intent(this, StatusService.class);
            i.setAction(StatusService.ACTION_SET_FOREGROUND);
            i.putExtra(StatusService.EXTRA_FOREGROUND, false);
            startService(i);
        } catch (Throwable ignored) {
        }
        if (restartMonitoringOnStart) {
            restartMonitoringOnStart = false;
            if (permissionStateMachine != null) {
                permissionStateMachine.evaluate();
            }
            if (permissionStateMachine != null && permissionStateMachine.isRuntimeGranted() && !isRunning) {
                // Surface-aware resume: poll for surface readiness (max 1s, 100ms intervals)
                final long startWaitMs = SystemClock.elapsedRealtime();
                final long maxWaitMs = 1000;
                handler.post(new Runnable() {
                    @Override
                    public void run() {
                        // 停止门：onStop 后终止轮询，不再自我重排（堵住误启动窗口的关键）
                        if (isStopped) return;
                        long waited = SystemClock.elapsedRealtime() - startWaitMs;
                        if (previewSurfaceReady || waited >= maxWaitMs) {
                            AppLog.i("MainActivity", "onStart",
                                "Surface ready=" + previewSurfaceReady + " waitedMs=" + waited);
                            // 代次化启动：轮询到期统一走 scheduleStartMonitoring(0)，
                            // 由取消门拦截 onStop/onDestroy 后的陈旧触发。
                            scheduleStartMonitoring(0);
                        } else {
                            handler.postDelayed(this, 100);
                        }
                    }
                });
            }
        }
    }

    @Override
    protected void onStop() {
        singleImageGeneration.incrementAndGet();
        // 置位停止门：后台后终止 surface 轮询续排与排程回调，闭合误启动窗口
        isStopped = true;
        if (isRunning) {
            if (CameraForegroundService.BackgroundPolicy.shouldStopMonitoringOnActivityStop(backgroundRunEnabled)) {
                restartMonitoringOnStart = true;
                stopMonitoring();
            } else {
                // M4-5：后台运行保持采集、Engine 与 RTMP；仅剪枝 UI 预览帧循环。
                pruneFrameUpdater();
                AppLog.i("MainActivity", "onStop", "后台运行开启，保持采集与推流，已剪枝预览帧循环");
            }
        }
        try {
            boolean overlayEnabled = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getBoolean(PREF_OVERLAY_ENABLED, false);
            if (overlayEnabled) {
                Intent i = new Intent(this, StatusService.class);
                i.setAction(StatusService.ACTION_SET_FOREGROUND);
                i.putExtra(StatusService.EXTRA_FOREGROUND, true);
                startService(i);
            }
        } catch (Throwable ignored) {
        }
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        // Task 2.1b：RTMP 状态归 RtmpStreamCoordinator（作废在途回调、断开相机输入并停止推流）。
        rtmpStream.onHostDestroyed();
        // 任务 B + 任务18：采集期内存显示名、注册轮询、native 采集缓冲与会话统一由控制器清理
        //（Task 2.1a 起状态归 EnrollmentAndModelUiController 所有）。
        monitoringCoordinator.onActivityDestroyed(snapshotMonitoringInputs());  // 递增代次使排程任务失效
        stopMonitoring();
        if (statsUpdater != null) {
            handler.removeCallbacks(statsUpdater);
        }
        if (inferenceAutoUpdater != null) {
            handler.removeCallbacks(inferenceAutoUpdater);
            inferenceAutoUpdater = null;
        }
        // 任务18：销毁时停止注册轮询并清零会话保留的向量（模板红线：释放前必须清零）。
        modelUi.onHostDestroyed();
        try {
            unregisterReceiver(usbReceiver);
        } catch (Exception ignored) {
        }
        if (frameHandler != null) {
            frameHandler.removeCallbacksAndMessages(null);
        }
        frameHandler = null;
        if (frameThread != null) {
            frameThread.quitSafely();
        }
        frameThread = null;
        if (isFinishing()) {
            submitNamed(miscIoExecutor, "CacheCleaner", () -> {
                CacheCleaner.Result r = CacheCleaner.cleanOnExit(MainActivity.this);
                AppLog.i("MainActivity", "onDestroy", "缓存清理: deletedFiles=" + r.deletedFiles + " deletedBytes=" + r.deletedBytes + " errors=" + r.errors);
            });
        }
        // Task 2.1a：销毁后不再接受新任务。缓存清理已入队，故杂项执行器用 shutdown() 让它跑完；
        // 模型/仓库 IO 用 shutdownNow() 立即中断（其目录锁持有者随 Activity 一并作废）。
        miscIoExecutor.shutdown();
        modelIoExecutor.shutdownNow();
        // M4-5：解除前台服务的「停止运行」回调并停止 UI 预览帧循环。
        CameraForegroundService.setStopDelegate(null);
        pruneFrameUpdater();
    }
}
