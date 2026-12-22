package com.example.rk3288_opencv.assistant.sync;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.Locale;

/**
 * 助手同步协议编解码（A3-2）：RFC 6455 帧（客户端掩码/服务端非掩码、1 MiB 单帧硬上限）、
 * 握手 JSON 与 MAC 计算、序列号前缀二进制业务帧，与 C++ Task A1-3 {@code AssistantWsHub} 完全互通。
 *
 * <ul>
 *   <li>握手挑战/授权/OK 文本帧使用十六进制 nonce 与 MAC；nonce 在 MAC 输入中为 16 字节原始值；</li>
 *   <li>握手后业务帧为 WS 二进制帧：{@code be64(seq) || ciphertext || tag(16)}；</li>
 *   <li>方向 {@code c2s}/{@code s2c}，pairId = {@code serverId + "-" + clientId}；</li>
 *   <li>协议常量 nonce 前缀：c2s = 00 00 00 01，s2c = 00 00 00 02。</li>
 * </ul>
 */
public final class AssistantWsProtocol {

    public static final String WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    public static final String PATH = "/ws/assistant";
    public static final int MAX_FRAME_PAYLOAD_BYTES = 1024 * 1024;  // 1 MiB 硬上限

    public static final int OPCODE_CONTINUATION = 0x0;
    public static final int OPCODE_TEXT = 0x1;
    public static final int OPCODE_BINARY = 0x2;
    public static final int OPCODE_CLOSE = 0x8;
    public static final int OPCODE_PING = 0x9;
    public static final int OPCODE_PONG = 0xA;

    public static final String DIRECTION_C2S = "c2s";
    public static final String DIRECTION_S2C = "s2c";
    public static final byte[] NONCE_PREFIX_C2S = {0x00, 0x00, 0x00, 0x01};
    public static final byte[] NONCE_PREFIX_S2C = {0x00, 0x00, 0x00, 0x02};

    private static final SecureRandom RANDOM = new SecureRandom();
    private static final char[] HEX = "0123456789abcdef".toCharArray();

    private AssistantWsProtocol() {}

    public static final class Frame {
        public final boolean fin;
        public final int opcode;
        public final boolean masked;
        public final byte[] payload;

        Frame(boolean fin, int opcode, boolean masked, byte[] payload) {
            this.fin = fin;
            this.opcode = opcode;
            this.masked = masked;
            this.payload = payload;
        }
    }

    public static final class ProtocolException extends IOException {
        public ProtocolException(String message) {
            super(message);
        }
    }

