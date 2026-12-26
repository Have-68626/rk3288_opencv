package com.example.rk3288_opencv.assistant.ui;

import android.annotation.SuppressLint;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.Editable;
import android.util.Log;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.TextView;
import android.widget.Toast;

import androidx.appcompat.app.AppCompatActivity;
import androidx.core.content.ContextCompat;

import com.example.rk3288_opencv.AndroidEnrollmentRepository;
import com.example.rk3288_opencv.CameraForegroundService;
import com.example.rk3288_opencv.FaceModelManager;
import com.example.rk3288_opencv.R;
import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;
import com.example.rk3288_opencv.assistant.feed.FeedCardViewModel;
import com.example.rk3288_opencv.assistant.feed.TraditionalAlmanacSnapshot;
import com.example.rk3288_opencv.assistant.lock.AssistantExitKioskReceiver;
import com.example.rk3288_opencv.assistant.lock.AssistantFaceRecognitionBridge;
import com.example.rk3288_opencv.assistant.lock.AssistantLockController;
import com.example.rk3288_opencv.assistant.lock.DeviceLockStateMachine;
import com.example.rk3288_opencv.assistant.lock.FaceUnlockGate;
import com.example.rk3288_opencv.assistant.lock.KioskLockController;
import com.example.rk3288_opencv.assistant.lock.OfflinePinVerifier;

import java.io.File;
import java.io.IOException;
import java.util.Arrays;
import java.util.HashSet;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;

/**
 * 1920×1080 横屏锁定态界面（A4-3，Theme.VfAssistant）：左栏公开时间/锚点/节假日/天气，
 * 右栏传统黄历摘要，底栏 PIN 解锁（常规/保底）与 2A 人脸解锁。
 * W4-1（E-01）：人脸按钮经 {@link AssistantFaceRecognitionBridge} 按需开启 10s 相机窗口，
 * 仅在模型、模板库与锁屏策略授权白名单齐全时启用；能力缺失时保持禁用并显示明确缺失提示，
 * 绝不启动虚假人脸流程。零私人待办展示。
 */
public class AssistantLockActivity extends AppCompatActivity {

    private static final String TAG = "AssistantLockUI";
    private static final String PREFS_RUNTIME = "assistant_runtime";
    private static final String KEY_ANCHOR_UTC_MS = "anchor_utc_ms";
    private static final String KEY_NODE_PRICE_PREFIX = "pin_";
    private static final String KEY_PIN_VERIFIER_STATE = "pin_verifier_state";

    private final Handler handler = new Handler(Looper.getMainLooper());
    private final AssistantFaceRecognitionBridge.Scheduler faceWindowScheduler =
            new AssistantFaceRecognitionBridge.Scheduler() {
                @Override
                public void schedule(Runnable task, long delayMs) {
                    if (pendingFaceTimeout != null) {
                        handler.removeCallbacks(pendingFaceTimeout);
                    }
                    pendingFaceTimeout = task;
                    handler.postDelayed(task, delayMs);
                }

                @Override
                public void cancel() {
                    if (pendingFaceTimeout != null) {
                        handler.removeCallbacks(pendingFaceTimeout);
                        pendingFaceTimeout = null;
                    }
                }
            };
    private final ExecutorService pinExecutor = Executors.newSingleThreadExecutor();
    private ElapsedRealtimeClock clock;
    private MonotonicClockAnchor anchor;
    private FeedCardViewModel feed;
    private AssistantUiPresenter presenter;
    private AssistantLockController controller;
    private OfflinePinVerifier pinVerifier;
    private AssistantFaceRecognitionBridge faceBridge;
    private volatile Runnable pendingFaceTimeout;
    private boolean faceCapabilityProbed;
    private boolean faceModelAvailable;
    private boolean faceTemplatesAvailable;
    private long lockScreenToken;
    private boolean resumed;
    private boolean verifyingPin;
    private boolean exiting;
    private boolean exitReceiverRegistered;
    private AssistantExitKioskReceiver exitKioskReceiver;
    private Button faceUnlockButton;
    private Button regularPinButton;
    private Button emergencyPinButton;

