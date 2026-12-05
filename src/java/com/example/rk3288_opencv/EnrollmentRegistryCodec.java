package com.example.rk3288_opencv;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;

import com.example.rk3288_opencv.AndroidEnrollmentRepository.Entry;
import com.example.rk3288_opencv.AndroidEnrollmentRepository.Status;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/**
 * 注册表文件编解码、崩溃恢复与原子落盘（Phase E2-3 从 {@link AndroidEnrollmentRepository} 抽出）。
 *
 * <p>职责边界：本类只处理 {@code face_registry_v1.dat} 的文本格式（FREG1/FREG2）、
 * {@code .tmp}/{@code .bak} 副作用恢复与阶段替换；目录锁、平台门禁、模板加解密与结果文案
 * 仍由 {@link AndroidEnrollmentRepository} 门面负责。抽出的目的只是让仓库类不再同时承担
 * 文件格式、崩溃恢复与业务门面三种职责。
 *
 * <p>行为契约保持逐字不变：状态码、错误文案、恢复顺序（先 {@code .tmp} 后 {@code .bak}）、
 * FREG1/FREG2 完整性判据均与原实现一致；任何变化都应先由 {@code AndroidEnrollmentRepositoryTest}
 * 与 {@code RegistryQuarantineRecoveryTest} 变红。
 */
final class EnrollmentRegistryCodec {

    /** 注册表**新版**首行魔数（A8）：第二行为 {@code COUNT N}，其后 N 行六字段记录，末行 {@code END N}。 */
    private static final String REGISTRY_MAGIC_V2 = "FREG2";

    /** 注册表**旧版**首行魔数：仅有魔数 + 若干六字段行、无条目数与结束标记。 */
    private static final String REGISTRY_MAGIC_V1 = "FREG1";

    /** FREG2 第二行前缀：{@code COUNT <N>}，声明数据行条数。 */
    private static final String COUNT_PREFIX = "COUNT";

    /** FREG2 末行前缀：{@code END <N>}，与 COUNT 相同，作为结束标记与尾数校验。 */
    private static final String END_PREFIX = "END";

    /** 合法条目字段数：hex(userId) mv sv templateFileSize templateFileSha256Hex createdAtMs。 */
    private static final int REGISTRY_FIELD_COUNT = 6;

    private EnrollmentRegistryCodec() {
    }

    /**
     * 注册表解析快照（字段语义与仓库门面原实现一致；仅 {@code status == OK} 时
     * authoritative/formatVersion/complete 才有意义）。
     */
    static final class Snapshot {
        final Status status;
        final List<Entry> entries;
        /** 解析时跳过的损坏行数；头部损坏时为 0。 */
        final int skippedLineCount;
        final String message;

        boolean authoritative = true;
        int formatVersion = 0;
        boolean complete = false;

        Snapshot(Status status, List<Entry> entries,
                 int skippedLineCount, String message) {
            this.status = status;
            this.entries = entries;
            this.skippedLineCount = skippedLineCount;
            this.message = message;
        }
    }

    /**
     * 读取注册表；主文件缺失或不可解析时按「先未消费的 {@code .tmp}、后 {@code .bak}」
     * 尝试恢复（完整 FREG2 可提升为主文件；旧版/不完整副本只读查看）。
     *
     * @param dst 注册表主文件
     */
    @NonNull
    static Snapshot load(@NonNull File dst) {
        File bak = backupFileFor(dst);

        if (!dst.exists()) {
            // 崩溃窗口「模板已落盘（add）→ 注册表 dst→bak 已完成 → tmp→dst 未完成」下，
            // 最新的条目集在 .tmp 里，而 .bak 是缺该行的旧集。
            Snapshot recovered = recoverFromSidecar(dst, "缺失");
            if (recovered != null) {
                return recovered;
            }
            // 区分「真正首次安装」与「存在不可用副本」：后者绝不能伪装成首次空库。
            File tmp = tmpFileFor(dst);
            File unusable = firstRegularFile(tmp, bak);
            if (unusable != null) {
                Snapshot parsed = parseRegistryFile(unusable);
                if (parsed.status == Status.OK) {
                    Snapshot copy = new Snapshot(Status.OK, parsed.entries,
                            parsed.skippedLineCount,
                            parsed.message.isEmpty()
                                    ? "注册表主文件缺失，仅剩不可用副本；仅供查看、不参与判重"
                                    : "注册表主文件缺失，仅剩不可用副本（" + parsed.message + "）；仅供查看、不参与判重");
                    copy.authoritative = false;
                    copy.formatVersion = parsed.formatVersion;
                    copy.complete = false;
                    return copy;
                }
                return parsed;
            }
            // 真正首次无表无副产物的空库：合法，且判重门放行。
            Snapshot none = new Snapshot(Status.OK, new ArrayList<Entry>(), 0, "");
            none.authoritative = false;
            none.complete = true;
            return none;
        }

        Snapshot snap = parseRegistryFile(dst);
        if (snap.status != Status.OK) {
            // 主文件不可解析（头损坏 / 整体不可读）时，若仍有可解析的 .tmp/.bak，优先自愈。
            String mainState = (snap.status == Status.CORRUPTED) ? "头损坏" : "不可读";
            Snapshot recovered = recoverFromSidecar(dst, mainState);
            if (recovered != null) {
                return recovered;
            }
        }
        return snap;
    }

