package com.example.rk3288_opencv.assistant.sync;

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;
import static org.junit.Assert.fail;

import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.AssistantTodoItem;
import com.example.rk3288_opencv.assistant.feed.AssistantFeedCard;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Base64;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/** W4-3（E-03）：节点导入管理器 fail-closed 校验/原子写入与本地 CARD 卡片缓存。 */
public class AssistantNodeImportManagerTest {

    @Rule
    public TemporaryFolder tmp = new TemporaryFolder();

    private static final byte[] LAPTOP_KEY = filled(0x11);
    private static final byte[] PEER_KEY = filled(0x22);
    private static final byte[] SALT = filled(0x33, 16);
    private static final byte[] HASH = filled(0x44, 32);
    private static final long ANCHOR_UTC = 1_797_518_400_000L;

    private static final String LAPTOP_B64 = b64(LAPTOP_KEY);
    private static final String PEER_B64 = b64(PEER_KEY);
    private static final String SALT_B64 = b64(SALT);
    private static final String HASH_B64 = b64(HASH);

    private static final String GOOD_PIN = "\"emergencyPin\":{\"version\":1,"
            + "\"kdf\":\"pbkdf2-hmac-sha256\",\"iterations\":210000,"
            + "\"saltB64\":\"" + SALT_B64 + "\",\"hashB64\":\"" + HASH_B64 + "\","
            + "\"isEmergency\":true}";
    private static final String GOOD_PSKS_A = "\"peerPsks\":{\"laptop\":\"" + LAPTOP_B64
            + "\",\"node_b\":\"" + PEER_B64 + "\"}";
    private static final String GOOD_PSKS_B = "\"peerPsks\":{\"laptop\":\"" + LAPTOP_B64
            + "\",\"node_a\":\"" + PEER_B64 + "\"}";

    private static byte[] filled(int fill) {
        return filled(fill, 32);
    }

    private static byte[] filled(int fill, int len) {
        byte[] out = new byte[len];
        Arrays.fill(out, (byte) fill);
        return out;
    }

    private static String b64(byte[] data) {
        return Base64.getEncoder().encodeToString(data);
    }

    private static String validNodeA(String extra) {
        return "{\"version\":1,\"node_id\":\"node_a\"," + GOOD_PSKS_A + "," + GOOD_PIN
                + (extra == null || extra.isEmpty() ? "" : "," + extra) + "}";
    }

    private static String validNodeB(String extra) {
        return "{\"version\":1,\"node_id\":\"node_b\"," + GOOD_PSKS_B + "," + GOOD_PIN
                + (extra == null || extra.isEmpty() ? "" : "," + extra) + "}";
    }

    /** 内存 Storage：记录 commit 次数与全部键值，供原子性/零泄露断言。 */
    static final class MemStorage implements AssistantNodeImportManager.Storage {
        final Map<String, Object> map = new HashMap<>();
        int commitCalls;
        boolean failCommit;

        @Override
        public String getString(String key, String defaultValue) {
            Object v = map.get(key);
            return v instanceof String ? (String) v : defaultValue;
        }

        @Override
        public long getLong(String key, long defaultValue) {
            Object v = map.get(key);
            return v instanceof Long ? (Long) v : defaultValue;
        }

        @Override
        public int getInt(String key, int defaultValue) {
            Object v = map.get(key);
            return v instanceof Integer ? (Integer) v : defaultValue;
        }

        @Override
        public boolean getBoolean(String key, boolean defaultValue) {
            Object v = map.get(key);
            return v instanceof Boolean ? (Boolean) v : defaultValue;
        }

        @Override
        public void commitAll(Map<String, Object> values) throws IOException {
            commitCalls++;
            if (failCommit) {
                throw new IOException("commit_failed");
            }
            map.putAll(values);
        }

        Map<String, Object> snapshot() {
            return new HashMap<>(map);
        }
    }

    private static void assertNoSecretLeak(String text) {
        if (text == null) return;
        assertFalse("结果/异常不得包含 PSK 密文", text.contains(LAPTOP_B64) || text.contains(PEER_B64));
        assertFalse("结果/异常不得包含 PIN 盐/哈希", text.contains(SALT_B64) || text.contains(HASH_B64));
        assertFalse("结果/异常不得包含 JSON 原文", text.contains("{") || text.contains("\"node_id\""));
    }

    // ---------------------------------------------------------------------
    // 合法导入与 NodeConfig 映射
    // ---------------------------------------------------------------------

    @Test
    public void validNodeAImportWritesKeysAndBuildsNodeConfig() throws Exception {
        MemStorage storage = new MemStorage();
        AssistantNodeImportManager.ImportResult result = AssistantNodeImportManager.importJson(
                validNodeA("\"anchor_utc_ms\":" + ANCHOR_UTC), storage);

        assertTrue("合法 node_a 导入包应成功", result.success);
        assertEquals(AssistantNodeImportManager.REASON_OK, result.reason);
        assertEquals("node_a", result.nodeId);
        assertTrue(result.anchorUpdated);
        assertEquals(1, storage.commitCalls);

        assertEquals("node_a", storage.map.get("node_id"));
        assertEquals(Boolean.TRUE, storage.map.get("node_import_configured"));
        assertEquals(LAPTOP_B64, storage.map.get("peer_psk_laptop_b64"));
        assertEquals(PEER_B64, storage.map.get("peer_psk_node_b_b64"));
        assertEquals(Boolean.TRUE, storage.map.get("pin_emergency_configured"));
        assertEquals(1L, storage.map.get("pin_emergency_version"));
        assertEquals(210000, storage.map.get("pin_emergency_iterations"));
        assertEquals(SALT_B64, storage.map.get("pin_emergency_salt_b64"));
        assertEquals(HASH_B64, storage.map.get("pin_emergency_hash_b64"));
        assertEquals(ANCHOR_UTC, storage.map.get("anchor_utc_ms"));

        assertTrue(AssistantNodeImportManager.hasValidImportedConfig(storage));
        NodeSyncCoordinator.NodeConfig cfg = AssistantNodeImportManager.buildNodeConfig(storage);
        assertNotNull(cfg);
        assertEquals("node_a", cfg.localNodeId);
        assertArrayEquals(LAPTOP_KEY, cfg.laptopPairKey32);
        assertEquals("node_b", cfg.peerNodeId);
        assertArrayEquals(PEER_KEY, cfg.peerPairKey32);
        assertEquals("laptop", cfg.laptopServerId);
        assertEquals("127.0.0.1", cfg.laptopHost);
        assertEquals(0, cfg.laptopPort);
        assertEquals("192.168.5.3", cfg.peerHost);
        assertEquals(0, cfg.peerPort);
        assertTrue(cfg.peerListenEnabled);
        assertEquals("0.0.0.0", cfg.peerListenHost);
        assertEquals(0, cfg.peerListenPort);
        assertNull(cfg.utcClockMs);
        assertTrue(cfg.runBackgroundThread);
        assertEquals(100L, cfg.tickIntervalMs);
    }