    private final Runnable ticker = new Runnable() {
        @Override
        public void run() {
            render();
            if (resumed) {
                handler.postDelayed(this, 1000L);
            }
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_assistant_lock);
        clock = ElapsedRealtimeClock.system();
        anchor = new MonotonicClockAnchor(clock);
        SharedPreferences runtimePrefs = getSharedPreferences(PREFS_RUNTIME, MODE_PRIVATE);
        long savedAnchor = runtimePrefs.getLong(KEY_ANCHOR_UTC_MS, 0L);
        if (savedAnchor > 0L) {
            anchor.updateFromLaptop(savedAnchor);
        }

        AssistantLocalStore store = new AssistantLocalStore(new File(getFilesDir(), "assistant_store.txt"));
        try {
            store.load();
        } catch (IOException e) {
            Log.w(TAG, "load: 读取本地待办失败: " + e.getMessage());
        }
        feed = new FeedCardViewModel(store, clock);
        controller = AssistantLockController.getInstance();
        controller.bindContext(this);
        controller.setCameraWakeCallback(new DeviceLockStateMachine.CameraWakeCallback() {
            @Override
            public void onStopCamera() {
                try {
                    CameraForegroundService.stop(AssistantLockActivity.this);
                } catch (RuntimeException e) {
                    Log.w(TAG, "onStopCamera: " + e.getMessage());
                }
            }

            @Override
            public boolean onPresenceCheck() {
                return false;
            }
        });
        controller.start();
        // 必须先 adopt/acquire 锁屏令牌再切 LOCKED：控制器 tick 兜底看到已有活跃令牌就不重复拉起。
        adoptOrAcquireLockToken(getIntent());
        controller.startLocked();
        presenter = new AssistantUiPresenter(feed, anchor, controller.getStateMachine());

        pinVerifier = new OfflinePinVerifier(clock,
                loadEnvelope(runtimePrefs, "regular", false),
                loadEnvelope(runtimePrefs, "emergency", true),
                new OfflinePinVerifier.AuditSink() {
                    @Override
                    public void onAudit(String event, String detail) {
                        Log.w(TAG, "audit " + event + " " + detail);
                    }
                },
                new OfflinePinVerifier.StatePersistence() {
                    @Override
                    public String loadState() {
                        return runtimePrefs.getString(KEY_PIN_VERIFIER_STATE, null);
                    }

                    @Override
                    public void saveState(String state) {
                        runtimePrefs.edit().putString(KEY_PIN_VERIFIER_STATE, state).apply();
                    }
                });

        try {
            KioskLockController.enterLockedKiosk(this);
        } catch (RuntimeException e) {
            Log.w(TAG, "enterLockedKiosk: " + e.getMessage());
        }
        exitKioskReceiver = new AssistantExitKioskReceiver(this::exitToLauncher);
        try {
            ContextCompat.registerReceiver(this, exitKioskReceiver,
                    new IntentFilter(AssistantExitKioskReceiver.ACTION_EXIT_KIOSK),
                    ContextCompat.RECEIVER_EXPORTED);
            exitReceiverRegistered = true;
        } catch (RuntimeException e) {
            Log.w(TAG, "registerReceiver: " + e.getMessage());
        }

        // W4-1（E-01）：2A 人脸解锁识别事件桥。白名单来自锁屏策略（AssistantLocalStore），
        // 模型/模板库能力仅在创建/重进时探测一次并缓存（不每次刷新读盘）；任一缺失时
        // isAvailable() 为 false，按钮保持禁用并明确提示。
        probeFaceCapability();
        faceBridge = new AssistantFaceRecognitionBridge(clock,
                new FaceUnlockGate(clock, new HashSet<>(store.getAuthorizedUserIds()),
                        FaceUnlockGate.DEFAULT_STRICT_THRESHOLD),
                new AssistantFaceRecognitionBridge.Availability() {
                    @Override
                    public boolean hasModel() {
                        return faceCapabilityProbed && faceModelAvailable;
                    }

                    @Override
                    public boolean hasTemplates() {
                        return faceCapabilityProbed && faceTemplatesAvailable;
                    }
                },
                new AssistantFaceRecognitionBridge.CameraDriver() {
                    @Override
                    public void start() {
                        // FACE-PIPE-018：识别回调运行在引擎身份发射门临界区内，回调实现只能
                        // 「仅投递」——相机启停一律 post 到主线程，不阻塞引擎线程。start/stop
                        // 同一主线程队列保持投递顺序，后投递的 stop 排在 start 之后执行即最终停采。
                        // 注意：CameraForegroundService.start/stop 内部吞掉 Throwable 并记日志，
                        // 生产路径下桥的 REJECT_CAMERA_FAILED 分支通常不可达（单测注入异常驱动覆盖）。
                        handler.post(() -> CameraForegroundService.start(AssistantLockActivity.this));
                    }

                    @Override
                    public void stop() {
                        // 同上：只投递不阻塞引擎线程；stop 幂等，桥的窗口状态已在同步路径关闭。
                        handler.post(() -> {
                            try {
                                CameraForegroundService.stop(AssistantLockActivity.this);
                            } catch (RuntimeException e) {
                                Log.w(TAG, "face_camera_stop_failed: " + e.getClass().getSimpleName());
                            }
                        });
                    }
                },
                faceWindowScheduler);
        AssistantFaceRecognitionBridge.setActiveBridge(faceBridge);
        faceUnlockButton = findViewById(R.id.btn_face_unlock);
        if (faceUnlockButton != null) {
            faceUnlockButton.setOnClickListener(v -> onFaceUnlockClicked());
            applyFaceUnlockButtonState();
        }
        final EditText pinInput = findViewById(R.id.et_pin);
        regularPinButton = findViewById(R.id.btn_pin_regular);
        emergencyPinButton = findViewById(R.id.btn_pin_emergency);
        if (regularPinButton != null) {
            regularPinButton.setOnClickListener(v ->
                    verifyPinAsync(pinInput, regularPinButton, emergencyPinButton, false));
        }
        if (emergencyPinButton != null) {
            emergencyPinButton.setOnClickListener(v ->
                    verifyPinAsync(pinInput, regularPinButton, emergencyPinButton, true));
        }
        render();
    }

