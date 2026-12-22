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

    private static volatile AssistantLockController instance;

    private final ElapsedRealtimeClock clock;
    private final DeviceLockStateMachine stateMachine;
    private final LockLaunchCallback launchCallback;
    private final Ticker ticker;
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
    private DeviceLockState lastNotifiedState;
    private boolean launching;

    public AssistantLockController(ElapsedRealtimeClock clock, LockLaunchCallback launchCallback,
                                   Ticker ticker, String ownPackageName) {
        this(clock, launchCallback, ticker, ownPackageName,
                DeviceLockStateMachine.DEFAULT_IDLE_TIMEOUT_MS, DeviceLockStateMachine.DEFAULT_PRE_TIMEOUT_MS);
    }

    public AssistantLockController(ElapsedRealtimeClock clock, LockLaunchCallback launchCallback,
                                   Ticker ticker, String ownPackageName,
                                   long idleTimeoutMs, long preTimeoutMs) {
        if (clock == null) {
            throw new IllegalArgumentException("clock == null");
        }
        if (ticker == null) {
            throw new IllegalArgumentException("ticker == null");
        }
        this.clock = clock;
        this.launchCallback = launchCallback;
        this.ticker = ticker;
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
                        DeviceLockStateMachine.CameraWakeCallback cb = cameraWakeCallback;
                        return cb != null && cb.onPresenceCheck();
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
        long token = KioskLockController.acquireLockScreenActive();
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
