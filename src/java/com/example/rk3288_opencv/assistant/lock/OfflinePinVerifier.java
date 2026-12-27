package com.example.rk3288_opencv.assistant.lock;

import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import java.nio.ByteBuffer;
import java.nio.CharBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.CharsetEncoder;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.util.Arrays;
import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

/**
 * 双级离线慢哈希 PIN 校验器（A4-1，设计规格 §6.2）：
 * <ul>
 *   <li>常规离线 PIN 与最终保底离线 PIN 各自持有独立慢哈希信封
 *       （PBKDF2-HMAC-SHA256，迭代轮数硬底线 210,000，参数随信封编码）；</li>
 *   <li>两通道各自维护独立失败计数与单调时钟指数退避；常规通道退避期间保底 PIN 仍可用；</li>
 *   <li>输入 {@code char[]} 与派生中间缓冲在用后清零，比对为常量时间；</li>
 *   <li>保底 PIN 每次使用均写入审计事件；全程零系统墙钟依赖。</li>
 * </ul>
 */
public final class OfflinePinVerifier {

    public static final int MIN_PBKDF2_ITERATIONS = 210_000;
    public static final String KDF_PBKDF2_HMAC_SHA256 = "pbkdf2-hmac-sha256";
    public static final int SALT_LENGTH_BYTES = 16;
    public static final int HASH_LENGTH_BYTES = 32;
    public static final int DEFAULT_MAX_FAILURES = 5;

    public static final long[] DEFAULT_REGULAR_BACKOFF_MS = {15_000L, 30_000L, 60_000L, 300_000L};
    public static final long[] DEFAULT_EMERGENCY_BACKOFF_MS = {60_000L, 120_000L, 300_000L, 600_000L};

    public static final String EVENT_REGULAR_PIN_ACCEPTED = "regular_pin_accepted";
    public static final String EVENT_REGULAR_PIN_REJECTED = "regular_pin_rejected";
    public static final String EVENT_EMERGENCY_PIN_ACCEPTED = "emergency_pin_accepted";
    public static final String EVENT_EMERGENCY_PIN_REJECTED = "emergency_pin_rejected";
    public static final String EVENT_EMERGENCY_PIN_BACKOFF = "emergency_pin_backoff";
    public static final String EVENT_STATE_CORRUPT = "state_corrupt";

    public static final String REASON_OK = "ok";
    public static final String REASON_INVALID_PIN = "invalid_pin";
    public static final String REASON_BACKOFF_ACTIVE = "backoff_active";
    public static final String REASON_NOT_CONFIGURED = "not_configured";

    /** 审计事件接收口（本地日志 + 回传笔记本由上层实现）；可为 null。 */
    public interface AuditSink {
        void onAudit(String event, String detail);
    }

    /** 失败计数/退避状态持久化口：只存计数与单调时钟退避锚点，绝不保存 PIN 或信封秘密。 */
    public interface StatePersistence {
        String loadState();

        void saveState(String state);
    }

    /** 包级慢哈希注入缝：默认走静态 PBKDF2 实现，单测可注入阻塞实现验证锁外计算。 */
    interface KdfRunner {
        byte[] derive(byte[] password, byte[] salt, int iterations, int dkLen)
                throws GeneralSecurityException;
    }

    /** 双级 PIN 派生信封（字段与 C++ {@code PinKdfEnvelope} 及配对脚本 JSON 对齐）。 */
    public static final class PinEnvelope {
        public final long version;
        public final String kdf;
        public final int iterations;
        public final byte[] salt;
        public final byte[] hash;
        public final boolean isEmergency;

        public PinEnvelope(long version, String kdf, int iterations,
                           byte[] salt, byte[] hash, boolean isEmergency) {
            if (!KDF_PBKDF2_HMAC_SHA256.equals(kdf)) {
                throw new IllegalArgumentException("unsupported_kdf");
            }
            if (iterations < MIN_PBKDF2_ITERATIONS) {
                throw new IllegalArgumentException("iterations_below_minimum");
            }
            if (salt == null || salt.length != SALT_LENGTH_BYTES) {
                throw new IllegalArgumentException("invalid_salt_length");
            }
            if (hash == null || hash.length != HASH_LENGTH_BYTES) {
                throw new IllegalArgumentException("invalid_hash_length");
            }
            this.version = version;
            this.kdf = kdf;
            this.iterations = iterations;
            this.salt = salt.clone();
            this.hash = hash.clone();
            this.isEmergency = isEmergency;
        }