    @Test
    public void nodeBImportMapsPeerKeysDefaultsAndOptionalNetworkFields() throws Exception {
        MemStorage storage = new MemStorage();
        String extra = "\"anchor_utc_ms\":" + ANCHOR_UTC
                + ",\"laptopHost\":\"192.168.5.10\",\"laptopPort\":9000"
                + ",\"peerHost\":\"192.168.5.2\",\"peerPort\":9001"
                + ",\"peerListenPort\":9002";
        AssistantNodeImportManager.ImportResult result =
                AssistantNodeImportManager.importJson(validNodeB(extra), storage);
        assertTrue(result.success);
        assertEquals("node_b", result.nodeId);
        assertEquals(PEER_B64, storage.map.get("peer_psk_node_a_b64"));
        assertEquals(LAPTOP_B64, storage.map.get("peer_psk_laptop_b64"));

        NodeSyncCoordinator.NodeConfig cfg = AssistantNodeImportManager.buildNodeConfig(storage);
        assertNotNull(cfg);
        assertEquals("node_b", cfg.localNodeId);
        assertEquals("node_a", cfg.peerNodeId);
        assertArrayEquals(LAPTOP_KEY, cfg.laptopPairKey32);
        assertArrayEquals(PEER_KEY, cfg.peerPairKey32);
        assertEquals("192.168.5.10", cfg.laptopHost);
        assertEquals(9000, cfg.laptopPort);
        assertEquals("192.168.5.2", cfg.peerHost);
        assertEquals(9001, cfg.peerPort);
        assertEquals(9002, cfg.peerListenPort);
        assertEquals("0.0.0.0", cfg.peerListenHost);

        // 无网络字段时 node_b 默认对端地址为机 A（192.168.5.2）。
        MemStorage defaults = new MemStorage();
        assertTrue(AssistantNodeImportManager.importJson(validNodeB(""), defaults).success);
        NodeSyncCoordinator.NodeConfig defaultCfg =
                AssistantNodeImportManager.buildNodeConfig(defaults);
        assertNotNull(defaultCfg);
        assertEquals("192.168.5.2", defaultCfg.peerHost);
        assertEquals("127.0.0.1", defaultCfg.laptopHost);
        assertEquals(0, defaultCfg.peerPort);

        // M-10：合法 IPv6 字面量允许，非法主机格式已在拒绝用例中覆盖。
        MemStorage ipv6 = new MemStorage();
        assertTrue(AssistantNodeImportManager.importJson(
                validNodeA("\"laptopHost\":\"[::1]\",\"peerHost\":\"fe80::1\""), ipv6).success);
        NodeSyncCoordinator.NodeConfig ipv6Cfg = AssistantNodeImportManager.buildNodeConfig(ipv6);
        assertNotNull(ipv6Cfg);
        assertEquals("[::1]", ipv6Cfg.laptopHost);
        assertEquals("fe80::1", ipv6Cfg.peerHost);
    }

    @Test
    public void importFileAndConsumePendingImportDeletePendingFileOnSuccess() throws Exception {
        MemStorage storage = new MemStorage();
        File file = new File(tmp.newFolder("pending"), "node_import.json");
        Files.write(file.toPath(), validNodeA("").getBytes(StandardCharsets.UTF_8));

        AssistantNodeImportManager.ImportResult fromFile =
                AssistantNodeImportManager.importFile(file, storage);
        assertTrue(fromFile.success);
        assertTrue("importFile 不负责删除，文件应仍存在", file.exists());

        MemStorage storage2 = new MemStorage();
        AssistantNodeImportManager.ImportResult consumed =
                AssistantNodeImportManager.consumePendingImport(file, storage2);
        assertTrue(consumed.success);
        assertTrue("成功消费应报告 pending 已清理", consumed.pendingFileRemoved);
        assertFalse("成功消费后必须删除 pending 文件", file.exists());
        assertTrue(AssistantNodeImportManager.hasValidImportedConfig(storage2));

        // 文件不存在：notFound，不抛异常。
        AssistantNodeImportManager.ImportResult missing =
                AssistantNodeImportManager.consumePendingImport(file, new MemStorage());
        assertFalse(missing.success);
        assertEquals(AssistantNodeImportManager.REASON_NOT_FOUND, missing.reason);

        // 损坏 pending：拒绝、删除隔离、不污染既有配置。
        MemStorage existing = new MemStorage();
        assertTrue(AssistantNodeImportManager.importJson(validNodeA(""), existing).success);
        Map<String, Object> before = existing.snapshot();
        int commitsBefore = existing.commitCalls;
        File corrupt = new File(tmp.newFolder("corrupt"), "node_import.json");
        Files.write(corrupt.toPath(), "{broken".getBytes(StandardCharsets.UTF_8));
        AssistantNodeImportManager.ImportResult bad =
                AssistantNodeImportManager.consumePendingImport(corrupt, existing);
        assertFalse(bad.success);
        assertTrue("校验失败的 pending 应被删除隔离", bad.pendingFileRemoved);
        assertFalse("损坏 pending 应被删除隔离", corrupt.exists());
        assertEquals(before, existing.snapshot());
        assertEquals(commitsBefore, existing.commitCalls);
        assertNoSecretLeak(bad.reason);
    }

