package com.example.rk3288_opencv;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.lang.reflect.Field;
import java.lang.reflect.GenericArrayType;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.lang.reflect.ParameterizedType;
import java.lang.reflect.Type;
import java.lang.reflect.WildcardType;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

/**
 * FaceModelManager（任务 14 首批）单元测试：SAF ZIP 导入安全（Zip Slip / 文件数 / 256MiB 上限）、
 * manifest 契约校验、sha256 引脚、原子启用、native 自检门禁、失败保留原配置、profile 切换。
 *
 * <p>后续批次追加（见下文各节标题）：目录替换**事务记录**与提交代次、**提交见证**、**回滚意图标记**、
 * 实例级 {@code FileOps} 注入接缝、{@code .staging/} 暂存布局。本类 javadoc 的上述清单只是首批范围，
 * **不是**本文件覆盖的全部契约。
 *
 * <p>native 依赖通过 {@link FaceModelManager.NativeRuntime} 假实现注入，因此可在纯 JVM 运行，
 * 不加载 so。限额通过包内构造器注入小值，避免真的构造 256MiB 数据。
 */
/** FaceModelManager 域测试共享基座（Task 2.3 拆分）：夹具、FakeRuntime、ZIP/manifest 构造器与
 * 文件操作替身集中于此；四个拆分测试类继承本类，只保留各自的 @Test 用例（用例与断言逐条保留）。 */
public abstract class FaceModelManagerTestBase {


    static final String ABI = "arm64-v8a";
    static final String DET_PARAM = "scrfd.param";
    static final String DET_BIN = "scrfd.bin";
    static final String EMB_PARAM = "arcface.param";
    static final String EMB_BIN = "arcface.bin";

    /**
     * 事务代次测试常量。必须是 32 位小写 hex —— {@code isSafeTxnId} 会拒绝其它形态，
     * 而非法的代次会被降级为「无提交证据」，用错会静默改变用例语义。
     */
    static final String TXN_A = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    static final String TXN_B = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

    /**
     * 暂存目录名（与生产实现 {@code FaceModelManager.STAGING_DIR} 同名）。
     *
     * <p>此处用**字面量**而非引用生产常量：回归用例必须能在**旧实现**（尚无 {@code STAGING_DIR}）
     * 上编译并跑出断言失败（而非编译失败），否则无法呈现「先红后绿」。
     */
    static final String STAGING_DIR = ".staging";

    @Rule
    public TemporaryFolder tmp = new TemporaryFolder();

    // ---------- ⑱ 任务 A：目录替换事务记录 ----------

    /** 可注入失败的文件操作替身（任务 A 的 FileOps 接缝）。 */
    static final class FaultyFileOps implements FaceModelManager.FileOps {
        // ── 既有全局开关（语义逐字不变，既有用例零改动）────────────────────────────
        boolean failWrite;
        boolean failDelete;
        /** 只让「从 .tmp_ 解压目录改名到目标」这一步失败（迁就其它改名，如回滚的 bak→target）。 */
        boolean failRenameFromTmp;

        // ── 新增：可编程闸门（2026-09-17 外部审查修复）─────────────────────────────
        // 为什么需要：全局布尔**无法表达「第 1 次 writeSync 成功、第 2 次失败」**，而
        // 「提交改写失败 + 备份删除也失败」这个组合（P1 #1 的主证据）恰恰需要它。
        // 用「按内容匹配」而非「按调用序号」：与调用顺序解耦，重构不会让它悄悄失效。
        // （刻意**不**提供按序号的闸门：既无用例需要，又要求「失败也计数」才不漂移，是个隐患。）
        private final Map<String, Set<String>> failNameByOp = new HashMap<>();
        private final Set<String> failWriteIfContains = new HashSet<>();
        /** 只匹配**源文件名**的 rename 闸门（见 {@link #failRenameFromName}）。 */
        private final Set<String> failRenameFrom = new HashSet<>();
        /**
         * 只匹配 writeSync 目标**路径**（以 {@code '/'} 归一化）子串的闸门。
         *
         * <p>为什么需要它：临时文件迁入 {@code .staging/txn/<id>} 与 {@code .staging/commit/<id>} 后，
         * 二者的**文件名都是 profileId**，{@link #failWriteForName} 无法区分「事务记录的暂存文件」与
         * 「提交见证的暂存文件」，故改按所在子目录（{@code .staging/commit/...}）区分。
         */
        private final Set<String> failWritePathContains = new HashSet<>();
        /**
         * 只匹配 writeSync 目标**路径**子串、且要求「**先落半截内容再失败**」的闸门。
         *
         * <p>为什么需要它：{@code DEFAULT_FILE_OPS.writeSync} 是「先 {@code new FileOutputStream(f,false)}
         * 建/截断文件，再 {@code write}」，故真实的写失败（如磁盘写满）会**留下半截文件**；而普通闸门
         * （{@link #gated} 命中即 {@code return false}）**根本不建文件**，表达不了这一现场。临时文件
         * 迁入 {@code .staging/} 后，「半截文件由下次导入的清扫回收」是设计的承重前提，必须能构造它。
         */
        private final Set<String> failWritePartialPathContains = new HashSet<>();

