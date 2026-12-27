package com.example.rk3288_opencv.assistant.lock;

import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.concurrent.Executor;
import java.util.concurrent.Executors;
import java.util.concurrent.ThreadFactory;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * W1-5 进程级锁控制器：进程内唯一持有 {@link DeviceLockStateMachine} 与后台周期定时器，
 * 让 Activity 的 onPause/onDestroy 不再停表，退后台/投屏切离达到超时后仍能自动回锁。
 * <ul>
 *   <li>锁定拉起严格先递增 {@link KioskLockController} 锁屏引用计数，再经回调拉起锁屏页；</li>
 *   <li>自身包名事件直接忽略，避免无障碍服务把本 App 窗口误判为「切后台」；</li>
 *   <li>纯 JVM 可测：测试构造器注入假时钟/假 Ticker/假拉起回调，不触碰 Android 运行时 API。</li>
 * </ul>
 */
public final class AssistantLockController {

    public static final long TICK_PERIOD_MS = 1000L;
    public static final int LOCK_ACTIVITY_FLAGS = Intent.FLAG_ACTIVITY_NEW_TASK
            | Intent.FLAG_ACTIVITY_SINGLE_TOP
            | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT;
    public static final String EXTRA_LOCK_SCREEN_TOKEN = "assistant_lock_screen_token";

    private static final String TAG = "AssistantLockController";
    private static final String DEFAULT_OWN_PACKAGE = "com.example.rk3288_opencv";
    private static final Set<String> DEFAULT_MIRROR_WHITELIST =
            Collections.singleton("ph.spacedesk.beta");

    /** 锁定拉起回调：控制器已先递增锁屏引用计数并传入本次实例令牌。 */
    public interface LockLaunchCallback {
        void launchLockActivity(long lockScreenToken);
    }

    /** 周期 tick 定时器抽象：生产用主线程 Handler，测试注入 FakeTicker。 */
    public interface Ticker {
        void start(Runnable task, long periodMs);

        void cancel();
    }

    /** 视图订阅者（仅刷新界面）；取消订阅绝不影响后台定时器。 */
    public interface UiListener {
        void onLockStateChanged(DeviceLockState state);
    }

    /** W4-2：锁前在座复核提供方（默认适配 {@link AssistantFaceRecognitionBridge}，测试可注入桩）。 */
    public interface PresenceCheckProvider {
        boolean isAvailable();

        void start(long durationMs, PresenceCallback callback);

        void cancel();
    }

    /** W4-2：在座复核结果回调（由 provider 在任意线程调用，控制器按 generation 过滤晚到结果）。 */
    public interface PresenceCallback {
        void onAuthorized(String userId);

        /** 不可用/退避/相机启动失败/窗口失败等拒绝原因码；未授权不得提前解锁。 */
        void onRejected(String reasonCode);

        /** 窗口超时结束。 */
        void onEnded();
    }

    private static volatile AssistantLockController instance;

    private final ElapsedRealtimeClock clock;
    private final DeviceLockStateMachine stateMachine;
    private final LockLaunchCallback launchCallback;
    private final Ticker ticker;
    private final long preTimeoutMs;
    /**
     * presenceExecutor 必须串行执行（单线程），以串行化同一 provider 的 start/cancel；
     * 并发执行器下 stale post-start cancel 理论可能停到新窗口（生产默认单线程不可达）。
     */
    private final Executor presenceExecutor;
    private final Set<UiListener> uiListeners = new LinkedHashSet<UiListener>();
    private final AtomicBoolean started = new AtomicBoolean(false);
    private final Runnable tickTask = new Runnable() {
        @Override
        public void run() {
            tick();
        }
    };

    private volatile String ownPackageName;
    private volatile DeviceLockStateMachine.CameraWakeCallback cameraWakeCallback;
    private volatile AndroidRuntimeBridge productionBridge;
    private volatile PresenceCheckProvider presenceCheckProvider;
    private volatile AssistantFaceRecognitionBridge boundFaceBridge;
    private final Object presenceLock = new Object();
    private long presenceGeneration;
    private boolean presencePending;
    private Executor defaultPresenceExecutor;
    private DeviceLockState lastNotifiedState;
    private boolean launching;

