package com.example.rk3288_opencv.assistant.sync;

import static org.junit.Assert.assertArrayEquals;
import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertThrows;

import org.junit.Test;

import java.nio.charset.StandardCharsets;

/** A3-2：AssistantAeadCodec 与 C++ Task A1-2/A1-3 的字节级互通与防重放契约。 */
public class AssistantAeadCodecTest {

    // 与 tests/win/test_assistant_crypto.cpp CrossPlatformFixedVectorMatchesJavaSpec 相同常量。
    private static final String K_PAIR = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
    private static final String CLIENT_NONCE = "000102030405060708090a0b0c0d0e0f";
    private static final String SERVER_NONCE = "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff";
    private static final String K_C2S = "44eb0e1dae6ca5fa68ac0c72bd32ff77ff6479ea2a9677f7fc376760e290420d";
    private static final String K_S2C = "d5c1929ae7de42130c76004f5da6f01ed54eb80877b6dcd232948bd473160f6b";
    private static final String CIPHER_FRAME =
            "93286a942687f36d08c5accc558adbedefcfed58ef6d032013a1067f9d19f50f375dd1d030";
    private static final String PLAINTEXT = "{\"type\":\"ping\",\"n\":1}";

    static byte[] hex(String text) {
        byte[] out = new byte[text.length() / 2];
        for (int i = 0; i < out.length; i++) {
            out[i] = (byte) Integer.parseInt(text.substring(i * 2, i * 2 + 2), 16);
        }
        return out;
    }

