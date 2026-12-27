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

import com.example.rk3288_opencv.CameraForegroundService;
import com.example.rk3288_opencv.R;
import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;
import com.example.rk3288_opencv.assistant.feed.AssistantFeedCard;
import com.example.rk3288_opencv.assistant.feed.FeedCardViewModel;
import com.example.rk3288_opencv.assistant.feed.TraditionalAlmanacSnapshot;
import com.example.rk3288_opencv.assistant.lock.AssistantExitKioskReceiver;
import com.example.rk3288_opencv.assistant.lock.AssistantFaceRecognitionBridge;
import com.example.rk3288_opencv.assistant.lock.AssistantLockController;
import com.example.rk3288_opencv.assistant.lock.DeviceLockStateMachine;
import com.example.rk3288_opencv.assistant.lock.FaceUnlockGate;
import com.example.rk3288_opencv.assistant.lock.KioskLockController;
import com.example.rk3288_opencv.assistant.lock.OfflinePinVerifier;
import com.example.rk3288_opencv.assistant.sync.AssistantNodeImportManager;
import com.example.rk3288_opencv.assistant.sync.NodeSyncCoordinator;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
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
    private static final String PENDING_NODE_IMPORT_FILE = "node_import.json";

    private final Handler handler = new Handler(Looper.getMainLooper());
    private final ExecutorService pinExecutor = Executors.newSingleThreadExecutor();
    private ElapsedRealtimeClock clock;
    private MonotonicClockAnchor anchor;
    private AssistantLocalStore store;
    private FeedCardViewModel feed;
    private AssistantUiPresenter presenter;
    private AssistantLockController controller;
    private OfflinePinVerifier pinVerifier;
    private AssistantFaceRecognitionBridge faceBridge;
    private NodeSyncCoordinator syncCoordinator;
    private boolean storeLoaded;
    private long lockScreenToken;
    private boolean resumed;
    private boolean verifyingPin;
    private boolean exiting;
    private boolean exitReceiverRegistered;
    private AssistantExitKioskReceiver exitKioskReceiver;
    private Button faceUnlockButton;
    private Button regularPinButton;
    private Button emergencyPinButton;
    private String lastLockRenderKey;

    private final Runnable ticker = new Runnable() {
        @Override
        public void run() {
            // R2（W3-4）：ticker 只按「黄历渲染 key | 锚点来源」短路，同一分钟内不重算黄历；
            // 跨分钟/跨日/校准或来源变化才触发 render()。
            String key = currentLockRenderKey();
            if (!key.equals(lastLockRenderKey)) {
                render();
            }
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
        AssistantNodeImportManager.Storage nodeStorage = prefsStorage(runtimePrefs);
        consumePendingNodeImport(nodeStorage);
        long savedAnchor = runtimePrefs.getLong(KEY_ANCHOR_UTC_MS, 0L);
        if (savedAnchor > 0L) {
            anchor.updateFromLaptop(savedAnchor);
        }

        store = new AssistantLocalStore(new File(getFilesDir(), "assistant_store.txt"));
        // I-2：load 失败时隔离损坏文件并禁止启动同步协调器，避免入站帧以空库覆盖原文件。
        storeLoaded = loadLocalStore();
        feed = new FeedCardViewModel(store, clock);
        // W4-3：锁屏只把公开 weather/holiday 缓存注入 feed，私有/未知卡片绝不进入锁屏数据流。
        feed.setCards(filterPublicFeedCards(store.listFeedCards()));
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
        // 模型/模板库能力与相机驱动/主线程调度统一由设备端工厂探测与构造（W4-2）；
        // 任一能力缺失时 isAvailable() 为 false，按钮保持禁用并明确提示。
        faceBridge = AssistantFaceRecognitionBridge.forDevice(this,
                new HashSet<>(store.getAuthorizedUserIds()), clock);
        AssistantFaceRecognitionBridge.setActiveBridge(faceBridge);
        controller.setFaceRecognitionBridge(faceBridge);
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
        setupNodeSync(runtimePrefs);
        render();
    }

    /**
     * W4-3：SharedPreferences 的 {@link AssistantNodeImportManager.Storage} 适配（单 Editor 批量提交）。
     * 两 Activity 各保留一份薄适配，避免 manager 引入 Android 类型破坏纯 JVM 单测。
     * 注意：SharedPreferences.commit() 返回 false 时内存副本可能已更新且无法回滚，此处仅如实抛
     * IOException，调用方据此 fail-closed（保留 pending 文件供重试），不宣称严格全成/全败。
     */
    private static AssistantNodeImportManager.Storage prefsStorage(final SharedPreferences prefs) {
        return new AssistantNodeImportManager.Storage() {
            @Override
            public String getString(String key, String defaultValue) {
                try {
                    return prefs.getString(key, defaultValue);
                } catch (ClassCastException e) {
                    return defaultValue;
                }
            }

            @Override
            public long getLong(String key, long defaultValue) {
                try {
                    return prefs.getLong(key, defaultValue);
                } catch (ClassCastException e) {
                    return defaultValue;
                }
            }

            @Override
            public int getInt(String key, int defaultValue) {
                try {
                    return prefs.getInt(key, defaultValue);
                } catch (ClassCastException e) {
                    return defaultValue;
                }
            }

            @Override
            public boolean getBoolean(String key, boolean defaultValue) {
                try {
                    return prefs.getBoolean(key, defaultValue);
                } catch (ClassCastException e) {
                    return defaultValue;
                }
            }

            @Override
            public void commitAll(Map<String, Object> values) throws IOException {
                SharedPreferences.Editor editor = prefs.edit();
                for (Map.Entry<String, Object> entry : values.entrySet()) {
                    Object value = entry.getValue();
                    if (value instanceof Boolean) {
                        editor.putBoolean(entry.getKey(), (Boolean) value);
                    } else if (value instanceof Integer) {
                        editor.putInt(entry.getKey(), (Integer) value);
                    } else if (value instanceof Long) {
                        editor.putLong(entry.getKey(), (Long) value);
                    } else {
                        editor.putString(entry.getKey(), value == null ? "" : String.valueOf(value));
                    }
                }
                if (!editor.commit()) {
                    throw new IOException("prefs_commit_failed");
                }
            }
        };
    }

    /** 加载本地存储；失败时把损坏文件改名隔离（保留原文件不删除）并返回 false。 */
    private boolean loadLocalStore() {
        try {
            store.load();
            return true;
        } catch (IOException e) {
            Log.w(TAG, "load: 读取本地待办失败: " + e.getClass().getSimpleName());
            if (!quarantineCorruptStore()) {
                Log.w(TAG, "load: 损坏本地存储隔离失败");
            }
            return false;
        }
    }

    /**
     * 把损坏的本地存储改名隔离（保留原文件不删除）。返回 true 表示隔离成功或原路径已不存在；
     * 返回 false 表示改名失败/异常、损坏文件仍留在原路径。
     */
    private boolean quarantineCorruptStore() {
        try {
            File corrupt = store.getFile();
            if (!corrupt.exists()) {
                return true;
            }
            File parent = corrupt.getAbsoluteFile().getParentFile();
            File isolated = new File(parent,
                    corrupt.getName() + ".corrupt-" + System.currentTimeMillis());
            if (!corrupt.renameTo(isolated)) {
                Log.w(TAG, "quarantineCorruptStore: 隔离损坏本地存储失败");
                return false;
            }
            return true;
        } catch (RuntimeException e) {
            Log.w(TAG, "quarantineCorruptStore: 隔离损坏本地存储异常: "
                    + e.getClass().getSimpleName());
            return false;
        }
    }

    /** 消费 ADB 导入脚本落地的 pending 节点配置；失败/不存在静默处理且日志不含任何秘密。 */
    private void consumePendingNodeImport(AssistantNodeImportManager.Storage storage) {
        try {
            AssistantNodeImportManager.ImportResult result =
                    AssistantNodeImportManager.consumePendingImport(
                            new File(getFilesDir(), PENDING_NODE_IMPORT_FILE), storage);
            if (result.success) {
                Log.i(TAG, "consumePendingNodeImport: 已导入节点配置 node=" + result.nodeId);
            } else if (!AssistantNodeImportManager.REASON_NOT_FOUND.equals(result.reason)) {
                Log.w(TAG, "consumePendingNodeImport: 节点配置导入被拒绝 reason=" + result.reason);
            }
            if (!result.pendingFileRemoved
                    && !AssistantNodeImportManager.REASON_NOT_FOUND.equals(result.reason)) {
                Log.w(TAG, "consumePendingNodeImport: pending 文件未清理 reason=" + result.reason);
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "consumePendingNodeImport: 处理失败: " + e.getClass().getSimpleName());
        }
    }

    /** 锁屏可见卡片过滤：仅 public_lockscreen 且 weather/holiday，私有/未知卡片一律丢弃。 */
    private static List<AssistantFeedCard> filterPublicFeedCards(List<AssistantFeedCard> cards) {
        List<AssistantFeedCard> out = new ArrayList<>();
        if (cards != null) {
            for (AssistantFeedCard c : cards) {
                if (c == null) {
                    continue;
                }
                String type = c.cardType == null ? "" : c.cardType;
                if (!FeedCardViewModel.CARD_TYPE_WEATHER.equals(type)
                        && !FeedCardViewModel.CARD_TYPE_HOLIDAY.equals(type)) {
                    continue;
                }
                if (!FeedCardViewModel.VISIBILITY_PUBLIC.equals(c.visibility)) {
                    continue;
                }
                out.add(c.copy());
            }
        }
        return out;
    }

    /** 有效导入配置存在时创建同步协调器并注入锁屏公开卡片；否则保持本地离线展示。 */
    private void setupNodeSync(SharedPreferences runtimePrefs) {
        if (!storeLoaded) {
            // I-2 fail-closed：store.load() 失败时不创建协调器/不注册监听，防止入站帧覆盖损坏文件。
            return;
        }
        NodeSyncCoordinator.NodeConfig config =
                AssistantNodeImportManager.buildNodeConfig(prefsStorage(runtimePrefs));
        if (config == null) {
            return;
        }
        NodeSyncCoordinator coordinator = new NodeSyncCoordinator(config, store, anchor, clock);
        coordinator.setFeedCardListener(cards -> {
            final List<AssistantFeedCard> publicCards = filterPublicFeedCards(cards);
            runOnUiThread(() -> {
                if (exiting || isFinishing() || isDestroyed() || feed == null) {
                    return;
                }
                feed.setCards(publicCards);
                if (presenter != null) {
                    render();
                }
            });
        });
        syncCoordinator = coordinator;
    }

    private void startNodeSync() {
        if (syncCoordinator == null) {
            return;
        }
        try {
            syncCoordinator.start();
        } catch (IOException e) {
            Log.w(TAG, "startNodeSync: 同步启动失败: " + e.getClass().getSimpleName());
        }
    }

    private void stopNodeSync() {
        if (syncCoordinator == null) {
            return;
        }
        try {
            syncCoordinator.stop();
        } catch (RuntimeException e) {
            Log.w(TAG, "stopNodeSync: 同步停止异常: " + e.getClass().getSimpleName());
        }
    }

    /**
     * 接管或登记锁屏令牌引用计数：控制器主动拉起会先递增计数并下发令牌；开机直启等无令牌
     * 路径在此自行登记。若本次 Intent 携带了另一个活跃 token，只释放本实例此前持有的旧
     * token，避免 t1 泄漏；无活跃 token 的重复 Intent 保持现有令牌不变。并发拉起（如无障碍
     * 拉回覆盖了控制器 Intent）导致 extra 丢失时，优先认领控制器预登记的 pending 令牌，
     * 避免旧令牌悬空泄漏。
     */
    private void adoptOrAcquireLockToken(Intent intent) {
        long extraToken = intent == null ? 0L
                : intent.getLongExtra(AssistantLockController.EXTRA_LOCK_SCREEN_TOKEN, 0L);
        if (KioskLockController.isLockScreenTokenActive(extraToken)) {
            KioskLockController.confirmLockScreenActive(extraToken);
            if (lockScreenToken != 0L && lockScreenToken != extraToken) {
                KioskLockController.releaseLockScreenActive(lockScreenToken);
            }
            lockScreenToken = extraToken;
            return;
        }
        long pending = KioskLockController.claimPendingLockScreenActive();
        if (lockScreenToken == 0L) {
            lockScreenToken = pending != 0L
                    ? pending : KioskLockController.acquireLockScreenActive();
        } else if (pending != 0L && pending != lockScreenToken) {
            // M-1：已有旧实例持令牌时若控制器又预登记了新的 pending（快速回锁），
            // 认领新 pending 并释放本实例旧令牌，避免旧 pending 无人接管成为孤儿。
            KioskLockController.releaseLockScreenActive(lockScreenToken);
            lockScreenToken = pending;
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
            // 兜底：桥或驱动意外异常时先幂等取消桥（可能已部分打开窗口/登记状态），再恢复按钮与
            // 可读提示，绝不把按钮卡在禁用态。
            Log.w(TAG, "face_unlock_start_failed: " + e.getClass().getSimpleName());
            faceBridge.cancel();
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

    /** 锁屏轻量渲染 key：黄历分钟/日期/校准 key 与锚点来源（R2，W3-4）。 */
    private String currentLockRenderKey() {
        String almanacKey = presenter == null ? "uninit" : presenter.currentAlmanacRenderKey();
        String source = anchor == null ? "none" : anchor.getSource().name();
        return almanacKey + "|" + source;
    }

    private void render() {
        // R2：每次渲染开头记录 key（事件/卡片回调直接调用 render() 仍立即刷新；ticker 据此短路）。
        lastLockRenderKey = currentLockRenderKey();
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
        startNodeSync();
        ticker.run();
    }

    @Override
    protected void onPause() {
        resumed = false;
        handler.removeCallbacks(ticker);
        // W4-3：锁屏退到后台/进入 Home 时停止节点同步（按生命周期启停）。
        stopNodeSync();
        if (faceBridge != null) {
            faceBridge.cancel();
            AssistantFaceRecognitionBridge.clearActiveBridge(faceBridge);
            // M-1：按实例解绑控制器默认桥（不误清锁屏解锁后 Home 新绑定的桥）。
            if (controller != null) {
                controller.clearFaceRecognitionBridge(faceBridge);
            }
        }
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        stopNodeSync();
        if (syncCoordinator != null) {
            syncCoordinator.setFeedCardListener(null);
            syncCoordinator = null;
        }
        if (faceBridge != null) {
            faceBridge.cancel();
            AssistantFaceRecognitionBridge.clearActiveBridge(faceBridge);
            if (controller != null) {
                controller.clearFaceRecognitionBridge(faceBridge);
            }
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