    /**
     * 主文件不可用（缺失 / 不可解析）时读取副产品：先尝试采用完整 FREG2（可提升），
     * 否则退化为只读查看首个可解析副本。
     */
    @Nullable
    private static Snapshot recoverFromSidecar(@NonNull File dst, @NonNull String mainState) {
        boolean canPromote = !dst.exists();
        File tmp = tmpFileFor(dst);
        File bak = backupFileFor(dst);

        // 第一轮：仅完整 FREG2 副本可被自动采用，并在主文件缺失时提升为主文件。
        Snapshot adopted = adoptCompleteFreg2(tmp, dst, canPromote, "未消费的 .tmp", mainState);
        if (adopted != null) {
            return adopted;
        }
        adopted = adoptCompleteFreg2(bak, dst, canPromote, "备份", mainState);
        if (adopted != null) {
            return adopted;
        }

        // 第二轮：无可采用的完整 FREG2 副本时，退化为只读查看首个可解析副本。
        Snapshot view = viewOnlySidecar(tmp, mainState, "未消费的 .tmp");
        if (view != null) {
            return view;
        }
        return viewOnlySidecar(bak, mainState, "备份");
    }

    @Nullable
    private static Snapshot adoptCompleteFreg2(@NonNull File sidecar, @NonNull File dst,
                                               boolean canPromote, @NonNull String label,
                                               @NonNull String mainState) {
        if (!sidecar.isFile()) {
            return null;
        }
        Snapshot parsed = parseRegistryFile(sidecar);
        if (parsed.status != Status.OK || parsed.formatVersion != 2 || !parsed.complete) {
            return null;
        }
        boolean promoted = canPromote && FileStoreUtils.renameQuietly(sidecar, dst);
        Snapshot recovered = new Snapshot(Status.OK, parsed.entries,
                parsed.skippedLineCount,
                promoted ? ("已从" + label + "恢复注册表（含最新条目）")
                        : ("注册表主文件" + mainState + "，已从" + label + "读取（含最新条目）"));
        recovered.authoritative = false;
        recovered.formatVersion = parsed.formatVersion;
        recovered.complete = true;
        return recovered;
    }

    @Nullable
    private static Snapshot viewOnlySidecar(@NonNull File sidecar, @NonNull String mainState,
                                            @NonNull String label) {
        if (!sidecar.isFile()) {
            return null;
        }
        Snapshot parsed = parseRegistryFile(sidecar);
        if (parsed.status != Status.OK) {
            return null;
        }
        Snapshot view = new Snapshot(Status.OK, parsed.entries,
                parsed.skippedLineCount,
                "注册表主文件" + mainState + "，已从" + label + "读取（仅供查看，不参与判重）");
        view.authoritative = false;
        view.formatVersion = parsed.formatVersion;
        view.complete = false;
        return view;
    }

    @Nullable
    private static File firstRegularFile(@NonNull File a, @NonNull File b) {
        if (a.isFile()) {
            return a;
        }
        return b.isFile() ? b : null;
    }

    @NonNull
    private static Snapshot parseRegistryFile(@NonNull File f) {
        List<String> lines = new ArrayList<>();
        try (BufferedReader r = new BufferedReader(
                new InputStreamReader(new FileInputStream(f), StandardCharsets.UTF_8))) {
            String line;
            while ((line = r.readLine()) != null) {
                lines.add(line);
            }
        } catch (Exception ex) {
            return new Snapshot(Status.IO_ERROR, new ArrayList<Entry>(),
                    0, "注册表读取失败");
        }
        if (lines.isEmpty()) {
            return new Snapshot(Status.CORRUPTED, new ArrayList<Entry>(),
                    0, "注册表头损坏");
        }
        String magic = lines.get(0).trim();
        if (REGISTRY_MAGIC_V2.equals(magic)) {
            return parseRegistryV2(lines);
        }
        if (REGISTRY_MAGIC_V1.equals(magic)) {
            return parseRegistryV1Legacy(lines);
        }
        return new Snapshot(Status.CORRUPTED, new ArrayList<Entry>(),
                0, "注册表头损坏");
    }

