package com.example.rk3288_opencv.assistant.lock;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

import com.example.rk3288_opencv.AndroidEnrollmentRepository;
import com.example.rk3288_opencv.CameraForegroundService;
import com.example.rk3288_opencv.FaceModelManager;
import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import java.lang.ref.WeakReference;
import java.util.HashSet;
import java.util.Set;

/**
 * W4-1（E-01）：2A 人脸解锁识别事件桥与按需 10s 相机窗口。
 *
 * <p>核心逻辑不引用 Android 类型（构造器注入单调时钟、门禁、能力探测、相机驱动与调度器），
 * JVM 单测可完全控制时间与相机启停：
 * <ul>
 *   <li>{@link #isAvailable()} 严格 fail-closed：模型、模板库与授权白名单任一缺失即 false；</li>
 *   <li>{@link #startWindow(long, Callback)} 才按需启动相机，成功后调度超时（识别门禁窗口为
 *       固定 10s，超出会被门禁按超窗拒绝；生产窗口时长应不超过该值）；</li>
 *   <li>授权命中（{@code UNLOCK_ACCEPTED}）立刻停采并取消超时，不等窗口结束；</li>
 *   <li>非白名单/低分/{@code AUTH_FAIL} 经 {@link FaceUnlockGate} 原样计数，窗口继续；</li>
 *   <li>超时、{@link #cancel()}（锁屏页 onPause/onDestroy）一律停采，且 cancel 幂等。</li>
 * </ul>
 *
 * <p>W4-2：新增 Android 设备端工厂 {@link #forDevice(Context, Set, ElapsedRealtimeClock)}，收敛
 * 模型/模板探测、主线程相机驱动（{@code CameraForegroundService}）与主线程超时调度，供锁屏页与
 * 首页/进程级锁控制器共用；核心逻辑与既有测试行为不变。
 *
 * <p>生产侧 activity 通过 {@link #setActiveBridge(AssistantFaceRecognitionBridge)} 登记当前
 * 实例，{@link #dispatchNativeResult(String)} 解析原生结果文本并路由到活动桥。静态方法吞掉
 * 所有运行时异常，绝不干扰 {@code MainActivity.onNativeResult} 既有 UI 回调。
 */
public final class AssistantFaceRecognitionBridge {

    /** 缺模型/模板/白名单时 startWindow 的拒绝原因码。 */
    public static final String REJECT_UNAVAILABLE = "face_unlock_unavailable";
    /** 门禁退避中拒绝开启窗口的原因码（沿用 Decision 名，便于 UI/日志判别）。 */
    public static final String REJECT_BACKOFF = FaceUnlockGate.Decision.REJECTED_BACKOFF.name();
    /** 已有活动窗口时忽略重复开启的原因码（不叠相机）。 */
    public static final String REJECT_ALREADY_OPEN = "window_already_open";
    /** 相机驱动启动抛出异常时拒绝的原因码。 */
    public static final String REJECT_CAMERA_FAILED = "camera_start_failed";

    private static final String DEVICE_TAG = "AssistantFaceBridge";

    /** 相机启停驱动：生产实现委托 {@code CameraForegroundService.start/stop}。 */
    public interface CameraDriver {
        void start();

        void stop();
    }

    /** 窗口超时调度器：生产实现基于主线程 Handler，单测注入假调度器。 */
    public interface Scheduler {
        void schedule(Runnable task, long delayMs);

        void cancel();
    }

    /** 能力探测：模型 profile 与模板库是否就绪。 */
    public interface Availability {
        boolean hasModel();

        boolean hasTemplates();
    }

    /** 窗口事件回调；默认空实现，调用方只覆写关心的事件。 */
    public interface Callback {
        /** 授权白名单命中且达到严格阈值：应立即解锁并进入首页。 */
        default void onUnlocked(String userId, double score) {
        }

        /** 窗口内一次被计数的失败（非白名单/低分/认证失败/退避）；窗口继续。 */
        default void onWindowFailed(FaceUnlockGate.Decision reason) {
        }

        /** 窗口因超时（或门禁窗口已到期）结束：相机已停，可恢复按钮状态。 */
        default void onWindowEnded() {
        }

