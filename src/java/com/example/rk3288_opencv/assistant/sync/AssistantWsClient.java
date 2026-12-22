package com.example.rk3288_opencv.assistant.sync;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.SecureRandom;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

/**
 * 纯 Java RFC 6455 同步客户端（A3-2）：升级 + 无墙钟 PSK 握手 + 强制 AEAD 加密业务帧。
 * 不依赖 Android framework 类；线程模型为「握手同步 + 读线程异步回调」。
 */
public final class AssistantWsClient {

    public static final class Config {
        public String host = "127.0.0.1";
        public int port = 0;
        public String clientId = "";
        public String expectedServerId = "";
        public byte[] pairKey32;
        public int connectTimeoutMs = 1000;
        public int handshakeTimeoutMs = 3000;
        public int readTimeoutMs = 0;
    }

    public interface Listener {
        void onMessage(String json);

        void onHeartbeat();

        void onDisconnected(String reason);
    }

    private final Config config;
    private final Object writeLock = new Object();
    private final SecureRandom random = new SecureRandom();
    private volatile Socket socket;
    private volatile BufferedInputStream in;
    private volatile OutputStream out;
    private volatile boolean connected;
    private volatile long serverUtcMs;
    private volatile String serverId = "";
    private volatile String lastError = "";
    private volatile Listener listener;
    private AssistantAeadCodec.Session session;

    public AssistantWsClient(Config config) {
        if (config == null) throw new IllegalArgumentException("config == null");
        this.config = config;
    }