        /**
         * 只让写往该文件名（如 "active_profile.tmp"）的 writeSync 失败。
         *
         * <p>⚠️ 不能用来区分 {@code .staging/txn/<id>} 与 {@code .staging/commit/<id>}（同名）；
         * 那种场合请用 {@link #failWriteForPathContains}。
         */
        void failWriteForName(String name) {
            failNameByOp.computeIfAbsent("write", k -> new HashSet<>()).add(name);
        }

        /**
         * 只让写往**路径**（{@code '/'} 归一化）包含该子串（如 {@code ".staging/commit/p2"}）的操作失败。
         *
         * <p>⚠️ 闸门看的是 {@link #gated} 的 {@code to} 参数，故对**任何**传入非空 {@code to} 的操作都生效
         * ——不止 {@code writeSync}，{@code moveReplace} 也一样。当前唯一用法 {@code ".staging/commit/p2"}
         * 只命中暂存路径（{@code moveReplace} 的目标是顶层正式名 {@code .commit_p2}，不含该子串），故不误伤。
         * 将来若改用更短的子串（如 {@code "commit"}），务必先确认它不会命中别处的 {@code to}。
         */
        void failWriteForPathContains(String pathSubstring) {
            failWritePathContains.add(pathSubstring.replace('\\', '/'));
        }

        /** 让写往路径含该子串的 writeSync **先落半截内容再失败**（还原真实写失败的磁盘现场）。 */
        void failWritePartialForPathContains(String pathSubstring) {
            failWritePartialPathContains.add(pathSubstring.replace('\\', '/'));
        }

        /** 只让内容包含该子串的 writeSync 失败（如 "state=committed"）。 */
        void failWriteIfContains(String needle) {
            failWriteIfContains.add(needle);
        }

        /** 只让删除该名字（如 ".bak_p1"）的 deleteRecursively 失败。 */
        void failDeleteForName(String name) {
            failNameByOp.computeIfAbsent("delete", k -> new HashSet<>()).add(name);
        }

        /**
         * 只让**改名目标**为该名字的 {@code moveReplace} 失败（如记录 {@code .txn_p1}、见证
         * {@code .commit_p2}）。
         *
         * <p>闸门读的是 {@link #gated} 的 {@code to.getName()}/{@code from.getName()}——{@code moveReplace}
         * 的源是暂存文件（名即 profileId）、目标是正式记录名，故用**正式名**注册即可唯一命中。
         */
        void failMoveReplaceForName(String name) {
            failNameByOp.computeIfAbsent("moveReplace", k -> new HashSet<>()).add(name);
        }

        /**
         * 只让**源文件名**为该名字的 rename 失败（如回滚的 {@code .bak_p2 → p2}）。
         *
         * <p>为什么必须只匹配源名：{@code .bak_<id>} 这个名字在两侧都出现——替换是
         * {@code <id> → .bak_<id>}（源名 {@code <id>}）、回滚是 {@code .bak_<id> → <id>}（源名
         * {@code .bak_<id>}）。按「源或目标」匹配会连替换那一步一起打断，导入在**替换之前**就中止，
         * 根本走不到要考的回滚分支。这里沿用既有 {@code failRenameFromTmp} 的「只看源名」口径。
         */
        void failRenameFromName(String name) {
            failRenameFrom.add(name);
        }

