package com.example.rk3288_opencv.assistant;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.UUID;

/**
 * 设备侧助手本地存储（A3-1）：待办条目单一文件持久化。
 *
 * <p>文件格式（UTF-8 文本，避免依赖 Android framework 类以便 JVM 单测直接运行）：
 * 首行 {@code VF_ASSISTANT_STORE_V1}；随后每条待办一行制表符分隔字段
 * {@code TODO\tid\tdocRev\tlastWriter\tcompleted\tdeleted\tconflict\ttitleHex\tnoteHex}。
 * 可选追加一行锁屏策略授权白名单 {@code POLICY\t<userId 的 UTF-8 hex，逗号分隔>}
 * （仅列表非空时写入；旧文件缺该行时加载为空白名单）。
 * save() 采用「写入同目录 .tmp → fsync → 重命名替换」；load() 对缺文件按空库处理，
 * 对损坏头部/行抛 IOException（不静默把损坏库当空库）。
 */
public final class AssistantLocalStore {

    public static final String FILE_HEADER = "VF_ASSISTANT_STORE_V1";
    /** 锁屏策略授权白名单行前缀（W4-1）：{@code POLICY\t<userId 的 UTF-8 hex，逗号分隔>}。 */
    public static final String POLICY_LINE_PREFIX = "POLICY\t";
    /** 授权白名单条目数上限（超出 fail-closed 拒绝）。 */
    public static final int MAX_AUTHORIZED_USER_IDS = 64;
    /** 单个授权 userId 字符长度上限（超出 fail-closed 拒绝）。 */
    public static final int MAX_AUTHORIZED_USER_ID_LENGTH = 128;

    private final File file;
    private final Object lock = new Object();
    private final List<AssistantTodoItem> todos = new ArrayList<>();
    private final List<String> authorizedUserIds = new ArrayList<>();

    public AssistantLocalStore(File file) {
        if (file == null) {
            throw new IllegalArgumentException("file == null");
        }
        this.file = file;
    }

    public File getFile() {
        return file;
    }

    public void load() throws IOException {
        synchronized (lock) {
            todos.clear();
            authorizedUserIds.clear();
            if (!file.exists()) {
                return;
            }
            String text = new String(readAll(file), StandardCharsets.UTF_8);
            String[] lines = text.split("\n", -1);
            if (lines.length == 0 || !stripCr(lines[0]).equals(FILE_HEADER)) {
                throw new IOException("助手存储文件头非法");
            }
            List<AssistantTodoItem> parsed = new ArrayList<>();
            List<String> parsedAuthorized = null;
            for (int i = 1; i < lines.length; i++) {
                String line = stripCr(lines[i]);
                if (line.trim().isEmpty()) {
                    continue;
                }
                if (line.startsWith(POLICY_LINE_PREFIX)) {
                    if (parsedAuthorized != null) {
                        throw new IOException("助手存储 POLICY 行重复: " + (i + 1));
                    }
                    parsedAuthorized = parsePolicyLine(line, i + 1);
                    continue;
                }
                parsed.add(parseLine(line, i + 1));
            }
            todos.addAll(parsed);
            if (parsedAuthorized != null) {
                authorizedUserIds.addAll(parsedAuthorized);
            }
        }
    }

    public void save() throws IOException {
        synchronized (lock) {
            final File absolute = file.getAbsoluteFile();
            final File parent = absolute.getParentFile();
            if (parent != null && !parent.exists() && !parent.mkdirs()) {
                throw new IOException("无法创建助手存储目录");
            }
            StringBuilder sb = new StringBuilder();
            sb.append(FILE_HEADER).append('\n');
            for (AssistantTodoItem t : todos) {
                sb.append("TODO\t")
                        .append(t.todoId).append('\t')
                        .append(t.docRev).append('\t')
                        .append(AssistantTodoItem.nz(t.lastWriter)).append('\t')
                        .append(t.completed ? '1' : '0').append('\t')
                        .append(t.deleted ? '1' : '0').append('\t')
                        .append(t.isConflictCopy ? '1' : '0').append('\t')
                        .append(hexEncode(AssistantTodoItem.nz(t.title).getBytes(StandardCharsets.UTF_8))).append('\t')
                        .append(hexEncode(AssistantTodoItem.nz(t.note).getBytes(StandardCharsets.UTF_8))).append('\n');
            }
            if (!authorizedUserIds.isEmpty()) {
                sb.append(POLICY_LINE_PREFIX);
                for (int i = 0; i < authorizedUserIds.size(); i++) {
                    if (i > 0) {
                        sb.append(',');
                    }
                    sb.append(hexEncode(authorizedUserIds.get(i).getBytes(StandardCharsets.UTF_8)));
                }
                sb.append('\n');
            }
            final byte[] data = sb.toString().getBytes(StandardCharsets.UTF_8);
            final File tmp = new File(parent, absolute.getName() + ".tmp");
            FileOutputStream out = new FileOutputStream(tmp, false);
            try {
                out.write(data);
                out.flush();
                out.getFD().sync();
            } finally {
                out.close();
            }
            if (!tmp.renameTo(absolute)) {
                if (absolute.exists() && !absolute.delete()) {
                    tmp.delete();
                    throw new IOException("无法替换助手存储文件");
                }
                if (!tmp.renameTo(absolute)) {
                    tmp.delete();
                    throw new IOException("无法重命名助手存储临时文件");
                }
            }
        }
    }

