package com.example.rk3288_opencv.assistant.sync;

import com.example.rk3288_opencv.assistant.AssistantLocalStore;
import com.example.rk3288_opencv.assistant.AssistantTodoItem;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;
import com.example.rk3288_opencv.assistant.MonotonicClockAnchor;
import com.example.rk3288_opencv.assistant.feed.AssistantFeedCard;
import com.example.rk3288_opencv.assistant.feed.FeedCardViewModel;

import java.io.IOException;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/**
 * 三节点同步协调器（A3-2）：优先维持与笔记本的加密 WS 长连；笔记本 15 秒单调心跳超时或离线时，
 * 自动故障转移至对端设备（P2P）仅同步待办与锚点中继；对端发来的 PIN/策略变更帧一律拒绝并记录安全告警；
 * 笔记本恢复后切回并关闭 P2P 链路、覆盖邻机锚点并双向补差。
 *
 * <p>状态机通过 {@link #tick()} 推进：生产默认后台线程周期调用；测试可关闭后台线程并手动
 * 推进 {@code tick()}，配合注入的 {@link ElapsedRealtimeClock} 做确定性验证。
 *
 * <p>并发约定：建连握手与网络写 socket 都在全局锁 {@code lock} 之外执行（仅锁内做状态判定与
 * 快照），避免主线程的 {@link #publishLocalTodoChange(AssistantTodoItem)} 被阻塞握手拖住；
 * 出站消息经专用发送线程按 FIFO 送达当前活动链路，失败由断链回调/重连快照收敛；
 * 笔记本与对端各自独立维护单调时钟指数退避重连窗口。
 */
public final class NodeSyncCoordinator {

    public static final long HEARTBEAT_TIMEOUT_MS = 15_000L;
    public static final long INITIAL_RECONNECT_BACKOFF_MS = 1000L;
    public static final long MAX_RECONNECT_BACKOFF_MS = 30_000L;
    /** 安全告警留存量上限（M-5）：超限丢弃最旧，避免长连下无界增长。 */
    public static final int MAX_SECURITY_ALERTS = 64;

    /** 入站信息流卡片更新监听（W4-3）：在协调器锁外回调，收到的是完整卡片列表副本。 */
    public interface FeedCardListener {
        void onFeedCardsUpdated(List<AssistantFeedCard> cards);
    }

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
        /** 默认 null：回退到 {@link MonotonicClockAnchor#currentDisplayUtcMs()}，而非返回 0。 */
        public AssistantEmbeddedWsServer.MillisSupplier utcClockMs = null;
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

        /** 面向界面的可读状态标签：laptop / peer:<nodeId> / disconnected。 */
        public String summary() {
            if ("peer".equals(link) && peerNodeId != null && !peerNodeId.isEmpty()) {
                return "peer:" + peerNodeId;
            }
            return (link == null || link.isEmpty()) ? "disconnected" : link;
        }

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

    private final NodeConfig config;
    private final AssistantLocalStore store;
    private final MonotonicClockAnchor anchor;
    private final ElapsedRealtimeClock clock;
    private final Object lock = new Object();
    private final Object outboundLock = new Object();
    private final ArrayDeque<String> outboundQueue = new ArrayDeque<>();

    private volatile boolean running;
    /** 每次 start/stop 递增：用于丢弃 stop() 后才返回的在途建连结果与旧后台线程。 */
    private volatile long runGeneration;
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
    private FeedCardListener feedCardListener;
    private Thread workerThread;
    private Thread senderThread;