        /** 清空闸门（用例中途解除故障、再断言收敛时用）。 */
        void resetGates() {
            failNameByOp.clear();
            failWriteIfContains.clear();
            failRenameFrom.clear();
            failWritePathContains.clear();
            failWritePartialPathContains.clear();
        }

        /** 本次调用是否命中闸门。 */
        private boolean gated(String op, File from, File to, byte[] data) {
            Set<String> names = failNameByOp.get(op);
            if (names != null) {
                if (from != null && names.contains(from.getName())) return true;
                if (to != null && names.contains(to.getName())) return true;
            }
            if (matchesPath(failWritePathContains, to)) return true;
            if (data != null && !failWriteIfContains.isEmpty()) {
                String text = new String(data, StandardCharsets.UTF_8);
                for (String needle : failWriteIfContains) {
                    if (text.contains(needle)) return true;
                }
            }
            return false;
        }

        @Override
        public boolean rename(File from, File to) {
            if (failRenameFromTmp && from.getName().startsWith(".tmp_")) return false;
            if (failRenameFrom.contains(from.getName())) return false;
            return from.renameTo(to);
        }

        @Override
        public boolean moveReplace(File from, File to) {
            // **闸门命中时不得执行 to.delete()**：默认实现是先删目标再改名，但被闸门拦下时必须
            // 完全不动作——否则接缝自身会制造出生产路径不存在的破坏。
            if (gated("moveReplace", from, to, null)) return false;
            //noinspection ResultOfMethodCallIgnored
            to.delete();
            return from.renameTo(to);
        }

        @Override
        public boolean deleteRecursively(File f) {
            if (failDelete) return false;
            if (gated("delete", f, null, null)) return false;
            return deleteRecursivelyReal(f);
        }

        /** 目标路径（{@code '/'} 归一化）是否含集合中任一子串。 */
        private static boolean matchesPath(Set<String> needles, File f) {
            if (f == null || needles.isEmpty()) return false;
            String p = f.getPath().replace('\\', '/');
            for (String needle : needles) {
                if (p.contains(needle)) return true;
            }
            return false;
        }

        @Override
        public boolean writeSync(File f, byte[] data) {
            if (failWrite) return false;
            if (matchesPath(failWritePartialPathContains, f)) {
                // 先落半截再失败：还原 DEFAULT_FILE_OPS.writeSync 的真实语义（先建/截断文件再 write），
                // 普通闸门命中时**根本不建文件**，表达不了「留下半截临时文件」这一现场。
                try (java.io.FileOutputStream fos = new java.io.FileOutputStream(f, false)) {
                    fos.write(data, 0, Math.max(1, data.length / 2));
                    fos.flush();
                } catch (Exception ignored) {
                }
                return false;
            }
            if (gated("write", null, f, data)) return false;
            try (java.io.FileOutputStream fos = new java.io.FileOutputStream(f, false)) {
                fos.write(data);
                fos.flush();
                return true;
            } catch (Exception e) {
                return false;
            }
        }
    }

    static boolean deleteRecursivelyReal(File f) {
        if (!f.exists()) return true;
        if (f.isDirectory()) {
            File[] cs = f.listFiles();
            if (cs != null) for (File c : cs) deleteRecursivelyReal(c);
        }
        //noinspection ResultOfMethodCallIgnored
        f.delete();
        return !f.exists();
    }

    /**
     * 构造**旧格式**事务记录（**无 txnId 行**）：等同于本版本之前的代码写入的现场，
     * 恢复时走 {@code recoverTxnLegacy}（无提交证据可比对）。
     */
    static void writeTxnFile(File dir, String profileId, boolean hadOld,
                                     String prevActive, boolean committed) throws IOException {
        writeTxnFile(dir, profileId, hadOld, prevActive, committed, null);
    }

