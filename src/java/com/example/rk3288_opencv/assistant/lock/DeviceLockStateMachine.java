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

    /** W4-2：在座复核结果（同步实现返回 PRESENT/ABSENT，异步实现先返回 PENDING）。 */
    public enum PresenceOutcome {
        PRESENT,
        ABSENT,
        PENDING
    }

    /**
     * 相机控制回调：停采通知与超时前 15 秒在座复核（返回是否授权机主在座）。
     * W4-2：新增异步协议默认方法，未覆写的既有同步实现保持原语义不变。
     */
    public interface CameraWakeCallback {
        void onStopCamera();

        boolean onPresenceCheck();

        /** 发起一次在座复核；默认按旧同步语义直接给出 PRESENT/ABSENT。 */
        default PresenceOutcome onPresenceCheckRequested() {
            return onPresenceCheck() ? PresenceOutcome.PRESENT : PresenceOutcome.ABSENT;
        }

        /** 进行中的异步复核被取消（用户活动/锁定/解锁/投屏切换/到点），实现方须停采。 */
        default void onPresenceCheckCancelled() {
        }
    }

    private final ElapsedRealtimeClock clock;
    private final CameraWakeCallback cameraCallback;
    private final Set<String> mirrorWhitelistPackages;
    private final long idleTimeoutMs;
    private final long preTimeoutMs;

    private DeviceLockState state = DeviceLockState.LOCKED;
    private long lastActivityElapsedMs;
    private boolean preCheckDone;
    private boolean preCheckPending;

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
        cancelPendingPresenceCheckLocked();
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
            // 切投屏白名单：暂停计时且不保留进行中的复核窗口。
            cancelPendingPresenceCheckLocked();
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
            cancelPendingPresenceCheckLocked();
        } else if (state == DeviceLockState.UNLOCKED_ASSISTANT) {
            // 普通切后台：继续既有计时，不重置；进行中复核被取消，下个 tick 按需重新发起。
            state = DeviceLockState.UNLOCKED_BACKGROUND;
            cancelPendingPresenceCheckLocked();
        }
    }

    /** 触摸/无障碍用户交互心跳：重置无操作计时（投屏白名单暂停态与锁定态忽略）。 */
    public synchronized void onUserActivity() {
        if (state == DeviceLockState.LOCKED || state == DeviceLockState.UNLOCKED_MIRROR_WHITELIST) {
            return;
        }
        cancelPendingPresenceCheckLocked();
        lastActivityElapsedMs = clock.elapsedRealtimeMs();
        preCheckDone = false;
    }

    /** 远程锁屏指令：任何状态下立即强制锁定。 */
    public synchronized void onRemoteLockCommand() {
        lockNow();
    }

    /** 一键锁屏/立即回锁。 */
    public synchronized void lockNow() {
        cancelPendingPresenceCheckLocked();
        state = DeviceLockState.LOCKED;
        preCheckDone = false;
        if (cameraCallback != null) {
            cameraCallback.onStopCamera();
        }
    }

    /**
     * 取消进行中的异步在座复核：清除 pending、重置 preCheckDone 并通知回调停采。
     * 未处于 pending 时为空操作；晚到的结果由 {@link #deliverPresenceResult(boolean)} 忽略。
     */
    public synchronized void cancelPendingPresenceCheck() {
        cancelPendingPresenceCheckLocked();
    }

    private void cancelPendingPresenceCheckLocked() {
        if (!preCheckPending) {
            return;
        }
        preCheckPending = false;
        preCheckDone = false;
        if (cameraCallback != null) {
            cameraCallback.onPresenceCheckCancelled();
        }
    }

    /**
     * 交付异步在座复核结果（任意线程可调用）：
     * <ul>
     *   <li>仅当处于解锁态且存在 pending 复核时接受；已取消/已锁定/无 pending 的晚到结果返回 false 且无副作用；</li>
     *   <li>授权：续期空闲计时并立即停采（{@code true}）；</li>
     *   <li>未授权：同一空闲窗口不重复触发复核、不续期，后续 tick 到超时点正常 {@link #lockNow()}（{@code true}）。</li>
     * </ul>
     */
    public synchronized boolean deliverPresenceResult(boolean authorized) {
        if (state == DeviceLockState.LOCKED || !preCheckPending) {
            return false;
        }
        preCheckPending = false;
        if (authorized) {
            preCheckDone = false;
            lastActivityElapsedMs = clock.elapsedRealtimeMs();
            if (cameraCallback != null) {
                cameraCallback.onStopCamera();
            }
            return true;
        }
        preCheckDone = true;
        return true;
    }

    /**
     * 周期推进（由触摸/无障碍/定时器调用）：驱动超时前 15 秒在座复核与 5 分钟自动回锁。
     * 投屏白名单前台态直接返回（暂停计时且不唤醒相机）。
     * 异步复核（PENDING）不阻塞本方法；到点仍未出结果则取消并回锁。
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
        if (preCheckPending) {
            if (idle >= idleTimeoutMs) {
                cancelPendingPresenceCheckLocked();
                lockNow();
            }
            return;
        }
        if (idle >= idleTimeoutMs) {
            lockNow();
            return;
        }
        if (!preCheckDone && idle >= idleTimeoutMs - preTimeoutMs) {
            preCheckDone = true;
            preCheckPending = true;
            PresenceOutcome outcome;
            try {
                outcome = cameraCallback == null
                        ? PresenceOutcome.ABSENT : cameraCallback.onPresenceCheckRequested();
            } catch (RuntimeException e) {
                outcome = PresenceOutcome.ABSENT;
            }
            if (state == DeviceLockState.LOCKED) {
                // 回调期间已锁定（如被取消/远程锁）：结果不得再产生副作用。
                preCheckPending = false;
                return;
            }
            if (outcome == null) {
                outcome = PresenceOutcome.ABSENT;
            }
            if (outcome == PresenceOutcome.PENDING) {
                // 异步复核进行中：不续期、不立刻锁、不阻塞 ticker；结果由 deliverPresenceResult 交付。
                return;
            }
            preCheckPending = false;
            if (outcome == PresenceOutcome.PRESENT) {
                lastActivityElapsedMs = clock.elapsedRealtimeMs();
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