        /** startWindow 被拒绝（不可用/退避/已有窗口/相机启动失败）。 */
        default void onWindowRejected(String reasonCode) {
        }
    }

    private final ElapsedRealtimeClock clock;
    private final FaceUnlockGate gate;
    private final Availability availability;
    private final CameraDriver cameraDriver;
    private final Scheduler scheduler;

    private boolean windowOpen;
    private long windowDeadlineMs;
    private long windowToken;
    private Callback activeCallback;

    public AssistantFaceRecognitionBridge(ElapsedRealtimeClock clock,
                                          FaceUnlockGate gate,
                                          Availability availability,
                                          CameraDriver cameraDriver,
                                          Scheduler scheduler) {
        if (clock == null || gate == null || availability == null
                || cameraDriver == null || scheduler == null) {
            throw new IllegalArgumentException("bridge_dependency_null");
        }
        this.clock = clock;
        this.gate = gate;
        this.availability = availability;
        this.cameraDriver = cameraDriver;
        this.scheduler = scheduler;
    }

    /**
     * W4-2：Android 设备端工厂（收敛锁屏/首页重复的模型/模板探测、相机驱动与主线程调度）。
     *
     * <p>纯逻辑（构造器注入部分）不变：本工厂仅构造生产依赖：
     * <ul>
     *   <li>能力探测一次并缓存：模型 profile 与模板库任一缺失/异常即不可用（fail-closed）；</li>
     *   <li>相机驱动经主线程 Handler 投递 {@code CameraForegroundService.start/stop}（不阻塞原生线程）；</li>
     *   <li>窗口超时调度基于主线程 Handler（线程安全，原生线程可调用 cancel）；</li>
     *   <li>授权白名单来自锁屏策略，配严格阈值门禁。</li>
     * </ul>
     */
    public static AssistantFaceRecognitionBridge forDevice(Context context,
                                                           Set<String> authorizedUserIds,
                                                           ElapsedRealtimeClock clock) {
        if (context == null) {
            throw new IllegalArgumentException("context == null");
        }
        // 取 Application Context 避免持有 Activity；极少数测试/桩 Context 的
        // getApplicationContext() 可能为 null，回退到传入 context 保证构造不中断。
        Context appContext = context.getApplicationContext() != null
                ? context.getApplicationContext() : context;
        final ElapsedRealtimeClock effectiveClock = clock != null
                ? clock : ElapsedRealtimeClock.system();
        // 能力探测在调用线程（生产为主线程 onCreate）同步执行并缓存一次：只读模型/模板元数据，
        // 避免每次复核都读盘；如未来探测变慢可改为异步预热（当前纳入 W4-2 的最小实现取舍）。
        final boolean modelAvailable = probeFaceModel(appContext);
        final boolean templatesAvailable = probeFaceTemplates(appContext);
        Availability availability = new Availability() {
            @Override
            public boolean hasModel() {
                return modelAvailable;
            }

            @Override
            public boolean hasTemplates() {
                return templatesAvailable;
            }
        };
        FaceUnlockGate gate = new FaceUnlockGate(effectiveClock,
                authorizedUserIds == null
                        ? new HashSet<String>() : new HashSet<String>(authorizedUserIds),
                FaceUnlockGate.DEFAULT_STRICT_THRESHOLD);
        return new AssistantFaceRecognitionBridge(effectiveClock, gate, availability,
                new MainThreadCameraDriver(appContext), new MainThreadScheduler());
    }

    /** 探测人脸模型 profile 是否就绪；异常一律判不可用（fail-closed）。 */
    private static boolean probeFaceModel(Context appContext) {
        try {
            FaceModelManager manager = FaceModelManager.forDefault(appContext);
            String active = manager.activeProfileId();
            return (active != null && !active.isEmpty()) || !manager.listProfiles().isEmpty();
        } catch (RuntimeException e) {
            Log.w(DEVICE_TAG, "face_model_probe_failed: " + e.getClass().getSimpleName());
            return false;
        }
    }