    /** 构造事务记录文件（与 DirTxn.encode() 同格式）；{@code txnId == null} 时不写该行。 */
    static void writeTxnFile(File dir, String profileId, boolean hadOld,
                                     String prevActive, boolean committed, String txnId)
            throws IOException {
        StringBuilder sb = new StringBuilder();
        sb.append("profileId=").append(profileId).append('\n');
        sb.append("hadOld=").append(hadOld).append('\n');
        sb.append("prevActive=").append(prevActive == null ? "" : prevActive).append('\n');
        if (txnId != null) {
            sb.append("txnId=").append(txnId).append('\n');
        }
        sb.append("state=").append(committed ? "committed" : "in_progress").append('\n');
        java.nio.file.Files.write(new File(dir, ".txn_" + profileId).toPath(),
                sb.toString().getBytes(StandardCharsets.UTF_8));
    }

    /** 旧格式激活指针：裸 profileId（无提交证据）。 */
    static void writeActivePointer(File dir, String profileId) throws IOException {
        java.nio.file.Files.write(new File(dir, FaceModelManager.ACTIVE_POINTER_FILE).toPath(),
                profileId.getBytes(StandardCharsets.UTF_8));
    }

    /** 新格式激活指针：{@code profileId=} + 可选 {@code txnId=}。 */
    static void writeActivePointer(File dir, String profileId, String txnId)
            throws IOException {
        String s = "profileId=" + profileId + "\n" + (txnId == null ? "" : "txnId=" + txnId + "\n");
        java.nio.file.Files.write(new File(dir, FaceModelManager.ACTIVE_POINTER_FILE).toPath(),
                s.getBytes(StandardCharsets.UTF_8));
    }

    /** 读回指针里的提交代次（断言用）；无该行或指针缺失返回 null。 */
    static String readPointerTxnId(File dir) throws IOException {
        File f = new File(dir, FaceModelManager.ACTIVE_POINTER_FILE);
        if (!f.isFile()) {
            return null;
        }
        for (String line : new String(readFile(f), StandardCharsets.UTF_8).split("\n")) {
            if (line.startsWith("txnId=")) {
                return line.substring("txnId=".length()).trim();
            }
        }
        return null;
    }

    /** 提交见证文件路径（与生产实现同名；实现若换名，夹具类用例会因「找不到见证」而判未提交 → 红）。 */
    static File commitWitnessOf(File dir, String profileId) {
        return new File(dir, FaceModelManager.COMMIT_WITNESS_PREFIX + profileId);
    }

    /** 构造提交见证文件；{@code txnId == null} 时不写该行（等价于「无证据」）。 */
    static void writeCommitWitness(File dir, String profileId, String txnId)
            throws IOException {
        String s = "profileId=" + profileId + "\n" + (txnId == null ? "" : "txnId=" + txnId + "\n");
        java.nio.file.Files.write(commitWitnessOf(dir, profileId).toPath(),
                s.getBytes(StandardCharsets.UTF_8));
    }

    /** 读回见证里的提交代次（断言用）；无该行或见证缺失返回 null。 */
    static String readCommitWitnessTxnId(File dir, String profileId) throws IOException {
        File f = commitWitnessOf(dir, profileId);
        if (!f.isFile()) {
            return null;
        }
        for (String line : new String(readFile(f), StandardCharsets.UTF_8).split("\n")) {
            if (line.startsWith("txnId=")) {
                return line.substring("txnId=".length()).trim();
            }
        }
        return null;
    }