    static String toHex(byte[] bytes) {
        StringBuilder sb = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) {
            sb.append(String.format("%02x", b & 0xFF));
        }
        return sb.toString();
    }

    private static AssistantAeadCodec.Session[] fixedPair() throws Exception {
        AssistantAeadCodec.SessionKeys keys = AssistantAeadCodec.deriveAssistantSessionKeys(
                hex(K_PAIR), hex(CLIENT_NONCE), hex(SERVER_NONCE));
        byte[] prefixC2s = {0x01, 0x02, 0x03, 0x04};
        byte[] prefixS2c = {0x05, 0x06, 0x07, 0x08};
        AssistantAeadCodec.Session client = new AssistantAeadCodec.Session(
                "laptop-node_a", "c2s", "s2c",
                keys.kClientToServer, keys.kServerToClient, prefixC2s, prefixS2c);
        AssistantAeadCodec.Session server = new AssistantAeadCodec.Session(
                "laptop-node_a", "s2c", "c2s",
                keys.kServerToClient, keys.kClientToServer, prefixS2c, prefixC2s);
        return new AssistantAeadCodec.Session[] {client, server};
    }

    @Test
    public void decryptsCppReferenceVectorExactMatch() throws Exception {
        AssistantAeadCodec.SessionKeys keys = AssistantAeadCodec.deriveAssistantSessionKeys(
                hex(K_PAIR), hex(CLIENT_NONCE), hex(SERVER_NONCE));
        assertEquals(K_C2S, toHex(keys.kClientToServer));
        assertEquals(K_S2C, toHex(keys.kServerToClient));

        AssistantAeadCodec.Session[] sessions = fixedPair();
        AssistantAeadCodec.Session client = sessions[0];
        AssistantAeadCodec.Session server = sessions[1];

        // Java 加密产生的确定性密文必须与 C++ 固定向量逐字节一致。
        AssistantAeadCodec.EncryptedFrame enc =
                client.encryptFrame(PLAINTEXT.getBytes(StandardCharsets.UTF_8));
        assertEquals(1L, enc.seq);
        assertEquals(CIPHER_FRAME, toHex(enc.frame));

        // Java 解密 C++ 固定向量密文（AAD=direction|pairId|seq，nonce=prefix||be64(seq)）。
        byte[] plain = server.decryptFrame(1L, hex(CIPHER_FRAME));
        assertEquals(PLAINTEXT, new String(plain, StandardCharsets.UTF_8));
        assertEquals(1L, server.lastRxSeq());
        assertEquals(1L, client.lastTxSeq());

        // 会话密钥派生：salt = client_nonce || server_nonce，info 串与 C++ 完全一致。
        assertArrayEquals(hex(K_C2S), keys.kClientToServer);
        assertArrayEquals(hex(K_S2C), keys.kServerToClient);
    }

    @Test
    public void rejectsReplayedOrOutOfOrderSeq() throws Exception {
        AssistantAeadCodec.Session[] sessions = fixedPair();
        AssistantAeadCodec.Session client = sessions[0];
        AssistantAeadCodec.Session server = sessions[1];

        AssistantAeadCodec.EncryptedFrame f1 =
                client.encryptFrame("{\"n\":1}".getBytes(StandardCharsets.UTF_8));
        AssistantAeadCodec.EncryptedFrame f2 =
                client.encryptFrame("{\"n\":2}".getBytes(StandardCharsets.UTF_8));
        assertEquals(1L, f1.seq);
        assertEquals(2L, f2.seq);

        // seq=0 永不接受。
        assertThrows(AssistantAeadCodec.AeadException.class, () -> server.decryptFrame(0L, f1.frame));
        assertEquals(0L, server.lastRxSeq());

        // 正常 seq=1。
        assertEquals("{\"n\":1}", new String(server.decryptFrame(1L, f1.frame), StandardCharsets.UTF_8));
        assertEquals(1L, server.lastRxSeq());

        // 重放 seq=1 必失败且不推进接收序号。
        assertThrows(AssistantAeadCodec.AeadException.class, () -> server.decryptFrame(1L, f1.frame));
        assertEquals(1L, server.lastRxSeq());

        // seq=2 正常，随后旧序号（乱序/重放）失败。
        assertEquals("{\"n\":2}", new String(server.decryptFrame(2L, f2.frame), StandardCharsets.UTF_8));
        assertEquals(2L, server.lastRxSeq());
        assertThrows(AssistantAeadCodec.AeadException.class, () -> server.decryptFrame(1L, f1.frame));
        assertThrows(AssistantAeadCodec.AeadException.class, () -> server.decryptFrame(2L, f2.frame));
        assertEquals(2L, server.lastRxSeq());

        // 新加密帧的 nonce 随 seq 变化：同一明文两次加密密文不同。
        AssistantAeadCodec.EncryptedFrame a =
                client.encryptFrame("{\"same\":1}".getBytes(StandardCharsets.UTF_8));
        AssistantAeadCodec.EncryptedFrame b =
                client.encryptFrame("{\"same\":1}".getBytes(StandardCharsets.UTF_8));
        assertFalse(java.util.Arrays.equals(a.frame, b.frame));
        assertEquals(a.seq + 1, b.seq);
    }

    @Test
    public void rejectsTamperedCiphertext() throws Exception {
        AssistantAeadCodec.Session[] sessions = fixedPair();
        AssistantAeadCodec.Session client = sessions[0];
        AssistantAeadCodec.Session server = sessions[1];

        AssistantAeadCodec.EncryptedFrame f1 =
                client.encryptFrame("{\"secret\":\"v\"}".getBytes(StandardCharsets.UTF_8));

        // 篡改密文 1 bit：失败且不推进接收序号；原帧随后仍可成功解密。
        byte[] tamperedCipher = f1.frame.clone();
        tamperedCipher[0] ^= 0x01;
        assertThrows(AssistantAeadCodec.AeadException.class, () -> server.decryptFrame(1L, tamperedCipher));
        assertEquals(0L, server.lastRxSeq());
        assertThrows(AssistantAeadCodec.AeadException.class, () -> server.decryptFrame(1L,
                java.util.Arrays.copyOf(f1.frame, 15)));  // 短帧缺 tag
        assertEquals(0L, server.lastRxSeq());

        // 篡改 tag 末字节。
        byte[] tamperedTag = f1.frame.clone();
        tamperedTag[tamperedTag.length - 1] ^= 0x80;
        assertThrows(AssistantAeadCodec.AeadException.class, () -> server.decryptFrame(1L, tamperedTag));

        // AAD 篡改：pairId 不同的对端无法解密同一帧。
        AssistantAeadCodec.SessionKeys keys = AssistantAeadCodec.deriveAssistantSessionKeys(
                hex(K_PAIR), hex(CLIENT_NONCE), hex(SERVER_NONCE));
        byte[] prefixC2s = {0x01, 0x02, 0x03, 0x04};
        byte[] prefixS2c = {0x05, 0x06, 0x07, 0x08};
        AssistantAeadCodec.Session otherPairServer = new AssistantAeadCodec.Session(
                "laptop-node_b", "s2c", "c2s",
                keys.kServerToClient, keys.kClientToServer, prefixS2c, prefixC2s);
        assertThrows(AssistantAeadCodec.AeadException.class,
                () -> otherPairServer.decryptFrame(1L, f1.frame));

        // 原帧仍可通过（失败未推进 lastRxSeq）。
        assertEquals("{\"secret\":\"v\"}",
                new String(server.decryptFrame(1L, f1.frame), StandardCharsets.UTF_8));
        assertEquals(1L, server.lastRxSeq());
    }
}