        public static PinEnvelope fromBase64(long version, String kdf, int iterations,
                                             String saltB64, String hashB64, boolean isEmergency) {
            return new PinEnvelope(version, kdf, iterations,
                    decodeBase64(saltB64), decodeBase64(hashB64), isEmergency);
        }

        /** 用给定盐与轮数派生新信封（仅用于初始化/测试；明文 PIN 不落盘）。 */
        public static PinEnvelope derive(char[] pin, long version, boolean isEmergency,
                                         byte[] salt, int iterations) {
            if (iterations < MIN_PBKDF2_ITERATIONS) {
                throw new IllegalArgumentException("iterations_below_minimum");
            }
            if (salt == null || salt.length != SALT_LENGTH_BYTES) {
                throw new IllegalArgumentException("invalid_salt_length");
            }
            byte[] password = null;
            byte[] derived = null;
            try {
                password = charArrayToUtf8(pin);
                derived = pbkdf2HmacSha256(password, salt, iterations, HASH_LENGTH_BYTES);
                return new PinEnvelope(version, KDF_PBKDF2_HMAC_SHA256, iterations, salt, derived, isEmergency);
            } catch (GeneralSecurityException e) {
                throw new IllegalStateException("pbkdf2_failed", e);
            } catch (CharacterCodingException e) {
                throw new IllegalStateException("utf8_encode_failed", e);
            } finally {
                wipe(password);
                wipe(derived);
            }
        }
    }

    /** 校验结果；{@code remainingBackoffMs} 仅在 {@code backoffActive} 时有意义。 */
    public static final class VerifyResult {
        public final boolean accepted;
        public final boolean backoffActive;
        public final long remainingBackoffMs;
        public final boolean auditEmitted;
        public final String reason;

        VerifyResult(boolean accepted, boolean backoffActive, long remainingBackoffMs,
                     boolean auditEmitted, String reason) {
            this.accepted = accepted;
            this.backoffActive = backoffActive;
            this.remainingBackoffMs = remainingBackoffMs;
            this.auditEmitted = auditEmitted;
            this.reason = reason;
        }
    }

    private static final class ChannelState {
        int consecutiveFailures;
        int backoffLevel;
        boolean backoffActive;
        long backoffUntilElapsedMs;

        void reset() {
            consecutiveFailures = 0;
            backoffLevel = 0;
            backoffActive = false;
            backoffUntilElapsedMs = 0L;
        }
    }

    private static final KdfRunner DEFAULT_KDF_RUNNER = new KdfRunner() {
        @Override
        public byte[] derive(byte[] password, byte[] salt, int iterations, int dkLen)
                throws GeneralSecurityException {
            return pbkdf2HmacSha256(password, salt, iterations, dkLen);
        }
    };

    private final ElapsedRealtimeClock clock;
    private final AuditSink auditSink;
    private final long[] regularBackoffMs;
    private final long[] emergencyBackoffMs;
    private final int maxFailures;
    private final StatePersistence persistence;
    // 共享状态只用短临界区锁保护；PBKDF2 慢计算在 stateLock 之外执行，
    // 只读查询不会被正在运行的 KDF 阻塞。
    private final Object stateLock = new Object();
    private final Object regularVerifyLock = new Object();
    private final Object emergencyVerifyLock = new Object();
    private volatile KdfRunner kdfRunner = DEFAULT_KDF_RUNNER;
    private final ChannelState regularState = new ChannelState();
    private final ChannelState emergencyState = new ChannelState();
    private PinEnvelope regularEnvelope;
    private final PinEnvelope emergencyEnvelope;

    public OfflinePinVerifier(ElapsedRealtimeClock clock, PinEnvelope regularEnvelope,
                              PinEnvelope emergencyEnvelope, AuditSink auditSink) {
        this(clock, regularEnvelope, emergencyEnvelope, auditSink, null);
    }

