package com.example.rk3288_opencv.assistant.sync;

import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.AssistantTodoItem;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;

import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/**
 * 三节点同步协调器（A3-2）：优先维持与笔记本的加密 WS 长连；笔记本 15 秒单调心跳超时或离线时，
 * 自动故障转移至对端设备（P2P）仅同步待办与锚点中继；对端发来的 PIN/策略变更帧一律拒绝并记录安全告警；
 * 笔记本恢复后切回并关闭 P2P 链路、覆盖邻机锚点并双向补差。
 *
 * <p>状态机通过 {@link #tick()} 推进：生产默认后台线程周期调用；测试可关闭后台线程并手动
 * 推进 {@code tick()}，配合注入的 {@link ElapsedRealtimeClock} 做确定性验证。
 */
public final class NodeSyncCoordinator {

    public static final long HEARTBEAT_TIMEOUT_MS = 15_000L;

    public static final class NodeConfig {
        public String localNodeId = "";
        public byte[] laptopPairKey32;
        public byte[] peerPairKey32;
        public String laptopServerId = "laptop";
        public String laptopHost = "127.0.0.1";
        public int laptopPort = 0;
        public String peerNodeId = "";
        public String peerHost = "";
        public int peerPort = 0;
        public boolean peerListenEnabled = false;
        public String peerListenHost = "127.0.0.1";
        public int peerListenPort = 0;
        public int connectTimeoutMs = 500;
        public int handshakeTimeoutMs = 2000;
        public AssistantEmbeddedWsServer.MillisSupplier utcClockMs = () -> 0L;
        public boolean runBackgroundThread = true;
        public long tickIntervalMs = 100L;
    }

    public static final class SyncState {
        public final String link;             // laptop | peer | disconnected
        public final String peerNodeId;       // link == peer 时的对端节点 ID，否则为空
        public final String anchorSource;
        public final long displayUtcMs;
        public final long laptopHeartbeatAgeMs;  // 无笔记本连接时为 -1
        public final int securityAlertCount;

        SyncState(String link, String peerNodeId, String anchorSource, long displayUtcMs,
                  long laptopHeartbeatAgeMs, int securityAlertCount) {
            this.link = link;
            this.peerNodeId = peerNodeId;
            this.anchorSource = anchorSource;
            this.displayUtcMs = displayUtcMs;
            this.laptopHeartbeatAgeMs = laptopHeartbeatAgeMs;
            this.securityAlertCount = securityAlertCount;
        }
    }

    private interface JsonSink {
        void send(String json) throws IOException;
    }

    private final NodeConfig config;
    private final AssistantLocalStore store;
    private final MonotonicClockAnchor anchor;
    private final ElapsedRealtimeClock clock;
    private final Object lock = new Object();

    private boolean running;
    private AssistantWsClient laptopClient;
    private AssistantWsClient peerClient;
    private AssistantEmbeddedWsServer peerServer;
    private String peerServerClientNode;
    private boolean hasLaptopHeartbeat;
    private long lastLaptopHeartbeatElapsedMs;
    private long lastSyncElapsedMs;
    private final List<String> securityAlerts = new ArrayList<>();
    private String latestPinUpdateMessage;
    private String latestPolicyUpdateMessage;
    private Thread workerThread;

    public NodeSyncCoordinator(NodeConfig config, AssistantLocalStore store, MonotonicClockAnchor anchor,
                               ElapsedRealtimeClock clock) {
        if (config == null || store == null || anchor == null || clock == null) {
            throw new IllegalArgumentException("null dependency");
        }
        this.config = config;
        this.store = store;
        this.anchor = anchor;
        this.clock = clock;
    }