    /**
     * 类型（含泛型）是否**提及**测试接缝 {@link FaceModelManager.FileOps}。
     *
     * <p>递归下探：{@code Class}（数组取组件类型）、{@link ParameterizedType}（递归每个实参）、
     * {@link GenericArrayType}（递归组件类型）、{@link WildcardType}（递归上界）。故
     * {@code Consumer<FileOps>} / {@code Map<String, FileOps>} / {@code Optional<FileOps>} /
     * {@code FileOps[]} / {@code ? extends FileOps} 均命中。
     *
     * <p><b>为何不下探 Holder 类内部</b>：本判据只作用于成员**自身声明的（泛型）类型**，不反射进任意
     * 自定义 Holder 类内部 —— 那是无界的，会把「任何持有接缝的类型」都算成接缝，误伤面失控。
     *
     * <p><b>已知代价（如实声明）</b>：递归会命中一批**合法**的静态常量（如 {@code private static final
     * Map<String, FileOps> DEFAULTS}）—— 那不是假红，而是**策略边界被推进**，需显式白名单 + 评审。
     * 不要为了绕过它而放行 {@code Map}/{@code Optional}（那等于把判据换回空气）。
     */
    static boolean mentionsSeamType(Type type) {
        if (type instanceof Class<?>) {
            Class<?> c = (Class<?>) type;
            if (c.isArray()) {
                return mentionsSeamType(c.getComponentType());
            }
            return FaceModelManager.FileOps.class.isAssignableFrom(c);
        }
        if (type instanceof ParameterizedType) {
            for (Type arg : ((ParameterizedType) type).getActualTypeArguments()) {
                if (mentionsSeamType(arg)) {
                    return true;
                }
            }
            return false;
        }
        if (type instanceof GenericArrayType) {
            return mentionsSeamType(((GenericArrayType) type).getGenericComponentType());
        }
        if (type instanceof WildcardType) {
            for (Type bound : ((WildcardType) type).getUpperBounds()) {
                if (mentionsSeamType(bound)) {
                    return true;
                }
            }
            return false;
        }
        return false;
    }

    /** 记录每次破坏性调用的替身（委托真实文件系统，使导入等流程仍能成功走完）。 */
    static final class RecordingFileOps implements FaceModelManager.FileOps {
        final java.util.List<String> attempted = new java.util.ArrayList<>();

        @Override
        public boolean rename(File from, File to) {
            attempted.add("rename:" + from.getName());
            return from.renameTo(to);
        }

        @Override
        public boolean moveReplace(File from, File to) {
            attempted.add("moveReplace:" + from.getName());
            //noinspection ResultOfMethodCallIgnored
            to.delete();
            return from.renameTo(to);
        }

        @Override
        public boolean deleteRecursively(File f) {
            attempted.add("delete:" + f.getName());
            return deleteRecursivelyReal(f);
        }

        @Override
        public boolean writeSync(File f, byte[] data) {
            attempted.add("write:" + f.getName());
            try (java.io.FileOutputStream fos = new java.io.FileOutputStream(f, false)) {
                fos.write(data);
                fos.flush();
                return true;
            } catch (Exception e) {
                return false;
            }
        }
    }

    // ---------- 夹具 ----------

    /** 按 flat 布局把 manifest 与模型文件写入目录（供构造磁盘现场使用）。 */
    static void writeProfileDir(File dir, String manifestJson, Map<String, byte[]> files)
            throws IOException {
        assertTrue("目录应可创建", dir.isDirectory() || dir.mkdirs());
        java.nio.file.Files.write(new File(dir, FaceModelManager.MANIFEST_FILE_NAME).toPath(),
                manifestJson.getBytes(StandardCharsets.UTF_8));
        for (Map.Entry<String, byte[]> e : files.entrySet()) {
            java.nio.file.Files.write(new File(dir, e.getKey()).toPath(), e.getValue());
        }
    }

    FaceModelManager manager(FakeRuntime rt) throws IOException {
        return new FaceModelManager(tmp.newFolder(), rt);
    }

    static Map<String, byte[]> defaultFiles(String tag) {
        Map<String, byte[]> m = new LinkedHashMap<>();
        m.put(DET_PARAM, ("det-param-" + tag).getBytes(StandardCharsets.UTF_8));
        m.put(DET_BIN, ("det-bin-" + tag).getBytes(StandardCharsets.UTF_8));
        m.put(EMB_PARAM, ("emb-param-" + tag).getBytes(StandardCharsets.UTF_8));
        m.put(EMB_BIN, ("emb-bin-" + tag).getBytes(StandardCharsets.UTF_8));
        return m;
    }