    public boolean connectAndHandshake() {
        lastError = "";
        serverUtcMs = 0L;
        serverId = "";
        try {
            if (config.clientId == null || config.clientId.isEmpty()) {
                throw new IOException("client_id_missing");
            }
            if (config.pairKey32 == null || config.pairKey32.length != 32) {
                throw new IOException("invalid_pair_key");
            }
            Socket s = new Socket();
            s.connect(new InetSocketAddress(config.host, config.port), config.connectTimeoutMs);
            s.setSoTimeout(config.handshakeTimeoutMs);
            this.socket = s;
            this.in = new BufferedInputStream(s.getInputStream());
            this.out = s.getOutputStream();

            byte[] clientNonce = new byte[16];
            random.nextBytes(clientNonce);
            byte[] wsKeyBytes = new byte[16];
            random.nextBytes(wsKeyBytes);
            String wsKey = AssistantWsProtocol.base64Encode(wsKeyBytes);

            String query = "node_id=" + config.clientId + "&client_nonce=" + AssistantWsProtocol.hexEncode(clientNonce);
            String hostHeader = config.host + ":" + config.port;
            String request = "GET " + AssistantWsProtocol.PATH + "?" + query + " HTTP/1.1\r\n"
                    + "Host: " + hostHeader + "\r\n"
                    + "Upgrade: websocket\r\n"
                    + "Connection: Upgrade\r\n"
                    + "Sec-WebSocket-Key: " + wsKey + "\r\n"
                    + "Sec-WebSocket-Version: 13\r\n\r\n";
            out.write(request.getBytes(StandardCharsets.UTF_8));
            out.flush();

            String head = readHttpHead(in);
            String[] lines = head.split("\r\n");
            if (lines.length == 0 || lines[0].indexOf(" 101") < 0) {
                throw new IOException("upgrade_rejected");
            }
            Map<String, String> headers = new HashMap<>();
            for (int i = 1; i < lines.length; i++) {
                int p = lines[i].indexOf(':');
                if (p > 0) {
                    headers.put(lines[i].substring(0, p).trim().toLowerCase(Locale.ROOT), lines[i].substring(p + 1).trim());
                }
            }
            String expectedAccept = AssistantWsProtocol.computeAcceptKey(wsKey);
            if (!expectedAccept.equals(headers.get("sec-websocket-accept"))) {
                throw new IOException("accept_key_mismatch");
            }

            // 步骤 2：握手挑战 → 校验 server_mac。
            AssistantWsProtocol.Frame challenge = AssistantWsProtocol.readFrame(in);
            if (challenge.opcode != AssistantWsProtocol.OPCODE_TEXT || challenge.masked || !challenge.fin) {
                throw new IOException("bad_challenge_frame");
            }
            String challengeJson = new String(challenge.payload, StandardCharsets.UTF_8);
            Long version = AssistantWsProtocol.extractJsonLong(challengeJson, "protocol_version");
            if (!"handshake_challenge".equals(AssistantWsProtocol.extractJsonString(challengeJson, "type"))
                    || version == null || version != 1L) {
                throw new IOException("bad_challenge");
            }
            String sid = AssistantWsProtocol.extractJsonString(challengeJson, "server_id");
            String cid = AssistantWsProtocol.extractJsonString(challengeJson, "client_id");
            String serverNonceHex = AssistantWsProtocol.extractJsonString(challengeJson, "server_nonce");
            String serverMacHex = AssistantWsProtocol.extractJsonString(challengeJson, "server_mac");
            if (sid == null || cid == null || serverNonceHex == null || serverMacHex == null) {
                throw new IOException("challenge_fields_missing");
            }
            if (!config.clientId.equals(cid)) {
                throw new IOException("client_id_mismatch");
            }
            if (config.expectedServerId != null && !config.expectedServerId.isEmpty()
                    && !config.expectedServerId.equals(sid)) {
                throw new IOException("server_id_mismatch");
            }
            byte[] serverNonce = AssistantWsProtocol.hexDecode(serverNonceHex);
            if (serverNonce.length != 16) {
                throw new IOException("invalid_server_nonce");
            }
            String expectedServerMac = AssistantWsProtocol.computeServerMacHex(
                    config.pairKey32, sid, cid, clientNonce, serverNonce);
            if (!AssistantWsProtocol.constantTimeEqualsHex(expectedServerMac, serverMacHex)) {
                throw new IOException("server_mac_mismatch");
            }

            // 步骤 3：回发 client_mac。
            String clientMac = AssistantWsProtocol.computeClientMacHex(
                    config.pairKey32, sid, cid, clientNonce, serverNonce);
            String authJson = AssistantWsProtocol.buildHandshakeAuthJson(clientMac);
            writeRawFrame(AssistantWsProtocol.OPCODE_TEXT, authJson.getBytes(StandardCharsets.UTF_8), true);

            // 步骤 4：接收 handshake_ok 并派生会话密钥。
            AssistantWsProtocol.Frame okFrame = AssistantWsProtocol.readFrame(in);
            if (okFrame.opcode != AssistantWsProtocol.OPCODE_TEXT || okFrame.masked || !okFrame.fin) {
                throw new IOException("bad_handshake_ok_frame");
            }
            String okJson = new String(okFrame.payload, StandardCharsets.UTF_8);
            if (!"handshake_ok".equals(AssistantWsProtocol.extractJsonString(okJson, "type"))) {
                throw new IOException("handshake_ok_missing");
            }
            Long serverUtc = AssistantWsProtocol.extractJsonLong(okJson, "server_utc_ms");
            this.serverUtcMs = serverUtc == null ? 0L : serverUtc;
            this.serverId = sid;

            AssistantAeadCodec.SessionKeys keys =
                    AssistantAeadCodec.deriveAssistantSessionKeys(config.pairKey32, clientNonce, serverNonce);
            String pairId = sid + "-" + cid;
            this.session = new AssistantAeadCodec.Session(
                    pairId, AssistantWsProtocol.DIRECTION_C2S, AssistantWsProtocol.DIRECTION_S2C,
                    keys.kClientToServer, keys.kServerToClient,
                    AssistantWsProtocol.NONCE_PREFIX_C2S, AssistantWsProtocol.NONCE_PREFIX_S2C);
            s.setSoTimeout(config.readTimeoutMs);
            connected = true;
            return true;
        } catch (IOException | GeneralSecurityException | RuntimeException e) {
            lastError = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
            connected = false;
            synchronized (writeLock) {
                closeQuietlyLocked();
            }
            return false;
        }
    }

    public boolean isConnected() {
        return connected;
    }

    public String getLastError() {
        return lastError;
    }

    public long getServerUtcMs() {
        return serverUtcMs;
    }

    public String getServerId() {
        return serverId;
    }

    public void startReader(Listener newListener) {
        this.listener = newListener;
        Thread t = new Thread(this::readLoop, "AssistantWsClientReader-" + config.clientId);
        t.setDaemon(true);
        t.start();
    }

    public void sendJson(String json) throws IOException {
        // 加密递增序号与 socket 写出必须在同一把写锁内完成：否则多线程会先各自拿到顺序号、
        // 再乱序写入，对端因 seq 非单调触发 replay_or_out_of_order 直接断链。
        synchronized (writeLock) {
            final OutputStream o = out;
            if (!connected || o == null || session == null) {
                throw new IOException("not_connected");
            }
            try {
                AssistantAeadCodec.EncryptedFrame enc =
                        session.encryptFrame(json.getBytes(StandardCharsets.UTF_8));
                byte[] payload = AssistantWsProtocol.encodeSeqPayload(enc.seq, enc.frame);
                byte[] frameBytes =
                        AssistantWsProtocol.encodeFrame(AssistantWsProtocol.OPCODE_BINARY, payload, true);
                o.write(frameBytes);
                o.flush();
            } catch (AssistantAeadCodec.AeadException e) {
                connected = false;
                closeQuietlyLocked();
                throw new IOException(e.getMessage(), e);
            } catch (IOException e) {
                connected = false;
                closeQuietlyLocked();
                throw e;
            } catch (RuntimeException e) {
                // 对上层只暴露 IOException，避免并发 close 竞态把 NPE 等泄漏给调用方。
                connected = false;
                closeQuietlyLocked();
                throw new IOException(e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage(), e);
            }
        }
    }