    // ---------------------------------------------------------------------
    // fail-closed：非法输入拒绝且原配置零污染
    // ---------------------------------------------------------------------

    @Test
    public void rejectsInvalidInputsWithoutMutatingExistingConfig() throws Exception {
        String valid = validNodeA("\"anchor_utc_ms\":" + ANCHOR_UTC);
        List<String> invalidInputs = new ArrayList<>();
        invalidInputs.add("{broken");
        invalidInputs.add("");
        invalidInputs.add("[]");
        invalidInputs.add("null");
        invalidInputs.add(validNodeA("").replace("{\"version\":1,", "{\"version\":0,"));
        invalidInputs.add(validNodeA("").replace("{\"version\":1,", "{\"version\":1.5,"));
        invalidInputs.add(validNodeA("").replace("\"version\":1,\"node_id\"", "\"node_id\""));
        invalidInputs.add(validNodeA("").replace("\"node_id\":\"node_a\"", "\"node_id\":\"node_c\""));
        invalidInputs.add(validNodeA("").replace("\"node_id\":\"node_a\",", ""));
        invalidInputs.add(validNodeA("").replace(GOOD_PSKS_A + ",", ""));
        invalidInputs.add(validNodeA("").replace("\"laptop\":\"" + LAPTOP_B64 + "\",", ""));
        invalidInputs.add(validNodeA("").replace("\"node_b\":\"" + PEER_B64 + "\"",
                "\"node_a\":\"" + PEER_B64 + "\""));
        invalidInputs.add(validNodeA("").replace("\"node_b\":\"" + PEER_B64 + "\"",
                "\"node_b\":\"" + PEER_B64 + "\",\"node_c\":\"" + PEER_B64 + "\""));
        invalidInputs.add(validNodeA("").replace(LAPTOP_B64, "!!!not-base64!!!"));
        invalidInputs.add(validNodeA("").replace(LAPTOP_B64, b64(filled(0x11, 31))));
        invalidInputs.add(validNodeA("").replace("," + GOOD_PIN, ""));
        invalidInputs.add(validNodeA("").replace("\"pbkdf2-hmac-sha256\"", "\"scrypt\""));
        invalidInputs.add(validNodeA("").replace("\"iterations\":210000", "\"iterations\":209999"));
        invalidInputs.add(validNodeA("").replace("\"iterations\":210000", "\"iterations\":1000001"));
        invalidInputs.add(validNodeA("").replace("\"isEmergency\":true", "\"isEmergency\":false"));
        invalidInputs.add(validNodeA("").replace(SALT_B64, b64(filled(0x33, 15))));
        invalidInputs.add(validNodeA("").replace(HASH_B64, b64(filled(0x44, 31))));
        invalidInputs.add(validNodeA("").replace(SALT_B64, "!!!not-base64!!!"));
        invalidInputs.add(validNodeA("").replace(HASH_B64, "!!!not-base64!!!"));
        invalidInputs.add(validNodeA("").replace("\"iterations\":210000", "\"iterations\":210000.5"));
        invalidInputs.add(validNodeA("").replace("\"iterations\":210000", "\"iterations\":-1"));
        invalidInputs.add(validNodeA("").replace("\"iterations\":210000", "\"iterations\":\"210000\""));
        invalidInputs.add(validNodeA("\"anchor_utc_ms\":0"));
        invalidInputs.add(validNodeA("\"anchor_utc_ms\":-1"));
        invalidInputs.add(validNodeA("\"anchor_utc_ms\":9007199254740992"));
        invalidInputs.add(validNodeA("\"anchor_utc_ms\":\"1797518400000\""));
        invalidInputs.add(validNodeA("\"anchor_utc_ms\":1.5"));
        invalidInputs.add(validNodeA("\"anchor_utc_ms\":1e3"));
        invalidInputs.add(validNodeA("").replace("\"anchor_utc_ms\"", "\"unused\"") + "x");
        invalidInputs.add("{\"version\":1,\"x\":" + repeat('[', 20) + repeat(']', 20) + "}");
        invalidInputs.add(validNodeA("\"laptopPort\":70000"));
        invalidInputs.add(validNodeA("\"laptopPort\":-1"));
        invalidInputs.add(validNodeA("\"peerHost\":\"bad host\""));
        invalidInputs.add(validNodeA("\"laptopHost\":\"http://x\""));
        invalidInputs.add(validNodeA("\"peerHost\":\"a;b\""));
        invalidInputs.add(validNodeA("\"laptopHost\":\"a:b\""));
        invalidInputs.add(validNodeA("\"laptopHost\":\"999.1.1.1\""));
        invalidInputs.add(validNodeA("\"laptopHost\":\"[::1\""));
        invalidInputs.add(validNodeA("\"peerHost\":\"a/b\""));
        invalidInputs.add(validNodeA("\"peerHost\":\"a?b\""));
        invalidInputs.add(validNodeA("\"peerHost\":\"a@b\""));
        invalidInputs.add(validNodeA("\"peerHost\":\"a\\\\b\""));
        invalidInputs.add(validNodeA("").replace("\"node_id\":\"node_a\",",
                "\"node_id\":\"node_a\",\"node_id\":\"node_a\","));
        invalidInputs.add("{\"version\":1,\"pad\":\"" + repeat('a', 70000) + "\"}");

        for (String input : invalidInputs) {
            MemStorage storage = new MemStorage();
            assertTrue("预热导入应成功", AssistantNodeImportManager.importJson(valid, storage).success);
            Map<String, Object> before = storage.snapshot();
            int commitsBefore = storage.commitCalls;

            AssistantNodeImportManager.ImportResult result =
                    AssistantNodeImportManager.importJson(input, storage);

            assertFalse("非法输入必须拒绝: input length=" + input.length(), result.success);
            assertNotNull(result.reason);
            assertFalse(result.reason.isEmpty());
            assertNoSecretLeak(result.reason);
            assertEquals("拒绝不得污染既有配置", before, storage.snapshot());
            assertEquals("拒绝不得触发 commit", commitsBefore, storage.commitCalls);
        }
    }