    public static String hexEncode(byte[] bytes) {
        if (bytes == null) return "";
        StringBuilder sb = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) {
            sb.append(HEX[(b >>> 4) & 0x0F]);
            sb.append(HEX[b & 0x0F]);
        }
        return sb.toString();
    }

    public static byte[] hexDecode(String text) {
        if (text == null || (text.length() & 1) != 0) {
            throw new IllegalArgumentException("invalid hex string");
        }
        byte[] out = new byte[text.length() / 2];
        for (int i = 0; i < out.length; i++) {
            int hi = Character.digit(text.charAt(i * 2), 16);
            int lo = Character.digit(text.charAt(i * 2 + 1), 16);
            if (hi < 0 || lo < 0) {
                throw new IllegalArgumentException("invalid hex string");
            }
            out[i] = (byte) ((hi << 4) | lo);
        }
        return out;
    }

    public static String base64Encode(byte[] data) {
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

    public static byte[] base64Decode(String b64) {
        if (b64 == null) throw new IllegalArgumentException("null base64");
        int[] table = new int[128];
        for (int i = 0; i < table.length; i++) table[i] = -1;
        String alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < alphabet.length(); i++) table[alphabet.charAt(i)] = i;
        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream();
        int acc = 0;
        int bits = 0;
        for (int i = 0; i < b64.length(); i++) {
            char ch = b64.charAt(i);
            if (ch == '=') break;
            if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') continue;
            if (ch >= 128 || table[ch] < 0) throw new IllegalArgumentException("invalid base64");
            acc = (acc << 6) | table[ch];
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                out.write((acc >>> bits) & 0xFF);
            }
        }
        return out.toByteArray();
    }

    public static String computeAcceptKey(String clientKey) {
        try {
            byte[] digest = AssistantAeadCodec.sha1((clientKey + WS_GUID).getBytes(StandardCharsets.UTF_8));
            return base64Encode(digest);
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException("SHA-1 unavailable", e);
        }
    }

    public static byte[] encodeFrame(int opcode, byte[] payload, boolean mask) {
        byte[] data = payload == null ? new byte[0] : payload;
        if (data.length > MAX_FRAME_PAYLOAD_BYTES) {
            throw new IllegalArgumentException("frame_too_large");
        }
        java.io.ByteArrayOutputStream out = new java.io.ByteArrayOutputStream(data.length + 14);
        out.write(0x80 | (opcode & 0x0F));  // FIN=1
        int maskBit = mask ? 0x80 : 0x00;
        if (data.length <= 125) {
            out.write(maskBit | data.length);
        } else if (data.length <= 0xFFFF) {
            out.write(maskBit | 126);
            out.write((data.length >>> 8) & 0xFF);
            out.write(data.length & 0xFF);
        } else {
            out.write(maskBit | 127);
            long len = data.length;
            for (int shift = 56; shift >= 0; shift -= 8) {
                out.write((int) ((len >>> shift) & 0xFF));
            }
        }
        if (mask) {
            byte[] key = new byte[4];
            RANDOM.nextBytes(key);
            out.write(key, 0, 4);
            for (int i = 0; i < data.length; i++) {
                out.write(data[i] ^ key[i % 4]);
            }
        } else {
            out.write(data, 0, data.length);
        }
        return out.toByteArray();
    }

    private static int readByte(InputStream in) throws IOException {
        int b = in.read();
        if (b < 0) throw new EOFException("eof");
        return b;
    }

    private static void readFully(InputStream in, byte[] buf, int off, int len) throws IOException {
        int got = 0;
        while (got < len) {
            int n = in.read(buf, off + got, len - got);
            if (n < 0) throw new EOFException("eof");
            got += n;
        }
    }

    public static Frame readFrame(InputStream in) throws IOException {
        int b0 = readByte(in);
        int b1 = readByte(in);
        if ((b0 & 0x70) != 0) throw new ProtocolException("rsv_bits_set");
        boolean fin = (b0 & 0x80) != 0;
        int opcode = b0 & 0x0F;
        if (opcode != OPCODE_CONTINUATION && opcode != OPCODE_TEXT && opcode != OPCODE_BINARY
                && opcode != OPCODE_CLOSE && opcode != OPCODE_PING && opcode != OPCODE_PONG) {
            throw new ProtocolException("unknown_opcode");
        }
        boolean masked = (b1 & 0x80) != 0;
        long len = b1 & 0x7F;
        if (len == 126) {
            int hi = readByte(in);
            int lo = readByte(in);
            len = ((hi << 8) | lo) & 0xFFFFL;
            if (len < 126) throw new ProtocolException("non_minimal_length");
        } else if (len == 127) {
            if ((readByte(in) & 0x80) != 0) throw new ProtocolException("length_msb_set");
            // 已读 1 字节 MSB 为 0，继续读剩余 7 字节。
            len = 0;
            for (int i = 0; i < 7; i++) {
                len = (len << 8) | readByte(in);
            }
            if (len < 65536) throw new ProtocolException("non_minimal_length");
        }
        boolean control = (opcode & 0x08) != 0;
        if (len > MAX_FRAME_PAYLOAD_BYTES) throw new ProtocolException("frame_too_large");
        if (control && (!fin || len > 125)) throw new ProtocolException("invalid_control_frame");
        byte[] maskKey = new byte[4];
        if (masked) {
            readFully(in, maskKey, 0, 4);
        }
        byte[] payload = new byte[(int) len];
        readFully(in, payload, 0, payload.length);
        if (masked) {
            for (int i = 0; i < payload.length; i++) {
                payload[i] ^= maskKey[i % 4];
            }
        }
        return new Frame(fin, opcode, masked, payload);
    }

    public static String computeServerMacHex(byte[] pairKey32, String serverId, String clientId,
                                             byte[] clientNonce16, byte[] serverNonce16) {
        byte[] input = concatMacInput("srv|" + serverId + "|" + clientId + "|",
                clientNonce16, serverNonce16);
        try {
            return hexEncode(AssistantAeadCodec.hmacSha256(pairKey32, input));
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException("HmacSHA256 unavailable", e);
        }
    }

    public static String computeClientMacHex(byte[] pairKey32, String serverId, String clientId,
                                             byte[] clientNonce16, byte[] serverNonce16) {
        byte[] input = concatMacInput("cli|" + clientId + "|" + serverId + "|",
                serverNonce16, clientNonce16);
        try {
            return hexEncode(AssistantAeadCodec.hmacSha256(pairKey32, input));
        } catch (GeneralSecurityException e) {
            throw new IllegalStateException("HmacSHA256 unavailable", e);
        }
    }

    private static byte[] concatMacInput(String prefix, byte[] first, byte[] second) {
        byte[] pre = prefix.getBytes(StandardCharsets.UTF_8);
        byte[] out = new byte[pre.length + first.length + 1 + second.length];
        System.arraycopy(pre, 0, out, 0, pre.length);
        System.arraycopy(first, 0, out, pre.length, first.length);
        out[pre.length + first.length] = '|';
        System.arraycopy(second, 0, out, pre.length + first.length + 1, second.length);
        return out;
    }

    public static boolean constantTimeEqualsHex(String a, String b) {
        if (a == null || b == null) return false;
        return MessageDigest.isEqual(
                a.toLowerCase(Locale.ROOT).getBytes(StandardCharsets.UTF_8),
                b.toLowerCase(Locale.ROOT).getBytes(StandardCharsets.UTF_8));
    }

    public static String buildChallengeJson(String serverId, String clientId, String serverNonceHex,
                                            String serverMacHex, long serverUtcMs) {
        return "{\"type\":\"handshake_challenge\",\"protocol_version\":1,"
                + "\"server_id\":\"" + serverId + "\","
                + "\"client_id\":\"" + clientId + "\","
                + "\"server_nonce\":\"" + serverNonceHex + "\","
                + "\"server_mac\":\"" + serverMacHex + "\","
                + "\"server_utc_ms\":" + serverUtcMs + "}";
    }

    public static String buildHandshakeAuthJson(String clientMacHex) {
        return "{\"type\":\"handshake_auth\",\"client_mac\":\"" + clientMacHex + "\"}";
    }

    public static String buildHandshakeOkJson(long serverUtcMs) {
        return "{\"type\":\"handshake_ok\",\"protocol_version\":1,\"server_utc_ms\":" + serverUtcMs + "}";
    }

    public static byte[] encodeSeqPayload(long seq, byte[] frame) {
        byte[] out = new byte[8 + frame.length];
        for (int i = 0; i < 8; i++) {
            out[i] = (byte) ((seq >>> ((7 - i) * 8)) & 0xFFL);
        }
        System.arraycopy(frame, 0, out, 8, frame.length);
        return out;
    }

    public static long decodeSeq(byte[] payload) {
        long seq = 0L;
        for (int i = 0; i < 8; i++) {
            seq = (seq << 8) | (payload[i] & 0xFFL);
        }
        return seq;
    }

    public static byte[] decodeFrameBytes(byte[] payload) {
        byte[] out = new byte[payload.length - 8];
        System.arraycopy(payload, 8, out, 0, out.length);
        return out;
    }

    /**
     * 提取顶层字符串字段并执行完整 JSON 反转义（引号、反斜杠、换行、制表、Unicode 转义等）。
     * 含转义的标题/备注经 {@link #escapeJson} 写出后可无损往返；缺少 key、未闭合或非法
     * Unicode 转义返回 {@code null}，避免静默截断损坏数据。
     */
    public static String extractJsonString(String json, String key) {
        if (json == null || key == null) return null;
        String pattern = "\"" + key + "\":\"";
        int start = json.indexOf(pattern);
        if (start < 0) return null;
        start += pattern.length();
        StringBuilder out = new StringBuilder();
        int i = start;
        final int n = json.length();
        while (i < n) {
            char c = json.charAt(i++);
            if (c == '"') {
                return out.toString();
            }
            if (c != '\\') {
                out.append(c);
                continue;
            }
            if (i >= n) return null;
            char esc = json.charAt(i++);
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
                    if (i + 4 > n) return null;
                    int code = 0;
                    for (int k = 0; k < 4; k++) {
                        char h = json.charAt(i + k);
                        int digit;
                        if (h >= '0' && h <= '9') {
                            digit = h - '0';
                        } else if (h >= 'a' && h <= 'f') {
                            digit = h - 'a' + 10;
                        } else if (h >= 'A' && h <= 'F') {
                            digit = h - 'A' + 10;
                        } else {
                            return null;
                        }
                        code = (code << 4) | digit;
                    }
                    i += 4;
                    out.append((char) code);
                    break;
                }
                default:
                    // 非标准转义按字面保留被转义字符，避免静默吞掉内容。
                    out.append(esc);
                    break;
            }
        }
        return null;
    }

    public static Long extractJsonLong(String json, String key) {
        if (json == null) return null;
        String pattern = "\"" + key + "\":";
        int start = json.indexOf(pattern);
        if (start < 0) return null;
        start += pattern.length();
        while (start < json.length() && json.charAt(start) == ' ') start++;
        int end = start;
        if (end < json.length() && json.charAt(end) == '-') end++;
        int digitsStart = end;
        while (end < json.length() && Character.isDigit(json.charAt(end))) end++;
        if (end == digitsStart) return null;
        try {
            return Long.parseLong(json.substring(start, end));
        } catch (NumberFormatException e) {
            return null;
        }
    }

    public static boolean extractJsonBoolean(String json, String key) {
        if (json == null) return false;
        String pattern = "\"" + key + "\":";
        int start = json.indexOf(pattern);
        if (start < 0) return false;
        start += pattern.length();
        return json.startsWith("true", start);
    }

    public static String escapeJson(String value) {
        if (value == null) return "";
        StringBuilder sb = new StringBuilder(value.length() + 8);
        for (int i = 0; i < value.length(); i++) {
            char c = value.charAt(i);
            switch (c) {
                case '"': sb.append("\\\""); break;
                case '\\': sb.append("\\\\"); break;
                case '\n': sb.append("\\n"); break;
                case '\r': sb.append("\\r"); break;
                case '\t': sb.append("\\t"); break;
                default:
                    if (c < 0x20) {
                        sb.append(String.format("\\u%04x", (int) c));
                    } else {
                        sb.append(c);
                    }
            }
        }
        return sb.toString();
    }
}