    public void start() throws IOException {
        synchronized (lock) {
            if (running) return;
            running = true;
            if (config.peerListenEnabled) {
                AssistantEmbeddedWsServer.Config sc = new AssistantEmbeddedWsServer.Config();
                sc.serverId = config.localNodeId;
                sc.bindHost = config.peerListenHost;
                sc.port = config.peerListenPort;
                if (config.peerPairKey32 != null && config.peerNodeId != null && !config.peerNodeId.isEmpty()) {
                    sc.pairKeys.put(config.peerNodeId, config.peerPairKey32);
                }
                AssistantEmbeddedWsServer.MillisSupplier utc = config.utcClockMs != null
                        ? config.utcClockMs : anchor::currentDisplayUtcMs;
                sc.utcClockMs = utc;
                AssistantEmbeddedWsServer server = new AssistantEmbeddedWsServer(sc);
                server.setMessageHandler((clientNodeId, json) -> handleInbound(false, clientNodeId, json));
                server.setConnectionListener(new AssistantEmbeddedWsServer.ConnectionListener() {
                    @Override
                    public void onClientConnected(String clientNodeId) {
                        onPeerServerConnected(clientNodeId);
                    }

                    @Override
                    public void onClientDisconnected(String clientNodeId) {
                        onPeerServerDisconnected(clientNodeId);
                    }
                });
                peerServer = server;
                try {
                    server.start();
                } catch (IOException e) {
                    peerServer = null;
                    running = false;
                    throw e;
                }
            }
        }
        tick();
        if (config.runBackgroundThread) {
            Thread t = new Thread(this::workerLoop, "AssistantSyncCoordinator-" + config.localNodeId);
            t.setDaemon(true);
            workerThread = t;
            t.start();
        }
    }

    public void stop() {
        AssistantWsClient lc;
        AssistantWsClient pc;
        AssistantEmbeddedWsServer ps;
        Thread w;
        synchronized (lock) {
            running = false;
            lc = laptopClient;
            laptopClient = null;
            hasLaptopHeartbeat = false;
            pc = peerClient;
            peerClient = null;
            ps = peerServer;
            peerServer = null;
            peerServerClientNode = null;
            w = workerThread;
            workerThread = null;
        }
        if (lc != null) lc.close();
        if (pc != null) pc.close();
        if (ps != null) ps.stop();
        if (w != null) w.interrupt();
    }

    public int getPeerListenPort() {
        synchronized (lock) {
            return peerServer == null ? 0 : peerServer.getBoundPort();
        }
    }

    /** 推进一次状态机（连接/超时检测/故障转移）；后台线程周期调用，测试可手动调用。 */
    public void tick() {
        synchronized (lock) {
            if (!running) return;
            boolean timedOut = false;
            if (laptopClient != null && laptopClient.isConnected() && hasLaptopHeartbeat
                    && clock.elapsedRealtimeMs() - lastLaptopHeartbeatElapsedMs >= HEARTBEAT_TIMEOUT_MS) {
                closeLaptopLocked();
                timedOut = true;
            }
            if (!timedOut && (laptopClient == null || !laptopClient.isConnected())) {
                if (laptopClient != null) closeLaptopLocked();
                attemptLaptopLocked();
            }
            if (laptopClient == null || !laptopClient.isConnected()) {
                if (peerClient != null && !peerClient.isConnected()) closePeerClientLocked();
                if (peerClient == null) attemptPeerLocked();
            }
        }
    }

    /** 本地待办变更发布到当前活动链路（无连接时不丢：重连时按本地快照补差）。 */
    public void publishLocalTodoChange(AssistantTodoItem todo) {
        if (todo == null) return;
        synchronized (lock) {
            if (!running) return;
            final String msg = buildTodoUpsertJson(todo, Math.max(0L, todo.docRev - 1L));
            try {
                if (laptopClient != null && laptopClient.isConnected()) {
                    laptopClient.sendJson(msg);
                    lastSyncElapsedMs = clock.elapsedRealtimeMs();
                } else if (peerClient != null && peerClient.isConnected()) {
                    peerClient.sendJson(msg);
                    lastSyncElapsedMs = clock.elapsedRealtimeMs();
                } else if (peerServer != null && peerServerClientNode != null) {
                    if (peerServer.sendEncryptedToNode(peerServerClientNode, msg)) {
                        lastSyncElapsedMs = clock.elapsedRealtimeMs();
                    }
                }
            } catch (IOException ignored) {
                // 发送失败由读线程/下一次 tick 收敛链路状态
            }
        }
    }