    public OfflinePinVerifier(ElapsedRealtimeClock clock, PinEnvelope regularEnvelope,
                              PinEnvelope emergencyEnvelope, AuditSink auditSink,
                              StatePersistence persistence) {
        if (clock == null) {
            throw new IllegalArgumentException("clock == null");
        }
        this.clock = clock;
        this.regularEnvelope = regularEnvelope;
        this.emergencyEnvelope = emergencyEnvelope;
        this.auditSink = auditSink;
        this.maxFailures = DEFAULT_MAX_FAILURES;
        this.regularBackoffMs = DEFAULT_REGULAR_BACKOFF_MS.clone();
        this.emergencyBackoffMs = DEFAULT_EMERGENCY_BACKOFF_MS.clone();
        this.persistence = persistence;
        restorePersistedState();
    }

    /** 仅测试用：替换慢哈希实现。 */
    void setKdfRunnerForTesting(KdfRunner runner) {
        this.kdfRunner = runner == null ? DEFAULT_KDF_RUNNER : runner;
    }

    /**
     * 笔记本下发更高 {@code pin_version} 的常规信封时立即覆盖并重置常规通道计数；
     * 旧版本或同一版本被忽略。保底信封不随之覆盖。
     */
    public boolean updateRegularEnvelope(PinEnvelope envelope) {
        if (envelope == null || envelope.isEmergency) {
            return false;
        }
        String snapshot;
        synchronized (regularVerifyLock) {
            synchronized (stateLock) {
                if (regularEnvelope != null && envelope.version <= regularEnvelope.version) {
                    return false;
                }
                regularEnvelope = envelope;
                regularState.reset();
                snapshot = snapshotStateLocked();
            }
        }
        persist(snapshot);
        return true;
    }

    public VerifyResult verifyRegularPin(char[] pin) {
        return verify(pin, false);
    }

    public VerifyResult verifyEmergencyFallbackPin(char[] pin) {
        return verify(pin, true);
    }

    public int regularConsecutiveFailures() {
        synchronized (stateLock) {
            return regularState.consecutiveFailures;
        }
    }

    public int emergencyConsecutiveFailures() {
        synchronized (stateLock) {
            return emergencyState.consecutiveFailures;
        }
    }

    public boolean isRegularBackoffActive() {
        String snapshot;
        boolean active;
        synchronized (stateLock) {
            long now = clock.elapsedRealtimeMs();
            snapshot = refreshBackoff(regularState, now) ? snapshotStateLocked() : null;
            active = regularState.backoffActive;
        }
        persist(snapshot);
        return active;
    }

    public boolean isEmergencyBackoffActive() {
        String snapshot;
        boolean active;
        synchronized (stateLock) {
            long now = clock.elapsedRealtimeMs();
            snapshot = refreshBackoff(emergencyState, now) ? snapshotStateLocked() : null;
            active = emergencyState.backoffActive;
        }
        persist(snapshot);
        return active;
    }

    public long regularRemainingBackoffMs() {
        long now = clock.elapsedRealtimeMs();
        String snapshot;
        long rem;
        synchronized (stateLock) {
            snapshot = refreshBackoff(regularState, now) ? snapshotStateLocked() : null;
            rem = remaining(regularState, now);
        }
        persist(snapshot);
        return rem;
    }

    public long emergencyRemainingBackoffMs() {
        long now = clock.elapsedRealtimeMs();
        String snapshot;
        long rem;
        synchronized (stateLock) {
            snapshot = refreshBackoff(emergencyState, now) ? snapshotStateLocked() : null;
            rem = remaining(emergencyState, now);
        }
        persist(snapshot);
        return rem;
    }

