package com.example.rk3288_opencv.assistant.sync;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * 嵌入式轻量 RFC 6455 加密 WS 服务端（A3-2）：只绑定配置的内网地址/端口，
 * 单帧硬上限 1 MiB；完成与 C++ Task A1-3 {@code AssistantWsHub} 相同的无墙钟 PSK 握手后，
 * 强制 AEAD 加密业务帧下发与接收。纯 Java（零 Android framework 依赖）。
 */
public final class AssistantEmbeddedWsServer {

    private static final int HANDSHAKE_TIMEOUT_MS = 3000;

    /** 单实例最大活跃连接数（含握手中与已建立连接），防止每连接裸起线程被打爆。 */
    public static final int MAX_CONNECTIONS = 8;

    /** API 21+ 兼容的毫秒时钟函数接口（java.util.function.LongSupplier 需 API 24+）。 */
    public interface MillisSupplier {
        long getMillis();
    }

    public static final class Config {
        public String serverId = "";
        public String bindHost = "127.0.0.1";
        public int port = 0;
        public final Map<String, byte[]> pairKeys = new HashMap<>();
        public MillisSupplier utcClockMs = () -> 0L;
    }

    public interface MessageHandler {
        void onMessage(String clientNodeId, String json);
    }

    public interface ConnectionListener {
        void onClientConnected(String clientNodeId);

        void onClientDisconnected(String clientNodeId);
    }

    private final Config config;
    private final SecureRandom random = new SecureRandom();
    private final Object lifecycleLock = new Object();
    private final ConcurrentHashMap<String, Connection> connections = new ConcurrentHashMap<>();
    private final AtomicInteger activeConnections = new AtomicInteger();
    private volatile MessageHandler messageHandler;
    private volatile ConnectionListener connectionListener;
    private volatile boolean running;
    private ServerSocket serverSocket;
    private Thread acceptThread;

    public AssistantEmbeddedWsServer(Config config) {
        if (config == null) throw new IllegalArgumentException("config == null");
        this.config = config;
    }

    public void setMessageHandler(MessageHandler handler) {
        this.messageHandler = handler;
    }

    public void setConnectionListener(ConnectionListener listener) {
        this.connectionListener = listener;
    }

    /** 启动监听；严格绑定配置的 bindHost:port（port=0 时由系统分配，可用 getBoundPort() 读取）。 */
    public void start() throws IOException {
        synchronized (lifecycleLock) {
            if (running) return;
            if (config.serverId == null || config.serverId.isEmpty()) {
                throw new IOException("server_id_missing");
            }
            if (config.bindHost == null || config.bindHost.isEmpty()) {
                throw new IOException("bind_host_missing");
            }
            if (config.port < 0 || config.port > 65535) {
                throw new IOException("invalid_port");
            }
            ServerSocket ss = new ServerSocket();
            ss.setReuseAddress(true);
            ss.bind(new InetSocketAddress(config.bindHost, config.port));
            serverSocket = ss;
            running = true;
            acceptThread = new Thread(this::acceptLoop, "AssistantEmbeddedWsServer-" + config.serverId);
            acceptThread.setDaemon(true);
            acceptThread.start();
        }
    }

    public int getBoundPort() {
        ServerSocket ss = serverSocket;
        return ss == null ? 0 : ss.getLocalPort();
    }

    public boolean hasConnectedClient(String nodeId) {
        return connections.containsKey(nodeId);
    }

    /** 当前活跃连接数（含握手中与已建立）；包级可见便于确定性测试。 */
    int activeConnectionCount() {
        return activeConnections.get();
    }

    public boolean disconnectClient(String nodeId) {
        Connection c = nodeId == null ? null : connections.remove(nodeId);
        if (c == null) return false;
        c.closeQuietly();
        return true;
    }