    /**
     * 接管或登记锁屏令牌引用计数：控制器主动拉起会先递增计数并下发令牌；开机直启等无令牌
     * 路径在此自行登记。若本次 Intent 携带了另一个活跃 token，只释放本实例此前持有的旧
     * token，避免 t1 泄漏；无活跃 token 的重复 Intent 保持现有令牌不变。
     */
    private void adoptOrAcquireLockToken(Intent intent) {
        long extraToken = intent == null ? 0L
                : intent.getLongExtra(AssistantLockController.EXTRA_LOCK_SCREEN_TOKEN, 0L);
        if (KioskLockController.isLockScreenTokenActive(extraToken)) {
            if (lockScreenToken != 0L && lockScreenToken != extraToken) {
                KioskLockController.releaseLockScreenActive(lockScreenToken);
            }
            lockScreenToken = extraToken;
            return;
        }
        if (lockScreenToken == 0L) {
            lockScreenToken = KioskLockController.acquireLockScreenActive();
        }
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        if (intent != null) {
            setIntent(intent);
        }
        adoptOrAcquireLockToken(intent);
    }

    @SuppressLint("MissingSuperCall")
    @SuppressWarnings("deprecation")
    @Override
    public void onBackPressed() {
        // 锁屏态绝不允许返回键绕过锁屏：故意不调用父类返回处理（否则会结束锁屏页），
        // 也不 finish、不释放锁屏。
        Log.i(TAG, "audit back_pressed_ignored");
    }

    /**
     * 逐字符从 Editable 拷入 char[] 并原地清空输入框，避免生成不可擦除的 String 副本
     * 残留 PIN 明文。
     */
    private static char[] readAndClearPin(EditText input) {
        if (input == null) {
            return new char[0];
        }
        Editable editable = input.getText();
        if (editable == null) {
            return new char[0];
        }
        int length = editable.length();
        char[] chars = new char[length];
        editable.getChars(0, length, chars, 0);
        editable.clear();
        return chars;
    }

