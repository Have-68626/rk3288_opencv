package com.example.rk3288_opencv.assistant.ui;

import android.content.Intent;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import androidx.appcompat.app.AlertDialog;
import androidx.appcompat.app.AppCompatActivity;
import androidx.core.content.ContextCompat;

import com.example.rk3288_opencv.CameraForegroundService;
import com.example.rk3288_opencv.MainActivity;
import com.example.rk3288_opencv.R;
import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.AssistantTodoItem;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;
import com.example.rk3288_opencv.assistant.feed.FeedCardViewModel;
import com.example.rk3288_opencv.assistant.lock.AssistantFaceRecognitionBridge;
import com.example.rk3288_opencv.assistant.lock.AssistantLockAccessibilityService;
import com.example.rk3288_opencv.assistant.lock.AssistantLockController;
import com.example.rk3288_opencv.assistant.lock.DeviceLockState;
import com.example.rk3288_opencv.assistant.lock.DeviceLockStateMachine;
import com.example.rk3288_opencv.assistant.sync.AssistantNodeImportManager;
import com.example.rk3288_opencv.assistant.sync.NodeSyncCoordinator;

import java.io.File;
import java.io.IOException;
import java.util.HashSet;
import java.util.List;
import java.util.Map;

/**
 * 1920×1080 横屏解锁态界面（Theme.VfAssistant）：左栏卡片流（时间/概览/黄历/扩展卡片，
 * A-12 去重后天气/节假日只入概览）+ 完整黄历展开弹窗，右栏待办增删改勾（可见编辑/删除按钮
 * + [冲突副本] 徽标）+ 底部新增行，底栏主次分区（一键锁屏为主按钮；切后台/原桌面走显式
 * HOME Intent，兜底 moveTaskToBack）与可见同步状态徽标/详情。
 *
 * <p>W3-4（A-12b）：每秒 ticker 只刷新时钟文本并按分钟 key 检查黄历；待办子视图仅在行签名
 * 变化时重建；黄历摘要仅在分钟/日期/校准状态变化时重算。</p>
 */
public class AssistantHomeActivity extends AppCompatActivity {

    private static final String TAG = "AssistantHomeUI";
    private static final String PREFS_RUNTIME = "assistant_runtime";
    private static final String KEY_ANCHOR_UTC_MS = "anchor_utc_ms";
    private static final String KEY_NODE_ID = "node_id";
    private static final String PENDING_NODE_IMPORT_FILE = "node_import.json";

    private final Handler handler = new Handler(Looper.getMainLooper());
    private ElapsedRealtimeClock clock;
    private MonotonicClockAnchor anchor;
    private AssistantLocalStore store;
    private FeedCardViewModel feed;
    private AssistantUiPresenter presenter;
    private AssistantLockController controller;
    private AssistantFaceRecognitionBridge faceBridge;
    private NodeSyncCoordinator syncCoordinator;
    private boolean storeLoaded;
    private boolean resumed;
    private boolean inForeground;
    private boolean renderedOnce;
    private String lastTodoSignature;
    private String lastAlmanacKey;
    private static final long LOCKED_FINISH_DELAY_MS = 1500L;
    private static final int LOCKED_FINISH_MAX_RETRIES = 3;
    private int lockedFinishRetries;

    private final Runnable lockedFinishTask = new Runnable() {
        @Override
        public void run() {
            if (isFinishing() || isDestroyed()) {
                return;
            }
            if (inForeground && controller != null
                    && controller.getState() == DeviceLockState.LOCKED
                    && lockedFinishRetries < LOCKED_FINISH_MAX_RETRIES) {
                // I-2：延迟到点 Home 仍在前台（锁屏页慢启动或被拒），继续隐藏并延后，
                // 绝不在锁屏页尚未覆盖前同步 finish 取消待启动的锁屏 Activity。
                lockedFinishRetries++;
                handler.postDelayed(this, LOCKED_FINISH_DELAY_MS);
                return;
            }
            finish();
        }
    };