    /** 探测是否存在已注册模板；注册表损坏/读取异常一律判不可用（fail-closed）。 */
    private static boolean probeFaceTemplates(Context appContext) {
        try {
            AndroidEnrollmentRepository.ListResult result =
                    AndroidEnrollmentRepository.forDefaultGallery(appContext).list();
            if (result == null || !result.isOk()) {
                return false;
            }
            for (AndroidEnrollmentRepository.Entry entry : result.entries) {
                if (entry != null && entry.userId != null && !entry.userId.isEmpty()) {
                    return true;
                }
            }
            return false;
        } catch (RuntimeException e) {
            Log.w(DEVICE_TAG, "face_template_probe_failed: " + e.getClass().getSimpleName());
            return false;
        }
    }

    /** 生产相机驱动：只向主线程队列投递启停，保持与 W4-1 相同的顺序与幂等停采语义。 */
    private static final class MainThreadCameraDriver implements CameraDriver {
        private final Handler mainHandler = new Handler(Looper.getMainLooper());
        private final Context appContext;

        MainThreadCameraDriver(Context appContext) {
            this.appContext = appContext;
        }

        @Override
        public void start() {
            // FACE-PIPE-018：识别回调运行在引擎身份发射门临界区内，回调实现只能
            // 「仅投递」——相机启停一律 post 到主线程，不阻塞引擎线程。start/stop
            // 同一主线程队列保持投递顺序，后投递的 stop 排在 start 之后执行即最终停采。
            // R-3：主线程 FIFO 之外，若出现 native 先 post stop、main 后 post start 的交错
            // （队列顺序 stop→start），真正兜底是桥 startWindow 在 cameraDriver.start() 返回后
            // 的 startedToken 复核触发的第二次 stop（最终队列 stop→start→stop）。该复核兜底的是
            // 跨线程到达的解锁/取消/超时（原生结果与 cancel 可来自其他线程）；并发调用
            // startWindow 本身不在保护范围——生产上各调用方串行调用：锁屏页由主线程点击调用，
            // 控制器适配器在单线程 presenceExecutor 后台线程调用。
            // 注意：CameraForegroundService.start/stop 内部吞掉 Throwable 并记日志，
            // 生产路径下桥的 REJECT_CAMERA_FAILED 分支通常不可达（单测注入异常驱动覆盖）。
            mainHandler.post(() -> CameraForegroundService.start(appContext));
        }

        @Override
        public void stop() {
            // 同上：只投递不阻塞引擎线程；stop 幂等，桥的窗口状态已在同步路径关闭。
            mainHandler.post(() -> {
                try {
                    CameraForegroundService.stop(appContext);
                } catch (RuntimeException e) {
                    Log.w(DEVICE_TAG, "face_camera_stop_failed: " + e.getClass().getSimpleName());
                }
            });
        }
    }

    /** 生产窗口超时调度器：主线程 Handler 单 pending task；原生线程调用 cancel 也线程安全。 */
    private static final class MainThreadScheduler implements Scheduler {
        private final Handler mainHandler = new Handler(Looper.getMainLooper());
        private Runnable pending;

        @Override
        public synchronized void schedule(Runnable task, long delayMs) {
            if (pending != null) {
                mainHandler.removeCallbacks(pending);
            }
            pending = task;
            mainHandler.postDelayed(task, delayMs);
        }

        @Override
        public synchronized void cancel() {
            if (pending != null) {
                mainHandler.removeCallbacks(pending);
                pending = null;
            }
        }
    }

    /**
     * 模型、模板库与授权白名单任一缺失即不可用（fail-closed）；探测抛异常同样判不可用。
     */
    public boolean isAvailable() {
        try {
            return availability.hasModel() && availability.hasTemplates() && gate.hasAuthorizedUsers();
        } catch (RuntimeException e) {
            return false;
        }
    }

    /** 当前是否存在活动窗口（按注入的单调时钟判定）。 */
    public synchronized boolean isWindowOpen() {
        return windowOpen && clock.elapsedRealtimeMs() < windowDeadlineMs;
    }