    public AssistantLockController(ElapsedRealtimeClock clock, LockLaunchCallback launchCallback,
                                   Ticker ticker, String ownPackageName) {
        this(clock, launchCallback, ticker, ownPackageName,
                DeviceLockStateMachine.DEFAULT_IDLE_TIMEOUT_MS, DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS,
                null);
    }

    public AssistantLockController(ElapsedRealtimeClock clock, LockLaunchCallback launchCallback,
                                   Ticker ticker, String ownPackageName, Executor presenceExecutor) {
        this(clock, launchCallback, ticker, ownPackageName,
                DeviceLockStateMachine.DEFAULT_IDLE_TIMEOUT_MS, DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS,
                presenceExecutor);
    }

    public AssistantLockController(ElapsedRealtimeClock clock, LockLaunchCallback launchCallback,
                                   Ticker ticker, String ownPackageName,
                                   long idleTimeoutMs, long preTimeoutMs) {
        this(clock, launchCallback, ticker, ownPackageName, idleTimeoutMs, preTimeoutMs, null);
    }

    /**
     * @param presenceExecutor 在座复核异步执行器：必须串行执行（单线程），以串行化同一 provider 的
     *                         start/cancel；并发执行器下 stale post-start cancel 理论可能停到
     *                         新窗口（生产默认单线程不可达）；null 使用懒建单线程默认执行器
     */
    public AssistantLockController(ElapsedRealtimeClock clock, LockLaunchCallback launchCallback,
                                   Ticker ticker, String ownPackageName,
                                   long idleTimeoutMs, long preTimeoutMs, Executor presenceExecutor) {
        if (clock == null) {
            throw new IllegalArgumentException("clock == null");
        }
        if (ticker == null) {
            throw new IllegalArgumentException("ticker == null");
        }
        this.clock = clock;
        this.launchCallback = launchCallback;
        this.ticker = ticker;
        this.preTimeoutMs = preTimeoutMs;
        this.presenceExecutor = presenceExecutor;
        this.ownPackageName = (ownPackageName == null || ownPackageName.isEmpty())
                ? DEFAULT_OWN_PACKAGE : ownPackageName;
        this.cameraWakeCallback = null;
        this.stateMachine = new DeviceLockStateMachine(clock,
                new DeviceLockStateMachine.CameraWakeCallback() {
                    @Override
                    public void onStopCamera() {
                        DeviceLockStateMachine.CameraWakeCallback cb = cameraWakeCallback;
                        if (cb != null) {
                            cb.onStopCamera();
                        }
                    }

                    @Override
                    public boolean onPresenceCheck() {
                        // 兼容用途：旧同步回调接口（W1-5/旧测试）。W4-2 起状态机经
                        // onPresenceCheckRequested() 走异步复核，此转发不再位于主路径。
                        DeviceLockStateMachine.CameraWakeCallback cb = cameraWakeCallback;
                        return cb != null && cb.onPresenceCheck();
                    }

                    @Override
                    public DeviceLockStateMachine.PresenceOutcome onPresenceCheckRequested() {
                        return requestPresenceCheck();
                    }

                    @Override
                    public void onPresenceCheckCancelled() {
                        cancelPresenceCheckInternal();
                    }
                },
                DEFAULT_MIRROR_WHITELIST, idleTimeoutMs, preTimeoutMs);
        this.lastNotifiedState = stateMachine.getState();
    }

    /** 生产单例：首次调用时才初始化 Android 定时器与拉起实现。 */
    public static AssistantLockController getInstance() {
        AssistantLockController local = instance;
        if (local == null) {
            synchronized (AssistantLockController.class) {
                local = instance;
                if (local == null) {
                    local = createProductionInstance();
                    instance = local;
                }
            }
        }
        return local;
    }

    /** 仅测试用：替换进程单例，避免单测加载 Android 生产实现。 */
    public static void setInstanceForTesting(AssistantLockController controller) {
        synchronized (AssistantLockController.class) {
            instance = controller;
        }
    }