    public List<AssistantTodoItem> listTodos(boolean includeDeleted) {
        synchronized (lock) {
            List<AssistantTodoItem> out = new ArrayList<>();
            for (AssistantTodoItem t : todos) {
                if (!includeDeleted && t.deleted) {
                    continue;
                }
                out.add(t.copy());
            }
            return out;
        }
    }

    /**
     * 设置锁屏策略授权白名单（W4-1）：trim、丢弃空项并去重；null/空列表视为清空。
     * 条目数超过 {@link #MAX_AUTHORIZED_USER_IDS} 或单个 userId 超过
     * {@link #MAX_AUTHORIZED_USER_ID_LENGTH} 时抛 {@link IllegalArgumentException} 且不改动原值
     * （与 {@link #load()} 的 file 解析限制一致，避免写入自身无法读回的文件）。
     * 仅改内存，落盘由调用方 {@link #save()} 完成。
     */
    public void setAuthorizedUserIds(List<String> ids) {
        List<String> normalized = new ArrayList<>();
        if (ids != null) {
            for (String raw : ids) {
                if (raw == null) {
                    continue;
                }
                String id = raw.trim();
                if (id.isEmpty() || normalized.contains(id)) {
                    continue;
                }
                if (id.length() > MAX_AUTHORIZED_USER_ID_LENGTH) {
                    throw new IllegalArgumentException("authorized_user_id_too_long");
                }
                if (normalized.size() >= MAX_AUTHORIZED_USER_IDS) {
                    throw new IllegalArgumentException("authorized_user_ids_too_many");
                }
                normalized.add(id);
            }
        }
        synchronized (lock) {
            authorizedUserIds.clear();
            authorizedUserIds.addAll(normalized);
        }
    }

    /** 锁屏策略授权白名单只读副本；改动副本不影响存储内部状态。 */
    public List<String> getAuthorizedUserIds() {
        synchronized (lock) {
            return new ArrayList<>(authorizedUserIds);
        }
    }

    public AssistantTodoItem getTodo(String todoId) {
        synchronized (lock) {
            int index = indexOf(todoId);
            return index < 0 ? null : todos.get(index).copy();
        }
    }

    /**
     * 本地新增/编辑：新建 docRev=1，同 ID 再编辑 docRev=既有+1；空 todoId 生成 UUID。
     *
     * <p>本地编辑的归属一律记为 {@code localNodeId}：调用方常把同步得到的旧条目（可能由 laptop
     * 或对端写入）原样回传，若沿用旧 {@code lastWriter} 会让冲突裁决与归属失真。仅当
     * {@code localNodeId} 非法时才回退到 {@code draft.lastWriter}。
     */
    public AssistantTodoItem upsertLocal(AssistantTodoItem draft, String localNodeId) {
        if (draft == null) {
            throw new IllegalArgumentException("draft == null");
        }
        String writer = AssistantTodoItem.nz(localNodeId);
        if (!AssistantTodoMergeEngine.isValidNodeId(writer)) {
            writer = AssistantTodoItem.nz(draft.lastWriter);
        }
        if (!AssistantTodoMergeEngine.isValidNodeId(writer)) {
            throw new IllegalArgumentException("invalid writer: " + writer);
        }
        synchronized (lock) {
            AssistantTodoItem saved = draft.copy();
            saved.title = AssistantTodoItem.nz(saved.title);
            saved.note = AssistantTodoItem.nz(saved.note);
            saved.lastWriter = writer;
            String id = AssistantTodoItem.nz(saved.todoId);
            int index = id.isEmpty() ? -1 : indexOf(id);
            if (index >= 0) {
                saved.todoId = id;
                saved.docRev = todos.get(index).docRev + 1L;
                todos.set(index, saved);
            } else {
                if (id.isEmpty()) {
                    saved.todoId = UUID.randomUUID().toString();
                }
                saved.docRev = 1L;
                todos.add(saved);
            }
            return saved.copy();
        }
    }

    /** 合并远端待办并把有效结果/冲突副本写回内存列表（落盘由调用方 save()）。 */
    public AssistantTodoMergeEngine.MergeResult mergeRemote(AssistantTodoItem remote, long baseRev,
                                                            String localNodeId) {
        if (remote == null) {
            throw new IllegalArgumentException("remote == null");
        }
        synchronized (lock) {
            final String remoteId = AssistantTodoItem.nz(remote.todoId);
            final int index = remoteId.isEmpty() ? -1 : indexOf(remoteId);
            final AssistantTodoItem local = index >= 0 ? todos.get(index) : null;
            AssistantTodoMergeEngine.MergeResult result =
                    AssistantTodoMergeEngine.merge(local, remote, baseRev, localNodeId);
            if (index >= 0) {
                todos.set(index, result.effective.copy());
            } else {
                todos.add(result.effective.copy());
            }
            if (result.conflict && result.conflictCopy != null) {
                todos.add(result.conflictCopy.copy());
            }
            return result;
        }
    }

