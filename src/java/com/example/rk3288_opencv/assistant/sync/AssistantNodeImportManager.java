package com.example.rk3288_opencv.assistant.sync;

import com.example.rk3288_opencv.assistant.lock.OfflinePinVerifier;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.LinkedHashMap;
import java.util.Map;

/**
 * 节点配对配置导入管理器（W4-3 / E-03）：把 {@code assistant_pair_nodes.py} 生成的
 * {@code node_*_import.json} 解析、校验并原子写入应用私有存储（生产为 SharedPreferences
 * {@code assistant_runtime}，测试可注入内存 Storage）。
 *
 * <p>安全约束：
 * <ul>
 *   <li>输入有界（{@link #MAX_IMPORT_BYTES}）且严格 JSON 解析（拒绝截断、重复键、非对象根）；</li>
 *   <li>先完整校验全部字段、再单次 {@link Storage#commitAll(Map)} 原子提交，失败不污染原配置；</li>
 *   <li>返回原因码固定为常量，异常/结果消息绝不包含 JSON 原文、PSK、PIN 盐/哈希信封字段值；</li>
 *   <li>不引用 Android 类型，纯 JVM 单测可直接运行。</li>
 * </ul>
 */
public final class AssistantNodeImportManager {

    public static final String NODE_A = "node_a";
    public static final String NODE_B = "node_b";

    public static final int MAX_IMPORT_BYTES = 64 * 1024;
    public static final int MAX_PBKDF2_ITERATIONS = 1_000_000;
    public static final long MAX_SAFE_INTEGER = 9_007_199_254_740_991L;
    public static final int PSK_LENGTH_BYTES = 32;
    public static final int SALT_LENGTH_BYTES = 16;
    public static final int HASH_LENGTH_BYTES = 32;
    public static final int MAX_PORT = 65535;
    public static final int MAX_HOST_LENGTH = 255;

    public static final String KEY_NODE_ID = "node_id";
    public static final String KEY_NODE_IMPORT_CONFIGURED = "node_import_configured";
    public static final String KEY_ANCHOR_UTC_MS = "anchor_utc_ms";
    public static final String KEY_PEER_PSK_PREFIX = "peer_psk_";
    public static final String KEY_PEER_PSK_SUFFIX = "_b64";
    public static final String KEY_SYNC_LAPTOP_HOST = "sync_laptop_host";
    public static final String KEY_SYNC_LAPTOP_PORT = "sync_laptop_port";
    public static final String KEY_SYNC_PEER_HOST = "sync_peer_host";
    public static final String KEY_SYNC_PEER_PORT = "sync_peer_port";
    public static final String KEY_SYNC_PEER_LISTEN_PORT = "sync_peer_listen_port";
    /** 与 AssistantLockActivity.loadEnvelope(runtimePrefs, "emergency", true) 完全兼容的前缀。 */
    public static final String PIN_EMERGENCY_KEY_PREFIX = "pin_emergency_";

    public static final String DEFAULT_LAPTOP_HOST = "127.0.0.1";
    public static final String DEFAULT_PEER_HOST_FOR_A = "192.168.5.3";
    public static final String DEFAULT_PEER_HOST_FOR_B = "192.168.5.2";
    public static final String DEFAULT_PEER_LISTEN_HOST = "0.0.0.0";
    public static final String DEFAULT_LAPTOP_SERVER_ID = "laptop";
    public static final long DEFAULT_TICK_INTERVAL_MS = 100L;

    public static final String REASON_OK = "ok";
    public static final String REASON_NOT_FOUND = "not_found";
    public static final String REASON_TOO_LARGE = "too_large";
    public static final String REASON_IO_ERROR = "io_error";
    public static final String REASON_INVALID_JSON = "invalid_json";
    public static final String REASON_INVALID_VERSION = "invalid_version";
    public static final String REASON_INVALID_NODE_ID = "invalid_node_id";
    public static final String REASON_INVALID_PEER_PSKS = "invalid_peer_psks";
    public static final String REASON_INVALID_PSK = "invalid_psk";
    public static final String REASON_INVALID_PIN_ENVELOPE = "invalid_pin_envelope";
    public static final String REASON_INVALID_ANCHOR = "invalid_anchor";
    public static final String REASON_INVALID_NETWORK = "invalid_network";
    public static final String REASON_STORAGE_FAILED = "storage_failed";
    public static final String REASON_INVALID_BOM = "invalid_bom";
    public static final long MAX_PIN_VERSION = Integer.MAX_VALUE;

    private static final String KDF_PBKDF2_HMAC_SHA256 = OfflinePinVerifier.KDF_PBKDF2_HMAC_SHA256;
    private static final int MAX_JSON_DEPTH = 16;

    /** 应用私有存储抽象：生产由 Activity 用 SharedPreferences 适配，测试用内存 Map。 */
    public interface Storage {
        String getString(String key, String defaultValue);