    /**
     * 开启人脸识别窗口：仅可用且未退避时启动相机并调度超时；重复点击不叠相机。
     * 任何拒绝都通过 {@link Callback#onWindowRejected(String)} 通知，绝不启动相机。
     *
     * <p>线程/调用方前提（R-3）：本方法按「单调用方串行调用」设计，不保护同一桥实例上的
     * 并发 startWindow。生产路径中锁屏页在主线程点击调用；{@code AssistantLockController}
     * 适配器在单线程 presenceExecutor 后台线程调用（生产默认 {@code assistant-presence-check}）。
     * {@code windowToken}/{@code startedToken} 复核兜底的是 start 进行期间跨线程到达的解锁/
     * 取消/超时/新窗口替换（原生结果与 {@code cancel()} 可在任意线程触发）；多线程并发调用
     * startWindow 的理论停错窗口不在保护范围内。
     */
    public void startWindow(long durationMs, Callback cb) {
        if (!isAvailable()) {
            notifyRejected(cb, REJECT_UNAVAILABLE);
            return;
        }
        long delayMs = durationMs > 0L ? durationMs : FaceUnlockGate.DEFAULT_WINDOW_MS;
        boolean stopStaleCamera = false;
        boolean rejectedAlreadyOpen = false;
        boolean rejectedBackoff = false;
        long startedToken = 0L;
        synchronized (this) {
            if (windowOpen) {
                if (clock.elapsedRealtimeMs() < windowDeadlineMs) {
                    rejectedAlreadyOpen = true;
                } else {
                    // 旧窗口按单调时钟已到期但超时任务尚未执行：先按超时收尾再开新窗口。
                    closeWindowLocked();
                    stopStaleCamera = true;
                }
            }
            if (!rejectedAlreadyOpen) {
                if (!gate.openRecognitionWindow()) {
                    rejectedBackoff = true;
                } else {
                    windowOpen = true;
                    activeCallback = cb;
                    windowDeadlineMs = clock.elapsedRealtimeMs() + delayMs;
                    startedToken = ++windowToken;
                    final long token = startedToken;
                    scheduler.schedule(() -> onTimeout(token), delayMs);
                }
            }
        }
        if (stopStaleCamera) {
            stopCameraSafely();
        }
        if (rejectedAlreadyOpen) {
            notifyRejected(cb, REJECT_ALREADY_OPEN);
            return;
        }
        if (rejectedBackoff) {
            notifyRejected(cb, REJECT_BACKOFF);
            return;
        }
        // cameraDriver.start() 刻意在锁外调用（避免驱动/回调重入持锁死锁）。但原生结果可能
        // 经 MainActivity.onNativeResult 在另一线程同步到达，先一步 UNLOCK_ACCEPTED 并已 stop；
        // 若 start 返回后不复核，本次 start 会在解锁之后把相机重新拉起且 cancel 无从停采。
        // 故 start 返回后在同一锁内复核「窗口仍属于本次启动」，否则立即补 stop（幂等）。
        try {
            cameraDriver.start();
        } catch (RuntimeException e) {
            boolean ownedWindowClosed = false;
            synchronized (this) {
                if (windowOpen && windowToken == startedToken) {
                    closeWindowLocked();
                    ownedWindowClosed = true;
                }
            }
            // start 抛出前相机可能已部分启动：无论窗口仍归本次还是已被解锁/取消，都保守停采。
            stopCameraSafely();
            if (ownedWindowClosed) {
                notifyRejected(cb, REJECT_CAMERA_FAILED);
            }
            return;
        }
        boolean staleStart;
        synchronized (this) {
            staleStart = !(windowOpen && windowToken == startedToken);
        }
        if (staleStart) {
            stopCameraSafely();
        }
    }