    @Test
    public void importEdgeCasesBomNullStoragePinVersionAndPendingRetention() throws Exception {
        MemStorage storage = new MemStorage();
        AssistantNodeImportManager.ImportResult nullStorage =
                AssistantNodeImportManager.importJson(validNodeA(""), null);
        assertFalse(nullStorage.success);
        assertEquals(AssistantNodeImportManager.REASON_STORAGE_FAILED, nullStorage.reason);

        AssistantNodeImportManager.ImportResult nullJson =
                AssistantNodeImportManager.importJson(null, storage);
        assertFalse(nullJson.success);
        assertEquals(AssistantNodeImportManager.REASON_INVALID_JSON, nullJson.reason);

        AssistantNodeImportManager.ImportResult bom =
                AssistantNodeImportManager.importJson("\uFEFF" + validNodeA(""), storage);
        assertFalse(bom.success);
        assertEquals(AssistantNodeImportManager.REASON_INVALID_BOM, bom.reason);
        assertEquals(0, storage.commitCalls);

        // M-15：信封 version 上下界与导入侧对称。
        MemStorage versionStore = new MemStorage();
        assertTrue(AssistantNodeImportManager.importJson(validNodeA(""), versionStore).success);
        assertTrue(AssistantNodeImportManager.hasValidImportedConfig(versionStore));
        versionStore.map.put("pin_emergency_version", 0L);
        assertFalse(AssistantNodeImportManager.hasValidImportedConfig(versionStore));
        versionStore.map.put("pin_emergency_version", (long) Integer.MAX_VALUE + 1L);
        assertFalse(AssistantNodeImportManager.hasValidImportedConfig(versionStore));
        versionStore.map.put("pin_emergency_version", -1L);
        assertFalse(AssistantNodeImportManager.hasValidImportedConfig(versionStore));

        // M-1：storage commit 失败时保留 pending 供重试；重试成功后才删除。
        File pending = new File(tmp.newFolder("retain-pending"), "node_import.json");
        Files.write(pending.toPath(), validNodeA("").getBytes(StandardCharsets.UTF_8));
        MemStorage failing = new MemStorage();
        failing.failCommit = true;
        AssistantNodeImportManager.ImportResult first =
                AssistantNodeImportManager.consumePendingImport(pending, failing);
        assertFalse(first.success);
        assertEquals(AssistantNodeImportManager.REASON_STORAGE_FAILED, first.reason);
        assertFalse("commit 失败必须报告 pending 未清理", first.pendingFileRemoved);
        assertTrue("storage_failed 不得删除 pending 文件", pending.exists());
        assertTrue("commit 失败不得污染配置", failing.map.isEmpty());

        failing.failCommit = false;
        AssistantNodeImportManager.ImportResult retry =
                AssistantNodeImportManager.consumePendingImport(pending, failing);
        assertTrue("pending 保留后重试应成功", retry.success);
        assertTrue(retry.pendingFileRemoved);
        assertFalse(pending.exists());
    }

    @Test
    public void commitFailureIsReportedAndDoesNotThrow() throws Exception {
        MemStorage storage = new MemStorage();
        storage.failCommit = true;
        AssistantNodeImportManager.ImportResult result =
                AssistantNodeImportManager.importJson(validNodeA(""), storage);
        assertFalse(result.success);
        assertEquals(AssistantNodeImportManager.REASON_STORAGE_FAILED, result.reason);
        assertTrue(storage.map.isEmpty());
        assertNoSecretLeak(result.reason);
    }

    @Test
    public void missingAnchorDoesNotOverwriteExistingAnchorAndReimportReplaces() throws Exception {
        MemStorage storage = new MemStorage();
        assertTrue(AssistantNodeImportManager.importJson(
                validNodeB("\"anchor_utc_ms\":" + ANCHOR_UTC), storage).success);
        assertEquals(ANCHOR_UTC, storage.map.get("anchor_utc_ms"));

        // 新导入不带 anchor：保留既有 anchor。
        AssistantNodeImportManager.ImportResult second =
                AssistantNodeImportManager.importJson(validNodeA(""), storage);
        assertTrue(second.success);
        assertFalse(second.anchorUpdated);
        assertEquals("无 anchor 字段不得覆盖既有锚点", ANCHOR_UTC, storage.map.get("anchor_utc_ms"));
        assertEquals("node_a", storage.map.get("node_id"));
        assertEquals(PEER_B64, storage.map.get("peer_psk_node_b_b64"));

        NodeSyncCoordinator.NodeConfig cfg = AssistantNodeImportManager.buildNodeConfig(storage);
        assertNotNull(cfg);
        assertEquals("node_a", cfg.localNodeId);
        assertEquals("node_b", cfg.peerNodeId);
    }

