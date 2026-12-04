package com.example.rk3288_opencv;

import androidx.annotation.NonNull;
import androidx.annotation.Nullable;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * 目录暂存与事务回滚存储（Task 2.3 自 FaceModelManager 拆出）。
 *
 * <p>职责边界：ZIP 安全解压、manifest 定位、目录原子替换（target/.bak）、事务记录
 * （.txn_&lt;id&gt; + 提交代次）、提交见证（.commit_&lt;id&gt;）、激活指针（active_profile）原子写与
 * 崩溃恢复、回滚意图标记（.rollback_&lt;id&gt;）以及垃圾临时目录清扫。
 *
 * <p>线程约定：全部方法**必须在 FaceModelManager 的 dirLock() 临界区内调用**（与原实现一致）；
 * 本类不再取锁，以免与调用方的锁语义分叉。破坏性文件操作统一经 {@link FaceModelManager.FileOps}
 * 实例接缝（测试可注入），生产默认实现为 {@code FaceModelManager.DEFAULT_FILE_OPS}。
 *
 * <p>安全红线：不写日志，错误消息只含状态码语义与相对文件名。
 */
final class ModelFileRollbackStore {

    @NonNull private final File storeDir;
    @NonNull private final FaceModelManager.Limits limits;
    /** 破坏性文件操作（删除 / 改名 / 写盘）的实例级注入点；语义与拆分前逐条一致。 */
    FaceModelManager.FileOps fileOps;

    ModelFileRollbackStore(@NonNull File storeDir, @NonNull FaceModelManager.Limits limits,
                           @NonNull FaceModelManager.FileOps fileOps) {
        this.storeDir = storeDir;
        this.limits = limits;
        this.fileOps = fileOps;
    }

    /** 仅供测试注入；传 null 恢复默认（真实文件系统）实现。 */
    void setFileOpsForTesting(@Nullable FaceModelManager.FileOps ops) {
        fileOps = (ops != null) ? ops : FaceModelManager.DEFAULT_FILE_OPS;
    }

    /** 某个 profileId 的落盘目录（不保证存在）。 */
    @NonNull
    File profileDir(@NonNull String profileId) {
        return new File(storeDir, profileId);
    }

    /** 以 committed=true 改写事务记录（importZip 提交点后的收尾；类型封装在本类内部）。 */
    boolean writeTxnCommitted(@NonNull String profileId, boolean hadOld,
                              @Nullable String prevActive, @NonNull String txnId) {
        return writeTxn(new DirTxn(profileId, hadOld, prevActive, txnId, true));
    }

    // ---------------- 解压 ----------------