    @NonNull
    private static Snapshot parseRegistryV1Legacy(@NonNull List<String> lines) {
        List<Entry> out = new ArrayList<>();
        int skipped = 0;
        for (int i = 1; i < lines.size(); i++) {
            String line = lines.get(i).trim();
            if (line.isEmpty()) {
                continue;
            }
            Entry parsed = parseEntry(line);
            if (parsed == null) {
                skipped++;
                continue;
            }
            out.add(parsed);
        }
        String msg = (skipped == 0) ? "" : ("注册表有 " + skipped + " 行损坏，已跳过");
        Snapshot snap = new Snapshot(Status.OK, out, skipped, msg);
        snap.authoritative = (skipped == 0);
        snap.formatVersion = 1;
        snap.complete = (skipped == 0);
        return snap;
    }

    @NonNull
    private static Snapshot parseRegistryV2(@NonNull List<String> lines) {
        List<Entry> out = new ArrayList<>();
        int skipped = 0;
        Long declared = (lines.size() > 1) ? parseCountField(lines.get(1).trim(), COUNT_PREFIX) : null;

        if (declared == null) {
            for (int i = 1; i < lines.size(); i++) {
                String line = lines.get(i).trim();
                if (line.isEmpty()) {
                    continue;
                }
                Entry parsed = parseEntry(line);
                if (parsed == null) {
                    skipped++;
                    continue;
                }
                out.add(parsed);
            }
            Snapshot snap = new Snapshot(Status.OK, out, skipped, "注册表 COUNT 行缺失或非法");
            snap.authoritative = false;
            snap.formatVersion = 2;
            snap.complete = false;
            return snap;
        }

        long n = declared;
        int nInt = (n <= Integer.MAX_VALUE) ? (int) n : -1;
        final int dataStart = 2;
        boolean dup = false;
        java.util.HashSet<String> seenIds = new java.util.HashSet<>();
        if (nInt >= 0) {
            for (int i = 0; i < nInt && dataStart + i < lines.size(); i++) {
                String line = lines.get(dataStart + i).trim();
                if (line.isEmpty()) {
                    skipped++;
                    continue;
                }
                Entry parsed = parseEntry(line);
                if (parsed == null) {
                    skipped++;
                    continue;
                }
                if (!seenIds.add(parsed.userId)) {
                    dup = true;
                    skipped++;
                    continue;
                }
                out.add(parsed);
            }
        }

        boolean sizeOk = nInt >= 0 && lines.size() == (2L + nInt + 1L);
        boolean endOk = false;
        long endIndex = (long) dataStart + nInt;
        if (nInt >= 0 && endIndex < lines.size()) {
            Long endN = parseCountField(lines.get((int) endIndex).trim(), END_PREFIX);
            endOk = (endN != null && endN == n);
        }
        if (nInt >= 0) {
            for (long i = endIndex + 1; i < lines.size(); i++) {
                if (!lines.get((int) i).trim().isEmpty()) {
                    skipped++;
                }
            }
        }

        boolean complete = nInt >= 0 && sizeOk && endOk && (skipped == 0) && !dup;
        String msg = complete ? "" : describeV2Incomplete(sizeOk, endOk, dup, skipped);
        Snapshot snap = new Snapshot(Status.OK, out, skipped, msg);
        snap.authoritative = complete;
        snap.formatVersion = 2;
        snap.complete = complete;
        return snap;
    }

    @Nullable
    private static Long parseCountField(@NonNull String line, @NonNull String prefix) {
        String[] t = line.split("\\s+");
        if (t.length != 2 || !prefix.equals(t[0])) {
            return null;
        }
        try {
            long v = Long.parseLong(t[1]);
            return (v < 0) ? null : v;
        } catch (Exception ex) {
            return null;
        }
    }

    @NonNull
    private static String describeV2Incomplete(boolean sizeOk, boolean endOk, boolean dup, int skipped) {
        StringBuilder sb = new StringBuilder("注册表枚举不完整");
        List<String> reasons = new ArrayList<>();
        if (!sizeOk) {
            reasons.add("数据行数与 COUNT 不符或缺少 END/存在额外记录");
        }
        if (!endOk) {
            reasons.add("END 标记缺失或与 COUNT 不一致");
        }
        if (dup) {
            reasons.add("存在重复 userId");
        }
        if (skipped > 0) {
            reasons.add("有 " + skipped + " 行无法解析");
        }
        if (!reasons.isEmpty()) {
            sb.append("：").append(String.join("、", reasons));
        }
        return sb.toString();
    }

    @Nullable
    private static Entry parseEntry(@NonNull String line) {
        String[] t = line.split("\\s+");
        if (t.length != REGISTRY_FIELD_COUNT) {
            return null;
        }
        try {
            String userId = new String(hexToBytes(t[0]), StandardCharsets.UTF_8);
            int mv = Integer.parseInt(t[1]);
            int sv = Integer.parseInt(t[2]);
            long size = Long.parseLong(t[3]);
            String sha = t[4];
            long created = Long.parseLong(t[5]);
            if (userId.isEmpty() || size < 0 || sha.length() != 64) {
                return null;
            }
            return new Entry(userId, mv, sv, size, sha, created);
        } catch (Exception ex) {
            return null;
        }
    }

