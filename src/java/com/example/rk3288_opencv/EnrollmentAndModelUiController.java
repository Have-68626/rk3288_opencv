package com.example.rk3288_opencv;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.ProgressDialog;
import android.content.ContentResolver;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.view.LayoutInflater;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.TextView;
import android.widget.Toast;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

/**
 * 任务18 / #1「模型管理与人员注册」UI 控制器（Task 2.1a）。
 *
 * <p>本类承接原 {@code MainActivity} 中的 3799–5208 行整块逻辑，使 Activity 只保留生命周期与
 * 视图接线。设计要点（自原实现原样保留）：
 * <ul>
 *   <li>所有模型/仓库 IO（导入、状态、模板读写、图库替换）一律经 {@link HostBridge#submitModelIo}
 *       在后台线程执行，UI 线程只做展示，绝不在 UI 线程做重 IO；</li>
 *   <li>注册模板与向量绝不写日志；展示名映射经 {@code PersonDisplayNameStore} 加密落盘
 *       （旧明文键仅按用户确认清除）；</li>
 *   <li>图库替换失败时绝不覆盖运行中图库（{@link #refreshGalleryFromRepository()} 的失败语义）。</li>
 * </ul>
 *
 * <p><b>边界（Task 2.1a 硬约束）</b>：本类不直接持有 Activity 的私有 View 字段——所有视图通过
 * {@link HostBridge#findViewById(int)} 取得并自持；与 Activity 的一切交互都经 {@link HostBridge}。
 * 控制器方法体保持与原实现同构，便于 {@code RecoveryDialogBoundaryTest} 继续抽取编译断言
 * （它依赖的 {@code activity()}/{@code runOnUiThread}/{@code isFinishing}/{@code isDestroyed}/
 * {@code getString}/{@code submitIo} 等接缝在 Harness 中同名提供）。
 */
final class EnrollmentAndModelUiController {

    /** Activity 侧接缝：控制器需要的全部宿主能力（禁止控制器反向引用 Activity 私有成员）。 */
    interface HostBridge {
        Activity activity();

        void runOnUiThread(Runnable action);

        boolean isHostFinishing();

        boolean isHostDestroyed();

        String getString(int resId);

        <T extends View> T findViewById(int id);
        LayoutInflater layoutInflater();

        ContentResolver contentResolver();

        void startActivityForResult(Intent intent, int requestCode);

        SharedPreferences prefs();

        File filesDir();

        FaceModelManager modelManager();

        /** 把任务提交到模型/仓库 IO 线程池（原每任务一个 {@code new Thread} 已收敛）。 */
        void submitModelIo(String name, Runnable task);

        // ---- 与 Activity 其余区段共享的状态 ----
        String templateSpaceId();

        void setTemplateSpaceId(String space);

        /** 原 {@code singleImageGeneration++}：使单图识别/监控启动的迟到结果作废。 */
        void invalidateSingleImageWork();

        /** 原 {@code refreshRuntimeStatusIfDue(true) + updateDiagnosticsText()} 的组合刷新。 */
        void onModelDataChanged();

        String legacyDisplayNamePrefix();

        String nameMigratedPrefKey();
    }

    static final int REQUEST_CODE_IMPORT_MODEL = 2003;
    /** 注册模板的模型版本 / schema 版本（仓库元数据字段，落盘一致性由仓库保证）。 */
    private static final int ENROLL_MODEL_VERSION = 1;
    private static final int ENROLL_TEMPLATE_SCHEMA_VERSION = 1;
    /** 注册进度轮询间隔：250ms，仅刷新 UI，不在 UI 线程做重 IO。 */
    private static final long ENROLLMENT_POLL_INTERVAL_MS = 250L;

    private final HostBridge host;
    private final Handler handler = new Handler(Looper.getMainLooper());

    // ---- 模型管理状态（原 MainActivity 字段迁入）----
    private Button btnRegisterFace;
    private Button btnImportModel;
    private Button btnSwitchModel;
    private Button btnManagePersons;
    private TextView tvModelManagement;
    private Button btnResolveSwap;
    /** 当前需要人工了结的 profileId（UI 线程写、UI 线程读，无需 volatile）。 */
    @Nullable
    private String ambiguousSwapProfileId;

    private volatile AndroidEnrollmentRepository enrollmentRepository;
    private volatile PersonDisplayNameStore displayNameStore;
    private volatile boolean templateSpaceNeedsEnrollment;
    private volatile boolean galleryRoutingReady;
    private final AtomicBoolean modelChangeInProgress = new AtomicBoolean();
    /** 模型状态刷新的在途标志：合并并发刷新请求（任一时刻至多 1 个刷新线程）。 */
    private final AtomicBoolean modelStatusRefreshInFlight = new AtomicBoolean(false);
    /** 模型状态刷新的单调序号：只允许**最新**一次刷新的结果写入状态区。 */
    private final AtomicLong modelStatusRefreshSeq = new AtomicLong();

    // ---- 注册采集状态（原 MainActivity 字段迁入）----
    private volatile String pendingEnrollmentDisplayName;
    private volatile EnrollmentSession enrollmentSession;
    /** 复用的 direct ByteBuffer（512×4 字节 LE float32），由 native 逐帧写入。 */
    private ByteBuffer enrollmentCaptureBuffer;
    private AlertDialog enrollmentDialog;
    private EditText regPersonIdInput;
    private EditText regDisplayNameInput;
    private TextView regStatusText;
    private Button regStartButton;
    private Button regCancelButton;
    private Runnable enrollmentPoller;
    private volatile boolean enrollmentInProgress = false;
    /** 注册准备/轮询代次：对话框关闭或取消时递增，使未完成的准备回调整体作废。 */
    private int enrollmentGeneration = 0;
    private volatile String lastEnrollmentRejectReason = "";
    /**
     * N1 可见性：本次采集期间的注册表损坏提示（空串 = 无）。判重门在注册表存在被跳过的损坏行时
     * 对每一帧返回 REPO_UNAVAILABLE ⇒ 采集恒停在 0/8；此处把原因与处置办法写进进度区。
     */
    private volatile String enrollmentRegistryWarning = "";
    private AndroidEnrollmentRepository enrollmentSessionRepository;
    private PersonDisplayNameStore enrollmentSessionNameStore;

    EnrollmentAndModelUiController(HostBridge host) {
        this.host = host;
    }

    // ==================== 宿主接缝 ====================

    private Activity activity() {
        return host.activity();
    }

    private void runOnUiThread(Runnable action) {
        host.runOnUiThread(action);
    }

    private boolean isFinishing() {
        return host.isHostFinishing();
    }

    private boolean isDestroyed() {
        return host.isHostDestroyed();
    }

    private String getString(int resId) {
        return host.getString(resId);
    }

    private void submitIo(String name, Runnable task) {
        host.submitModelIo(name, task);
    }

    /** 当前设备首选 ABI（manifest 校验与 native 自检使用）。 */
    @NonNull
    private String currentAbi() {
        String[] abis = Build.SUPPORTED_ABIS;
        if (abis != null && abis.length > 0 && abis[0] != null && !abis[0].isEmpty()) {
            return abis[0];
        }
        return Build.CPU_ABI == null ? "" : Build.CPU_ABI;
    }

    // ==================== 任务18 / #1：模型管理与人员注册 ====================
    //
    // 设计要点：
    // - 所有模型/仓库 IO（导入、状态、模板读写、图库替换）一律在后台线程执行，UI 线程只做展示，
    //   与 FaceModelManager.status() 的 2s 节流策略一致，绝不在 UI 线程做重 IO。
    // - 注册模板与向量绝不写日志；展示名映射加密存于 files/face_names/（不含任何模板内容）。
    // - 图库替换失败时绝不覆盖运行中图库（refreshGalleryFromRepository 的失败语义）。

    /** 模型管理器由 Activity 持有（double-checked locking 单例，见 MainActivity#modelManager）。 */
    @NonNull
    private FaceModelManager modelManager() {
        return host.modelManager();
    }

    /** 与 modelManager() 同一策略：volatile + 双检锁，避免并发首次调用各建实例。 */
    @NonNull
    private AndroidEnrollmentRepository enrollmentRepository() {
        AndroidEnrollmentRepository repo = enrollmentRepository;
        if (repo == null) {
            synchronized (this) {
                repo = enrollmentRepository;
                if (repo == null) {
                    repo = AndroidEnrollmentRepository.forTemplateSpace(
                            activity().getApplicationContext(), host.templateSpaceId());
                    enrollmentRepository = repo;
                }
            }
        }
        return repo;
    }

    /** 只在后台完成模型恢复/提交后调用；缓存与显示名清理均限定在同一空间。 */
    private void routeGalleryForActiveProfile() {
        String space = modelManager().activeTemplateSpaceId(currentAbi());
        synchronized (this) {
            if (!space.equals(host.templateSpaceId())) {
                host.setTemplateSpaceId(space);
                enrollmentRepository = null;
                displayNameStore = null;
            }
            galleryRoutingReady = true;
        }
    }

    /** 绑定 settings 面板中的模型/人员管理控件（直接 findViewById，不改动 MainScreenBinder 契约）。 */
    void bindModelManagementUi() {
        btnImportModel = host.findViewById(R.id.btn_import_model);
        btnSwitchModel = host.findViewById(R.id.btn_switch_model);
        btnManagePersons = host.findViewById(R.id.btn_manage_persons);
        tvModelManagement = host.findViewById(R.id.tv_model_management);
        btnRegisterFace = host.findViewById(R.id.btn_register_face);
        btnResolveSwap = host.findViewById(R.id.btn_resolve_swap);

        if (btnImportModel != null) btnImportModel.setOnClickListener(v -> confirmLicenseThenPickModelZip());
        if (btnSwitchModel != null) btnSwitchModel.setOnClickListener(v -> showSwitchModelDialog());
        if (btnManagePersons != null) btnManagePersons.setOnClickListener(v -> showPersonManagementDialog());
        if (btnRegisterFace != null) btnRegisterFace.setOnClickListener(v -> showFaceRegisterDialog());
        if (btnResolveSwap != null) btnResolveSwap.setOnClickListener(v -> {
            final String id = ambiguousSwapProfileId;
            if (id != null) showResolveSwapDialog(id);
        });

        refreshModelManagementStatus();
    }

