package com.example.rk3288_opencv.assistant.ui;

import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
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
import com.example.rk3288_opencv.assistant.feed.FeedCardViewModel;
import com.example.rk3288_opencv.assistant.feed.TraditionalAlmanacSnapshot;
import com.example.rk3288_opencv.assistant.lock.AssistantExitKioskReceiver;
import com.example.rk3288_opencv.assistant.lock.DeviceLockStateMachine;
import com.example.rk3288_opencv.assistant.lock.FaceUnlockGate;
import com.example.rk3288_opencv.assistant.lock.KioskLockController;
import com.example.rk3288_opencv.assistant.lock.OfflinePinVerifier;

import java.io.File;
import java.io.IOException;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashSet;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;

/**
 * 1920×1080 横屏锁定态界面（A4-3）：左栏公开时间/锚点/节假日/天气，右栏传统黄历摘要，
 * 底栏人脸识别窗口入口与常规/保底 PIN；零私人待办展示。
 */
public class AssistantLockActivity extends AppCompatActivity {

    private static final String TAG = "AssistantLockUI";
    private static final String PREFS_RUNTIME = "assistant_runtime";
    private static final String KEY_ANCHOR_UTC_MS = "anchor_utc_ms";
    private static final String KEY_AUTHORIZED_USER_IDS = "authorized_user_ids";
    private static final String KEY_NODE_PRICE_PREFIX = "pin_";

    private final Handler handler = new Handler(Looper.getMainLooper());
    private final ExecutorService pinExecutor = Executors.newSingleThreadExecutor();
    private ElapsedRealtimeClock clock;
    private MonotonicClockAnchor anchor;
    private FeedCardViewModel feed;
    private AssistantUiPresenter presenter;
    private DeviceLockStateMachine lockMachine;
    private FaceUnlockGate faceGate;
    private OfflinePinVerifier pinVerifier;
    private boolean resumed;
    private boolean verifyingPin;
    private boolean exiting;
    private boolean exitReceiverRegistered;
    private AssistantExitKioskReceiver exitKioskReceiver;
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
        lockMachine = new DeviceLockStateMachine(clock, new DeviceLockStateMachine.CameraWakeCallback() {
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
        }, Collections.singleton("ph.spacedesk.beta"));
        lockMachine.startLocked();
        presenter = new AssistantUiPresenter(feed, anchor, lockMachine);

        Set<String> authorized = new HashSet<String>();
        String rawIds = runtimePrefs.getString(KEY_AUTHORIZED_USER_IDS, "");
        if (rawIds != null && !rawIds.trim().isEmpty()) {
            for (String id : rawIds.split(",")) {
                String v = id.trim();
                if (!v.isEmpty()) {
                    authorized.add(v);
                }
            }
        }
        faceGate = new FaceUnlockGate(clock, authorized, FaceUnlockGate.DEFAULT_STRICT_THRESHOLD);
        pinVerifier = new OfflinePinVerifier(clock,
                loadEnvelope(runtimePrefs, "regular", false),
                loadEnvelope(runtimePrefs, "emergency", true),
                new OfflinePinVerifier.AuditSink() {
                    @Override
                    public void onAudit(String event, String detail) {
                        Log.w(TAG, "audit " + event + " " + detail);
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

        Button faceButton = findViewById(R.id.btn_face_unlock);
        if (faceButton != null) {
            faceButton.setOnClickListener(v -> {
                boolean opened = faceGate.openRecognitionWindow();
                Toast.makeText(this,
                        opened ? "已开启 10 秒人脸识别窗口" : "识别退避中，请稍后或使用 PIN",
                        Toast.LENGTH_SHORT).show();
            });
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

    private static char[] readAndClearPin(EditText input) {
        if (input == null) {
            return new char[0];
        }
        String text = input.getText() == null ? "" : input.getText().toString();
        input.setText("");
        return text.toCharArray();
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
                        Toast.makeText(AssistantLockActivity.this, "PIN 校验失败",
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
                                        ? (emergency ? "保底 PIN 退避中，请稍后再试"
                                                : "常规 PIN 退避中，请稍后再试")
                                        : (emergency ? "保底 PIN 错误" : "常规 PIN 错误"),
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
        lockMachine.unlockToAssistant();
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
        lockMachine.unlockToAssistant();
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
        setText(R.id.tv_lock_time, state.timeText);
        setText(R.id.tv_lock_date, state.dateText);
        setText(R.id.tv_lock_clock_source, state.clockSourceText);
        TextView waitBanner = findViewById(R.id.tv_wait_banner);
        if (waitBanner != null) {
            waitBanner.setText(state.waitBannerText);
            waitBanner.setVisibility(state.waitBannerText.isEmpty() ? TextView.GONE : TextView.VISIBLE);
        }
        setText(R.id.tv_lock_holiday, state.holidayText.isEmpty() ? "节假日信息待同步" : state.holidayText);
        setText(R.id.tv_lock_weather, state.weatherText.isEmpty() ? "天气信息待同步" : state.weatherText);
        setText(R.id.tv_lock_almanac_summary, state.almanacSummary);
        TraditionalAlmanacSnapshot snap = state.almanac;
        StringBuilder extra = new StringBuilder();
        if (snap != null && !snap.calibrationRequired) {
            extra.append("干支: ").append(snap.ganZhiYear).append(" ").append(snap.ganZhiDay).append('\n');
            extra.append("宜: ").append(join(snap.recommends)).append('\n');
            extra.append("忌: ").append(join(snap.avoids)).append('\n');
            extra.append("冲煞: ").append(snap.chongSha).append('\n');
            extra.append("值星: ").append(snap.dutyStar).append(" · 胎神: ").append(snap.fetalGod);
        }
        setText(R.id.tv_lock_almanac_extra, extra.toString());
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
        resumed = true;
        handler.removeCallbacks(ticker);
        ticker.run();
    }

    @Override
    protected void onPause() {
        resumed = false;
        handler.removeCallbacks(ticker);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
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
        KioskLockController.setLockScreenActive(false);
        super.onDestroy();
    }
}