    /** 仅测试用：清空进程单例引用。 */
    public static void resetSingletonForTesting() {
        synchronized (AssistantLockController.class) {
            instance = null;
        }
    }

    private static AssistantLockController createProductionInstance() {
        AndroidRuntimeBridge bridge = new AndroidRuntimeBridge();
        AssistantLockController controller = new AssistantLockController(
                ElapsedRealtimeClock.system(), bridge, new AndroidTicker(), DEFAULT_OWN_PACKAGE);
        controller.productionBridge = bridge;
        return controller;
    }

    /** Activity 绑定 Context：刷新自身包名并向生产拉起实现注入 Application Context。 */
    public void bindContext(Context context) {
        if (context == null) {
            return;
        }
        Context app = context.getApplicationContext();
        Context resolved = app != null ? app : context;
        String pkg = context.getPackageName();
        if (pkg != null && !pkg.isEmpty()) {
            ownPackageName = pkg;
        }
        AndroidRuntimeBridge bridge = productionBridge;
        if (bridge != null) {
            bridge.bind(resolved);
        }
    }

    /** 注入相机停采/在座复核回调（生产由 Activity 转发 CameraForegroundService.stop）。 */
    public void setCameraWakeCallback(DeviceLockStateMachine.CameraWakeCallback callback) {
        this.cameraWakeCallback = callback;
    }

    /**
     * W4-2：注入锁前在座复核提供方（null 清除）。替换时递增 generation 使旧回调/已排队任务失效、
     * 取消旧窗口，并通知状态机取消进行中的 pending 复核（预留下一次 tick 重发）。
     */
    public void setPresenceCheckProvider(PresenceCheckProvider provider) {
        PresenceCheckProvider previous;
        synchronized (presenceLock) {
            previous = presenceCheckProvider;
            if (previous == provider && provider != null) {
                // m-3：幂等重复注入同一 provider 时直接返回，保持现 provider 与在途 pending 不变，
                // 不递增 generation、不取消窗口。
                return;
            }
            presenceCheckProvider = provider;
            boundFaceBridge = null;
            presenceGeneration++;
            presencePending = false;
        }
        if (previous != null && previous != provider) {
            cancelProviderQuietly(previous);
        }
        if (previous != provider) {
            stateMachine.cancelPendingPresenceCheck();
        }
    }

    /**
     * W4-2：默认绑定 2A 人脸识别桥（生产由 Lock/Home Activity 注入）。适配 {@code onUnlocked →
     * onAuthorized}、{@code onWindowRejected → onRejected}、{@code onWindowEnded → onEnded}，
     * {@code onWindowFailed} 忽略并继续等待窗口结果。替换时同样作废旧 generation 并取消 pending。
     */
    public void setFaceRecognitionBridge(AssistantFaceRecognitionBridge bridge) {
        if (bridge == null) {
            clearFaceRecognitionBridge(null);
            return;
        }
        PresenceCheckProvider adapter = new FaceBridgePresenceCheckProvider(bridge);
        PresenceCheckProvider previous;
        synchronized (presenceLock) {
            previous = presenceCheckProvider;
            presenceCheckProvider = adapter;
            boundFaceBridge = bridge;
            presenceGeneration++;
            presencePending = false;
        }
        if (previous != null && previous != adapter) {
            cancelProviderQuietly(previous);
        }
        if (previous != adapter) {
            stateMachine.cancelPendingPresenceCheck();
        }
    }

    /**
     * 按实例解绑默认桥：仅当当前绑定的仍是 {@code expected} 时才清除，避免旧 Activity 销毁
     * 误清掉新实例绑定的桥；{@code expected == null} 表示无条件清除当前 provider（含自定义注入）。
     */
    public void clearFaceRecognitionBridge(AssistantFaceRecognitionBridge expected) {
        PresenceCheckProvider previous = null;
        synchronized (presenceLock) {
            if (expected != null && boundFaceBridge != expected) {
                return;
            }
            if (boundFaceBridge == null && presenceCheckProvider == null) {
                return;
            }
            previous = presenceCheckProvider;
            presenceCheckProvider = null;
            boundFaceBridge = null;
            presenceGeneration++;
            presencePending = false;
        }
        if (previous != null) {
            cancelProviderQuietly(previous);
        }
        stateMachine.cancelPendingPresenceCheck();
    }

