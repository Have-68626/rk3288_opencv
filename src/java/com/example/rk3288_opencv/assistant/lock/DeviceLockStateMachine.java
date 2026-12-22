package com.example.rk3288_opencv.assistant.lock;

import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import java.util.HashSet;
import java.util.Set;

/**
 * D11 设备锁状态机（A4-1，设计规格 §6.2）：
 * <ul>
 *   <li>解锁进入助手/后台即通知停采（零后台推理占用）；</li>
 *   <li>无操作计时默认 5 分钟，全部由注入的 {@link ElapsedRealtimeClock} 驱动；</li>
 *   <li>距超时前最后 15 秒通过 {@link CameraWakeCallback} 唤醒相机复核一次机主是否在座：
 *       命中则重置计时并立即停采，未命中或超时立刻回锁；</li>
 *   <li>白名单投屏应用（默认 {@code spacedesk}）前台时暂停计时且不唤醒相机；</li>
 *   <li>远程锁屏指令在任何状态下立即强制锁定。</li>
 * </ul>
 */
public final class DeviceLockStateMachine {

    public static final long DEFAULT_IDLE_TIMEOUT_MS = 5L * 60_000L;
    public static final long DEFAULT_PRE_TIMEOUT_MS = 15_000L;

    /** 相机控制回调：停采通知与超时前 15 秒在座复核（返回是否授权机主在座）。 */
    public interface CameraWakeCallback {
        void onStopCamera();

        boolean onPresenceCheck();
    }

    private final ElapsedRealtimeClock clock;
    private final CameraWakeCallback cameraCallback;
    private final Set<String> mirrorWhitelistPackages;
    private final long idleTimeoutMs;
    private final long preTimeoutMs;

    private DeviceLockState state = DeviceLockState.LOCKED;
    private long lastActivityElapsedMs;
    private boolean preCheckDone;

    public DeviceLockStateMachine(ElapsedRealtimeClock clock, CameraWakeCallback cameraCallback,
                                  Set<String> mirrorWhitelistPackages) {
        this(clock, cameraCallback, mirrorWhitelistPackages, DEFAULT_IDLE_TIMEOUT_MS, DEFAULT_PRE_TIMEOUT_MS);
    }

    public DeviceLockStateMachine(ElapsedRealtimeClock clock, CameraWakeCallback cameraCallback,
                                  Set<String> mirrorWhitelistPackages, long idleTimeoutMs, long preTimeoutMs) {
        if (clock == null) {
            throw new IllegalArgumentException("clock == null");
        }
        if (idleTimeoutMs <= 0L || preTimeoutMs <= 0L || preTimeoutMs >= idleTimeoutMs) {
            throw new IllegalArgumentException("invalid_timeout_config");
        }
        this.clock = clock;
        this.cameraCallback = cameraCallback;
        this.mirrorWhitelistPackages = mirrorWhitelistPackages == null
                ? new HashSet<String>() : new HashSet<String>(mirrorWhitelistPackages);
        this.idleTimeoutMs = idleTimeoutMs;
        this.preTimeoutMs = preTimeoutMs;
    }

    public synchronized DeviceLockState getState() {
        return state;
    }

    /** 启动即进入/保持锁定态（3A 开机自启锁屏入口）。 */
    public synchronized void startLocked() {
        lockNow();
    }

    /** 认证通过进入解锁助手态：立即通知停采并起算无操作计时。 */
    public synchronized void unlockToAssistant() {
        state = DeviceLockState.UNLOCKED_ASSISTANT;
        lastActivityElapsedMs = clock.elapsedRealtimeMs();
        preCheckDone = false;
        if (cameraCallback != null) {
            cameraCallback.onStopCamera();
        }
    }

    /** 切后台/投屏：按前台包名进入白名单投屏态或普通后台态。 */
    public synchronized void switchToBackground(String foregroundPackage) {
        if (state == DeviceLockState.LOCKED) {
            return;
        }
        onForegroundPackageChanged(foregroundPackage);
    }

    /**
     * 前台包名变化：白名单投屏包名 → {@code UNLOCKED_MIRROR_WHITELIST}（暂停计时）；
     * 切离白名单 → {@code UNLOCKED_BACKGROUND} 并从切离时刻恢复完整无操作计时。
     */
    public synchronized void onForegroundPackageChanged(String foregroundPackage) {
        if (state == DeviceLockState.LOCKED) {
            return;
        }
        boolean whitelisted = foregroundPackage != null && mirrorWhitelistPackages.contains(foregroundPackage);
        if (whitelisted) {
            state = DeviceLockState.UNLOCKED_MIRROR_WHITELIST;
            return;
        }
        enterBackgroundLocked();
    }

    /**
     * 显式切后台（如解锁态底栏「切后台」moveTaskToBack）：不依赖无障碍包名事件也能进入
     * 普通后台态并开始/继续无操作计时，确保 5 分钟自动回锁生效。
     */
    public synchronized void enterBackground() {
        if (state == DeviceLockState.LOCKED) {
            return;
        }
        enterBackgroundLocked();
    }

    private void enterBackgroundLocked() {
        if (state == DeviceLockState.UNLOCKED_MIRROR_WHITELIST) {
            state = DeviceLockState.UNLOCKED_BACKGROUND;
            lastActivityElapsedMs = clock.elapsedRealtimeMs();
            preCheckDone = false;
        } else if (state == DeviceLockState.UNLOCKED_ASSISTANT) {
            // 普通切后台：继续既有计时，不重置。
            state = DeviceLockState.UNLOCKED_BACKGROUND;
        }
    }

    /** 触摸/无障碍用户交互心跳：重置无操作计时（投屏白名单暂停态与锁定态忽略）。 */
    public synchronized void onUserActivity() {
        if (state == DeviceLockState.LOCKED || state == DeviceLockState.UNLOCKED_MIRROR_WHITELIST) {
            return;
        }
        lastActivityElapsedMs = clock.elapsedRealtimeMs();
        preCheckDone = false;
    }

    /** 远程锁屏指令：任何状态下立即强制锁定。 */
    public synchronized void onRemoteLockCommand() {
        lockNow();
    }

    /** 一键锁屏/立即回锁。 */
    public synchronized void lockNow() {
        state = DeviceLockState.LOCKED;
        preCheckDone = false;
        if (cameraCallback != null) {
            cameraCallback.onStopCamera();
        }
    }

    /**
     * 周期推进（由触摸/无障碍/定时器调用）：驱动超时前 15 秒在座复核与 5 分钟自动回锁。
     * 投屏白名单前台态直接返回（暂停计时且不唤醒相机）。
     */
    public synchronized void tick() {
        if (state == DeviceLockState.LOCKED || state == DeviceLockState.UNLOCKED_MIRROR_WHITELIST) {
            return;
        }
        long now = clock.elapsedRealtimeMs();
        long idle = now - lastActivityElapsedMs;
        if (idle < 0L) {
            idle = 0L;
        }
        if (idle >= idleTimeoutMs) {
            lockNow();
            return;
        }
        if (!preCheckDone && idle >= idleTimeoutMs - preTimeoutMs) {
            preCheckDone = true;
            boolean present = cameraCallback != null && cameraCallback.onPresenceCheck();
            if (present) {
                lastActivityElapsedMs = now;
                preCheckDone = false;
                if (cameraCallback != null) {
                    cameraCallback.onStopCamera();
                }
            } else {
                lockNow();
            }
        }
    }

    public synchronized long idleElapsedMs() {
        long idle = clock.elapsedRealtimeMs() - lastActivityElapsedMs;
        return idle > 0L ? idle : 0L;
    }
}
