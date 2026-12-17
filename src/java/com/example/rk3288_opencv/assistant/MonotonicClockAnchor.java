package com.example.rk3288_opencv.assistant;

/**
 * 应用内单调时钟锚点（A3-1，设计规格 §5.1）。
 *
 * <p>显示时间 = anchorUtcMs + (elapsedRealtimeMs - anchorElapsedMs)，只由注入的
 * {@link ElapsedRealtimeClock} 推进，不依赖系统墙钟；系统时间回退不影响走字。
 * 锚点来源优先级：{@link Source#LAPTOP} 权威，邻机中继 {@link Source#PEER_ESTIMATED}
 * 仅在当前没有有效 LAPTOP 锚点时采纳；两者都没有时为 {@link Source#UNCALIBRATED}，
 * 此时不得据此计算公历日期/黄历。
 */
public final class MonotonicClockAnchor {

    public enum Source {
        LAPTOP,
        PEER_ESTIMATED,
        UNCALIBRATED,
    }

    /** 有效公历日期的下限：2000-01-01T00:00:00Z。 */
    static final long MIN_VALID_CALENDAR_UTC_MS = 946_684_800_000L;

    private final ElapsedRealtimeClock clock;
    private boolean hasAnchor = false;
    private long anchorUtcMs = 0L;
    private long anchorElapsedMs = 0L;
    private Source source = Source.UNCALIBRATED;

    public MonotonicClockAnchor(ElapsedRealtimeClock clock) {
        if (clock == null) {
            throw new IllegalArgumentException("clock == null");
        }
        this.clock = clock;
    }

    /** 笔记本权威锚点：总是采纳并覆盖（含覆盖邻机估算）。非正值输入被忽略。 */
    public synchronized void updateFromLaptop(long utcMs) {
        if (utcMs <= 0L) {
            return;
        }
        anchorUtcMs = utcMs;
        anchorElapsedMs = clock.elapsedRealtimeMs();
        source = Source.LAPTOP;
        hasAnchor = true;
    }

    /**
     * 邻机中继锚点：仅当当前不是有效 LAPTOP 锚点时采纳。
     *
     * @return 是否采纳
     */
    public synchronized boolean updateFromPeer(long utcMs) {
        if (utcMs <= 0L) {
            return false;
        }
        if (hasAnchor && source == Source.LAPTOP) {
            return false;
        }
        anchorUtcMs = utcMs;
        anchorElapsedMs = clock.elapsedRealtimeMs();
        source = Source.PEER_ESTIMATED;
        hasAnchor = true;
        return true;
    }

    /** 当前显示用 UTC 毫秒；无锚点返回 0。 */
    public synchronized long currentDisplayUtcMs() {
        if (!hasAnchor) {
            return 0L;
        }
        long delta = clock.elapsedRealtimeMs() - anchorElapsedMs;
        if (delta < 0L) {
            delta = 0L;
        }
        return anchorUtcMs + delta;
    }

    public synchronized Source getSource() {
        return source;
    }

    /** 是否具备可用于公历/黄历计算的有效日期（已校准且显示时间不早于 2000-01-01）。 */
    public synchronized boolean hasValidCalendarDate() {
        if (!hasAnchor || source == Source.UNCALIBRATED) {
            return false;
        }
        return currentDisplayUtcMs() >= MIN_VALID_CALENDAR_UTC_MS;
    }
}
