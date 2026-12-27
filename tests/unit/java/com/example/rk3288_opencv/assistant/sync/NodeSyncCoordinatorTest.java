package com.example.rk3288_opencv.assistant.sync;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.AssistantTodoItem;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;

import org.junit.Rule;
import org.junit.Test;
import org.junit.rules.TemporaryFolder;

import java.io.File;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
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
}
