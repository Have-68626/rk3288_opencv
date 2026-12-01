package com.example.rk3288_opencv;

/**
 * 相机会话协调器（Task 2.1b）：双采集控制器（Camera2 / CameraX）的选择、启动门槛与停止。
 *
 * <p>从 {@code MainActivity} 拆出：Activity 只负责「何时启动/停止监控」与 native 外部输入开关，
 * 本类负责「用哪个采集控制器、启动是否成功、当前源代次/名称」。启动失败时 active 保留到调用方
 * 读取 {@link #activeName()} 上报后再 {@link #reset()} 清空（顺序与拆出前逐条对齐）。
 *
 * <p>线程约定：与拆出前一致——只在主线程调用（启动/停止监控流、诊断文本、销毁清理）。
 */
final class CameraSessionCoordinator {

    private final CaptureController camera2;
    private final CaptureController cameraX;
    private CaptureScheme scheme = CaptureScheme.CAMERA2;
    private CaptureController active;

    CameraSessionCoordinator(CaptureController camera2, CaptureController cameraX) {
        this.camera2 = camera2;
        this.cameraX = cameraX;
    }

    /**
     * 选择并启动采集控制器；{@code schemeOrNull} 为空时回退 Camera2（与原实现一致）。
     *
     * <p>启动失败时**保留** active 引用，使调用方能先读取失败控制器名称（原实现的
     * {@code capName} 语义）再调用 {@link #reset()} 清空——与拆出前的顺序逐条对齐。
     *
     * @return 是否启动成功。
     */
    boolean start(String cameraId, CaptureScheme schemeOrNull) {
        scheme = schemeOrNull == null ? CaptureScheme.CAMERA2 : schemeOrNull;
        active = (scheme == CaptureScheme.CAMERAX) ? cameraX : camera2;
        return active != null && active.start(cameraId);
    }

    /** 清空 active 引用（启动失败已上报后调用；不调用 stop，与原实现的失败分支一致）。 */
    void reset() {
        active = null;
    }

    /** 停止当前采集控制器；幂等，异常按原实现吞掉（停止路径不得因采集层异常中断）。 */
    void stop() {
        if (active != null) {
            try {
                active.stop();
            } catch (Exception ignored) {
            }
            active = null;
        }
    }

    boolean hasActive() {
        return active != null;
    }

    CaptureController active() {
        return active;
    }

    /** 当前采集控制器名称；无活动控制器时为 {@code "N/A"}（诊断与失败上报共用）。 */
    String activeName() {
        return active != null ? active.name() : "N/A";
    }

    CaptureScheme scheme() {
        return scheme;
    }

    /** 源代次（诊断文本用）；无活动控制器时为 0。 */
    long sourceEpoch() {
        return active != null ? active.currentSourceEpoch() : 0L;
    }
}