    @Test
    public void buildNodeConfigReturnsNullForMissingOrCorruptStorage() throws Exception {
        MemStorage empty = new MemStorage();
        assertFalse(AssistantNodeImportManager.hasValidImportedConfig(empty));
        assertNull(AssistantNodeImportManager.buildNodeConfig(empty));
        assertFalse(AssistantNodeImportManager.hasValidImportedConfig(null));
        assertNull(AssistantNodeImportManager.buildNodeConfig(null));

        MemStorage storage = new MemStorage();
        assertTrue(AssistantNodeImportManager.importJson(validNodeA(""), storage).success);
        assertNotNull(AssistantNodeImportManager.buildNodeConfig(storage));

        // 破坏 PSK：fail-closed。
        storage.map.put("peer_psk_node_b_b64", "not-base64");
        assertFalse(AssistantNodeImportManager.hasValidImportedConfig(storage));
        assertNull(AssistantNodeImportManager.buildNodeConfig(storage));

        // 破坏信封迭代下限。
        MemStorage storage2 = new MemStorage();
        assertTrue(AssistantNodeImportManager.importJson(validNodeA(""), storage2).success);
        storage2.map.put("pin_emergency_iterations", 1000);
        assertFalse(AssistantNodeImportManager.hasValidImportedConfig(storage2));
        assertNull(AssistantNodeImportManager.buildNodeConfig(storage2));

        // 未标 configured 的旧残留键不会被当作有效配置。
        MemStorage legacy = new MemStorage();
        legacy.map.put("node_id", "node_a");
        legacy.map.put("peer_psk_laptop_b64", LAPTOP_B64);
        legacy.map.put("peer_psk_node_b_b64", PEER_B64);
        assertFalse(AssistantNodeImportManager.hasValidImportedConfig(legacy));
        assertNull(AssistantNodeImportManager.buildNodeConfig(legacy));

        // 端口越界：fail-closed。
        MemStorage badPort = new MemStorage();
        assertTrue(AssistantNodeImportManager.importJson(validNodeA(""), badPort).success);
        badPort.map.put("sync_laptop_port", 70000);
        assertNull(AssistantNodeImportManager.buildNodeConfig(badPort));
    }

    // ---------------------------------------------------------------------
    // AssistantLocalStore CARD 缓存（跨 Activity/重启注入）
    // ---------------------------------------------------------------------

    private static AssistantFeedCard card(String id, String type, String visibility,
                                          String title, String summary) {
        AssistantFeedCard c = new AssistantFeedCard();
        c.cardId = id;
        c.cardType = type;
        c.source = "ext.test";
        c.visibility = visibility;
        c.priority = 42;
        c.docRev = 3L;
        c.issuedUtcMs = 1_797_600_000_000L;
        c.ttlSec = 900;
        c.title = title;
        c.summary = summary;
        c.payloadJson = "{\"temp\":\"12C\"}";
        return c;
    }

    @Test
    public void localStoreCardCacheRoundTripsAndLegacyFileStillLoads() throws Exception {
        File dir = tmp.newFolder("store-cards");
        AssistantLocalStore store = new AssistantLocalStore(new File(dir, "store.txt"));
        store.load();
        AssistantTodoItem draft = new AssistantTodoItem();
        draft.todoId = "todo-1";
        draft.title = "本地待办";
        draft.lastWriter = "node_a";
        store.upsertLocal(draft, "node_a");
        store.replaceFeedCards(Arrays.asList(
                card("weather:1", "weather", "public_lockscreen", "今日天气", "12°C 多云"),
                card("holiday:1", "holiday", "public_lockscreen", "节假日", "今日休息")));
        store.save();

        String text = new String(Files.readAllBytes(new File(dir, "store.txt").toPath()),
                StandardCharsets.UTF_8);
        assertTrue(text.contains("VF_ASSISTANT_STORE_V1"));
        assertTrue(text.contains("\nCARD\t"));

        AssistantLocalStore reloaded = new AssistantLocalStore(new File(dir, "store.txt"));
        reloaded.load();
        assertEquals(1, reloaded.listTodos(false).size());
        List<AssistantFeedCard> cards = reloaded.listFeedCards();
        assertEquals(2, cards.size());
        assertEquals("weather:1", cards.get(0).cardId);
        assertEquals("weather", cards.get(0).cardType);
        assertEquals("ext.test", cards.get(0).source);
        assertEquals("public_lockscreen", cards.get(0).visibility);
        assertEquals(42, cards.get(0).priority);
        assertEquals(3L, cards.get(0).docRev);
        assertEquals(1_797_600_000_000L, cards.get(0).issuedUtcMs);
        assertEquals(900, cards.get(0).ttlSec);
        assertEquals("今日天气", cards.get(0).title);
        assertEquals("12°C 多云", cards.get(0).summary);
        assertEquals("{\"temp\":\"12C\"}", cards.get(0).payloadJson);
        assertEquals("holiday:1", cards.get(1).cardId);

        // 旧格式（无 CARD 行）兼容：TODO + POLICY 行照常加载。
        File legacy = new File(tmp.newFolder("legacy"), "store.txt");
        Files.write(legacy.toPath(), ("VF_ASSISTANT_STORE_V1\n"
                + "TODO\tt-old\t1\tnode_a\t0\t0\t0\t"
                + hex("旧待办".getBytes(StandardCharsets.UTF_8)) + "\t\n"
                + "POLICY\t" + hex("124".getBytes(StandardCharsets.UTF_8)) + "\n")
                .getBytes(StandardCharsets.UTF_8));
        AssistantLocalStore oldStore = new AssistantLocalStore(legacy);
        oldStore.load();
        assertEquals(1, oldStore.listTodos(false).size());
        assertEquals("旧待办", oldStore.listTodos(false).get(0).title);
        assertEquals(Arrays.asList("124"), oldStore.getAuthorizedUserIds());
        assertTrue(oldStore.listFeedCards().isEmpty());
        // 无卡片时保存不写 CARD 行（保持旧格式稳定）。
        oldStore.save();
        String legacySaved = new String(Files.readAllBytes(legacy.toPath()), StandardCharsets.UTF_8);
        assertFalse(legacySaved.contains("CARD\t"));
    }