        long getLong(String key, long defaultValue);

        int getInt(String key, int defaultValue);

        boolean getBoolean(String key, boolean defaultValue);

        /**
         * 单批次写入全部键值；失败抛 {@link IOException}。
         *
         * <p>注意：Android {@code SharedPreferences.Editor.commit()} 返回 false 时其内存副本
         * 可能已更新且无法由调用方回滚，因此生产适配器只能如实抛错、调用方据此 fail-closed
         * （例如保留 pending 导入文件供重试），不得宣称严格“全成或全败”。
         */
        void commitAll(Map<String, Object> values) throws IOException;
    }

    /** 导入结果摘要：只含非敏感字段（节点 ID / 原因码 / 是否写入锚点 / pending 清理结果）。 */
    public static final class ImportResult {
        public final boolean success;
        public final String reason;
        public final String nodeId;
        public final boolean anchorUpdated;
        /** consumePendingImport 语义：pending 文件是否已删除/不存在（其它入口恒为 true）。 */
        public final boolean pendingFileRemoved;

        private ImportResult(boolean success, String reason, String nodeId, boolean anchorUpdated,
                             boolean pendingFileRemoved) {
            this.success = success;
            this.reason = reason;
            this.nodeId = nodeId;
            this.anchorUpdated = anchorUpdated;
            this.pendingFileRemoved = pendingFileRemoved;
        }

        static ImportResult ok(String nodeId, boolean anchorUpdated) {
            return new ImportResult(true, REASON_OK, nodeId, anchorUpdated, true);
        }

        static ImportResult failure(String reason) {
            return new ImportResult(false, reason, "", false, true);
        }

        ImportResult withPendingFileRemoved(boolean removed) {
            return new ImportResult(success, reason, nodeId, anchorUpdated, removed);
        }

        public boolean isSuccess() {
            return success;
        }

        public String getReason() {
            return reason;
        }

        public String getNodeId() {
            return nodeId;
        }
    }

    private AssistantNodeImportManager() {}

    /** peer PSK 存储键：{@code peer_psk_<peerId>_b64}。 */
    public static String peerPskKey(String peerId) {
        return KEY_PEER_PSK_PREFIX + peerId + KEY_PEER_PSK_SUFFIX;
    }

    /** 对端节点 ID：node_a 的对端是 node_b，反之亦然；非法输入返回空串。 */
    public static String otherNodeId(String nodeId) {
        if (NODE_A.equals(nodeId)) return NODE_B;
        if (NODE_B.equals(nodeId)) return NODE_A;
        return "";
    }

    /**
     * 解析并校验导入 JSON 后单批原子写入 storage。任何校验失败都返回 {@code success=false}
     * 且不调用 commitAll（零污染）；不抛异常、不泄露任何秘密值。
     */
    public static ImportResult importJson(String json, Storage storage) {
        if (storage == null) {
            return ImportResult.failure(REASON_STORAGE_FAILED);
        }
        if (json == null) {
            return ImportResult.failure(REASON_INVALID_JSON);
        }
        if (json.length() > MAX_IMPORT_BYTES) {
            return ImportResult.failure(REASON_TOO_LARGE);
        }
        if (!json.isEmpty() && json.charAt(0) == '\uFEFF') {
            // UTF-8 BOM 显式拒绝（fail-closed），避免解析器把 BOM 当普通字符产生歧义。
            return ImportResult.failure(REASON_INVALID_BOM);
        }
        final Parsed parsed;
        try {
            parsed = parseAndValidate(json);
        } catch (ImportRejected rejected) {
            return ImportResult.failure(rejected.reason);
        } catch (RuntimeException e) {
            return ImportResult.failure(REASON_INVALID_JSON);
        }
        try {
            storage.commitAll(parsed.values);
        } catch (IOException | RuntimeException e) {
            return ImportResult.failure(REASON_STORAGE_FAILED);
        }
        return ImportResult.ok(parsed.nodeId, parsed.anchorUpdated);
    }

    /** 从文件读取（限长）并导入；成功后不删除文件，由调用方决定。 */
    public static ImportResult importFile(File file, Storage storage) {
        if (file == null || !file.isFile()) {
            return ImportResult.failure(REASON_NOT_FOUND);
        }
        final byte[] data;
        try {
            data = readBounded(file, MAX_IMPORT_BYTES);
        } catch (IOException e) {
            return ImportResult.failure(REASON_IO_ERROR);
        }
        if (data == null) {
            return ImportResult.failure(REASON_TOO_LARGE);
        }
        return importJson(new String(data, StandardCharsets.UTF_8), storage);
    }

