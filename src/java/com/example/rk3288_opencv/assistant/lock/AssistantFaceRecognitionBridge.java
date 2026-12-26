package com.example.rk3288_opencv.assistant.lock;

import com.example.rk3288_opencv.assistant.ElapsedRealtimeClock;

import java.lang.ref.WeakReference;

/**
 * W4-1（E-01）：2A 人脸解锁识别事件桥与按需 10s 相机窗口。
 *
 * <p>纯 Java 逻辑（不引用 Android 类型），通过构造器注入单调时钟、门禁、能力探测、
 * 相机驱动与调度器，JVM 单测可完全控制时间与相机启停：
 * <ul>
 *   <li>{@link #isAvailable()} 严格 fail-closed：模型、模板库与授权白名单任一缺失即 false；</li>
 *   <li>{@link #startWindow(long, Callback)} 才按需启动相机，成功后调度超时任务；</li>
 *   <li>授权命中（{@code UNLOCK_ACCEPTED}）立刻停采并取消超时，不等窗口结束；</li>
 *   <li>非白名单/低分/{@code AUTH_FAIL} 经 {@link FaceUnlockGate} 原样计数，窗口继续；</li>
 *   <li>超时、{@link #cancel()}（锁屏页 onPause/onDestroy）一律停采，且 cancel 幂等。</li>
 * </ul>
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
     *   <li>JSON 结果（{@code {} 开头）尽力提取首个 {@code personId} 与 {@code score}/{@code similarity}；</li>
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
