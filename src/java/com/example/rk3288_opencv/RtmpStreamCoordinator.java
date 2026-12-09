package com.example.rk3288_opencv;

import android.graphics.Bitmap;

import java.nio.ByteBuffer;

/**
 * RTMP 推流协调器（Task 2.1b）：推流状态、相机帧输入与 UI 统计文案。
 *
 * <p>从 {@code MainActivity} 拆出（原 {@code startRtmpPush/stopRtmpPush/stopRtmpCameraInput} 与
 * 三个字段）。语义与原实现逐条对齐：
 * <ul>
 *   <li>每次启动/停止都递增 {@code rtmpUiGeneration}，陈旧完成回调不得污染重启后的 UI；</li>
 *   <li>地址中的 userinfo、流密钥与查询参数一律不回显（提示文案只含状态）；</li>
 *   <li>相机推流必须把实际采集帧交给输入器，不得消耗 Bitmap 预览序列（由 nativeGetRtmpFrame 提供）。</li>
 * </ul>
 *
 * <p>线程约定：{@link #startRtmpPush()}/{@link #stopRtmpPush()}/{@link #onMonitoringStopped()}/
 * {@link #onHostDestroyed()} 在 UI 线程调用；内部回调统一经 {@link Host#runOnUiThread} 回到 UI 线程。
 */
final class RtmpStreamCoordinator {

    /** Activity 侧接缝。 */
    interface Host {
        boolean isFinishing();

        boolean isDestroyed();

        void runOnUiThread(Runnable callback);

        void showToast(String message, boolean longDuration);

        /** 输入框中的 RTMP URL（已 trim；空串表示未填写）。 */
        String rtmpUrl();

        /** 当前相机 ID；null 表示 Mock 源模式。 */
        String selectedCameraId();

        /** 当前 Mock 源路径；null 表示相机模式。 */
        String mockFilePath();

        boolean engineInitialized();

        boolean isRunning();

        boolean nativeGetRtmpFrame(Bitmap bitmap);
    }

    private final Host host;
    private final FfmpegRtmpPusher rtmpPusher = new FfmpegRtmpPusher();
    private RtmpCameraInput rtmpCameraInput;
    private long rtmpUiGeneration;

    RtmpStreamCoordinator(Host host) {
        this.host = host;
    }

    void startRtmpPush() {
        String url = host.rtmpUrl();
        if (url == null || url.isEmpty()) {
            host.showToast("请输入 RTMP URL", false);
            return;
        }

        final long generation = ++rtmpUiGeneration;
        stopRtmpCameraInput();
        rtmpPusher.stop();
        final RtmpCameraInput cameraInput;
        final String input;
        if (host.selectedCameraId() == null && host.mockFilePath() != null) {
            input = host.mockFilePath();
            cameraInput = null;
        } else {
            if (host.selectedCameraId() == null || !host.engineInitialized() || !host.isRunning()) {
                host.showToast("请先启动摄像头或设置 Mock 源", false);
                return;
            }
            try {
                cameraInput = new RtmpCameraInput(new RtmpCameraInput.FrameSource() {
                    private final Bitmap bitmap = Bitmap.createBitmap(640, 480, Bitmap.Config.ARGB_8888);
                    @Override public boolean readFrame(byte[] rgba) {
                        if (!host.nativeGetRtmpFrame(bitmap)) return false;
                        bitmap.copyPixelsToBuffer(ByteBuffer.wrap(rgba));
                        return true;
                    }
                    @Override public void close() { bitmap.recycle(); }
                }, 640, 480, 15, () -> host.runOnUiThread(() -> {
                    RtmpCameraInput current = rtmpCameraInput;
                    if (generation == rtmpUiGeneration && current != null && current.hasFailed()) rtmpPusher.stop();
                }));
                rtmpCameraInput = cameraInput;
                input = cameraInput.inputUrl();
            } catch (java.io.IOException | RuntimeException | LinkageError e) {
                host.showToast("相机推流初始化失败", true);
                return;
            }
        }

        // 地址中的 userinfo、路径流密钥和查询参数均可能敏感，界面不回显目标地址。
        host.showToast(cameraInput == null ? "正在启动推流"
                : "正在启动相机画面推流（含当前叠加，无音频）", false);
        FfmpegRtmpPusher.Callback completion = (success, code) -> host.runOnUiThread(() -> {
            if (cameraInput != null) {
                cameraInput.close();
                if (rtmpCameraInput == cameraInput) rtmpCameraInput = null;
            }
            if (generation != rtmpUiGeneration || host.isFinishing() || host.isDestroyed()) return;
            boolean inputFailed = cameraInput != null && cameraInput.hasFailed();
            host.showToast("推流结束 success=" + (success && !inputFailed)
                    + " code=" + (inputFailed ? "CAMERA_INPUT_FAILED" : code), true);
        });
        if (cameraInput == null) rtmpPusher.start(input, url, completion);
        else rtmpPusher.startCamera(input, 640, 480, 15, url, completion);
    }

    void stopRtmpPush() {
        ++rtmpUiGeneration;
        stopRtmpCameraInput();
        rtmpPusher.stop();
        host.showToast("已请求停止推流", false);
    }

    private void stopRtmpCameraInput() {
        RtmpCameraInput current = rtmpCameraInput;
        rtmpCameraInput = null;
        if (current != null) current.close();
    }

    /** 停止监控流时的清理（原 {@code performStopMonitoringFlowEffect} 中的 {@code rtmpPusher.stop()}）。 */
    void onMonitoringStopped() {
        rtmpPusher.stop();
    }

    /** 宿主销毁：作废在途回调、断开相机输入并停止推流（原 {@code onDestroy} 的 RTMP 段）。 */
    void onHostDestroyed() {
        ++rtmpUiGeneration;
        stopRtmpCameraInput();
        rtmpPusher.stop();
    }

    // ==================== 推流（RTMP）结束 ====================

    /**
     * M4-5：相机 RTMP 输入活跃即视为「带框叠加帧消费端」活跃。
     * 隐藏预览只停本机 Surface/Bitmap 渲染，不影响 nativeGetRtmpFrame 的独立消费。
     */
    boolean isRtmpOverlayConsumerActive() {
        return rtmpCameraInput != null;
    }
}