    @Test
    public void localStoreCorruptCardLineFailsClosed() throws Exception {
        File file = new File(tmp.newFolder("corrupt-card"), "store.txt");
        Files.write(file.toPath(), ("VF_ASSISTANT_STORE_V1\n"
                + "CARD\tnot-enough-fields\n").getBytes(StandardCharsets.UTF_8));
        AssistantLocalStore store = new AssistantLocalStore(file);
        try {
            store.load();
            fail("损坏 CARD 行必须抛 IOException（fail-closed）");
        } catch (IOException expected) {
            // OK
        }

        File badHex = new File(tmp.newFolder("bad-hex-card"), "store.txt");
        Files.write(badHex.toPath(), ("VF_ASSISTANT_STORE_V1\n"
                + "CARD\tzz\t" + hex("weather".getBytes(StandardCharsets.UTF_8))
                + "\t00\t00\t50\t1\t0\t900\t00\t00\t00\n").getBytes(StandardCharsets.UTF_8));
        try {
            new AssistantLocalStore(badHex).load();
            fail("非法 hex CARD 行必须抛 IOException");
        } catch (IOException expected) {
            // OK
        }
    }

    @Test
    public void localStoreReplaceUpsertCardsReturnCopies() throws Exception {
        AssistantLocalStore store = new AssistantLocalStore(
                new File(tmp.newFolder("copy-cards"), "store.txt"));
        store.load();
        store.replaceFeedCards(Arrays.asList(
                card("weather:1", "weather", "public_lockscreen", "今日天气", "12°C"),
                null,
                card("holiday:1", "holiday", "public_lockscreen", "节假日", "休息")));
        List<AssistantFeedCard> listed = store.listFeedCards();
        assertEquals("null 卡片应被过滤", 2, listed.size());
        listed.get(0).title = "被外部篡改";
        listed.clear();
        assertEquals("listFeedCards 必须返回副本", "今日天气", store.listFeedCards().get(0).title);

        store.upsertFeedCards(Arrays.asList(
                card("weather:1", "weather", "public_lockscreen", "今日天气（更新）", "15°C"),
                card("weather:2", "weather", "public_lockscreen", "第二张", "x")));
        List<AssistantFeedCard> afterUpsert = store.listFeedCards();
        assertEquals(3, afterUpsert.size());
        assertEquals("今日天气（更新）", afterUpsert.get(0).title);
        assertEquals("weather:1", afterUpsert.get(0).cardId);
        assertEquals("holiday:1", afterUpsert.get(1).cardId);
        assertEquals("weather:2", afterUpsert.get(2).cardId);
    }

    @Test
    public void localStoreRejectsInvalidCardsAndCapsFeedCache() throws Exception {
        File file = new File(tmp.newFolder("invalid-cards"), "store.txt");
        AssistantLocalStore store = new AssistantLocalStore(file);
        store.load();
        List<AssistantFeedCard> cards = new ArrayList<>();
        cards.add(card("ok:1", "weather", "public_lockscreen", "好", "12°C"));
        AssistantFeedCard badPriority = card("bad:priority", "weather", "public_lockscreen", "p", "s");
        badPriority.priority = 1001;
        cards.add(badPriority);
        cards.add(card(repeat('a', 129), "weather", "public_lockscreen", "id", "s"));
        cards.add(card("bad:title", "weather", "public_lockscreen", repeat('t', 4097), "s"));
        AssistantFeedCard badPayload = card("bad:payload", "weather", "public_lockscreen", "pl", "s");
        badPayload.payloadJson = repeat('p', 16385);
        cards.add(badPayload);
        AssistantFeedCard badTtl = card("bad:ttl", "weather", "public_lockscreen", "ttl", "s");
        badTtl.ttlSec = 2_592_001;
        cards.add(badTtl);
        AssistantFeedCard badRev = card("bad:rev", "weather", "public_lockscreen", "rev", "s");
        badRev.docRev = -1L;
        cards.add(badRev);
        AssistantFeedCard badIssued = card("bad:issued", "weather", "public_lockscreen", "is", "s");
        badIssued.issuedUtcMs = -1L;
        cards.add(badIssued);
        cards.add(card("bad:type", repeat('t', 65), "public_lockscreen", "ty", "s"));
        AssistantFeedCard badSource = card("bad:source", "weather", "public_lockscreen", "so", "s");
        badSource.source = repeat('s', 65);
        cards.add(badSource);
        AssistantFeedCard badVis = card("bad:vis", "weather", "public_lockscreen", "vi", "s");
        badVis.visibility = repeat('v', 65);
        cards.add(badVis);
        cards.add(card("", "weather", "public_lockscreen", "e", "s"));
        cards.add(null);
        store.replaceFeedCards(cards);
        List<AssistantFeedCard> kept = store.listFeedCards();
        assertEquals(1, kept.size());
        assertEquals("ok:1", kept.get(0).cardId);

        // upsert 同样跳过非法卡片（不得写出无法读回的行）。
        store.upsertFeedCards(Arrays.asList(badPriority,
                card("ok:2", "holiday", "public_lockscreen", "节", "休")));
        assertEquals(2, store.listFeedCards().size());

        // M-4：上限 64；replace 截断，upsert 新 cardId 被拒绝、已有 cardId 可更新。
        List<AssistantFeedCard> many = new ArrayList<>();
        for (int i = 0; i < 70; i++) {
            many.add(card("cap:" + i, "weather", "public_lockscreen", "t" + i, "s" + i));
        }
        store.replaceFeedCards(many);
        assertEquals(AssistantLocalStore.MAX_FEED_CARDS, store.listFeedCards().size());
        store.upsertFeedCards(Arrays.asList(
                card("cap:new", "weather", "public_lockscreen", "new", "s")));
        assertEquals(AssistantLocalStore.MAX_FEED_CARDS, store.listFeedCards().size());
        assertNull(findCard(store.listFeedCards(), "cap:new"));
        store.upsertFeedCards(Arrays.asList(
                card("cap:0", "weather", "public_lockscreen", "更新", "s")));
        assertEquals(AssistantLocalStore.MAX_FEED_CARDS, store.listFeedCards().size());
        assertEquals("更新", findCard(store.listFeedCards(), "cap:0").title);

        // 写入前校验确保文件可被重新 load 读回。
        store.save();
        AssistantLocalStore reloaded = new AssistantLocalStore(file);
        reloaded.load();
        assertEquals(AssistantLocalStore.MAX_FEED_CARDS, reloaded.listFeedCards().size());
    }

