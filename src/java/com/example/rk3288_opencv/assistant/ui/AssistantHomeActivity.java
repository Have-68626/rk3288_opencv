package com.example.rk3288_opencv.assistant.ui;

import android.content.Intent;
import android.content.SharedPreferences;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.View;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import androidx.appcompat.app.AlertDialog;
import androidx.appcompat.app.AppCompatActivity;

import com.example.rk3288_opencv.CameraForegroundService;
import com.example.rk3288_opencv.MainActivity;
import com.example.rk3288_opencv.R;
import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.AssistantTodoItem;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;
import com.example.rk3288_opencv.assistant.feed.FeedCardViewModel;
import com.example.rk3288_opencv.assistant.feed.TraditionalAlmanacSnapshot;
import com.example.rk3288_opencv.assistant.lock.AssistantLockAccessibilityService;
import com.example.rk3288_opencv.assistant.lock.AssistantLockController;
import com.example.rk3288_opencv.assistant.lock.DeviceLockState;
import com.example.rk3288_opencv.assistant.lock.DeviceLockStateMachine;
import com.example.rk3288_opencv.assistant.sync.NodeSyncCoordinator;

import java.io.File;
import java.io.IOException;
import java.util.List;

/**
 * 1920×1080 横屏解锁态界面（A4-3）：左栏基础卡片 + 完整黄历展开弹窗，右栏待办增删改勾与
 * [冲突副本] 标签 + 扩展卡片区，底栏一键锁屏/切后台/投屏 spacedesk/同步状态/视觉设置。
 */
public class AssistantHomeActivity extends AppCompatActivity {

    private static final String TAG = "AssistantHomeUI";
    private static final String PREFS_RUNTIME = "assistant_runtime";
    private static final String KEY_ANCHOR_UTC_MS = "anchor_utc_ms";
    private static final String KEY_NODE_ID = "node_id";

    private final Handler handler = new Handler(Looper.getMainLooper());
    private ElapsedRealtimeClock clock;
    private MonotonicClockAnchor anchor;
    private AssistantLocalStore store;
    private FeedCardViewModel feed;
    private AssistantUiPresenter presenter;
    private AssistantLockController controller;
    private NodeSyncCoordinator syncCoordinator;
    private boolean resumed;

