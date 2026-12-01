package com.example.rk3288_opencv;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;
import androidx.annotation.VisibleForTesting;

import java.io.File;
import java.util.Map;

/**
 * native 激活与状态回报桥（Task 2.3 自 FaceModelManager 拆出）。
 *
 * <p>职责边界：把 {@link FaceModelManager.NativeRuntime} 的原始 JSON 响应翻译为受控状态——
 * <ul>
 *   <li>{@link #validateProfile}：{@code loadProfile} 的「已校验/暂存」门禁（不等于加载生效）；</li>
 *   <li>{@link #activateRuntime}：{@code activateRuntime} 的 ok/effective/reason 状态视图与
 *       {@code pending}（Engine 尚未创建）语义；</li>
 *   <li>{@link #bestEffortReactivate}：指针落定失败时把运行态尽量还原到旧 profile；</li>
 *   <li>{@link #nativeStatusOrNull}：状态查询用的 native JSON（失败返回 null，不向 UI 抛错）。</li>
 * </ul>
 * 与 manifest 解析（{@link ModelManifestParser}）、目录事务（{@link ModelFileRollbackStore}）分离。
 * 本类不写日志，也不记录任何模型内容或向量。
 */
final class ModelActivationBridge {

    private final FaceModelManager.NativeRuntime runtime;
    private final File storeDir;
    private final FaceModelManager.Limits limits;

    ModelActivationBridge(@NonNull FaceModelManager.NativeRuntime runtime,
                          @NonNull File storeDir,
                          @NonNull FaceModelManager.Limits limits) {
        this.runtime = runtime;
        this.storeDir = storeDir;
        this.limits = limits;
    }

    /**
     * native manifest 校验/暂存门禁（原 nativeSelfCheck，P1-2 澄清语义）：
     * {@link FaceModelManager.NativeRuntime#loadProfile} <b>只做格式/ABI 校验并暂存</b>，
     * 返回 {@code validated:true}。因此本方法只判「已校验」，<b>绝不</b>把它当作「已加载生效」
     * ——后者由 {@link #activateRuntime} 的 {@code effective}/{@code reason} 决定。
     */
    void validateProfile(@NonNull String manifestJson, @NonNull String currentAbi)
            throws FaceModelManager.ImportFailure {
        String resp;
        try {
            resp = runtime.loadProfile(manifestJson, currentAbi);
        } catch (Throwable t) {
            // native 库缺失/加载失败也按校验失败处理，绝不把坏配置设为当前。
            throw new FaceModelManager.ImportFailure(
                    FaceModelManager.Status.NATIVE_CHECK_FAILED, "native 模型校验不可用");
        }
        if (!isNativeValidated(resp)) {
            throw new FaceModelManager.ImportFailure(
                    FaceModelManager.Status.NATIVE_CHECK_FAILED, "native 模型校验/暂存未通过");
        }
    }

    /**
     * 绑定实时管线并返回结果：把 manifest 与<b>稳定的</b>模型基目录交给 native
     * {@code activateRuntime}，使识别真正生效（否则 Android 端恒 {@code missing_model}，仅预览不识别）。
     *
     * <p>调用时机：目录原子就位之后、激活指针落定<b>之前</b>（#2）。native 侧采用「候选管线先
     * reload、成功才提交替换」，故返回 {@code ok:false} 时旧管线与旧配置均原样保留。
     *
     * <p>{@code ok:true} 表示 native 已接受激活；Engine 尚未创建时会返回 {@code pending:true}
     * （{@code effective:false}），属正常的「稍后补激活」，不算失败。
     */
    @NonNull
    ActivateOutcome activateRuntime(@NonNull String manifestJson, @NonNull File baseDir,
                                    @NonNull String currentAbi) {
        String resp;
        try {
            resp = runtime.activateRuntime(manifestJson, baseDir.getAbsolutePath(), currentAbi,
                    ModelManifestParser.galleryDirPath(storeDir, manifestJson, currentAbi));
        } catch (Throwable t) {
            // native 库缺失/不可用：按激活失败处理（调用方保留旧配置），绝不静默成功。
            return new ActivateOutcome(false, false, "native_unavailable");
        }
        return parseActivateOutcome(resp);
    }

    /**
     * native {@code activateRuntime} 结果的状态视图（仅状态元数据，无模型内容）。
     *
     * <p>生产内部类型：由 FaceModelManager 跨类消费，故**不**标 {@code @VisibleForTesting}
     *（与 FileOps 的注解哲学一致：类型本身是生产内部契约，只有测试注入方法才是测试专用）。
     */
    static final class ActivateOutcome {
        final boolean ok;
        final boolean effective;
        @NonNull final String reason;