    /**
     * 处理一次识别结果：仅窗口开启时转调 {@link FaceUnlockGate#onRecognitionEvent}。
     * {@code matched=false} 视为认证失败；非白名单仍经门禁每窗口只计 1 次失败。
     * {@code UNLOCK_ACCEPTED} 时立刻停采并取消超时调度。
     */
    public FaceUnlockGate.Decision onRecognitionResult(String userId, double score, boolean matched) {
        Callback cb;
        FaceUnlockGate.Decision decision;
        boolean accepted = false;
        boolean expired = false;
        synchronized (this) {
            if (!windowOpen) {
                return FaceUnlockGate.Decision.REJECTED_OUTSIDE_WINDOW;
            }
            if (clock.elapsedRealtimeMs() >= windowDeadlineMs) {
                // 窗口已到期但超时任务尚未执行（调度延迟）：按超时收尾，绝不继续采图。
                cb = activeCallback;
                closeWindowLocked();
                expired = true;
                decision = FaceUnlockGate.Decision.REJECTED_OUTSIDE_WINDOW;
            } else {
                decision = gate.onRecognitionEvent(userId, score, !matched);
                cb = activeCallback;
                if (decision == FaceUnlockGate.Decision.UNLOCK_ACCEPTED) {
                    closeWindowLocked();
                    accepted = true;
                } else if (decision == FaceUnlockGate.Decision.REJECTED_OUTSIDE_WINDOW) {
                    // 门禁自身窗口到期（时钟/配置偏差）：同样立即停采收尾。
                    closeWindowLocked();
                    expired = true;
                }
            }
        }
        if (accepted) {
            stopCameraSafely();
            if (cb != null) {
                cb.onUnlocked(userId, score);
            }
        } else if (expired) {
            stopCameraSafely();
            if (cb != null) {
                cb.onWindowEnded();
            }
        } else if (decision != FaceUnlockGate.Decision.FAILURE_ALREADY_COUNTED && cb != null) {
            cb.onWindowFailed(decision);
        }
        return decision;
    }

    /** 取消活动窗口并停采（onPause/onDestroy/离开页面）；无活动窗口时幂等空操作。 */
    public void cancel() {
        boolean hadWindow;
        synchronized (this) {
            hadWindow = windowOpen;
            if (hadWindow) {
                closeWindowLocked();
            }
        }
        if (hadWindow) {
            stopCameraSafely();
        }
    }

    private void onTimeout(long token) {
        Callback cb;
        synchronized (this) {
            if (!windowOpen || token != windowToken) {
                return;
            }
            cb = activeCallback;
            closeWindowLocked();
        }
        stopCameraSafely();
        if (cb != null) {
            cb.onWindowEnded();
        }
    }

    /** 临界区内关闭窗口：关登记、关调度、关门禁窗口并递增令牌使旧超时任务失效。 */
    private void closeWindowLocked() {
        windowOpen = false;
        activeCallback = null;
        windowToken++;
        gate.closeRecognitionWindow();
        scheduler.cancel();
    }

    private void stopCameraSafely() {
        try {
            cameraDriver.stop();
        } catch (RuntimeException ignored) {
            // 停采失败也不能让窗口保持打开；状态已在临界区内关闭。
        }
    }

    private static void notifyRejected(Callback cb, String reasonCode) {
        if (cb != null) {
            cb.onWindowRejected(reasonCode);
        }
    }

    // ---------------------------------------------------------------------
    // 原生识别结果文本路由（静态入口，MainActivity.onNativeResult 最小转发）
    // ---------------------------------------------------------------------

    private static final Object ACTIVE_LOCK = new Object();
    private static WeakReference<AssistantFaceRecognitionBridge> activeBridge;

    /** 登记当前活动的锁屏识别桥（弱引用，避免持有已销毁 Activity 的引用）。 */
    public static void setActiveBridge(AssistantFaceRecognitionBridge bridge) {
        synchronized (ACTIVE_LOCK) {
            activeBridge = bridge == null ? null : new WeakReference<>(bridge);
        }
    }

    /** 清空当前活动桥；仅当登记的仍是 expected（或已失效）时才清，避免误清新实例。 */
    public static void clearActiveBridge(AssistantFaceRecognitionBridge expected) {
        synchronized (ACTIVE_LOCK) {
            AssistantFaceRecognitionBridge current = activeBridge == null ? null : activeBridge.get();
            if (current == null || current == expected) {
                activeBridge = null;
            }
        }
    }

    private static AssistantFaceRecognitionBridge getActiveBridge() {
        synchronized (ACTIVE_LOCK) {
            return activeBridge == null ? null : activeBridge.get();
        }
    }

