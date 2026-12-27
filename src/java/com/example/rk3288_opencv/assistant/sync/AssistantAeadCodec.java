package com.example.rk3288_opencv.assistant.sync;

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.MessageDigest;
import java.util.Arrays;
import javax.crypto.Cipher;
import javax.crypto.Mac;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

/**
 * 助手 AEAD 加密会话编解码（A3-2），与 C++ Task A1-2 {@code AssistantAeadSession} 字节级互通：
 * <ul>
 *   <li>HMAC-SHA256 / HKDF-SHA256（RFC 5869）/ AES-256-GCM（JCE {@code AES/GCM/NoPadding}）；</li>
 *   <li>nonce = txNoncePrefix4 || be64(seq)；AAD = direction + "|" + pairId + "|" + seq；</li>
 *   <li>frame = ciphertext || tag(16)；首帧 seq=1，接收侧严格单调 {@code seq > lastRxSeq}，
 *       重放/乱序/篡改均抛 {@link AeadException} 且不推进接收序号。</li>
 * </ul>
 */
public final class AssistantAeadCodec {

    public static final String INFO_CLIENT_TO_SERVER = "assistant-session-v1|client->server";
    public static final String INFO_SERVER_TO_CLIENT = "assistant-session-v1|server->client";
    public static final int TAG_LENGTH_BYTES = 16;
    public static final int NONCE_LENGTH_BYTES = 12;

    private AssistantAeadCodec() {}

    public static final class AeadException extends Exception {
        public AeadException(String message) {
            super(message);
        }

        public AeadException(String message, Throwable cause) {
            super(message, cause);
        }
    }

    public static final class SessionKeys {
        public final byte[] kClientToServer;
        public final byte[] kServerToClient;

        public SessionKeys(byte[] kClientToServer, byte[] kServerToClient) {
            this.kClientToServer = kClientToServer.clone();
            this.kServerToClient = kServerToClient.clone();
        }
    }

    public static final class EncryptedFrame {
        public final long seq;
        public final byte[] frame;  // ciphertext || tag(16)

        public EncryptedFrame(long seq, byte[] frame) {
            this.seq = seq;
            this.frame = frame;
        }
    }

    public static byte[] hmacSha256(byte[] key, byte[] msg) throws GeneralSecurityException {
        Mac mac = Mac.getInstance("HmacSHA256");
        // JCE SecretKeySpec 不接受空数组；[0] 与空 key 在 HMAC 块填充语义下等价（全零填充）。
        byte[] effectiveKey = (key == null || key.length == 0) ? new byte[] {0} : key;
        mac.init(new SecretKeySpec(effectiveKey, "HmacSHA256"));
        return mac.doFinal(msg == null ? new byte[0] : msg);
    }

    public static byte[] hkdfSha256(byte[] ikm, byte[] salt, String info, int outLen)
            throws GeneralSecurityException {
        if (outLen <= 0 || outLen > 255 * 32) {
            throw new IllegalArgumentException("invalid_hkdf_output_length");
        }
        byte[] saltBytes = (salt == null || salt.length == 0) ? new byte[32] : salt;
        byte[] prk = hmacSha256(saltBytes, ikm);
        byte[] infoBytes = info == null ? new byte[0] : info.getBytes(StandardCharsets.UTF_8);
        ByteArrayOutputStream okm = new ByteArrayOutputStream(outLen);
        byte[] prev = new byte[0];
        int counter = 1;
        while (okm.size() < outLen) {
            byte[] blockInput = new byte[prev.length + infoBytes.length + 1];
            System.arraycopy(prev, 0, blockInput, 0, prev.length);
            System.arraycopy(infoBytes, 0, blockInput, prev.length, infoBytes.length);
            blockInput[blockInput.length - 1] = (byte) counter;
            byte[] t = hmacSha256(prk, blockInput);
            int take = Math.min(32, outLen - okm.size());
            okm.write(t, 0, take);
            prev = t;
            counter++;
        }
        Arrays.fill(prk, (byte) 0);
        Arrays.fill(prev, (byte) 0);
        return okm.toByteArray();
    }

    public static SessionKeys deriveAssistantSessionKeys(byte[] pairKey32, byte[] clientNonce16,
                                                         byte[] serverNonce16) throws GeneralSecurityException {
        if (pairKey32 == null || pairKey32.length != 32) {
            throw new IllegalArgumentException("invalid_pair_key_length");
        }
        if (clientNonce16 == null || clientNonce16.length != 16 || serverNonce16 == null || serverNonce16.length != 16) {
            throw new IllegalArgumentException("invalid_nonce_length");
        }
        byte[] salt = new byte[32];
        System.arraycopy(clientNonce16, 0, salt, 0, 16);
        System.arraycopy(serverNonce16, 0, salt, 16, 16);
        byte[] kc2s = hkdfSha256(pairKey32, salt, INFO_CLIENT_TO_SERVER, 32);
        byte[] ks2c = hkdfSha256(pairKey32, salt, INFO_SERVER_TO_CLIENT, 32);
        return new SessionKeys(kc2s, ks2c);
    }