        ActivateOutcome(boolean ok, boolean effective, @NonNull String reason) {
            this.ok = ok;
            this.effective = effective;
            this.reason = reason;
        }

        /**
         * 是否接受为激活成功：{@code ok:true} 且（已生效 或 属正常的 {@code pending}
         * 延后激活——Engine 尚未创建时由 nativeInit 补激活）。仅 {@code ok} 为真、
         * 又非 pending 的「未生效」不得视为成功，避免谎报已激活。
         */
        boolean accepted() {
            return ok && (effective || "pending".equals(reason));
        }
    }

    /** 解析 activateRuntime 返回 JSON 的 {@code ok}/{@code effective}/{@code reason}；解析失败即失败。 */
    @NonNull
    static ActivateOutcome parseActivateOutcome(@Nullable String resp) {
        if (resp == null || resp.isEmpty()) {
            return new ActivateOutcome(false, false, "empty_response");
        }
        try {
            Map<String, Object> root = FaceModelManifest.asObject(
                    FaceModelManifest.parseJsonValue(resp));
            if (root == null) {
                return new ActivateOutcome(false, false, "bad_response");
            }
            Boolean ok = FaceModelManifest.asBoolean(root.get("ok"));
            Boolean effective = FaceModelManifest.asBoolean(root.get("effective"));
            String reason = FaceModelManifest.asString(root.get("reason"));
            if (reason == null || reason.isEmpty()) {
                reason = "unknown";
            }
            return new ActivateOutcome(ok != null && ok, effective != null && effective, reason);
        } catch (Exception ex) {
            return new ActivateOutcome(false, false, "bad_response");
        }
    }

    /**
     * best-effort：把实时管线重新绑定到旧激活 profile（仅当旧目录仍完整）。
     * 用于「新 profile 已生效但激活指针落定失败」时，避免内存运行态与磁盘指针不一致。
     * 失败静默：调用方已在上报指针写入失败，此处仅尽量恢复。
     */
    void bestEffortReactivate(@Nullable String previousProfileId, @NonNull String currentAbi) {
        if (previousProfileId == null) {
            return;
        }
        File dir = new File(storeDir, previousProfileId);
        File mf = new File(dir, FaceModelManager.MANIFEST_FILE_NAME);
        if (!dir.isDirectory() || !mf.isFile()) {
            return;
        }
        try {
            String oldManifest = ModelManifestParser.readTextFile(mf, limits.maxManifestBytes);
            runtime.activateRuntime(oldManifest, dir.getAbsolutePath(), currentAbi,
                    ModelManifestParser.galleryDirPath(storeDir, oldManifest, currentAbi));
        } catch (Throwable ignored) {
            // 回滚为尽力而为；失败不影响已上报的失败状态。
        }
    }

    /** 状态查询用 native JSON；native 库未加载/不可用时返回 null（状态仍可用，UI 不崩）。 */
    @Nullable
    String nativeStatusOrNull() {
        try {
            return runtime.getRuntimeStatus();
        } catch (Throwable t) {
            return null;
        }
    }

    /** 解析 native 返回 JSON 的 {@code ok} 字段；解析失败视为失败。 */
    static boolean isNativeOk(@Nullable String resp) {
        if (resp == null || resp.isEmpty()) {
            return false;
        }
        try {
            Map<String, Object> root = FaceModelManifest.asObject(FaceModelManifest.parseJsonValue(resp));
            if (root == null) {
                return false;
            }
            Boolean ok = FaceModelManifest.asBoolean(root.get("ok"));
            return ok != null && ok;
        } catch (Exception ex) {
            return false;
        }
    }

    /**
     * 判定 {@code loadProfile} 的响应是否为「已校验/暂存」：必须 {@code ok==true} 且
     * {@code validated==true}。仅 {@code ok} 为真不足以确认新版契约已生效，故一并严格要求，
     * 防止旧实现（只回 ok、不校验暂存）被误判为通过。
     */
    static boolean isNativeValidated(@Nullable String resp) {
        if (!isNativeOk(resp)) {
            return false;
        }
        try {
            Map<String, Object> root = FaceModelManifest.asObject(FaceModelManifest.parseJsonValue(resp));
            if (root == null) {
                return false;
            }
            Boolean validated = FaceModelManifest.asBoolean(root.get("validated"));
            return validated != null && validated;
        } catch (Exception ex) {
            return false;
        }
    }
}