    public SyncState getSyncState() {
        synchronized (lock) {
            boolean laptopOn = laptopClient != null && laptopClient.isConnected();
            boolean peerOut = peerClient != null && peerClient.isConnected();
            boolean peerIn = peerServerClientNode != null;
            String link = laptopOn ? "laptop" : ((peerOut || peerIn) ? "peer" : "disconnected");
            String peerId = "";
            if ("peer".equals(link)) {
                peerId = peerOut ? config.peerNodeId : (peerServerClientNode == null ? "" : peerServerClientNode);
            }
            long age = (laptopOn && hasLaptopHeartbeat)
                    ? clock.elapsedRealtimeMs() - lastLaptopHeartbeatElapsedMs : -1L;
            return new SyncState(link, peerId, anchor.getSource().name(), anchor.currentDisplayUtcMs(),
                    age, securityAlerts.size());
        }
    }

    public List<String> getSecurityAlerts() {
        synchronized (lock) {
            return new ArrayList<>(securityAlerts);
        }
    }

    public String getLatestPinUpdateMessage() {
        synchronized (lock) {
            return latestPinUpdateMessage;
        }
    }

    public String getLatestPolicyUpdateMessage() {
        synchronized (lock) {
            return latestPolicyUpdateMessage;
        }
    }

    public long getLastSyncElapsedMs() {
        synchronized (lock) {
            return lastSyncElapsedMs;
        }
    }

    private void workerLoop() {
        while (true) {
            synchronized (lock) {
                if (!running) return;
            }
            try {
                tick();
            } catch (RuntimeException ignored) {
                // 继续下一轮
            }
            try {
                Thread.sleep(Math.max(10L, config.tickIntervalMs));
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
                return;
            }
        }
    }

    private void closeLaptopLocked() {
        AssistantWsClient c = laptopClient;
        laptopClient = null;
        hasLaptopHeartbeat = false;
        if (c != null) c.close();
    }

    private void closePeerClientLocked() {
        AssistantWsClient c = peerClient;
        peerClient = null;
        if (c != null) c.close();
    }

    private void attemptLaptopLocked() {
        if (config.laptopPort <= 0 || config.laptopPairKey32 == null || config.laptopPairKey32.length != 32) {
            return;
        }
        AssistantWsClient.Config cc = new AssistantWsClient.Config();
        cc.host = config.laptopHost;
        cc.port = config.laptopPort;
        cc.clientId = config.localNodeId;
        cc.expectedServerId = config.laptopServerId;
        cc.pairKey32 = config.laptopPairKey32;
        cc.connectTimeoutMs = config.connectTimeoutMs;
        cc.handshakeTimeoutMs = config.handshakeTimeoutMs;
        final AssistantWsClient client = new AssistantWsClient(cc);
        if (!client.connectAndHandshake()) {
            return;
        }
        laptopClient = client;
        hasLaptopHeartbeat = true;
        lastLaptopHeartbeatElapsedMs = clock.elapsedRealtimeMs();
        if (client.getServerUtcMs() > 0L) {
            anchor.updateFromLaptop(client.getServerUtcMs());
        }
        // 笔记本恢复：关闭 P2P 链路（出站与嵌入式入站）。
        closePeerClientLocked();
        if (peerServer != null && peerServerClientNode != null) {
            String peerNode = peerServerClientNode;
            peerServerClientNode = null;
            peerServer.disconnectClient(peerNode);
        }
        client.startReader(new AssistantWsClient.Listener() {
            @Override
            public void onMessage(String json) {
                handleInbound(true, config.laptopServerId, json);
            }

            @Override
            public void onHeartbeat() {
                onLaptopHeartbeat(client);
            }

            @Override
            public void onDisconnected(String reason) {
                onLaptopDisconnected(client);
            }
        });
        sendLocalSnapshotLocked(json -> {
            try {
                client.sendJson(json);
            } catch (IOException e) {
                throw new IOException(e);
            }
        });
    }