    public static byte[] aesGcmEncrypt(byte[] key32, byte[] nonce12, byte[] plain, byte[] aad)
            throws GeneralSecurityException {
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(key32, "AES"), new GCMParameterSpec(128, nonce12));
        if (aad != null && aad.length > 0) {
            cipher.updateAAD(aad);
        }
        return cipher.doFinal(plain == null ? new byte[0] : plain);
    }

    public static byte[] aesGcmDecrypt(byte[] key32, byte[] nonce12, byte[] cipherAndTag, byte[] aad)
            throws GeneralSecurityException {
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.DECRYPT_MODE, new SecretKeySpec(key32, "AES"), new GCMParameterSpec(128, nonce12));
        if (aad != null && aad.length > 0) {
            cipher.updateAAD(aad);
        }
        return cipher.doFinal(cipherAndTag);
    }

    /** 帧级 AEAD 会话：严格单调 64 位帧序号，首帧 seq=1。 */
    public static final class Session {
        private final String pairId;
        private final String txDirection;
        private final String rxDirection;
        private final byte[] txKey;
        private final byte[] rxKey;
        private final byte[] txNoncePrefix;
        private final byte[] rxNoncePrefix;
        private long lastTxSeq = 0L;
        private long lastRxSeq = 0L;

        public Session(String pairId, String txDirection, String rxDirection,
                       byte[] txKey32, byte[] rxKey32,
                       byte[] txNoncePrefix4, byte[] rxNoncePrefix4) {
            if (pairId == null || txDirection == null || rxDirection == null) {
                throw new IllegalArgumentException("null session parameter");
            }
            if (txKey32 == null || txKey32.length != 32 || rxKey32 == null || rxKey32.length != 32) {
                throw new IllegalArgumentException("invalid key length (need 32 bytes)");
            }
            if (txNoncePrefix4 == null || txNoncePrefix4.length != 4
                    || rxNoncePrefix4 == null || rxNoncePrefix4.length != 4) {
                throw new IllegalArgumentException("invalid nonce prefix length (need 4 bytes)");
            }
            this.pairId = pairId;
            this.txDirection = txDirection;
            this.rxDirection = rxDirection;
            this.txKey = txKey32.clone();
            this.rxKey = rxKey32.clone();
            this.txNoncePrefix = txNoncePrefix4.clone();
            this.rxNoncePrefix = rxNoncePrefix4.clone();
        }

        public synchronized EncryptedFrame encryptFrame(byte[] plainJson) throws AeadException {
            if (lastTxSeq == Long.MAX_VALUE) {
                throw new AeadException("tx_sequence_exhausted");
            }
            final long seq = lastTxSeq + 1L;
            final byte[] nonce = buildNonce(txNoncePrefix, seq);
            final byte[] aad = (txDirection + "|" + pairId + "|" + seq).getBytes(StandardCharsets.UTF_8);
            try {
                byte[] frame = aesGcmEncrypt(txKey, nonce, plainJson, aad);
                lastTxSeq = seq;
                return new EncryptedFrame(seq, frame);
            } catch (GeneralSecurityException e) {
                throw new AeadException("encrypt_failed", e);
            }
        }

        public synchronized byte[] decryptFrame(long seq, byte[] cipherFrame) throws AeadException {
            if (seq <= 0L || seq <= lastRxSeq) {
                throw new AeadException("replay_or_out_of_order");
            }
            if (cipherFrame == null || cipherFrame.length < TAG_LENGTH_BYTES) {
                throw new AeadException("frame_too_short");
            }
            final byte[] nonce = buildNonce(rxNoncePrefix, seq);
            final byte[] aad = (rxDirection + "|" + pairId + "|" + seq).getBytes(StandardCharsets.UTF_8);
            try {
                byte[] plain = aesGcmDecrypt(rxKey, nonce, cipherFrame, aad);
                lastRxSeq = seq;
                return plain;
            } catch (GeneralSecurityException e) {
                throw new AeadException("authentication_failed", e);
            }
        }

        public synchronized long lastTxSeq() {
            return lastTxSeq;
        }

        public synchronized long lastRxSeq() {
            return lastRxSeq;
        }

        private static byte[] buildNonce(byte[] prefix4, long seq) {
            byte[] nonce = new byte[NONCE_LENGTH_BYTES];
            System.arraycopy(prefix4, 0, nonce, 0, 4);
            for (int i = 0; i < 8; i++) {
                nonce[4 + i] = (byte) ((seq >>> ((7 - i) * 8)) & 0xFFL);
            }
            return nonce;
        }
    }

    static byte[] sha1(byte[] data) throws GeneralSecurityException {
        return MessageDigest.getInstance("SHA-1").digest(data);
    }
}