    // 仅负责本 Activity 的界面刷新；自动回锁与锁屏拉起统一由进程级控制器完成。
    private final Runnable ticker = new Runnable() {
        @Override
        public void run() {
            if (controller != null && controller.getState() == DeviceLockState.LOCKED) {
                concealAndFinishLocked();
                return;
            }
            onTickRender();
            if (resumed) {
                handler.postDelayed(this, 1000L);
            }
        }
    };

    /**
     * 每秒 ticker 的轻量渲染：刷新时钟文本，仅在黄历渲染 key（分钟/日期/校准状态）变化时
     * 重算黄历摘要，并按待办行签名差分决定是否重建待办子视图（A-12b）。签名取自本地存储的
     * 轻量投影（不构建卡片堆、不重算黄历），外部同步写入新待办后最多 1 秒内可感知。
     */
    private void onTickRender() {
        renderClock();
        renderAlmanac(false);
        renderTodos();
        renderSyncStatus();
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_assistant_home);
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
        // W4-3：先注入已缓存的公开/入站卡片（跨 Activity/重启保留），再由同步监听增量刷新。
        feed.setCards(store.listFeedCards());
        controller = AssistantLockController.getInstance();
        controller.bindContext(this);
        controller.setCameraWakeCallback(new DeviceLockStateMachine.CameraWakeCallback() {
            @Override
            public void onStopCamera() {
                try {
                    CameraForegroundService.stop(AssistantHomeActivity.this);
                } catch (RuntimeException e) {
                    Log.w(TAG, "onStopCamera: " + e.getMessage());
                }
            }

            @Override
            public boolean onPresenceCheck() {
                return false;
            }
        });
        // 解锁只由 AssistantLockActivity.unlockAndEnterHome() 负责；Home 若在 LOCKED 态被创建
        // （例如锁屏页异常重建）必须立即结束且绝不渲染私人待办。
        if (controller.getState() == DeviceLockState.LOCKED) {
            finish();
            return;
        }
        // W4-2：锁前 15s 在座复核使用设备端人脸桥（与锁屏页同一工厂）；仅解锁态绑定，
        // 避免 LOCKED 重建的 Home 抢绑/清理锁屏页的桥。
        faceBridge = AssistantFaceRecognitionBridge.forDevice(this,
                new HashSet<>(store.getAuthorizedUserIds()), clock);
        AssistantFaceRecognitionBridge.setActiveBridge(faceBridge);
        controller.setFaceRecognitionBridge(faceBridge);
        presenter = new AssistantUiPresenter(feed, anchor, controller.getStateMachine());