    /**
     * 后台读取模型状态并刷新状态文本（事件驱动，不在 UI 线程做文件 IO）。
     *
     * <p>#2（第三波审查）：与周期/事件快照刷新 {@link MainActivity#requestModelStatusSnapshotRefresh()}
     * 共用同一 {@code modelStatusRefreshInFlight} 门（二者都经本控制器提交，门在本类内唯一）。
     * 拿到门者执行 status()——其副作用亦刷新 volatile 快照；未拿到门者直接跳过（本次操作结果已由
     * {@link #showModelStatusToUser} 写入状态区，模型文本随下次事件/周期刷新收敛）。
     */
    void refreshModelManagementStatus() {
        final TextView target = tvModelManagement;
        if (target == null) return;
        if (!modelStatusRefreshInFlight.compareAndSet(false, true)) {
            return;  // 已有刷新在途：不再并发 status()，避免线程堆叠
        }
        // 在门内取号：序号严格随刷新顺序递增（门保证同一时刻只有一个刷新线程）。
        final long refreshSeq = modelStatusRefreshSeq.incrementAndGet();
        try {
            submitIo("FaceModelStatus", () -> {
                String text;
                String ambiguous = null;
                try {
                    FaceRuntimeStatus s = modelManager().status();
                    ambiguous = s.ambiguousSwapProfileId;
                    text = "模型: " + s.sourceLabel()
                            + (s.isUserImported() ? (" profile=" + s.profileId) : "")
                            + " 已导入=" + s.importedProfileCount
                            + (s.isRuntimeEffective() ? " 已生效" : " 未生效")
                            + ((s.message == null || s.message.isEmpty()) ? "" : ("\n" + s.message));
                } catch (Throwable t) {
                    text = "模型状态不可用";
                } finally {
                    modelStatusRefreshInFlight.set(false);
                }
                // lambda 捕获要求 effectively final：先求值到 text，再转 final 供 UI 线程使用
                final String summary = text + (templateSpaceNeedsEnrollment
                        ? "\n当前模型空间尚无人员模板，请重新注册；旧库保留。" : "");
                final String ambiguousId = ambiguous;
                runOnUiThread(() -> {
                    // #2：Activity 已销毁时丢弃陈旧 UI 回调，避免窗口 token 失效。
                    if (isFinishing() || isDestroyed()) return;
                    // 第五轮审查 P2：门在上方 finally 中先于本投递释放，此后可能有更新的一次刷新
                    // 完成并抢先投递；序号比对丢弃迟到的旧结果，避免过期状态覆盖新状态。
                    if (refreshSeq != modelStatusRefreshSeq.get()) return;
                    if (tvModelManagement == target) {
                        target.setText(summary);
                    }
                    // 未决替换入口随状态一起更新：只有状态确实报告「新旧并存」时才可见，且携带
                    // 它报告的 profileId（点击时才不会去动一个猜出来的目标）。
                    ambiguousSwapProfileId = ambiguousId;
                    if (btnResolveSwap != null) {
                        btnResolveSwap.setVisibility(
                                ambiguousId == null ? View.GONE : View.VISIBLE);
                    }
                });
            });
        } catch (Throwable t) {
            // 线程池提交失败（已 shutdown / OOM 等）：复位在途标志，避免刷新永久停摆。
            modelStatusRefreshInFlight.set(false);
        }
    }

    /** 周期/事件驱动的模型状态快照刷新（任务15；实现从 MainActivity 迁入以共用同一在途门）。 */
    void requestStatusSnapshotRefresh() {
        // Med（第三波审查）：合并并发刷新——已有刷新在途时直接跳过，避免导入/切换持锁期线程堆叠。
        if (!modelStatusRefreshInFlight.compareAndSet(false, true)) {
            return;
        }
        try {
            submitIo("FaceModelStatus", () -> {
                try {
                    // 副作用：刷新 FaceModelManager 内部 volatile 快照；返回值此处不需要。
                    modelManager().status();
                } catch (Throwable ignored) {
                    // 快照刷新失败不阻断 UI：保持上一帧快照/占位。
                } finally {
                    modelStatusRefreshInFlight.set(false);
                }
            });
        } catch (Throwable t) {
            // 线程池提交失败（已 shutdown / OOM 等）：复位在途标志，避免刷新永久停摆。
            modelStatusRefreshInFlight.set(false);
        }
    }

    /** 向用户展示模型操作结果（失败时 Toast；文本写入模型状态区）。 */
    void showModelStatusToUser(@NonNull String message, boolean error) {
        if (tvModelManagement != null) {
            // 第五轮审查（A2' Low）：操作结果文本也必须**纳入号序**。否则一个更早启动、序号更低的
            // 在途刷新回调会因「序号未变」而被放行，把刚写入的操作结果覆盖回旧文本。取号即令其作废。
            modelStatusRefreshSeq.incrementAndGet();
            tvModelManagement.setText(message);
        }
        if (error) {
            Toast.makeText(activity(), message, Toast.LENGTH_LONG).show();
        }
    }

    /**
     * 未决目录替换的人工了结对话框（2026-09-17 外部审查修复）。
     *
     * <p>约束 1：新旧两份模型目录并存且无提交证据时，**保留现场并报错、不猜测、不删除任一副本**。
     * 决定权交回用户——这也是 {@code resolveAmbiguousSwap} 唯一的调用入口。
     */
    private void showResolveSwapDialog(@NonNull String profileId) {
        new AlertDialog.Builder(activity())
                .setTitle(R.string.ui_model_resolve_swap_title)
                .setMessage(getString(R.string.ui_model_resolve_swap_message)
                        + "\n\nprofile=" + profileId)
                .setPositiveButton(R.string.ui_model_resolve_swap_keep_new,
                        (d, w) -> resolveSwap(profileId, true))
                .setNegativeButton(R.string.ui_model_resolve_swap_keep_old,
                        (d, w) -> resolveSwap(profileId, false))
                .setNeutralButton(android.R.string.cancel, null)
                .show();
    }

