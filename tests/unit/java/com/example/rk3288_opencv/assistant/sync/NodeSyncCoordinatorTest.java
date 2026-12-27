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
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;
import com.example.rk3288_opencv.assistant.feed.AssistantFeedCard;
import com.example.rk3288_opencv.assistant.feed.FeedCardViewModel;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.BooleanSupplier;

/** A3-2：无墙钟加密 WS 客户端/嵌入式服务端与离线 P2P 故障转移。 */
public class NodeSyncCoordinatorTest {

    @Rule
    public TemporaryFolder tmp = new TemporaryFolder();

    private static final long ANCHOR_A_UTC = 1_797_518_400_000L;  // 2026 年锚点
    private static final long PEER_ANCHOR_UTC = 1_790_000_000_000L;
    private static final long LAPTOP_UTC = 1_797_600_000_000L;

    static final class FakeClock implements ElapsedRealtimeClock {
        long nowMs;

        FakeClock(long start) {
            nowMs = start;
        }

        @Override
        public long elapsedRealtimeMs() {
            return nowMs;
        }
    }

    private static byte[] filledKey(int fill) {
        byte[] key = new byte[32];
        Arrays.fill(key, (byte) fill);
        return key;
    }

    private static int freePort() throws Exception {
        try (ServerSocket ss = new ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))) {
            return ss.getLocalPort();
        }
    }

    private static boolean waitUntil(BooleanSupplier condition, long timeoutMs) throws InterruptedException {
        final long deadline = System.nanoTime() + timeoutMs * 1_000_000L;
        while (System.nanoTime() < deadline) {
            if (condition.getAsBoolean()) {
                return true;
            }
            Thread.sleep(10L);
        }
        return condition.getAsBoolean();
    }

    private static String todoUpsertJson(String id, String title, long rev, String writer, long baseRev) {
        return "{\"type\":\"todo_upsert\",\"base_rev\":" + baseRev + ",\"todo\":{"
                + "\"todo_id\":\"" + id + "\","
                + "\"title\":\"" + title + "\","
                + "\"note\":\"\","
                + "\"completed\":false,"
                + "\"deleted\":false,"
                + "\"doc_rev\":" + rev + ","
                + "\"last_writer\":\"" + writer + "\","
                + "\"is_conflict_copy\":false}}";
    }

    private static AssistantTodoItem draftTodo(String id, String title, String writer) {
        AssistantTodoItem t = new AssistantTodoItem();
        t.todoId = id;
        t.title = title;
        t.lastWriter = writer;
        return t;
    }

    private static NodeSyncCoordinator.NodeConfig baseConfig(String localNodeId) {
        NodeSyncCoordinator.NodeConfig cfg = new NodeSyncCoordinator.NodeConfig();
        cfg.localNodeId = localNodeId;
        cfg.laptopHost = "127.0.0.1";
        cfg.laptopPort = 1;
        cfg.runBackgroundThread = false;
        cfg.connectTimeoutMs = 300;
        cfg.handshakeTimeoutMs = 2000;
        return cfg;
    }

    @Test
    public void failoverToPeerSyncsTodoAndRelaysAnchorWhenLaptopOffline() throws Exception {
        final byte[] kLaptopA = filledKey(0x11);
        final byte[] kLaptopB = filledKey(0x22);
        final byte[] kPeer = filledKey(0x33);
        final int deadLaptopPort = freePort();

        // 节点 A：已持有笔记本权威锚点，作为 P2P 服务端等待节点 B。
        final FakeClock clockA = new FakeClock(1_000L);
        final MonotonicClockAnchor anchorA = new MonotonicClockAnchor(clockA);
        anchorA.updateFromLaptop(ANCHOR_A_UTC);
        AssistantLocalStore storeA = new AssistantLocalStore(new File(tmp.newFolder("a"), "store.txt"));
        storeA.load();
        storeA.upsertLocal(draftTodo("todo-a", "A todo", "node_a"), "node_a");
        storeA.save();

        NodeSyncCoordinator.NodeConfig cfgA = baseConfig("node_a");
        cfgA.laptopPairKey32 = kLaptopA;
        cfgA.laptopPort = deadLaptopPort;
        cfgA.peerNodeId = "node_b";
        cfgA.peerPairKey32 = kPeer;
        cfgA.peerHost = "";
        cfgA.peerListenEnabled = true;
        cfgA.peerListenHost = "127.0.0.1";
        cfgA.peerListenPort = 0;
        cfgA.utcClockMs = anchorA::currentDisplayUtcMs;
        NodeSyncCoordinator coordinatorA = new NodeSyncCoordinator(cfgA, storeA, anchorA, clockA);
        coordinatorA.start();
        coordinatorA.tick();
        final int peerPort = coordinatorA.getPeerListenPort();
        assertTrue("嵌入式对端服务端应已绑定端口", peerPort > 0);

        // 节点 B：全新（未校准）锚点；笔记本离线 → 自动故障转移至 A。
        final FakeClock clockB = new FakeClock(5_000L);
        final MonotonicClockAnchor anchorB = new MonotonicClockAnchor(clockB);
        AssistantLocalStore storeB = new AssistantLocalStore(new File(tmp.newFolder("b"), "store.txt"));
        storeB.load();
        storeB.upsertLocal(draftTodo("todo-b", "离线待办 B", "node_b"), "node_b");
        storeB.save();

        NodeSyncCoordinator.NodeConfig cfgB = baseConfig("node_b");
        cfgB.laptopPairKey32 = kLaptopB;
        cfgB.laptopPort = deadLaptopPort;
        cfgB.peerNodeId = "node_a";
        cfgB.peerHost = "127.0.0.1";
        cfgB.peerPort = peerPort;
        cfgB.peerPairKey32 = kPeer;
        cfgB.utcClockMs = anchorB::currentDisplayUtcMs;
        NodeSyncCoordinator coordinatorB = new NodeSyncCoordinator(cfgB, storeB, anchorB, clockB);

        // A 的锚点在 B 连接前已推进 5 秒（单调时钟），转发给 B 的应为当前显示 UTC。
        clockA.nowMs = 6_000L;
        coordinatorB.start();

        assertTrue("应故障转移至对端并完成双向待办同步",
                waitUntil(() -> "peer".equals(coordinatorB.getSyncState().link)
                        && storeA.getTodo("todo-b") != null
                        && storeB.getTodo("todo-a") != null, 5000));
        assertEquals("peer", coordinatorB.getSyncState().link);
        assertEquals("node_a", coordinatorB.getSyncState().peerNodeId);
        assertEquals("node_b", coordinatorA.getSyncState().peerNodeId);

        AssistantTodoItem aGotB = storeA.getTodo("todo-b");
        assertNotNull(aGotB);
        assertEquals("离线待办 B", aGotB.title);
        assertEquals(1L, aGotB.docRev);
        assertEquals("node_b", aGotB.lastWriter);

        AssistantTodoItem bGotA = storeB.getTodo("todo-a");
        assertNotNull(bGotA);
        assertEquals("A todo", bGotA.title);
        assertEquals("node_a", bGotA.lastWriter);

        // 锚点中继：B 从邻机 A 继承（PEER_ESTIMATED），显示时间随单调时钟前进。
        assertTrue("B 应从邻机中继获得锚点",
                waitUntil(() -> anchorB.getSource() == MonotonicClockAnchor.Source.PEER_ESTIMATED, 3000));
        assertTrue(anchorB.hasValidCalendarDate());
        assertEquals(ANCHOR_A_UTC + 5_000L, anchorB.currentDisplayUtcMs());
        clockB.nowMs += 2_000L;
        assertEquals(ANCHOR_A_UTC + 7_000L, anchorB.currentDisplayUtcMs());

        // 实时变更经加密 WS 发布到对端。
        AssistantTodoItem live = storeB.upsertLocal(draftTodo("todo-live", "实时待办", "node_b"), "node_b");
        coordinatorB.publishLocalTodoChange(live);
        assertTrue("publishLocalTodoChange 应同步到对端",
                waitUntil(() -> storeA.getTodo("todo-live") != null, 3000));
        assertEquals("实时待办", storeA.getTodo("todo-live").title);

        coordinatorB.stop();
        coordinatorA.stop();
    }

    @Test
    public void rejectsPinAndPolicyMutationFromPeerNode() throws Exception {
        final byte[] kPeer = filledKey(0x44);
        final int deadLaptopPort = freePort();
        AssistantEmbeddedWsServer.Config serverCfg = new AssistantEmbeddedWsServer.Config();
        serverCfg.serverId = "node_a";
        serverCfg.bindHost = "127.0.0.1";
        serverCfg.port = 0;
        serverCfg.pairKeys.put("node_b", kPeer);
        serverCfg.utcClockMs = () -> 0L;
        final AssistantEmbeddedWsServer peerServer = new AssistantEmbeddedWsServer(serverCfg);
        peerServer.setConnectionListener(new AssistantEmbeddedWsServer.ConnectionListener() {
            @Override
            public void onClientConnected(String clientNodeId) {
                peerServer.sendEncryptedToNode(clientNodeId,
                        "{\"type\":\"pin_update\",\"pin_version\":9,\"is_emergency\":false,"
                                + "\"kdf\":\"pbkdf2-hmac-sha256\",\"iterations\":210000,"
                                + "\"salt_b64\":\"AA==\",\"hash_b64\":\"AA==\"}");
                peerServer.sendEncryptedToNode(clientNodeId,
                        "{\"type\":\"policy_update\",\"autoLockIdleSec\":1}");
                peerServer.sendEncryptedToNode(clientNodeId,
                        todoUpsertJson("todo-from-peer", "来自对端", 1, "node_a", 0));
            }

            @Override
            public void onClientDisconnected(String clientNodeId) {}
        });
        peerServer.start();

        final FakeClock clockB = new FakeClock(10_000L);
        final MonotonicClockAnchor anchorB = new MonotonicClockAnchor(clockB);
        AssistantLocalStore storeB = new AssistantLocalStore(new File(tmp.newFolder("b-reject"), "store.txt"));
        storeB.load();
        NodeSyncCoordinator.NodeConfig cfgB = baseConfig("node_b");
        cfgB.laptopPairKey32 = filledKey(0x55);
        cfgB.laptopPort = deadLaptopPort;
        cfgB.peerNodeId = "node_a";
        cfgB.peerHost = "127.0.0.1";
        cfgB.peerPort = peerServer.getBoundPort();
        cfgB.peerPairKey32 = kPeer;
        cfgB.utcClockMs = anchorB::currentDisplayUtcMs;
        NodeSyncCoordinator coordinatorB = new NodeSyncCoordinator(cfgB, storeB, anchorB, clockB);
        coordinatorB.start();

        assertTrue("对端发来的 PIN/策略帧应被拒绝并记录安全告警",
                waitUntil(() -> coordinatorB.getSecurityAlerts().size() >= 2
                        && storeB.getTodo("todo-from-peer") != null, 5000));
        List<String> alerts = coordinatorB.getSecurityAlerts();
        assertTrue(alerts.contains("rejected_pin_update_from_node_a"));
        assertTrue(alerts.contains("rejected_policy_update_from_node_a"));
        assertNull("对端 PIN 变更不得被应用", coordinatorB.getLatestPinUpdateMessage());
        assertNull("对端策略变更不得被应用", coordinatorB.getLatestPolicyUpdateMessage());

        // 同一加密通道上普通待办同步仍正常（证明拒绝的是控制帧而非断链）。
        AssistantTodoItem fromPeer = storeB.getTodo("todo-from-peer");
        assertNotNull(fromPeer);
        assertEquals("来自对端", fromPeer.title);
        assertEquals("node_a", fromPeer.lastWriter);

        coordinatorB.stop();
        peerServer.stop();
    }

    @Test
    public void reconnectsLaptopAndOverwritesPeerAnchor() throws Exception {
        final byte[] kLaptopB = filledKey(0x66);
        final byte[] kPeer = filledKey(0x77);
        final int laptopPort = freePort();

        // P2P 对端服务端：连接建立后中继其锚点。
        AssistantEmbeddedWsServer.Config peerCfg = new AssistantEmbeddedWsServer.Config();
        peerCfg.serverId = "node_a";
        peerCfg.bindHost = "127.0.0.1";
        peerCfg.port = 0;
        peerCfg.pairKeys.put("node_b", kPeer);
        peerCfg.utcClockMs = () -> 0L;
        final AssistantEmbeddedWsServer peerServer = new AssistantEmbeddedWsServer(peerCfg);
        peerServer.setConnectionListener(new AssistantEmbeddedWsServer.ConnectionListener() {
            @Override
            public void onClientConnected(String clientNodeId) {
                peerServer.sendEncryptedToNode(clientNodeId,
                        "{\"type\":\"anchor_relay\",\"anchor_utc_ms\":" + PEER_ANCHOR_UTC + ",\"source\":\"peer\"}");
            }

            @Override
            public void onClientDisconnected(String clientNodeId) {}
        });
        peerServer.start();

        final FakeClock clockB = new FakeClock(20_000L);
        final MonotonicClockAnchor anchorB = new MonotonicClockAnchor(clockB);
        AssistantLocalStore storeB = new AssistantLocalStore(new File(tmp.newFolder("b-reconnect"), "store.txt"));
        storeB.load();
        storeB.upsertLocal(draftTodo("todo-b", "本地待办 B", "node_b"), "node_b");
        storeB.save();

        NodeSyncCoordinator.NodeConfig cfgB = baseConfig("node_b");
        cfgB.laptopPairKey32 = kLaptopB;
        cfgB.laptopPort = laptopPort;
        cfgB.peerNodeId = "node_a";
        cfgB.peerHost = "127.0.0.1";
        cfgB.peerPort = peerServer.getBoundPort();
        cfgB.peerPairKey32 = kPeer;
        cfgB.utcClockMs = anchorB::currentDisplayUtcMs;
        NodeSyncCoordinator coordinatorB = new NodeSyncCoordinator(cfgB, storeB, anchorB, clockB);
        coordinatorB.start();

        assertTrue("笔记本离线时应先由对端中继锚点",
                waitUntil(() -> "peer".equals(coordinatorB.getSyncState().link)
                        && anchorB.getSource() == MonotonicClockAnchor.Source.PEER_ESTIMATED
                        && anchorB.currentDisplayUtcMs() == PEER_ANCHOR_UTC, 5000));

        // 笔记本恢复上线：模拟笔记本 WS 服务端（server_utc_ms = LAPTOP_UTC）。
        final List<String> laptopReceived = Collections.synchronizedList(new ArrayList<>());
        AssistantEmbeddedWsServer.Config laptopCfg = new AssistantEmbeddedWsServer.Config();
        laptopCfg.serverId = "laptop";
        laptopCfg.bindHost = "127.0.0.1";
        laptopCfg.port = laptopPort;
        laptopCfg.pairKeys.put("node_b", kLaptopB);
        laptopCfg.utcClockMs = () -> LAPTOP_UTC;
        final AssistantEmbeddedWsServer laptopServer = new AssistantEmbeddedWsServer(laptopCfg);
        laptopServer.setMessageHandler((clientNodeId, json) -> laptopReceived.add(json));
        laptopServer.setConnectionListener(new AssistantEmbeddedWsServer.ConnectionListener() {
            @Override
            public void onClientConnected(String clientNodeId) {
                laptopServer.sendEncryptedToNode(clientNodeId,
                        todoUpsertJson("todo-laptop", "笔记本待办", 1, "laptop", 0));
            }

            @Override
            public void onClientDisconnected(String clientNodeId) {}
        });
        laptopServer.start();

        clockB.nowMs += 5_000L;
        coordinatorB.tick();
        assertTrue("笔记本恢复后应切回并完成双向补差",
                waitUntil(() -> "laptop".equals(coordinatorB.getSyncState().link)
                        && anchorB.getSource() == MonotonicClockAnchor.Source.LAPTOP
                        && storeB.getTodo("todo-laptop") != null
                        && !laptopReceived.isEmpty(), 5000));

        // 笔记本权威锚点覆盖邻机估算。
        assertTrue(anchorB.hasValidCalendarDate());
        assertEquals(LAPTOP_UTC, anchorB.currentDisplayUtcMs());
        assertEquals("", coordinatorB.getSyncState().peerNodeId);
        // 切回后 P2P 链路已关闭（对端不再持有 node_b）。
        assertTrue(waitUntil(() -> !peerServer.hasConnectedClient("node_b"), 3000));

        // 笔记本收到 B 的本地待办（双向补差）。
        boolean sawTodoB = false;
        synchronized (laptopReceived) {
            for (String json : laptopReceived) {
                if (json.contains("\"type\":\"todo_upsert\"") && json.contains("todo-b")
                        && json.contains("本地待办 B")) {
                    sawTodoB = true;
                }
            }
        }
        assertTrue("笔记本应收到节点 B 的待办增量: " + laptopReceived, sawTodoB);

        coordinatorB.stop();
        laptopServer.stop();
        peerServer.stop();
    }

    @Test
    public void laptopHeartbeatTimeoutIsMeasuredOnMonotonicClock() throws Exception {
        final byte[] kLaptopB = filledKey(0x88);
        final int laptopPort = freePort();
        AssistantEmbeddedWsServer.Config laptopCfg = new AssistantEmbeddedWsServer.Config();
        laptopCfg.serverId = "laptop";
        laptopCfg.bindHost = "127.0.0.1";
        laptopCfg.port = laptopPort;
        laptopCfg.pairKeys.put("node_b", kLaptopB);
        laptopCfg.utcClockMs = () -> LAPTOP_UTC;
        final AssistantEmbeddedWsServer laptopServer = new AssistantEmbeddedWsServer(laptopCfg);
        laptopServer.start();

        final FakeClock clockB = new FakeClock(30_000L);
        final MonotonicClockAnchor anchorB = new MonotonicClockAnchor(clockB);
        AssistantLocalStore storeB = new AssistantLocalStore(new File(tmp.newFolder("b-timeout"), "store.txt"));
        storeB.load();
        NodeSyncCoordinator.NodeConfig cfgB = baseConfig("node_b");
        cfgB.laptopPairKey32 = kLaptopB;
        cfgB.laptopPort = laptopPort;
        NodeSyncCoordinator coordinatorB = new NodeSyncCoordinator(cfgB, storeB, anchorB, clockB);
        coordinatorB.start();
        assertTrue(waitUntil(() -> "laptop".equals(coordinatorB.getSyncState().link), 4000));
        assertEquals(MonotonicClockAnchor.Source.LAPTOP, anchorB.getSource());

        // 未满 15 秒：保持笔记本链路。
        clockB.nowMs += 14_999L;
        coordinatorB.tick();
        assertEquals("laptop", coordinatorB.getSyncState().link);
        assertTrue(coordinatorB.getSyncState().laptopHeartbeatAgeMs >= 14_999L);

        // 超过 15 秒无笔记本流量：单调心跳超时触发断开（无对端时回落 disconnected）。
        clockB.nowMs += 2L;
        coordinatorB.tick();
        assertTrue("超过 15 秒应判定笔记本心跳超时",
                waitUntil(() -> !"laptop".equals(coordinatorB.getSyncState().link)
                        || coordinatorB.getSyncState().laptopHeartbeatAgeMs < 15_000L, 3000));

        coordinatorB.stop();
        laptopServer.stop();
    }

    @Test
    public void wsProtocolRoundTripsEscapedQuotesBackslashNewlineAndUnicode() {
        String[] values = {
                "a\"b\\c\n中",
                "结尾反斜杠\\",
                "制表\t回车\r混合",
                "引号\"中\\反斜杠",
                "控制\u0001字符",
        };
        for (String value : values) {
            String json = "{\"title\":\"" + AssistantWsProtocol.escapeJson(value) + "\"}";
            assertEquals("JSON 字符串往返必须无损", value,
                    AssistantWsProtocol.extractJsonString(json, "title"));
        }

        // 字面 Unicode 转义（四个十六进制位）解码为对应字符。
        assertEquals("中文", AssistantWsProtocol.extractJsonString("{\"title\":\"\\u4e2d\\u6587\"}", "title"));
        // 值内的 \" 不得被当作结束引号。
        assertEquals("a\"b", AssistantWsProtocol.extractJsonString("{\"title\":\"a\\\"b\"}", "title"));
        // \/、\b、\f 标准转义。
        assertEquals("a/b\b\f", AssistantWsProtocol.extractJsonString("{\"title\":\"a\\/b\\b\\f\"}", "title"));
        // 未知转义按字面保留被转义字符（不静默丢弃）。
        assertEquals("xq", AssistantWsProtocol.extractJsonString("{\"title\":\"x\\q\"}", "title"));

        // 未闭合、非法 Unicode 转义、缺少 key 均返回 null（不静默损坏）。
        assertNull(AssistantWsProtocol.extractJsonString("{\"title\":\"abc", "title"));
        assertNull(AssistantWsProtocol.extractJsonString("{\"title\":\"\\u12\"}", "title"));
        assertNull(AssistantWsProtocol.extractJsonString("{\"title\":\"\\uZZZZ\"}", "title"));
        assertNull(AssistantWsProtocol.extractJsonString("{\"other\":\"x\"}", "title"));
        assertNull(AssistantWsProtocol.extractJsonString(null, "title"));
    }

    @Test
    public void concurrentSendAndClosePreservesSeqAndThrowsNoUncaughtNpe() throws Exception {
        final byte[] pairKey = filledKey(0x5A);
        AssistantEmbeddedWsServer.Config serverCfg = new AssistantEmbeddedWsServer.Config();
        serverCfg.serverId = "node_a";
        serverCfg.bindHost = "127.0.0.1";
        serverCfg.port = 0;
        serverCfg.pairKeys.put("node_b", pairKey);
        serverCfg.utcClockMs = () -> 0L;
        final AssistantEmbeddedWsServer server = new AssistantEmbeddedWsServer(serverCfg);
        final List<String> received = Collections.synchronizedList(new ArrayList<>());
        server.setMessageHandler((clientNodeId, json) -> received.add(json));
        server.start();
        final int port = server.getBoundPort();
        AssistantWsClient sender = null;
        try {
            // (a) 多线程并发 sendJson：写锁必须覆盖「加密递增序号 + socket 写出」，
            // 否则对端会因序号乱序触发 replay_or_out_of_order 断链并丢失消息。
            AssistantWsClient.Config cc = new AssistantWsClient.Config();
            cc.host = "127.0.0.1";
            cc.port = port;
            cc.clientId = "node_b";
            cc.expectedServerId = "node_a";
            cc.pairKey32 = pairKey;
            cc.connectTimeoutMs = 2000;
            cc.handshakeTimeoutMs = 2000;
            sender = new AssistantWsClient(cc);
            assertTrue("前置：客户端应完成握手", sender.connectAndHandshake());
            sender.startReader(new AssistantWsClient.Listener() {
                @Override public void onMessage(String json) {}

                @Override public void onHeartbeat() {}

                @Override public void onDisconnected(String reason) {}
            });

            final int threads = 6;
            final int perThread = 30;
            final int total = threads * perThread;
            final AssistantWsClient sendClient = sender;
            final List<Throwable> sendFailures = Collections.synchronizedList(new ArrayList<>());
            final CountDownLatch go = new CountDownLatch(1);
            List<Thread> workers = new ArrayList<>();
            for (int t = 0; t < threads; t++) {
                final int tid = t;
                Thread w = new Thread(() -> {
                    try {
                        go.await();
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                        return;
                    }
                    for (int k = 0; k < perThread; k++) {
                        try {
                            sendClient.sendJson("{\"type\":\"stress\",\"payload\":\"t" + tid + "-" + k + "\"}");
                        } catch (IOException | RuntimeException e) {
                            sendFailures.add(e);
                        }
                    }
                }, "send-stress-" + tid);
                w.setUncaughtExceptionHandler((th, e) -> sendFailures.add(e));
                workers.add(w);
                w.start();
            }
            go.countDown();
            for (Thread w : workers) {
                w.join(10_000L);
            }
            assertTrue("并发发送不得出现失败: " + sendFailures, sendFailures.isEmpty());
            assertTrue("服务端应完整收到全部并发消息: " + received.size() + "/" + total,
                    waitUntil(() -> received.size() >= total, 5000));
            Set<String> seen = new HashSet<>();
            synchronized (received) {
                for (String json : received) {
                    String payload = AssistantWsProtocol.extractJsonString(json, "payload");
                    if (payload != null) {
                        seen.add(payload);
                    }
                }
            }
            assertEquals("全部唯一 payload 都必须无损送达", total, seen.size());
            sender.close();

            // (b) 发送与 close 并发：只允许 IOException，不得有未捕获 RuntimeException/NPE。
            final List<Throwable> uncaught = Collections.synchronizedList(new ArrayList<>());
            for (int round = 0; round < 3; round++) {
                final AssistantWsClient racer = new AssistantWsClient(cc);
                assertTrue("前置：racer 应完成握手", racer.connectAndHandshake());
                racer.startReader(new AssistantWsClient.Listener() {
                    @Override public void onMessage(String json) {}

                    @Override public void onHeartbeat() {}

                    @Override public void onDisconnected(String reason) {}
                });
                List<Thread> raceThreads = new ArrayList<>();
                for (int t = 0; t < 4; t++) {
                    final int tid = t;
                    Thread w = new Thread(() -> {
                        for (int k = 0; k < 120; k++) {
                            try {
                                racer.sendJson("{\"type\":\"race\",\"payload\":\"r" + tid + "-" + k + "\"}");
                            } catch (IOException ignored) {
                                // 连接已关闭属预期。
                            } catch (RuntimeException e) {
                                uncaught.add(e);
                            }
                        }
                    }, "race-send-" + round + "-" + t);
                    w.setUncaughtExceptionHandler((th, e) -> uncaught.add(e));
                    raceThreads.add(w);
                    w.start();
                }
                Thread closer = new Thread(() -> {
                    for (int k = 0; k < 40; k++) {
                        racer.close();
                        Thread.yield();
                    }
                }, "race-close-" + round);
                closer.setUncaughtExceptionHandler((th, e) -> uncaught.add(e));
                closer.start();
                for (Thread w : raceThreads) {
                    w.join(10_000L);
                }
                closer.join(10_000L);
                racer.close();
            }
            assertTrue("并发 close/sendJson 不得抛出未捕获异常: " + uncaught, uncaught.isEmpty());
        } finally {
            if (sender != null) {
                sender.close();
            }
            server.stop();
        }
    }

    @Test
    public void embeddedServerRejectsConnectionsAboveMaxLimit() throws Exception {
        final byte[] kPair = filledKey(0x9A);
        AssistantEmbeddedWsServer.Config cfg = new AssistantEmbeddedWsServer.Config();
        cfg.serverId = "node_a";
        cfg.bindHost = "127.0.0.1";
        cfg.port = 0;
        cfg.pairKeys.put("node_b", kPair);
        cfg.utcClockMs = () -> 0L;
        final AssistantEmbeddedWsServer server = new AssistantEmbeddedWsServer(cfg);
        server.start();
        final int port = server.getBoundPort();
        final List<Socket> rawSockets = Collections.synchronizedList(new ArrayList<>());
        final AtomicBoolean keepRawAlive = new AtomicBoolean(true);
        // 裸连接周期性发送空白字节，保持服务端 readHttpHead 的 3 秒读超时不触发，避免慢机 flake。
        Thread rawFeeder = new Thread(() -> {
            while (keepRawAlive.get()) {
                synchronized (rawSockets) {
                    for (Socket s : rawSockets) {
                        try {
                            s.getOutputStream().write(' ');
                            s.getOutputStream().flush();
                        } catch (IOException | RuntimeException ignored) {
                            // 连接已关闭
                        }
                    }
                }
                try {
                    Thread.sleep(250L);
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    return;
                }
            }
        }, "raw-keepalive");
        rawFeeder.setDaemon(true);
        rawFeeder.start();
        AssistantWsClient client = null;
        try {
            for (int i = 0; i < AssistantEmbeddedWsServer.MAX_CONNECTIONS; i++) {
                Socket s = new Socket();
                s.connect(new InetSocketAddress("127.0.0.1", port), 2000);
                synchronized (rawSockets) {
                    rawSockets.add(s);
                }
            }
            assertTrue("服务端应接受满额连接",
                    waitUntil(() -> server.activeConnectionCount()
                            == AssistantEmbeddedWsServer.MAX_CONNECTIONS, 5000));

            Socket overflow = new Socket();
            overflow.connect(new InetSocketAddress("127.0.0.1", port), 2000);
            try {
                overflow.setSoTimeout(2000);
                InputStream in = overflow.getInputStream();
                ByteArrayOutputStream buf = new ByteArrayOutputStream();
                int b;
                while ((b = in.read()) >= 0) {
                    buf.write(b);
                }
                String resp = new String(buf.toByteArray(), StandardCharsets.UTF_8);
                assertTrue("超过上限的连接必须被拒绝并关闭: " + resp, resp.contains("503"));
                assertFalse("被拒绝连接不得升级为 WebSocket", resp.contains("101"));
            } finally {
                try {
                    overflow.close();
                } catch (IOException ignored) {
                    // ignore
                }
            }
            assertTrue("拒绝分支不得占用活跃槽",
                    waitUntil(() -> server.activeConnectionCount()
                            == AssistantEmbeddedWsServer.MAX_CONNECTIONS, 2000));

            // 释放一条旧连接后计数回退，新握手应成功（证明上限不是永久锁死）。
            Socket released;
            synchronized (rawSockets) {
                released = rawSockets.remove(0);
            }
            released.close();
            assertTrue("关闭旧连接后活跃计数应下降",
                    waitUntil(() -> server.activeConnectionCount()
                            < AssistantEmbeddedWsServer.MAX_CONNECTIONS, 3000));

            AssistantWsClient.Config cc = new AssistantWsClient.Config();
            cc.host = "127.0.0.1";
            cc.port = port;
            cc.clientId = "node_b";
            cc.expectedServerId = "node_a";
            cc.pairKey32 = kPair;
            cc.connectTimeoutMs = 2000;
            cc.handshakeTimeoutMs = 2000;
            client = new AssistantWsClient(cc);
            assertTrue("释放容量后应允许新连接完成握手", client.connectAndHandshake());
            final AssistantWsClient activeClient = client;
            assertTrue("握手完成后的 WS 连接应计入活跃连接（期望满额），当前=" + server.activeConnectionCount(),
                    waitUntil(() -> server.activeConnectionCount()
                            == AssistantEmbeddedWsServer.MAX_CONNECTIONS, 2000));
            assertTrue("握手完成后的 WS 连接应登记到 connections",
                    waitUntil(() -> server.hasConnectedClient("node_b"), 2000));

            // 断开已建立客户端并释放全部裸连接后，活跃计数必须归零（槽只释放一次且无泄漏）。
            activeClient.close();
            synchronized (rawSockets) {
                for (Socket s : rawSockets) {
                    try {
                        s.close();
                    } catch (IOException ignored) {
                        // ignore
                    }
                }
                rawSockets.clear();
            }
            assertTrue("全部连接关闭后活跃计数应归零，当前=" + server.activeConnectionCount(),
                    waitUntil(() -> server.activeConnectionCount() == 0, 3000));

            // 独立验证：仅一条已完成握手的 WS 连接计入活跃数，且断开后降回 0。
            client = new AssistantWsClient(cc);
            assertTrue("独立握手应成功", client.connectAndHandshake());
            assertTrue("已完成握手的连接必须计入活跃连接（期望 1），当前=" + server.activeConnectionCount(),
                    waitUntil(() -> server.activeConnectionCount() == 1, 2000));
            client.close();
            assertTrue("客户端断开后活跃计数应降回 0，当前=" + server.activeConnectionCount(),
                    waitUntil(() -> server.activeConnectionCount() == 0, 3000));
        } finally {
            if (client != null) {
                client.close();
            }
            keepRawAlive.set(false);
            rawFeeder.interrupt();
            synchronized (rawSockets) {
                for (Socket s : rawSockets) {
                    try {
                        s.close();
                    } catch (IOException ignored) {
                        // ignore
                    }
                }
                rawSockets.clear();
            }
            server.stop();
        }
    }

    @Test
    public void publishLocalTodoChangeDoesNotBlockOnHandshakeAndUsesBackoff() throws Exception {
        // “吞连接不应答”的本地服务端：accept 后不读不写，迫使客户端握手超时。
        final ServerSocket stubServer = new ServerSocket(0, 8, InetAddress.getByName("127.0.0.1"));
        final int stubPort = stubServer.getLocalPort();
        final AtomicInteger acceptCount = new AtomicInteger();
        final List<Socket> accepted = Collections.synchronizedList(new ArrayList<>());
        final AtomicBoolean stubRun = new AtomicBoolean(true);
        Thread acceptThread = new Thread(() -> {
            while (stubRun.get()) {
                try {
                    Socket s = stubServer.accept();
                    acceptCount.incrementAndGet();
                    accepted.add(s);
                } catch (IOException e) {
                    if (!stubRun.get()) {
                        return;
                    }
                }
            }
        }, "stub-accept");
        acceptThread.setDaemon(true);
        acceptThread.start();

        final FakeClock clock = new FakeClock(50_000L);
        final MonotonicClockAnchor anchor = new MonotonicClockAnchor(clock);
        AssistantLocalStore store =
                new AssistantLocalStore(new File(tmp.newFolder("b-backoff"), "store.txt"));
        store.load();
        NodeSyncCoordinator.NodeConfig cfg = baseConfig("node_b");
        cfg.laptopPairKey32 = filledKey(0x99);
        cfg.laptopPort = stubPort;
        cfg.connectTimeoutMs = 300;
        cfg.handshakeTimeoutMs = 700;
        cfg.tickIntervalMs = 10;
        final NodeSyncCoordinator coordinator = new NodeSyncCoordinator(cfg, store, anchor, clock);
        Thread starter = new Thread(() -> {
            try {
                coordinator.start();
            } catch (IOException ignored) {
                // 不应发生
            }
        }, "coordinator-starter");
        try {
            starter.start();
            assertTrue("首次建连应被 stub 接受", waitUntil(() -> acceptCount.get() == 1, 3000));

            // 握手阻塞期间 publishLocalTodoChange 只入队，不得等待全局锁/握手完成。
            AssistantTodoItem live = store.upsertLocal(draftTodo("todo-live", "实时待办", "node_b"), "node_b");
            long t0 = System.nanoTime();
            coordinator.publishLocalTodoChange(live);
            long elapsedMs = (System.nanoTime() - t0) / 1_000_000L;
            assertTrue("publishLocalTodoChange 不得被握手阻塞（实测 " + elapsedMs + "ms）", elapsedMs < 300L);

            starter.join(5000L);
            assertFalse("首次握手失败后 start() 应已返回", starter.isAlive());
            assertEquals(1, acceptCount.get());

            // 退避窗口内 tick 不得重连。
            coordinator.tick();
            assertEquals("退避窗口内不得发起第二次连接", 1, acceptCount.get());

            // 推进 INITIAL_RECONNECT_BACKOFF_MS 后允许重连。
            clock.nowMs += NodeSyncCoordinator.INITIAL_RECONNECT_BACKOFF_MS;
            coordinator.tick();
            assertEquals("退避到期后应允许重连", 2, acceptCount.get());

            // 指数退避：下一次窗口翻倍为 2 * INITIAL。
            clock.nowMs += NodeSyncCoordinator.INITIAL_RECONNECT_BACKOFF_MS;
            coordinator.tick();
            assertEquals("第二次失败后窗口应翻倍", 2, acceptCount.get());
            clock.nowMs += NodeSyncCoordinator.INITIAL_RECONNECT_BACKOFF_MS;
            coordinator.tick();
            assertEquals("退避翻倍到期后才允许第三次连接", 3, acceptCount.get());
        } finally {
            coordinator.stop();
            stubRun.set(false);
            try {
                stubServer.close();
            } catch (IOException ignored) {
                // ignore
            }
            synchronized (accepted) {
                for (Socket s : accepted) {
                    try {
                        s.close();
                    } catch (IOException ignored) {
                        // ignore
                    }
                }
            }
            acceptThread.join(1000L);
        }
    }

    @Test
    public void defaultUtcClockFallsBackToMonotonicAnchorNotZero() throws Exception {
        NodeSyncCoordinator.NodeConfig defaults = new NodeSyncCoordinator.NodeConfig();
        assertNull("NodeConfig.utcClockMs 默认必须为 null 以回退单调锚点", defaults.utcClockMs);

        final byte[] kPeer = filledKey(0xAB);
        final FakeClock clockA = new FakeClock(1_000L);
        final MonotonicClockAnchor anchorA = new MonotonicClockAnchor(clockA);
        anchorA.updateFromLaptop(ANCHOR_A_UTC);
        AssistantLocalStore storeA =
                new AssistantLocalStore(new File(tmp.newFolder("a-default-utc"), "store.txt"));
        storeA.load();
        NodeSyncCoordinator.NodeConfig cfgA = baseConfig("node_a");
        cfgA.peerNodeId = "node_b";
        cfgA.peerPairKey32 = kPeer;
        cfgA.peerListenEnabled = true;
        cfgA.peerListenHost = "127.0.0.1";
        cfgA.peerListenPort = 0;
        // 不显式设置 utcClockMs：必须回退到单调锚点而非 0。
        NodeSyncCoordinator coordinatorA = new NodeSyncCoordinator(cfgA, storeA, anchorA, clockA);
        AssistantWsClient client = null;
        try {
            coordinatorA.start();
            int port = coordinatorA.getPeerListenPort();
            assertTrue("对端监听端口应已绑定", port > 0);
            AssistantWsClient.Config cc = new AssistantWsClient.Config();
            cc.host = "127.0.0.1";
            cc.port = port;
            cc.clientId = "node_b";
            cc.expectedServerId = "node_a";
            cc.pairKey32 = kPeer;
            cc.connectTimeoutMs = 2000;
            cc.handshakeTimeoutMs = 2000;
            client = new AssistantWsClient(cc);
            assertTrue("裸客户端应完成握手", client.connectAndHandshake());
            assertEquals(anchorA.currentDisplayUtcMs(), client.getServerUtcMs());
            assertTrue("握手返回的 UTC 必须非 0", client.getServerUtcMs() > 0L);
        } finally {
            if (client != null) {
                client.close();
            }
            coordinatorA.stop();
        }
    }

    // ---------------------------------------------------------------------
    // W4-3（E-03）：入站卡片帧解析/持久化/监听与 FeedCardViewModel 注入。
    // ---------------------------------------------------------------------

    private static String repeatChar(char c, int count) {
        StringBuilder sb = new StringBuilder(count);
        for (int i = 0; i < count; i++) {
            sb.append(c);
        }
        return sb.toString();
    }

    private static String cardFrame(String type, String cardId, String cardType, String visibility,
                                    String title, String summary, int priority, long docRev) {
        return "{\"type\":\"" + type + "\",\"card_id\":\"" + cardId + "\",\"card_type\":\""
                + cardType + "\",\"source\":\"ext.laptop\",\"visibility\":\"" + visibility
                + "\",\"title\":\"" + title + "\",\"summary\":\"" + summary
                + "\",\"priority\":" + priority + ",\"doc_rev\":" + docRev
                + ",\"issued_utc_ms\":" + LAPTOP_UTC + ",\"ttl_sec\":900"
                + ",\"payload_json\":\"{\\\"temp\\\":\\\"12C\\\"}\"}";
    }

    @Test
    public void laptopCardFramesPersistNotifyAndInjectIntoFeedCardViewModel() throws Exception {
        final byte[] kLaptopB = filledKey(0x99);
        final int laptopPort = freePort();
        AssistantEmbeddedWsServer.Config laptopCfg = new AssistantEmbeddedWsServer.Config();
        laptopCfg.serverId = "laptop";
        laptopCfg.bindHost = "127.0.0.1";
        laptopCfg.port = laptopPort;
        laptopCfg.pairKeys.put("node_b", kLaptopB);
        laptopCfg.utcClockMs = () -> LAPTOP_UTC;
        final AssistantEmbeddedWsServer laptopServer = new AssistantEmbeddedWsServer(laptopCfg);
        laptopServer.setConnectionListener(new AssistantEmbeddedWsServer.ConnectionListener() {
            @Override
            public void onClientConnected(String clientNodeId) {
                laptopServer.sendEncryptedToNode(clientNodeId, cardFrame(
                        "card_upsert", "weather:laptop", "weather", "public_lockscreen",
                        "今日天气", "12°C 多云", 40, 1));
                laptopServer.sendEncryptedToNode(clientNodeId, cardFrame(
                        "card_sync", "holiday:laptop", "holiday", "public_lockscreen",
                        "节假日", "今日休息", 50, 2));
                // 缺省 priority/ttl_sec/doc_rev/payload_json：走安全默认值。
                laptopServer.sendEncryptedToNode(clientNodeId,
                        "{\"type\":\"feed_card\",\"card_id\":\"holiday:defaults\","
                                + "\"card_type\":\"holiday\",\"visibility\":\"public_lockscreen\","
                                + "\"title\":\"默认节假日\",\"summary\":\"休\"}");
                // 以下非白名单/私有/超长帧必须被忽略，不写库也不通知。
                laptopServer.sendEncryptedToNode(clientNodeId, cardFrame(
                        "card_upsert", "alert:bad", "alert", "public_lockscreen",
                        "告警", "忽略", 50, 1));
                laptopServer.sendEncryptedToNode(clientNodeId, cardFrame(
                        "card_upsert", "weather:private", "weather", "private_unlocked",
                        "私有天气", "忽略", 50, 1));
                laptopServer.sendEncryptedToNode(clientNodeId, cardFrame(
                        "card_upsert", "weather:long", "weather", "public_lockscreen",
                        repeatChar('a', 5000), "忽略", 50, 1));
                // M-12：visibility 缺失/空 card_id/负值/超长 source 必须忽略。
                laptopServer.sendEncryptedToNode(clientNodeId,
                        "{\"type\":\"card_upsert\",\"card_id\":\"weather:novis\","
                                + "\"card_type\":\"weather\",\"title\":\"无可见性\"}");
                laptopServer.sendEncryptedToNode(clientNodeId,
                        "{\"type\":\"card_upsert\",\"card_id\":\"\",\"card_type\":\"weather\","
                                + "\"visibility\":\"public_lockscreen\"}");
                laptopServer.sendEncryptedToNode(clientNodeId,
                        "{\"type\":\"card_upsert\",\"card_id\":\"weather:negprio\","
                                + "\"card_type\":\"weather\",\"visibility\":\"public_lockscreen\","
                                + "\"priority\":-1}");
                laptopServer.sendEncryptedToNode(clientNodeId,
                        "{\"type\":\"card_upsert\",\"card_id\":\"weather:negttl\","
                                + "\"card_type\":\"weather\",\"visibility\":\"public_lockscreen\","
                                + "\"ttl_sec\":-5}");
                laptopServer.sendEncryptedToNode(clientNodeId,
                        "{\"type\":\"card_upsert\",\"card_id\":\"weather:negrev\","
                                + "\"card_type\":\"weather\",\"visibility\":\"public_lockscreen\","
                                + "\"doc_rev\":-2}");
                laptopServer.sendEncryptedToNode(clientNodeId, cardFrame(
                        "card_upsert", "weather:longsrc", "weather", "public_lockscreen",
                        "长来源", "忽略", 50, 1).replace("\"ext.laptop\"",
                        "\"" + repeatChar('s', 65) + "\""));
            }

            @Override
            public void onClientDisconnected(String clientNodeId) {}
        });
        laptopServer.start();

        final FakeClock clockB = new FakeClock(40_000L);
        final MonotonicClockAnchor anchorB = new MonotonicClockAnchor(clockB);
        AssistantLocalStore storeB =
                new AssistantLocalStore(new File(tmp.newFolder("b-cards"), "store.txt"));
        storeB.load();
        NodeSyncCoordinator.NodeConfig cfgB = baseConfig("node_b");
        cfgB.laptopPairKey32 = kLaptopB;
        cfgB.laptopPort = laptopPort;
        cfgB.utcClockMs = anchorB::currentDisplayUtcMs;
        NodeSyncCoordinator coordinatorB = new NodeSyncCoordinator(cfgB, storeB, anchorB, clockB);
        final List<List<AssistantFeedCard>> notifications =
                Collections.synchronizedList(new ArrayList<>());
        final AtomicInteger listenerCalls = new AtomicInteger();
        coordinatorB.setFeedCardListener(cards -> {
            notifications.add(cards);
            // 首次回调故意抛异常：监听器异常必须被捕获且不影响后续入站帧。
            if (listenerCalls.incrementAndGet() == 1) {
                throw new RuntimeException("listener_boom");
            }
        });
        coordinatorB.start();

        assertTrue("应收到 3 张公开 weather/holiday 卡片并持久化，且监听器异常不打断链路",
                waitUntil(() -> listenerCalls.get() >= 3
                        && storeB.listFeedCards().size() == 3, 5000));

        List<AssistantFeedCard> persisted = storeB.listFeedCards();
        AssistantFeedCard weather = findCard(persisted, "weather:laptop");
        assertNotNull("天气卡片应已落库", weather);
        assertEquals("weather", weather.cardType);
        assertEquals("public_lockscreen", weather.visibility);
        assertEquals("今日天气", weather.title);
        assertEquals("12°C 多云", weather.summary);
        assertEquals(40, weather.priority);
        assertEquals(1L, weather.docRev);
        assertEquals(900, weather.ttlSec);
        assertEquals("{\"temp\":\"12C\"}", weather.payloadJson);
        assertNotNull("节假日卡片应已落库", findCard(persisted, "holiday:laptop"));
        AssistantFeedCard defaults = findCard(persisted, "holiday:defaults");
        assertNotNull("默认字段卡片应已落库", defaults);
        assertEquals(50, defaults.priority);
        assertEquals(900, defaults.ttlSec);
        assertEquals(0L, defaults.docRev);
        assertEquals("{}", defaults.payloadJson);
        assertNull("alert 非白名单类型必须忽略", findCard(persisted, "alert:bad"));
        assertNull("private_lockscreen 私有卡片必须忽略", findCard(persisted, "weather:private"));
        assertNull("超长 title 帧必须忽略", findCard(persisted, "weather:long"));
        assertNull("visibility 缺失帧必须忽略", findCard(persisted, "weather:novis"));
        assertNull("空 card_id 帧必须忽略", findCard(persisted, ""));
        assertNull("负 priority 帧必须忽略", findCard(persisted, "weather:negprio"));
        assertNull("负 ttl 帧必须忽略", findCard(persisted, "weather:negttl"));
        assertNull("负 doc_rev 帧必须忽略", findCard(persisted, "weather:negrev"));
        assertNull("超长 source 帧必须忽略", findCard(persisted, "weather:longsrc"));

        // 监听器收到完整列表副本；getFeedCards 同样返回副本。
        List<AssistantFeedCard> lastNotification;
        synchronized (notifications) {
            lastNotification = notifications.get(notifications.size() - 1);
        }
        assertEquals(3, lastNotification.size());
        List<AssistantFeedCard> viaGetter = coordinatorB.getFeedCards();
        assertEquals(3, viaGetter.size());
        viaGetter.clear();
        assertEquals("getFeedCards 必须返回副本", 3, coordinatorB.getFeedCards().size());

        // 注入 FeedCardViewModel 后：锁定视图可见天气/节假日，解锁视图同样可见。
        FeedCardViewModel feed = new FeedCardViewModel(storeB, clockB);
        feed.setCards(storeB.listFeedCards());
        boolean sawWeather = false;
        boolean sawHoliday = false;
        for (FeedCardViewModel.ViewCard c : feed.buildLockedCards()) {
            if ("weather:laptop".equals(c.cardId)) {
                sawWeather = true;
                assertEquals("今日天气", c.title);
            }
            if ("holiday:laptop".equals(c.cardId)) {
                sawHoliday = true;
                assertEquals("节假日", c.title);
            }
        }
        assertTrue("锁定卡片视图应包含入站天气卡片", sawWeather);
        assertTrue("锁定卡片视图应包含入站节假日卡片", sawHoliday);
        assertFalse("私有/未知卡片不得进入锁定视图",
                containsCardId(feed.buildLockedCards(), "alert:bad")
                        || containsCardId(feed.buildLockedCards(), "weather:private"));

        // 持久化结果可跨重启加载。
        AssistantLocalStore reloaded =
                new AssistantLocalStore(new File(storeB.getFile().getAbsolutePath()));
        reloaded.load();
        assertEquals(3, reloaded.listFeedCards().size());

        // M-12：setFeedCardListener(null) 后入站卡片仍持久化但不再通知监听器。
        coordinatorB.setFeedCardListener(null);
        final int callsBeforeNull = listenerCalls.get();
        assertTrue(laptopServer.sendEncryptedToNode("node_b", cardFrame(
                "card_upsert", "weather:after-null", "weather", "public_lockscreen",
                "取消监听后", "1°C", 30, 3)));
        assertTrue("取消监听后卡片仍应持久化",
                waitUntil(() -> storeB.listFeedCards().size() == 4, 3000));
        Thread.sleep(100L);
        assertEquals("取消监听后不得回调", callsBeforeNull, listenerCalls.get());
        assertNotNull(findCard(storeB.listFeedCards(), "weather:after-null"));

        coordinatorB.stop();
        laptopServer.stop();
    }

    @Test
    public void peerCardFramesAreRejectedAndAuditedWithoutBlockingTodoSync() throws Exception {
        final byte[] kPeer = filledKey(0xBC);
        final int deadLaptopPort = freePort();
        AssistantEmbeddedWsServer.Config serverCfg = new AssistantEmbeddedWsServer.Config();
        serverCfg.serverId = "node_a";
        serverCfg.bindHost = "127.0.0.1";
        serverCfg.port = 0;
        serverCfg.pairKeys.put("node_b", kPeer);
        serverCfg.utcClockMs = () -> 0L;
        final AssistantEmbeddedWsServer peerServer = new AssistantEmbeddedWsServer(serverCfg);
        peerServer.setConnectionListener(new AssistantEmbeddedWsServer.ConnectionListener() {
            @Override
            public void onClientConnected(String clientNodeId) {
                String[] types = {"card_upsert", "card_sync", "feed_card"};
                // 混合三种卡片帧类型并发 70 帧：全部拒绝且安全告警有界（M-5）。
                for (int i = 0; i < 70; i++) {
                    peerServer.sendEncryptedToNode(clientNodeId, cardFrame(
                            types[i % types.length], "weather:forged:" + i, "weather",
                            "public_lockscreen", "伪造天气", "29°C 晴", 50, 1));
                }
                peerServer.sendEncryptedToNode(clientNodeId,
                        todoUpsertJson("todo-after-card", "后于卡片", 1, "node_a", 0));
            }

            @Override
            public void onClientDisconnected(String clientNodeId) {}
        });
        peerServer.start();

        final FakeClock clockB = new FakeClock(50_000L);
        final MonotonicClockAnchor anchorB = new MonotonicClockAnchor(clockB);
        AssistantLocalStore storeB =
                new AssistantLocalStore(new File(tmp.newFolder("b-card-peer"), "store.txt"));
        storeB.load();
        NodeSyncCoordinator.NodeConfig cfgB = baseConfig("node_b");
        cfgB.laptopPairKey32 = filledKey(0xCD);
        cfgB.laptopPort = deadLaptopPort;
        cfgB.peerNodeId = "node_a";
        cfgB.peerHost = "127.0.0.1";
        cfgB.peerPort = peerServer.getBoundPort();
        cfgB.peerPairKey32 = kPeer;
        cfgB.utcClockMs = anchorB::currentDisplayUtcMs;
        NodeSyncCoordinator coordinatorB = new NodeSyncCoordinator(cfgB, storeB, anchorB, clockB);
        final AtomicInteger cardCallbacks = new AtomicInteger();
        coordinatorB.setFeedCardListener(cards -> cardCallbacks.incrementAndGet());
        coordinatorB.start();

        assertTrue("邻机卡片帧应被拒绝并记录安全告警，普通待办同步仍工作",
                waitUntil(() -> coordinatorB.getSecurityAlerts().contains("rejected_card_from_node_a")
                        && coordinatorB.getSecurityAlerts().size() == NodeSyncCoordinator.MAX_SECURITY_ALERTS
                        && storeB.getTodo("todo-after-card") != null, 5000));
        List<String> alerts = coordinatorB.getSecurityAlerts();
        assertEquals("安全告警必须按上限 64 截断", NodeSyncCoordinator.MAX_SECURITY_ALERTS,
                alerts.size());
        for (String alert : alerts) {
            assertEquals("rejected_card_from_node_a", alert);
        }
        assertTrue("来自邻机的卡片帧不得写入卡片缓存", storeB.listFeedCards().isEmpty());
        assertEquals("拒绝的卡片帧不得通知监听器", 0, cardCallbacks.get());

        coordinatorB.stop();
        peerServer.stop();
    }

    @Test
    public void coordinatorIgnoresInboundFramesWhenStoreLoadFailed() throws Exception {
        // R-1：协调器自身 store.isLoadSucceeded() fail-closed 行为（不依赖 Activity 不创建协调器）。
        final byte[] kLaptopB = filledKey(0x7A);
        final int laptopPort = freePort();
        AssistantEmbeddedWsServer.Config laptopCfg = new AssistantEmbeddedWsServer.Config();
        laptopCfg.serverId = "laptop";
        laptopCfg.bindHost = "127.0.0.1";
        laptopCfg.port = laptopPort;
        laptopCfg.pairKeys.put("node_b", kLaptopB);
        laptopCfg.utcClockMs = () -> LAPTOP_UTC;
        final AssistantEmbeddedWsServer laptopServer = new AssistantEmbeddedWsServer(laptopCfg);
        laptopServer.setConnectionListener(new AssistantEmbeddedWsServer.ConnectionListener() {
            @Override
            public void onClientConnected(String clientNodeId) {
                laptopServer.sendEncryptedToNode(clientNodeId,
                        todoUpsertJson("todo-after-corrupt", "不得写入损坏库", 1, "laptop", 0));
                laptopServer.sendEncryptedToNode(clientNodeId, cardFrame(
                        "card_upsert", "weather:corrupt", "weather", "public_lockscreen",
                        "损坏库不得落卡", "1°C", 50, 1));
                laptopServer.sendEncryptedToNode(clientNodeId,
                        "{\"type\":\"heartbeat\",\"server_utc_ms\":" + (LAPTOP_UTC + 5_000L) + "}");
            }

            @Override
            public void onClientDisconnected(String clientNodeId) {}
        });
        laptopServer.start();

        final FakeClock clockB = new FakeClock(60_000L);
        final MonotonicClockAnchor anchorB = new MonotonicClockAnchor(clockB);
        final File corruptFile = new File(tmp.newFolder("b-corrupt-store"), "store.txt");
        Files.write(corruptFile.toPath(), "BAD_HEADER\n".getBytes(StandardCharsets.UTF_8));
        AssistantLocalStore corruptStore = new AssistantLocalStore(corruptFile);
        try {
            corruptStore.load();
            fail("损坏 store.load() 必须抛 IOException");
        } catch (IOException expected) {
            // 预期：load 失败，isLoadSucceeded=false。
        }
        assertFalse("load 失败后 isLoadSucceeded 必须为 false", corruptStore.isLoadSucceeded());
        final byte[] originalBytes = Files.readAllBytes(corruptFile.toPath());

        NodeSyncCoordinator.NodeConfig cfgB = baseConfig("node_b");
        cfgB.laptopPairKey32 = kLaptopB;
        cfgB.laptopPort = laptopPort;
        cfgB.utcClockMs = anchorB::currentDisplayUtcMs;
        NodeSyncCoordinator coordinatorB = new NodeSyncCoordinator(cfgB, corruptStore, anchorB, clockB);
        final AtomicInteger listenerCalls = new AtomicInteger();
        coordinatorB.setFeedCardListener(cards -> listenerCalls.incrementAndGet());
        coordinatorB.start();

        assertTrue("应连上笔记本并经后续心跳确认帧已处理",
                waitUntil(() -> anchorB.getSource() == MonotonicClockAnchor.Source.LAPTOP
                        && "laptop".equals(coordinatorB.getSyncState().link)
                        && anchorB.currentDisplayUtcMs() == LAPTOP_UTC + 5_000L, 5000));
        Thread.sleep(100L);
        assertArrayEquals("损坏 store 下入站帧不得改写原文件",
                originalBytes, Files.readAllBytes(corruptFile.toPath()));
        assertTrue("损坏 store 下卡片缓存必须保持为空", corruptStore.listFeedCards().isEmpty());
        assertTrue("损坏 store 下 todo 不得写入", corruptStore.listTodos(true).isEmpty());
        assertEquals("损坏 store 下不得通知 FeedCardListener", 0, listenerCalls.get());
        assertFalse("load 失败标记必须保持 false", corruptStore.isLoadSucceeded());

        coordinatorB.stop();
        laptopServer.stop();
    }

    @Test
    public void cardUpsertSkipsSaveAndNotifyWhenUnchangedOrCacheFull() throws Exception {
        // R-5：upsertFeedCards 返回是否变化；协调器未变化（相同帧/缓存满丢弃）不落盘不通知，
        // 字段变化时仍保存并通知。
        final byte[] kLaptopB = filledKey(0x8B);
        final int laptopPort = freePort();
        AssistantEmbeddedWsServer.Config laptopCfg = new AssistantEmbeddedWsServer.Config();
        laptopCfg.serverId = "laptop";
        laptopCfg.bindHost = "127.0.0.1";
        laptopCfg.port = laptopPort;
        laptopCfg.pairKeys.put("node_b", kLaptopB);
        laptopCfg.utcClockMs = () -> LAPTOP_UTC;
        final AssistantEmbeddedWsServer laptopServer = new AssistantEmbeddedWsServer(laptopCfg);
        laptopServer.setConnectionListener(new AssistantEmbeddedWsServer.ConnectionListener() {
            @Override
            public void onClientConnected(String clientNodeId) {}

            @Override
            public void onClientDisconnected(String clientNodeId) {}
        });
        laptopServer.start();

        final FakeClock clockB = new FakeClock(70_000L);
        final MonotonicClockAnchor anchorB = new MonotonicClockAnchor(clockB);
        final File storeFile = new File(tmp.newFolder("b-dup-card"), "store.txt");
        AssistantLocalStore storeB = new AssistantLocalStore(storeFile);
        storeB.load();
        NodeSyncCoordinator.NodeConfig cfgB = baseConfig("node_b");
        cfgB.laptopPairKey32 = kLaptopB;
        cfgB.laptopPort = laptopPort;
        cfgB.utcClockMs = anchorB::currentDisplayUtcMs;
        NodeSyncCoordinator coordinatorB = new NodeSyncCoordinator(cfgB, storeB, anchorB, clockB);
        final List<List<AssistantFeedCard>> notifications =
                Collections.synchronizedList(new ArrayList<>());
        coordinatorB.setFeedCardListener(notifications::add);
        coordinatorB.start();
        assertTrue("应连上笔记本", waitUntil(() -> "laptop".equals(coordinatorB.getSyncState().link), 5000));

        // 第一张卡片：新增 → 落盘并通知。
        String dupFrame = cardFrame("card_upsert", "weather:dup", "weather", "public_lockscreen",
                "重复天气", "12°C", 50, 1);
        assertTrue(laptopServer.sendEncryptedToNode("node_b", dupFrame));
        assertTrue("新增卡片应落盘并通知", waitUntil(() -> notifications.size() == 1
                && storeB.listFeedCards().size() == 1, 5000));
        // 在存储文件末尾追加哨兵：若后续误执行 save()，文件会被重写而丢失哨兵。
        final String marker = "R5-SENTINEL-NO-SAVE\n";
        Files.write(storeFile.toPath(), marker.getBytes(StandardCharsets.UTF_8),
                StandardOpenOption.APPEND);
        final long hbAfterDup = LAPTOP_UTC + 1_000L;
        assertTrue(laptopServer.sendEncryptedToNode("node_b", dupFrame));
        assertTrue(laptopServer.sendEncryptedToNode("node_b",
                "{\"type\":\"heartbeat\",\"server_utc_ms\":" + hbAfterDup + "}"));
        assertTrue("相同卡片重复帧必须被处理（以随后心跳同步）",
                waitUntil(() -> anchorB.currentDisplayUtcMs() == hbAfterDup, 5000));
        Thread.sleep(100L);
        assertTrue("相同卡片重复帧不得落盘（哨兵保留）",
                new String(Files.readAllBytes(storeFile.toPath()), StandardCharsets.UTF_8)
                        .contains(marker));
        assertEquals("相同卡片重复帧不得通知监听器", 1, notifications.size());

        // 字段变化（title 更新）→ 落盘并通知（重写文件，哨兵消失）。
        String changedFrame = cardFrame("card_upsert", "weather:dup", "weather", "public_lockscreen",
                "更新后的天气", "12°C", 50, 1);
        final long hbAfterChange = LAPTOP_UTC + 2_000L;
        assertTrue(laptopServer.sendEncryptedToNode("node_b", changedFrame));
        assertTrue(laptopServer.sendEncryptedToNode("node_b",
                "{\"type\":\"heartbeat\",\"server_utc_ms\":" + hbAfterChange + "}"));
        assertTrue("变化更新应落盘并通知", waitUntil(() -> {
            AssistantFeedCard updated = findCard(storeB.listFeedCards(), "weather:dup");
            return notifications.size() == 2 && updated != null
                    && "更新后的天气".equals(updated.title)
                    && anchorB.currentDisplayUtcMs() == hbAfterChange;
        }, 5000));
        assertFalse("变化更新必须重写存储文件（哨兵消失）",
                new String(Files.readAllBytes(storeFile.toPath()), StandardCharsets.UTF_8)
                        .contains(marker));

        // M-3：非文本字段变化（priority 50→60）同样必须落盘并通知，覆盖 feedCardEquals 数值字段。
        Files.write(storeFile.toPath(), marker.getBytes(StandardCharsets.UTF_8),
                StandardOpenOption.APPEND);
        String priorityFrame = cardFrame("card_upsert", "weather:dup", "weather",
                "public_lockscreen", "更新后的天气", "12°C", 60, 1);
        final long hbAfterPriority = LAPTOP_UTC + 2_500L;
        assertTrue(laptopServer.sendEncryptedToNode("node_b", priorityFrame));
        assertTrue(laptopServer.sendEncryptedToNode("node_b",
                "{\"type\":\"heartbeat\",\"server_utc_ms\":" + hbAfterPriority + "}"));
        assertTrue("非文本字段（priority）变化应落盘并通知", waitUntil(() -> {
            AssistantFeedCard updated = findCard(storeB.listFeedCards(), "weather:dup");
            return notifications.size() == 3 && updated != null && updated.priority == 60
                    && anchorB.currentDisplayUtcMs() == hbAfterPriority;
        }, 5000));
        assertFalse("priority 变化必须重写存储文件（哨兵消失）",
                new String(Files.readAllBytes(storeFile.toPath()), StandardCharsets.UTF_8)
                        .contains(marker));

        // 缓存已满 64 张：新 cardId 被丢弃 → 不落盘也不通知。
        List<AssistantFeedCard> full = new ArrayList<>();
        for (int i = 0; i < AssistantLocalStore.MAX_FEED_CARDS; i++) {
            AssistantFeedCard c = new AssistantFeedCard();
            c.cardId = "weather:full:" + i;
            c.cardType = "weather";
            c.source = "ext.laptop";
            c.visibility = "public_lockscreen";
            c.priority = 50;
            c.docRev = 1;
            c.issuedUtcMs = LAPTOP_UTC;
            c.ttlSec = 900;
            c.title = "满库" + i;
            c.summary = "s";
            c.payloadJson = "{}";
            full.add(c);
        }
        assertTrue("替换为 64 张满库应实际变化", storeB.replaceFeedCards(full));
        storeB.save();
        Files.write(storeFile.toPath(), marker.getBytes(StandardCharsets.UTF_8),
                StandardOpenOption.APPEND);
        final long hbAfterFull = LAPTOP_UTC + 3_000L;
        assertTrue(laptopServer.sendEncryptedToNode("node_b", cardFrame(
                "card_upsert", "weather:overflow", "weather", "public_lockscreen",
                "溢出卡片", "1°C", 50, 1)));
        assertTrue(laptopServer.sendEncryptedToNode("node_b",
                "{\"type\":\"heartbeat\",\"server_utc_ms\":" + hbAfterFull + "}"));
        assertTrue("满库溢出帧必须被处理（以随后心跳同步）",
                waitUntil(() -> anchorB.currentDisplayUtcMs() == hbAfterFull, 5000));
        Thread.sleep(100L);
        assertNull("缓存满时新 cardId 被丢弃", findCard(storeB.listFeedCards(), "weather:overflow"));
        assertEquals("缓存满丢弃不得通知监听器", 3, notifications.size());
        assertTrue("缓存满丢弃不得落盘（哨兵保留）",
                new String(Files.readAllBytes(storeFile.toPath()), StandardCharsets.UTF_8)
                        .contains(marker));
        assertEquals("满库应保持 64 张", AssistantLocalStore.MAX_FEED_CARDS,
                storeB.listFeedCards().size());

        coordinatorB.stop();
        laptopServer.stop();
    }

    @Test
    public void syncStateSummaryFormatsLinkAndPeerSafely() {
        // W4-4 真机发现：界面不得直接格式化 SyncState 对象（否则显示 Object.toString 哈希）。
        assertEquals("disconnected",
                new NodeSyncCoordinator.SyncState("disconnected", "", "uncalibrated", 0L, -1L, 0).summary());
        assertEquals("laptop",
                new NodeSyncCoordinator.SyncState("laptop", "", "laptop", 0L, 10L, 0).summary());
        assertEquals("peer:node_a",
                new NodeSyncCoordinator.SyncState("peer", "node_a", "peer_estimated", 0L, -1L, 0).summary());
        assertEquals("peer",
                new NodeSyncCoordinator.SyncState("peer", "", "peer_estimated", 0L, -1L, 0).summary());
        assertEquals("disconnected",
                new NodeSyncCoordinator.SyncState("", null, "uncalibrated", 0L, -1L, 0).summary());
    }

    private static AssistantFeedCard findCard(List<AssistantFeedCard> cards, String cardId) {
        if (cards == null) return null;
        for (AssistantFeedCard c : cards) {
            if (cardId.equals(c.cardId)) return c;
        }
        return null;
    }

    private static boolean containsCardId(List<FeedCardViewModel.ViewCard> cards, String cardId) {
        for (FeedCardViewModel.ViewCard c : cards) {
            if (cardId.equals(c.cardId)) return true;
        }
        return false;
    }
}