    /** 幂等启动后台周期 tick；Activity 的 onPause/onDestroy 绝不调用 stop()。 */
    public synchronized void start() {
        if (started.compareAndSet(false, true)) {
            ticker.start(tickTask, TICK_PERIOD_MS);
        }
    }

    /** 仅进程级测试清理使用；不得在 Activity 生命周期中调用。 */
    public synchronized void stop() {
        if (started.compareAndSet(true, false)) {
            ticker.cancel();
        }
        // 进程级清理同时取消进行中的在座复核并停采（晚到结果按 generation 忽略）。
        stateMachine.cancelPendingPresenceCheck();
    }

    public synchronized DeviceLockState getState() {
        return stateMachine.getState();
    }

    public DeviceLockStateMachine getStateMachine() {
        return stateMachine;
    }

    public synchronized void attachUiListener(UiListener listener) {
        if (listener != null) {
            uiListeners.add(listener);
        }
    }

    /** 只移除订阅者，绝不停表、不取消定时器。 */
    public synchronized void detachUiListener(UiListener listener) {
        if (listener != null) {
            uiListeners.remove(listener);
        }
    }

    public synchronized void unlockToAssistant() {
        stateMachine.unlockToAssistant();
        notifyStateChangedLocked(stateMachine.getState());
    }

    /** 只做 LOCKED 状态迁移与通知：拉起与令牌登记由锁屏页在 onCreate 中自行负责。 */
    public synchronized void startLocked() {
        stateMachine.startLocked();
        notifyStateChangedLocked(stateMachine.getState());
    }

    public synchronized void lockNow() {
        DeviceLockState before = stateMachine.getState();
        stateMachine.lockNow();
        DeviceLockState after = stateMachine.getState();
        if (before != DeviceLockState.LOCKED && after == DeviceLockState.LOCKED) {
            launchLockScreenLocked();
        }
        notifyStateChangedLocked(after);
    }

    public synchronized void onRemoteLockCommand() {
        DeviceLockState before = stateMachine.getState();
        stateMachine.onRemoteLockCommand();
        DeviceLockState after = stateMachine.getState();
        if (before != DeviceLockState.LOCKED && after == DeviceLockState.LOCKED) {
            launchLockScreenLocked();
        }
        notifyStateChangedLocked(after);
    }

    public synchronized void onUserActivity() {
        stateMachine.onUserActivity();
        notifyStateChangedLocked(stateMachine.getState());
    }

    /**
     * 前台包名事件：null/空包名与自身包名直接忽略（本 App 窗口变化不是切后台），
     * 其余包名交给状态机按投屏白名单与普通后台态处理。{@code mirrorWhitelisted} 仅为
     * 调用方接口契约保留，白名单判定统一由状态机持有一份名单，避免两处白名单漂移。
     */
    public synchronized void onForegroundPackage(String packageName, boolean mirrorWhitelisted) {
        if (packageName == null || packageName.trim().isEmpty()) {
            return;
        }
        if (packageName.equals(ownPackageName)) {
            return;
        }
        stateMachine.onForegroundPackageChanged(packageName);
        notifyStateChangedLocked(stateMachine.getState());
    }

    /** 解锁态显式切后台（moveTaskToBack）：不依赖无障碍事件也能开始/继续无操作计时。 */
    public synchronized void onAppMovedToBackground() {
        stateMachine.enterBackground();
        notifyStateChangedLocked(stateMachine.getState());
    }