    static String manifest(String profileId, String abisJson, Map<String, byte[]> files,
                                   String license) throws Exception {
        return "{"
                + "\"schemaVersion\":1,"
                + "\"profileId\":\"" + profileId + "\","
                + "\"displayName\":\"" + profileId + " Display\","
                + "\"supportedAbis\":" + abisJson + ","
                + "\"detector\":{"
                + "\"param\":{\"path\":\"" + DET_PARAM + "\",\"sha256\":\"" + sha256(files.get(DET_PARAM)) + "\"},"
                + "\"bin\":{\"path\":\"" + DET_BIN + "\",\"sha256\":\"" + sha256(files.get(DET_BIN)) + "\"},"
                + "\"outputs\":[\"a\",\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\",\"i\"],"
                + "\"inputWidth\":640,\"inputHeight\":640},"
                + "\"embedder\":{"
                + "\"param\":{\"path\":\"" + EMB_PARAM + "\",\"sha256\":\"" + sha256(files.get(EMB_PARAM)) + "\"},"
                + "\"bin\":{\"path\":\"" + EMB_BIN + "\",\"sha256\":\"" + sha256(files.get(EMB_BIN)) + "\"},"
                + "\"inputWidth\":112,\"inputHeight\":112},"
                + "\"detectionConfidence\":0.5,\"nmsIou\":0.4,\"identitySimilarity\":0.4,"
                + "\"modelVersion\":\"1\",\"licenseId\":\"" + license + "\"}";
    }

    static Map<String, byte[]> entries(String prefix, String manifestJson,
                                               Map<String, byte[]> files) {
        Map<String, byte[]> out = new LinkedHashMap<>();
        out.put(prefix + FaceModelManager.MANIFEST_FILE_NAME, manifestJson.getBytes(StandardCharsets.UTF_8));
        for (Map.Entry<String, byte[]> e : files.entrySet()) {
            out.put(prefix + e.getKey(), e.getValue());
        }
        return out;
    }

    static byte[] zip(String prefix, String manifestJson, Map<String, byte[]> files)
            throws IOException {
        return zip(entries(prefix, manifestJson, files));
    }

    static byte[] zip(Map<String, byte[]> entries) throws IOException {
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        try (ZipOutputStream zos = new ZipOutputStream(bos)) {
            for (Map.Entry<String, byte[]> e : entries.entrySet()) {
                zos.putNextEntry(new ZipEntry(e.getKey()));
                zos.write(e.getValue());
                zos.closeEntry();
            }
        }
        return bos.toByteArray();
    }

    static InputStream stream(byte[] data) {
        return new ByteArrayInputStream(data);
    }