    /**
     * 解析原生 {@code ResultPublisher} 结果文本并路由到活动桥：
     * <ul>
     *   <li>{@code VERIFIED <personId> <pct>%} → matched=true，分数归一化到 0..1；</li>
     *   <li>{@code AUTH_FAIL ...} → matched=false（计入窗口失败/退避）；</li>
     *   <li>JSON 结果（{@code {} 开头）仅从 {@code TopK.hits} 首个命中对象内取 {@code personId}
     *       与 {@code score}（不回退 {@code face.score}/{@code similarity}）；</li>
     *   <li>{@code NO_FACE}/{@code RECOGNIZING}/{@code FACES ...} 与畸形文本静默忽略。</li>
     * </ul>
     * 所有异常在入口吞掉，绝不向 {@code MainActivity.onNativeResult} 冒泡。
     */
    public static void dispatchNativeResult(String result) {
        try {
            dispatchNativeResultInternal(result);
        } catch (RuntimeException ignored) {
            // 识别文本畸形/桥回调异常绝不能影响既有 UI 识别事件回调。
        }
    }

    private static void dispatchNativeResultInternal(String raw) {
        if (raw == null) {
            return;
        }
        String s = raw.trim();
        if (s.isEmpty()) {
            return;
        }
        AssistantFaceRecognitionBridge bridge = getActiveBridge();
        if (bridge == null) {
            return;
        }
        if (s.charAt(0) == '{') {
            // 仅从 TopK.hits 的首个命中对象内配对 personId 与相似度分：真实 FaceInferOutcomeJson
            // 在 hits 之前还有 face.score（检测置信度），全文取首个 "score" 会误把检测分当相似度。
            Hit hit = parseFirstHit(s);
            if (hit == null) {
                return;
            }
            bridge.onRecognitionResult(hit.personId, hit.score, true);
            return;
        }
        if (s.startsWith("VERIFIED ")) {
            String[] parts = s.split("\\s+");
            if (parts.length < 2 || parts[1].isEmpty()) {
                return;
            }
            double score = parseVerifiedScore(parts);
            if (Double.isNaN(score)) {
                // 缺少/非法分数时忽略该事件，不按 0 分计入窗口失败，也不臆造分数。
                return;
            }
            bridge.onRecognitionResult(parts[1], score, true);
            return;
        }
        if ("AUTH_FAIL".equals(s) || s.startsWith("AUTH_FAIL ")) {
            bridge.onRecognitionResult("", 0.0, false);
        }
        // NO_FACE / RECOGNIZING / FACES ... 等非终态结果忽略。
    }

    /**
     * 解析 {@code VERIFIED <id> <pct>%} 的第三段：支持 {@code 92%}、{@code 0.92}、{@code 92}。
     * 缺失或非法返回 {@link Double#NaN}，调用方忽略该事件（不按 0 分计失败）。
     */
    private static double parseVerifiedScore(String[] parts) {
        if (parts.length < 3) {
            return Double.NaN;
        }
        String token = parts[2].trim();
        if (token.isEmpty()) {
            return Double.NaN;
        }
        boolean percent = token.endsWith("%");
        if (percent) {
            token = token.substring(0, token.length() - 1);
            if (token.isEmpty()) {
                return Double.NaN;
            }
        }
        try {
            double value = Double.parseDouble(token);
            if (Double.isNaN(value) || Double.isInfinite(value)) {
                return Double.NaN;
            }
            if (percent || value > 1.0) {
                value = value / 100.0;
            }
            if (value < 0.0 || value > 1.0) {
                return Double.NaN;
            }
            return value;
        } catch (NumberFormatException e) {
            return Double.NaN;
        }
    }

    /** 单个命中对象内共存的 personId 与相似度分。 */
    private static final class Hit {
        final String personId;
        final double score;

        Hit(String personId, double score) {
            this.personId = personId;
            this.score = score;
        }
    }