    public void stop() {
        ServerSocket ss;
        synchronized (lifecycleLock) {
            if (!running && serverSocket == null) return;
            running = false;
            ss = serverSocket;
            serverSocket = null;
        }
        if (ss != null) {
            try {
                ss.close();
            } catch (IOException ignored) {
                // ignore
            }
        }
        List<Connection> snapshot = new ArrayList<>(connections.values());
        connections.clear();
        for (Connection c : snapshot) {
            c.closeQuietly();
        }
        Thread t = acceptThread;
        acceptThread = null;
        if (t != null) {
            try {
                t.join(500L);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
    }

    public boolean sendEncryptedToNode(String nodeId, String json) {
        if (nodeId == null) return false;
        Connection conn = connections.get(nodeId);
        if (conn == null) return false;
        try {
            conn.sendJson(json);
            return true;
        } catch (IOException | RuntimeException e) {
            conn.closeQuietly();
            return false;
        }
    }

    private void acceptLoop() {
        ServerSocket ss = serverSocket;
        while (running && ss != null) {
            try {
                final Socket s = ss.accept();
                if (!running) {
                    closeSocketQuietly(s);
                    break;
                }
                // acceptLoop 单线程串行判定与递增；达上限直接拒绝，不预留活跃槽。
                if (activeConnections.get() >= MAX_CONNECTIONS) {
                    rejectConnection(s);
                    continue;
                }
                activeConnections.incrementAndGet();
                // 槽由「活跃连接」持有：建连失败在 finally 释放，建连成功则转交 Connection 关闭路径释放。
                final AtomicBoolean slot = new AtomicBoolean(false);
                Thread t = new Thread(() -> {
                    boolean handedOff = false;
                    try {
                        handedOff = handleConnection(s, slot);
                    } finally {
                        if (!handedOff) {
                            releaseActiveSlot(slot);
                        }
                    }
                }, "AssistantEmbeddedWsServer-conn-" + config.serverId);
                t.setDaemon(true);
                t.start();
            } catch (IOException e) {
                if (!running) break;
            }
        }
    }

    private void releaseActiveSlot(AtomicBoolean slot) {
        if (slot != null && slot.compareAndSet(false, true)) {
            activeConnections.decrementAndGet();
        }
    }

    private static void closeSocketQuietly(Socket s) {
        if (s == null) return;
        try {
            s.close();
        } catch (IOException | RuntimeException ignored) {
            // ignore
        }
    }

    private void rejectConnection(Socket s) {
        try {
            OutputStream out = s.getOutputStream();
            out.write("HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\nContent-Length: 0\r\n\r\n"
                    .getBytes(StandardCharsets.UTF_8));
            out.flush();
        } catch (IOException | RuntimeException ignored) {
            // 对端提前断开时直接关闭即可
        } finally {
            try {
                s.close();
            } catch (IOException | RuntimeException ignored) {
                // ignore
            }
        }
    }

    private long currentUtcMs() {
        MillisSupplier supplier = config.utcClockMs;
        return supplier == null ? 0L : supplier.getMillis();
    }

    private boolean handleConnection(Socket socket, AtomicBoolean slot) {
        final BufferedInputStream in;
        final OutputStream out;
        Connection conn = null;
        String nodeId = null;
        try {
            socket.setSoTimeout(HANDSHAKE_TIMEOUT_MS);
            in = new BufferedInputStream(socket.getInputStream());
            out = socket.getOutputStream();
            String head = readHttpHead(in);
            String[] lines = head.split("\r\n");
            if (lines.length == 0) throw new IOException("bad_request");
            String[] requestLine = lines[0].split(" ");
            if (requestLine.length < 2 || !"GET".equals(requestLine[0])) throw new IOException("method_not_allowed");
            String target = requestLine[1];
            String path = target;
            String query = "";
            int q = target.indexOf('?');
            if (q >= 0) {
                path = target.substring(0, q);
                query = target.substring(q + 1);
            }
            if (!AssistantWsProtocol.PATH.equals(path)) throw new IOException("not_found");
            Map<String, String> headers = new HashMap<>();
            for (int i = 1; i < lines.length; i++) {
                int p = lines[i].indexOf(':');
                if (p > 0) {
                    headers.put(lines[i].substring(0, p).trim().toLowerCase(Locale.ROOT),
                            lines[i].substring(p + 1).trim());
                }
            }
            if (!"websocket".equalsIgnoreCase(headers.get("upgrade"))
                    || !containsToken(headers.get("connection"), "upgrade")
                    || !"13".equals(headers.get("sec-websocket-version"))) {
                throw new IOException("upgrade_required");
            }
            String wsKey = headers.get("sec-websocket-key");
            if (wsKey == null || wsKey.isEmpty()) throw new IOException("missing_ws_key");

            nodeId = queryParam(query, "node_id");
            String clientNonceHex = queryParam(query, "client_nonce");
            if (nodeId == null || !isValidNodeId(nodeId)) throw new IOException("invalid_node_id");
            byte[] clientNonce = AssistantWsProtocol.hexDecode(clientNonceHex == null ? "" : clientNonceHex);
            if (clientNonce.length != 16) throw new IOException("invalid_client_nonce");
            byte[] pairKey = config.pairKeys.get(nodeId);
            if (pairKey == null || pairKey.length != 32) throw new IOException("unknown_node");

            String switching = "HTTP/1.1 101 Switching Protocols\r\n"
                    + "Upgrade: websocket\r\n"
                    + "Connection: Upgrade\r\n"
                    + "Sec-WebSocket-Accept: " + AssistantWsProtocol.computeAcceptKey(wsKey) + "\r\n\r\n";
            out.write(switching.getBytes(StandardCharsets.UTF_8));
            out.flush();

            byte[] serverNonce = new byte[16];
            random.nextBytes(serverNonce);
            String serverMac = AssistantWsProtocol.computeServerMacHex(
                    pairKey, config.serverId, nodeId, clientNonce, serverNonce);
            String challengeJson = AssistantWsProtocol.buildChallengeJson(
                    config.serverId, nodeId, AssistantWsProtocol.hexEncode(serverNonce), serverMac,
                    currentUtcMs());
            writeFrame(out, AssistantWsProtocol.OPCODE_TEXT, challengeJson.getBytes(StandardCharsets.UTF_8), false);

            AssistantWsProtocol.Frame auth = AssistantWsProtocol.readFrame(in);
            if (!auth.masked || !auth.fin || auth.opcode != AssistantWsProtocol.OPCODE_TEXT) {
                writeClose(out, 1002);
                throw new IOException("bad_auth_frame");
            }
            String authJson = new String(auth.payload, StandardCharsets.UTF_8);
            String clientMacHex = AssistantWsProtocol.extractJsonString(authJson, "client_mac");
            if (!"handshake_auth".equals(AssistantWsProtocol.extractJsonString(authJson, "type"))
                    || clientMacHex == null) {
                writeClose(out, 1002);
                throw new IOException("bad_auth_frame");
            }
            String expectedClientMac = AssistantWsProtocol.computeClientMacHex(
                    pairKey, config.serverId, nodeId, clientNonce, serverNonce);
            if (!AssistantWsProtocol.constantTimeEqualsHex(expectedClientMac, clientMacHex)) {
                writeClose(out, 1008);
                throw new IOException("client_mac_mismatch");
            }

            AssistantAeadCodec.SessionKeys keys =
                    AssistantAeadCodec.deriveAssistantSessionKeys(pairKey, clientNonce, serverNonce);
            String pairId = config.serverId + "-" + nodeId;
            AssistantAeadCodec.Session session = new AssistantAeadCodec.Session(
                    pairId, AssistantWsProtocol.DIRECTION_S2C, AssistantWsProtocol.DIRECTION_C2S,
                    keys.kServerToClient, keys.kClientToServer,
                    AssistantWsProtocol.NONCE_PREFIX_S2C, AssistantWsProtocol.NONCE_PREFIX_C2S);

            writeFrame(out, AssistantWsProtocol.OPCODE_TEXT,
                    AssistantWsProtocol.buildHandshakeOkJson(currentUtcMs())
                            .getBytes(StandardCharsets.UTF_8), false);

            socket.setSoTimeout(0);
            conn = new Connection(nodeId, socket, in, out, session, slot);
            Connection old = connections.put(nodeId, conn);
            if (old != null) old.closeQuietly();
            Thread reader = new Thread(conn::readLoop, "AssistantEmbeddedWsServer-read-" + nodeId);
            reader.setDaemon(true);
            reader.start();
            ConnectionListener l = connectionListener;
            if (l != null) {
                try {
                    l.onClientConnected(nodeId);
                } catch (RuntimeException ignored) {
                    // listener 异常不影响连接
                }
            }
            return true;
        } catch (IOException | GeneralSecurityException | RuntimeException e) {
            if (conn != null) {
                // 登记后（如 reader.start() 抛错）失败必须同时移出连接表，避免残留旧连接引用。
                connections.remove(nodeId, conn);
                conn.closeQuietly();
            } else {
                closeSocketQuietly(socket);
            }
            return false;
        }
    }

    private final class Connection {
        final String nodeId;
        final Socket socket;
        final BufferedInputStream in;
        final OutputStream out;
        final AssistantAeadCodec.Session session;
        final AtomicBoolean slot;
        final Object writeLock = new Object();
        volatile boolean open = true;

        Connection(String nodeId, Socket socket, BufferedInputStream in, OutputStream out,
                   AssistantAeadCodec.Session session, AtomicBoolean slot) {
            this.nodeId = nodeId;
            this.socket = socket;
            this.in = in;
            this.out = out;
            this.session = session;
            this.slot = slot;
        }

        void sendJson(String json) throws IOException {
            // 写锁同时覆盖加密递增序号与 socket 写出，保证对端收到的 seq 严格单调且与字节序一致。
            synchronized (writeLock) {
                if (!open) throw new IOException("closed");
                final OutputStream o = out;
                try {
                    AssistantAeadCodec.EncryptedFrame enc =
                            session.encryptFrame(json.getBytes(StandardCharsets.UTF_8));
                    byte[] payload = AssistantWsProtocol.encodeSeqPayload(enc.seq, enc.frame);
                    byte[] frameBytes =
                            AssistantWsProtocol.encodeFrame(AssistantWsProtocol.OPCODE_BINARY, payload, false);
                    o.write(frameBytes);
                    o.flush();
                } catch (AssistantAeadCodec.AeadException e) {
                    throw new IOException(e.getMessage(), e);
                }
            }
        }

        void readLoop() {
            try {
                while (open) {
                    AssistantWsProtocol.Frame f = AssistantWsProtocol.readFrame(in);
                    if (!f.masked) {
                        sendClose(1002);
                        break;
                    }
                    if (f.opcode == AssistantWsProtocol.OPCODE_CLOSE) {
                        sendClose(1000);
                        break;
                    } else if (f.opcode == AssistantWsProtocol.OPCODE_PING) {
                        synchronized (writeLock) {
                            if (!open) break;
                            writeFrame(out, AssistantWsProtocol.OPCODE_PONG, f.payload, false);
                        }
                    } else if (f.opcode == AssistantWsProtocol.OPCODE_PONG) {
                        // ignore
                    } else if (f.opcode == AssistantWsProtocol.OPCODE_BINARY) {
                        if (!f.fin || f.payload.length < 8 + AssistantAeadCodec.TAG_LENGTH_BYTES) {
                            sendClose(1002);
                            break;
                        }
                        long seq = AssistantWsProtocol.decodeSeq(f.payload);
                        byte[] cipherFrame = AssistantWsProtocol.decodeFrameBytes(f.payload);
                        try {
                            byte[] plain = session.decryptFrame(seq, cipherFrame);
                            MessageHandler h = messageHandler;
                            if (h != null) {
                                try {
                                    h.onMessage(nodeId, new String(plain, StandardCharsets.UTF_8));
                                } catch (RuntimeException ignored) {
                                    // handler 异常不影响连接
                                }
                            }
                        } catch (AssistantAeadCodec.AeadException e) {
                            sendClose(1008);
                            break;
                        }
                    } else {
                        sendClose(1002);
                        break;
                    }
                }
            } catch (IOException | RuntimeException ignored) {
                // 对端断开或协议错误
            } finally {
                connections.remove(nodeId, this);
                closeQuietly();
                ConnectionListener l = connectionListener;
                if (l != null) {
                    try {
                        l.onClientDisconnected(nodeId);
                    } catch (RuntimeException ignored) {
                        // ignore
                    }
                }
            }
        }

        void sendClose(int code) {
            synchronized (writeLock) {
                if (!open) return;
                try {
                    writeClose(out, code);
                } catch (IOException | RuntimeException ignored) {
                    // ignore
                }
            }
        }

        /** 关闭连接并只释放一次活跃槽；不获取写锁，避免被阻塞的 socket 写拖死。 */
        void closeQuietly() {
            open = false;
            closeSocketQuietly(socket);
            releaseActiveSlot(slot);
        }
    }

    private static void writeFrame(OutputStream out, int opcode, byte[] payload, boolean mask) throws IOException {
        out.write(AssistantWsProtocol.encodeFrame(opcode, payload, mask));
        out.flush();
    }

    private static void writeClose(OutputStream out, int code) throws IOException {
        byte[] payload = {(byte) ((code >>> 8) & 0xFF), (byte) (code & 0xFF)};
        out.write(AssistantWsProtocol.encodeFrame(AssistantWsProtocol.OPCODE_CLOSE, payload, false));
        out.flush();
    }

    private static String readHttpHead(InputStream in) throws IOException {
        ByteArrayOutputStream head = new ByteArrayOutputStream();
        int matched = 0;
        while (head.size() < 16384) {
            int b = in.read();
            if (b < 0) throw new IOException("eof_in_http_head");
            head.write(b);
            if (b == ((matched % 2 == 0) ? '\r' : '\n')) {
                matched++;
                if (matched == 4) break;
            } else {
                matched = (b == '\r') ? 1 : 0;
            }
        }
        if (matched != 4) throw new IOException("http_head_too_large");
        String text = new String(head.toByteArray(), StandardCharsets.UTF_8);
        return text.substring(0, text.length() - 4);
    }

    private static boolean containsToken(String header, String tokenLower) {
        if (header == null) return false;
        for (String part : header.split(",")) {
            if (part.trim().toLowerCase(Locale.ROOT).equals(tokenLower)) return true;
        }
        return false;
    }

    private static String queryParam(String query, String key) {
        if (query == null) return null;
        for (String part : query.split("&")) {
            int eq = part.indexOf('=');
            if (eq >= 0 && part.substring(0, eq).equals(key)) {
                return part.substring(eq + 1);
            }
        }
        return null;
    }

    private static boolean isValidNodeId(String id) {
        if (id == null || id.isEmpty() || id.length() > 64) return false;
        for (int i = 0; i < id.length(); i++) {
            char ch = id.charAt(i);
            boolean ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')
                    || ch == '_' || ch == '.' || ch == '-';
            if (!ok) return false;
        }
        return true;
    }
}