    static String sha256(byte[] data) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        byte[] d = md.digest(data);
        char[] hex = "0123456789abcdef".toCharArray();
        char[] out = new char[d.length * 2];
        for (int i = 0; i < d.length; i++) {
            int v = d[i] & 0xFF;
            out[i * 2] = hex[v >>> 4];
            out[i * 2 + 1] = hex[v & 0x0F];
        }
        return new String(out);
    }

    static byte[] readFile(File f) throws IOException {
        try (InputStream in = new java.io.FileInputStream(f)) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
            return out.toByteArray();
        }
    }

    static void writeText(File f, String s) throws IOException {
        try (java.io.FileOutputStream fos = new java.io.FileOutputStream(f, false)) {
            fos.write(s.getBytes(StandardCharsets.UTF_8));
        }
    }

    static void deleteRecursively(File f) {
        if (f.isDirectory()) {
            File[] ch = f.listFiles();
            if (ch != null) {
                for (File c : ch) {
                    deleteRecursively(c);
                }
            }
        }
        assertTrue("清理失败: " + f, f.delete());
    }

    /** 断言无临时/备份/指针残留，防半成品配置泄漏。 */
    static void assertNoTempArtifacts(File storeDir) {
        // 暂存目录独立判：它本身就带点号、名字合法，不能靠下面的前缀列表拦住；且必须**递归**检查，
        // 否则残缺临时文件会「躲进子目录」而漏检（会让「.staging 已空」这类断言变弱）。
        assertNoStagingFiles(storeDir);
        File[] ch = storeDir.listFiles();
        if (ch == null) {
            return;
        }
        for (File f : ch) {
            String n = f.getName();
            assertFalse("残留临时/备份内容: " + n,
                    n.startsWith(".tmp_") || n.startsWith(".bak_") || n.startsWith(".rollback_")
                            || n.startsWith(".txn_")
                            || n.startsWith(FaceModelManager.COMMIT_WITNESS_PREFIX)
                            || n.equals(FaceModelManager.ACTIVE_POINTER_FILE + ".tmp")
                            || n.equals(FaceModelManager.ACTIVE_POINTER_FILE + ".bak"));
        }
    }

    /**
     * 暂存目录 {@code .staging} 要么不存在、要么**递归地不含任何文件**（允许残留空目录）。
     *
     * <p>为何必须递归：临时文件迁入 {@code .staging/txn/} 与 {@code .staging/commit/}，若只查顶层
     * 就会漏掉躲在子目录里的半截文件——正是本次布局改造要防的「漏检」。
     */
    static void assertNoStagingFiles(File storeDir) {
        File staging = new File(storeDir, STAGING_DIR);
        assertFalse("暂存目录下不得残留任何文件（残缺临时文件不得躲进子目录漏检）",
                staging.exists() && containsRegularFile(staging));
    }

    /** {@code f} 自身或其任意后代是否为普通文件。 */
    static boolean containsRegularFile(File f) {
        if (f.isFile()) {
            return true;
        }
        File[] ch = f.listFiles();
        if (ch != null) {
            for (File c : ch) {
                if (containsRegularFile(c)) {
                    return true;
                }
            }
        }
        return false;
    }

    /** 可编程 native 假实现：ok=false 时 loadProfile 返回失败 JSON，validated=false 时只校验不通过。 */
    static final class FakeRuntime implements FaceModelManager.NativeRuntime {
        boolean ok = true;
        boolean validated = true;
        /** activateRuntime 成败开关（#2：失败时调用方须保留/回滚指针）。 */
        boolean activateOk = true;
        boolean activateEffective = true;
        String activateReason = "ok";
        int activateCalls = 0;
        String lastBaseDir;
        String lastManifest;
        String lastGalleryDir;
        String runtimeJson = "{\"ok\":true,\"profileValidated\":true,\"profileLoaded\":true,"
                + "\"effective\":true,\"reason\":\"ok\",\"embeddingDim\":512,"
                + "\"galleryCount\":0,\"enrollmentState\":\"IDLE\"}";

        @Override
        public String loadProfile(String manifestJson, String currentAbi) {
            lastManifest = manifestJson;
            if (ok) {
                return "{\"ok\":true,\"validated\":" + validated + ",\"staged\":true,"
                        + "\"effective\":false,\"profileId\":\"x\",\"modelVersion\":\"1\","
                        + "\"embeddingDim\":512}";
            }
            return "{\"ok\":false,\"error\":{\"code\":\"FACE_PROFILE_INVALID\",\"message\":\"bad\"}}";
        }

        @Override
        public String getRuntimeStatus() {
            return runtimeJson;
        }

        @Override
        public String activateRuntime(String manifestJson, String baseDir, String currentAbi,
                                      String galleryDir) {
            activateCalls++;
            lastBaseDir = baseDir;
            lastGalleryDir = galleryDir;
            if (activateOk) {
                return "{\"ok\":true,\"pending\":false,\"effective\":" + activateEffective
                        + ",\"reason\":\"" + activateReason + "\",\"generation\":1}";
            }
            return "{\"ok\":false,\"pending\":false,\"effective\":false,\"reason\":\""
                    + activateReason + "\",\"generation\":0,\"error\":{"
                    + "\"code\":\"FACE_RUNTIME_ACTIVATE_FAILED\",\"message\":\"reload failed\"}}";
        }
    }

    /** 记录 activateRuntime 调用的 native 假实现（loadProfile 恒 validated）。 */
    static final class RecordingRuntime implements FaceModelManager.NativeRuntime {
        int activateCalls = 0;
        String lastBaseDir;

        @Override
        public String loadProfile(String manifestJson, String currentAbi) {
            return "{\"ok\":true,\"validated\":true,\"staged\":true,\"effective\":false,"
                    + "\"profileId\":\"x\",\"modelVersion\":\"1\",\"embeddingDim\":512}";
        }

        @Override
        public String getRuntimeStatus() {
            return "{\"ok\":true,\"profileValidated\":true,\"effective\":true,\"embeddingDim\":512}";
        }

        @Override
        public String activateRuntime(String manifestJson, String baseDir, String currentAbi,
                                      String galleryDir) {
            activateCalls++;
            lastBaseDir = baseDir;
            return "{\"ok\":true,\"pending\":false,\"effective\":true,\"reason\":\"ok\"}";
        }
    }}