    /**
     * 消费 ADB 脚本落地的 pending 导入文件（{@code files/node_import.json}）：文件不存在返回
     * not_found；存在则读取解析并原子导入。
     *
     * <p>清理策略（M-1）：导入成功或校验失败（无效配置/过大）时尽力删除 pending（隔离损坏
     * 数据，避免重复失败与敏感文件残留）；{@code storage_failed}（commit 失败）与
     * {@code io_error} 时**保留 pending 供重试**，删除结果写入
     * {@link ImportResult#pendingFileRemoved} 供调用方记录。失败不污染既有配置、不抛异常。
     */
    public static ImportResult consumePendingImport(File pendingFile, Storage storage) {
        if (pendingFile == null || !pendingFile.isFile()) {
            return ImportResult.failure(REASON_NOT_FOUND).withPendingFileRemoved(true);
        }
        ImportResult result;
        try {
            byte[] data = readBounded(pendingFile, MAX_IMPORT_BYTES);
            if (data == null) {
                result = ImportResult.failure(REASON_TOO_LARGE);
            } else {
                result = importJson(new String(data, StandardCharsets.UTF_8), storage);
            }
        } catch (IOException e) {
            result = ImportResult.failure(REASON_IO_ERROR);
        } catch (RuntimeException e) {
            result = ImportResult.failure(REASON_INVALID_JSON);
        }
        final boolean retainPending = !result.success && (
                REASON_STORAGE_FAILED.equals(result.reason)
                        || REASON_IO_ERROR.equals(result.reason));
        if (retainPending) {
            return result.withPendingFileRemoved(false);
        }
        boolean removed = false;
        try {
            removed = pendingFile.delete() || !pendingFile.exists();
        } catch (RuntimeException ignored) {
            removed = !pendingFile.exists();
        }
        return result.withPendingFileRemoved(removed);
    }

    /** 检查必要键齐全且合法（fail-closed：任一键缺失/损坏返回 false）。 */
    public static boolean hasValidImportedConfig(Storage storage) {
        if (storage == null) {
            return false;
        }
        try {
            if (!storage.getBoolean(KEY_NODE_IMPORT_CONFIGURED, false)) {
                return false;
            }
            String nodeId = storage.getString(KEY_NODE_ID, "");
            if (!NODE_A.equals(nodeId) && !NODE_B.equals(nodeId)) {
                return false;
            }
            String other = otherNodeId(nodeId);
            if (strictBase64Decode(storage.getString(peerPskKey("laptop"), ""), PSK_LENGTH_BYTES) == null) {
                return false;
            }
            if (strictBase64Decode(storage.getString(peerPskKey(other), ""), PSK_LENGTH_BYTES) == null) {
                return false;
            }
            if (!storage.getBoolean(PIN_EMERGENCY_KEY_PREFIX + "configured", false)) {
                return false;
            }
            long version = storage.getLong(PIN_EMERGENCY_KEY_PREFIX + "version", 0L);
            if (version <= 0L || version > MAX_PIN_VERSION) {
                return false;
            }
            int iterations = storage.getInt(PIN_EMERGENCY_KEY_PREFIX + "iterations", 0);
            if (iterations < OfflinePinVerifier.MIN_PBKDF2_ITERATIONS
                    || iterations > MAX_PBKDF2_ITERATIONS) {
                return false;
            }
            if (strictBase64Decode(
                    storage.getString(PIN_EMERGENCY_KEY_PREFIX + "salt_b64", ""), SALT_LENGTH_BYTES) == null) {
                return false;
            }
            if (strictBase64Decode(
                    storage.getString(PIN_EMERGENCY_KEY_PREFIX + "hash_b64", ""), HASH_LENGTH_BYTES) == null) {
                return false;
            }
            return true;
        } catch (RuntimeException e) {
            return false;
        }
    }