    private VerifyResult verify(char[] pin, boolean emergency) {
        char[] input = pin == null ? new char[0] : pin;
        Object channelLock = emergency ? emergencyVerifyLock : regularVerifyLock;
        try {
            synchronized (channelLock) {
                PinEnvelope envelope;
                long now;
                boolean backoffActive = false;
                long remainingBackoff = 0L;
                String expiredSnapshot = null;
                synchronized (stateLock) {
                    envelope = emergency ? emergencyEnvelope : regularEnvelope;
                    if (envelope == null) {
                        now = 0L;
                    } else {
                        ChannelState state = emergency ? emergencyState : regularState;
                        now = clock.elapsedRealtimeMs();
                        if (refreshBackoff(state, now)) {
                            expiredSnapshot = snapshotStateLocked();
                        }
                        if (state.backoffActive) {
                            backoffActive = true;
                            remainingBackoff = remaining(state, now);
                        }
                    }
                }
                persist(expiredSnapshot);

                if (envelope == null) {
                    boolean audit = false;
                    if (emergency) {
                        audit = emitAudit(EVENT_EMERGENCY_PIN_REJECTED, REASON_NOT_CONFIGURED);
                    }
                    return new VerifyResult(false, false, 0L, audit, REASON_NOT_CONFIGURED);
                }
                if (backoffActive) {
                    boolean audit = false;
                    if (emergency) {
                        audit = emitAudit(EVENT_EMERGENCY_PIN_BACKOFF,
                                "remaining_ms=" + remainingBackoff);
                    }
                    return new VerifyResult(false, true, remainingBackoff, audit, REASON_BACKOFF_ACTIVE);
                }

                // UTF-8 编码与 PBKDF2 慢计算均在 stateLock 外执行，避免阻塞只读状态查询。
                byte[] password = null;
                byte[] derived = null;
                boolean matched;
                try {
                    password = charArrayToUtf8(input);
                    derived = kdfRunner.derive(password, envelope.salt, envelope.iterations,
                            HASH_LENGTH_BYTES);
                    matched = constantTimeEquals(derived, envelope.hash);
                } catch (GeneralSecurityException | CharacterCodingException e) {
                    matched = false;
                } finally {
                    wipe(password);
                    wipe(derived);
                }

                boolean accepted = false;
                boolean triggeredBackoff = false;
                long backoffDuration = 0L;
                int failuresAfter;
                String snapshot;
                synchronized (stateLock) {
                    ChannelState state = emergency ? emergencyState : regularState;
                    if (matched) {
                        state.reset();
                        accepted = true;
                        failuresAfter = 0;
                    } else {
                        state.consecutiveFailures++;
                        failuresAfter = state.consecutiveFailures;
                        if (state.consecutiveFailures >= maxFailures) {
                            long[] backoffSchedule = emergency ? emergencyBackoffMs : regularBackoffMs;
                            int idx = Math.min(state.backoffLevel, backoffSchedule.length - 1);
                            long duration = backoffSchedule[idx];
                            state.backoffLevel++;
                            state.backoffActive = true;
                            state.backoffUntilElapsedMs = now + duration;
                            triggeredBackoff = true;
                            backoffDuration = duration;
                        }
                    }
                    snapshot = snapshotStateLocked();
                }
                persist(snapshot);

                boolean auditEmitted = false;
                if (accepted) {
                    if (emergency) {
                        auditEmitted = emitAudit(EVENT_EMERGENCY_PIN_ACCEPTED,
                                "version=" + envelope.version);
                    }
                    return new VerifyResult(true, false, 0L, auditEmitted, REASON_OK);
                }
                if (triggeredBackoff) {
                    if (emergency) {
                        auditEmitted = emitAudit(EVENT_EMERGENCY_PIN_REJECTED,
                                "reason=" + REASON_BACKOFF_ACTIVE + ",remaining_ms=" + backoffDuration);
                    }
                    return new VerifyResult(false, true, backoffDuration, auditEmitted, REASON_INVALID_PIN);
                }
                if (emergency) {
                    auditEmitted = emitAudit(EVENT_EMERGENCY_PIN_REJECTED,
                            "reason=" + REASON_INVALID_PIN + ",failures=" + failuresAfter);
                }
                return new VerifyResult(false, false, 0L, auditEmitted, REASON_INVALID_PIN);
            }
        } finally {
            Arrays.fill(input, '\0');
        }
    }

    /** 退避到期返回 true，提示调用方持久化状态变化。 */
    private static boolean refreshBackoff(ChannelState state, long now) {
        if (state.backoffActive && now >= state.backoffUntilElapsedMs) {
            state.backoffActive = false;
            return true;
        }
        return false;
    }

    private static long remaining(ChannelState state, long now) {
        if (!state.backoffActive) {
            return 0L;
        }
        long rem = state.backoffUntilElapsedMs - now;
        return rem > 0L ? rem : 0L;
    }

    /** 构造状态快照（调用方必须持有 stateLock）；格式 v1 十字段以 | 分隔。 */
    private String snapshotStateLocked() {
        long now = clock.elapsedRealtimeMs();
        return "v1|" + now
                + "|" + regularState.consecutiveFailures
                + "|" + regularState.backoffLevel
                + "|" + (regularState.backoffActive ? 1 : 0)
                + "|" + remaining(regularState, now)
                + "|" + emergencyState.consecutiveFailures
                + "|" + emergencyState.backoffLevel
                + "|" + (emergencyState.backoffActive ? 1 : 0)
                + "|" + remaining(emergencyState, now);
    }

