package com.example.rk3288_opencv;

import android.content.Context;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.VisibleForTesting;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * FaceModelManager —— Android 模型管理器（任务 14）。
 *
 * <p>P1-6 路线下 <b>APK 不内置任何模型权重</b>：首启无可用模型，由用户通过 SAF 选择一个
 * 包含 {@code manifest.json} 的 ZIP 包导入。本类负责该导入流程的全部安全校验、原子启用，
 * 以及当前 profile 的切换；任何失败都<b>保留原配置</b>，首启失败则保持「未导入」态。
 *
 * <h2>ZIP 导入流程（顺序即安全边界）</h2>
 * <ol>
 *   <li><b>解压前</b>逐条校验 entry 名：拒绝绝对路径/盘符/{@code ..}/反斜杠（Zip Slip），
 *       并用 canonical 路径做包含性兜底；文件数上限 {@value #MAX_FILE_COUNT}；
 *       解压累计字节上限 <b>256 MiB</b>（{@value #MAX_TOTAL_BYTES} 字节，边写边判、不先落盘全量）。</li>
 *   <li>解压到同盘临时目录 {@code .tmp_<nano>}；streaming 写出，超限立即中止并删除临时目录。</li>
 *   <li>在临时目录内唯一定位 {@code manifest.json}，其所在目录即 manifest 基目录。</li>
 *   <li>用 {@link FaceModelManifest#parse} 做 schemaVersion==1 / ABI / 路径 / sha256 格式校验
 *       （与 native 契约一致），并要求 {@code licenseAccepted==true}。</li>
 *   <li>对 manifest 引用的 param/bin 逐个校验：存在、非 Git LFS pointer、SHA-256 与引脚一致。</li>
 *   <li><b>native 校验/暂存</b>：把 manifest 原文交给 {@link NativeRuntime#loadProfile} 做格式/ABI
 *       校验（<b>只校验暂存，不等于加载生效</b>），非 validated 立即失败，此时旧目录与激活指针完全未被触碰。</li>
 *   <li><b>原子启用目录</b>：把基目录 rename 到 {@code <storeDir>/<profileId>}（旧目录先 rename 为 .bak），
 *       <b>暂不</b>写激活指针。全程同盘 rename，保证原子性。</li>
 *   <li><b>激活并落定</b>：目录稳定后调 {@link NativeRuntime#activateRuntime} 绑定实时管线；仅当 native
 *       返回 {@code ok:true} 才原子落定激活指针 {@code active_profile}。激活失败时<b>同名覆盖</b>回滚目录到
 *       旧版本（{@code .bak_<id>} → {@code <id>}，与 {@link #activate} 路径语义一致）、<b>首次导入</b>保留
 *       新目录但不切指针（旧配置继续生效），均返回 {@link Status#RUNTIME_ACTIVATE_FAILED}，绝不静默报成功；
 *       指针落定失败则回滚目录到导入前状态。</li>
 * </ol>
 *
 * <h2>切换 profile</h2>
 * {@link #activate} 对已导入目录重新执行第 4–6 步校验，再原子改写激活指针；失败时指针不变，
 * 即保留原配置。
 *
 * <h2>存储布局</h2>
 * <pre>
 * files/face_models/
 *   active_profile            当前激活的 profileId；本版本起为 `profileId=<id>` 两行格式，
 *                             第二行可选 `txnId=<32hex>`（本次事务的提交代次）。旧格式
 *                             （纯 profileId 一行）仍可读，视为「无提交证据」。
 *   active_profile.tmp/.bak   指针的原子写临时/备份
 *   &lt;profileId&gt;/manifest.json
 *   &lt;profileId&gt;/scrfd.param ...（模型文件）
 *   .tmp_&lt;nano&gt;/              解压临时目录（下次导入时清扫；动态名）
 *   .staging/                  临时/暂存文件目录（**名字恒定**，不含 profileId）：
 *     .staging/txn/&lt;profileId&gt;      事务记录落盘前的临时文件（原 .txn_&lt;id&gt;.tmp）
 *     .staging/commit/&lt;profileId&gt;   提交见证落盘前的临时文件（原 .commit_&lt;id&gt;.tmp）
 *                              下次导入时**整体清空**——里面只可能是临时文件，故清扫是纯正语义。
 *                              （名字不含 profileId ⇒ 结构上不可能与任何 profile 的正式产物同名。）
 *   .bak_&lt;profileId&gt;/         目录替换时移开的旧配置备份
 *   .txn_&lt;profileId&gt;          目录替换**事务记录**（profileId/hadOld/prevActive[/txnId]/state，任务 A）
 *   .commit_&lt;profileId&gt;       **提交见证**（profileId/txnId）：本次替换已提交的持久证据。
 *                             按 profileId 固定命名、**不随激活指针移动**——指针里的代次会被下一次
 *                             导入/切换覆盖，见证不会（2026-09-18 修复「静默回滚」缺口）。
 *   .rollback_&lt;profileId&gt;     旧版回滚意图标记（已非主路径，仅保留兼容与恢复）
 * </pre>
 *
 * <p>本类不写任何模型内容到日志；错误消息只含状态码语义与相对文件名。
 */
public final class FaceModelManager {

    /** SAF 导入 ZIP 的文件数上限（一个 profile 仅需 manifest + 4 个模型文件，留足余量）。 */
    public static final int MAX_FILE_COUNT = 64;

    /** 解压总大小上限：256 MiB。 */
    public static final long MAX_TOTAL_BYTES = 256L * 1024L * 1024L;

    /** manifest.json 体量上限（防止把超大文件当 manifest 读入内存）。 */
    public static final long MAX_MANIFEST_BYTES = 1L * 1024L * 1024L;

    /** manifest 文件名（ZIP 内唯一）。 */
    public static final String MANIFEST_FILE_NAME = "manifest.json";

    /** 当前激活 profile 的指针文件名。 */
    public static final String ACTIVE_POINTER_FILE = "active_profile";

    /**
     * 回滚意图标记前缀（第五轮审查 P1）：仅当「目录回滚时新目录删不掉」才写入 {@code .rollback_<id>}。
     *
     * <p>标记存在的语义是：{@code <profileId>} 目录是**激活失败的新包**、原模型仍滞留在
     * {@code .bak_<id>}，必须在启动/状态查询时先删新目录、再把备份还原就位。
     */
    static final String ROLLBACK_MARKER_PREFIX = ".rollback_";

    /**
     * 提交见证文件名前缀：{@code <storeDir>/.commit_<profileId>}（点号前缀 → 被 {@code listProfiles}
     * 忽略）。内容 {@code profileId=} + {@code txnId=}，与事务记录同格式。
     *
     * <p>包级可见：单元测试用它构造/断言见证现场（与 {@link #ACTIVE_POINTER_FILE} 同例）。
     */
    static final String COMMIT_WITNESS_PREFIX = ".commit_";

    /**
     * 暂存目录名：{@code <storeDir>/.staging}（点号前缀 → 被 {@code listProfiles} 忽略）。
     *
     * <p>所有**由 profileId 拼成的临时文件**都放进这里（{@code .staging/txn/<profileId>}、
     * {@code .staging/commit/<profileId>}）。子目录名与文件名都不含额外的点号后缀，而 {@code .staging}
     * 以点号开头（不可能等于任何合法 profileId 目录），故**结构上**不可能与任何 profile 的正式产物
     * （{@code <profileId>/}、{@code .txn_<id>}、{@code .commit_<id>}）同名——这正是旧方案
     * （顶层 {@code .txn_<id>.tmp}）的漏洞：{@code isSafeDirName} 放行点号，profileId 恰为
     * {@code foo.tmp} 时，它的活记录 {@code .txn_foo.tmp} 与「profileId 为 foo 的记录临时文件」逐字同名。
     *
     * <p>包级可见：单元测试用它断言「暂存目录无残留」（与 {@link #COMMIT_WITNESS_PREFIX} 同例）。
     */
    static final String STAGING_DIR = ".staging";

    /** 暂存目录内的事务记录临时文件子目录：{@code .staging/txn/<profileId>}。 */
    static final String STAGING_TXN_DIR = "txn";

    /** 暂存目录内的提交见证临时文件子目录：{@code .staging/commit/<profileId>}。 */
    static final String STAGING_COMMIT_DIR = "commit";

    /** 默认存储目录名（相对 {@code files/}）。 */
    private static final String DEFAULT_STORE_DIR = "face_models";

    /** gallery（已注册人员模板）目录名，与 {@code FeatureTemplateEncryptedStore.defaultDir} 一致。 */
    static final String GALLERY_DIR_NAME = "face_templates";

    /** Git LFS pointer 首行特征（模型未拉取）。 */
    static final String LFS_MARKER = "version https://git-lfs.github.com/spec/v1";

    // 目录锁与静默改名已收敛到 FileStoreUtils（任务 A4c）；本类的 dirLock() 走其共享锁表。

    /** native 运行时依赖；抽成接口以便纯 JVM 单测注入假实现（真实实现会加载 so）。 */
    public interface NativeRuntime {
        /**
         * 见 {@link NativeFaceBridge#loadProfile(String, String)}：仅做 manifest 格式/ABI 校验并暂存，
         * 返回 {@code validated:true} 表示校验通过；<b>不代表</b>推理管线已加载生效。
         */
        @NonNull String loadProfile(@NonNull String manifestJson, @NonNull String currentAbi);

        /** 见 {@link NativeFaceBridge#getRuntimeStatus()}。 */
        @NonNull String getRuntimeStatus();

        /**
         * 见 {@link NativeFaceBridge#activateRuntime(String, String, String, String)}：把已校验的
         * manifest 与模型基目录绑定到原生实时管线，使识别真正生效（否则 Android 端恒 missing_model）。
         *
         * <p>默认实现返回失败 JSON：纯 JVM 单测的假实现无需感知实时管线绑定（绑定为运行时增强，
         * 失败不阻断导入；真实实现见 {@link #DEFAULT_RUNTIME}）。
         */
        @NonNull
        default String activateRuntime(@NonNull String manifestJson, @NonNull String baseDir,
                                       @NonNull String currentAbi, @NonNull String galleryDir) {
            return "{\"ok\":false,\"error\":{\"code\":\"FACE_NOT_IMPLEMENTED\","
                    + "\"message\":\"activateRuntime 未被该实现支持\"}}";
        }
    }

    /** 默认实现：惰性引用 {@link NativeFaceBridge}（构造本管理器不会触发 native 库加载）。 */
    private static final NativeRuntime DEFAULT_RUNTIME = new NativeRuntime() {
        @Override
        @NonNull
        public String loadProfile(@NonNull String manifestJson, @NonNull String currentAbi) {
            return NativeFaceBridge.loadProfile(manifestJson, currentAbi);
        }

        @Override
        @NonNull
        public String getRuntimeStatus() {
            return NativeFaceBridge.getRuntimeStatus();
        }

        @Override
        @NonNull
        public String activateRuntime(@NonNull String manifestJson, @NonNull String baseDir,
                                      @NonNull String currentAbi, @NonNull String galleryDir) {
            return NativeFaceBridge.activateRuntime(manifestJson, baseDir, currentAbi, galleryDir);
        }
    };

    /** 管理操作结果码。 */
    public enum Status {
        OK,
        /** 未导入任何模型（首启默认态，需要引导 SAF 导入）。 */
        NOT_IMPORTED,
        INVALID_ARGUMENT,
        /** ZIP entry 为绝对路径/含 {@code ..}/反斜杠，或 canonical 路径逃出临时目录。 */
        ZIP_SLIP,
        TOO_MANY_FILES,
        TOO_LARGE,
        MISSING_MANIFEST,
        /** manifest 非法（JSON 坏、schema 非 1、路径不安全、sha256 格式错、字段缺失等）。 */
        MANIFEST_INVALID,
        /** 用户未确认许可。 */
        LICENSE_NOT_ACCEPTED,
        /** manifest 引脚 SHA-256 与实际文件不符。 */
        SHA256_MISMATCH,
        /** manifest 引用的模型文件缺失或为 LFS pointer。 */
        MISSING_MODEL_FILE,
        ABI_MISMATCH,
        /** native manifest 校验/暂存（loadProfile）失败；不代表加载生效判定。 */
        NATIVE_CHECK_FAILED,
        /** 实时管线激活失败（native reload 未通过）：激活指针保留旧值，旧配置继续生效。 */
        RUNTIME_ACTIVATE_FAILED,
        IO_ERROR,
        ATOMIC_RENAME_FAILED,
        /** 切换目标 profile 未导入。 */
        PROFILE_NOT_FOUND
    }

    /** 单次操作结果。 */
    public static final class Result {
        @NonNull public final Status status;
        @NonNull public final FaceRuntimeStatus runtimeStatus;
        /** 中文消息；只含状态语义，不含模型内容。 */
        @NonNull public final String message;

        Result(@NonNull Status status, @NonNull FaceRuntimeStatus runtimeStatus, @NonNull String message) {
            this.status = status;
            this.runtimeStatus = runtimeStatus;
            this.message = message;
        }

        public boolean isOk() {
            return status == Status.OK;
        }
    }

    /** 可注入限额（仅单测用于以小限额验证上限逻辑，生产用默认值）。 */
    static final class Limits {
        final int maxFileCount;
        final long maxTotalBytes;
        final long maxManifestBytes;

        Limits(int maxFileCount, long maxTotalBytes, long maxManifestBytes) {
            this.maxFileCount = maxFileCount;
            this.maxTotalBytes = maxTotalBytes;
            this.maxManifestBytes = maxManifestBytes;
        }

        static Limits defaults() {
            return new Limits(MAX_FILE_COUNT, MAX_TOTAL_BYTES, MAX_MANIFEST_BYTES);
        }
    }

    /** 内部受控失败：携带对外状态码与中文消息。 */
    static final class ImportFailure extends Exception {
        final Status status;

        ImportFailure(@NonNull Status status, @NonNull String message) {
            super(message);
            this.status = status;
        }
    }

    @NonNull private final File storeDir;
    @NonNull private final NativeRuntime runtime;
    @NonNull private final Limits limits;
    @NonNull private final ModelActivationBridge activation;
    @NonNull private final ModelFileRollbackStore store;

    /**
     * #3（第三波审查）状态快照缓存：<b>仅</b>由后台线程经 {@link #status()} 写入，UI 线程经
     * {@link #statusSnapshot()} 无锁读取。<b>不</b>与 {@link #dirLock()} 关联——否则 UI 线程会在
     * 导入/切换持锁（其间含 native 自检与基准推理）时被整段阻塞而 ANR。volatile 保证跨线程可见性。
     */
    @Nullable private volatile FaceRuntimeStatus statusCache;

    public FaceModelManager(@NonNull File storeDir, @NonNull NativeRuntime runtime) {
        this(storeDir, runtime, Limits.defaults());
    }

    @VisibleForTesting
    FaceModelManager(@NonNull File storeDir, @NonNull NativeRuntime runtime, @NonNull Limits limits) {
        this.storeDir = storeDir;
        this.runtime = runtime;
        this.limits = limits;
        this.activation = new ModelActivationBridge(runtime, storeDir, limits);
        this.store = new ModelFileRollbackStore(storeDir, limits, DEFAULT_FILE_OPS);
    }

    /** 默认实例：存储目录 {@code files/face_models}，native 走 {@link NativeFaceBridge}。 */
    @NonNull
    public static FaceModelManager forDefault(@NonNull Context ctx) {
        return new FaceModelManager(new File(ctx.getFilesDir(), DEFAULT_STORE_DIR), DEFAULT_RUNTIME);
    }

    @NonNull
    public File storeDir() {
        return storeDir;
    }

    /** 某个 profileId 的落盘目录（不保证存在）。 */
    @NonNull
    public File profileDir(@NonNull String profileId) {
        return new File(storeDir, profileId);
    }

    /** 当前激活 profileId；未激活返回 null。 */
    @Nullable
    public String activeProfileId() {
        synchronized (dirLock()) {
            return store.readActive();
        }
    }

    /** 仅沿已提交的激活指针选库，不能使用 loadProfile 暂存的候选 manifest。 */
    @NonNull
    public String activeTemplateSpaceId(@NonNull String currentAbi) {
        synchronized (dirLock()) {
            String id = store.readActive();
            if (id == null) return "";
            try {
                String manifest = ModelManifestParser.readTextFile(new File(profileDir(id), MANIFEST_FILE_NAME), limits.maxManifestBytes);
                FaceModelManifest.ParseResult parsed = FaceModelManifest.parse(manifest, currentAbi);
                if (!parsed.isOk()) throw new IllegalStateException("激活模型配置不可读，无法选择人员库");
                return parsed.profile.templateSpaceId;
            } catch (ImportFailure e) {
                throw new IllegalStateException("激活模型配置不可读，无法选择人员库");
            }
        }
    }

    /** 已导入的 profileId 列表（含未激活者），按字典序。 */
    @NonNull
    public List<String> listProfiles() {
        synchronized (dirLock()) {
            List<String> out = new ArrayList<>();
            File[] children = storeDir.listFiles();
            if (children == null) {
                return out;
            }
            for (File c : children) {
                String name = c.getName();
                if (!c.isDirectory() || name.startsWith(".")) {
                    continue;
                }
                if (FaceModelManifest.isSafeDirName(name)
                        && new File(c, MANIFEST_FILE_NAME).isFile()) {
                    out.add(name);
                }
            }
            Collections.sort(out);
            return out;
        }
    }

    /**
     * SAF 导入入口：从 ZIP 流导入一个 profile 并原子启用。
     *
     * <p>{@code in} 由本方法负责关闭（ZipInputStream 会关闭底层流）。
     *
     * @param currentAbi       当前设备 ABI（如 {@code arm64-v8a}），必须出现在 manifest 的
     *                          supportedAbis 中，也用于 native 自检
     * @param licenseAccepted  用户是否已确认模型许可；为 false 直接拒绝导入
     */
    @NonNull
    public Result importZip(@NonNull InputStream in, @NonNull String currentAbi,
                            boolean licenseAccepted) {
        synchronized (dirLock()) {
            if (in == null) {
                return fail(Status.INVALID_ARGUMENT, "ZIP 输入流为空");
            }
            if (currentAbi == null || currentAbi.trim().isEmpty()) {
                return fail(Status.INVALID_ARGUMENT, "currentAbi 为空");
            }
            if (!licenseAccepted) {
                return fail(Status.LICENSE_NOT_ACCEPTED, "请先确认模型许可后再导入");
            }
            if (!store.ensureStoreDir()) {
                return fail(Status.IO_ERROR, "无法创建模型存储目录");
            }
            // 任务 A4：先扫掉上次残留的解压临时目录（本方法持 dirLock，不会误删本次的）。
            store.sweepStaleTempDirs();

            File tmpDir = new File(storeDir, ".tmp_" + System.nanoTime());
            if (!tmpDir.mkdirs()) {
                return fail(Status.IO_ERROR, "无法创建临时目录");
            }
            try {
                // ①-② 安全解压（Zip Slip / 文件数 / 总大小）。
                store.extractZip(in, tmpDir);
                // ③ 唯一定位 manifest，确定基目录。
                File manifestFile = store.locateSingleManifest(tmpDir);
                String baseDir = manifestFile.getParentFile().getCanonicalPath();
                File base = new File(baseDir);
                String manifestJson = ModelManifestParser.readTextFile(manifestFile, limits.maxManifestBytes);

                // ④ manifest 契约校验 + 许可确认（许可已在入口确认）。
                FaceModelManifest.Profile profile = ModelManifestParser.validate(manifestJson, currentAbi);

                // ⑤ 四个模型文件存在性 + LFS + sha256 引脚校验。
                ModelManifestParser.verifyModelFiles(base, profile);

                // ⑥ native 校验/暂存：只判 manifest 格式/ABI，失败时磁盘/指针未被改动。
                activation.validateProfile(manifestJson, currentAbi);

                // Codex 要求 5：存在未了结的替换现场时**禁止继续覆盖导入**（先尽力恢复一次）。
                String blocked = store.unresolvedSwapReason(profile.profileId);
                if (blocked != null) {
                    return fail(Status.ATOMIC_RENAME_FAILED, blocked);
                }

                // 记录旧激活指针：激活/落定失败时保留旧配置。
                // ⚠️ **必须在上面那次恢复之后读**（与 activate() 的既有顺序一致）：恢复可能改写指针
                //（旧格式「补做指针还原」这条路径），提前读会把**陈旧值**写进事务记录的 prevActive、
                //并交给 bestEffortReactivate，使回滚目标偏差一次。（A2 审计 M-1）
                String previousActive = store.readActive();

                // ⑦ 目录原子替换（rename 基目录到 <profileId>），但**先不写激活指针**：
                //    只有实时管线激活成功才落定指针（#2）。
                ModelFileRollbackStore.ProfileSwap swap = store.swapInProfileDirs(base, profile.profileId, previousActive);

                // ⑧ 激活实时管线：目录已稳定，用最终 profileId 目录绑定（临时目录随后被清理）。
                //    native 侧候选管线先 reload、成功才提交，失败时旧管线原样保留。
                ModelActivationBridge.ActivateOutcome ao = activation.activateRuntime(manifestJson, swap.target, currentAbi);
                if (!ao.accepted()) {
                    // 激活失败（native 候选管线未提交，旧管线/旧配置原样保留）：
                    // - #1（第三波审查）同名覆盖：旧目录此刻位于 swap.bak（.bak_<id>），必须回滚就位，
                    //   否则删掉旧目录、而 active_profile 仍指同名 <profileId>（其内容已被新包覆盖）
                    //   -> 旧模型永久丢失；重启后 readActive 只判目录存在性 -> 谎报 ready 再激活失败。
                    //   回滚后与 activate 路径（不删文件、保留原配置）语义一致。
                    // - 首次导入：新目录是唯一副本，保留之（不切指针 -> 仍为未导入引导态）。
                    if (swap.hadOld) {
                        // #1（第三波审查）：回滚结果必须显式检查，绝不静默当作「已回滚成功」。
                        // 回滚失败时旧目录滞留 .bak_<id>，而 active_profile 仍指向同名 <profileId>
                        // ——磁盘可能残留失败模型，重启后可能加载错误模型。
                        // 此处返回 ATOMIC_RENAME_FAILED（与 persistActive 失败路径、swapInProfileDirs
                        // 失败路径的失败码/文案语义一致），并保留 .bak_<id>，交由随后的
                        // buildStatus()->store.recoverProfileDirIfNeeded() 在状态查询/启动时把它还原就位。
                        // 第五轮审查 P1：两种失败现场都必须可被启动恢复覆盖——target 已删除（缺目标）
                        // 与 target 删不掉（回滚时已写入 .rollback_<id> 意图标记），故「将由启动恢复」
                        // 现在是可兑现的承诺，而不再是空头支票。
                        ModelFileRollbackStore.RollbackOutcome ro = store.rollbackProfileSwap(swap);
                        if (ro != ModelFileRollbackStore.RollbackOutcome.RESTORED) {
                            FaceRuntimeStatus st = buildStatus(activation.nativeStatusOrNull());
                            // 文案按**回滚返回值**（而非磁盘反推）与落盘后状态生成：
                            // · 备份已被消费 → 回滚其实已就位（buildStatus 的 recover 可能刚就地完成）；
                            // · FAILED_RECORDED → 已留意图标记，启动恢复可收尾；
                            // · FAILED_UNRECORDED → 已尝试回滚但未成功、且未能记录意图，绝不承诺自动恢复。
                            // 注意：文案直接呈现给用户，不得混入 Markdown 强调符号。
                            String detail;
                            if (!swap.bak.exists()) {
                                detail = "，旧配置已回滚就位";
                            } else if (ro == ModelFileRollbackStore.RollbackOutcome.FAILED_RECORDED) {
                                detail = "且旧配置回滚失败（旧目录滞留于 " + swap.bak.getName() + "，将由启动恢复）";
                            } else {
                                detail = "且旧配置回滚失败，且未能记录恢复意图（旧目录滞留于 "
                                        + swap.bak.getName() + "）——请排除磁盘/权限问题后重试导入";
                            }
                            return new Result(Status.ATOMIC_RENAME_FAILED, st,
                                    "模型已导入，但实时管线激活失败：" + ao.reason + "，" + detail);
                        }
                    } else {
                        // 首次导入无旧配置：新目录保留（不切指针 → 仍为未导入引导态），事务就地了结——
                        // 否则残留的未提交记录会让 buildStatus 误报「事务未完成」。
                        store.deleteRecursivelyQuietly(swap.bak);
                        store.finishTxn(profile.profileId);
                    }
                    // #1-Low-2（第三波审查）：按是否有旧同名配置区分失败文案，避免首次导入也误报
                    // 「已保留原配置」（此时并无旧配置）。
                    String tail = swap.hadOld
                            ? "已回滚到原模型"
                            : "已保留新导入的模型目录但未激活";
                    return new Result(Status.RUNTIME_ACTIVATE_FAILED, buildStatus(activation.nativeStatusOrNull()),
                            "模型已导入，但实时管线激活失败：" + ao.reason + "，" + tail);
                }
                // ⑧.5 提交见证：把「本次替换已提交」这条事实先落到一个**不随激活指针移动**的位置。
                //   为什么必须先于 ⑨：⑨ 写入的指针会被下一次导入/切换覆盖，一旦被覆盖，「本次已提交」
                //   就再无任何盘上证据——此后触碰本 profile 只能判「未提交」，把一次成功的替换**静默
                //   回滚**（第三代理 2026-09-18 实证复现）。见证按 profileId 固定命名，与指针无关。
                //   写不进去 ⇒ 与「in_progress 记录写不进去就绝不动手」同一条原则：**绝不越过提交点**。
                if (!store.writeCommitWitness(swap.profileId, swap.txnId)) {
                    ModelFileRollbackStore.RollbackOutcome ro = store.rollbackProfileSwap(swap);
                    if (ro != ModelFileRollbackStore.RollbackOutcome.RESTORED) {
                        // 与下方 ⑨ 分支同口径：区分「已留意图标记，启动可收尾」与「未能记录意图」。
                        // 不承诺自动恢复，也不谎称已回滚。注意文案直接呈现给用户，不得含 Markdown 强调符号。
                        String tail = (ro == ModelFileRollbackStore.RollbackOutcome.FAILED_RECORDED)
                                ? "，将由启动恢复"
                                : "，且未能记录恢复意图（请排除磁盘/权限问题后重试导入）";
                        return fail(Status.ATOMIC_RENAME_FAILED,
                                "无法记录提交见证，且旧配置回滚失败（旧目录滞留于 "
                                        + swap.bak.getName() + tail + "）");
                    }
                    activation.bestEffortReactivate(previousActive, currentAbi);
                    return fail(Status.ATOMIC_RENAME_FAILED, swap.hadOld
                            ? "无法记录提交见证，已回滚配置"
                            : "无法记录提交见证；已保留新导入的模型目录但未激活（可重新导入）");
                }

                // ⑨ 生效后才原子落定激活指针；落定失败则回滚目录到导入前状态。
                // 传入本次事务代次：它与 ⑧.5 的见证共同构成提交证据，恢复据此判定「已提交」。
                if (!store.persistActive(profile.profileId, swap.txnId)) {
                    // 见证已落盘 ⇒ 按本协议**不得回滚**：回滚会让「盘上证据说已提交」与「现场已回滚」
                    // 自相矛盾，下一次恢复会据此把已回滚的现场再翻成「保留新目录」。故先撤销见证，
                    // 撤销成功才回滚；撤销不掉就保留新目录、如实报「未激活」（可重新导入）。
                    if (!store.clearCommitWitness(swap.profileId)) {
                        return fail(Status.ATOMIC_RENAME_FAILED,
                                "激活指针写入失败，且提交见证未能撤销——已保留新导入的模型目录且未激活（可重新导入）");
                    }
                    ModelFileRollbackStore.RollbackOutcome ro = store.rollbackProfileSwap(swap);
                    if (ro != ModelFileRollbackStore.RollbackOutcome.RESTORED) {
                        // 与 importZip 分支同口径：区分「已留意图标记，启动可收尾」与「未能记录意图」。
                        // 不承诺自动恢复，也不谎称已回滚。注意文案直接呈现给用户，不得含 Markdown 强调符号。
                        String tail = (ro == ModelFileRollbackStore.RollbackOutcome.FAILED_RECORDED)
                                ? "，将由启动恢复"
                                : "，且未能记录恢复意图（请排除磁盘/权限问题后重试）";
                        return fail(Status.ATOMIC_RENAME_FAILED,
                                "激活指针写入失败，且旧配置回滚失败（旧目录滞留于 "
                                        + swap.bak.getName() + tail + "）");
                    }
                    activation.bestEffortReactivate(previousActive, currentAbi);
                    return fail(Status.ATOMIC_RENAME_FAILED, swap.hadOld
                            ? "激活指针写入失败，已回滚配置"
                            : "激活指针写入失败；已保留新导入的模型目录但未激活（可重新导入）");
                }
                // 事务提交（Codex 要求 3）：指针已落定 → 先把记录改写为 committed，再清备份，最后清记录。
                // 改写失败时**继续**而**不回滚**：此刻激活确已成功（native 提交 + 指针落定都在前），
                // 因「记录写失败」而回滚一个可用配置更糟。
                // **约束 1（2026-09-17 外部审查 P1 #1）**：上述「记录残留也会收敛到保留新目录」不再
                // 依赖「备份确实被清掉」这一前提。旧实现依赖它，一旦**备份也删不掉**，现场就退化成
                // 「in_progress + target + bak」，恢复按「未提交」把**一次成功的导入静默回滚**（而 native
                // 仍在跑新模型 → 磁盘/指针/native 三方不一致）。现在提交证据是 ⑧.5 的见证 + 指针里的
                // txnId：记录即便停在 in_progress，恢复也能据「见证/指针代次 == 事务代次」判定为已提交，
                // 只重试清理备份。**两处记录保留时见证也必须保留**（清记录一律走 finishTxn），否则证据
                // 会随指针移动再次丢失——那正是 2026-09-18 补上见证的原因。
                if (!store.writeTxnCommitted(swap.profileId, swap.hadOld, previousActive, swap.txnId)) {
                    // 刻意**无操作**，也不据此回滚（理由见上）。显式写出分支而非忽略返回值，是为了让
                    // 「此处考虑过改写失败」在代码里可见。备份清理与记录清除照常执行：若备份也删不掉，
                    // 记录会留在 in_progress，但恢复仍不会回滚（提交证据已就位）。
                }
                store.deleteRecursivelyQuietly(swap.bak);
                if (!swap.bak.exists()) {
                    store.finishTxn(swap.profileId);
                }

                return new Result(Status.OK, buildStatus(activation.nativeStatusOrNull()), "");
            } catch (ImportFailure f) {
                return fail(f.status, f.getMessage());
            } catch (Exception | StackOverflowError ex) {
                return fail(Status.IO_ERROR, "导入过程发生未预期错误");
            } finally {
                // 成功时 baseDir 已 rename 走，tmpDir 仅剩无用文件；失败时清理全部临时内容。
                store.deleteRecursivelyQuietly(tmpDir);
            }
        }
    }

    /**
     * 切换当前 profile：对已导入目录重新做 manifest/文件/native 校验，先绑定实时管线，
     * 仅当激活成功才原子改写激活指针；任一步失败都保持原激活配置不变。
     */
    @NonNull
    public Result activate(@NonNull String profileId, @NonNull String currentAbi,
                           boolean licenseAccepted) {
        synchronized (dirLock()) {
            if (ModelManifestParser.isReservedProfileId(profileId)) {
                return fail(Status.INVALID_ARGUMENT, "非法 profileId");
            }
            if (currentAbi == null || currentAbi.trim().isEmpty()) {
                return fail(Status.INVALID_ARGUMENT, "currentAbi 为空");
            }
            if (!licenseAccepted) {
                return fail(Status.LICENSE_NOT_ACCEPTED, "请先确认模型许可后再切换");
            }
            File dir = profileDir(profileId);
            File manifestFile = new File(dir, MANIFEST_FILE_NAME);
            // #3 崩溃恢复：目录替换窗口崩溃后（target 缺失 + .bak_<id> 存在）先恢复就位。
            store.recoverProfileDirIfNeeded(profileId);
            // Codex 要求 5：未了结的替换现场（未提交事务 / 歧义并存）时禁止继续操作。
            String blocked = store.unresolvedSwapReason(profileId);
            if (blocked != null) {
                return fail(Status.ATOMIC_RENAME_FAILED, blocked);
            }
            if (!dir.isDirectory() || !manifestFile.isFile()) {
                return fail(Status.PROFILE_NOT_FOUND, "该配置尚未导入：" + profileId);
            }
            try {
                String manifestJson = ModelManifestParser.readTextFile(manifestFile, limits.maxManifestBytes);
                FaceModelManifest.Profile profile = ModelManifestParser.validate(manifestJson, currentAbi);
                ModelManifestParser.verifyModelFiles(dir, profile);
                activation.validateProfile(manifestJson, currentAbi);

                String previousActive = store.readActive();

                // #2：先激活实时管线（native 候选管线先 reload、成功才提交 -> 失败时旧管线保留）；
                // 未成功前绝不动激活指针，因此旧配置完整保留。
                ModelActivationBridge.ActivateOutcome ao = activation.activateRuntime(manifestJson, dir, currentAbi);
                if (!ao.accepted()) {
                    return new Result(Status.RUNTIME_ACTIVATE_FAILED, buildStatus(activation.nativeStatusOrNull()),
                            "实时管线激活失败：" + ao.reason + "，已保留原配置");
                }
                // 生效后才落定指针；落定失败则 best-effort 把运行态回滚到旧 profile。
                // 约束 2-2：始终以**实参 profileId** 为目标，绝不改用 store.readActive() —— 上一次
                // recoverProfileDirIfNeeded 可能刚把指针改成别的配置，若改用它就会把用户明确选择的
                // 目标偷换成恢复结果。代次用**新生成的**（本次切换没有事务记录）：这样其它 profileId
                // 的残留事务在恢复时必然看到「指针代次 != 自己的代次」→ 判未提交 → 只回滚目录、
                // 不动指针，不会把用户刚选的配置翻回去。
                if (!store.persistActive(profile.profileId, ModelFileRollbackStore.newTxnId())) {
                    activation.bestEffortReactivate(previousActive, currentAbi);
                    return fail(Status.ATOMIC_RENAME_FAILED, "激活指针写入失败，已保留原配置");
                }
                // 第五轮审查 A3' δ5：用户已显式激活该 profile 且成功——上一次「回滚未完成」的意图
                // 已被本次激活取代。不清标记的话，buildStatus 会报「回滚未完成」ERROR，与本次
                // OK 结果自相矛盾。上方 recoverProfileDirIfNeeded 在 target 可删时已就地完成回滚
                // 并清标记；此处覆盖的是「它没能清掉」（target 仍被占用等）的剩余情形。
                store.clearRollbackMarker(profile.profileId);
                return new Result(Status.OK, buildStatus(activation.nativeStatusOrNull()), "");
            } catch (ImportFailure f) {
                return fail(f.status, f.getMessage());
            } catch (Exception | StackOverflowError ex) {
                return fail(Status.IO_ERROR, "切换过程发生未预期错误");
            }
        }
    }

    /** {@link #recoverForStartup()} 的结果。 */
    public static final class StartupRecovery {
        /** 恢复**之后**重新读到的激活 profileId；null = 未导入或恢复未完成（见 {@link #blockedReason}）。 */
        @Nullable public final String activeProfileId;
        /** 非 null 表示恢复未完成，调用方**不得**继续自动激活。 */
        @Nullable public final String blockedReason;

        StartupRecovery(@Nullable String activeProfileId, @Nullable String blockedReason) {
            this.activeProfileId = activeProfileId;
            this.blockedReason = blockedReason;
        }
    }

    /**
     * 启动自动激活闸门：**先完成目录事务恢复，再重新读取激活指针**，并对重读到的目标再确认一次
     * 无未决事务（约束 2-1）。
     *
     * <p>为什么需要这个入口：启动流程原先「先读指针拿目标、再调 {@link #activate}」，而恢复发生在
     * {@code activate} 内部——若恢复把指针改回旧配置，调用方手里仍是恢复前的值，它会把这个旧值
     * 重新激活并写回，**抵消掉恢复**（外部审查 P1 #2）。
     *
     * <p><b>用户主动切换不得使用本方法</b>：它重读指针，会把用户明确选择的目标替换为恢复结果
     * （约束 2-2）。显式切换请直接调 {@code activate(用户选择, ...)}。
     *
     * @return {@link StartupRecovery}；{@code blockedReason} 非 null 时调用方**必须停止**自动激活
     *         并如实报错——不猜测哪个配置该生效。
     */
    @NonNull
    public StartupRecovery recoverForStartup() {
        synchronized (dirLock()) {
            ModelFileRollbackStore.ActivePointer p0 = store.readActivePointer();
            if (p0 == null) {
                return new StartupRecovery(null, null);   // 未导入
            }
            store.recoverProfileDirIfNeeded(p0.profileId);
            // 恢复可能改写了指针（旧格式回滚会补做指针还原）→ **必须重读**，并对重读到的目标做
            // 未决事务检查（约束 2-1「先完成恢复，再重新读取」+ 约束 2-3）。
            //
            // 只在这里检查**一次**即可，前面再加一次同样的检查是冗余分支：恢复改写指针的唯一途径
            // 是旧格式的「补做指针还原」，而它一旦成功就清记录。所以「p0 的记录仍在」必然意味着
            // 指针没被改写（p1 == p0），本次检查必然命中。该冗余分支无法被任何用例区分（实测：
            // 删掉它全部用例仍绿），故刻意只保留一处判据。
            ModelFileRollbackStore.ActivePointer p1 = store.readActivePointer();
            if (p1 == null) {
                return new StartupRecovery(null, "恢复后激活指针缺失，无法确定应激活的配置");
            }
            String reason = store.unresolvedSwapReason(p1.profileId);
            if (reason != null) {
                return new StartupRecovery(null, reason);
            }
            return new StartupRecovery(p1.profileId, null);
        }
    }

    /**
     * 人工了结一个**歧义现场**（新旧配置并存、无法判定哪份应生效）：保留用户选定的那一份、
     * 删除另一份，并清除未决事务记录。
     *
     * <p>为什么必须有它（约束 1「证据不足时保留现场并报错，不猜测、不删除任一副本」）：只报错会把
     * 该 profileId **永久卡死**——{@code unresolvedSwapReason} 会拒绝后续所有导入。本方法把决定权
     * 交回用户，且**只在用户显式确认后才删除副本**。
     *
     * <p>前置：备份 {@code .bak_<id>} 必须存在——否则返回 {@code INVALID_ARGUMENT}，防止本方法被
     * 当成通用的删除入口误用。**当前目录缺失**时只允许「还原为备份」（此刻备份是唯一完整副本，
     * 而 {@code buildStatus} 会同时报歧义与目录缺失，若不允许了结就形成「报错却点了没用」的死角，
     * 见 A1 审计 N3）。
     *
     * <p>刻意**不**改写激活指针：目录内容换了，但「哪个 profile 处于激活位」没变，指针无需改动；
     * 且未决记录会在同一个临界区内被清掉，故不会留下「指针代次与某条记录相等」的假证据。
     *
     * @param keepNew true = 保留当前目录（删备份）；false = 还原为备份（删当前目录后把备份就位）
     */
    @NonNull
    public Result resolveAmbiguousSwap(@NonNull String profileId, boolean keepNew) {
        synchronized (dirLock()) {
            if (ModelManifestParser.isReservedProfileId(profileId)) {
                return fail(Status.INVALID_ARGUMENT, "非法 profileId");
            }
            File target = profileDir(profileId);
            File bak = store.bakDirOf(profileId);
            if (!bak.exists()) {
                return fail(Status.INVALID_ARGUMENT, "该配置不存在「新旧并存」现场，无需了结");
            }
            if (!target.exists() && keepNew) {
                // 目标目录已缺失（外部删除 / 磁盘异常）：「保留当前目录」无从谈起——备份是唯一
                // 完整副本，只能还原它。显式拒绝并指出可用选项，避免用户「点了没反应」。
                return fail(Status.INVALID_ARGUMENT, "当前目录已缺失，只能选择「还原为备份」");
            }
            if (keepNew) {
                if (!store.fileOps.deleteRecursively(bak)) {
                    return fail(Status.ATOMIC_RENAME_FAILED,
                            "无法删除备份目录 " + bak.getName() + "，已保留现场");
                }
            } else {
                if (target.exists() && !store.fileOps.deleteRecursively(target)) {
                    return fail(Status.ATOMIC_RENAME_FAILED, "无法删除当前目录，已保留现场");
                }
                if (!store.fileOps.rename(bak, target)) {
                    return fail(Status.ATOMIC_RENAME_FAILED,
                            "备份目录无法还原就位（" + bak.getName() + "），已保留现场");
                }
            }
            // 了结即现场消失：未决事务记录、**提交见证**与**旧版回滚意图标记**都要清掉——否则
            // buildStatus 会因残留标记继续报「上次模型回滚未完成」ERROR（A1 审计 N7）；见证残留则
            // 会把「本次已提交」的假证据留给下一次同名事务。
            store.finishTxn(profileId);
            store.clearRollbackMarker(profileId);
            return new Result(Status.OK, buildStatus(activation.nativeStatusOrNull()), "");
        }
    }

    /**
     * 当前运行时状态快照（含 native {@code getRuntimeStatus} 叠加）。
     * 首启无模型返回 {@link FaceRuntimeStatus.State#NOT_IMPORTED} 及引导文案。
     *
     * <p>本方法持 {@link #dirLock()} 并做文件 IO 与 native 调用，<b>只允许后台线程调用</b>；
     * UI 线程请改用 {@link #statusSnapshot()}（无锁读缓存），以免被导入/切换的持锁段阻塞。
     */
    @NonNull
    public FaceRuntimeStatus status() {
        FaceRuntimeStatus s;
        synchronized (dirLock()) {
            s = buildStatus(activation.nativeStatusOrNull());
        }
        // #3：发布快照供 UI 线程无锁读取（volatile 写保证可见性）。仅后台线程到达此处。
        statusCache = s;
        return s;
    }

    /**
     * #3（第三波审查）：纯读状态快照，<b>不加目录锁、不做任何文件 IO / native 调用</b>，
     * 可在 UI 线程安全调用而不阻塞。
     *
     * <p>后台刷新线程（如 MainActivity 的 FaceModelStatus 线程）调用 {@link #status()} 会把结果写入
     * volatile 快照；本方法仅读该缓存，因此最多落后一个刷新周期。首帧（后台尚未产出快照）返回
     * 「加载中/未就绪」占位，绝不阻塞、绝不臆测为就绪。
     */
    @NonNull
    public FaceRuntimeStatus statusSnapshot() {
        FaceRuntimeStatus s = statusCache;
        return s != null ? s : loadingPlaceholder();
    }

    /**
     * 首帧占位：后台尚未产出状态快照时返回的「加载中/未就绪」态，<b>不</b>触发任何 IO/加锁。
     *
     * <p>#3-Low-1（第三波审查）：改用 {@link FaceRuntimeStatus.State#LOADING} 专用态（而非复用
     * {@code NOT_IMPORTED}），使 UI 渲染路径能区分「加载中」与「真未导入」，避免冷启动最多 2s
     * 误显「模型来源=未导入」。占位消息为「正在加载」，绝不臆测为未导入结论。
     */
    @NonNull
    private static FaceRuntimeStatus loadingPlaceholder() {
        return FaceRuntimeStatus.loading();
    }

    /** 校验用辅助：目录锁（与 AndroidEnrollmentRepository 同策略，便于单测断言共享）。 */
    @VisibleForTesting
    @NonNull
    static Object dirLockForTesting(@NonNull File storeDir) {
        return FileStoreUtils.dirLockFor(storeDir);
    }

    // ---------------- 校验（实现见 ModelManifestParser）----------------

    // ---------------- native 激活（实现见 ModelActivationBridge）----------------

    // ---------------- 解压 / 原子启用 / 事务回滚（实现见 ModelFileRollbackStore）----------------

    // ---------------- 状态组装 ----------------

    @NonNull
    private FaceRuntimeStatus buildStatus(@Nullable String nativeJson) {
        int count = listProfiles().size();
        String active = store.readActive();
        FaceRuntimeStatus base;
        if (active == null) {
            base = FaceRuntimeStatus.notImported(count);
        } else {
            // #3 崩溃恢复 + 第五轮审查 P1：回滚未完成 / 目录替换窗口的残留现场先恢复就位，再判状态。
            // 约束 2-3：恢复**可能改写或清除**激活指针（旧格式恢复会补做指针还原），故恢复后必须
            // **重新读取**——否则会把恢复前的配置状态报给 UI。有界两跳，不引入循环：恢复链实际最多
            // 一跳，但代码**不保证**这一点；两跳后仍变化即按当前值如实判定，绝不空转。
            // （A1 审计 N6：原注释写成「最多一跳」，那是关于实现的断言而非代码保证，已改为诚实表述。）
            for (int pass = 0; pass < 2 && active != null; pass++) {
                store.recoverProfileDirIfNeeded(active);
                String after = store.readActive();
                if (after == null) {
                    active = null;
                    break;
                }
                if (after.equals(active)) {
                    break;
                }
                active = after;
            }
        }
        if (active == null) {
            // 未导入；或恢复把指针清掉了（旧格式回滚到「无激活配置」）——两者对外同语义。
            return FaceRuntimeStatus.notImported(count).withNativeStatus(nativeJson);
        }
        File dir = profileDir(active);
        File mf = new File(dir, MANIFEST_FILE_NAME);
        File bak = store.bakDirOf(active);
        ModelFileRollbackStore.DirTxn pendingTxn = store.readTxn(active);
        ModelFileRollbackStore.ActivePointer pendingPtr = store.readActivePointer();
        if (pendingTxn != null && bak.exists() && !dir.isDirectory()) {
            // 记录仍在 + **目标目录缺失** + 备份在：备份是此刻**唯一完整副本**。可能是「已提交但新
            // 目录被外部删除」，也可能是「未提交且 target 被删」——两历史同形，**不猜**。保留两份
            // 数据与记录，并给出人工了结入口：此时唯一可行的选择是「还原为备份」。
            // （A1 审计 N2/N3：修了「commitSide 不许删唯一副本」之后，必须同时给出这条出路，否则
            //   用户会看到 ERROR 却没有任何可执行动作。）
            base = FaceRuntimeStatus.errorAmbiguousSwap(active, count,
                    "目标目录缺失但存在备份（" + bak.getName() + "），已保留现场；"
                            + "请选择「还原为备份」把配置救回", active);
        } else if (pendingTxn != null && ModelFileRollbackStore.isAmbiguousLegacySite(pendingTxn, pendingPtr, bak)) {
            // 证据不足的旧格式歧义现场：恢复了「保留两份数据」，需用户显式了结。带机器可读的
            // ambiguousSwapProfileId，供 UI 在多种 ERROR 原因中准确识别并给出操作入口（约束 1）。
            base = FaceRuntimeStatus.errorAmbiguousSwap(active, count,
                    "检测到同名覆盖且无提交证据的歧义现场（新旧配置并存），已保留两份数据；"
                            + "请选择保留当前目录或还原为备份（" + bak.getName() + "）", active);
        } else if (pendingTxn != null && !ModelFileRollbackStore.isCommitted(pendingTxn, pendingPtr, store.readCommitWitness(active))) {
            // 未提交的事务仍在 = 恢复未能完成（删不掉新目录 / 还原失败 / 指针写不回）。
            // 既不能报 ready（会让人以为新模型在跑），也不能承诺「已回滚」——如实报错并要求人工介入。
            base = FaceRuntimeStatus.error(active, count,
                    "目录替换事务未完成（未提交），已保留现场；请排除磁盘占用后重试，勿反复导入");
        } else if (store.rollbackMarkerOf(active).exists() && bak.exists()) {
            // 仅当「意图标记在**且**旧模型仍在备份目录」才是真正卡住的回滚：此时既不能报 ready
            //（会掩盖真实故障、让人以为新模型在跑），也不能承诺「已回滚」——如实报 ERROR 并指出
            // 原模型位置。若备份已被消费，说明还原其实已经完成（仅标记删除失败，A3' γ7），
            // 落入下方常规目录判定即可；否则会误报 ERROR 并谎称旧模型仍在备份里。
            base = FaceRuntimeStatus.error(active, count,
                    "上次模型回滚未完成：原模型仍滞留在 " + bak.getName() + "，当前配置未生效");
        } else if (pendingTxn == null && !store.rollbackMarkerOf(active).exists()
                && dir.isDirectory() && mf.isFile() && bak.exists()) {
            // 无事务记录、无回滚标记，却「新目录与旧备份并存」：**无法判定哪份应生效**
            //（旧版本遗留；自动恢复 bak 会误撤销一次成功更新，故绝不猜）。保留两份数据（Codex 要求 6），
            // 同样带机器可读标记给出人工了结入口。
            base = FaceRuntimeStatus.errorAmbiguousSwap(active, count,
                    "检测到未完成的目录替换（新旧配置并存且无事务记录），已保留两份数据；"
                            + "请选择保留当前目录或还原为备份（" + bak.getName() + "）", active);
        } else if (!dir.isDirectory() || !mf.isFile()) {
            base = FaceRuntimeStatus.error(active, count, "激活配置目录缺失：" + active);
        } else {
            try {
                String json = ModelManifestParser.readTextFile(mf, limits.maxManifestBytes);
                // 展示态不传 ABI，跳过 ABI 匹配（导入时已校验过）。
                FaceModelManifest.ParseResult pr = FaceModelManifest.parse(json, null);
                if (!pr.isOk()) {
                    base = FaceRuntimeStatus.error(active, count, "激活配置 manifest 无效：" + pr.message);
                } else {
                    base = FaceRuntimeStatus.ready(pr.profile.profileId, pr.profile.displayName,
                            pr.profile.modelVersion, pr.profile.licenseId, count, false, 0);
                }
            } catch (Exception ex) {
                base = FaceRuntimeStatus.error(active, count, "激活配置读取失败");
            }
        }
        return base.withNativeStatus(nativeJson);
    }

    @NonNull
    private Result fail(@NonNull Status status, @NonNull String message) {
        return new Result(status, buildStatus(null), message);
    }

    // ---------------- 文件工具 ----------------

    // ── 文件操作接缝（任务 A，2026-09-16 决策；子代理 4 P4 改为实例级）────────────────
    // 用途：目录替换的事务协议有大量**破坏性**步骤（改名 / 删除 / 落事务记录），其失败分支在纯 JVM
    // 下难以构造（本类是 final、原方法均为 private static，「非空目录占位」只覆盖得了少数情形）。
    // 故把这三类操作收敛为可注入接口。注入点已是**实例级**（见下方 fileOps 字段），
    // 与 FileStoreUtils 的实例级改造同构；默认实现即原有行为，**生产路径零变化**。
    //
    // ⚠️ 本接口**不是** {@code @VisibleForTesting}（A4 与 FileStoreUtils.FileOps 对齐注解哲学）：
    // 注入点改为实例级后，本类以 private 字段持有本类型（默认 {@link #DEFAULT_FILE_OPS}），故本类型
    // 属**生产内部类型**，并非测试专用；仅**注入方法** {@link #setFileOpsForTesting(FileOps)}
    // （以及 FileStoreUtils 侧的对应方法）才是测试专用。此前把注解放到接口上会误导读者。

    interface FileOps {
        /** 改名；语义同 {@link File#renameTo}（含吞 SecurityException）。**目标已存在时失败**。 */
        boolean rename(@NonNull File from, @NonNull File to);

        /**
         * 替换式移动：**目标已存在时覆盖**。
         *
         * <p>为什么必须有它：{@code File.renameTo} 在 Windows 上遇已存在目标**必然失败**（POSIX 则覆盖）
         * ——事务记录从 {@code in_progress} 改写为 {@code committed} 正是「覆盖既有文件」，
         * 若走 renameTo 则在 Windows 上**恒失败**，记录会停在 in_progress，进而在备份清理也失败时
         * 导致恢复把一次**成功**的导入误判为未提交而回滚。
         */
        boolean moveReplace(@NonNull File from, @NonNull File to);

        /** 递归删除；返回是否**确实已不存在**。 */
        boolean deleteRecursively(@NonNull File f);

        /** 写入 + flush + fsync（事务记录等需落盘保证的小文件）；返回是否成功。 */
        boolean writeSync(@NonNull File f, @NonNull byte[] data);
    }

    static final FileOps DEFAULT_FILE_OPS = new FileOps() {
        @Override
        public boolean rename(@NonNull File from, @NonNull File to) {
            return FileStoreUtils.renameQuietly(from, to);
        }

        @Override
        public boolean moveReplace(@NonNull File from, @NonNull File to) {
            // **不得**用 java.nio.file：Files / File#toPath / StandardCopyOption 均需 **API 26**，
            // 而本项目 minSdk=21（lint 的 NewApi 已据此报错）。故用「先删目标再改名」实现覆盖语义。
            // 已知窗口：两步之间崩溃会短暂「无记录」——此时 buildStatus 会把现场判为**歧义并如实报错**
            //（不销毁数据），远优于「提交改写恒失败 → 恢复误回滚一次成功的导入」。
            //noinspection ResultOfMethodCallIgnored
            to.delete();
            return from.renameTo(to);
        }

        @Override
        public boolean deleteRecursively(@NonNull File f) {
            return ModelFileRollbackStore.deleteRecursively(f);
        }

        @Override
        public boolean writeSync(@NonNull File f, @NonNull byte[] data) {
            try (FileOutputStream fos = new FileOutputStream(f, false)) {
                fos.write(data);
                fos.flush();
                try {
                    fos.getFD().sync();
                } catch (Exception ignored) {
                }
                return true;
            } catch (Exception e) {
                return false;
            }
        }
    };


    /** 仅供测试注入；传 null 恢复默认（真实文件系统）实现（Task 2.3：转交事务存储域）。 */
    @androidx.annotation.VisibleForTesting
    void setFileOpsForTesting(@Nullable FileOps ops) {
        store.setFileOpsForTesting(ops);
    }

    @NonNull
    private Object dirLock() {
        return FileStoreUtils.dirLockFor(storeDir);
    }

}