    /**
     * 从已导入配置构建 {@link NodeSyncCoordinator.NodeConfig}；无效/损坏返回 null（fail-closed）。
     * 默认 {@code laptopHost=127.0.0.1}、laptop/peer 端口 0（未配置不主动连）、
     * peer 默认地址 node_a→192.168.5.3、node_b→192.168.5.2，监听 0.0.0.0 允许局域网 P2P。
     */
    public static NodeSyncCoordinator.NodeConfig buildNodeConfig(Storage storage) {
        if (!hasValidImportedConfig(storage)) {
            return null;
        }
        try {
            String nodeId = storage.getString(KEY_NODE_ID, "");
            String other = otherNodeId(nodeId);
            if (other.isEmpty()) {
                return null;
            }
            byte[] laptopKey = strictBase64Decode(
                    storage.getString(peerPskKey("laptop"), ""), PSK_LENGTH_BYTES);
            byte[] peerKey = strictBase64Decode(
                    storage.getString(peerPskKey(other), ""), PSK_LENGTH_BYTES);
            if (laptopKey == null || peerKey == null) {
                return null;
            }
            String laptopHost = storage.getString(KEY_SYNC_LAPTOP_HOST, DEFAULT_LAPTOP_HOST);
            if (laptopHost == null || laptopHost.isEmpty()) {
                laptopHost = DEFAULT_LAPTOP_HOST;
            }
            if (!isValidHost(laptopHost)) {
                return null;
            }
            String defaultPeerHost = NODE_A.equals(nodeId)
                    ? DEFAULT_PEER_HOST_FOR_A : DEFAULT_PEER_HOST_FOR_B;
            String peerHost = storage.getString(KEY_SYNC_PEER_HOST, defaultPeerHost);
            if (peerHost == null || peerHost.isEmpty()) {
                peerHost = defaultPeerHost;
            }
            if (!isValidHost(peerHost)) {
                return null;
            }
            int laptopPort = storage.getInt(KEY_SYNC_LAPTOP_PORT, 0);
            int peerPort = storage.getInt(KEY_SYNC_PEER_PORT, 0);
            int peerListenPort = storage.getInt(KEY_SYNC_PEER_LISTEN_PORT, 0);
            if (!isValidPort(laptopPort) || !isValidPort(peerPort) || !isValidPort(peerListenPort)) {
                return null;
            }
            NodeSyncCoordinator.NodeConfig cfg = new NodeSyncCoordinator.NodeConfig();
            cfg.localNodeId = nodeId;
            cfg.laptopPairKey32 = laptopKey;
            cfg.peerPairKey32 = peerKey;
            cfg.laptopServerId = DEFAULT_LAPTOP_SERVER_ID;
            cfg.laptopHost = laptopHost;
            cfg.laptopPort = laptopPort;
            cfg.peerNodeId = other;
            cfg.peerHost = peerHost;
            cfg.peerPort = peerPort;
            cfg.peerListenEnabled = true;
            cfg.peerListenHost = DEFAULT_PEER_LISTEN_HOST;
            cfg.peerListenPort = peerListenPort;
            cfg.utcClockMs = null;
            cfg.runBackgroundThread = true;
            cfg.tickIntervalMs = DEFAULT_TICK_INTERVAL_MS;
            return cfg;
        } catch (RuntimeException e) {
            return null;
        }
    }

    // ---------------------------------------------------------------------
    // 校验与解析
    // ---------------------------------------------------------------------

    private static final class ImportRejected extends Exception {
        final String reason;

        ImportRejected(String reason) {
            super(reason);
            this.reason = reason;
        }
    }

    private static final class Parsed {
        final Map<String, Object> values;
        final String nodeId;
        final boolean anchorUpdated;

        Parsed(Map<String, Object> values, String nodeId, boolean anchorUpdated) {
            this.values = values;
            this.nodeId = nodeId;
            this.anchorUpdated = anchorUpdated;
        }
    }