    private void attemptPeerLocked() {
        if (config.peerNodeId == null || config.peerNodeId.isEmpty()
                || config.peerHost == null || config.peerHost.isEmpty()
                || config.peerPort <= 0 || config.peerPairKey32 == null || config.peerPairKey32.length != 32) {
            return;
        }
        AssistantWsClient.Config cc = new AssistantWsClient.Config();
        cc.host = config.peerHost;
        cc.port = config.peerPort;
        cc.clientId = config.localNodeId;
        cc.expectedServerId = config.peerNodeId;
        cc.pairKey32 = config.peerPairKey32;
        cc.connectTimeoutMs = config.connectTimeoutMs;
        cc.handshakeTimeoutMs = config.handshakeTimeoutMs;
        final AssistantWsClient client = new AssistantWsClient(cc);
        if (!client.connectAndHandshake()) {
            return;
        }
        peerClient = client;
        client.startReader(new AssistantWsClient.Listener() {
            @Override
            public void onMessage(String json) {
                handleInbound(false, config.peerNodeId, json);
            }

            @Override
            public void onHeartbeat() {
                // P2P 链路不参与笔记本心跳
            }

            @Override
            public void onDisconnected(String reason) {
                onPeerClientDisconnected(client);
            }
        });
        sendAnchorRelayLocked(client::sendJson);
        sendLocalSnapshotLocked(client::sendJson);
    }

    private void onLaptopHeartbeat(AssistantWsClient client) {
        synchronized (lock) {
            if (laptopClient == client) {
                hasLaptopHeartbeat = true;
                lastLaptopHeartbeatElapsedMs = clock.elapsedRealtimeMs();
            }
        }
    }

    private void onLaptopDisconnected(AssistantWsClient client) {
        synchronized (lock) {
            if (laptopClient == client) {
                laptopClient = null;
                hasLaptopHeartbeat = false;
            }
        }
    }

    private void onPeerClientDisconnected(AssistantWsClient client) {
        synchronized (lock) {
            if (peerClient == client) {
                peerClient = null;
            }
        }
    }

    private void onPeerServerConnected(String clientNodeId) {
        synchronized (lock) {
            if (!running) return;
            peerServerClientNode = clientNodeId;
            AssistantEmbeddedWsServer server = peerServer;
            if (server == null) return;
            JsonSink sink = json -> {
                if (!server.sendEncryptedToNode(clientNodeId, json)) {
                    throw new IOException("send_failed");
                }
            };
            sendAnchorRelayLocked(sink);
            sendLocalSnapshotLocked(sink);
        }
    }

    private void onPeerServerDisconnected(String clientNodeId) {
        synchronized (lock) {
            if (clientNodeId != null && clientNodeId.equals(peerServerClientNode)) {
                peerServerClientNode = null;
            }
        }
    }

    private void sendAnchorRelayLocked(JsonSink sink) {
        final long now = anchor.currentDisplayUtcMs();
        if (now <= 0L) return;
        final String json = "{\"type\":\"anchor_relay\",\"anchor_utc_ms\":" + now + ",\"source\":\"local\"}";
        try {
            sink.send(json);
        } catch (IOException ignored) {
            // 对端断开由回调收敛
        }
    }

    private void sendLocalSnapshotLocked(JsonSink sink) {
        for (AssistantTodoItem todo : store.listTodos(true)) {
            final String json = buildTodoUpsertJson(todo, Math.max(0L, todo.docRev - 1L));
            try {
                sink.send(json);
            } catch (IOException e) {
                return;
            }
        }
    }