    private void verifyPinAsync(EditText pinInput, Button regularButton,
                                Button emergencyButton, boolean emergency) {
        if (verifyingPin || exiting) {
            return;
        }
        verifyingPin = true;
        if (regularButton != null) {
            regularButton.setEnabled(false);
        }
        if (emergencyButton != null) {
            emergencyButton.setEnabled(false);
        }
        final char[] pin = readAndClearPin(pinInput);
        try {
            pinExecutor.execute(() -> {
                OfflinePinVerifier.VerifyResult result;
                try {
                    result = emergency
                            ? pinVerifier.verifyEmergencyFallbackPin(pin)
                            : pinVerifier.verifyRegularPin(pin);
                } catch (RuntimeException e) {
                    Log.w(TAG, "verifyPinAsync: 后台校验异常: " + e.getMessage());
                    handler.post(() -> {
                        if (exiting || isFinishing() || isDestroyed()) {
                            return;
                        }
                        verifyingPin = false;
                        if (regularButton != null) regularButton.setEnabled(true);
                        if (emergencyButton != null) emergencyButton.setEnabled(true);
                        Toast.makeText(AssistantLockActivity.this,
                                R.string.assistant_pin_verify_failed,
                                Toast.LENGTH_SHORT).show();
                    });
                    return;
                } finally {
                    Arrays.fill(pin, '\0');
                }
                final OfflinePinVerifier.VerifyResult verified = result;
                handler.post(() -> {
                    if (exiting || isFinishing() || isDestroyed()) {
                        return;
                    }
                    verifyingPin = false;
                    if (regularButton != null) regularButton.setEnabled(true);
                    if (emergencyButton != null) emergencyButton.setEnabled(true);
                    if (verified.accepted) {
                        unlockAndEnterHome();
                    } else {
                        Toast.makeText(AssistantLockActivity.this,
                                verified.backoffActive
                                        ? (emergency ? R.string.assistant_pin_emergency_backoff
                                                : R.string.assistant_pin_regular_backoff)
                                        : (emergency ? R.string.assistant_pin_emergency_wrong
                                                : R.string.assistant_pin_regular_wrong),
                                Toast.LENGTH_SHORT).show();
                        render();
                    }
                });
            });
        } catch (RejectedExecutionException e) {
            Arrays.fill(pin, '\0');
            verifyingPin = false;
            if (regularButton != null) regularButton.setEnabled(true);
            if (emergencyButton != null) emergencyButton.setEnabled(true);
            Log.w(TAG, "verifyPinAsync: 提交失败: " + e.getMessage());
        }
    }

    private static OfflinePinVerifier.PinEnvelope loadEnvelope(SharedPreferences prefs, String kind,
                                                                boolean emergency) {
        try {
            String prefix = KEY_NODE_PRICE_PREFIX + kind + "_";
            if (!prefs.getBoolean(prefix + "configured", false)) {
                return null;
            }
            long version = prefs.getLong(prefix + "version", 1L);
            int iterations = prefs.getInt(prefix + "iterations", OfflinePinVerifier.MIN_PBKDF2_ITERATIONS);
            String salt = prefs.getString(prefix + "salt_b64", null);
            String hash = prefs.getString(prefix + "hash_b64", null);
            if (salt == null || hash == null) {
                return null;
            }
            return OfflinePinVerifier.PinEnvelope.fromBase64(version,
                    OfflinePinVerifier.KDF_PBKDF2_HMAC_SHA256, iterations, salt, hash, emergency);
        } catch (RuntimeException e) {
            Log.w(TAG, "loadEnvelope: " + e.getMessage());
            return null;
        }
    }

    /** 探测人脸模型/模板能力一次并缓存，避免每次按钮刷新都读盘。 */
    private void probeFaceCapability() {
        if (faceCapabilityProbed) {
            return;
        }
        faceModelAvailable = hasFaceModelProfile();
        faceTemplatesAvailable = hasFaceTemplates();
        faceCapabilityProbed = true;
    }