    public synchronized void tick() {
        DeviceLockState before = stateMachine.getState();
        stateMachine.tick();
        DeviceLockState after = stateMachine.getState();
        if (after == DeviceLockState.LOCKED
                && (before != DeviceLockState.LOCKED
                        || KioskLockController.activeLockScreenCount() == 0)) {
            // 兜底：已处于 LOCKED 但没有任何活跃锁屏令牌（锁屏页被系统回收或上次拉起失败）时
            // 补拉起一次；已有令牌时绝不重复拉起，拉起失败会释放令牌供下个周期重试。
            // 注意：若系统持续拒绝启动（如 API 30+ 后台启动限制），在 1 秒 tick 周期内会每秒
            // 重试一次拉起，直至成功或进程退出。
            launchLockScreenLocked();
        }
        notifyStateChangedLocked(after);
    }

    private void launchLockScreenLocked() {
        if (launching) {
            return;
        }
        launching = true;
        long token = KioskLockController.acquirePendingLockScreenActive();
        try {
            LockLaunchCallback cb = launchCallback;
            if (cb == null) {
                KioskLockController.releaseLockScreenActive(token);
                return;
            }
            try {
                cb.launchLockActivity(token);
            } catch (RuntimeException e) {
                // 拉起失败时不保留悬空锁屏引用计数，避免全局锁屏态永久卡在 true。
                KioskLockController.releaseLockScreenActive(token);
            }
        } finally {
            launching = false;
        }
    }

    private void notifyStateChangedLocked(DeviceLockState state) {
        if (state == lastNotifiedState) {
            return;
        }
        lastNotifiedState = state;
        if (uiListeners.isEmpty()) {
            return;
        }
        for (UiListener listener : new ArrayList<UiListener>(uiListeners)) {
            if (listener != null) {
                listener.onLockStateChanged(state);
            }
        }
    }

    // ---------------------------------------------------------------------
    // W4-2：锁前 15s 在座复核（异步、不阻塞 ticker；授权才续期并停采）
    // ---------------------------------------------------------------------

    /**
     * 状态机 15s 检查点回调（运行在 ticker 线程，持有状态机锁）：只做能力探测与任务提交，
     * 绝不阻塞等待识别结果；可用返回 PENDING，不可用/无提供方返回 ABSENT（本轮即回锁）。
     */
    private DeviceLockStateMachine.PresenceOutcome requestPresenceCheck() {
        final PresenceCheckProvider candidate = presenceCheckProvider;
        if (candidate == null) {
            return DeviceLockStateMachine.PresenceOutcome.ABSENT;
        }
        boolean available;
        try {
            available = candidate.isAvailable();
        } catch (RuntimeException e) {
            available = false;
        }
        if (!available) {
            return DeviceLockStateMachine.PresenceOutcome.ABSENT;
        }
        final long generation;
        synchronized (presenceLock) {
            if (presenceCheckProvider != candidate) {
                // 探测期间提供方已被替换/解绑：本轮不启动任何窗口，返回 PENDING 交给下一次
                // tick/新 provider 处理（不立即回锁；若新 provider 不可用，下一 tick 会 ABSENT 回锁）。
                return DeviceLockStateMachine.PresenceOutcome.PENDING;
            }
            generation = ++presenceGeneration;
            presencePending = true;
        }
        final PresenceCallback callback = new PresenceCallback() {
            @Override
            public void onAuthorized(String userId) {
                deliverPresenceOutcome(generation, candidate, true);
            }

            @Override
            public void onRejected(String reasonCode) {
                deliverPresenceOutcome(generation, candidate, false);
            }

            @Override
            public void onEnded() {
                deliverPresenceOutcome(generation, candidate, false);
            }
        };
        try {
            resolvePresenceExecutor().execute(new Runnable() {
                @Override
                public void run() {
                    // I-1：任务排队期间可能已被取消/替换，启动相机窗口前必须复核 generation。
                    if (!isPresenceRequestActive(generation)) {
                        return;
                    }
                    try {
                        candidate.start(preTimeoutMs, callback);
                    } catch (RuntimeException e) {
                        // 启动异常：仅当 generation 仍有效才停采并按未授权处理（不续期、到点锁），
                        // 避免 stale 任务误停新 generation 的窗口。
                        failPresenceRequestQuietly(generation, candidate);
                        return;
                    }
                    // 取消/替换可能发生在 start 进行中（取消时尚无窗口可停）：start 返回后若
                    // generation 已失效，立即停采关闭刚打开的窗口（幂等，不遗留运行中相机）。
                    if (!isPresenceGenerationCurrent(generation)) {
                        cancelProviderQuietly(candidate);
                    }
                }
            });
        } catch (RuntimeException e) {
            // Executor 拒绝/提交异常：同样按失败处理，不得向 ticker 抛异常。
            failPresenceRequestQuietly(generation, candidate);
        }
        return DeviceLockStateMachine.PresenceOutcome.PENDING;
    }

