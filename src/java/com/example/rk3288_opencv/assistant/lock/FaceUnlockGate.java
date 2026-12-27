package com.example.rk3288_opencv.assistant.lock;

import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import java.util.HashSet;
import java.util.Set;

/**
 * 2A 人脸解锁门禁（A4-1，设计规格 §6.2）：
 * <ul>
 *   <li>锁屏默认停相机；{@link #openRecognitionWindow()} 开启约 10 秒识别窗口；</li>
 *   <li>仅 {@code authorizedUserIds} 白名单且相似度达到独立更高安全阈值才允许解锁；</li>
 *   <li>单次 10 秒窗口内未命中授权人最多只计 1 次失败（免疫 {@code ResultPublisher}
 *       每 1.2 秒连发 {@code AUTH_FAIL Unknown} 打满退避）；</li>
 *   <li>连续失败达 5 次触发单调时钟指数退避 15s → 30s → 60s → 300s；</li>
 *   <li>全程仅使用注入的 {@link ElapsedRealtimeClock}，零系统墙钟依赖。</li>
 * </ul>
 */
public final class FaceUnlockGate {

    public static final long DEFAULT_WINDOW_MS = 10_000L;
    public static final int DEFAULT_MAX_FAILURES = 5;
    public static final double DEFAULT_STRICT_THRESHOLD = 0.85;
    public static final long[] DEFAULT_BACKOFF_MS = {15_000L, 30_000L, 60_000L, 300_000L};

    public enum Decision {
        UNLOCK_ACCEPTED,
        REJECTED_NOT_AUTHORIZED,
        REJECTED_LOW_SCORE,
        REJECTED_AUTH_FAIL,
        FAILURE_ALREADY_COUNTED,
        REJECTED_OUTSIDE_WINDOW,
        REJECTED_BACKOFF,
    }

    private final ElapsedRealtimeClock clock;
    private final Set<String> authorizedUserIds;
    private final double strictThreshold;
    private final long windowMs;
    private final int maxFailures;
    private final long[] backoffMs;

    private boolean windowOpen;
    private long windowUntilElapsedMs;
    private boolean windowFailureCounted;
    private int consecutiveFailures;
    private int backoffLevel;
    private boolean backoffActive;
    private long backoffUntilElapsedMs;

    public FaceUnlockGate(ElapsedRealtimeClock clock, Set<String> authorizedUserIds, double strictThreshold) {
        this(clock, authorizedUserIds, strictThreshold, DEFAULT_WINDOW_MS, DEFAULT_MAX_FAILURES, DEFAULT_BACKOFF_MS);
    }

    public FaceUnlockGate(ElapsedRealtimeClock clock, Set<String> authorizedUserIds, double strictThreshold,
                          long windowMs, int maxFailures, long[] backoffMs) {
        if (clock == null) {
            throw new IllegalArgumentException("clock == null");
        }
        if (windowMs <= 0L || maxFailures <= 0 || backoffMs == null || backoffMs.length == 0) {
            throw new IllegalArgumentException("invalid_gate_config");
        }
        this.clock = clock;
        this.authorizedUserIds = authorizedUserIds == null
                ? new HashSet<String>() : new HashSet<String>(authorizedUserIds);
        this.strictThreshold = strictThreshold;
        this.windowMs = windowMs;
        this.maxFailures = maxFailures;
        this.backoffMs = backoffMs.clone();
    }

    /** 触摸/点击触发 10 秒识别窗口；退避期间拒绝开启。 */
    public synchronized boolean openRecognitionWindow() {
        long now = clock.elapsedRealtimeMs();
        refreshBackoff(now);
        if (backoffActive) {
            return false;
        }
        windowOpen = true;
        windowUntilElapsedMs = now + windowMs;
        windowFailureCounted = false;
        return true;
    }

    public synchronized void closeRecognitionWindow() {
        windowOpen = false;
        windowFailureCounted = false;
    }

    public synchronized boolean isWindowOpen() {
        return windowOpen && clock.elapsedRealtimeMs() < windowUntilElapsedMs;
    }

    /**
     * 处理一次相机识别事件（只读 {@code userId}、{@code score} 与 {@code isAuthFail}）。
     * 单次窗口内任何失败原因只计 1 次失败。
     */
    public synchronized Decision onRecognitionEvent(String userId, double score, boolean isAuthFail) {
        long now = clock.elapsedRealtimeMs();
        if (!windowOpen || now >= windowUntilElapsedMs) {
            windowOpen = false;
            return Decision.REJECTED_OUTSIDE_WINDOW;
        }
        refreshBackoff(now);
        if (backoffActive) {
            return Decision.REJECTED_BACKOFF;
        }
        if (isAuthFail) {
            return recordWindowFailure(now, Decision.REJECTED_AUTH_FAIL);
        }
        if (userId == null || userId.isEmpty() || !authorizedUserIds.contains(userId)) {
            // 白名单外的已识别人脸同样消耗一次失败额度，防止反复用陌生人脸绕过退避。
            return recordWindowFailure(now, Decision.REJECTED_NOT_AUTHORIZED);
        }
        if (!(score >= strictThreshold)) {
            return recordWindowFailure(now, Decision.REJECTED_LOW_SCORE);
        }
        // 授权白名单 + 达到独立严格阈值：解锁并重置全部计数/退避。
        windowOpen = false;
        windowFailureCounted = false;
        consecutiveFailures = 0;
        backoffLevel = 0;
        backoffActive = false;
        backoffUntilElapsedMs = 0L;
        return Decision.UNLOCK_ACCEPTED;
    }

    public synchronized boolean isBackoffActive() {
        refreshBackoff(clock.elapsedRealtimeMs());
        return backoffActive;
    }

    public synchronized long remainingBackoffMs() {
        long now = clock.elapsedRealtimeMs();
        refreshBackoff(now);
        if (!backoffActive) {
            return 0L;
        }
        long rem = backoffUntilElapsedMs - now;
        return rem > 0L ? rem : 0L;
    }

    public synchronized int consecutiveFailures() {
        return consecutiveFailures;
    }

    /** 是否配置了非空的授权白名单；为空时人脸解锁必须 fail-closed 判不可用。 */
    public synchronized boolean hasAuthorizedUsers() {
        return !authorizedUserIds.isEmpty();
    }

    /** 授权白名单只读副本；调用方修改副本不得反向影响门禁内部集合。 */
    public synchronized Set<String> authorizedUserIds() {
        return new HashSet<String>(authorizedUserIds);
    }

    public double strictThreshold() {
        return strictThreshold;
    }

    private Decision recordWindowFailure(long now, Decision rejectDecision) {
        if (windowFailureCounted) {
            return Decision.FAILURE_ALREADY_COUNTED;
        }
        windowFailureCounted = true;
        consecutiveFailures++;
        if (consecutiveFailures >= maxFailures) {
            int idx = Math.min(backoffLevel, backoffMs.length - 1);
            long duration = backoffMs[idx];
            backoffLevel++;
            backoffActive = true;
            backoffUntilElapsedMs = now + duration;
        }
        return rejectDecision;
    }

    private void refreshBackoff(long now) {
        if (backoffActive && now >= backoffUntilElapsedMs) {
            backoffActive = false;
        }
    }
}
