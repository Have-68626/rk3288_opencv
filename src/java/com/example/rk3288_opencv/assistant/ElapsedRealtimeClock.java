package com.example.rk3288_opencv.assistant;

import android.os.SystemClock;

/**
 * 单调时钟接口（A3-1）：生产使用 {@link SystemClock#elapsedRealtime()}，测试注入假时钟。
 * 零墙钟：系统时间回退（如纽扣电池耗尽）不影响任何基于本时钟的计时与锚点推进。
 */
public interface ElapsedRealtimeClock {

    /** 自设备开机起经过的毫秒数（单调递增，休眠时也继续计时）。 */
    long elapsedRealtimeMs();

    /** 生产实现：委托 Android SystemClock.elapsedRealtime()。 */
    static ElapsedRealtimeClock system() {
        return SystemClock::elapsedRealtime;
    }
}