    @Test
    public void localStoreDuplicateCardIdLastWinsAndMalformedCardLinesRejected() throws Exception {
        File dup = new File(tmp.newFolder("dup-card"), "store.txt");
        String line1 = cardLine("weather:1", "weather", "ext", "public_lockscreen",
                50, 1, 0, 900, "旧", "s", "{}");
        String line2 = cardLine("weather:1", "weather", "ext", "public_lockscreen",
                50, 2, 0, 900, "新", "s", "{}");
        Files.write(dup.toPath(), ("VF_ASSISTANT_STORE_V1\n" + line1 + "\n" + line2 + "\n")
                .getBytes(StandardCharsets.UTF_8));
        AssistantLocalStore duplicateStore = new AssistantLocalStore(dup);
        duplicateStore.load();
        assertEquals("重复 cardId 以最后一条为准", 1, duplicateStore.listFeedCards().size());
        assertEquals("新", duplicateStore.listFeedCards().get(0).title);
        assertEquals(2L, duplicateStore.listFeedCards().get(0).docRev);

        // priority 数值溢出
        File overflow = new File(tmp.newFolder("overflow-card"), "store.txt");
        String bad = cardLine("c1", "weather", "ext", "public_lockscreen", 50, 1, 0, 900,
                "t", "s", "{}").replace("\t50\t", "\t9999999999999\t");
        Files.write(overflow.toPath(), ("VF_ASSISTANT_STORE_V1\n" + bad + "\n")
                .getBytes(StandardCharsets.UTF_8));
        expectLoadIoException(overflow);

        // 空 cardId
        File emptyId = new File(tmp.newFolder("empty-id-card"), "store.txt");
        String empty = cardLine("", "weather", "ext", "public_lockscreen", 50, 1, 0, 900,
                "t", "s", "{}");
        Files.write(emptyId.toPath(), ("VF_ASSISTANT_STORE_V1\n" + empty + "\n")
                .getBytes(StandardCharsets.UTF_8));
        expectLoadIoException(emptyId);

        // 超长 title
        File longTitle = new File(tmp.newFolder("long-title-card"), "store.txt");
        String longLine = cardLine("c2", "weather", "ext", "public_lockscreen", 50, 1, 0, 900,
                repeat('x', 4097), "s", "{}");
        Files.write(longTitle.toPath(), ("VF_ASSISTANT_STORE_V1\n" + longLine + "\n")
                .getBytes(StandardCharsets.UTF_8));
        expectLoadIoException(longTitle);

        // 负 ttl
        File negTtl = new File(tmp.newFolder("neg-ttl-card"), "store.txt");
        String negLine = cardLine("c3", "weather", "ext", "public_lockscreen", 50, 1, 0, -1,
                "t", "s", "{}");
        Files.write(negTtl.toPath(), ("VF_ASSISTANT_STORE_V1\n" + negLine + "\n")
                .getBytes(StandardCharsets.UTF_8));
        expectLoadIoException(negTtl);

        // 超过 64 张
        File tooMany = new File(tmp.newFolder("too-many-cards"), "store.txt");
        StringBuilder sb = new StringBuilder("VF_ASSISTANT_STORE_V1\n");
        for (int i = 0; i < AssistantLocalStore.MAX_FEED_CARDS + 1; i++) {
            sb.append(cardLine("c" + i, "weather", "ext", "public_lockscreen",
                    50, 1, 0, 900, "t" + i, "s", "{}")).append('\n');
        }
        Files.write(tooMany.toPath(), sb.toString().getBytes(StandardCharsets.UTF_8));
        expectLoadIoException(tooMany);
    }