    private void handleInbound(boolean fromLaptop, String senderNodeId, String json) {
        synchronized (lock) {
            if (!running) return;
            if (fromLaptop) {
                hasLaptopHeartbeat = true;
                lastLaptopHeartbeatElapsedMs = clock.elapsedRealtimeMs();
            }
            final String type = AssistantWsProtocol.extractJsonString(json, "type");
            if (type == null) return;
            if ("heartbeat".equals(type)) {
                Long utc = AssistantWsProtocol.extractJsonLong(json, "server_utc_ms");
                if (fromLaptop && utc != null && utc > 0L) {
                    anchor.updateFromLaptop(utc);
                }
                return;
            }
            if ("anchor_relay".equals(type)) {
                Long utc = AssistantWsProtocol.extractJsonLong(json, "anchor_utc_ms");
                if (utc != null && utc > 0L) {
                    if (fromLaptop) {
                        anchor.updateFromLaptop(utc);
                    } else {
                        anchor.updateFromPeer(utc);
                    }
                }
                return;
            }
            if ("todo_upsert".equals(type) || "todo_sync".equals(type)) {
                AssistantTodoItem remote = parseTodoFromJson(json);
                if (remote == null) return;
                Long baseRev = AssistantWsProtocol.extractJsonLong(json, "base_rev");
                long base = baseRev != null ? baseRev : Math.max(0L, remote.docRev - 1L);
                try {
                    store.mergeRemote(remote, base, config.localNodeId);
                    store.save();
                    lastSyncElapsedMs = clock.elapsedRealtimeMs();
                } catch (RuntimeException | IOException ignored) {
                    // 非法帧/落盘失败不破坏链路
                }
                return;
            }
            if ("pin_update".equals(type) || "policy_update".equals(type)
                    || "pin_set".equals(type) || "policy_set".equals(type)) {
                if (fromLaptop) {
                    if (type.startsWith("pin")) {
                        latestPinUpdateMessage = json;
                    } else {
                        latestPolicyUpdateMessage = json;
                    }
                } else {
                    securityAlerts.add("rejected_" + type + "_from_" + senderNodeId);
                }
                return;
            }
            // 其他未知类型忽略（向前兼容）
        }
    }

    private static AssistantTodoItem parseTodoFromJson(String json) {
        String todoId = AssistantWsProtocol.extractJsonString(json, "todo_id");
        if (todoId == null || todoId.isEmpty()) return null;
        Long rev = AssistantWsProtocol.extractJsonLong(json, "doc_rev");
        if (rev == null || rev <= 0L) return null;
        AssistantTodoItem t = new AssistantTodoItem();
        t.todoId = todoId;
        t.title = nz(AssistantWsProtocol.extractJsonString(json, "title"));
        t.note = nz(AssistantWsProtocol.extractJsonString(json, "note"));
        t.completed = AssistantWsProtocol.extractJsonBoolean(json, "completed");
        t.deleted = AssistantWsProtocol.extractJsonBoolean(json, "deleted");
        t.docRev = rev;
        t.lastWriter = nz(AssistantWsProtocol.extractJsonString(json, "last_writer"));
        t.isConflictCopy = AssistantWsProtocol.extractJsonBoolean(json, "is_conflict_copy");
        return t;
    }

    private static String nz(String value) {
        return value == null ? "" : value;
    }

    private static String buildTodoUpsertJson(AssistantTodoItem todo, long baseRev) {
        return "{\"type\":\"todo_upsert\",\"base_rev\":" + baseRev + ",\"todo\":{"
                + "\"todo_id\":\"" + AssistantWsProtocol.escapeJson(todo.todoId) + "\","
                + "\"title\":\"" + AssistantWsProtocol.escapeJson(todo.title) + "\","
                + "\"note\":\"" + AssistantWsProtocol.escapeJson(todo.note) + "\","
                + "\"completed\":" + todo.completed + ","
                + "\"deleted\":" + todo.deleted + ","
                + "\"doc_rev\":" + todo.docRev + ","
                + "\"last_writer\":\"" + AssistantWsProtocol.escapeJson(todo.lastWriter) + "\","
                + "\"is_conflict_copy\":" + todo.isConflictCopy + "}}";
    }
}