    private static Parsed parseAndValidate(String json) throws ImportRejected {
        final Object rootObj;
        try {
            rootObj = new StrictJsonParser(json).parseRoot();
        } catch (JsonSyntax error) {
            throw new ImportRejected(REASON_INVALID_JSON);
        }
        if (!(rootObj instanceof Map)) {
            throw new ImportRejected(REASON_INVALID_JSON);
        }
        final Map<?, ?> root = (Map<?, ?>) rootObj;

        final Long version = asLong(root.get("version"));
        if (version == null || version < 1L || version > Integer.MAX_VALUE) {
            throw new ImportRejected(REASON_INVALID_VERSION);
        }

        final Object nodeIdObj = root.get("node_id");
        if (!(nodeIdObj instanceof String)) {
            throw new ImportRejected(REASON_INVALID_NODE_ID);
        }
        final String nodeId = (String) nodeIdObj;
        if (!NODE_A.equals(nodeId) && !NODE_B.equals(nodeId)) {
            throw new ImportRejected(REASON_INVALID_NODE_ID);
        }
        final String otherNode = otherNodeId(nodeId);

        final Object peerObj = root.get("peerPsks");
        if (!(peerObj instanceof Map)) {
            throw new ImportRejected(REASON_INVALID_PEER_PSKS);
        }
        final Map<?, ?> peerMap = (Map<?, ?>) peerObj;
        if (peerMap.size() != 2 || !peerMap.containsKey("laptop")
                || !peerMap.containsKey(otherNode)) {
            throw new ImportRejected(REASON_INVALID_PEER_PSKS);
        }
        for (Object keyObj : peerMap.keySet()) {
            if (!(keyObj instanceof String)) {
                throw new ImportRejected(REASON_INVALID_PEER_PSKS);
            }
            String key = (String) keyObj;
            if (!"laptop".equals(key) && !otherNode.equals(key)) {
                throw new ImportRejected(REASON_INVALID_PEER_PSKS);
            }
        }
        final byte[] laptopKey = decodePsk(peerMap.get("laptop"));
        final byte[] peerKey = decodePsk(peerMap.get(otherNode));

        final Object pinObj = root.get("emergencyPin");
        if (!(pinObj instanceof Map)) {
            throw new ImportRejected(REASON_INVALID_PIN_ENVELOPE);
        }
        final Map<?, ?> pin = (Map<?, ?>) pinObj;
        final Long pinVersion = asLong(pin.get("version"));
        if (pinVersion == null || pinVersion < 1L || pinVersion > Integer.MAX_VALUE) {
            throw new ImportRejected(REASON_INVALID_PIN_ENVELOPE);
        }
        final Object kdfObj = pin.get("kdf");
        if (!(kdfObj instanceof String) || !KDF_PBKDF2_HMAC_SHA256.equals(kdfObj)) {
            throw new ImportRejected(REASON_INVALID_PIN_ENVELOPE);
        }
        final Long iterations = asLong(pin.get("iterations"));
        if (iterations == null
                || iterations < OfflinePinVerifier.MIN_PBKDF2_ITERATIONS
                || iterations > MAX_PBKDF2_ITERATIONS) {
            throw new ImportRejected(REASON_INVALID_PIN_ENVELOPE);
        }
        final Object saltObj = pin.get("saltB64");
        if (!(saltObj instanceof String)) {
            throw new ImportRejected(REASON_INVALID_PIN_ENVELOPE);
        }
        final byte[] salt = strictBase64Decode((String) saltObj, SALT_LENGTH_BYTES);
        if (salt == null) {
            throw new ImportRejected(REASON_INVALID_PIN_ENVELOPE);
        }
        final Object hashObj = pin.get("hashB64");
        if (!(hashObj instanceof String)) {
            throw new ImportRejected(REASON_INVALID_PIN_ENVELOPE);
        }
        final byte[] hash = strictBase64Decode((String) hashObj, HASH_LENGTH_BYTES);
        if (hash == null) {
            throw new ImportRejected(REASON_INVALID_PIN_ENVELOPE);
        }
        if (!Boolean.TRUE.equals(pin.get("isEmergency"))) {
            throw new ImportRejected(REASON_INVALID_PIN_ENVELOPE);
        }

        Long anchor = null;
        if (root.containsKey("anchor_utc_ms")) {
            anchor = asLong(root.get("anchor_utc_ms"));
            if (anchor == null || anchor <= 0L || anchor > MAX_SAFE_INTEGER) {
                throw new ImportRejected(REASON_INVALID_ANCHOR);
            }
        }

        String laptopHost = null;
        if (root.containsKey("laptopHost")) {
            laptopHost = requireHost(root.get("laptopHost"));
        }
        Integer laptopPort = null;
        if (root.containsKey("laptopPort")) {
            laptopPort = requirePort(root.get("laptopPort"));
        }
        String peerHost = null;
        if (root.containsKey("peerHost")) {
            peerHost = requireHost(root.get("peerHost"));
        }
        Integer peerPort = null;
        if (root.containsKey("peerPort")) {
            peerPort = requirePort(root.get("peerPort"));
        }
        Integer peerListenPort = null;
        if (root.containsKey("peerListenPort")) {
            peerListenPort = requirePort(root.get("peerListenPort"));
        }

        final Map<String, Object> values = new LinkedHashMap<>();
        values.put(KEY_NODE_IMPORT_CONFIGURED, Boolean.TRUE);
        values.put(KEY_NODE_ID, nodeId);
        values.put(peerPskKey("laptop"), encodeBase64(laptopKey));
        values.put(peerPskKey(otherNode), encodeBase64(peerKey));
        values.put(PIN_EMERGENCY_KEY_PREFIX + "configured", Boolean.TRUE);
        values.put(PIN_EMERGENCY_KEY_PREFIX + "version", pinVersion);
        values.put(PIN_EMERGENCY_KEY_PREFIX + "iterations", Integer.valueOf(iterations.intValue()));
        values.put(PIN_EMERGENCY_KEY_PREFIX + "salt_b64", encodeBase64(salt));
        values.put(PIN_EMERGENCY_KEY_PREFIX + "hash_b64", encodeBase64(hash));
        if (anchor != null) {
            values.put(KEY_ANCHOR_UTC_MS, anchor);
        }
        if (laptopHost != null) {
            values.put(KEY_SYNC_LAPTOP_HOST, laptopHost);
        }
        if (laptopPort != null) {
            values.put(KEY_SYNC_LAPTOP_PORT, laptopPort);
        }
        if (peerHost != null) {
            values.put(KEY_SYNC_PEER_HOST, peerHost);
        }
        if (peerPort != null) {
            values.put(KEY_SYNC_PEER_PORT, peerPort);
        }
        if (peerListenPort != null) {
            values.put(KEY_SYNC_PEER_LISTEN_PORT, peerListenPort);
        }
        return new Parsed(values, nodeId, anchor != null);
    }