    @Test
    public void localStoreLoadSucceededFlagAndActivityFailClosedGuards() throws Exception {
        File missing = new File(tmp.newFolder("missing-store"), "store.txt");
        AssistantLocalStore missingStore = new AssistantLocalStore(missing);
        missingStore.load();
        assertTrue("缺文件加载成功", missingStore.isLoadSucceeded());

        File corrupt = new File(tmp.newFolder("corrupt-store"), "store.txt");
        Files.write(corrupt.toPath(), "BAD_HEADER\n".getBytes(StandardCharsets.UTF_8));
        AssistantLocalStore corruptStore = new AssistantLocalStore(corrupt);
        try {
            corruptStore.load();
            fail("损坏文件头应抛 IOException");
        } catch (IOException expected) {
            // OK
        }
        assertFalse("load 失败后标记必须为 false", corruptStore.isLoadSucceeded());

        Files.write(corrupt.toPath(), "VF_ASSISTANT_STORE_V1\n".getBytes(StandardCharsets.UTF_8));
        corruptStore.load();
        assertTrue(corruptStore.isLoadSucceeded());

        // I-2 Activity 源码守卫：load 结果决定是否创建同步协调器；损坏文件改名隔离。
        String home = readSource(
                "src/java/com/example/rk3288_opencv/assistant/ui/AssistantHomeActivity.java");
        String lock = readSource(
                "src/java/com/example/rk3288_opencv/assistant/ui/AssistantLockActivity.java");
        for (String src : new String[]{home, lock}) {
            assertTrue("必须记录 storeLoaded = loadLocalStore()",
                    src.contains("storeLoaded = loadLocalStore()"));
            String setup = methodBody(src, "private void setupNodeSync(SharedPreferences runtimePrefs)");
            assertTrue("setupNodeSync 必须存在", setup.length() > 0);
            assertTrue("setupNodeSync 必须先校验 !storeLoaded", setup.contains("if (!storeLoaded)"));
            assertTrue("!storeLoaded 早退必须位于 buildNodeConfig 之前",
                    setup.indexOf("if (!storeLoaded)") >= 0
                            && setup.indexOf("if (!storeLoaded)") < setup.indexOf("buildNodeConfig"));
            String loadHelper = methodBody(src, "private boolean loadLocalStore()");
            assertTrue(loadHelper.contains("store.load()")
                    && loadHelper.contains("quarantineCorruptStore()"));
            assertTrue("load 失败必须返回 false", loadHelper.contains("return false;"));
            // R-3：隔离改用 store.getFile() 与 name + ".corrupt-" 后缀，不再硬编码文件名。
            String quarantine = methodBody(src, "private boolean quarantineCorruptStore()");
            assertTrue("必须存在返回 boolean 的 quarantineCorruptStore()", quarantine.length() > 0);
            assertTrue("隔离必须经 store.getFile() 取实际存储路径",
                    quarantine.contains("store.getFile()"));
            assertTrue("隔离文件名必须附加 .corrupt- 后缀",
                    quarantine.contains("\".corrupt-\""));
            assertFalse("隔离路径不得再硬编码 assistant_store.txt",
                    quarantine.contains("\"assistant_store.txt\""));
            assertTrue("隔离失败必须返回 false（供调用方禁止覆盖）",
                    quarantine.contains("return false;"));
        }
        // R-3：Home 本地保存必须在 storeLoaded 为 false 时早退，禁止覆盖损坏文件。
        String persist = methodBody(home, "private void persistStore()");
        assertTrue("Home 必须存在 persistStore()", persist.length() > 0);
        assertTrue("persistStore 必须含 storeLoaded 早退", persist.contains("if (!storeLoaded)"));
        int earlyGuard = persist.indexOf("if (!storeLoaded)");
        int saveAt = persist.indexOf("store.save()");
        int earlyReturn = persist.indexOf("return;", earlyGuard);
        assertTrue("storeLoaded 早退必须位于 store.save() 之前",
                earlyGuard >= 0 && saveAt > earlyGuard);
        assertTrue("storeLoaded 早退块内必须 return; 且位于 store.save() 之前",
                earlyReturn > earlyGuard && earlyReturn < saveAt);
        int logAt = persist.indexOf("Log.w(", earlyGuard);
        assertTrue("storeLoaded 早退前必须记录通用日志",
                logAt > earlyGuard && logAt < earlyReturn);
        int toastAt = persist.indexOf("R.string.assistant_todo_save_failed", earlyGuard);
        assertTrue("storeLoaded 早退前必须提示保存失败",
                toastAt > earlyGuard && toastAt < earlyReturn);
        assertFalse("Lock 不得新增本地 store.save() 覆盖路径", lock.contains("store.save()"));
        assertFalse(lock.contains("buildUnlockedCards"));
        assertFalse(lock.contains("listTodos("));
    }

    private static void expectLoadIoException(File file) throws Exception {
        try {
            new AssistantLocalStore(file).load();
            fail("损坏/越界 CARD 文件必须 fail-closed 抛 IOException: " + file.getName());
        } catch (IOException expected) {
            // OK
        }
    }

    private static String cardLine(String id, String type, String source, String visibility,
                                   int priority, long docRev, long issued, int ttl,
                                   String title, String summary, String payload) {
        return "CARD\t" + hx(id) + "\t" + hx(type) + "\t" + hx(source) + "\t" + hx(visibility)
                + "\t" + priority + "\t" + docRev + "\t" + issued + "\t" + ttl
                + "\t" + hx(title) + "\t" + hx(summary) + "\t" + hx(payload);
    }

    private static String hx(String value) {
        return hex((value == null ? "" : value).getBytes(StandardCharsets.UTF_8));
    }

    private static AssistantFeedCard findCard(List<AssistantFeedCard> cards, String cardId) {
        if (cards == null) return null;
        for (AssistantFeedCard c : cards) {
            if (cardId.equals(c.cardId)) return c;
        }
        return null;
    }

    private static Path sourceRoot() {
        Path root = Paths.get(System.getProperty("user.dir")).toAbsolutePath();
        while (root != null && !Files.isRegularFile(root.resolve(
                "src/java/com/example/rk3288_opencv/assistant/AssistantLocalStore.java"))) {
            root = root.getParent();
        }
        if (root == null) {
            throw new IllegalStateException("未找到源码根目录");
        }
        return root;
    }

    private static String readSource(String relativePath) throws IOException {
        return new String(Files.readAllBytes(sourceRoot().resolve(relativePath)),
                StandardCharsets.UTF_8);
    }

    private static String methodBody(String src, String signature) {
        int sig = src.indexOf(signature);
        if (sig < 0) return "";
        int open = src.indexOf('{', sig);
        if (open < 0) return "";
        int depth = 0;
        for (int i = open; i < src.length(); i++) {
            char c = src.charAt(i);
            if (c == '{') {
                depth++;
            } else if (c == '}') {
                depth--;
                if (depth == 0) {
                    return src.substring(open, i + 1);
                }
            }
        }
        return "";
    }

    private static String hex(byte[] bytes) {
        StringBuilder sb = new StringBuilder();
        for (byte b : bytes) {
            sb.append(String.format("%02x", b & 0xFF));
        }
        return sb.toString();
    }

    private static String repeat(char c, int count) {
        StringBuilder sb = new StringBuilder(count);
        for (int i = 0; i < count; i++) sb.append(c);
        return sb.toString();
    }
}