    /** 探测人脸模型 profile 是否就绪；探测异常一律判不可用（fail-closed）。 */
    private boolean hasFaceModelProfile() {
        try {
            FaceModelManager manager = FaceModelManager.forDefault(this);
            String active = manager.activeProfileId();
            return (active != null && !active.isEmpty()) || !manager.listProfiles().isEmpty();
        } catch (RuntimeException e) {
            Log.w(TAG, "face_model_probe_failed: " + e.getClass().getSimpleName());
            return false;
        }
    }

    /** 探测是否存在已注册模板；注册表损坏/读取异常一律判不可用（fail-closed）。 */
    private boolean hasFaceTemplates() {
        try {
            AndroidEnrollmentRepository.ListResult result =
                    AndroidEnrollmentRepository.forDefaultGallery(this).list();
            if (result == null || !result.isOk()) {
                return false;
            }
            for (AndroidEnrollmentRepository.Entry entry : result.entries) {
                if (entry != null && entry.userId != null && !entry.userId.isEmpty()) {
                    return true;
                }
            }
            return false;
        } catch (RuntimeException e) {
            Log.w(TAG, "face_template_probe_failed: " + e.getClass().getSimpleName());
            return false;
        }
    }

    /** 按能力与窗口状态刷新人脸按钮：不可用保持禁用并显示明确缺失提示。 */
    private void applyFaceUnlockButtonState() {
        if (faceUnlockButton == null || faceBridge == null) {
            return;
        }
        boolean available = faceBridge.isAvailable();
        if (faceBridge.isWindowOpen()) {
            faceUnlockButton.setEnabled(false);
            faceUnlockButton.setText(R.string.assistant_face_unlock_window);
            return;
        }
        faceUnlockButton.setEnabled(available);
        faceUnlockButton.setText(available
                ? R.string.assistant_face_unlock_available
                : R.string.assistant_face_unlock_unavailable);
    }

    /** 点击人脸按钮：仅按需开启 10s 窗口，授权成功经现有 unlockAndEnterHome 解锁。 */
    private void onFaceUnlockClicked() {
        if (exiting || faceBridge == null || faceUnlockButton == null) {
            return;
        }
        if (faceBridge.isWindowOpen()) {
            return;
        }
        faceUnlockButton.setEnabled(false);
        faceUnlockButton.setText(R.string.assistant_face_unlock_window);
        AssistantFaceRecognitionBridge.Callback callback = new AssistantFaceRecognitionBridge.Callback() {
            @Override
            public void onUnlocked(String userId, double score) {
                // 不打印 userId/score 明文（生物特征识别结果）。
                handler.post(() -> {
                    if (exiting || isFinishing() || isDestroyed()) {
                        return;
                    }
                    Log.i(TAG, "audit face_unlock_success");
                    unlockAndEnterHome();
                });
            }

            @Override
            public void onWindowFailed(FaceUnlockGate.Decision reason) {
                handler.post(() -> {
                    if (exiting || isFinishing() || isDestroyed()) {
                        return;
                    }
                    Toast.makeText(AssistantLockActivity.this, faceFailureText(reason),
                            Toast.LENGTH_SHORT).show();
                });
            }

            @Override
            public void onWindowEnded() {
                handler.post(() -> {
                    if (exiting || isFinishing() || isDestroyed()) {
                        return;
                    }
                    applyFaceUnlockButtonState();
                });
            }

            @Override
            public void onWindowRejected(String reasonCode) {
                handler.post(() -> {
                    if (exiting || isFinishing() || isDestroyed()) {
                        return;
                    }
                    applyFaceUnlockButtonState();
                    Toast.makeText(AssistantLockActivity.this,
                            faceRejectionText(reasonCode), Toast.LENGTH_SHORT).show();
                });
            }
        };
        try {
            faceBridge.startWindow(FaceUnlockGate.DEFAULT_WINDOW_MS, callback);
        } catch (RuntimeException e) {
            // 兜底：桥或驱动意外异常时恢复按钮与可读提示，绝不把按钮卡在禁用态。
            Log.w(TAG, "face_unlock_start_failed: " + e.getClass().getSimpleName());
            applyFaceUnlockButtonState();
            Toast.makeText(this, R.string.assistant_face_unlock_error, Toast.LENGTH_SHORT).show();
            return;
        }
        applyFaceUnlockButtonState();
    }