    /**
     * 把 provider 回调交付给状态机：仅当 generation 仍有效且本次复核仍 pending 才生效
     * （取消/替换后的晚到结果被忽略，不续期、不解锁、不产生停采副作用）；交付完成且被状态机
     * 接受后确保 provider 停采。
     */
    private void deliverPresenceOutcome(long generation, PresenceCheckProvider provider, boolean authorized) {
        boolean proceed;
        synchronized (presenceLock) {
            proceed = presencePending && generation == presenceGeneration;
            if (proceed) {
                presencePending = false;
            }
        }
        if (!proceed) {
            return;
        }
        boolean accepted;
        try {
            accepted = stateMachine.deliverPresenceResult(authorized);
        } catch (RuntimeException e) {
            accepted = false;
        }
        if (accepted) {
            cancelProviderQuietly(provider);
        }
    }

    /** 启动失败/提交失败路径：仅当 generation 仍有效才停采并交付未授权（stale 不误停新窗口）。 */
    private void failPresenceRequestQuietly(long generation, PresenceCheckProvider provider) {
        if (!isPresenceGenerationCurrent(generation)) {
            return;
        }
        cancelProviderQuietly(provider);
        deliverPresenceOutcome(generation, provider, false);
    }

    private boolean isPresenceRequestActive(long generation) {
        synchronized (presenceLock) {
            return presencePending && generation == presenceGeneration;
        }
    }

    private boolean isPresenceGenerationCurrent(long generation) {
        synchronized (presenceLock) {
            return generation == presenceGeneration;
        }
    }

    /** 状态机取消进行中复核回调：递增 generation 使晚到结果/已排队任务失效，并停采/取消窗口。 */
    private void cancelPresenceCheckInternal() {
        PresenceCheckProvider provider;
        synchronized (presenceLock) {
            presenceGeneration++;
            presencePending = false;
            provider = presenceCheckProvider;
        }
        if (provider != null) {
            cancelProviderQuietly(provider);
        }
    }

    private Executor resolvePresenceExecutor() {
        if (presenceExecutor != null) {
            return presenceExecutor;
        }
        synchronized (presenceLock) {
            if (defaultPresenceExecutor == null) {
                defaultPresenceExecutor = Executors.newSingleThreadExecutor(new ThreadFactory() {
                    @Override
                    public Thread newThread(Runnable r) {
                        Thread t = new Thread(r, "assistant-presence-check");
                        t.setDaemon(true);
                        return t;
                    }
                });
            }
            return defaultPresenceExecutor;
        }
    }

    private static void cancelProviderQuietly(PresenceCheckProvider provider) {
        if (provider == null) {
            return;
        }
        try {
            provider.cancel();
        } catch (RuntimeException ignored) {
            // 停采失败不得向回调/定时器线程冒泡。
        }
    }

    /** 默认桥适配器：把 W4-1 识别事件桥的窗口事件映射为在座复核结果。 */
    private static final class FaceBridgePresenceCheckProvider implements PresenceCheckProvider {
        private final AssistantFaceRecognitionBridge bridge;

        FaceBridgePresenceCheckProvider(AssistantFaceRecognitionBridge bridge) {
            this.bridge = bridge;
        }

        @Override
        public boolean isAvailable() {
            return bridge.isAvailable();
        }

