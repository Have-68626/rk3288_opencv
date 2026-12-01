package com.example.rk3288_opencv;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;

/**
 * 模型清单（manifest）解析与文件级校验（Task 2.3 自 FaceModelManager 拆出）。
 *
 * <p>职责边界：只处理「manifest 文本 / 模型文件」这一层——
 * <ul>
 *   <li>{@link #validate}：schemaVersion/ABI/路径/sha256 格式校验 + 保留目录名判定；</li>
 *   <li>{@link #verifyModelFiles}：模型文件存在性、Git LFS pointer 与 SHA-256 引脚核对；</li>
 *   <li>{@link #readTextFile}/{@link #sha256Hex}/{@link #isLfsPointer}/{@link #isContained}：
 *       纯文件读取与校验工具；</li>
 *   <li>{@link #galleryDirPath}：由 manifest 的 templateSpaceId 推导 gallery 契约目录。</li>
 * </ul>
 * 与事务/回滚、native 激活无关（分别见 {@link ModelFileRollbackStore} / {@link ModelActivationBridge}）。
 * 本类不写任何日志；错误消息只含状态码语义与相对文件名。
 */
final class ModelManifestParser {

    private ModelManifestParser() {
    }

    /** manifest → 已校验 profile；失败抛出带对外状态码的受控失败。 */
    @NonNull
    static FaceModelManifest.Profile validate(@NonNull String manifestJson, @NonNull String currentAbi)
            throws FaceModelManager.ImportFailure {
        FaceModelManifest.ParseResult pr = FaceModelManifest.parse(manifestJson, currentAbi);
        if (!pr.isOk()) {
            // 仅将 ABI 不匹配单独暴露；其余按 manifest 非法处理。
            if (pr.status == FaceModelManifest.Status.ABI_MISMATCH) {
                throw new FaceModelManager.ImportFailure(FaceModelManager.Status.ABI_MISMATCH, pr.message);
            }
            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.MANIFEST_INVALID, pr.message);
        }
        if (!FaceModelManifest.isSafeDirName(pr.profile.profileId)
                || isReservedProfileId(pr.profile.profileId)) {
            throw new FaceModelManager.ImportFailure(
                    FaceModelManager.Status.MANIFEST_INVALID, "profileId 不能作为目录名");
        }
        return pr.profile;
    }

    /**
     * 保留目录名判定：profileId 会作为 {@code storeDir} 下的子目录名，必须避开
     * 激活指针文件（{@code active_profile}）与所有以 {@code .} 开头的内部过渡目录
     * （{@code .tmp_*} / {@code .bak_*}），否则会与指针/临时目录互相覆盖。
     */
    static boolean isReservedProfileId(@NonNull String id) {
        return !FaceModelManifest.isSafeDirName(id)
                || id.startsWith(".")
                || FaceModelManager.ACTIVE_POINTER_FILE.equals(id);
    }

    /** 逐个模型文件核对：存在、非 LFS pointer、SHA-256 与引脚一致；路径必须留在基目录内。 */
    static void verifyModelFiles(@NonNull File baseDir, @NonNull FaceModelManifest.Profile profile)
            throws FaceModelManager.ImportFailure {
        for (FaceModelManifest.Entry e : profile.allEntries()) {
            File f = new File(baseDir, e.relativePath);
            // 二次防御：manifest 路径已过 isSafeRelativePath，这里再用 canonical 兜底包含性。
            if (!isContained(baseDir, f)) {
                throw new FaceModelManager.ImportFailure(FaceModelManager.Status.MANIFEST_INVALID,
                        "模型路径逃出基目录：" + e.relativePath);
            }
            if (!f.isFile()) {
                throw new FaceModelManager.ImportFailure(FaceModelManager.Status.MISSING_MODEL_FILE,
                        "缺失模型文件：" + e.relativePath);
            }
            if (isLfsPointer(f)) {
                throw new FaceModelManager.ImportFailure(FaceModelManager.Status.MISSING_MODEL_FILE,
                        "模型文件是 Git LFS pointer（未拉取）：" + e.relativePath);
            }
            if (!e.sha256.isEmpty()) {
                String actual = sha256Hex(f);
                if (actual == null || !actual.equalsIgnoreCase(e.sha256)) {
                    throw new FaceModelManager.ImportFailure(FaceModelManager.Status.SHA256_MISMATCH,
                            "SHA-256 不匹配：" + e.relativePath);
                }
            }
        }
    }

    /**
     * gallery 目录绝对路径（仅作契约位传入；当前图库来自内存注册，native 侧不读该目录）。
     */
    @NonNull
    static String galleryDirPath(@NonNull File storeDir, @NonNull String manifest, @NonNull String abi) {
        File parent = storeDir.getParentFile();
        File dir = new File(parent != null ? parent : storeDir, FaceModelManager.GALLERY_DIR_NAME);
        FaceModelManifest.ParseResult parsed = FaceModelManifest.parse(manifest, abi);
        if (!parsed.isOk()) throw new IllegalArgumentException("模型配置无效，无法选择人员库");
        String space = parsed.profile.templateSpaceId;
        return (space.isEmpty() ? dir : new File(new File(dir, "spaces"), space)).getAbsolutePath();
    }

    /** canonical 路径包含性判断：{@code child} 必须位于 {@code parent} 之内。 */
    static boolean isContained(@NonNull File parent, @NonNull File child) {
        try {
            String p = parent.getCanonicalPath();
            String c = child.getCanonicalPath();
            return c.equals(p) || c.startsWith(p + File.separator);
        } catch (IOException ex) {
            return false;
        }
    }

    /** 是否为 Git LFS pointer 文本（前 512 字节的 ASCII 头）。 */
    static boolean isLfsPointer(@NonNull File f) {
        try (FileInputStream in = new FileInputStream(f)) {
            byte[] head = new byte[512];
            int got = in.read(head);
            String s = new String(head, 0, Math.max(got, 0), StandardCharsets.US_ASCII);
            return s.contains(FaceModelManager.LFS_MARKER);
        } catch (Exception ex) {
            return false;
        }
    }

    /** 流式计算文件 SHA-256（小写 hex）；失败返回 null。 */
    @Nullable
    static String sha256Hex(@NonNull File f) {
        try (FileInputStream in = new FileInputStream(f)) {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] buf = new byte[1 << 20];
            int n;
            while ((n = in.read(buf)) > 0) {
                md.update(buf, 0, n);
            }
            return toHex(md.digest());
        } catch (Exception ex) {
            return null;
        }
    }

    /** 读取文本文件（带字节上限）；超限或 IO 失败抛出带状态码的受控失败。 */
    @NonNull
    static String readTextFile(@NonNull File f, long maxBytes) throws FaceModelManager.ImportFailure {
        if (f.length() > maxBytes) {
            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.TOO_LARGE,
                    "文件过大：" + f.getName());
        }
        try (FileInputStream in = new FileInputStream(f)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            long total = 0;
            int n;
            while ((n = in.read(buf)) > 0) {
                total += n;
                if (total > maxBytes) {
                    throw new FaceModelManager.ImportFailure(FaceModelManager.Status.TOO_LARGE,
                            "文件过大：" + f.getName());
                }
                out.write(buf, 0, n);
            }
            return new String(out.toByteArray(), StandardCharsets.UTF_8);
        } catch (IOException ex) {
            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.IO_ERROR,
                    "文件读取失败：" + f.getName());
        }
    }

    private static final char[] HEX = "0123456789abcdef".toCharArray();

    @NonNull
    private static String toHex(@NonNull byte[] bytes) {
        char[] out = new char[bytes.length * 2];
        for (int i = 0; i < bytes.length; i++) {
            int v = bytes[i] & 0xFF;
            out[i * 2] = HEX[v >>> 4];
            out[i * 2 + 1] = HEX[v & 0x0F];
        }
        return new String(out);
    }
}