    private static int faceFailureText(FaceUnlockGate.Decision reason) {
        if (reason == FaceUnlockGate.Decision.REJECTED_BACKOFF) {
            return R.string.assistant_face_unlock_backoff;
        }
        if (reason == FaceUnlockGate.Decision.REJECTED_LOW_SCORE) {
            return R.string.assistant_face_unlock_low_score;
        }
        if (reason == FaceUnlockGate.Decision.REJECTED_AUTH_FAIL) {
            return R.string.assistant_face_unlock_auth_fail;
        }
        return R.string.assistant_face_unlock_not_authorized;
    }

    private static int faceRejectionText(String reasonCode) {
        if (AssistantFaceRecognitionBridge.REJECT_BACKOFF.equals(reasonCode)) {
            return R.string.assistant_face_unlock_backoff;
        }
        if (AssistantFaceRecognitionBridge.REJECT_UNAVAILABLE.equals(reasonCode)) {
            return R.string.assistant_face_unlock_unavailable;
        }
        if (AssistantFaceRecognitionBridge.REJECT_CAMERA_FAILED.equals(reasonCode)) {
            return R.string.assistant_face_unlock_camera_failed;
        }
        return R.string.assistant_face_unlock_window;
    }

    private void unlockAndEnterHome() {
        if (exiting) {
            return;
        }
        exiting = true;
        resumed = false;
        handler.removeCallbacks(ticker);
        try {
            KioskLockController.exitLockedKiosk(this);
        } catch (RuntimeException e) {
            Log.w(TAG, "exitLockedKiosk: " + e.getMessage());
        }
        controller.unlockToAssistant();
        startActivity(new Intent(this, AssistantHomeActivity.class));
        finish();
    }

    private void exitToLauncher(String reason) {
        if (exiting) {
            return;
        }
        exiting = true;
        resumed = false;
        handler.removeCallbacks(ticker);
        controller.unlockToAssistant();
        KioskLockController.Outcome outcome = KioskLockController.exitLockedKiosk(this);
        Log.i(TAG, "audit exit_to_launcher reason=" + reason
                + " mode=" + (outcome != null ? outcome.mode : "null")
                + " outcome_reason=" + (outcome != null ? outcome.reason : "null"));
        try {
            Intent home = new Intent(Intent.ACTION_MAIN);
            home.addCategory(Intent.CATEGORY_HOME);
            home.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            startActivity(home);
        } catch (RuntimeException e) {
            Log.w(TAG, "exitToLauncher: 启动 Launcher 失败: " + e.getMessage());
        }
        finishAndRemoveTask();
    }