    private void persist(String snapshot) {
        if (persistence == null || snapshot == null) {
            return;
        }
        try {
            persistence.saveState(snapshot);
        } catch (RuntimeException ignored) {
            // 持久化失败不得让 PIN 校验流程抛异常。
        }
    }

    private void restorePersistedState() {
        if (persistence == null) {
            return;
        }
        String raw;
        try {
            raw = persistence.loadState();
        } catch (RuntimeException e) {
            // 持久化读取本身失败也按损坏状态 fail-closed，不能让计数/退避被静默清零。
            applyCorruptStateFailClosed();
            return;
        }
        if (raw == null || raw.isEmpty()) {
            // 空/null 视为首次启动尚无持久化状态。
            return;
        }
        String[] parts = raw.split("\\|", -1);
        if (parts.length != 10 || !"v1".equals(parts[0])) {
            applyCorruptStateFailClosed();
            return;
        }
        try {
            long savedElapsedMs = Long.parseLong(parts[1]);
            if (savedElapsedMs < 0L) {
                throw new NumberFormatException("negative_anchor");
            }
            long now = clock.elapsedRealtimeMs();
            restoreChannel(regularState, parts[2], parts[3], parts[4], parts[5], savedElapsedMs, now);
            restoreChannel(emergencyState, parts[6], parts[7], parts[8], parts[9], savedElapsedMs, now);
        } catch (NumberFormatException malformed) {
            applyCorruptStateFailClosed();
        }
    }

    /**
     * 持久化串存在但损坏/版本不支持：fail-closed，两通道分别进入首级保守退避
     * （常规 15s、保底 60s，从当前单调时钟起算），失败计数按 maxFailures 保守处理，
     * 回写修复后状态且只记审计事件不打印原始串。
     */
    private void applyCorruptStateFailClosed() {
        long now = clock.elapsedRealtimeMs();
        applyConservativeBackoff(regularState, regularBackoffMs[0], now);
        applyConservativeBackoff(emergencyState, emergencyBackoffMs[0], now);
        String repaired = snapshotStateLocked();
        emitAudit(EVENT_STATE_CORRUPT, "reason=invalid_persisted_state");
        persist(repaired);
    }

    private void applyConservativeBackoff(ChannelState state, long durationMs, long now) {
        state.consecutiveFailures = maxFailures;
        state.backoffLevel = 1;
        state.backoffActive = true;
        state.backoffUntilElapsedMs = now + durationMs;
    }

    /**
     * 恢复单通道状态：同一开机周期内按 elapsedRealtime 锚点扣减剩余退避；
     * 设备重启导致 elapsedRealtime 归零（now < savedElapsedMs）时保留失败计数/级别，
     * 并从新的 now 重新计时保存的剩余退避毫秒。
     */
    private static void restoreChannel(ChannelState state, String failuresField, String levelField,
                                       String activeField, String remainingField,
                                       long savedElapsedMs, long now) {
        int failures = Integer.parseInt(failuresField);
        int level = Integer.parseInt(levelField);
        int activeFlag = Integer.parseInt(activeField);
        long savedRemaining = Long.parseLong(remainingField);
        if (failures < 0 || level < 0 || savedRemaining < 0L
                || (activeFlag != 0 && activeFlag != 1)) {
            throw new NumberFormatException("invalid_field");
        }
        state.consecutiveFailures = failures;
        state.backoffLevel = level;
        if (activeFlag == 0 || savedRemaining <= 0L) {
            state.backoffActive = false;
            state.backoffUntilElapsedMs = 0L;
            return;
        }
        long effectiveRemaining = savedRemaining;
        if (now >= savedElapsedMs) {
            effectiveRemaining = savedRemaining - (now - savedElapsedMs);
        }
        if (effectiveRemaining > 0L) {
            state.backoffActive = true;
            state.backoffUntilElapsedMs = now + effectiveRemaining;
        } else {
            state.backoffActive = false;
            state.backoffUntilElapsedMs = 0L;
        }
    }

    private boolean emitAudit(String event, String detail) {
        if (auditSink == null) {
            return false;
        }
        auditSink.onAudit(event, detail);
        return true;
    }