    void extractZip(@NonNull InputStream in, @NonNull File tmpDir) throws FaceModelManager.ImportFailure {
        int fileCount = 0;
        long total = 0;
        byte[] buf = new byte[64 * 1024];
        try (ZipInputStream zis = new ZipInputStream(in)) {
            ZipEntry entry;
            while ((entry = zis.getNextEntry()) != null) {
                String name = entry.getName();
                // Zip Slip：ZIP 规范用 '/'，出现 '\' 视为路径穿越企图；绝对路径/盘符/.. 一律拒绝。
                // 目录条目同样必须先过路径校验再 continue，避免名为 "../evil/" 的目录条目绕过校验。
                if (name == null || name.isEmpty() || name.indexOf('\\') >= 0
                        || !FaceModelManifest.isSafeRelativePath(name)) {
                    throw new FaceModelManager.ImportFailure(FaceModelManager.Status.ZIP_SLIP, "ZIP 含非法路径条目");
                }
                if (entry.isDirectory()) {
                    continue;
                }
                fileCount++;
                if (fileCount > limits.maxFileCount) {
                    throw new FaceModelManager.ImportFailure(FaceModelManager.Status.TOO_MANY_FILES,
                            "ZIP 文件数超过上限 " + limits.maxFileCount);
                }
                File dst = new File(tmpDir, name);
                // 包含性兜底：即使上面的语义校验被绕过，canonical 路径也必须在临时目录内。
                if (!ModelManifestParser.isContained(tmpDir, dst)) {
                    throw new FaceModelManager.ImportFailure(FaceModelManager.Status.ZIP_SLIP, "ZIP 条目逃出临时目录");
                }
                File parent = dst.getParentFile();
                if (parent != null && !parent.exists() && !parent.mkdirs()) {
                    throw new FaceModelManager.ImportFailure(FaceModelManager.Status.IO_ERROR, "无法创建解压目录");
                }
                long entryBytes = 0;
                try (FileOutputStream fos = new FileOutputStream(dst, false)) {
                    int n;
                    while ((n = zis.read(buf)) > 0) {
                        entryBytes += n;
                        total += n;
                        if (total > limits.maxTotalBytes) {
                            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.TOO_LARGE,
                                    "解压总大小超过上限 " + limits.maxTotalBytes + " 字节");
                        }
                        fos.write(buf, 0, n);
                    }
                }
                if (FaceModelManager.MANIFEST_FILE_NAME.equals(dst.getName()) && entryBytes > limits.maxManifestBytes) {
                    throw new FaceModelManager.ImportFailure(FaceModelManager.Status.TOO_LARGE, "manifest.json 过大");
                }
            }
        } catch (IOException ex) {
            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.IO_ERROR, "ZIP 解压失败");
        }
    }

    /** 在临时目录内唯一定位 manifest.json；0 个 → MISSING_MANIFEST，多个 → MANIFEST_INVALID。 */
    @NonNull
    File locateSingleManifest(@NonNull File root) throws FaceModelManager.ImportFailure {
        List<File> found = new ArrayList<>();
        collectManifests(root, found);
        if (found.isEmpty()) {
            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.MISSING_MANIFEST, "ZIP 内未找到 " + FaceModelManager.MANIFEST_FILE_NAME);
        }
        if (found.size() > 1) {
            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.MANIFEST_INVALID, "ZIP 内存在多个 " + FaceModelManager.MANIFEST_FILE_NAME);
        }
        return found.get(0);
    }

    static void collectManifests(@NonNull File dir, @NonNull List<File> out) {
        File[] children = dir.listFiles();
        if (children == null) {
            return;
        }
        for (File c : children) {
            if (c.isDirectory()) {
                collectManifests(c, out);
            } else if (FaceModelManager.MANIFEST_FILE_NAME.equals(c.getName())) {
                out.add(c);
            }
        }
    }

    // ---------------- 原子启用 ----------------

    /**
     * 目录原子替换：把已验证的 {@code base} 目录 rename 为 {@code <storeDir>/<profileId>}。
     *
     * <p>本方法<b>不</b>写激活指针（#2：只有实时管线激活成功才落定指针）；旧目录先 rename 为
     * {@code .bak_<profileId>} 并保留在句柄中，供指针落定成功时清理、失败时回滚。
     *
     * <p>#3 崩溃恢复：若检测到上次替换在「target→bak 之后、base→target 之前」崩溃
     * （target 缺失但 {@code .bak_<id>} 存在），先把备份恢复回 target；恢复失败即中止，
     * 绝不删除唯一完整副本。
     */
    @NonNull
    ProfileSwap swapInProfileDirs(@NonNull File base, @NonNull String profileId,
                                          @Nullable String prevActive)
            throws FaceModelManager.ImportFailure {
        File target = profileDir(profileId);
        File bak = bakDirOf(profileId);
        // 先了结上一次未完成的回滚（第五轮审查 A3' γ5）：若残留 .rollback_<id> 意图标记，下面的
        // deleteRecursivelyQuietly(bak) 会先删掉**旧模型备份**，而 target 仍是那个激活失败的新包
        // ——旧模型就此永久丢失。此调用同时覆盖崩溃窗口（target 缺失 + bak 存在）现场。
        recoverProfileDirIfNeeded(profileId);
        if (!target.exists() && bak.exists()) {
            // 崩溃恢复：旧目录是唯一完整副本，恢复失败不能继续（否则下一步会删掉它）。
            if (!fileOps.rename(bak, target)) {
                throw new FaceModelManager.ImportFailure(FaceModelManager.Status.ATOMIC_RENAME_FAILED,
                        "检测到上次替换残留（" + bak.getName() + "），恢复失败，已中止以保留旧配置");
            }
        }
        deleteRecursivelyQuietly(bak);
        if (bak.exists()) {
            // **写事务记录之前**必须保证 bak 已不存在（A1-P2②/A2-Med2）：否则下面的 target→bak 会因
            // 目标已存在而失败，而那条已写入的 in_progress 记录会让恢复把「游离的陈旧 bak」误判为
            // 「本次移开的旧目录」→ **静默回滚掉一次已提交的更新**。守住这条不变量后，
            // 「in_progress + bak 在」恒等于「本次替换已把旧目录移开」，状态推导才成立。
            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.ATOMIC_RENAME_FAILED,
                    "上次替换的备份无法清理（" + bak.getName() + "），已中止以保留现有配置");
        }
        boolean hadOld = target.exists();

        // 事务记录（Codex 要求 1）：**破坏性改名前**可靠落 in_progress；写不进去就绝不动手，
        // 旧配置保持原位。记录里的 hadOld + 原激活指针供恢复时「退旧」使用，txnId 则是提交证据
        // ——它在提交点被盖进激活指针，使恢复能区分「未提交」与「已提交但 committing 改写失败」。
        String txnId = newTxnId();
        if (!writeTxn(new DirTxn(profileId, hadOld, prevActive, txnId, false))) {
            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.ATOMIC_RENAME_FAILED,
                    "无法记录目录替换事务，已中止以保留旧配置（未做任何破坏性改动）");
        }

        if (hadOld && !fileOps.rename(target, bak)) {
            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.ATOMIC_RENAME_FAILED, "旧配置目录无法移开");
        }
        boolean moved = fileOps.rename(base, target);
        if (!moved) {
            // 回滚失败必须显式上报，绝不静默：否则旧目录仅以 .bak_<id> 滞留、指针悬空。
            boolean restored = !hadOld || fileOps.rename(bak, target);
            if (!restored) {
                throw new FaceModelManager.ImportFailure(FaceModelManager.Status.ATOMIC_RENAME_FAILED,
                        "临时目录无法原子重命名，且旧配置恢复失败（旧目录滞留于 " + bak.getName() + "）");
            }
            // 已就地还原到替换前状态 → 事务了结（否则残留记录会让 buildStatus 误报「事务未完成」）。
            finishTxn(profileId);
            throw new FaceModelManager.ImportFailure(FaceModelManager.Status.ATOMIC_RENAME_FAILED, "临时目录无法原子重命名");
        }
        // 替换已成功落定：目录语义完全由本 swap 承担，此前遗留的回滚意图标记随之失效，必须清除，
        // 否则 buildStatus 会因残留标记把本次新配置误判为「回滚未完成」而报 ERROR。
        clearRollbackMarker(profileId);
        return new ProfileSwap(target, bak, hadOld, profileId, txnId);
    }

    /** 目录替换句柄：记录旧目录备份，供激活指针落定成功时清理、失败时回滚。 */
    static final class ProfileSwap {
        final File target;
        final File bak;
        final boolean hadOld;
        /** 本次替换的 profileId——回滚写入意图标记时需要（target/bak 名称已被改写，不能反推）。 */
        final String profileId;
        /**
         * 本次替换的**提交代次**：与 in_progress 记录里写的是同一个值，提交点由
         * {@code persistActive(profileId, txnId)} 盖进激活指针。回滚/清理路径不需要它，
         * 但 importZip 的两个后续步骤（落定指针、改写 committed 记录）都必须复用它——
         * 重新生成一个会让「指针代次 == 记录代次」这条提交证据失效。
         */
        final String txnId;

        ProfileSwap(File target, File bak, boolean hadOld, String profileId, String txnId) {
            this.target = target;
            this.bak = bak;
            this.hadOld = hadOld;
            this.profileId = profileId;
            this.txnId = txnId;
        }
    }

    /** 回滚结局：区分「已还原」「失败但已记录可恢复意图」「失败且无法自动恢复」。 */
    enum RollbackOutcome { RESTORED, FAILED_RECORDED, FAILED_UNRECORDED }

    /**
     * 目录回滚：删除激活失败的新目录，并把旧目录（{@code .bak_<id>}）还原就位。
     *
     * <p><b>意图标记是「尽力而为」，不是「前置条件」</b>（第六轮双代理审计 A1-P2 / A2-High 纠正）：
     * 早先的实现「标记写不成功就不动手」，结果是**更差**——枚举「标记写失败」前提下的组合：
     * <ul>
     *   <li>删除成功 + 改名成功：照旧做能把旧模型**真正还原**（本实现）；停手则 target 仍是那个
     *       激活失败的新包，且无标记 → 状态报 ready(新包)、旧模型滞留 .bak（**更差**）。</li>
     *   <li>删除成功 + 改名失败：照旧做会留下「target 缺失」→ 崩溃窗口恢复能还原旧模型（**更差**）。</li>
     *   <li>删除失败：两者结局相同（target + bak 并存）。</li>
     * </ul>
     * 即「停手」把可自动还原的两种组合一并牺牲，却并未换来任何改善；而它想避免的
     * 「target 在 + bak 在 + 无标记」现场，恰恰是「什么都不做」的必然结果。
     * 故标记只用于**失败后能否由启动恢复兜底**，不得成为放弃还原的理由。
     *
     * <p><b>返回值区分三种结局</b>，调用方据此选文案（不得再从磁盘反推——标记路径可能被占用成
     * 目录等，{@code marker.exists()} 与「是否已记录意图」并不等价）。
     */
    @NonNull
    RollbackOutcome rollbackProfileSwap(@NonNull ProfileSwap swap) {
        if (!swap.hadOld) {
            // 首次导入：新目录是**用户唯一的新包**，不得删除——与 importZip 的激活失败分支同口径
            //（那里也是保留目录、不切指针）。此前这里无条件删除，会在「native 激活已成功、仅指针
            //  写失败」时丢掉用户唯一的新包，且调用方文案谎称「已回滚配置」（根本没有可回滚的配置）。
            finishTxn(swap.profileId);   // 无旧可还原、指针未改：事务无事可做
            return RollbackOutcome.RESTORED;
        }
        // 尽力记录回滚意图：它能覆盖「删除过程中崩溃」等窄窗口，但记录失败不应阻止还原。
        final boolean recorded = writeRollbackMarker(swap);
        deleteRecursivelyQuietly(swap.target);
        if (!swap.target.exists() && fileOps.rename(swap.bak, swap.target)) {
            clearRollbackMarker(swap.profileId);  // 回滚完整完成，意图标记使命结束
            finishTxn(swap.profileId);             // 事务亦然：现场已回到替换前
            return RollbackOutcome.RESTORED;
        }
        return recorded ? RollbackOutcome.FAILED_RECORDED : RollbackOutcome.FAILED_UNRECORDED;
    }

    /** 回滚意图标记文件路径：{@code <storeDir>/.rollback_<profileId>}。 */
    @NonNull
    File rollbackMarkerOf(@NonNull String profileId) {
        return new File(storeDir, FaceModelManager.ROLLBACK_MARKER_PREFIX + profileId);
    }

    /** 旧目录备份路径：{@code <storeDir>/.bak_<profileId>}（回滚是否真正完成以它是否被消费为准）。 */
    @NonNull
    File bakDirOf(@NonNull String profileId) {
        return new File(storeDir, ".bak_" + profileId);
    }

    /**
     * 写入回滚意图标记（存在性即语义；内容仅供诊断）。
     *
     * <p><b>返回值必须被检查</b>：恢复逻辑只能靠该标记识别「target 在 + bak 在」这一回滚失败现场，
     * 因此标记写不出来时**绝不可继续做破坏性删除**（见 {@link #rollbackProfileSwap}）。
     *
     * @return 标记是否确实落盘
     */
    boolean writeRollbackMarker(@NonNull ProfileSwap swap) {
        try (FileOutputStream fos = new FileOutputStream(rollbackMarkerOf(swap.profileId), false)) {
            fos.write(("target=" + swap.target.getName() + "\n").getBytes(StandardCharsets.UTF_8));
            fos.flush();
            try {
                fos.getFD().sync();
            } catch (Exception ignored) {
            }
            return true;
        } catch (Exception ignored) {
            return false;
        }
    }

    /** 清除回滚意图标记（无可清除时静默）。 */
    void clearRollbackMarker(@NonNull String profileId) {
        //noinspection ResultOfMethodCallIgnored
        rollbackMarkerOf(profileId).delete();
    }

    // ── 目录替换事务记录（任务 A，2026-09-16 决策）────────────────────────────────
    // 为什么需要它：`.rollback_<id>` 只有「存在即回滚」语义，**无法区分**「替换进行中」与
    // 「已成功提交但尚未清理备份」。故引入带 **state** 的记录：任何破坏性改名前先落
    // `in_progress`，指针落定后再改写为 `committed`。恢复据此判定「退旧」还是「留新」，
    // 不再依赖目录存在性猜测（那正是「把从未激活成功的新包报成 READY」的根因）。
    //
    // **2026-09-17 外部审查后的加强（约束 1）**：仅有 state 是不够的——**写 state 本身可能失败**，
    // 于是「未提交」与「已提交但 committed 改写失败」会留下同一份 in_progress 记录，恢复无法区分
    // （同名覆盖时连激活指针都前后相同）。故引入**事务代次 txnId**：随机 nonce，写在记录里、并由
    // persistActive 在**唯一提交点**盖进激活指针。判定式：`指针.txnId == txn.txnId ⇒ 已提交`。
    //
    // **2026-09-18 第三代理实证后的补强**：把代次只放在指针里仍不够——**指针会被下一次导入/切换
    // 覆盖**，证据随之被摧毁（见下方「提交见证」一节）。现在多一份**不随指针移动**的见证
    // `.commit_<profileId>`，且判定式放宽为「见证代次 == 事务代次 **或** 指针代次 == 事务代次」。

    /** 事务记录文件名前缀：{@code <storeDir>/.txn_<profileId>}（点号前缀 → 被 listProfiles 忽略）。 */
    static final String TXN_PREFIX = ".txn_";
    static final String TXN_STATE_IN_PROGRESS = "in_progress";
    static final String TXN_STATE_COMMITTED = "committed";

    /**
     * 生成**事务代次**：本次目录替换唯一，写在事务记录里、并在提交点由 {@link #persistActive}
     * 盖进激活指针。
     *
     * <p>为什么必须是「每次都不同的 nonce」而不是「当前激活的 profileId」：同名覆盖时
     * profileId 在事务前后**完全相同**，用它作提交证据无法区分「尚未提交」与「已提交但记录
     * 改写失败」——会把一个失败的新包误判为提交成功。（UUID 自 API 1 起可用；去横线后是
     * 32 位 hex，便于用「长度 + 字符集」做完整性校验。）
     */
    @NonNull
    static String newTxnId() {
        return java.util.UUID.randomUUID().toString().replace("-", "");
    }

    /**
     * 代次格式校验：不合法的代次一律按「**无证据**」处理，绝不把损坏内容当成可比较的 id
     * ——否则脏内容可能碰巧相等而伪造出一次「已提交」判定。
     */
    static boolean isSafeTxnId(@Nullable String s) {
        if (s == null || s.length() != 32) return false;
        for (int i = 0; i < 32; i++) {
            char c = s.charAt(i);
            boolean hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            if (!hex) return false;
        }
        return true;
    }

    /** 目录替换事务记录（Codex 要求 2：目标 profile / 是否有旧目录 / 原激活指针 / 提交状态）。 */
    static final class DirTxn {
        @NonNull final String profileId;
        final boolean hadOld;
        @Nullable final String prevActive;
        /**
         * 本次替换的提交代次；{@code null} = **旧格式记录**（本版本之前写入的），按旧语义恢复。
         *
         * <p>代次行**必须同样出现在 in_progress 记录里**：`writeTxn(committed)` 改写失败而备份
         * 又删不掉时，磁盘上留下的恰好是 in_progress 形态，代次是判定它「其实已提交」的唯一依据。
         */
        @Nullable final String txnId;
        final boolean committed;

        DirTxn(@NonNull String profileId, boolean hadOld, @Nullable String prevActive,
               @Nullable String txnId, boolean committed) {
            this.profileId = profileId;
            this.hadOld = hadOld;
            this.prevActive = prevActive;
            this.txnId = txnId;
            this.committed = committed;
        }

        @NonNull
        byte[] encode() {
            StringBuilder sb = new StringBuilder();
            sb.append("profileId=").append(profileId).append('\n');
            sb.append("hadOld=").append(hadOld).append('\n');
            sb.append("prevActive=").append(prevActive == null ? "" : prevActive).append('\n');
            // txnId == null（旧格式构造）时**不写该行**，产出与旧版本逐字节相同的记录，
            // 供测试构造「旧版本遗留现场」并验证旧语义兼容。
            if (txnId != null) {
                sb.append("txnId=").append(txnId).append('\n');
            }
            sb.append("state=").append(committed ? TXN_STATE_COMMITTED : TXN_STATE_IN_PROGRESS)
                    .append('\n');
            return sb.toString().getBytes(StandardCharsets.UTF_8);
        }
    }

    /** 事务记录路径。 */
    @NonNull
    File txnFileOf(@NonNull String profileId) {
        return new File(storeDir, TXN_PREFIX + profileId);
    }

    /** 暂存根目录 {@code <storeDir>/.staging}（不保证存在）。 */
    @NonNull
    File stagingRoot() {
        return new File(storeDir, FaceModelManager.STAGING_DIR);
    }

    /** 事务记录落盘前的临时文件：{@code <storeDir>/.staging/txn/<profileId>}。 */
    @NonNull
    File stagingTxnFileOf(@NonNull String profileId) {
        return new File(new File(stagingRoot(), FaceModelManager.STAGING_TXN_DIR), profileId);
    }

    /** 提交见证落盘前的临时文件：{@code <storeDir>/.staging/commit/<profileId>}。 */
    @NonNull
    File stagingCommitFileOf(@NonNull String profileId) {
        return new File(new File(stagingRoot(), FaceModelManager.STAGING_COMMIT_DIR), profileId);
    }

    /**
     * 确保 {@code f} 的父目录存在（写暂存文件前必调）。
     *
     * <p><b>必须在 {@code dirLock} 内调用</b>：{@code writeTxn} / {@code writeCommitWitness} 的调用点
     * 都在 {@code importZip} 的持锁段内（{@code swapInProfileDirs} 与 {@code importZip} 主体），
     * 故此处裸 {@code mkdirs} 不会与并发导入竞争。
     *
     * @return 父目录是否可用；失败时调用方按「写失败」处理（绝不继续）
     */
    static boolean ensureParentDir(@NonNull File f) {
        File parent = f.getParentFile();
        return parent == null || parent.isDirectory() || parent.mkdirs();
    }

    /**
     * 读事务记录。
     *
     * <p>缺 {@code txnId} 行（或代次不合法）→ {@link DirTxn#txnId} 为 null，即**旧格式记录**：
     * 由本版本之前的代码写入，按 {@code recoverTxnLegacy} 的旧语义恢复。本版本写入的记录
     * 一定带代次，故「新记录 + 指针无代次」只可能是「提交点从未成功落定」。
     *
     * @return 记录；无文件或内容不可解析（含 profileId 不匹配）时返回 null——
     *         调用方必须把 null 当作「**无记录**」而非「无事务」，后者需按歧义现场处理。
     */
    @Nullable
    DirTxn readTxn(@NonNull String profileId) {
        File f = txnFileOf(profileId);
        if (!f.isFile()) return null;
        String text;
        try {
            // 必须**完整**读回：profileId 没有长度上限（isSafeDirName 只拒绝空/./../分隔符），
            // 而记录里 profileId 与 prevActive 各出现一次、且 txnId 行排在 state 行之前。
            // 截断会先吃掉 txnId 行 → 记录被降级为「旧格式」→ 提交证据丢失 → 一次已提交的替换
            // 被误判为未提交而回滚。失败的代价是单向的（丢证据 → 回滚），故读全比省一次分配重要。
            text = ModelManifestParser.readTextFile(f, 4096);
        } catch (Exception e) {
            return null;
        }
        String id = null;
        String prev = "";
        String txnId = null;
        boolean hadOld = false;
        boolean committed = false;
        for (String line : text.split("\n")) {
            int eq = line.indexOf('=');
            if (eq <= 0) continue;
            String k = line.substring(0, eq).trim();
            String v = line.substring(eq + 1).trim();
            if ("profileId".equals(k)) id = v;
            else if ("hadOld".equals(k)) hadOld = "true".equals(v);
            else if ("prevActive".equals(k)) prev = v;
            // 非法/损坏的代次降级为 null（= 无提交证据），**不**当成可比较的 id：
            // 脏内容一旦参与相等比较，可能伪造出一次「已提交」判定。
            else if ("txnId".equals(k)) txnId = isSafeTxnId(v) ? v : null;
            else if ("state".equals(k)) committed = TXN_STATE_COMMITTED.equals(v);
        }
        if (id == null || !id.equals(profileId)) return null;
        return new DirTxn(id, hadOld, prev.isEmpty() ? null : prev, txnId, committed);
    }

    /**
     * 原子落事务记录（临时文件 + fsync + 改名）。
     *
     * <p><b>返回值必须被检查</b>：破坏性改名前写不进去就**绝不能动手**（Codex 要求 1），
     * 否则会留下「改了一半、且无任何记录可依」的现场。
     */
    boolean writeTxn(@NonNull DirTxn txn) {
        // 临时文件放进**名字恒定**的暂存子目录 `.staging/txn/<profileId>`（文件名即 profileId）：
        // 旧的顶层 `.txn_<id>.tmp` 与「profileId 恰为 <id>.tmp 的**正式记录**」逐字同名，此处的
        // 截断写会把它**覆盖销毁**——只修清扫救不了这条独立破坏路径。改名目标 `.txn_<id>` 仍在
        // storeDir 之下，故 moveReplace 依旧是同盘 rename（原子、覆盖语义见 FileOps.moveReplace）。
        File tmp = stagingTxnFileOf(txn.profileId);
        if (!ensureParentDir(tmp)) {
            return false;
        }
        if (!fileOps.writeSync(tmp, txn.encode())) {
            // 保留原有自删策略（仅 moveReplace 失败时删）：writeSync 失败可能留下半截文件，但它
            // 位于 `.staging/` 下——下次导入整体清空该目录即回收，不构成同名歧义，也不漏检。
            return false;
        }
        if (!fileOps.moveReplace(tmp, txnFileOf(txn.profileId))) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            return false;
        }
        return true;
    }

    /**
     * 清除事务记录（无可清除时静默）。
     *
     * <p>⚠️ <b>不要直接调用本方法</b>：事务了结请走 {@link #finishTxn(String)}。只清记录而把
     * 见证留在盘上，会留下「证据在、记录不在」的中间态——虽不会碰巧匹配（代次是每次不同的
     * nonce），但它是无谓的垃圾，也是后人误读的来源。
     */
    void clearTxn(@NonNull String profileId) {
        //noinspection ResultOfMethodCallIgnored
        txnFileOf(profileId).delete();
    }

    // ── 提交见证（2026-09-18 修复：提交证据随指针移动而丢失）─────────────────────────
    // 缺口：`txnId` 原先只存在**激活指针**里，而指针会被下一次导入/切换覆盖。于是「本次替换
    // 已提交」这条事实会随指针移动而**彻底消失**；此后触碰该 profile 只能判「未提交」→ 把一次
    // 成功的替换**静默回滚**，而 native 仍在跑新模型（磁盘/指针/native 三方不一致）。
    //
    // 为什么不按「指针不在本 profile ⇒ 保留现场」简单修：cross-profile 的**崩溃**回滚（合法，
    // 已有用例 inProgressTxnRollsBackToOldModelAndPointer 覆盖）观察到的指针形态与它**完全相同**
    // ——两种历史用「仅指针」这一种见证不可区分，所以才需要一份**不随指针移动**的见证。
    //
    // 为什么见证必须先于提交点写入：证据的持久性若依赖后续某次写入成功，那次写入失败就会把
    // 我们打回原形。见证写在提交动作最前沿，指针怎么移动、后续改写是否失败，都与它无关。

    /** 提交见证路径：{@code <storeDir>/.commit_<profileId>}。 */
    @NonNull
    File commitWitnessOf(@NonNull String profileId) {
        return new File(storeDir, FaceModelManager.COMMIT_WITNESS_PREFIX + profileId);
    }

    /**
     * 原子落提交见证（临时文件 + writeSync/fsync + 改名），与 {@link #writeTxn} 同构。
     *
     * <p><b>返回值必须被检查</b>：见证落不下就**绝不越过提交点**——与「{@code in_progress} 记录
     * 写不进去就绝不动手」同一条原则。落不下却继续提交，等于把本次事务交回给一份注定会被指针
     * 移动摧毁的证据，正是本方法要消灭的那个缺口。
     */
    boolean writeCommitWitness(@NonNull String profileId, @NonNull String txnId) {
        // 与 writeTxn 同构：临时文件放进 `.staging/commit/<profileId>`（文件名即 profileId），
        // 不再用顶层 `.commit_<id>.tmp`——那个名字与「profileId 恰为 <id>.tmp 的**活见证**」同名。
        // 迁入暂存目录后，即使留下半截文件也可被 sweepStaleTempDirs 安全清扫（见其 javadoc）。
        File tmp = stagingCommitFileOf(profileId);
        StringBuilder sb = new StringBuilder();
        sb.append("profileId=").append(profileId).append('\n');
        sb.append("txnId=").append(txnId).append('\n');
        if (!ensureParentDir(tmp)) {
            return false;
        }
        if (!fileOps.writeSync(tmp, sb.toString().getBytes(StandardCharsets.UTF_8))) {
            // 必须删临时文件：DEFAULT_FILE_OPS.writeSync 先建/截断文件再写，写到一半失败（如磁盘满）
            // 会留下半截文件。（迁入 `.staging/` 后它已可被清扫，但此处仍显式删除，正常路径零残留。）
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            return false;
        }
        if (!fileOps.moveReplace(tmp, commitWitnessOf(profileId))) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            return false;
        }
        return true;
    }

    /**
     * 读提交见证里的代次；见证缺失 / 不可读 / profileId 不符 / 代次不合法 → {@code null}
     * （= **无证据**，而不是「未提交」以外的任何含义）。
     *
     * <p>损坏内容一律降级为「无证据」，绝不参与相等比较——否则脏内容碰巧相等就会伪造出一次
     * 「已提交」，把**未提交**的新目录留在激活位（理由与 {@link #isSafeTxnId} 同）。
     */
    @Nullable
    String readCommitWitness(@NonNull String profileId) {
        File f = commitWitnessOf(profileId);
        if (!f.isFile()) return null;
        String text;
        try {
            // 必须**完整**读回，不能只读一个定长缓冲：profileId 没有长度上限（isSafeDirName 只拒绝
            // 空/./../分隔符），截断会让 txnId 行丢失 → 见证被判「无证据」→ 在「指针已移走」的现场
            // 把一次**成功**的导入静默回滚，正是本机制要消灭的失败模式。
            // 上界取 4096：见证文件名是 `.commit_<id>`，受文件系统 255 字节的**文件名**上界约束，
            // 故 profileId ≤ 247 字节、内容 ≤ 约 300 字节——4096 在实践中不可达，只是防御。
            text = ModelManifestParser.readTextFile(f, 4096);
        } catch (Exception e) {
            return null;
        }
        String id = null;
        String txnId = null;
        for (String line : text.split("\n")) {
            int eq = line.indexOf('=');
            if (eq <= 0) continue;
            String k = line.substring(0, eq).trim();
            String v = line.substring(eq + 1).trim();
            if ("profileId".equals(k)) id = v;
            else if ("txnId".equals(k)) txnId = isSafeTxnId(v) ? v : null;
        }
        return (id != null && id.equals(profileId)) ? txnId : null;
    }

    /**
     * 撤销提交见证。
     *
     * <p>用于「见证已落盘、提交点最终却没能落定」的收尾（{@code persistActive} 失败）：此时若不
     * 撤销，盘上会留下一条「本次事务已提交」的证据，而下一次恢复会据此把**已经回滚**的现场再翻成
     * 「保留新目录」——证据与现场自相矛盾。
     *
     * @return 见证是否**确实已不在盘上**：调用方据此决定能否回滚（见 {@code importZip}）
     */
    boolean clearCommitWitness(@NonNull String profileId) {
        File f = commitWitnessOf(profileId);
        //noinspection ResultOfMethodCallIgnored
        f.delete();
        return !f.exists();
    }

    /**
     * 了结一条事务：**记录与见证一并清除**。
     *
     * <p>所有「事务已无事可做」的路径都必须走这里（而不是 {@link #clearTxn}），使「见证在 ⟺ 记录在」
     * 成为一条不变量。反过来，**记录被保留时见证也必须保留**——那正是下次恢复判「已提交」的依据。
     */
    void finishTxn(@NonNull String profileId) {
        clearTxn(profileId);
        clearCommitWitness(profileId);
    }

    /**
     * 原子写激活指针：tmp + bak 替换（与注册表落盘同策略）。
     *
     * <p><b>本方法是唯一允许写「带提交代次的」激活指针的方法</b>（两个调用点：{@code importZip}
     * 的提交点、{@code activate} 的显式切换）。任何**新增**的写入点都必须传入本次事务的
     * {@code txnId}——指针里的代次是与事务记录比对、判定「提交点是否已落定」的证据之一；
     * 漏盖代次会让一次已提交的事务在恢复时被误判为未提交而被回滚。
     *
     * <p>**刻意不盖代次**的例外只有一处：{@link #restoreActivePointer}——它不属于任何事务（旧格式
     * 恢复路径），伪造一个代次会让「指针代次 == 事务代次」这条判据失真。
     *
     * <p>另有 {@link #readActivePointer} 在崩溃恢复时把 {@code active_profile.bak} rename 回主指针：
     * 那只是把**先前由本方法或 {@code restoreActivePointer} 写下的内容**就位，不制造新代次，
     * 故不在上述限制之内。除此之外不得再有绕过本方法写 {@code active_profile} 的地方。
     *
     * <p>⚠️ 但**不能只靠它**：指针会被下一次导入/切换覆盖，证据随之丢失。{@code importZip} 必须在
     * 调用本方法**之前**先落 {@code .commit_<id>} 见证（见 {@link #writeCommitWitness}）——那份
     * 证据不随指针移动，是判定「已提交」的**主**证据，本方法盖进指针的代次只是第二份。
     *
     * @param txnId 本次事务的提交代次；{@code null} 表示这是一次**没有所属事务**的写入
     *              （当前无此调用点，保留参数形态以备将来），写出的指针将被视为「无提交证据」。
     */
    boolean persistActive(@NonNull String profileId, @Nullable String txnId) {
        File dst = new File(storeDir, FaceModelManager.ACTIVE_POINTER_FILE);
        File tmp = new File(storeDir, FaceModelManager.ACTIVE_POINTER_FILE + ".tmp");
        File bak = new File(storeDir, FaceModelManager.ACTIVE_POINTER_FILE + ".bak");
        // 阶段 1：#3 崩溃恢复——上次写入在「dst→bak」之后、「tmp→dst」完成前退出时主指针缺失、
        // 备份尚在；先把备份恢复为可回滚基线，否则下面会先删备份再写，指针在崩溃窗口中丢失。
        // 恢复失败则宁可不写（绝不删除唯一副本）。
        if (!dst.exists() && bak.exists() && !fileOps.rename(bak, dst)) {
            return false;
        }
        // 内容写入走 fileOps.writeSync（写 + flush + fsync，与事务记录同一条接缝）：
        // ① 让**提交点写入失败**成为可注入、可测的失败点（否则该分支在纯 JVM 下无法构造，
        //    而「提交写失败」恰是本次修复要覆盖的组合之一）；
        // ② 消除「事务记录走接缝、指针自己走裸流」的策略分裂。
        // 语义与原先的裸 FileOutputStream + getFD().sync() 等价（DEFAULT_FILE_OPS.writeSync 同语义）。
        if (!fileOps.writeSync(tmp, encodeActivePointer(profileId, txnId))) {
            //noinspection ResultOfMethodCallIgnored
            tmp.delete();
            return false;
        }
        if (bak.exists()) {
            bak.delete();
        }
        if (dst.exists() && !fileOps.rename(dst, bak)) {
            tmp.delete();
            return false;
        }
        if (!fileOps.rename(tmp, dst)) {
            if (bak.exists()) {
                fileOps.rename(bak, dst);
            }
            tmp.delete();
            return false;
        }
        if (bak.exists()) {
            bak.delete();
        }
        return true;
    }

    /**
     * 激活指针的内容（profileId + 可选的提交代次）。
     *
     * <p>{@link #txnId} 为 null 有两种来源：解析出的是**旧格式**指针（裸 profileId，本版本之前
     * 写入），或代次不合法而被降级为「无证据」。**后者不得参与相等比较**——脏内容一旦相等，
     * 会伪造出一次「已提交」判定。
     */
    static final class ActivePointer {
        @NonNull final String profileId;
        @Nullable final String txnId;

        ActivePointer(@NonNull String profileId, @Nullable String txnId) {
            this.profileId = profileId;
            this.txnId = txnId;
        }
    }

    /** 指针文件内容：两行同处一个文件 → 一次 rename 原子落定，profileId 与代次不可能分离。 */
    @NonNull
    static byte[] encodeActivePointer(@NonNull String profileId, @Nullable String txnId) {
        StringBuilder sb = new StringBuilder();
        sb.append("profileId=").append(profileId).append('\n');
        if (txnId != null) {
            sb.append("txnId=").append(txnId).append('\n');
        }
        return sb.toString().getBytes(StandardCharsets.UTF_8);
    }

    /**
     * 读取当前激活指针；#3 崩溃恢复：主指针缺失/不可读时回退 {@code active_profile.bak}
     * 并把备份 rename 回主指针（复用 {@link AndroidEnrollmentRepository} 的 .bak 恢复模式）。
     * 主指针与备份都不可用时返回 null（未导入）。
     */
    @Nullable
    ActivePointer readActivePointer() {
        File dst = new File(storeDir, FaceModelManager.ACTIVE_POINTER_FILE);
        File bak = new File(storeDir, FaceModelManager.ACTIVE_POINTER_FILE + ".bak");
        if (!dst.isFile()) {
            if (bak.isFile()) {
                // 崩溃恢复：主指针缺失但备份是唯一完整副本，先解析备份再 rename 回主。
                ActivePointer p = parseActivePointer(bak);
                if (p != null) {
                    fileOps.rename(bak, dst);
                    return p;
                }
            }
            return null;
        }
        ActivePointer p = parseActivePointer(dst);
        if (p == null && bak.isFile()) {
            // 主指针存在但不可读/非法：从备份恢复，避免退化为「未导入」丢失激活。
            ActivePointer fromBak = parseActivePointer(bak);
            if (fromBak != null) {
                fileOps.rename(bak, dst);
                return fromBak;
            }
        }
        return p;
    }

    /**
     * 当前激活的 profileId；语义与调用方契约与升级前**完全一致**
     * （{@code activeProfileId()} 等全部调用点不需要改动）。需要提交代次时用
     * {@link #readActivePointer()}。
     */
    @Nullable
    String readActive() {
        ActivePointer p = readActivePointer();
        return p == null ? null : p.profileId;
    }

    /**
     * 解析指针文件为 {@link ActivePointer}；缺失/不可读/非法（profileId 不是安全目录名）返回 null。
     *
     * <p>两种格式都接受：
     * <ul>
     *   <li>本版本：含 {@code profileId=<id>} 行（+ 可选 {@code txnId=<32hex>} 行）——按 key=value 解析；</li>
     *   <li>旧版本：整串即裸 {@code <id>}——保持可读，{@code txnId} 解析为 null（无提交证据）。</li>
     * </ul>
     */
    @Nullable
    static ActivePointer parseActivePointer(@NonNull File f) {
        String text;
        try {
            text = ModelManifestParser.readTextFile(f, 4096);
        } catch (Exception ex) {
            return null;
        }
        String trimmed = text.trim();
        if (!trimmed.contains("profileId=")) {
            // 旧格式：整串即 profileId。**不**因为有换行就当损坏——旧实现的 trim() 语义照旧。
            //
            // ⚠️ **刻意不「收紧」成「含换行即视为损坏」**（A2 审计 Low-4 提过这个方向）：
            // 把整串交给 isSafeDirName 会让这类**损坏显式暴露**——后续按该 profileId 找目录必然
            // 找不到，buildStatus 遂报「激活配置目录缺失」ERROR（**不触发任何删除**）。若在这里
            // 拒绝，损坏文件会退化成「未导入」这一**静默**状态，反而更难发现。收紧是**更糟**的行为。
            return FaceModelManifest.isSafeDirName(trimmed)
                    ? new ActivePointer(trimmed, null)
                    : null;
        }
        String id = null;
        String txnId = null;
        for (String line : trimmed.split("\n")) {
            int eq = line.indexOf('=');
            if (eq <= 0) continue;
            String k = line.substring(0, eq).trim();
            String v = line.substring(eq + 1).trim();
            if ("profileId".equals(k)) id = v;
            else if ("txnId".equals(k)) txnId = isSafeTxnId(v) ? v : null;
        }
        if (id == null || !FaceModelManifest.isSafeDirName(id)) return null;
        return new ActivePointer(id, txnId);
    }

    /**
     * 目录恢复（启动/状态查询前调用），覆盖两种现场：
     *
     * <ol>
     *   <li><b>回滚未完成</b>（存在 {@code .rollback_<id>} 标记，第五轮审查 P1）：{@code <profileId>}
     *       目录是**激活失败的新包**，原模型在 {@code .bak_<id>}。先删掉新目录，备份才有位置还原；
     *       target 删不掉则**保持现场不动**（既不丢旧模型，也不谎报就绪）。</li>
     *   <li><b>崩溃窗口</b>（#3）：激活目录缺失但存在 {@code .bak_<id>}——上次替换在 target→bak 之后、
     *       base→target 之前崩溃，旧目录是唯一完整副本，直接还原。</li>
     * </ol>
     *
     * <p>恢复为 best-effort：失败不在此处报错，仍由 {@link #buildStatus} 依据真实目录如实判定。
     *
     * <p><b>rename 返回值的契约分界（勿擅自「统一」）</b>：本类中 {@code fileOps.rename(...)}
     * 的返回值<b>只在「决策点」检查</b>——即其成败会改变对外结果或用户文案时，代表是
     * {@code rollbackProfileSwap} 里决定 {@code RollbackOutcome} 的那一处（有专门用例钉住）。
     * <b>恢复/回填路径刻意不检查</b>，共四处：{@code persistActive} 内（tmp→dst 改名失败后的
     * 尽力回填）、{@code readActivePointer} 两处（活动指针崩溃恢复）、{@code recoverProfileDirIfNeeded}
     * 的崩溃窗口还原。这四处的 rename 结果都被丢弃，但后果需<b>分级</b>，不可一概而论：
     * <ul>
     *   <li>{@code persistActive} 那处失败时该方法本就返回 false，调用方据此报
     *       {@code ATOMIC_RENAME_FAILED} ⇒ <b>已用户可见</b>，无需再查。</li>
     *   <li>{@code recoverProfileDirIfNeeded} 的崩溃窗口还原失败时目标目录仍缺失，下一次
     *       {@link #buildStatus} 会据「目录缺失」报 ERROR ⇒ <b>已由下一跳如实呈现</b>。</li>
     *   <li>{@code readActivePointer} 两处则<b>可能没有任何用户可见信号</b>。两处改名失败的现场
     *       <b>并不相同</b>，不能简化成单一情形：<b>第一处</b>（主指针 {@code active_profile}
     *       <b>缺失</b>的那一支）改名失败后主指针<b>仍缺失</b>；<b>第二处</b>（主指针<b>存在但
     *       不可解析/非法</b>的那一支）改名失败后主指针<b>仍在，且保留其损坏内容</b>——并非
     *       「缺失」。两处的共同点是：{@code active_profile.bak} 都尚未被消耗、<b>仍可解析</b>，
     *       且两处的 rename 返回值都被丢弃、随后都<b>无条件</b>返回从 {@code .bak} 解析出的
     *       <b>有效</b> id ⇒ 读路径（{@link #readActive()} / {@link #readActivePointer()}）会
     *       回落到 {@code .bak} 并返回<b>有效</b> id ⇒ {@link #buildStatus} 走正常（READY）
     *       分支、不报错。即在这两处，「静默」<b>可能</b>延伸到用户层——不要假定它一定被下一跳
     *       呈现。</li>
     * </ul>
     * <b>若要在此补检查，必须同时给出用户可见的处置路径</b>，否则只是多一个被丢弃的布尔值。
     */
    void recoverProfileDirIfNeeded(@NonNull String profileId) {
        File target = profileDir(profileId);
        File bak = bakDirOf(profileId);

        // ① 事务记录**优先**：它带 state，能区分「替换进行中」与「已成功提交但尚未清理备份」，
        //    而 .rollback_<id> 只有「存在即回滚」语义（这正是方案①必须升级为事务记录的原因）。
        DirTxn txn = readTxn(profileId);
        if (txn != null) {
            recoverTxn(txn, target, bak);
            return;
        }

        // ② 旧版回滚意图标记（无事务记录的年代）：存在即回滚。
        File marker = rollbackMarkerOf(profileId);
        if (marker.exists()) {
            if (!bak.exists()) {
                // 备份已不存在（无旧模型可还原）：标记失去意义，清除以免状态永久卡在 ERROR。
                //noinspection ResultOfMethodCallIgnored
                marker.delete();
            } else if (!target.exists() || fileOps.deleteRecursively(target)) {
                // 新目录已清空，备份可还原；成功则连标记一并清除（回滚到此完成）。
                if (fileOps.rename(bak, target)) {
                    //noinspection ResultOfMethodCallIgnored
                    marker.delete();
                }
            }
            // 至此 target 仍存在或备份仍未还原：保持现场，交由 buildStatus 如实报错，不做无根据的承诺。
            return;
        }

        // ③ 崩溃窗口（无任何记录）：旧目录是唯一完整副本，直接还原。
        if (!target.exists() && bak.exists()) {
            fileOps.rename(bak, target);
        }
        // ④ 「无记录且 target 与 bak 并存」= **歧义现场**（旧版本遗留）：保留两份数据、
        //    **不猜哪份应生效**（Codex 要求 6）。此处刻意不做任何改动，由 buildStatus 报错提示人工处理。
    }

    /**
     * 按事务记录恢复（Codex 要求 4）。
     *
     * <p><b>提交判定（约束 1）</b>：提交证据有两份——提交点前落的 {@code .commit_<id>} 见证，以及
     * {@link #persistActive} 盖进激活指针的代次。故：
     * <ul>
     *   <li>记录自述 {@code committed}，**或**记录带代次且**见证或指针**的代次与之相等 ⇒ **已提交**
     *       ——保留新目录，只重试清理备份；</li>
     *   <li>其余 ⇒ **未提交** ——回滚目录，且**绝不触碰激活指针**。</li>
     * </ul>
     *
     * <p><b>为什么不能只看指针</b>：指针会被下一次导入/切换覆盖；一旦覆盖，「本次已提交」就再无
     * 盘上证据，而 cross-profile 的**崩溃**回滚（合法）观察到的指针形态与之完全相同——两种历史
     * 用「仅指针」这一种见证不可区分，恢复只能猜，猜错就是静默回滚一次成功的替换。
     *
     * <p><b>为什么回滚路径不再还原指针</b>：{@code persistActive} 是唯一写指针的方法，所以
     * 「未提交」等价于「本事务从未成功改写过指针」——指针根本无需还原。这条不变量一次消掉两处
     * 历史歧义：同名覆盖时指针在事务前后都指向同一个 profileId（无法据它区分提交前后），而
     * 代次每次都不同，据代次可以判定。
     *
     * <p><b>为什么不按 bak 是否存在推断历史</b>：`bak` 被上一次恢复消费掉（rename 回 target）
     * 与「从未创建过 bak」在磁盘上**完全同形**。旧实现据「bak 不在」断言「替换尚未开始」并清
     * 记录，会把「指针还原意图」永久丢弃（P2）。新实现不再用 bak 的存在性做历史推断。
     *
     * <p>任一步失败都**保持现场并保留记录**，由 {@code buildStatus} 报 ERROR 且拒绝继续覆盖导入。
     */
    void recoverTxn(@NonNull DirTxn txn, @NonNull File target, @NonNull File bak) {
        if (txn.txnId == null) {
            // 旧格式记录（本版本之前写入）：没有代次可比对，走旧语义。
            recoverTxnLegacy(txn, target, bak);
            return;
        }
        if (isCommitted(txn, readActivePointer(), readCommitWitness(txn.profileId))) {
            commitSide(txn, target, bak);
            return;
        }
        rollbackDirOnly(txn, target, bak);
    }

    /**
     * 是否为「**证据不足的旧格式歧义现场**」：旧记录（无代次、未自述提交）+ 同名覆盖
     * （{@code prevActive} 为空或等于本 profileId）+ 备份仍在 + 指针已指向本 profileId。
     *
     * <p>此时「替换未提交」与「已提交但记录改写失败且备份也没删掉」两种历史在磁盘上同形，
     * 而旧记录没有代次可比对 → 只能保留全部副本与记录、报错，交由
     * {@link #resolveAmbiguousSwap} 显式了结（约束 1）。
     *
     * <p>抽成单一判据供 {@link #recoverTxnLegacy} / {@link #unresolvedSwapReason} /
     * {@link #buildStatus} 共用：三处若各写一份，会出现「恢复保留了记录、状态却报别的错」
     * 或「状态给了人工入口、恢复又把副本删了」这类自相矛盾。
     */
    static boolean isAmbiguousLegacySite(@NonNull DirTxn txn, @Nullable ActivePointer p,
                                                @NonNull File bak) {
        if (txn.txnId != null || txn.committed || !txn.hadOld || !bak.exists()) return false;
        if (p == null || !txn.profileId.equals(p.profileId)) return false;
        return txn.prevActive == null || txn.prevActive.equals(txn.profileId);
    }

    /**
     * 事务是否**在效果上**已提交：记录自述已提交，或提交证据成立。
     *
     * <p><b>证据有两份，任一份成立即可</b>：
     * <ol>
     *   <li>{@code .commit_<profileId>} 见证里的代次 == 事务代次——**独立于激活指针**，是本轮修复
     *       的核心证据：指针会被下一次导入/切换覆盖，见证不会；</li>
     *   <li>激活指针里的代次 == 事务代次——{@code persistActive} 成功的直接痕迹，作为第二份见证。</li>
     * </ol>
     * 两份都用「与本次事务代次相等」判定；代次是每次不同的 nonce，脏内容不可能碰巧相等（不合法的
     * 代次在读入时已被降级为 {@code null}）。
     *
     * <p>抽成单一判据供 {@link #recoverTxn} / {@link #unresolvedSwapReason} / {@link #buildStatus}
     * 共用。三处若各写一份，会出现「恢复认为已提交、状态却报未完成」的自相矛盾。
     *
     * @param witnessTxnId {@code .commit_<profileId>} 里的代次（无见证时为 {@code null}）
     */
    static boolean isCommitted(@NonNull DirTxn txn, @Nullable ActivePointer p,
                                       @Nullable String witnessTxnId) {
        if (txn.committed) return true;
        if (txn.txnId == null) return false;   // 旧格式记录：没有代次可比对
        return txn.txnId.equals(witnessTxnId) || (p != null && txn.txnId.equals(p.txnId));
    }

    /**
     * 已提交侧：保留新目录，只重试清理备份；**任何情况下不动指针**。
     *
     * <p>⚠️ **target 缺失时直接保留现场、不删备份**：此刻备份是唯一完整副本，删掉它等于把配置
     * 彻底丢失。「已提交」只说明**提交点已落定**，并不蕴含「新目录仍在」——新目录可能被外部删除
     * 或遭磁盘异常。这两件事必须分开判断。（A1 审计 N2）
     *
     * <p>保持现场后 {@code buildStatus} 会因目录缺失报 ERROR，用户可经
     * {@link #resolveAmbiguousSwap} 选「还原为备份」把配置救回来。
     */
    void commitSide(@NonNull DirTxn txn, @NonNull File target, @NonNull File bak) {
        if (!target.exists()) {
            return;
        }
        if (bak.exists()) {
            fileOps.deleteRecursively(bak);
        }
        // 备份确实清掉才清记录；清不掉则保留记录，下次继续重试清理。
        if (!bak.exists()) {
            finishTxn(txn.profileId);
        }
    }

    /**
     * 未提交侧：回滚目录（删新目录 → 还原备份），**不动指针**。
     *
     * <p>{@code hadOld=false} 或 bak 不存在时无事可做：前者没有旧目录可还原；后者说明替换尚未
     * 越过「旧目录移开」，或被上一次回滚把 bak 消费掉了——两种情形该做的动作都是「清记录」，
     * 因为本事务从未改写过指针（否则会走已提交分支）。
     */
    void rollbackDirOnly(@NonNull DirTxn txn, @NonNull File target, @NonNull File bak) {
        if (!txn.hadOld) {
            finishTxn(txn.profileId);
            return;
        }
        if (!bak.exists()) {
            finishTxn(txn.profileId);
            return;
        }
        if (target.exists() && !fileOps.deleteRecursively(target)) {
            return;   // 删不掉 → 保持现场，记录保留 → buildStatus 报 ERROR
        }
        if (!fileOps.rename(bak, target)) {
            return;   // 还原失败 → 保持现场，记录保留
        }
        finishTxn(txn.profileId);
    }

    /**
     * 旧格式记录（无提交代次，由本版本之前的代码写入）的恢复：**沿用旧语义**，仅对可判定的
     * 子情形加强（约束 2-4：不整体重写旧版兼容逻辑）。
     *
     * <p><b>四个分支（与代码逐条对应）</b>，记 {@code P} = 指针当前值：
     * <ol>
     *   <li>自述 {@code committed} ⇒ 同 {@link #commitSide}（且 target 缺失时不删备份）；</li>
     *   <li>{@code !hadOld} ⇒ 清记录（没有旧目录可还原，指针也未被本事务写过）；</li>
     *   <li>备份**不在**：
     *     <ul>
     *       <li>{@code P == profileId} 且 {@code prevActive} 是另一配置 ⇒ 判为「回滚已把备份还原成
     *           target、仅指针还原失败」，**补做** {@code restoreActivePointer(prevActive)}（失败则
     *           保留记录待重试）。这是相对旧实现的**加强**：旧实现据「备份不在」直接清记录，会把
     *           这次还原意图永久丢弃（P2）；</li>
     *       <li>其余 ⇒ 清记录（未越过「旧目录移开」，或没有需要还原的指针）。</li>
     *     </ul>
     *   </li>
     *   <li>备份**在**：
     *     <ul>
     *       <li>同名覆盖且 {@code P == profileId} ⇒ **证据不足**（见下），保留现场与记录；</li>
     *       <li>{@code P == profileId} 但 {@code prevActive} 是另一配置 ⇒ 判为**已提交**
     *           （未提交的事务不会写指针），走 {@link #commitSide}；</li>
     *       <li>否则 ⇒ 回滚目录（删 target → 还原备份），且仅当 {@code prevActive} 是另一配置时
     *           才还原指针。</li>
     *     </ul>
     *   </li>
     * </ol>
     *
     * <p>「补做指针还原」的正确性：{@code prevActive} 与 {@code profileId} 不同、而指针**已经是**
     * {@code profileId}——未提交的事务不可能把指针改成 {@code profileId}（旧实现只在提交点写指针，
     * 而提交成功会留下 {@code committed} 记录），故只能是「回滚已就位、指针没还原回去」，补做它
     * 并非猜测。
     *
     * <p><b>唯一保留的歧义（同名覆盖 + 备份在 + 指针已是本 profileId）</b>：此时「未提交」与
     * 「已提交但记录改写失败且备份也没删掉」两历史同形，而旧记录没有代次可判 → **保留全部副本
     * 与记录并报 ERROR，不猜测、不删除任一副本**（约束 1），由 {@link #resolveAmbiguousSwap}
     * 供用户显式了结。
     */
    void recoverTxnLegacy(@NonNull DirTxn txn, @NonNull File target, @NonNull File bak) {
        if (txn.committed) {
            commitSide(txn, target, bak);
            return;
        }
        if (!txn.hadOld) {
            finishTxn(txn.profileId);
            return;
        }
        ActivePointer p = readActivePointer();
        boolean pointerIsTarget = p != null && txn.profileId.equals(p.profileId);
        boolean distinctPrev = txn.prevActive != null && !txn.prevActive.equals(txn.profileId);

        if (!bak.exists()) {
            // 「替换尚未开始」与「回滚已消费 bak、仅指针还原失败」同形。后者用指针值识别出来
            // （见方法注释的论证），补做那次失败的指针还原；失败则保留记录待下次重试。
            if (pointerIsTarget && distinctPrev) {
                if (!restoreActivePointer(txn.prevActive)) {
                    return;
                }
            }
            finishTxn(txn.profileId);
            return;
        }
        // bak 在。
        if (isAmbiguousLegacySite(txn, p, bak)) {
            // 同名覆盖：两历史同形（未提交 / 已提交但记录改写失败且备份没删掉），证据不足 →
            // 保留现场与记录、报 ERROR，由 resolveAmbiguousSwap 交用户了结。
            return;
        }
        if (pointerIsTarget) {
            // 指针已成了本 profileId，而 prevActive 是**另一个**配置：未提交的事务不会写指针
            // （旧实现只在提交点写指针，且提交成功会留下 committed 记录），故提交点必已落定，
            // 记录停在 in_progress 只因 committed 改写失败 → **保留新目录**，只重试清理备份。
            commitSide(txn, target, bak);
            return;
        }
        // 指针不是本 profileId ⇒ 未提交：回滚目录；仅当 prevActive 是另一个配置时才还原指针。
        if (target.exists() && !fileOps.deleteRecursively(target)) {
            return;
        }
        if (!fileOps.rename(bak, target)) {
            return;
        }
        if (distinctPrev && !restoreActivePointer(txn.prevActive)) {
            return;   // 指针还原失败 → 保留记录待下次重试
        }
        finishTxn(txn.profileId);
    }

    /**
     * 是否存在**未了结**的目录替换现场；有则禁止继续覆盖导入（Codex 要求 5）。
     *
     * <p>先尽力恢复一次：可自愈的现场（如未提交但未真正替换、已提交只差清备份）会被就地了结，
     * 不留阻塞理由；只有**恢复失败**或**歧义并存**才拒绝继续——否则下一次导入会覆盖掉待恢复的数据。
     *
     * @return 阻塞原因；{@code null} 表示可继续
     */
    @Nullable
    String unresolvedSwapReason(@NonNull String profileId) {
        recoverProfileDirIfNeeded(profileId);

        File target = profileDir(profileId);
        File bak = bakDirOf(profileId);
        DirTxn txn = readTxn(profileId);
        ActivePointer p = readActivePointer();
        // 证据不足的旧格式歧义现场：必须走人工了结，文案要指向它（而不是含糊地说「未完成」）。
        if (txn != null && isAmbiguousLegacySite(txn, p, bak)) {
            return "检测到同名覆盖且无提交证据的歧义现场（新旧配置并存），已保留两份数据；"
                    + "请用「处理未决替换」选择保留当前目录或还原为备份";
        }
        // 用**统一判据**（记录自述 或 提交证据成立）：只看 txn.committed 会把「已提交但记录改写
        // 失败」误判为未完成，从而把一个可用配置永久阻塞。
        if (txn != null && !isCommitted(txn, p, readCommitWitness(profileId))) {
            return "上次目录替换未完成（未提交事务），已保留现场，请先排除磁盘占用再导入";
        }
        if (txn == null && !rollbackMarkerOf(profileId).exists() && target.exists() && bak.exists()) {
            return "检测到新旧配置并存且无事务记录，无法判定哪份应生效，请人工确认后再导入";
        }
        return null;
    }

    /**
     * 把激活指针写回指定值（{@code null} = 清除指针文件）。
     *
     * <p><b>本方法故意不写提交代次</b>：它不属于任何事务，伪造一个代次会让「指针代次 == 事务代次」
     * 这条提交证据失去意义。因此它**只允许被旧格式恢复路径调用**（那条路径的事务本就没有代次）。
     * 新的事务若要写指针，必须走 {@link #persistActive(String, String)} 并传入本次事务的代次。
     *
     * @return 是否确实落盘；失败时调用方**不得**清除事务记录，留待下次重试
     */
    boolean restoreActivePointer(@Nullable String prevActive) {
        File dst = new File(storeDir, FaceModelManager.ACTIVE_POINTER_FILE);
        if (prevActive == null) {
            //noinspection ResultOfMethodCallIgnored
            dst.delete();
            return !dst.exists();
        }
        return fileOps.writeSync(dst, prevActive.getBytes(StandardCharsets.UTF_8));
    }

    boolean ensureStoreDir() {
        return storeDir.isDirectory() || storeDir.mkdirs();
    }

    /**
     * 清理遗留临时残留：解压临时目录 {@code .tmp_<nano>} 与暂存目录 {@code .staging/}（任务 A4）。
     *
     * <p>此前**没有任何清理路径**：解压阶段（或其后任何时刻）进程被杀，临时目录就永久滞留在
     * `files/face_models/` 下——只被 `listProfiles()` 的点号前缀规则忽略，磁盘上却一直占着。
     *
     * <p>安全性：本方法只在**持 {@code dirLock}** 时调用，而 `importZip` 全程持锁，故不会误删
     * 正在使用的临时目录。前缀 {@code .tmp_} 在本目录内唯一标识解压临时目录（事务记录是
     * {@code .txn_*}、指针临时文件是 {@code active_profile.tmp}，均不匹配）。
     *
     * <p><b>已修复（同名歧义）</b>：事务记录 / 提交见证的临时文件原先放在 <b>顶层</b>，名字由
     * profileId 拼成（{@code .txn_<id>.tmp} / {@code .commit_<id>.tmp}）。而清扫只能按名字前缀匹配，
     * {@code isSafeDirName} 又放行点号——于是 profileId 恰为 {@code foo.tmp} 时，它的**活事务记录**
     * {@code .txn_foo.tmp} 与「profileId 为 foo 的临时文件」**同名**，按「{@code .txn_} 前缀 +
     * {@code .tmp} 后缀」清扫就会静默销毁一份活证据，把本可自动收敛的现场退化为必须人工了结的
     * 歧义现场。提交见证一侧当时只能靠「**刻意不进清扫**」自保，代价是「进程死在写入与改名之间」
     * 留下的半截文件永久滞留（一笔欠债）。
     *
     * <p>现在临时文件已迁入**名字恒定**的暂存子目录 {@code .staging/}（{@code .staging/txn/<profileId>}、
     * {@code .staging/commit/<profileId>}），子目录名与文件名都不含额外的点号后缀、且 {@code .staging}
     * 以点号开头，故**结构上**不可能与任何正式产物同名。因此 {@code .staging/} 里只可能是临时文件，
     * **整体清空**是纯正语义，也能安全地连带清掉提交见证的临时文件——上面那笔欠债就此还清。
     * （{@code .tmp_<nano>/} 的解压临时目录语义不变，仍单独清扫。）
     */
    void sweepStaleTempDirs() {
        File[] files = storeDir.listFiles();
        if (files == null) return;
        for (File f : files) {
            String n = f.getName();
            // ① 解压临时目录 .tmp_<nano>（动态名）；② 暂存目录 .staging（里面只可能是临时文件）。
            if (!n.startsWith(".tmp_") && !FaceModelManager.STAGING_DIR.equals(n)) continue;
            if (f.isDirectory()) {
                deleteRecursivelyQuietly(f);
            } else {
                // 万一被占成同名文件（非目录）：一并删掉，否则仍会挡路。
                //noinspection ResultOfMethodCallIgnored
                f.delete();
            }
        }
    }

    void deleteRecursivelyQuietly(@NonNull File f) {
        try {
            fileOps.deleteRecursively(f);
        } catch (Exception ignored) {
        }
    }

    /**
     * 递归删除；返回是否**确实已不存在**。
     *
     * <p>删除失败（文件被占用等）不抛错——多数调用方只需 best-effort 清理；但回滚路径必须据此
     * 判定「新目录是否真的清空」，否则会在 target 仍在时误判为可还原（第五轮审查 P1）。
     */
    static boolean deleteRecursively(@NonNull File f) {
        if (!f.exists()) return true;
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (File c : children) {
                    deleteRecursively(c);
                }
            }
        }
        //noinspection ResultOfMethodCallIgnored
        f.delete();
        return !f.exists();
    }

}