        @Override
        public void start(long durationMs, final PresenceCallback callback) {
            // I-2：FaceUnlockGate 的内部识别窗口固定为 DEFAULT_WINDOW_MS（10s），超过门禁窗口
            // 到达的识别事件会被判 REJECTED_OUTSIDE_WINDOW 并按未授权处理。复核在 4m45s 启动，
            // 因此把相机窗口钳制到 10s（距 5 分钟截止留 5s 缓冲）：10s 内授权可续期；窗口结束/
            // 未授权则到点锁屏。不改 FaceUnlockGate 本身。
            long gateWindowMs = FaceUnlockGate.DEFAULT_WINDOW_MS;
            long effectiveDurationMs = durationMs > 0L
                    ? Math.min(durationMs, gateWindowMs) : gateWindowMs;
            bridge.startWindow(effectiveDurationMs, new AssistantFaceRecognitionBridge.Callback() {
                @Override
                public void onUnlocked(String userId, double score) {
                    callback.onAuthorized(userId);
                }

                @Override
                public void onWindowFailed(FaceUnlockGate.Decision reason) {
                    // 单次失败/退避不结束窗口：继续等待授权或窗口结束。
                }

                @Override
                public void onWindowEnded() {
                    callback.onEnded();
                }

                @Override
                public void onWindowRejected(String reasonCode) {
                    callback.onRejected(reasonCode);
                }
            });
        }

        @Override
        public void cancel() {
            bridge.cancel();
        }
    }

    /**
     * 生产拉起实现：带锁屏令牌与约定 flags 启动锁屏页。上下文未绑定或 startActivity 抛异常时
     * 记录日志并向上抛出 RuntimeException，由控制器释放本次锁屏令牌防止引用计数悬空。
     * 注：API 30+ 后台启动 Activity 可能被系统静默拒绝，属平台限制而非本类可封闭。
     */
    private static final class AndroidRuntimeBridge implements LockLaunchCallback {
        private volatile Context appContext;

        void bind(Context context) {
            this.appContext = context;
        }

        @Override
        public void launchLockActivity(long lockScreenToken) {
            Context context = appContext;
            if (context == null) {
                // 抛回控制器让其释放本次锁屏令牌，避免锁屏引用计数悬空。
                Log.w(TAG, "launchLockActivity: context 未绑定，无法拉起锁屏页");
                throw new IllegalStateException("context_not_bound");
            }
            try {
                Intent intent = new Intent();
                intent.setClassName(context.getPackageName(), AssistantBootReceiver.LOCK_ACTIVITY_CLASS_NAME);
                intent.addFlags(LOCK_ACTIVITY_FLAGS);
                intent.putExtra(EXTRA_LOCK_SCREEN_TOKEN, lockScreenToken);
                context.startActivity(intent);
            } catch (RuntimeException e) {
                Log.w(TAG, "launchLockActivity: 拉起锁屏页失败: " + e.getMessage());
                throw e;
            }
        }
    }

    /** 生产周期定时器：主线程 Handler 自续约。 */
    private static final class AndroidTicker implements Ticker {
        private Handler handler;
        private Runnable scheduled;

        @Override
        public synchronized void start(final Runnable task, final long periodMs) {
            if (handler == null) {
                handler = new Handler(Looper.getMainLooper());
            }
            cancel();
            final Handler h = handler;
            scheduled = new Runnable() {
                @Override
                public void run() {
                    try {
                        task.run();
                    } catch (RuntimeException e) {
                        // 单次周期任务异常不得让定时器静默死亡；日志只记录异常类型避免泄漏业务细节。
                        Log.w(TAG, "ticker: 周期任务异常: " + e.getClass().getSimpleName());
                    } finally {
                        synchronized (AndroidTicker.this) {
                            if (scheduled == this) {
                                h.postDelayed(this, periodMs);
                            }
                        }
                    }
                }
            };
            h.postDelayed(scheduled, periodMs);
        }

        @Override
        public synchronized void cancel() {
            if (handler != null && scheduled != null) {
                handler.removeCallbacks(scheduled);
            }
            scheduled = null;
        }
    }
}