    // 仅负责本 Activity 的界面刷新；自动回锁与锁屏拉起统一由进程级控制器完成。
    private final Runnable ticker = new Runnable() {
        @Override
        public void run() {
            if (controller != null && controller.getState() == DeviceLockState.LOCKED) {
                finish();
                return;
            }
            render();
            if (resumed) {
                handler.postDelayed(this, 1000L);
            }
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_assistant_home);
        clock = ElapsedRealtimeClock.system();
        anchor = new MonotonicClockAnchor(clock);
        SharedPreferences runtimePrefs = getSharedPreferences(PREFS_RUNTIME, MODE_PRIVATE);
        long savedAnchor = runtimePrefs.getLong(KEY_ANCHOR_UTC_MS, 0L);
        if (savedAnchor > 0L) {
            anchor.updateFromLaptop(savedAnchor);
        }
        store = new AssistantLocalStore(new File(getFilesDir(), "assistant_store.txt"));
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
        presenter = new AssistantUiPresenter(feed, anchor, controller.getStateMachine());

        wireBottomBar();
        wireTodoInput();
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
            backgroundButton.setOnClickListener(v -> {
                if (controller != null) {
                    controller.onAppMovedToBackground();
                }
                moveTaskToBack(true);
            });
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

    private void openSpacedesk() {
        Intent launch = getPackageManager().getLaunchIntentForPackage("ph.spacedesk.beta");
        if (launch == null) {
            Toast.makeText(this, "未找到 spacedesk 投屏应用", Toast.LENGTH_SHORT).show();
            return;
        }
        try {
            startActivity(launch);
        } catch (RuntimeException e) {
            Log.w(TAG, "openSpacedesk: " + e.getMessage());
            Toast.makeText(this, "打开 spacedesk 失败", Toast.LENGTH_SHORT).show();
        }
    }

    private void showSyncStatus() {
        String status;
        if (syncCoordinator == null) {
            status = "同步状态：本地离线可用";
        } else {
            status = "同步状态：" + syncCoordinator.getSyncState()
                    + "（最近同步间隔 " + syncCoordinator.getLastSyncElapsedMs() + " ms）";
        }
        Toast.makeText(this, status, Toast.LENGTH_SHORT).show();
    }

    private String localNodeId() {
        String id = getSharedPreferences(PREFS_RUNTIME, MODE_PRIVATE).getString(KEY_NODE_ID, "node_a");
        if ("laptop".equals(id) || "node_a".equals(id) || "node_b".equals(id)) {
            return id;
        }
        return "node_a";
    }

    private void persistStore() {
        try {
            store.save();
        } catch (IOException e) {
            Log.w(TAG, "persist: 保存本地待办失败: " + e.getMessage());
            Toast.makeText(this, "保存待办失败", Toast.LENGTH_SHORT).show();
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
                .setTitle("编辑待办")
                .setView(input)
                .setPositiveButton("保存", (dialog, which) -> {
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
                .setNegativeButton("取消", null)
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

    private void render() {
        AssistantUiPresenter.HomeUiState state = presenter.buildHomeUiState();
        setText(R.id.tv_home_time, state.timeText);
        setText(R.id.tv_home_date, state.dateText);
        setText(R.id.tv_home_clock_source, state.clockSourceText);

        StringBuilder brief = new StringBuilder();
        StringBuilder extensions = new StringBuilder();
        for (FeedCardViewModel.ViewCard c : state.extensionCards) {
            if ("almanac".equals(c.cardType)) {
                continue;
            }
            String line = c.title + ": " + c.summary;
            if (c.freshnessText != null && !c.freshnessText.isEmpty()) {
                line = line + "（" + c.freshnessText + "）";
            }
            if ("weather".equals(c.cardType) || "holiday".equals(c.cardType)) {
                if (brief.length() > 0) brief.append('\n');
                brief.append(line);
            }
            if (extensions.length() > 0) extensions.append('\n');
            extensions.append(line);
        }
        setText(R.id.tv_home_feed_brief, brief.length() == 0 ? "暂无公开卡片信息" : brief.toString());
        setText(R.id.tv_home_extension_cards, extensions.length() == 0 ? "暂无扩展卡片" : extensions.toString());

        TraditionalAlmanacSnapshot snap = presenter.currentAlmanac();
        if (snap == null || snap.calibrationRequired) {
            setText(R.id.tv_home_almanac_summary, AssistantUiPresenter.ALMANAC_PAUSED_TEXT);
        } else {
            setText(R.id.tv_home_almanac_summary,
                    snap.lunarDate + " · " + snap.ganZhiDay + "日\n宜: " + join(snap.recommends)
                            + "\n忌: " + join(snap.avoids) + "\n冲煞: " + snap.chongSha
                            + " · 值星: " + snap.dutyStar + " · 胎神: " + snap.fetalGod);
        }
        renderTodos(state.todos);
    }

    private void renderTodos(List<AssistantUiPresenter.TodoRow> rows) {
        LinearLayout container = findViewById(R.id.ll_todo_list);
        if (container == null) {
            return;
        }
        container.removeAllViews();
        if (rows == null || rows.isEmpty()) {
            TextView empty = new TextView(this);
            empty.setText("暂无待办，可在下方新增");
            empty.setTextColor(0xFF888888);
            container.addView(empty);
            return;
        }
        for (final AssistantUiPresenter.TodoRow row : rows) {
            LinearLayout line = new LinearLayout(this);
            line.setOrientation(LinearLayout.HORIZONTAL);
            line.setPadding(0, 6, 0, 6);

            CheckBox check = new CheckBox(this);
            check.setChecked(row.completed);
            check.setOnCheckedChangeListener((buttonView, isChecked) -> setTodoCompleted(row.todoId, isChecked));
            line.addView(check);

            TextView title = new TextView(this);
            title.setText(row.title);
            title.setTextColor(0xFFFFFFFF);
            title.setTextSize(18);
            title.setOnLongClickListener(v -> {
                editTodo(row);
                return true;
            });
            line.addView(title, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

            if (row.conflictCopy && !row.badgeText.isEmpty()) {
                TextView badge = new TextView(this);
                badge.setText(row.badgeText);
                badge.setTextColor(0xFFFFDDDD);
                badge.setBackgroundColor(0xFF8B0000);
                badge.setPadding(8, 2, 8, 2);
                line.addView(badge);
            }

            Button delete = new Button(this);
            delete.setText("删除");
            delete.setOnClickListener(v -> deleteTodo(row.todoId));
            line.addView(delete);

            container.addView(line);
        }
    }

    private static String join(List<String> items) {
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
    protected void onStart() {
        super.onStart();
        if (controller != null && controller.getState() == DeviceLockState.LOCKED) {
            finish();
            return;
        }
        startControllerAndBindListener();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (presenter == null || controller == null
                || controller.getState() == DeviceLockState.LOCKED) {
            finish();
            return;
        }
        resumed = true;
        handler.removeCallbacks(ticker);
        startControllerAndBindListener();
        if (controller.getState() == DeviceLockState.LOCKED) {
            finish();
            return;
        }
        ticker.run();
    }

    @Override
    protected void onPause() {
        // 只停本 Activity 的界面刷新；进程级锁控制器定时器不得随 Home 暂停/销毁而取消。
        resumed = false;
        handler.removeCallbacks(ticker);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        AssistantLockAccessibilityService.setForegroundListener(null);
        handler.removeCallbacks(ticker);
        super.onDestroy();
    }
}