    private void render() {
        AssistantUiPresenter.LockUiState state = presenter.buildLockUiState();
        boolean uncalibrated = !state.waitBannerText.isEmpty();
        setText(R.id.tv_lock_time, state.timeText);
        // 未校准时只展示一条统一主提示「时间待校准 · 黄历暂停翻日」：
        // 日期/时钟来源/黄历摘要/黄历详情全部隐藏置空，避免四处重复提示。
        TextView waitBanner = findViewById(R.id.tv_wait_banner);
        if (waitBanner != null) {
            if (uncalibrated) {
                waitBanner.setText(R.string.assistant_wait_banner);
                waitBanner.setVisibility(TextView.VISIBLE);
            } else {
                waitBanner.setText("");
                waitBanner.setVisibility(TextView.GONE);
            }
        }
        setText(R.id.tv_lock_date, uncalibrated ? "" : state.dateText);
        setVisibility(R.id.tv_lock_date, uncalibrated ? View.GONE : View.VISIBLE);
        setText(R.id.tv_lock_clock_source,
                uncalibrated ? "" : clockSourceText(state.clockSourceKind));
        setVisibility(R.id.tv_lock_clock_source, uncalibrated ? View.GONE : View.VISIBLE);
        setText(R.id.tv_lock_holiday, state.holidayText.isEmpty()
                ? getString(R.string.assistant_holiday_empty) : state.holidayText);
        setText(R.id.tv_lock_weather, state.weatherText.isEmpty()
                ? getString(R.string.assistant_weather_empty) : state.weatherText);
        setText(R.id.tv_lock_almanac_summary, uncalibrated ? "" : state.almanacSummary);
        setVisibility(R.id.tv_lock_almanac_summary, uncalibrated ? View.GONE : View.VISIBLE);
        TraditionalAlmanacSnapshot snap = state.almanac;
        StringBuilder extra = new StringBuilder();
        if (!uncalibrated && snap != null && !snap.calibrationRequired) {
            extra.append(getString(R.string.assistant_almanac_extra_ganzhi,
                    snap.ganZhiYear, snap.ganZhiDay)).append('\n');
            extra.append(getString(R.string.assistant_almanac_extra_yi, join(snap.recommends))).append('\n');
            extra.append(getString(R.string.assistant_almanac_extra_ji, join(snap.avoids))).append('\n');
            extra.append(getString(R.string.assistant_almanac_extra_chongsha, snap.chongSha)).append('\n');
            extra.append(getString(R.string.assistant_almanac_extra_duty,
                    snap.dutyStar, snap.fetalGod));
        }
        setText(R.id.tv_lock_almanac_extra, extra.toString());
        setVisibility(R.id.tv_lock_almanac_extra, extra.length() == 0 ? View.GONE : View.VISIBLE);
    }

    private void setVisibility(int id, int visibility) {
        View v = findViewById(id);
        if (v != null) {
            v.setVisibility(visibility);
        }
    }

    private String clockSourceText(int sourceKind) {
        switch (sourceKind) {
            case AssistantUiPresenter.CLOCK_SOURCE_LAPTOP:
                return getString(R.string.assistant_clock_source_laptop);
            case AssistantUiPresenter.CLOCK_SOURCE_PEER:
                return getString(R.string.assistant_clock_source_peer);
            default:
                return "";
        }
    }

    private static String join(java.util.List<String> items) {
        StringBuilder sb = new StringBuilder();
        if (items != null) {
            for (int i = 0; i < items.size(); i++) {
                if (i > 0) sb.append('、');
                sb.append(items.get(i));
            }
        }
        return sb.toString();
    }

    private void setText(int id, String text) {
        TextView tv = findViewById(id);
        if (tv != null) {
            tv.setText(text == null ? "" : text);
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (exiting || isFinishing()) {
            return;
        }
        if (faceBridge != null) {
            AssistantFaceRecognitionBridge.setActiveBridge(faceBridge);
            applyFaceUnlockButtonState();
        }
        resumed = true;
        handler.removeCallbacks(ticker);
        ticker.run();
    }

    @Override
    protected void onPause() {
        resumed = false;
        handler.removeCallbacks(ticker);
        if (faceBridge != null) {
            faceBridge.cancel();
            AssistantFaceRecognitionBridge.clearActiveBridge(faceBridge);
        }
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        if (faceBridge != null) {
            faceBridge.cancel();
            AssistantFaceRecognitionBridge.clearActiveBridge(faceBridge);
        }
        if (exitReceiverRegistered) {
            try {
                unregisterReceiver(exitKioskReceiver);
            } catch (IllegalArgumentException e) {
                Log.w(TAG, "onDestroy: unregisterReceiver: " + e.getMessage());
            }
            exitReceiverRegistered = false;
        }
        resumed = false;
        handler.removeCallbacks(ticker);
        pinExecutor.shutdownNow();
        if (lockScreenToken != 0L) {
            KioskLockController.releaseLockScreenActive(lockScreenToken);
            lockScreenToken = 0L;
        }
        super.onDestroy();
    }
}