        wireBottomBar();
        wireTodoInput();
        // W4-3：仅在已解锁且已导入有效节点配置时创建同步协调器（LOCKED 早退路径不会到达这里）。
        setupNodeSync(runtimePrefs);
        render();
    }

    /**
     * 无无障碍权限或进程被回收后重建时由 onStart/onResume 补做：确保后台定时器在跑、
     * 补推进状态机并重新绑定前台监听器。诚实边界：没有无障碍授权时仍需依赖 Activity
     * 生命周期与定时拉起，无法假装持续强控。
     */
    private void startControllerAndBindListener() {
        if (controller == null) {
            return;
        }
        controller.start();
        controller.tick();
        AssistantLockAccessibilityService.setForegroundListener(
                new AssistantLockAccessibilityService.ForegroundListener() {
                    @Override
                    public void onForegroundPackage(String packageName, boolean mirrorWhitelisted) {
                        if (controller != null) {
                            controller.onForegroundPackage(packageName, mirrorWhitelisted);
                        }
                    }
                });
    }

    public void setSyncCoordinator(NodeSyncCoordinator coordinator) {
        this.syncCoordinator = coordinator;
        renderSyncStatus();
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
                Log.w(TAG, "load: 损坏本地存储隔离失败，禁止本地保存覆盖原文件");
            }
            return false;
        }
    }

    /**
     * 把损坏的本地存储改名隔离（保留原文件不删除）。返回 true 表示隔离成功或原路径已不存在；
     * 返回 false 表示改名失败/异常、损坏文件仍留在原路径，调用方必须禁止本地保存以免覆盖。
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

    /** 有效导入配置存在时创建同步协调器并把入站卡片注入 FeedCardViewModel；否则保持本地离线。 */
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
        coordinator.setFeedCardListener(cards -> runOnUiThread(() -> {
            if (isFinishing() || isDestroyed() || feed == null) {
                return;
            }
            feed.setCards(cards);
            if (presenter != null) {
                renderFeedCards();
            }
        }));
        setSyncCoordinator(coordinator);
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

    @Override
    public void onUserInteraction() {
        super.onUserInteraction();
        if (controller != null) {
            controller.onUserActivity();
        }
    }

    private void wireBottomBar() {
        Button lockButton = findViewById(R.id.btn_lock_now);
        if (lockButton != null) {
            lockButton.setOnClickListener(v -> {
                // 一键锁屏由控制器统一递增锁屏引用计数并拉起锁屏页，同时结束 Home 防止私人内容残留。
                if (controller != null) {
                    controller.lockNow();
                }
                finish();
            });
        }
        Button backgroundButton = findViewById(R.id.btn_background);
        if (backgroundButton != null) {
            backgroundButton.setOnClickListener(v -> goHomeOrBackground());
        }
        Button mirrorButton = findViewById(R.id.btn_mirror_spacedesk);
        if (mirrorButton != null) {
            mirrorButton.setOnClickListener(v -> openSpacedesk());
        }
        Button syncButton = findViewById(R.id.btn_sync_status);
        if (syncButton != null) {
            syncButton.setOnClickListener(v -> showSyncStatus());
        }
        Button visualButton = findViewById(R.id.btn_visual_settings);
        if (visualButton != null) {
            visualButton.setOnClickListener(v -> startActivity(new Intent(this, MainActivity.class)));
        }
        Button detailButton = findViewById(R.id.btn_almanac_detail);
        if (detailButton != null) {
            detailButton.setOnClickListener(v -> showAlmanacDialog());
        }
    }

    private void wireTodoInput() {
        Button addButton = findViewById(R.id.btn_add_todo);
        if (addButton != null) {
            addButton.setOnClickListener(v -> addTodo());
        }
    }

    /**
     * 切后台/原桌面：主路径使用显式 {@code Intent.ACTION_MAIN + CATEGORY_HOME}；
     * 找不到 HOME handler 时兜底 {@code moveTaskToBack(true)}。
     */
    private void goHomeOrBackground() {
        if (controller != null) {
            controller.onAppMovedToBackground();
        }
        Intent home = new Intent(Intent.ACTION_MAIN);
        home.addCategory(Intent.CATEGORY_HOME);
        home.setFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        try {
            startActivity(home);
        } catch (RuntimeException e) {
            Log.w(TAG, "goHomeOrBackground: 启动原桌面失败，退回切后台: " + e.getMessage());
            Toast.makeText(this, R.string.assistant_home_intent_failed, Toast.LENGTH_SHORT).show();
            moveTaskToBack(true);
        }
    }

    private void openSpacedesk() {
        Intent launch = getPackageManager().getLaunchIntentForPackage("ph.spacedesk.beta");
        if (launch == null) {
            Toast.makeText(this, R.string.assistant_spacedesk_missing, Toast.LENGTH_SHORT).show();
            return;
        }
        try {
            startActivity(launch);
        } catch (RuntimeException e) {
            Log.w(TAG, "openSpacedesk: " + e.getMessage());
            Toast.makeText(this, R.string.assistant_spacedesk_failed, Toast.LENGTH_SHORT).show();
        }
    }

    private String syncBadgeText() {
        if (syncCoordinator == null) {
            return getString(R.string.assistant_sync_local_only);
        }
        return getString(R.string.assistant_sync_state_format,
                syncCoordinator.getSyncState().summary());
    }

    private String syncDetailText() {
        if (syncCoordinator == null) {
            return getString(R.string.assistant_sync_detail_local);
        }
        return getString(R.string.assistant_sync_detail_format,
                syncCoordinator.getSyncState().summary(), syncCoordinator.getLastSyncElapsedMs());
    }

    private void renderSyncStatus() {
        if (presenter == null) {
            return;
        }
        setText(R.id.tv_sync_status, syncBadgeText());
    }

    /** 同步状态：底栏始终可见徽标（tv_sync_status），点击弹出详情对话框。 */
    private void showSyncStatus() {
        String detail = syncDetailText();
        setText(R.id.tv_sync_status, syncBadgeText());
        new AlertDialog.Builder(this)
                .setTitle(R.string.assistant_sync_status_title)
                .setMessage(detail)
                .setPositiveButton(R.string.assistant_dialog_ok, null)
                .show();
    }

    private String localNodeId() {
        String id = getSharedPreferences(PREFS_RUNTIME, MODE_PRIVATE).getString(KEY_NODE_ID, "node_a");
        if ("laptop".equals(id) || "node_a".equals(id) || "node_b".equals(id)) {
            return id;
        }
        return "node_a";
    }

    private void persistStore() {
        if (!storeLoaded) {
            // R-3 fail-closed：store.load() 失败（尤其隔离改名也失败时损坏文件仍在原路径）禁止
            // 本地 save() 以空库覆盖损坏文件；提示用户保存失败。
            Log.w(TAG, "persist: 本地存储未成功加载，跳过保存以免覆盖原文件");
            Toast.makeText(this, R.string.assistant_todo_save_failed, Toast.LENGTH_SHORT).show();
            return;
        }
        try {
            store.save();
        } catch (IOException e) {
            Log.w(TAG, "persist: 保存本地待办失败: " + e.getMessage());
            Toast.makeText(this, R.string.assistant_todo_save_failed, Toast.LENGTH_SHORT).show();
        }
    }

    private void addTodo() {
        EditText input = findViewById(R.id.et_new_todo);
        if (input == null) {
            return;
        }
        String title = input.getText() == null ? "" : input.getText().toString().trim();
        if (title.isEmpty()) {
            return;
        }
        AssistantTodoItem draft = new AssistantTodoItem();
        draft.title = title;
        draft.lastWriter = localNodeId();
        AssistantTodoItem saved = store.upsertLocal(draft, localNodeId());
        input.setText("");
        persistStore();
        if (syncCoordinator != null) {
            syncCoordinator.publishLocalTodoChange(saved);
        }
        render();
    }

    private void setTodoCompleted(String todoId, boolean completed) {
        AssistantTodoItem item = store.getTodo(todoId);
        if (item == null) {
            return;
        }
        item.completed = completed;
        AssistantTodoItem saved = store.upsertLocal(item, localNodeId());
        persistStore();
        if (syncCoordinator != null) {
            syncCoordinator.publishLocalTodoChange(saved);
        }
        render();
    }

    private void deleteTodo(String todoId) {
        AssistantTodoItem item = store.getTodo(todoId);
        if (item == null) {
            return;
        }
        item.deleted = true;
        AssistantTodoItem saved = store.upsertLocal(item, localNodeId());
        persistStore();
        if (syncCoordinator != null) {
            syncCoordinator.publishLocalTodoChange(saved);
        }
        render();
    }

    private void editTodo(final AssistantUiPresenter.TodoRow row) {
        final EditText input = new EditText(this);
        input.setText(row.title);
        new AlertDialog.Builder(this)
                .setTitle(R.string.assistant_todo_edit_title)
                .setView(input)
                .setPositiveButton(R.string.assistant_dialog_save, (dialog, which) -> {
                    AssistantTodoItem item = store.getTodo(row.todoId);
                    if (item == null) {
                        return;
                    }
                    String title = input.getText() == null ? "" : input.getText().toString().trim();
                    if (title.isEmpty()) {
                        return;
                    }
                    item.title = title;
                    AssistantTodoItem saved = store.upsertLocal(item, localNodeId());
                    persistStore();
                    if (syncCoordinator != null) {
                        syncCoordinator.publishLocalTodoChange(saved);
                    }
                    render();
                })
                .setNegativeButton(R.string.assistant_dialog_cancel, null)
                .show();
    }

    private void showAlmanacDialog() {
        View dialogView = getLayoutInflater().inflate(R.layout.dialog_almanac_detail, null);
        TextView content = dialogView.findViewById(R.id.tv_almanac_detail_content);
        AssistantUiPresenter.HomeUiState state = presenter.buildHomeUiState();
        StringBuilder sb = new StringBuilder();
        if (state.almanacPaused) {
            sb.append(AssistantUiPresenter.ALMANAC_PAUSED_TEXT);
        } else {
            for (String line : state.almanacDetailLines) {
                sb.append(line).append('\n');
            }
        }
        if (content != null) {
            content.setText(sb.toString());
        }
        final AlertDialog dialog = new AlertDialog.Builder(this).setView(dialogView).create();
        Button close = dialogView.findViewById(R.id.btn_almanac_detail_close);
        if (close != null) {
            close.setOnClickListener(v -> dialog.dismiss());
        }
        dialog.show();
    }

    /** 全量渲染（创建/恢复/待办变更时经签名差分刷新各区域）。 */
    private void render() {
        renderClock();
        renderFeedCards();
        renderAlmanac(true);
        renderTodos();
        renderSyncStatus();
        renderedOnce = true;
    }

    private void renderClock() {
        AssistantUiPresenter.ClockState clockState = presenter.buildClockState();
        setText(R.id.tv_home_time, clockState.timeText);
        if (!clockState.calibrated) {
            // 解锁态未校准：仅由黄历摘要卡展示唯一一条统一主提示，日期/时钟来源隐藏置空。
            setText(R.id.tv_home_date, "");
            setVisibility(R.id.tv_home_date, View.GONE);
            setText(R.id.tv_home_clock_source, "");
            setVisibility(R.id.tv_home_clock_source, View.GONE);
        } else {
            setText(R.id.tv_home_date, clockState.dateText);
            setVisibility(R.id.tv_home_date, View.VISIBLE);
            setText(R.id.tv_home_clock_source, clockSourceText(clockState.clockSourceKind));
            setVisibility(R.id.tv_home_clock_source, View.VISIBLE);
        }
    }

    private void renderFeedCards() {
        AssistantUiPresenter.HomeCardProjection projection = presenter.buildHomeCardProjection();
        String brief = joinLines(projection.briefLines);
        setText(R.id.tv_home_feed_brief, brief.isEmpty()
                ? getString(R.string.assistant_feed_brief_empty) : brief);
        StringBuilder extensions = new StringBuilder();
        for (FeedCardViewModel.ViewCard c : projection.extensionCards) {
            if (extensions.length() > 0) {
                extensions.append('\n');
            }
            extensions.append(AssistantUiPresenter.formatCardLine(c));
        }
        setText(R.id.tv_home_extension_cards, extensions.length() == 0
                ? getString(R.string.assistant_extension_empty) : extensions.toString());
    }

    /**
     * 黄历摘要按渲染 key 缓存（A-12b）：同一分钟内 ticker 重复调用直接返回；跨分钟/跨日或
     * 校准状态变化时才重算。
     */
    private void renderAlmanac(boolean force) {
        String key = presenter.currentAlmanacRenderKey();
        if (!force && key.equals(lastAlmanacKey)) {
            return;
        }
        lastAlmanacKey = key;
        setText(R.id.tv_home_almanac_summary, presenter.buildHomeAlmanacSummary());
    }

    /**
     * 待办区按行签名差分渲染（A-12b）：签名相同则不动子视图（每秒 ticker/恢复/刷新均走此路径）；
     * 仅在签名变化时 removeAllViews 并重建，避免整表闪烁与重复重建。数据直接取自本地存储的
     * 轻量投影（{@link AssistantUiPresenter#todoRowsFromItems}），不构建卡片堆、不重算黄历。
     */
    private void renderTodos() {
        List<AssistantUiPresenter.TodoRow> rows =
                AssistantUiPresenter.todoRowsFromItems(store.listTodos(false));
        String signature = AssistantUiPresenter.todoSignature(rows);
        if (signature.equals(lastTodoSignature)) {
            return;
        }
        LinearLayout container = findViewById(R.id.ll_todo_list);
        if (container == null) {
            return;
        }
        lastTodoSignature = signature;
        container.removeAllViews();
        if (rows == null || rows.isEmpty()) {
            TextView empty = new TextView(this);
            empty.setText(R.string.assistant_todo_empty);
            empty.setTextColor(ContextCompat.getColor(this, R.color.vf_color_text_secondary));
            empty.setTextSize(TypedValue.COMPLEX_UNIT_PX,
                    getResources().getDimension(R.dimen.assistant_text_body_sm));
            container.addView(empty);
            return;
        }
        for (final AssistantUiPresenter.TodoRow row : rows) {
            container.addView(buildTodoRowView(row));
        }
    }

    private View buildTodoRowView(final AssistantUiPresenter.TodoRow row) {
        int gap = getResources().getDimensionPixelSize(R.dimen.assistant_gap_sm);
        int gapXs = getResources().getDimensionPixelSize(R.dimen.assistant_gap_xs);
        LinearLayout line = new LinearLayout(this);
        line.setOrientation(LinearLayout.HORIZONTAL);
        line.setGravity(Gravity.CENTER_VERTICAL);
        line.setPadding(0, gapXs, 0, gapXs);

        CheckBox check = new CheckBox(this);
        check.setChecked(row.completed);
        check.setContentDescription(getString(R.string.assistant_todo_check_a11y, row.title));
        check.setOnCheckedChangeListener((buttonView, isChecked) -> setTodoCompleted(row.todoId, isChecked));
        line.addView(check);

        TextView title = new TextView(this);
        title.setText(row.title);
        title.setTextColor(ContextCompat.getColor(this, R.color.vf_color_text_primary));
        title.setTextSize(TypedValue.COMPLEX_UNIT_PX,
                getResources().getDimension(R.dimen.assistant_text_body_sm));
        title.setPadding(gapXs, 0, gapXs, 0);
        line.addView(title, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        if (row.conflictCopy && !row.badgeText.isEmpty()) {
            int hPad = getResources().getDimensionPixelSize(R.dimen.assistant_badge_padding_h);
            int vPad = getResources().getDimensionPixelSize(R.dimen.assistant_badge_padding_v);
            TextView badge = new TextView(this);
            badge.setText(row.badgeText);
            badge.setTextColor(ContextCompat.getColor(this, R.color.vf_color_badge_conflict_text));
            badge.setBackgroundColor(ContextCompat.getColor(this, R.color.vf_color_badge_conflict_bg));
            badge.setPadding(hPad, vPad, hPad, vPad);
            badge.setTextSize(TypedValue.COMPLEX_UNIT_PX,
                    getResources().getDimension(R.dimen.assistant_text_badge));
            line.addView(badge);
        }

        Button edit = newRowButton(R.style.Widget_VfAssistant_Button_Secondary,
                R.string.assistant_todo_edit);
        edit.setContentDescription(getString(R.string.assistant_todo_edit_a11y, row.title));
        edit.setOnClickListener(v -> editTodo(row));
        line.addView(edit);

        Button delete = newRowButton(R.style.Widget_VfAssistant_Button_Danger,
                R.string.assistant_todo_delete);
        delete.setContentDescription(getString(R.string.assistant_todo_delete_a11y, row.title));
        delete.setOnClickListener(v -> deleteTodo(row.todoId));
        line.addView(delete);
        return line;
    }

    private Button newRowButton(int styleRes, int textRes) {
        Button button = new Button(this, null, 0, styleRes);
        button.setText(textRes);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT,
                getResources().getDimensionPixelSize(R.dimen.assistant_button_height));
        lp.setMarginStart(getResources().getDimensionPixelSize(R.dimen.assistant_gap_sm));
        button.setLayoutParams(lp);
        return button;
    }

    private static String joinLines(List<String> lines) {
        StringBuilder sb = new StringBuilder();
        if (lines != null) {
            for (String line : lines) {
                if (sb.length() > 0) {
                    sb.append('\n');
                }
                sb.append(line);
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

    /**
     * 锁定态且 Home 因控制器拉起锁屏页被任务前台化短暂恢复时：立即隐藏全部私人内容，并延迟
     * finish。不能同步 finish：真机 API 25 实测同步结束唯一 Activity 会把任务整体关闭并取消
     * 尚未启动的 AssistantLockActivity，导致 4 分 45 秒/5 分钟自动回锁无法显示锁屏页。
     */
    private void concealAndFinishLocked() {
        View content = findViewById(android.R.id.content);
        if (content != null) {
            content.setVisibility(View.GONE);
        }
        resumed = false;
        lockedFinishRetries = 0;
        handler.removeCallbacks(ticker);
        handler.removeCallbacks(lockedFinishTask);
        handler.postDelayed(lockedFinishTask, LOCKED_FINISH_DELAY_MS);
    }

    @Override
    protected void onStart() {
        super.onStart();
        if (controller != null && controller.getState() == DeviceLockState.LOCKED) {
            concealAndFinishLocked();
            return;
        }
        startControllerAndBindListener();
        startNodeSync();
    }

    @Override
    protected void onResume() {
        super.onResume();
        inForeground = true;
        if (presenter == null || controller == null
                || controller.getState() == DeviceLockState.LOCKED) {
            if (controller != null && controller.getState() == DeviceLockState.LOCKED) {
                concealAndFinishLocked();
            } else {
                finish();
            }
            return;
        }
        if (faceBridge != null) {
            // 后台在座复核经静态活动桥路由识别结果；Home 在锁屏页之上恢复时重新登记。
            AssistantFaceRecognitionBridge.setActiveBridge(faceBridge);
        }
        resumed = true;
        handler.removeCallbacks(ticker);
        startControllerAndBindListener();
        if (controller.getState() == DeviceLockState.LOCKED) {
            concealAndFinishLocked();
            return;
        }
        startNodeSync();
        // onCreate 已做过一次全量渲染时，同实例 onResume 只做轻量刷新（时钟/黄历 key/待办签名
        // 差分/同步徽标）并重新排程 ticker，避免创建后紧接 onResume 连续两次全量渲染。
        if (!renderedOnce) {
            render();
        } else {
            // onTickRender 已包含 renderSyncStatus()，避免重复刷新同步徽标。
            onTickRender();
            // R1（W3-4）：同实例恢复时补刷卡片区（brief/扩展卡片/天气新鲜度），不重建待办、
            // 不重算黄历（ticker 每秒路径仍不刷卡片区）。
            renderFeedCards();
        }
        if (resumed) {
            handler.postDelayed(ticker, 1000L);
        }
    }

    @Override
    protected void onPause() {
        // 只停本 Activity 的界面刷新；进程级锁控制器定时器不得随 Home 暂停/销毁而取消。
        inForeground = false;
        resumed = false;
        handler.removeCallbacks(ticker);
        // W4-3：Home 退到后台时停止节点同步（按生命周期启停），onResume/onStart 再启动。
        stopNodeSync();
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        AssistantLockAccessibilityService.setForegroundListener(null);
        inForeground = false;
        handler.removeCallbacks(ticker);
        handler.removeCallbacks(lockedFinishTask);
        stopNodeSync();
        if (syncCoordinator != null) {
            syncCoordinator.setFeedCardListener(null);
            syncCoordinator = null;
        }
        if (faceBridge != null) {
            // W4-2：销毁时取消进行中复核窗口并仅解绑仍属于本实例的桥（不误清锁屏页/新实例）。
            faceBridge.cancel();
            AssistantFaceRecognitionBridge.clearActiveBridge(faceBridge);
            if (controller != null) {
                controller.clearFaceRecognitionBridge(faceBridge);
            }
            faceBridge = null;
        }
        super.onDestroy();
    }
}