    private static byte[] decodePsk(Object value) throws ImportRejected {
        if (!(value instanceof String)) {
            throw new ImportRejected(REASON_INVALID_PSK);
        }
        byte[] key = strictBase64Decode((String) value, PSK_LENGTH_BYTES);
        if (key == null) {
            throw new ImportRejected(REASON_INVALID_PSK);
        }
        return key;
    }

    private static String requireHost(Object value) throws ImportRejected {
        if (!(value instanceof String) || !isValidHost((String) value)) {
            throw new ImportRejected(REASON_INVALID_NETWORK);
        }
        return (String) value;
    }

    private static Integer requirePort(Object value) throws ImportRejected {
        Long port = asLong(value);
        if (port == null || port < 0L || port > MAX_PORT) {
            throw new ImportRejected(REASON_INVALID_NETWORK);
        }
        return Integer.valueOf(port.intValue());
    }

    private static boolean isValidPort(int port) {
        return port >= 0 && port <= MAX_PORT;
    }

    private static boolean isValidHost(String host) {
        if (host == null) {
            return false;
        }
        final int len = host.length();
        if (len < 1 || len > MAX_HOST_LENGTH) {
            return false;
        }
        // 括号 IPv6：[...]
        if (host.indexOf('[') >= 0 || host.indexOf(']') >= 0) {
            if (len < 4 || host.charAt(0) != '[' || host.charAt(len - 1) != ']') {
                return false;
            }
            return isValidIpv6(host.substring(1, len - 1));
        }
        int colons = 0;
        for (int i = 0; i < len; i++) {
            if (host.charAt(i) == ':') {
                colons++;
            }
        }
        if (colons >= 2) {
            return isValidIpv6(host);
        }
        if (colons == 1) {
            return false;  // 主机字段不含端口；IPv4:port / host:port 一律拒绝
        }
        boolean digitsAndDotsOnly = true;
        for (int i = 0; i < len; i++) {
            char c = host.charAt(i);
            if (!((c >= '0' && c <= '9') || c == '.')) {
                digitsAndDotsOnly = false;
                break;
            }
        }
        if (digitsAndDotsOnly) {
            return isValidIpv4(host);
        }
        return isValidHostname(host);
    }

    private static boolean isValidIpv4(String host) {
        String[] parts = host.split("\\.", -1);
        if (parts.length != 4) {
            return false;
        }
        for (String part : parts) {
            if (part.isEmpty() || part.length() > 3) {
                return false;
            }
            int value = 0;
            for (int i = 0; i < part.length(); i++) {
                char c = part.charAt(i);
                if (c < '0' || c > '9') {
                    return false;
                }
                value = value * 10 + (c - '0');
            }
            if (value > 255) {
                return false;
            }
        }
        return true;
    }

    private static boolean isValidHostname(String host) {
        if (host.length() > 253) {
            return false;
        }
        String[] labels = host.split("\\.", -1);
        for (String label : labels) {
            int n = label.length();
            if (n < 1 || n > 63) {
                return false;
            }
            for (int i = 0; i < n; i++) {
                char c = label.charAt(i);
                boolean alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                        || (c >= '0' && c <= '9');
                if (alnum || c == '-') {
                    if (c == '-' && (i == 0 || i == n - 1)) {
                        return false;
                    }
                    continue;
                }
                return false;
            }
        }
        return true;
    }

    /** 轻量 IPv6 字面量校验（禁止空白/控制字符/非 hex 字符；不触发 DNS 解析）。 */
    private static boolean isValidIpv6(String host) {
        final int len = host.length();
        if (len < 2 || len > 45) {
            return false;
        }
        int doubleColon = 0;
        int i = 0;
        while (i < len) {
            char c = host.charAt(i);
            if (c == ':') {
                if (i + 1 < len && host.charAt(i + 1) == ':') {
                    if (doubleColon > 0) {
                        return false;
                    }
                    doubleColon++;
                    i += 2;
                    continue;
                }
                if (i == 0 || i == len - 1 || host.charAt(i - 1) == ':'
                        || host.charAt(i + 1) == ':') {
                    return false;
                }
                i++;
                continue;
            }
            if (isHex(c)) {
                i++;
                continue;
            }
            if (c == '.') {
                // 仅允许内嵌 IPv4 尾部（简化：校验到段尾是否为合法 IPv4）。
                int tailStart = i;
                while (tailStart > 0 && host.charAt(tailStart - 1) != ':') {
                    tailStart--;
                }
                return isValidIpv4(host.substring(tailStart));
            }
            return false;
        }
        return true;
    }

    private static boolean isHex(char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }

    private static Long asLong(Object value) {
        return value instanceof Long ? (Long) value : null;
    }