    private boolean laptopConnecting;
    private long laptopBackoffMs = INITIAL_RECONNECT_BACKOFF_MS;
    private long laptopNextAttemptElapsedMs = 0L;
    private boolean peerConnecting;
    private long peerBackoffMs = INITIAL_RECONNECT_BACKOFF_MS;
    private long peerNextAttemptElapsedMs = 0L;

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
        final long gen;
        synchronized (lock) {
            if (running) return;
            running = true;
            runGeneration++;
            gen = runGeneration;
            laptopConnecting = false;
            laptopBackoffMs = INITIAL_RECONNECT_BACKOFF_MS;
            laptopNextAttemptElapsedMs = 0L;
            peerConnecting = false;
            peerBackoffMs = INITIAL_RECONNECT_BACKOFF_MS;
            peerNextAttemptElapsedMs = 0L;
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
            // 发送线程独立于 runBackgroundThread：测试关闭后台 tick 线程时仍需异步送达待办。
            Thread sender = new Thread(() -> senderLoop(gen), "AssistantSyncSender-" + config.localNodeId);
            sender.setDaemon(true);
            senderThread = sender;
            sender.start();
        }
        tick();
        if (config.runBackgroundThread) {
            Thread t = new Thread(() -> workerLoop(gen), "AssistantSyncCoordinator-" + config.localNodeId);
            t.setDaemon(true);
            synchronized (lock) {
                if (running && runGeneration == gen) {
                    workerThread = t;
                    t.start();
                }
            }
        }
    }

    public void stop() {
        AssistantWsClient lc;
        AssistantWsClient pc;
        AssistantEmbeddedWsServer ps;
        Thread w;
        Thread s;
        synchronized (lock) {
            running = false;
            runGeneration++;
            laptopConnecting = false;
            peerConnecting = false;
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
            s = senderThread;
            senderThread = null;
        }
        synchronized (outboundLock) {
            outboundQueue.clear();
            outboundLock.notifyAll();
        }
        if (s != null) s.interrupt();
        if (lc != null) lc.close();
        if (pc != null) pc.close();
        if (ps != null) ps.stop();
        if (s != null) {
            try {
                s.join(200L);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        if (w != null) w.interrupt();
    }

    public int getPeerListenPort() {
        synchronized (lock) {
            return peerServer == null ? 0 : peerServer.getBoundPort();
        }
    }

    /** 推进一次状态机（连接/超时检测/故障转移）；后台线程周期调用，测试可手动调用。 */
    public void tick() {
        AssistantWsClient.Config laptopCfg = null;
        long laptopGen = 0L;
        synchronized (lock) {
            if (!running) return;
            final long now = clock.elapsedRealtimeMs();
            if (laptopClient != null && laptopClient.isConnected() && hasLaptopHeartbeat
                    && now - lastLaptopHeartbeatElapsedMs >= HEARTBEAT_TIMEOUT_MS) {
                closeLaptopLocked();
            } else if ((laptopClient == null || !laptopClient.isConnected())
                    && !laptopConnecting && now >= laptopNextAttemptElapsedMs) {
                if (laptopClient != null) closeLaptopLocked();
                laptopCfg = buildLaptopClientConfigLocked();
                if (laptopCfg != null) {
                    laptopConnecting = true;
                    laptopGen = runGeneration;
                }
            }
        }
        if (laptopCfg != null) {
            connectLaptop(laptopCfg, laptopGen);
        }

        AssistantWsClient.Config peerCfg = null;
        long peerGen = 0L;
        synchronized (lock) {
            if (!running) return;
            if (laptopClient == null || !laptopClient.isConnected()) {
                if (peerClient != null && !peerClient.isConnected()) closePeerClientLocked();
                final long now = clock.elapsedRealtimeMs();
                if (peerClient == null && !peerConnecting && now >= peerNextAttemptElapsedMs) {
                    peerCfg = buildPeerClientConfigLocked();
                    if (peerCfg != null) {
                        peerConnecting = true;
                        peerGen = runGeneration;
                    }
                }
            }
        }
        if (peerCfg != null) {
            connectPeer(peerCfg, peerGen);
        }
    }

    /** 本地待办变更发布到当前活动链路（无连接时不丢：重连时按本地快照补差）。 */
    public void publishLocalTodoChange(AssistantTodoItem todo) {
        if (todo == null) return;
        synchronized (lock) {
            if (!running) return;
        }
        final String msg = buildTodoUpsertJson(todo, Math.max(0L, todo.docRev - 1L));
        enqueueOutbound(msg);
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

    /** 注册/注销入站卡片更新监听；stop() 保留注册以便重启后继续生效，Activity 销毁时置 null。 */
    public void setFeedCardListener(FeedCardListener listener) {
        synchronized (lock) {
            this.feedCardListener = listener;
        }
    }

    /** 已持久化（或入站更新后）的信息流卡片副本（W4-3）。 */
    public List<AssistantFeedCard> getFeedCards() {
        return store.listFeedCards();
    }

    private void workerLoop(long gen) {
        while (true) {
            synchronized (lock) {
                if (!running || runGeneration != gen) return;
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

    private void senderLoop(long gen) {
        while (true) {
            final String msg;
            synchronized (outboundLock) {
                while (outboundQueue.isEmpty()) {
                    if (!running || runGeneration != gen) return;
                    try {
                        outboundLock.wait(100L);
                    } catch (InterruptedException e) {
                        Thread.currentThread().interrupt();
                        return;
                    }
                }
                if (!running || runGeneration != gen) return;
                msg = outboundQueue.pollFirst();
            }
            if (msg == null) continue;
            deliverOutbound(msg, gen);
        }
    }

    private void enqueueOutbound(String json) {
        synchronized (outboundLock) {
            if (!running) return;
            outboundQueue.addLast(json);
            outboundLock.notifyAll();
        }
    }

    private void deliverOutbound(String msg, long gen) {
        AssistantWsClient lc;
        AssistantWsClient pc;
        AssistantEmbeddedWsServer ps;
        String psNode;
        synchronized (lock) {
            if (!running || runGeneration != gen) return;
            lc = laptopClient;
            pc = peerClient;
            ps = peerServer;
            psNode = peerServerClientNode;
        }
        try {
            if (lc != null && lc.isConnected()) {
                lc.sendJson(msg);
                markSynced();
            } else if (pc != null && pc.isConnected()) {
                pc.sendJson(msg);
                markSynced();
            } else if (ps != null && psNode != null) {
                if (ps.sendEncryptedToNode(psNode, msg)) {
                    markSynced();
                }
            }
        } catch (IOException | RuntimeException ignored) {
            // 发送失败忽略：断链回调与重连快照负责补差收敛。
        }
    }

    private void markSynced() {
        synchronized (lock) {
            lastSyncElapsedMs = clock.elapsedRealtimeMs();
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

    private AssistantWsClient.Config buildLaptopClientConfigLocked() {
        if (config.laptopPort <= 0 || config.laptopPairKey32 == null || config.laptopPairKey32.length != 32) {
            return null;
        }
        AssistantWsClient.Config cc = new AssistantWsClient.Config();
        cc.host = config.laptopHost;
        cc.port = config.laptopPort;
        cc.clientId = config.localNodeId;
        cc.expectedServerId = config.laptopServerId;
        cc.pairKey32 = config.laptopPairKey32;
        cc.connectTimeoutMs = config.connectTimeoutMs;
        cc.handshakeTimeoutMs = config.handshakeTimeoutMs;
        return cc;
    }

    private AssistantWsClient.Config buildPeerClientConfigLocked() {
        if (config.peerNodeId == null || config.peerNodeId.isEmpty()
                || config.peerHost == null || config.peerHost.isEmpty()
                || config.peerPort <= 0 || config.peerPairKey32 == null || config.peerPairKey32.length != 32) {
            return null;
        }
        AssistantWsClient.Config cc = new AssistantWsClient.Config();
        cc.host = config.peerHost;
        cc.port = config.peerPort;
        cc.clientId = config.localNodeId;
        cc.expectedServerId = config.peerNodeId;
        cc.pairKey32 = config.peerPairKey32;
        cc.connectTimeoutMs = config.connectTimeoutMs;
        cc.handshakeTimeoutMs = config.handshakeTimeoutMs;
        return cc;
    }

    private void connectLaptop(AssistantWsClient.Config cc, long gen) {
        AssistantWsClient client = new AssistantWsClient(cc);
        boolean ok;
        try {
            ok = client.connectAndHandshake();
        } catch (RuntimeException e) {
            ok = false;
        }
        if (!ok) {
            client.close();
            synchronized (lock) {
                if (runGeneration == gen) {
                    laptopConnecting = false;
                    if (running) {
                        scheduleBackoffLocked(true);
                    }
                }
            }
            return;
        }
        final boolean discard;
        String peerToDisconnect = null;
        AssistantEmbeddedWsServer ps = null;
        synchronized (lock) {
            if (runGeneration != gen || !running) {
                discard = true;
            } else {
                discard = false;
                laptopConnecting = false;
                laptopClient = client;
                hasLaptopHeartbeat = true;
                lastLaptopHeartbeatElapsedMs = clock.elapsedRealtimeMs();
                if (client.getServerUtcMs() > 0L) {
                    anchor.updateFromLaptop(client.getServerUtcMs());
                }
                laptopBackoffMs = INITIAL_RECONNECT_BACKOFF_MS;
                laptopNextAttemptElapsedMs = 0L;
                // 笔记本恢复：关闭 P2P 链路（出站与嵌入式入站）。
                closePeerClientLocked();
                if (peerServer != null && peerServerClientNode != null) {
                    peerToDisconnect = peerServerClientNode;
                    peerServerClientNode = null;
                    ps = peerServer;
                }
            }
        }
        if (discard) {
            // stop() 期间返回的建连结果必须丢弃并关闭，避免泄漏 socket/线程。
            client.close();
            return;
        }
        if (ps != null && peerToDisconnect != null) {
            ps.disconnectClient(peerToDisconnect);
        }
        final AssistantWsClient installed = client;
        client.startReader(new AssistantWsClient.Listener() {
            @Override
            public void onMessage(String json) {
                handleInbound(true, config.laptopServerId, json);
            }

            @Override
            public void onHeartbeat() {
                onLaptopHeartbeat(installed);
            }

            @Override
            public void onDisconnected(String reason) {
                onLaptopDisconnected(installed);
            }
        });
        enqueueLocalSnapshot();
    }

    private void connectPeer(AssistantWsClient.Config cc, long gen) {
        AssistantWsClient client = new AssistantWsClient(cc);
        boolean ok;
        try {
            ok = client.connectAndHandshake();
        } catch (RuntimeException e) {
            ok = false;
        }
        if (!ok) {
            client.close();
            synchronized (lock) {
                if (runGeneration == gen) {
                    peerConnecting = false;
                    if (running) {
                        scheduleBackoffLocked(false);
                    }
                }
            }
            return;
        }
        final boolean discard;
        synchronized (lock) {
            if (runGeneration != gen || !running) {
                discard = true;
            } else {
                discard = false;
                peerConnecting = false;
                peerClient = client;
                peerBackoffMs = INITIAL_RECONNECT_BACKOFF_MS;
                peerNextAttemptElapsedMs = 0L;
            }
        }
        if (discard) {
            client.close();
            return;
        }
        final AssistantWsClient installed = client;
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
                onPeerClientDisconnected(installed);
            }
        });
        enqueueAnchorRelay();
        enqueueLocalSnapshot();
    }

    private void scheduleBackoffLocked(boolean laptop) {
        final long now = clock.elapsedRealtimeMs();
        if (laptop) {
            laptopNextAttemptElapsedMs = now + laptopBackoffMs;
            laptopBackoffMs = Math.min(MAX_RECONNECT_BACKOFF_MS, laptopBackoffMs * 2L);
        } else {
            peerNextAttemptElapsedMs = now + peerBackoffMs;
            peerBackoffMs = Math.min(MAX_RECONNECT_BACKOFF_MS, peerBackoffMs * 2L);
        }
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
            if (peerServer == null) return;
        }
        // 锁外经出站队列发送锚点中继与本地快照，不得持全局锁写 socket。
        enqueueAnchorRelay();
        enqueueLocalSnapshot();
    }

    private void onPeerServerDisconnected(String clientNodeId) {
        synchronized (lock) {
            if (clientNodeId != null && clientNodeId.equals(peerServerClientNode)) {
                peerServerClientNode = null;
            }
        }
    }

    private void enqueueAnchorRelay() {
        final long now = anchor.currentDisplayUtcMs();
        if (now <= 0L) return;
        enqueueOutbound("{\"type\":\"anchor_relay\",\"anchor_utc_ms\":" + now + ",\"source\":\"local\"}");
    }

    private void enqueueLocalSnapshot() {
        for (AssistantTodoItem todo : store.listTodos(true)) {
            enqueueOutbound(buildTodoUpsertJson(todo, Math.max(0L, todo.docRev - 1L)));
        }
    }

    private void handleInbound(boolean fromLaptop, String senderNodeId, String json) {
        final String type = AssistantWsProtocol.extractJsonString(json, "type");
        if (isCardFrameType(type)) {
            handleInboundCardFrame(fromLaptop, senderNodeId, json);
            return;
        }
        synchronized (lock) {
            if (!running) return;
            if (fromLaptop) {
                hasLaptopHeartbeat = true;
                lastLaptopHeartbeatElapsedMs = clock.elapsedRealtimeMs();
            }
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
                if (!store.isLoadSucceeded()) return;  // fail-closed：未成功加载不得覆盖原文件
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
                    addSecurityAlertLocked("rejected_" + type + "_from_" + senderNodeId);
                }
                return;
            }
            // 其他未知类型忽略（向前兼容）
        }
    }

    /** 安全告警有界追加（持 lock 调用）：超限丢弃最旧。 */
    private void addSecurityAlertLocked(String alert) {
        securityAlerts.add(alert);
        while (securityAlerts.size() > MAX_SECURITY_ALERTS) {
            securityAlerts.remove(0);
        }
    }

    private static boolean isCardFrameType(String type) {
        return "card_upsert".equals(type) || "card_sync".equals(type) || "feed_card".equals(type);
    }

    /**
     * 入站卡片帧（W4-3）：仅笔记本可下发公开 weather/holiday；邻机帧拒绝并记安全告警。
     * 解析与落盘在全局锁外执行（M-7），避免慢磁盘 IO 阻塞 UI 线程 getSyncState()/tick；
     * 锁内仅做状态判定、心跳更新与监听器快照。
     */
    private void handleInboundCardFrame(boolean fromLaptop, String senderNodeId, String json) {
        synchronized (lock) {
            if (!running) return;
            if (fromLaptop) {
                hasLaptopHeartbeat = true;
                lastLaptopHeartbeatElapsedMs = clock.elapsedRealtimeMs();
            }
            if (!fromLaptop) {
                addSecurityAlertLocked("rejected_card_from_" + senderNodeId);
                return;
            }
            if (!store.isLoadSucceeded()) {
                // I-2 fail-closed：load 失败/从未加载时，入站帧不得触发 store.save() 覆盖原文件。
                return;
            }
        }
        AssistantFeedCard card = parseFeedCardFromJson(json);
        if (card == null) return;
        final boolean changed;
        try {
            changed = store.upsertFeedCards(Collections.singletonList(card));
        } catch (RuntimeException ignored) {
            return;
        }
        if (!changed) {
            // R-5：相同卡片重复帧或缓存已满丢弃新 cardId 时无实际变化，跳过落盘与监听器通知。
            return;
        }
        try {
            store.save();
        } catch (IOException | RuntimeException ignored) {
            // 落盘失败不破坏链路（内存已更新，监听器仍收到本次更新）。
        }
        final FeedCardListener listener;
        final List<AssistantFeedCard> cards;
        synchronized (lock) {
            if (!running) return;
            lastSyncElapsedMs = clock.elapsedRealtimeMs();
            if (feedCardListener == null) return;
            listener = feedCardListener;
            cards = store.listFeedCards();
        }
        try {
            listener.onFeedCardsUpdated(cards);
        } catch (RuntimeException ignored) {
            // 监听器异常（含 UI 刷新失败）不得影响协调器读线程。
        }
    }

    /**
     * 解析入站卡片帧（W4-3）：仅接受 weather/holiday 且 public_lockscreen 的公开卡片；
     * 其它类型/可见性/超长帧一律返回 null 忽略（私有卡片不得进入锁屏数据流）。
     */
    private static AssistantFeedCard parseFeedCardFromJson(String json) {
        String cardId = AssistantWsProtocol.extractJsonString(json, "card_id");
        if (cardId == null || cardId.isEmpty()
                || cardId.length() > AssistantLocalStore.MAX_CARD_ID_LENGTH) {
            return null;
        }
        String cardType = AssistantWsProtocol.extractJsonString(json, "card_type");
        if (!FeedCardViewModel.CARD_TYPE_WEATHER.equals(cardType)
                && !FeedCardViewModel.CARD_TYPE_HOLIDAY.equals(cardType)) {
            return null;
        }
        String visibility = AssistantWsProtocol.extractJsonString(json, "visibility");
        if (!FeedCardViewModel.VISIBILITY_PUBLIC.equals(visibility)) {
            return null;
        }
        String source = nz(AssistantWsProtocol.extractJsonString(json, "source"));
        String title = nz(AssistantWsProtocol.extractJsonString(json, "title"));
        String summary = nz(AssistantWsProtocol.extractJsonString(json, "summary"));
        String payload = AssistantWsProtocol.extractJsonString(json, "payload_json");
        if (payload == null) {
            payload = "{}";
        }
        if (source.length() > AssistantLocalStore.MAX_CARD_SHORT_FIELD_LENGTH
                || title.length() > AssistantLocalStore.MAX_CARD_TEXT_LENGTH
                || summary.length() > AssistantLocalStore.MAX_CARD_TEXT_LENGTH
                || payload.length() > AssistantLocalStore.MAX_CARD_PAYLOAD_LENGTH) {
            return null;
        }
        Long priorityRaw = AssistantWsProtocol.extractJsonLong(json, "priority");
        int priority = 50;
        if (priorityRaw != null) {
            if (priorityRaw < 0L || priorityRaw > AssistantLocalStore.MAX_CARD_PRIORITY) {
                return null;
            }
            priority = priorityRaw.intValue();
        }
        Long docRevRaw = AssistantWsProtocol.extractJsonLong(json, "doc_rev");
        long docRev = docRevRaw == null ? 0L : docRevRaw;
        if (docRev < 0L) {
            return null;
        }
        Long issuedRaw = AssistantWsProtocol.extractJsonLong(json, "issued_utc_ms");
        long issuedUtcMs = issuedRaw == null ? 0L : issuedRaw;
        if (issuedUtcMs < 0L) {
            return null;
        }
        Long ttlRaw = AssistantWsProtocol.extractJsonLong(json, "ttl_sec");
        int ttlSec = 900;
        if (ttlRaw != null) {
            if (ttlRaw < 0L || ttlRaw > AssistantLocalStore.MAX_CARD_TTL_SEC) {
                return null;
            }
            ttlSec = ttlRaw.intValue();
        }
        AssistantFeedCard card = new AssistantFeedCard();
        card.cardId = cardId;
        card.cardType = cardType;
        card.source = source;
        card.visibility = visibility;
        card.priority = priority;
        card.docRev = docRev;
        card.issuedUtcMs = issuedUtcMs;
        card.ttlSec = ttlSec;
        card.title = title;
        card.summary = summary;
        card.payloadJson = payload;
        return card;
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