    /** PBKDF2-HMAC-SHA256（RFC 2898）：纯 JCE Mac 实现，兼容 Android API 21+。 */
    static byte[] pbkdf2HmacSha256(byte[] password, byte[] salt, int iterations, int dkLen)
            throws GeneralSecurityException {
        if (iterations < MIN_PBKDF2_ITERATIONS) {
            throw new IllegalArgumentException("iterations_below_minimum");
        }
        if (dkLen <= 0) {
            throw new IllegalArgumentException("invalid_dk_len");
        }
        byte[] key = (password == null || password.length == 0) ? new byte[] {0} : password;
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(key, "HmacSHA256"));
        final int hLen = HASH_LENGTH_BYTES;
        int blocks = (dkLen + hLen - 1) / hLen;
        byte[] out = new byte[dkLen];
        for (int block = 1; block <= blocks; block++) {
            byte[] input = new byte[salt.length + 4];
            System.arraycopy(salt, 0, input, 0, salt.length);
            input[salt.length] = (byte) (block >>> 24);
            input[salt.length + 1] = (byte) (block >>> 16);
            input[salt.length + 2] = (byte) (block >>> 8);
            input[salt.length + 3] = (byte) block;
            byte[] u = mac.doFinal(input);
            byte[] t = u.clone();
            for (int i = 1; i < iterations; i++) {
                u = mac.doFinal(u);
                for (int j = 0; j < hLen; j++) {
                    t[j] ^= u[j];
                }
            }
            int offset = (block - 1) * hLen;
            int take = Math.min(hLen, dkLen - offset);
            System.arraycopy(t, 0, out, offset, take);
            Arrays.fill(u, (byte) 0);
            Arrays.fill(t, (byte) 0);
        }
        return out;
    }

    private static boolean constantTimeEquals(byte[] a, byte[] b) {
        if (a == null || b == null || a.length != b.length) {
            return false;
        }
        int diff = 0;
        for (int i = 0; i < a.length; i++) {
            diff |= a[i] ^ b[i];
        }
        return diff == 0;
    }

    private static byte[] charArrayToUtf8(char[] chars) throws CharacterCodingException {
        if (chars == null || chars.length == 0) {
            return new byte[0];
        }
        CharsetEncoder encoder = StandardCharsets.UTF_8.newEncoder()
                .onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT);
        ByteBuffer bb = encoder.encode(CharBuffer.wrap(chars));
        byte[] out = new byte[bb.remaining()];
        bb.get(out);
        return out;
    }

    private static void wipe(byte[] data) {
        if (data != null) {
            Arrays.fill(data, (byte) 0);
        }
    }

    /** 标准 Base64 解码（不依赖 API 26+ java.util.Base64 / android.util.Base64）。 */
    static byte[] decodeBase64(String b64) {
        if (b64 == null) {
            throw new IllegalArgumentException("invalid_base64");
        }
        StringBuilder cleaned = new StringBuilder(b64.length());
        for (int i = 0; i < b64.length(); i++) {
            char c = b64.charAt(i);
            if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
                continue;
            }
            cleaned.append(c);
        }
        int len = cleaned.length();
        if (len == 0 || (len % 4) != 0) {
            throw new IllegalArgumentException("invalid_base64");
        }
        int padding = 0;
        if (cleaned.charAt(len - 1) == '=') padding++;
        if (cleaned.charAt(len - 2) == '=') padding++;
        byte[] out = new byte[(len / 4) * 3 - padding];
        int outIdx = 0;
        for (int i = 0; i < len; i += 4) {
            int n = 0;
            for (int j = 0; j < 4; j++) {
                char c = cleaned.charAt(i + j);
                int v;
                if (c >= 'A' && c <= 'Z') v = c - 'A';
                else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
                else if (c >= '0' && c <= '9') v = c - '0' + 52;
                else if (c == '+') v = 62;
                else if (c == '/') v = 63;
                else if (c == '=') v = 0;
                else throw new IllegalArgumentException("invalid_base64");
                n = (n << 6) | v;
            }
            if (outIdx < out.length) out[outIdx++] = (byte) (n >>> 16);
            if (outIdx < out.length) out[outIdx++] = (byte) (n >>> 8);
            if (outIdx < out.length) out[outIdx++] = (byte) n;
        }
        return out;
    }
}