    /**
     * 异步关闭：只置断开标志并关闭 socket，绝不等待 {@code writeLock}。
     * socket 写可能因对端不读而长期阻塞；{@code Socket.close()} 可安全并发于阻塞写并使其抛 IOException，
     * 若在此获取写锁会把调用方（如协调器持全局锁的断链路径）一起卡死。
     */
    public void close() {
        connected = false;
        Socket s = socket;
        if (s != null) {
            try {
                s.close();
            } catch (IOException | RuntimeException ignored) {
                // ignore
            }
        }
    }

    private void writeRawFrame(int opcode, byte[] payload, boolean mask) throws IOException {
        byte[] frame = AssistantWsProtocol.encodeFrame(opcode, payload, mask);
        synchronized (writeLock) {
            final OutputStream o = out;
            if (o == null) throw new IOException("not_connected");
            o.write(frame);
            o.flush();
        }
    }

    private void readLoop() {
        // 读线程持有输入流快照：close() 只关 socket 不清字段，读阻塞会因 socket 关闭抛 IOException 收敛。
        final BufferedInputStream reader = in;
        String reason = "closed";
        try {
            if (reader == null) {
                reason = "closed_locally";
                return;
            }
            while (connected) {
                AssistantWsProtocol.Frame f = AssistantWsProtocol.readFrame(reader);
                if (f.opcode == AssistantWsProtocol.OPCODE_PING) {
                    writeRawFrame(AssistantWsProtocol.OPCODE_PONG, f.payload, true);
                } else if (f.opcode == AssistantWsProtocol.OPCODE_PONG) {
                    Listener l = listener;
                    if (l != null) l.onHeartbeat();
                } else if (f.opcode == AssistantWsProtocol.OPCODE_CLOSE) {
                    try {
                        writeRawFrame(AssistantWsProtocol.OPCODE_CLOSE, new byte[] {0x03, (byte) 0xE8}, true);
                    } catch (IOException | RuntimeException ignored) {
                        // 对端已断开
                    }
                    reason = "remote_close";
                    break;
                } else if (f.opcode == AssistantWsProtocol.OPCODE_BINARY) {
                    if (f.payload.length < 8 + AssistantAeadCodec.TAG_LENGTH_BYTES) {
                        reason = "frame_too_short";
                        break;
                    }
                    final long seq = AssistantWsProtocol.decodeSeq(f.payload);
                    final byte[] cipherFrame = AssistantWsProtocol.decodeFrameBytes(f.payload);
                    final AssistantAeadCodec.Session activeSession = session;
                    if (activeSession == null) {
                        reason = "closed_locally";
                        break;
                    }
                    try {
                        byte[] plain = activeSession.decryptFrame(seq, cipherFrame);
                        Listener l = listener;
                        if (l != null) l.onMessage(new String(plain, StandardCharsets.UTF_8));
                    } catch (AssistantAeadCodec.AeadException e) {
                        reason = "aead_rejected:" + e.getMessage();
                        break;
                    }
                } else {
                    reason = "unexpected_opcode";
                    break;
                }
            }
        } catch (IOException e) {
            reason = connected ? ("io_eof:" + e.getMessage()) : "closed_locally";
        } catch (RuntimeException e) {
            reason = connected
                    ? ("io_eof:" + (e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage()))
                    : "closed_locally";
        } finally {
            // finally 覆盖正常退出、异常乃至 Error 路径；不获取 writeLock：对端不读导致发送阻塞在
            // 写锁上时，等待写锁会拖住断开通知。字段均为 volatile，用本地快照清理不引入 NPE。
            connected = false;
            final Socket s = socket;
            socket = null;
            in = null;
            out = null;
            if (s != null) {
                try {
                    s.close();
                } catch (IOException | RuntimeException ignored) {
                    // ignore
                }
            }
            Listener l = listener;
            if (l != null) l.onDisconnected(reason);
        }
    }

    /** 必须在持有 writeLock 时调用：将字段置空并关闭 socket，吞 IOException/RuntimeException。 */
    private void closeQuietlyLocked() {
        Socket s = socket;
        socket = null;
        in = null;
        out = null;
        if (s != null) {
            try {
                s.close();
            } catch (IOException | RuntimeException ignored) {
                // ignore
            }
        }
    }

    private static String readHttpHead(BufferedInputStream in) throws IOException {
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
}