    /**
     * 仅从 {@code TopK.hits} 数组的首个命中对象内提取 {@code personId} 与 {@code score}
     * （FaceInferOutcomeJson 契约：hits[i].score 为检索相似度，top-level face.score 为检测置信度）。
     * 无命中/缺字段/越界分数返回 null（不臆造身份或分数）。
     */
    private static Hit parseFirstHit(String json) {
        int keyIdx = json.indexOf("\"hits\"");
        if (keyIdx < 0) {
            return null;
        }
        int i = skipWhitespace(json, keyIdx + "\"hits\"".length());
        if (i >= json.length() || json.charAt(i) != ':') {
            return null;
        }
        i = skipWhitespace(json, i + 1);
        if (i >= json.length() || json.charAt(i) != '[') {
            return null;
        }
        i = skipWhitespace(json, i + 1);
        if (i >= json.length() || json.charAt(i) != '{') {
            return null;
        }
        int objectEnd = findContainerEnd(json, i);
        if (objectEnd < 0) {
            return null;
        }
        String hitJson = json.substring(i, objectEnd + 1);
        String personId = jsonFirstStringField(hitJson, "personId");
        if (personId.isEmpty()) {
            return null;
        }
        double score = jsonFirstNumberField(hitJson, "score");
        if (Double.isNaN(score)) {
            return null;
        }
        if (score > 1.0) {
            score = score / 100.0;
        }
        if (score < 0.0 || score > 1.0) {
            return null;
        }
        return new Hit(personId, score);
    }

    private static int skipWhitespace(String s, int from) {
        int i = from;
        while (i < s.length() && Character.isWhitespace(s.charAt(i))) {
            i++;
        }
        return i;
    }

    /** 从 {@code opener}（'{' 或 '['）起扫描到配对闭合符，跳过字符串字面量；未闭合返回 -1。 */
    private static int findContainerEnd(String json, int opener) {
        int depth = 0;
        boolean inString = false;
        boolean escaped = false;
        for (int i = opener; i < json.length(); i++) {
            char c = json.charAt(i);
            if (inString) {
                if (escaped) {
                    escaped = false;
                } else if (c == '\\') {
                    escaped = true;
                } else if (c == '"') {
                    inString = false;
                }
                continue;
            }
            if (c == '"') {
                inString = true;
            } else if (c == '{' || c == '[') {
                depth++;
            } else if (c == '}' || c == ']') {
                depth--;
                if (depth == 0) {
                    return i;
                }
            }
        }
        return -1;
    }

    /** 查找 JSON 文本中首个任意深度的 {@code "key":"value"} 字符串值；缺失/非法返回空串。 */
    private static String jsonFirstStringField(String json, String key) {
        if (json == null || key.isEmpty()) {
            return "";
        }
        String needle = "\"" + key + "\"";
        int idx = json.indexOf(needle);
        if (idx < 0) {
            return "";
        }
        int i = idx + needle.length();
        while (i < json.length() && Character.isWhitespace(json.charAt(i))) i++;
        if (i >= json.length() || json.charAt(i) != ':') {
            return "";
        }
        i++;
        while (i < json.length() && Character.isWhitespace(json.charAt(i))) i++;
        if (i >= json.length() || json.charAt(i) != '"') {
            return "";
        }
        StringBuilder sb = new StringBuilder();
        int j = i + 1;
        while (j < json.length()) {
            char c = json.charAt(j);
            if (c == '\\' && j + 1 < json.length()) {
                sb.append(json.charAt(j + 1));
                j += 2;
                continue;
            }
            if (c == '"') {
                break;
            }
            sb.append(c);
            j++;
        }
        return sb.toString();
    }

    /** 查找 JSON 文本中首个 {@code "key":<number>} 数值；缺失/非法返回 NaN。 */
    private static double jsonFirstNumberField(String json, String key) {
        if (json == null || key.isEmpty()) {
            return Double.NaN;
        }
        String needle = "\"" + key + "\"";
        int idx = json.indexOf(needle);
        if (idx < 0) {
            return Double.NaN;
        }
        int i = idx + needle.length();
        while (i < json.length() && Character.isWhitespace(json.charAt(i))) i++;
        if (i >= json.length() || json.charAt(i) != ':') {
            return Double.NaN;
        }
        i++;
        while (i < json.length() && Character.isWhitespace(json.charAt(i))) i++;
        int start = i;
        while (i < json.length()) {
            char c = json.charAt(i);
            if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E') {
                i++;
            } else {
                break;
            }
        }
        if (i <= start) {
            return Double.NaN;
        }
        try {
            return Double.parseDouble(json.substring(start, i));
        } catch (NumberFormatException e) {
            return Double.NaN;
        }
    }
}