    private static byte[] readBounded(File file, int maxBytes) throws IOException {
        FileInputStream in = new FileInputStream(file);
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) >= 0) {
                if (bos.size() + n > maxBytes) {
                    return null;
                }
                bos.write(buf, 0, n);
            }
            return bos.toByteArray();
        } finally {
            in.close();
        }
    }

    // ---------------------------------------------------------------------
    // 严格有界 JSON 解析器（仅标准 JSON；拒绝重复键/截断/非对象根/过深嵌套）
    // ---------------------------------------------------------------------

    private static final class JsonSyntax extends Exception {
        JsonSyntax() {
            super("invalid_json");
        }
    }

    private static final class StrictJsonParser {
        private final String s;
        private int pos;

        StrictJsonParser(String s) {
            this.s = s;
        }

        Object parseRoot() throws JsonSyntax {
            Object value = parseValue(0);
            skipWs();
            if (pos != s.length()) {
                throw new JsonSyntax();
            }
            return value;
        }

        private void skipWs() {
            while (pos < s.length()) {
                char c = s.charAt(pos);
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                    pos++;
                } else {
                    break;
                }
            }
        }

        private Object parseValue(int depth) throws JsonSyntax {
            if (depth > MAX_JSON_DEPTH) {
                throw new JsonSyntax();
            }
            skipWs();
            if (pos >= s.length()) {
                throw new JsonSyntax();
            }
            char c = s.charAt(pos);
            switch (c) {
                case '{':
                    return parseObject(depth);
                case '[':
                    return parseArray(depth);
                case '"':
                    return parseString();
                case 't':
                    expectLiteral("true");
                    return Boolean.TRUE;
                case 'f':
                    expectLiteral("false");
                    return Boolean.FALSE;
                case 'n':
                    expectLiteral("null");
                    return null;
                default:
                    if (c == '-' || (c >= '0' && c <= '9')) {
                        return parseNumber();
                    }
                    throw new JsonSyntax();
            }
        }

        private void expectLiteral(String literal) throws JsonSyntax {
            if (!s.startsWith(literal, pos)) {
                throw new JsonSyntax();
            }
            pos += literal.length();
        }

        private Map<String, Object> parseObject(int depth) throws JsonSyntax {
            pos++;  // '{'
            Map<String, Object> map = new LinkedHashMap<>();
            skipWs();
            if (pos < s.length() && s.charAt(pos) == '}') {
                pos++;
                return map;
            }
            while (true) {
                skipWs();
                if (pos >= s.length() || s.charAt(pos) != '"') {
                    throw new JsonSyntax();
                }
                String key = parseString();
                skipWs();
                if (pos >= s.length() || s.charAt(pos) != ':') {
                    throw new JsonSyntax();
                }
                pos++;
                Object value = parseValue(depth + 1);
                if (map.containsKey(key)) {
                    throw new JsonSyntax();  // 重复键 fail-closed
                }
                map.put(key, value);
                skipWs();
                if (pos >= s.length()) {
                    throw new JsonSyntax();
                }
                char c = s.charAt(pos);
                if (c == ',') {
                    pos++;
                    continue;
                }
                if (c == '}') {
                    pos++;
                    return map;
                }
                throw new JsonSyntax();
            }
        }

        private java.util.List<Object> parseArray(int depth) throws JsonSyntax {
            pos++;  // '['
            java.util.List<Object> list = new java.util.ArrayList<>();
            skipWs();
            if (pos < s.length() && s.charAt(pos) == ']') {
                pos++;
                return list;
            }
            while (true) {
                list.add(parseValue(depth + 1));
                skipWs();
                if (pos >= s.length()) {
                    throw new JsonSyntax();
                }
                char c = s.charAt(pos);
                if (c == ',') {
                    pos++;
                    continue;
                }
                if (c == ']') {
                    pos++;
                    return list;
                }
                throw new JsonSyntax();
            }
        }

        private String parseString() throws JsonSyntax {
            pos++;  // opening quote
            StringBuilder out = new StringBuilder();
            while (pos < s.length()) {
                char c = s.charAt(pos++);
                if (c == '"') {
                    return out.toString();
                }
                if (c < 0x20) {
                    throw new JsonSyntax();
                }
                if (c != '\\') {
                    out.append(c);
                    continue;
                }
                if (pos >= s.length()) {
                    throw new JsonSyntax();
                }
                char esc = s.charAt(pos++);
                switch (esc) {
                    case '"': out.append('"'); break;
                    case '\\': out.append('\\'); break;
                    case '/': out.append('/'); break;
                    case 'b': out.append('\b'); break;
                    case 'f': out.append('\f'); break;
                    case 'n': out.append('\n'); break;
                    case 'r': out.append('\r'); break;
                    case 't': out.append('\t'); break;
                    case 'u': {
                        if (pos + 4 > s.length()) {
                            throw new JsonSyntax();
                        }
                        int code = 0;
                        for (int k = 0; k < 4; k++) {
                            int digit = hexDigit(s.charAt(pos + k));
                            if (digit < 0) {
                                throw new JsonSyntax();
                            }
                            code = (code << 4) | digit;
                        }
                        pos += 4;
                        out.append((char) code);
                        break;
                    }
                    default:
                        throw new JsonSyntax();
                }
            }
            throw new JsonSyntax();
        }

        private int hexDigit(char h) {
            if (h >= '0' && h <= '9') return h - '0';
            if (h >= 'a' && h <= 'f') return h - 'a' + 10;
            if (h >= 'A' && h <= 'F') return h - 'A' + 10;
            return -1;
        }

        private Object parseNumber() throws JsonSyntax {
            final int start = pos;
            if (pos < s.length() && s.charAt(pos) == '-') {
                pos++;
            }
            if (pos >= s.length()) {
                throw new JsonSyntax();
            }
            char first = s.charAt(pos);
            if (first == '0') {
                pos++;
            } else if (first >= '1' && first <= '9') {
                pos++;
                while (pos < s.length() && isDigit(s.charAt(pos))) pos++;
            } else {
                throw new JsonSyntax();
            }
            boolean integral = true;
            if (pos < s.length() && s.charAt(pos) == '.') {
                integral = false;
                pos++;
                final int fracStart = pos;
                while (pos < s.length() && isDigit(s.charAt(pos))) pos++;
                if (pos == fracStart) throw new JsonSyntax();
            }
            if (pos < s.length() && (s.charAt(pos) == 'e' || s.charAt(pos) == 'E')) {
                integral = false;
                pos++;
                if (pos < s.length() && (s.charAt(pos) == '+' || s.charAt(pos) == '-')) pos++;
                final int expStart = pos;
                while (pos < s.length() && isDigit(s.charAt(pos))) pos++;
                if (pos == expStart) throw new JsonSyntax();
            }
            String text = s.substring(start, pos);
            try {
                if (integral) {
                    return Long.valueOf(text);
                }
                double value = Double.parseDouble(text);
                if (Double.isNaN(value) || Double.isInfinite(value)) {
                    throw new JsonSyntax();
                }
                return Double.valueOf(value);
            } catch (NumberFormatException e) {
                throw new JsonSyntax();
            }
        }

        private boolean isDigit(char c) {
            return c >= '0' && c <= '9';
        }
    }

    // ---------------------------------------------------------------------
    // 严格 Base64（标准字母表；不接受空白/非法字符；校验填充与未使用位）
    // ---------------------------------------------------------------------

    private static String encodeBase64(byte[] data) {
        final char[] table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/".toCharArray();
        StringBuilder sb = new StringBuilder(((data.length + 2) / 3) * 4);
        int i = 0;
        while (i + 3 <= data.length) {
            int v = ((data[i] & 0xFF) << 16) | ((data[i + 1] & 0xFF) << 8) | (data[i + 2] & 0xFF);
            sb.append(table[(v >>> 18) & 0x3F]).append(table[(v >>> 12) & 0x3F])
                    .append(table[(v >>> 6) & 0x3F]).append(table[v & 0x3F]);
            i += 3;
        }
        int rest = data.length - i;
        if (rest == 1) {
            int v = (data[i] & 0xFF) << 16;
            sb.append(table[(v >>> 18) & 0x3F]).append(table[(v >>> 12) & 0x3F]).append("==");
        } else if (rest == 2) {
            int v = ((data[i] & 0xFF) << 16) | ((data[i + 1] & 0xFF) << 8);
            sb.append(table[(v >>> 18) & 0x3F]).append(table[(v >>> 12) & 0x3F])
                    .append(table[(v >>> 6) & 0x3F]).append('=');
        }
        return sb.toString();
    }

    private static byte[] strictBase64Decode(String s, int expectedLength) {
        if (s == null || expectedLength <= 0) return null;
        final int n = s.length();
        if (n == 0) return null;
        int pad = 0;
        while (pad < 2 && n - 1 - pad >= 0 && s.charAt(n - 1 - pad) == '=') {
            pad++;
        }
        if (pad > 0 && (n % 4) != 0) return null;
        final int dataLen = n - pad;
        if (dataLen == 0 || (dataLen % 4) == 1) return null;
        if (pad > 0 && (dataLen % 4 == 0 || dataLen % 4 == 1)) return null;
        if (dataLen * 6 / 8 != expectedLength) return null;
        final byte[] out = new byte[expectedLength];
        int acc = 0;
        int bits = 0;
        int oi = 0;
        for (int i = 0; i < dataLen; i++) {
            int v = base64Value(s.charAt(i));
            if (v < 0) return null;
            acc = (acc << 6) | v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                if (oi >= out.length) return null;
                out[oi++] = (byte) ((acc >>> bits) & 0xFF);
            }
        }
        if (oi != out.length) return null;
        if (bits > 0 && (acc & ((1 << bits) - 1)) != 0) {
            return null;  // 非规范尾部填充位
        }
        return out;
    }

    private static int base64Value(char c) {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    }
}