    private int indexOf(String todoId) {
        for (int i = 0; i < todos.size(); i++) {
            if (todos.get(i).todoId.equals(todoId)) {
                return i;
            }
        }
        return -1;
    }

    private static AssistantTodoItem parseLine(String line, int lineNo) throws IOException {
        String[] f = line.split("\t", -1);
        if (f.length != 9 || !"TODO".equals(f[0])) {
            throw new IOException("助手存储行损坏: " + lineNo);
        }
        AssistantTodoItem t = new AssistantTodoItem();
        t.todoId = f[1];
        if (t.todoId.isEmpty()) {
            throw new IOException("助手存储 todoId 为空: " + lineNo);
        }
        try {
            t.docRev = Long.parseLong(f[2]);
        } catch (NumberFormatException e) {
            throw new IOException("助手存储 docRev 非法: " + lineNo);
        }
        t.lastWriter = f[3];
        t.completed = parseFlag(f[4], lineNo);
        t.deleted = parseFlag(f[5], lineNo);
        t.isConflictCopy = parseFlag(f[6], lineNo);
        t.title = new String(hexDecode(f[7], lineNo), StandardCharsets.UTF_8);
        t.note = new String(hexDecode(f[8], lineNo), StandardCharsets.UTF_8);
        return t;
    }

    private static boolean parseFlag(String field, int lineNo) throws IOException {
        if ("1".equals(field)) return true;
        if ("0".equals(field)) return false;
        throw new IOException("助手存储布尔字段非法: " + lineNo);
    }

    /**
     * 解析 POLICY 行（W4-1）：恰好 2 段，第二段为逗号分隔的 UTF-8 hex userId。
     * 每个 userId 先 hex 解码再 trim、同行去重；空项、非法 hex、超长（&gt;
     * {@link #MAX_AUTHORIZED_USER_ID_LENGTH}）或条目过多（&gt; {@link #MAX_AUTHORIZED_USER_IDS}）
     * 一律抛 IOException（fail-closed，不静默当空白名单）。
     */
    private static List<String> parsePolicyLine(String line, int lineNo) throws IOException {
        String[] f = line.split("\t", -1);
        if (f.length != 2 || !"POLICY".equals(f[0]) || f[1].isEmpty()) {
            throw new IOException("助手存储 POLICY 行损坏: " + lineNo);
        }
        List<String> out = new ArrayList<>();
        String[] tokens = f[1].split(",", -1);
        for (String token : tokens) {
            if (token.isEmpty()) {
                throw new IOException("助手存储 POLICY 行损坏: " + lineNo);
            }
            String userId = new String(hexDecode(token, lineNo), StandardCharsets.UTF_8).trim();
            if (userId.isEmpty()) {
                throw new IOException("助手存储 POLICY userId 为空: " + lineNo);
            }
            if (userId.length() > MAX_AUTHORIZED_USER_ID_LENGTH) {
                throw new IOException("助手存储 POLICY userId 过长: " + lineNo);
            }
            if (out.contains(userId)) {
                continue;
            }
            if (out.size() >= MAX_AUTHORIZED_USER_IDS) {
                throw new IOException("助手存储 POLICY 条目过多: " + lineNo);
            }
            out.add(userId);
        }
        return out;
    }

    private static String stripCr(String s) {
        return s.endsWith("\r") ? s.substring(0, s.length() - 1) : s;
    }

    private static byte[] readAll(File f) throws IOException {
        FileInputStream in = new FileInputStream(f);
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) >= 0) {
                bos.write(buf, 0, n);
            }
            return bos.toByteArray();
        } finally {
            in.close();
        }
    }

    private static String hexEncode(byte[] bytes) {
        final char[] digits = "0123456789abcdef".toCharArray();
        char[] out = new char[bytes.length * 2];
        for (int i = 0; i < bytes.length; i++) {
            int v = bytes[i] & 0xFF;
            out[i * 2] = digits[v >>> 4];
            out[i * 2 + 1] = digits[v & 0x0F];
        }
        return new String(out);
    }

    private static byte[] hexDecode(String hex, int lineNo) throws IOException {
        if ((hex.length() & 1) != 0) {
            throw new IOException("助手存储十六进制字段损坏: " + lineNo);
        }
        byte[] out = new byte[hex.length() / 2];
        for (int i = 0; i < out.length; i++) {
            int hi = Character.digit(hex.charAt(i * 2), 16);
            int lo = Character.digit(hex.charAt(i * 2 + 1), 16);
            if (hi < 0 || lo < 0) {
                throw new IOException("助手存储十六进制字段损坏: " + lineNo);
            }
            out[i] = (byte) ((hi << 4) | lo);
        }
        return out;
    }
}