    /** 注册表备份文件（与主文件同目录）；崩溃恢复依赖该命名。 */
    @NonNull
    static File backupFileFor(@NonNull File registryFile) {
        return new File(registryFile.getParentFile(), registryFile.getName() + ".bak");
    }

    /** 注册表**未消费的临时文件**（与主文件同目录）；恢复与落盘必须用同一命名。 */
    @NonNull
    static File tmpFileFor(@NonNull File registryFile) {
        return new File(registryFile.getParentFile(), registryFile.getName() + ".tmp");
    }

    /**
     * 原子落盘注册表：临时文件 + 阶段替换。
     *
     * <p>阶段顺序（P1-3 崩溃安全）：恢复基线 → 写 tmp + fsync → dst→bak → tmp→dst → 清理 bak。
     * 任一阶段失败都保留可恢复状态；恢复基线仅接受完整 FREG2 备份。
     */
    @NonNull
    static Status persist(@NonNull File dst, @NonNull List<Entry> entries) {
        File parent = dst.getParentFile();
        if (parent != null && !parent.exists() && !parent.mkdirs()) {
            return Status.IO_ERROR;
        }
        File bak = backupFileFor(dst);

        // 阶段 1：恢复上次崩溃遗留的「主文件缺失 + 备份存在」，确立本轮可回滚基线。
        if (!dst.exists() && bak.isFile()) {
            Snapshot bakSnap = parseRegistryFile(bak);
            if (!(bakSnap.status == Status.OK && bakSnap.formatVersion == 2 && bakSnap.complete)) {
                return Status.IO_ERROR;
            }
            if (!FileStoreUtils.renameQuietly(bak, dst)) {
                return Status.IO_ERROR;
            }
        }

        File tmp = tmpFileFor(dst);
        int count = entries.size();
        StringBuilder sb = new StringBuilder();
        sb.append(REGISTRY_MAGIC_V2).append('\n');
        sb.append(COUNT_PREFIX).append(' ').append(count).append('\n');
        for (Entry e : entries) {
            // userId 以可逆 hex 编码落盘（非哈希）：list 预览需要展示标识，见仓库类 javadoc 取舍说明。
            sb.append(toHex(e.userId.getBytes(StandardCharsets.UTF_8))).append(' ')
                    .append(e.modelVersion).append(' ')
                    .append(e.templateSchemaVersion).append(' ')
                    .append(e.templateFileSize).append(' ')
                    .append(e.templateFileSha256Hex).append(' ')
                    .append(e.createdAtMs).append('\n');
        }
        sb.append(END_PREFIX).append(' ').append(count).append('\n');

        // 阶段 2：写 tmp 并 fsync，确保内容先落盘再谈替换。
        try (FileOutputStream fos = new FileOutputStream(tmp, false)) {
            fos.write(sb.toString().getBytes(StandardCharsets.UTF_8));
            fos.flush();
            try {
                fos.getFD().sync();
            } catch (Exception ignored) {
            }
        } catch (Exception ex) {
            tmp.delete();
            return Status.IO_ERROR;
        }

        // 阶段 3：dst -> bak。此阶段后崩溃可由 load 恢复。
        if (dst.exists()) {
            if (bak.exists() && !bak.delete()) {
                tmp.delete();
                return Status.IO_ERROR;
            }
            if (!dst.renameTo(bak)) {
                tmp.delete();
                return Status.ATOMIC_RENAME_FAILED;
            }
        }
        // 阶段 4：tmp -> dst。失败则把旧备份回滚为主文件，保证不丢索引。
        if (!tmp.renameTo(dst)) {
            if (bak.exists()) {
                bak.renameTo(dst);
            }
            tmp.delete();
            return Status.ATOMIC_RENAME_FAILED;
        }
        // 阶段 5：新主文件已就位，才允许清理旧备份。
        if (bak.exists()) {
            bak.delete();
        }
        return Status.OK;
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

    @NonNull
    private static byte[] hexToBytes(@NonNull String hex) {
        if ((hex.length() & 1) != 0) {
            throw new IllegalArgumentException("hex 长度非法");
        }
        byte[] out = new byte[hex.length() / 2];
        for (int i = 0; i < out.length; i++) {
            int hi = Character.digit(hex.charAt(i * 2), 16);
            int lo = Character.digit(hex.charAt(i * 2 + 1), 16);
            if (hi < 0 || lo < 0) {
                throw new IllegalArgumentException("hex 字符非法");
            }
            out[i] = (byte) ((hi << 4) | lo);
        }
        return out;
    }
}