    /** 后台线程执行了结（含递归删除目录 + fsync），不阻塞 UI；结果如实回显并刷新状态。 */
    private void resolveSwap(@NonNull String profileId, boolean keepNew) {
        submitIo("FaceModelResolveSwap", () -> {
            FaceModelManager.Result r;
            try {
                r = modelManager().resolveAmbiguousSwap(profileId, keepNew);
            } catch (Throwable t) {
                r = null;
            }
            final FaceModelManager.Result res = r;
            final boolean ok = res != null && res.isOk();
            final String detail = (res == null || res.message == null) ? "" : res.message;
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                if (ok) {
                    showModelStatusToUser(getString(R.string.ui_model_resolve_swap) + "：" + profileId, false);
                } else {
                    showModelStatusToUser(getString(R.string.ui_model_resolve_swap_failed) + "：" + detail, true);
                }
                refreshModelManagementStatus();
                host.onModelDataChanged();
            });
        });
    }

    /**
     * #1（第二波审查 P1）+ 任务18 冷启动恢复：恢复模型激活态与已注册图库。
     *
     * <p>顺序：先 {@code recoverForStartup()} 完成目录事务恢复，**再**取回恢复后的
     * {@code active_profile}（恢复未完成则停止自动激活并如实报错）；随后
     * {@code activate(target, currentAbi, true)} 绑定实时管线，并路由/解密图库。
     * 全程后台线程执行、失败不阻塞启动；结果只更新状态区文本，reason 如实展示。
     */
    void restoreActiveProfileOnStartup() {
        final String abi = currentAbi();
        submitIo("FaceModelRestore", () -> {
            boolean restoredGallery = true;

            // 约束 2-1（外部审查 P1 #2）：**先完成目录事务恢复，再重新读取激活指针**。
            // 原实现先 activeProfileId() 拿目标、再 activate()，而恢复发生在 activate() 内部——
            // 若恢复把指针改回旧配置，手里那个「恢复前的值」会被重新激活并写回，抵消掉恢复。
            final FaceModelManager.StartupRecovery sr;
            try {
                sr = modelManager().recoverForStartup();
            } catch (Throwable t) {
                runOnUiThread(() -> {
                    showModelStatusToUser("模型启动恢复失败：状态读取异常", true);
                });
                return;
            }
            if (sr.blockedReason != null) {
                // 恢复未完成 → **停止**自动激活并如实报错，绝不猜测哪个配置该生效。
                runOnUiThread(() -> {
                    showModelStatusToUser(buildRestoreNote(
                            "模型启动恢复未完成：" + sr.blockedReason, false), true);
                    refreshModelManagementStatus();
                    host.onModelDataChanged();
                });
                return;
            }
            final String active = sr.activeProfileId;
            if (active == null) {
                // 未导入：保持未导入态，交由「导入模型」入口引导。
                runOnUiThread(() -> {
                    refreshModelManagementStatus();
                });
                return;
            }
            FaceModelManager.Result result = null;
            try {
                result = modelManager().activate(active, abi, true);
                if (result.isOk()) {
                    routeGalleryForActiveProfile();
                    restoredGallery = refreshGalleryFromRepository();
                }
            } catch (Throwable ignored) {
                // 恢复失败不阻塞启动：下面按失败展示 reason。
            }
            final FaceModelManager.Result r = result;
            final boolean galleryOk = restoredGallery;
            runOnUiThread(() -> {
                if (r == null) {
                    showModelStatusToUser(buildRestoreNote("模型启动恢复失败：管理器不可用", galleryOk), true);
                } else if (r.isOk()) {
                    // 成功不打扰用户，仅刷新状态区。
                    refreshModelManagementStatus();
                    if (!galleryOk) {
                        showModelStatusToUser("已注册图库恢复失败（重启后可能无法识别已注册人员）", true);
                    }
                } else {
                    showModelStatusToUser(buildRestoreNote(
                            "模型启动恢复未生效（" + r.status + "）："
                                    + (r.message == null ? "" : r.message), galleryOk), true);
                }
                host.onModelDataChanged();
            });
        });
    }

    /** 启动恢复提示：合并模型恢复失败原因与图库恢复失败原因（均为非敏感状态文本）。 */
    @NonNull
    private static String buildRestoreNote(@NonNull String modelNote, boolean galleryOk) {
        if (galleryOk) return modelNote;
        return modelNote + "\n已注册图库恢复失败（重启后可能无法识别已注册人员）";
    }

    /** 模型许可确认 -> SAF 选择 ZIP 包（P1-6：APK 不内置权重，用户显式导入）。 */
    private void confirmLicenseThenPickModelZip() {
        new AlertDialog.Builder(activity())
                .setTitle("模型许可确认")
                .setMessage("导入前请确认：你已阅读并同意所选模型包的许可条款。"
                        + "模型权重不随 APK 分发，导入后仅保存在本机。")
                .setPositiveButton("我已知晓并继续", (d, w) -> pickModelZip())
                .setNegativeButton("取消", null)
                .show();
    }

    /** SAF 选择模型 ZIP：ACTION_OPEN_DOCUMENT（不申请存储权限）。 */
    private void pickModelZip() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        // 部分 SAF provider 不按 zip MIME 上报，故放开类型并靠内容（manifest.json）校验。
        intent.setType("*/*");
        intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[]{"application/zip", "application/octet-stream"});
        try {
            host.startActivityForResult(intent, REQUEST_CODE_IMPORT_MODEL);
        } catch (Throwable t) {
            Toast.makeText(activity(), "无法打开文件选择器", Toast.LENGTH_SHORT).show();
        }
    }

    /** 后台导入 ZIP（FaceModelManager.importZip 内部完成安全校验、原子启用与实时管线激活）。 */
    void importModelZip(@NonNull final Uri uri) {
        if (!modelChangeInProgress.compareAndSet(false, true)) return;
        invalidateModelDependentWork();
        final ProgressDialog dialog = new ProgressDialog(activity());
        dialog.setMessage("正在导入模型…");
        dialog.setCancelable(false);
        try {
            dialog.show();
        } catch (Throwable ignored) {
        }
        final String abi = currentAbi();
        submitIo("FaceModelImport", () -> {
            FaceModelManager.Result result = null;
            try (InputStream in = host.contentResolver().openInputStream(uri)) {
                if (in == null) {
                    throw new IOException("无法打开所选文件");
                }
                result = modelManager().importZip(in, abi, true);
                if (result.isOk()) {
                    routeGalleryForActiveProfile();
                    refreshGalleryFromRepository();
                }
            } catch (Throwable ignored) {
                // 统一按失败展示，不泄露底层路径/内容。
            } finally {
                modelChangeInProgress.set(false);
            }
            final FaceModelManager.Result r = result;
            runOnUiThread(() -> {
                try { dialog.dismiss(); } catch (Throwable ignored) {}
                // #2：Activity 已销毁时不再更新状态区/弹 Toast（进度框仍需先关闭）。
                if (isFinishing() || isDestroyed()) return;
                if (r == null) {
                    showModelStatusToUser("模型导入失败：文件读取异常", true);
                } else if (r.isOk()) {
                    showModelStatusToUser("模型导入并已激活", false);
                    Toast.makeText(activity(), "模型导入成功", Toast.LENGTH_LONG).show();
                } else {
                    showModelStatusToUser("模型导入失败（" + r.status + "）："
                            + (r.message == null ? "" : r.message), true);
                }
                refreshModelManagementStatus();
                host.onModelDataChanged();
            });
        });
    }

    /** 列出已导入 profile，供用户切换（切换即重新校验并激活实时管线）。 */
    private void showSwitchModelDialog() {
        submitIo("FaceModelList", () -> {
            final List<String> profiles;
            final String active;
            try {
                profiles = modelManager().listProfiles();
                active = modelManager().activeProfileId();
            } catch (Throwable t) {
                runOnUiThread(() -> Toast.makeText(activity(), "读取模型列表失败", Toast.LENGTH_SHORT).show());
                return;
            }
            runOnUiThread(() -> {
                // #2：Activity 已销毁时不再弹窗，避免窗口 token 失效（BadTokenException）。
                if (isFinishing() || isDestroyed()) return;
                if (profiles.isEmpty()) {
                    Toast.makeText(activity(), "暂无已导入模型，请先导入 ZIP", Toast.LENGTH_LONG).show();
                    return;
                }
                String[] items = new String[profiles.size()];
                for (int i = 0; i < profiles.size(); i++) {
                    String id = profiles.get(i);
                    items[i] = id + (id.equals(active) ? "（当前）" : "");
                }
                new AlertDialog.Builder(activity())
                        .setTitle("切换模型")
                        .setItems(items, (d, which) -> activateProfile(profiles.get(which)))
                        .setNegativeButton("取消", null)
                        .show();
            });
        });
    }

    /** 后台切换 profile；失败保留原配置并在状态区显示 reason。 */
    private void activateProfile(@NonNull final String profileId) {
        if (!modelChangeInProgress.compareAndSet(false, true)) return;
        invalidateModelDependentWork();
        final String abi = currentAbi();
        submitIo("FaceModelSwitch", () -> {
            FaceModelManager.Result result = null;
            try {
                result = modelManager().activate(profileId, abi, true);
                if (result.isOk()) {
                    routeGalleryForActiveProfile();
                    refreshGalleryFromRepository();
                }
            } catch (Throwable ignored) {
            } finally {
                modelChangeInProgress.set(false);
            }
            final FaceModelManager.Result r = result;
            runOnUiThread(() -> {
                if (r == null) {
                    showModelStatusToUser("切换模型失败：管理器不可用", true);
                } else if (r.isOk()) {
                    showModelStatusToUser("已切换到模型：" + profileId, false);
                } else {
                    showModelStatusToUser("切换模型未生效（" + r.status + "）："
                            + (r.message == null ? "" : r.message), true);
                }
                refreshModelManagementStatus();
                host.onModelDataChanged();
            });
        });
    }

    private void invalidateModelDependentWork() {
        host.invalidateSingleImageWork();
        enrollmentGeneration++;
        if (enrollmentInProgress) cancelEnrollmentInternal();
    }

    /**
     * 注册入口：弹出注册对话框（personId/displayName 输入 + 采样进度/拒绝原因 + 取消）。
     * 不允许在既有采集进行中重复打开。
     */
    private void showFaceRegisterDialog() {
        if (isFinishing() || isDestroyed()) return;
        if (enrollmentInProgress) {
            Toast.makeText(activity(), "注册采集进行中", Toast.LENGTH_SHORT).show();
            return;
        }
        View content = LayoutInflater.from(activity()).inflate(R.layout.dialog_face_register, null, false);
        regPersonIdInput = content.findViewById(R.id.et_register_person_id);
        regDisplayNameInput = content.findViewById(R.id.et_register_display_name);
        regStatusText = content.findViewById(R.id.tv_register_status);
        regStartButton = content.findViewById(R.id.btn_register_start);
        regCancelButton = content.findViewById(R.id.btn_register_cancel);
        if (regStatusText != null) {
            regStatusText.setText(R.string.ui_register_status_idle);
        }
        if (regStartButton != null) regStartButton.setOnClickListener(v -> startEnrollment());
        if (regCancelButton != null) regCancelButton.setOnClickListener(v -> {
            // 取消会作废尚未完成的准备回调（代次门）。
            enrollmentGeneration++;
            if (enrollmentInProgress) {
                cancelEnrollmentInternal();
            } else {
                updateEnrollmentStatusText("已取消准备");
            }
        });
        enrollmentDialog = new AlertDialog.Builder(activity())
                .setTitle("人脸注册（8 样本）")
                .setView(content)
                .setNegativeButton("关闭", null)
                .setOnDismissListener(d -> {
                    // 关闭对话框即作废未完成的准备/轮询；仅当仍在采集时才清理会话。
                    enrollmentGeneration++;
                    if (enrollmentInProgress) cancelEnrollmentInternal();
                })
                .create();
        enrollmentDialog.show();
    }

    /** 校验输入 -> 后台准备 8 样本会话 -> 250ms 轮询进度。 */
    private void startEnrollment() {
        if (regPersonIdInput == null || regStatusText == null || enrollmentInProgress) return;
        if (!galleryRoutingReady || modelChangeInProgress.get()) {
            regStatusText.setText("模型人员库尚未恢复或正在切换，请稍后重试");
            return;
        }
        final String personId = regPersonIdInput.getText() == null ? "" : regPersonIdInput.getText().toString().trim();
        final String displayName = regDisplayNameInput == null || regDisplayNameInput.getText() == null
                ? "" : regDisplayNameInput.getText().toString().trim();

        // 纯字符串校验（无 IO），在 UI 线程完成。
        if (personId.isEmpty()) {
            regStatusText.setText("校验失败：人员标识不能为空");
            return;
        }
        if (!isValidPersonId(personId)) {
            regStatusText.setText("校验失败：人员标识仅允许字母/数字/._-（含中文等 Unicode），长度 1..64");
            return;
        }

        // 先禁用交互；注册表读取与现有模板快照解密（可能在 Keystore 上）放到后台线程，避免 UI 卡顿。
        regStatusText.setText("校验并准备采集会话…");
        regPersonIdInput.setEnabled(false);
        if (regDisplayNameInput != null) regDisplayNameInput.setEnabled(false);
        if (regStartButton != null) regStartButton.setEnabled(false);

        final AndroidEnrollmentRepository repo = enrollmentRepository();
        final int gen = ++enrollmentGeneration;
        submitIo("FaceEnrollPrepare", () -> {
            String error = null;
            EnrollmentSession prepared = null;
            String warning = "";
            try {
                if (!repo.isEnrollmentEnabled()) {
                    error = repo.unsupportedReason();
                } else {
                    AndroidEnrollmentRepository.Result existing = repo.get(personId);
                    if (existing.isOk()) {
                        error = "该人员已注册，请先删除或更换标识";
                    } else if (existing.status != AndroidEnrollmentRepository.Status.NOT_FOUND) {
                        // 注册表本身不可读时 get() 返回的是**该错误码**（CORRUPTED/IO_ERROR…），
                        // 不是 NOT_FOUND。此前一律按「已注册」报错，那是对用户说的**假话**，
                        // 故按状态码如实区分。
                        error = "本地人员注册表不可读（" + existing.status + "），无法判重："
                                + existing.message;
                    } else {
                        prepared = new EnrollmentSession(personId, EnrollmentSession.fromRepository(repo));
                        if (!prepared.start()) {
                            error = "无法开始采集会话";
                        } else {
                            // N1 可见性：注册表存在被跳过的损坏行时，判重门会对每一帧返回
                            // REPO_UNAVAILABLE ⇒ 本次采集必然停在 0/8。提前把**原因与出路**写进
                            // 进度区，否则用户只能看到一个不含处置办法的「无法校验现有模板」。
                            AndroidEnrollmentRepository.ListResult pre = repo.list();
                            if (!pre.isEnumerationComplete()) {
                                // 兜底半句与 showPersonManagementDialog 的「entries 为空且 skipped>0
                                // ⇒ 走旁置恢复」保持同一结论，避免两处文案互斥。
                                warning = pre.skippedLineCount > 0
                                        ? "⚠ 本地注册表有 " + pre.skippedLineCount + " 行损坏已被跳过，"
                                        + "判重无法覆盖全部在册者，本次采集会被拒绝。"
                                        + "请先用「人员列表 / 删除」删除任一位人员以重写注册表（清除损坏行），再重新注册；"
                                        + "若人员列表中没有任何可删除的条目，请在人员管理里使用「旁置损坏注册表」恢复。"
                                        : "⚠ 本地人员注册表不可读（" + pre.status + "），本次采集会被拒绝。";
                            }
                        }
                    }
                }
            } catch (Throwable t) {
                error = "采集会话准备失败";
            }
            final String err = error;
            final String warn = warning;
            final EnrollmentSession session = prepared;
            runOnUiThread(() -> {
                // 代次门：准备期间对话框被关闭/取消则丢弃结果，不复活已关闭的会话。
                if (gen != enrollmentGeneration) {
                    if (session != null) session.cancel();
                    return;
                }
                if (err != null) {
                    regStatusText.setText("校验失败：" + err);
                    if (regPersonIdInput != null) regPersonIdInput.setEnabled(true);
                    if (regDisplayNameInput != null) regDisplayNameInput.setEnabled(true);
                    if (regStartButton != null) regStartButton.setEnabled(true);
                    return;
                }
                // 任务 B：显示名**仅存内存**，注册成功后才加密落盘。
                // 此前是此处立即写 SharedPreferences（明文），而它早于 startNativeEnrollmentCapture，
                // 导致取消/失败都留下孤儿键；改为延迟落盘后该问题从根上消失。
                pendingEnrollmentDisplayName = displayName;
                lastEnrollmentRejectReason = "";
                enrollmentRegistryWarning = warn;
                enrollmentSession = session;
                enrollmentSessionRepository = repo;
                enrollmentSessionNameStore = displayNameStore();
                enrollmentInProgress = true;
                // #1 打通注册闭环：接通 native 逐帧特征源（开启失败不阻断会话，仅提示等待）。
                startNativeEnrollmentCapture();
                regStatusText.setText("采集中 0/8\n（请正对摄像头，按提示缓慢转头采集正/左/右脸）");
                startEnrollmentPoller();
            });
        });
    }

    /** personId 会作为展示/映射键并进入模板文件名哈希，限制为安全字符集与长度。 */
    private static boolean isValidPersonId(@NonNull String personId) {
        if (personId.isEmpty() || personId.length() > 64) return false;
        for (int i = 0; i < personId.length(); i++) {
            char c = personId.charAt(i);
            // #7a：放宽为任意 Unicode 字母/数字（含中文、全角、带重音拉丁、假名、谚文等），
            // 与提示文案「中英文/数字」对齐。模板文件名是 userId 的 SHA-256、注册表用 hex 编码，
            // 更广的字符集不会进入原始路径，故无路径穿越风险。
            boolean ok = Character.isLetterOrDigit(c) || c == '.' || c == '_' || c == '-';
            if (!ok) return false;
        }
        return true;
    }

    /** 250ms 轮询会话状态；仅在 COMPLETED 时执行「单取模板 -> 加密写入 -> 原子替换图库」。 */
    private void startEnrollmentPoller() {
        stopEnrollmentPoller();
        final Runnable poller = new Runnable() {
            @Override
            public void run() {
                EnrollmentSession session = enrollmentSession;
                if (session == null || !enrollmentInProgress) return;
                EnrollmentSession.State st = session.state();
                if (st == EnrollmentSession.State.COMPLETED) {
                    EnrollmentSession.SessionStatus status = session.status();
                    updateEnrollmentStatusText("已完成 " + status.acceptedCount + "/" + status.target);
                    completeEnrollment();
                    return;
                }
                if (st == EnrollmentSession.State.CANCELLED || st == EnrollmentSession.State.IDLE) {
                    enrollmentInProgress = false;
                    updateEnrollmentStatusText("已取消");
                    return;
                }
                updateEnrollmentStatusText(buildEnrollmentProgressText(session.status()));
                handler.postDelayed(this, ENROLLMENT_POLL_INTERVAL_MS);
            }
        };
        enrollmentPoller = poller;
        handler.post(poller);
    }

    @NonNull
    private String buildEnrollmentProgressText(@NonNull EnrollmentSession.SessionStatus st) {
        String text = "采集中 " + st.acceptedCount + "/" + st.target
                + "（正脸 " + st.frontCount + "/" + EnrollmentSession.QUOTA_FRONT
                + "，左 " + st.leftCount + "/" + EnrollmentSession.QUOTA_LEFT
                + "，右 " + st.rightCount + "/" + EnrollmentSession.QUOTA_RIGHT + "）";
        if (!lastEnrollmentRejectReason.isEmpty()) {
            text += "\n最近拒绝：" + lastEnrollmentRejectReason;
        }
        // N1 可见性：注册表损坏提示贴在拒绝原因之后，保证「为什么一直 0/8」与「怎么恢复」同屏可见。
        if (!enrollmentRegistryWarning.isEmpty()) {
            text += "\n" + enrollmentRegistryWarning;
        }
        return text;
    }

    /**
     * #1 开启 native 注册采集：分配/复用 direct ByteBuffer，注册帧监听器并调用
     * {@link NativeFaceBridge#startEnrollmentCapture(ByteBuffer)}。
     * 开启失败不阻断会话（进度区会持续显示 0/8，由用户可见）。
     */
    private void startNativeEnrollmentCapture() {
        try {
            if (enrollmentCaptureBuffer == null
                    || enrollmentCaptureBuffer.capacity() != NativeFaceBridge.EMBEDDING_BYTES) {
                enrollmentCaptureBuffer = ByteBuffer.allocateDirect(NativeFaceBridge.EMBEDDING_BYTES);
                enrollmentCaptureBuffer.order(ByteOrder.LITTLE_ENDIAN);
            } else {
                enrollmentCaptureBuffer.clear();
            }
            NativeFaceBridge.setEnrollmentFrameListener(this::onEnrollmentFrameFromNative);
            String resp = NativeFaceBridge.startEnrollmentCapture(enrollmentCaptureBuffer);
            if (!JsonText.jsonGetBool(resp, "ok", false)) {
                // 采集源未接通：清除监听器，绝不用占位/合成向量冒充真实样本。
                NativeFaceBridge.setEnrollmentFrameListener(null);
                AppLog.w("MainActivity", "startNativeEnrollmentCapture", "native 采集未开启");
            }
        } catch (Throwable t) {
            NativeFaceBridge.setEnrollmentFrameListener(null);
            AppLog.w("MainActivity", "startNativeEnrollmentCapture", "native 采集开启异常");
        }
    }

    /** #1 停止 native 注册采集并清除监听器/缓冲；幂等（取消/完成/销毁共用）。 */
    private void stopNativeEnrollmentCapture() {
        try {
            NativeFaceBridge.setEnrollmentFrameListener(null);
            NativeFaceBridge.stopEnrollmentCapture();
        } catch (Throwable t) {
            AppLog.w("MainActivity", "stopNativeEnrollmentCapture", "native 采集停止异常");
        } finally {
            // #5 模板红线：丢弃 direct ByteBuffer 前写零，避免原生内存残留最后一帧模板至 GC。
            zeroDirectBuffer(enrollmentCaptureBuffer);
            enrollmentCaptureBuffer = null;
        }
    }

    /**
     * #5 把 direct ByteBuffer 的底层原生内存整体写零后再交还/丢弃。
     *
     * <p>仅置 {@code null} 不会清零 direct buffer 的原生内存，最后写入的 512 维模板会一直
     * 驻留到 GC 回收该 DirectByteBuffer 为止；故释放引用前必须先清零。幂等，失败不影响流程。
     */
    private static void zeroDirectBuffer(@Nullable ByteBuffer buffer) {
        if (buffer == null || !buffer.isDirect()) return;
        try {
            final int floats = buffer.capacity() / Float.BYTES;
            if (floats <= 0) return;
            buffer.rewind();
            FloatBuffer fb = buffer.asFloatBuffer();
            fb.put(new float[floats]);
            fb.rewind();
            buffer.rewind();
        } catch (Throwable t) {
            // 清零失败不阻断停止流程：引用随后即被置空丢弃。
        }
    }

    /**
     * #1 native 帧回调（运行在 native 引擎线程）：把打包指标组为
     * {@link EnrollmentSession.FrameSample} 并喂入会话。
     *
     * <p>约束：绝不触碰 UI；embedding 仅内存传递，局部副本用毕清零（模板红线）。
     */
    void onEnrollmentFrameFromNative(@Nullable ByteBuffer embedding, @Nullable float[] metrics) {
        EnrollmentSession session = enrollmentSession;
        if (session == null || !enrollmentInProgress) return;
        if (embedding == null || metrics == null
                || metrics.length < NativeFaceBridge.ENROLL_METRICS_LEN) {
            return;
        }
        float[] emb = new float[NativeFaceBridge.EMBEDDING_DIM];
        try {
            FloatBuffer fb = embedding.asFloatBuffer();
            fb.rewind();
            fb.get(emb);
        } catch (Throwable t) {
            Arrays.fill(emb, 0f);
            return;
        }
        // 无关键点（native 以 NaN 占位）时 landmarks=null，由姿态判定拒收该帧。
        float[] landmarks = new float[10];
        boolean landmarksOk = true;
        for (int i = 0; i < 10; i++) {
            float v = metrics[12 + i];
            if (Float.isNaN(v) || Float.isInfinite(v)) {
                landmarksOk = false;
                break;
            }
            landmarks[i] = v;
        }
        EnrollmentSession.FrameSample sample = EnrollmentSession.FrameSample.builder(emb)
                .box(metrics[8], metrics[9], metrics[10], metrics[11])
                .frame((int) metrics[0], (int) metrics[1])
                .quality(metrics[4], metrics[5], metrics[6])
                .detection(metrics[2], (int) metrics[3])
                .landmarks(landmarksOk ? landmarks : null)
                .build();
        // builder 已 clone embedding，本地副本立即清零。
        Arrays.fill(emb, 0f);
        feedEnrollmentSample(sample);
    }

    /**
     * 集成接缝：向进行中的注册会话喂入一帧样本并记录拒绝原因。
     *
     * <p>逐帧特征源为 native 注册采集回调；绝不使用占位/合成向量冒充真实样本。
     */
    void feedEnrollmentSample(@Nullable EnrollmentSession.FrameSample sample) {
        EnrollmentSession session = enrollmentSession;
        if (session == null || !enrollmentInProgress) return;
        EnrollmentSession.FeedResult r = session.feed(sample);
        if (!r.accepted) {
            lastEnrollmentRejectReason = (r.message == null || r.message.isEmpty())
                    ? r.reason.name() : r.message;
        } else {
            lastEnrollmentRejectReason = "";
        }
    }

    /** 完成提交：单取均值模板 -> 加密写入仓库 -> 用仓库重建并原子替换运行中图库。 */
    private void completeEnrollment() {
        final EnrollmentSession session = enrollmentSession;
        if (session == null) return;
        final AndroidEnrollmentRepository repo = enrollmentSessionRepository;
        final PersonDisplayNameStore names = enrollmentSessionNameStore;
        enrollmentInProgress = false;
        stopEnrollmentPoller();
        stopNativeEnrollmentCapture();  // #1 先断开 native 特征源，再取模板
        final String personId = session.userId();
        // 单取模板（一次性；LE float32 2048 字节）。返回的是副本，会话随后可安全取消。
        final byte[] template = session.meanTemplateLe();
        if (regStartButton != null) regStartButton.setEnabled(false);
        updateEnrollmentStatusText("模板生成完成，正在加密写入…");
        submitIo("FaceEnrollCommit", () -> {
            String error = null;
            try {
                if (template == null || template.length != NativeFaceBridge.EMBEDDING_BYTES) {
                    error = "模板生成失败（维度不符）";
                } else {
                    AndroidEnrollmentRepository.Result add = repo.add(
                            personId, template, ENROLL_MODEL_VERSION, ENROLL_TEMPLATE_SCHEMA_VERSION);
                    if (!add.isOk()) {
                        error = "加密写入失败（" + add.status + "）：" + add.message;
                    } else {
                        // 任务 B：显示名与**模板的持久化**对齐，而非与「内存图库替换」对齐——add 成功
                        // 即注册已加密落盘，此时就该写显示名。否则图库替换失败会让显示名**永久丢失**。
                        // 失败不阻断注册（可降级为 personId），仅记日志。
                        String pendingName = pendingEnrollmentDisplayName;
                        if (pendingName != null && !pendingName.trim().isEmpty()
                                && !names.save(personId, pendingName)) {
                            AppLog.w("MainActivity", "completeEnrollment",
                                    "显示名加密写入失败（注册仍成功，显示名降级为 personId）");
                        }
                        if (!refreshGalleryFromRepository()) {
                            // 失败不更新运行中 gallery：数据已加密落盘，但内存图库保持旧状态。
                            error = "已加密写入本地，但运行中图库替换失败（未更新）";
                        }
                    }
                }
            } catch (Throwable t) {
                error = "注册提交异常";
            } finally {
                if (template != null) {
                    Arrays.fill(template, (byte) 0);
                }
            }
            final String err = error;
            runOnUiThread(() -> {
                if (err == null) {
                    updateEnrollmentStatusText("注册成功：" + personId + "（8 样本均值模板已加密写入并生效）");
                    Toast.makeText(activity(), "注册成功", Toast.LENGTH_LONG).show();
                    if (enrollmentDialog != null) {
                        try { enrollmentDialog.dismiss(); } catch (Throwable ignored) {}
                    }
                } else {
                    updateEnrollmentStatusText("注册失败：" + err);
                    if (regStartButton != null) regStartButton.setEnabled(true);
                    if (regPersonIdInput != null) regPersonIdInput.setEnabled(true);
                    if (regDisplayNameInput != null) regDisplayNameInput.setEnabled(true);
                }
                // 任务 B：会话无论成败都已结束，清掉采集期的内存显示名（成功时已在后台写穿存储）。
                pendingEnrollmentDisplayName = null;
                refreshModelManagementStatus();
                host.onModelDataChanged();
            });
        });
    }

    /** 取消采集：停止轮询、清零会话向量、恢复输入控件。 */
    private void cancelEnrollmentInternal() {
        stopEnrollmentPoller();
        stopNativeEnrollmentCapture();  // #1 断开 native 特征源
        enrollmentInProgress = false;
        // 任务 B：取消即丢弃采集期的内存显示名——从未落盘，故无需清理存储（这是延迟落盘的直接收益）。
        pendingEnrollmentDisplayName = null;
        EnrollmentSession session = enrollmentSession;
        if (session != null) {
            session.cancel();
        }
        if (regStartButton != null) regStartButton.setEnabled(true);
        if (regPersonIdInput != null) regPersonIdInput.setEnabled(true);
        if (regDisplayNameInput != null) regDisplayNameInput.setEnabled(true);
        updateEnrollmentStatusText("已取消");
    }

    private void stopEnrollmentPoller() {
        if (enrollmentPoller != null) {
            handler.removeCallbacks(enrollmentPoller);
            enrollmentPoller = null;
        }
    }

    private void updateEnrollmentStatusText(@NonNull String text) {
        if (regStatusText != null) {
            regStatusText.setText(text);
        }
    }

    /**
     * 用加密仓库重建内存图库并原子替换（{@link NativeFaceBridge#replaceGallery}）。
     *
     * <p>失败语义（#5 逐条隔离）：单条密文损坏/单键失效只跳过该条（计入 skipped），
     * 只要还有 ≥1 条成功就用成功子集 replaceGallery；仅当仓库本有人员条目却全部读取失败
     * 时返回 false 且<b>不调用</b> replaceGallery。既能避免单条损坏让全部健康人员不可识别，
     * 也绝不用空图库覆盖运行中图库。仓库本就没有人员时按空图库替换（保持既有语义）。
     */
    private boolean refreshGalleryFromRepository() {
        // ★ 2026-09-28：`embeddings` 提到 `try` **之外**，使外层 `catch` 也能擦净已入列的直接缓冲区
        //   （本方法此前没有 finally；验收代理指出异常路径会留下未清的堆外副本）。
        List<ByteBuffer> embeddings = new ArrayList<>();
        try {
            final AndroidEnrollmentRepository repo;
            final String space;
            final PersonDisplayNameStore store;
            synchronized (this) {
                repo = enrollmentRepository();
                space = host.templateSpaceId();
                store = displayNameStore();
            }
            AndroidEnrollmentRepository.ListResult list = repo.list();
            if (!list.isOk()) return false;
            List<String> ids = new ArrayList<>();
            // 注册表的**完整**人员集合：与 ids 不同——ids 只含成功解码模板的条目，而本集合含全部
            // 已注册者。显示名的预取与孤儿清理必须用它：若误用 ids，模板损坏（skipped）的人会被
            // 当成「已注销」而删掉其显示名——那是数据丢失。
            List<String> allRegisteredIds = new ArrayList<>();
            int skipped = 0;
            for (final AndroidEnrollmentRepository.Entry e : list.entries) {
                allRegisteredIds.add(e.userId);
                final float[][] decoded = new float[1][];
                try {
                    AndroidEnrollmentRepository.Result rr;
                    try {
                        rr = repo.readTemplate(e.userId, pt -> {
                            float[] emb = EnrollmentSession.decodeLe(pt);
                            if (emb != null) {
                                decoded[0] = emb;
                            }
                        });
                    } catch (Throwable t) {
                        rr = null;  // 单条读取抛异常视同该条失败，逐条隔离、不拖垮整体。
                    }
                    if (rr == null || !rr.isOk() || decoded[0] == null
                            || decoded[0].length != NativeFaceBridge.EMBEDDING_DIM) {
                        skipped++;
                        continue;   // finally 仍会清零
                    }
                    ByteBuffer bb = ByteBuffer.allocateDirect(NativeFaceBridge.EMBEDDING_BYTES);
                    bb.order(ByteOrder.LITTLE_ENDIAN);
                    bb.asFloatBuffer().put(decoded[0]);
                    bb.rewind();
                    ids.add(e.userId);
                    embeddings.add(bb);
                } finally {
                    // ★ 2026-09-28 修（验收代理指出）：本处原先**不在 finally 里**——上面的 `continue`
                    //   （模板损坏 / 维度不符）与 `readTemplate` 的 catch 都会**跳过**清零，明文模板
                    //   留到 GC。与 `EnrollmentSession` 判重循环那份（那边是**正确**的 finally 写法）
                    //   统一口径。
                    if (decoded[0] != null) {
                        Arrays.fill(decoded[0], 0.0f);
                    }
                }
            }
            // 「全失败」判定：仓库本有人员条目，却没有任何一条成功 —— 不替换运行中图库。
            if (ids.isEmpty() && skipped > 0) {
                AppLog.w("MainActivity", "refreshGalleryFromRepository",
                        "图库重建全部失败：skipped=" + skipped + "，保持运行中图库不变");
                return false;
            }
            String resp = NativeFaceBridge.replaceGallery(
                    space,
                    ids.toArray(new String[0]), embeddings.toArray(new ByteBuffer[0]));
            // ★ 2026-09-28 修（同 [P2]）：JNI 已把数据**复制**进 native 侧，Java 侧这份直接缓冲区
            //   用毕即擦（原先不清零，内容留到 GC/Cleaner）。
            for (ByteBuffer bb : embeddings) {
                zeroDirectBuffer(bb);
            }
            boolean ok = JsonText.jsonGetBool(resp, "ok", false);
            if (ok && space.equals(host.templateSpaceId())) {
                templateSpaceNeedsEnrollment = !space.isEmpty() && ids.isEmpty();
            }
            if (skipped > 0) {
                AppLog.w("MainActivity", "refreshGalleryFromRepository",
                        "图库重建跳过损坏条目 skipped=" + skipped + "（成功 " + ids.size() + " 条）");
            }
            // 任务 B：显示名的预取与孤儿清理**共用同一权威性前提**（A4 对称化）。
            // 传入的是**注册表完整集合** allRegisteredIds，而非成功解码子集 ids —— 见其声明处注释。
            // 本方法在后台线程调用，符合 PersonDisplayNameStore 的线程约定。
            // 仅在注册表条目集**权威**（无损坏行、未从 .bak 恢复、且确实存在注册表文件）时才预取 / 清孤儿：
            //   * removeOrphans 是**破坏性**的——非权威时差集里会混入「仍在册但本次没读到」的人；
            //   * prefetch 虽**非破坏性**（只清缓存、不删文件），但其读取会经读路径的「阶段 1 恢复基线」
            //     把遗留的 .bak 改名还原为主文件并解密 ⇒ 可把已删除人员的明文**复活进内存缓存**。
            //     故二者同口径门控（A4：此前 prefetch 是无条件的，与紧随其后的门控不对称）。
            if (list.authoritative) {
                store.prefetch(allRegisteredIds);
                store.removeOrphans(new java.util.HashSet<>(allRegisteredIds));
            } else {
                AppLog.w("MainActivity", "refreshGalleryFromRepository",
                        "注册表条目集非权威（含损坏行 / 从备份恢复 / 无注册表），跳过显示名预取与孤儿清理"
                                + "（避免复活遗留备份 / 误删显示名）");
            }
            migrateLegacyDisplayNames();
            return ok;
        } catch (Throwable t) {
            // ★ 2026-09-28：异常路径也要擦净**已入列**的直接缓冲区（此前直接 return，堆外副本留到 GC）。
            for (ByteBuffer bb : embeddings) {
                zeroDirectBuffer(bb);
            }
            return false;
        }
    }

    /** 本地人员列表；点击人员进入删除二次确认。 */
    private void showPersonManagementDialog() {
        final AndroidEnrollmentRepository repo = enrollmentRepository();
        final PersonDisplayNameStore names = displayNameStore();
        submitIo("FacePersonList", () -> {
            final AndroidEnrollmentRepository.ListResult list;
            try {
                list = repo.list();
            } catch (Throwable t) {
                runOnUiThread(() -> Toast.makeText(activity(), "人员列表读取失败", Toast.LENGTH_SHORT).show());
                return;
            }
            runOnUiThread(() -> {
                // #2：Activity 已销毁时不再弹窗，避免窗口 token 失效（BadTokenException）。
                if (isFinishing() || isDestroyed()) return;
                if (!list.isOk()) {
                    // 整份不可读（头损坏 / IO 错误）：不再只弹一句 Toast 就断头——提供**非破坏性**的
                    // 「旁置 + 新建空表」恢复入口。
                    promptRegistryRecovery("人员列表读取失败：" + list.message, repo);
                    return;
                }
                final List<AndroidEnrollmentRepository.Entry> entries = list.entries;
                final int skipped = list.skippedLineCount;
                // N1 可见性：status==OK 但存在**被跳过的损坏行**时，损坏信息此前对用户全链路不可见
                //（skippedLineCount 无人读取；list.message 只在 !list.isOk() 时展示）。这里如实告知，
                // 并说明界面内的自愈途径。
                promptClearLegacyDisplayNamesIfAny();
                if (entries.isEmpty()) {
                    if (skipped > 0) {
                        // 死角：entries 为空 ⇒ 没有可删条目；走非破坏性的旁置恢复，而不是只报「无出路」。
                        promptRegistryRecovery("注册表有 " + skipped + " 行损坏已被跳过，且没有可删除的人员条目", repo);
                        return;
                    }
                    // 空表也可能遗留模板，必须保留孤儿恢复入口以释放重复人员标识。
                }
                String[] items = new String[entries.size()];
                for (int i = 0; i < entries.size(); i++) {
                    AndroidEnrollmentRepository.Entry e = entries.get(i);
                    String name = names.get(e.userId);
                    items[i] = (name.equals(e.userId) ? e.userId : (name + "（" + e.userId + "）"))
                            + "  模板 " + e.templateFileSize + "B";
                }
                AlertDialog.Builder builder = new AlertDialog.Builder(activity())
                        .setTitle("人员列表（点击删除，需二次确认）")
                        .setItems(items, (d, which) -> confirmDeletePerson(entries.get(which), repo, names))
                        // A15：孤儿模板旁置入口（逐个二次确认；只旁置、不删除）。
                        .setNeutralButton(getString(R.string.ui_orphan_templates_entry),
                                (d, w) -> showOrphanTemplateRecovery(repo))
                        // M4-3b：人员重命名入口（模板与显示名按新 AAD 重加密迁移）。
                        .setPositiveButton("重命名人员…",
                                (d, w) -> showRenamePersonPicker(entries, repo, names))
                        .setNegativeButton("关闭", null);
                if (skipped > 0) {
                    TextView warning = new TextView(activity());
                    warning.setText("⚠ 注册表有 " + skipped + " 行损坏已被跳过：这些人的模板若仍在磁盘，"
                            + "判重覆盖不到他们，因此新的注册会被拒绝。删除下方任意一位人员会重写注册表"
                            + "并顺带清除损坏行 —— 这是当前唯一的自愈途径。");
                    // AppCompat 的消息与列表互斥；自定义提示视图可与人员列表同时显示。
                    builder.setView(warning);
                }
                builder.show();
            });
        });
    }

    /**
     * 注册表「整份不可枚举」（头损坏 / 全部行不合法）时的**非破坏性**恢复入口。
     *
     * <p>弹出说明 + 二次确认，用户确认后才把损坏注册表**改名旁置**并新建空表（绝不删除原文件），
     * 完成后给出旁置文件的绝对路径供事后手工取回。真正的文件操作与错误通道全部委托给仓库层的
     * {@link AndroidEnrollmentRepository#quarantineCorruptRegistry()}。
     */
    private void promptRegistryRecovery(@NonNull String reason, AndroidEnrollmentRepository repo) {
        new AlertDialog.Builder(activity())
                .setTitle("注册表损坏")
                .setMessage(reason + "\n\n可通过「旁置损坏注册表」恢复：\n"
                        + "· 原文件不会被删除，只会改名保留为 <原文件名>.corrupt.<时间戳>；\n"
                        + "· 随后新建一张空注册表，之后可正常注册新人员；\n"
                        + "· 完成后界面会给出原文件的完整路径，供你事后手工取回。")
                .setPositiveButton("旁置损坏注册表…", (d, w) -> confirmQuarantineRegistry(repo))
                .setNegativeButton("取消", null)
                .show();
    }

    /** 旁置操作的**二次确认**：恢复后新表为空，须用户显式确认，默认不执行。 */
    private void confirmQuarantineRegistry(AndroidEnrollmentRepository repo) {
        new AlertDialog.Builder(activity())
                .setTitle("确认旁置损坏注册表？")
                .setMessage("将把当前注册表文件改名旁置并新建空表。\n"
                        + "原文件不会被删除，但新建的空表不包含任何已注册人员"
                        + "（损坏内容无法自动还原）。\n\n确认继续？")
                .setPositiveButton("确认旁置", (d, w) -> quarantineRegistry(repo))
                .setNegativeButton("取消", null)
                .show();
    }

    /** 后台执行旁置恢复；成功后弹窗给出旁置文件路径，失败经既有错误通道如实上报。 */
    private void quarantineRegistry(AndroidEnrollmentRepository repo) {
        submitIo("FaceRegistryRecover", () -> {
            final AndroidEnrollmentRepository.Result result =
                    repo.quarantineCorruptRegistry();
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                if (result.isOk()) {
                    new AlertDialog.Builder(activity())
                            .setTitle("已旁置损坏注册表")
                            .setMessage(result.message)
                            .setPositiveButton("知道了", null)
                            .show();
                    refreshModelManagementStatus();
                } else {
                    Toast.makeText(activity(), "恢复失败（" + result.status + "）：" + result.message,
                            Toast.LENGTH_LONG).show();
                }
            });
        });
    }

    /**
     * 孤儿模板恢复入口（A15）—— 人员管理页提供「**逐个二次确认**的旁置」：模板文件名在注册表中无
     * 条目引用时，通常是**注册表缺失/损坏**造成，只把该文件**旁置**到本图库的 {@code .orphan-recovery/}
     * 目录（绝不删除），保留恢复副本。
     *
     * <p>不虚构人员名、不展示模板内容：文件名是人员标识的 SHA-256，无法反推具体人员。
     * 缺主表 / 旧版 FREG1 / 不完整 FREG2 时**只能查看**（{@code quarantineAllowed=false}）。
     */
    private void showOrphanTemplateRecovery(AndroidEnrollmentRepository repo) {
        submitIo("FaceOrphanList", () -> {
            final AndroidEnrollmentRepository.OrphanListResult r =
                    repo.listOrphanTemplates();
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                if (!r.isOk()) {
                    Toast.makeText(activity(), "孤儿模板读取失败：" + r.message, Toast.LENGTH_LONG).show();
                    return;
                }
                if (r.fileNames.isEmpty()) {
                    Toast.makeText(activity(), "未发现孤儿模板", Toast.LENGTH_SHORT).show();
                    return;
                }
                final String header = getString(R.string.ui_orphan_templates_warning)
                        + "\n\n共 " + r.fileNames.size() + " 个";
                if (!r.quarantineAllowed) {
                    // 缺主表 / 旧版 / 不完整：只查看，不提供旁置。
                    new AlertDialog.Builder(activity())
                            .setTitle(getString(R.string.ui_orphan_templates_title))
                            .setMessage(header + "\n\n" + r.message)
                            .setPositiveButton("知道了", null)
                            .show();
                    return;
                }
                String[] items = new String[r.fileNames.size()];
                for (int i = 0; i < r.fileNames.size(); i++) {
                    // 仅展示文件名（哈希），不可反推人员、不代表确定人员。
                    items[i] = r.fileNames.get(i);
                }
                TextView warning = new TextView(activity());
                warning.setText(header);
                new AlertDialog.Builder(activity())
                        .setTitle(getString(R.string.ui_orphan_templates_title) + "（点击旁置，需二次确认）")
                        .setView(warning)
                        .setItems(items, (d, which) -> confirmQuarantineOrphan(r.fileNames.get(which), repo))
                        .setNegativeButton("关闭", null)
                        .show();
            });
        });
    }

    /** 孤儿旁置的**二次确认**：只旁置、不删除，须用户显式确认，默认不执行。 */
    private void confirmQuarantineOrphan(@NonNull final String fileName, AndroidEnrollmentRepository repo) {
        new AlertDialog.Builder(activity())
                .setTitle(getString(R.string.ui_orphan_templates_confirm_title))
                .setMessage(getString(R.string.ui_orphan_templates_confirm_message))
                .setPositiveButton("确认旁置", (d, w) -> quarantineOrphan(fileName, repo))
                .setNegativeButton("取消", null)
                .show();
    }

    /** 后台执行单项孤儿旁置；成功/失败经既有错误通道如实上报。 */
    private void quarantineOrphan(@NonNull final String fileName, AndroidEnrollmentRepository repo) {
        submitIo("FaceOrphanQuarantine", () -> {
            final AndroidEnrollmentRepository.Result result =
                    repo.quarantineOrphanTemplate(fileName);
            runOnUiThread(() -> {
                if (isFinishing() || isDestroyed()) return;
                if (result.isOk()) {
                    Toast.makeText(activity(), result.message, Toast.LENGTH_LONG).show();
                    refreshGalleryFromRepository();
                } else {
                    Toast.makeText(activity(), "旁置失败（" + result.status + "）：" + result.message,
                            Toast.LENGTH_LONG).show();
                }
            });
        });
    }

    /** 删除二次确认（不可逆操作必须显式确认）。 */
    private void confirmDeletePerson(@NonNull final AndroidEnrollmentRepository.Entry entry,
            AndroidEnrollmentRepository repo, PersonDisplayNameStore names) {
        new AlertDialog.Builder(activity())
                .setTitle("删除人员")
                .setMessage("确认删除「" + names.get(entry.userId) + "」及其加密模板？\n"
                        + "删除后运行中图库会同步移除该人员，此操作不可恢复。")
                .setPositiveButton("确认删除", (d, w) -> deletePerson(entry.userId, repo, names))
                .setNegativeButton("取消", null)
                .show();
    }

    /** 后台删除人员；成功后同步从其重建图库（失败不更新运行中图库）。 */
    private void deletePerson(@NonNull final String userId,
            AndroidEnrollmentRepository repo, PersonDisplayNameStore names) {
        submitIo("FacePersonDelete", () -> {
            AndroidEnrollmentRepository.Result result = repo.remove(userId);
            boolean galleryOk = false;
            if (result.isOk()) {
                // A4-Low：removeDisplayName 内部只吞 SecurityException（见 PersonDisplayNameStore.remove），
                // 若它抛出**其它**未受检异常，会从本 Runnable 逃逸 ⇒ 线程死掉、其后的 runOnUiThread 不再
                // 执行 ⇒ **成功/失败 Toast 都不弹**（安全无碍，缓存已由 remove 的 finally 清；仅 UX 问题）。
                // 故在此兜住并如实记一条日志，保证后续 Toast 与图库刷新照常执行。
                try {
                    removeDisplayName(userId, names);
                } catch (Exception t) {
                    AppLog.w("MainActivity", "deletePerson",
                            "显示名清理异常（不影响本地模板删除结果）: " + t);
                }
                galleryOk = refreshGalleryFromRepository();
            }
            final AndroidEnrollmentRepository.Result r = result;
            final boolean gOk = galleryOk;
            runOnUiThread(() -> {
                if (!r.isOk()) {
                    Toast.makeText(activity(), "删除失败（" + r.status + "）：" + r.message, Toast.LENGTH_LONG).show();
                } else if (!gOk) {
                    Toast.makeText(activity(), "已删除本地模板，但运行中图库未更新", Toast.LENGTH_LONG).show();
                } else {
                    Toast.makeText(activity(), "已删除：" + userId, Toast.LENGTH_SHORT).show();
                }
                refreshModelManagementStatus();
            });
        });
    }

    /**
     * 人员重命名入口（M4-3b）：先选择目标人员，再输入新 userId。
     *
     * <p>加密模板与显示名的 AAD 都绑定 userId，故真正的迁移由仓库层
     * {@link AndroidEnrollmentRepository#renameUserId} 与 {@link PersonDisplayNameStore#rename}
     * 完成（解密后按新 AAD 重加密、校验、回滚）；UI 只做输入校验与结果上报。
     */
    private void showRenamePersonPicker(@NonNull final List<AndroidEnrollmentRepository.Entry> entries,
            final AndroidEnrollmentRepository repo, final PersonDisplayNameStore names) {
        if (entries.isEmpty()) {
            Toast.makeText(activity(), "没有可重命名的人员", Toast.LENGTH_SHORT).show();
            return;
        }
        String[] items = new String[entries.size()];
        for (int i = 0; i < entries.size(); i++) {
            AndroidEnrollmentRepository.Entry e = entries.get(i);
            String name = names.get(e.userId);
            items[i] = name.equals(e.userId) ? e.userId : (name + "（" + e.userId + "）");
        }
        new AlertDialog.Builder(activity())
                .setTitle("选择要重命名的人员")
                .setItems(items, (d, which) -> promptRenamePerson(entries.get(which), repo, names))
                .setNegativeButton("取消", null)
                .show();
    }

    /** 重命名输入校验：非空、不得与旧 id 相同；其余交由仓库层判定（目标冲突等）。 */
    private void promptRenamePerson(@NonNull final AndroidEnrollmentRepository.Entry entry,
            final AndroidEnrollmentRepository repo, final PersonDisplayNameStore names) {
        final EditText input = new EditText(activity());
        input.setHint("新的 userId");
        input.setText(entry.userId);
        input.setSelection(input.getText().length());
        new AlertDialog.Builder(activity())
                .setTitle("重命名人员")
                .setMessage("将把「" + names.get(entry.userId) + "」的加密模板与显示名迁移到新 userId。\n"
                        + "加密模板会按新身份重新加密并回读校验，任一步失败都会完整回滚；"
                        + "这不是文件改名。")
                .setView(input)
                .setPositiveButton("确认重命名", (d, w) -> {
                    final String newId = input.getText().toString().trim();
                    if (newId.isEmpty()) {
                        Toast.makeText(activity(), "新 userId 不能为空", Toast.LENGTH_SHORT).show();
                        return;
                    }
                    if (newId.equals(entry.userId)) {
                        Toast.makeText(activity(), "新旧 userId 相同", Toast.LENGTH_SHORT).show();
                        return;
                    }
                    renamePerson(entry.userId, newId, repo, names);
                })
                .setNegativeButton("取消", null)
                .show();
    }

    /** 后台执行重命名：模板 AAD 迁移 → 显示名 AAD 迁移 → 原子重建运行中图库；失败如实上报。 */
    private void renamePerson(@NonNull final String oldUserId, @NonNull final String newUserId,
            AndroidEnrollmentRepository repo, PersonDisplayNameStore names) {
        submitIo("FacePersonRename", () -> {
            AndroidEnrollmentRepository.Result result = repo.renameUserId(oldUserId, newUserId);
            boolean nameMigrated = false;
            boolean galleryOk = false;
            if (result.isOk()) {
                try {
                    nameMigrated = names.rename(oldUserId, newUserId);
                } catch (Exception t) {
                    // 显示名迁移失败不改变模板重命名结果（模板已重加密提交），仅记录并降级显示。
                    AppLog.w("MainActivity", "renamePerson", "显示名迁移异常（模板已迁移）: " + t);
                }
                galleryOk = refreshGalleryFromRepository();
            }
            final AndroidEnrollmentRepository.Result r = result;
            final boolean nameOk = nameMigrated;
            final boolean gOk = galleryOk;
            runOnUiThread(() -> {
                if (!r.isOk()) {
                    Toast.makeText(activity(), "重命名失败（" + r.status + "）：" + r.message,
                            Toast.LENGTH_LONG).show();
                } else if (!gOk) {
                    Toast.makeText(activity(), "已重命名，但运行中图库未更新", Toast.LENGTH_LONG).show();
                } else {
                    Toast.makeText(activity(), "已重命名：" + oldUserId + " → " + newUserId,
                            Toast.LENGTH_SHORT).show();
                }
                if (r.isOk() && !nameOk) {
                    AppLog.w("MainActivity", "renamePerson",
                            "显示名迁移未确认成功（可降级为 personId）");
                }
                refreshModelManagementStatus();
            });
        });
    }

    /**
     * 显示名缓存（惰性 + 双检锁，与 modelManager()/enrollmentRepository() 同法）。
     *
     * <p><b>构造路径不得建目录（FACE-JAVA-002 修复）</b>：本 accessor 也会在「平台不支持」的早退
     * 路径上被取到；若在构造路径里 {@code mkdirs()}，API&lt;23 设备会凭空多出一个**永远用不到**的
     * {@code files/face_names/} 空目录。故此处**只计算路径**对象（{@code new File} 无文件系统副作用），
     * 目录的实际创建推迟到**首次写入**；读取路径在目录缺失时本就按「无文件」正确处理。
     */
    @NonNull
    private PersonDisplayNameStore displayNameStore() {
        PersonDisplayNameStore s = displayNameStore;
        if (s == null) {
            synchronized (this) {
                s = displayNameStore;
                if (s == null) {
                    // 与模板目录分开：孤儿清理只扫本目录，构造上不可能误删模板文件。
                    // 仅构造路径对象；目录由写入路径惰性创建（见方法 javadoc）。
                    File root = new File(host.filesDir(), "face_names");
                    s = new PersonDisplayNameStore(
                            AndroidEnrollmentRepository.templateSpaceDir(root, host.templateSpaceId()));
                    displayNameStore = s;
                }
            }
        }
        return s;
    }

    /**
     * 展示名查询：**UI 线程安全**（纯读内存缓存，无 IO、无加解密）。
     * 未命中（尚未预取 / 无该人员 / 密钥不可用 / 文件损坏）返回 personId 本身。
     */
    @NonNull
    String displayNameFor(@Nullable String personId) {
        if (personId == null || personId.isEmpty()) return "";
        return displayNameStore().get(personId);
    }

    private void removeDisplayName(@NonNull String personId, PersonDisplayNameStore names) {
        // 返回值 = 显示名文件是否**确认已删**（PersonDisplayNameStore.remove）。本层作为平台层消费它
        // 并落日志：store 侧刻意不依赖 android.util.Log——它在 PersonDisplayNameStoreTest 里是**纯 JVM**
        // 构造的（无 Robolectric、未开 returnDefaultValues），记日志会抛 "not mocked"。
        //
        // 日志**不带 personId**：不新开一个持久化标识面；需定位时可按时间对齐同一次 deletePerson 流程。
        if (!names.remove(personId)) {
            AppLog.w("MainActivity", "removeDisplayName",
                    "显示名文件未确认删除（被拒或静默未生效）—— 内存缓存已清；"
                            + "残留为加密件，待后续权威 list() 的孤儿清理回收");
        }
    }

    // ── 历史明文显示名：默认保留 + 用户确认后清除（任务 B 决策，2026-09-16）──────────────
    // 不自动删除的理由：保留是**避免未经同意丢失数据**，不是低估 PII 风险。只要历史键存在，
    // 明文就在——**不得**宣称「设备上已无明文 PII」。

    /** 检测到历史明文显示名时提示（在人员管理入口调用）。用户可保留，也可进入清除流程。 */
    private void promptClearLegacyDisplayNamesIfAny() {
        Map<String, ?> all = host.prefs().getAll();
        if (!LegacyDisplayNames.hasRetainedNames(all)) return;
        int n = LegacyDisplayNames.retainedCount(all);
        new AlertDialog.Builder(activity())
                .setTitle("历史显示名")
                .setMessage("本设备仍保留 " + n + " 条未加密的历史显示名，当前不用于展示，"
                        + "也不会被新增或使用。可手动清除。")
                .setPositiveButton("清除", (d, w) -> confirmClearLegacyDisplayNames())
                .setNegativeButton("保留", null)
                .show();
    }

    /** 清除前的二次确认（不可逆操作必须显式确认，且说明影响范围）。 */
    private void confirmClearLegacyDisplayNames() {
        new AlertDialog.Builder(activity())
                .setTitle("确认清除历史显示名")
                .setMessage("显示名记录不可恢复。\n人员 ID 与加密模板不受影响，识别功能不受影响。\n确认清除？")
                .setPositiveButton("确认清除", (d, w) -> clearLegacyDisplayNames())
                .setNegativeButton("取消", null)
                .show();
    }

    /**
     * 只删除显示名映射键，**绝不**清空整个 SharedPreferences（其余设置键必须原样保留）。
     *
     * <p>用 {@code commit()} 而非 {@code apply()}：只有前者是同步落盘且**返回是否成功**，符合
     * 「持久化删除成功后才提示完成」的要求。
     */
    private void clearLegacyDisplayNames() {
        SharedPreferences prefs = host.prefs();
        Set<String> keys = LegacyDisplayNames.selectKeysForClearing(prefs.getAll());
        if (keys.isEmpty()) {
            Toast.makeText(activity(), "没有需要清除的历史显示名", Toast.LENGTH_SHORT).show();
            return;
        }
        SharedPreferences.Editor ed = prefs.edit();
        for (String k : keys) {
            ed.remove(k);
        }
        boolean ok = ed.commit();
        Toast.makeText(activity(),
                ok ? ("已清除 " + keys.size() + " 条历史显示名")
                   : "清除失败（未能写入），请重试",
                ok ? Toast.LENGTH_SHORT : Toast.LENGTH_LONG).show();
        AppLog.w("MainActivity", "clearLegacyDisplayNames",
                ok ? ("已清除历史明文显示名 count=" + keys.size())
                   : "历史显示名清除失败（未落盘）");
    }

    /**
     * 一次性迁移（任务 B）：把历史明文 {@code pref_person_name_*} 加密迁入显示名存储。
     *
     * <p>顺序严格为「加密 → **验证密文可读** → 删原值」；任一步失败都**保留原明文**并留待下次重试
     * （不置完成标志）。可重入：中断后重跑对已迁移项是幂等的（写同值再删键）。
     *
     * <p><b>必须在后台线程调用</b>（含文件 IO 与加解密）。
     */
    private void migrateLegacyDisplayNames() {
        if (!host.templateSpaceId().isEmpty()) return;
        SharedPreferences prefs = host.prefs();
        if (prefs.getBoolean(host.nameMigratedPrefKey(), false)) return;
        if (!displayNameStore().isSupported()) {
            // 本机没有加密能力（API<23 或密钥不可用）：迁移**永远不可能成功**，不做徒劳重试，
            // 也不置完成标志。旧明文键的去留见 docs/designs/android-enrollment-design.md。
            AppLog.w("MainActivity", "migrateLegacyDisplayNames",
                    "本机不支持 Keystore AES，跳过显示名迁移（旧明文键保持原状）");
            return;
        }

        boolean allOk = true;
        for (Map.Entry<String, ?> e : prefs.getAll().entrySet()) {
            String key = e.getKey();
            if (key == null || !key.startsWith(host.legacyDisplayNamePrefix())) continue;
            if (!(e.getValue() instanceof String)) continue;

            String personId = key.substring(host.legacyDisplayNamePrefix().length());
            String legacyName = ((String) e.getValue()).trim();
            if (personId.isEmpty()) continue;
            if (legacyName.isEmpty()) {
                // 空值是旧实现写入的残留（displayName 为空也会 putString ""），直接清掉。
                prefs.edit().remove(key).apply();
                continue;
            }

            PersonDisplayNameStore store = displayNameStore();
            if (!store.save(personId, legacyName) || !legacyName.equals(store.readFromDisk(personId))) {
                allOk = false;   // 迁移或验证失败：保留原明文，下次重试
                AppLog.w("MainActivity", "migrateLegacyDisplayNames",
                        "显示名迁移未完成，保留原明文待重试 personId=" + personId);
                continue;
            }
            prefs.edit().remove(key).apply();
        }
        if (allOk) {
            prefs.edit().putBoolean(host.nameMigratedPrefKey(), true).apply();
        }
    }

    // ==================== 任务18 / #1 结束 ====================

    /**
     * 宿主销毁时清理（原 {@code MainActivity.onDestroy} 中的任务18 段）：清空内存显示名、停止轮询、
     * 断开 native 特征源（释放前清零）、取消会话并关闭对话框。
     */
    void onHostDestroyed() {
        // 任务 B：销毁即丢弃采集期的内存显示名（从未落盘，故无存储残留需要清理）。
        pendingEnrollmentDisplayName = null;
        // 任务18：销毁时停止注册轮询并清零会话保留的向量（模板红线：释放前必须清零）。
        stopEnrollmentPoller();
        stopNativeEnrollmentCapture();  // #1 断开 native 特征源并释放采集缓冲
        enrollmentInProgress = false;
        if (enrollmentSession != null) {
            enrollmentSession.cancel();
            enrollmentSession = null;
        }
        // #4：销毁时若注册对话框仍可见则关闭，避免窗口泄漏与陈旧回调。
        // 此时 enrollmentInProgress 已置 false，onDismiss 监听只会作废代次、不会复活会话。
        if (enrollmentDialog != null) {
            try { enrollmentDialog.dismiss(); } catch (Throwable ignored) {}
            enrollmentDialog = null;
        }
        handler.removeCallbacksAndMessages(null);
    }
}
