package com.example.rk3288_opencv;

import org.junit.Test;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertTrue;

/**
 * M4-5：隐藏预览的「同步遮蔽识别文字」判别用例。
 *
 * <p>策略本体是 {@link CameraForegroundService.HiddenPreviewPolicy}（纯函数 + {@code Ui} 接缝），
 * 本测试用一个记录型 FakeUi 断言视图状态机：隐藏时两条预览路径不可见、识别面板清空/隐藏、
 * 状态栏只剩通用「后台隐身运行中」文案（不含人名/得分），FLAG_SECURE 按偏好开启；
 * 而 RTMP 带框叠加帧消费端在推流活跃时仍判定为活跃。
 */
public class HiddenPreviewPrivacyTest {

    private static final class FakeUi implements CameraForegroundService.HiddenPreviewPolicy.Ui {
        Boolean previewVisible;
        Boolean recognitionPanelVisible;
        Boolean overlayVisible;
        Boolean flagSecure;
        String statusText;

        @Override public void setPreviewVisible(boolean visible) { previewVisible = visible; }
        @Override public void setRecognitionPanelVisible(boolean visible) { recognitionPanelVisible = visible; }
        @Override public void setOverlayVisible(boolean visible) { overlayVisible = visible; }
        @Override public void setStatusText(String text) { statusText = text; }
        @Override public void setFlagSecure(boolean enabled) { flagSecure = enabled; }
    }

    @Test
    public void hiddenPreviewMasksIdentityAndScoresButKeepsRtmpOverlayConsumer() {
        FakeUi ui = new FakeUi();
        CameraForegroundService.HiddenPreviewPolicy.apply(
                true, true, "Status: Running (CameraX / Cam 0) Alice 98%", ui);

        assertFalse("Surface/MonitorView 两条预览路径都必须隐藏", ui.previewVisible);
        assertFalse("识别事件面板必须隐藏/清空", ui.recognitionPanelVisible);
        assertFalse("叠加框状态文字必须隐藏", ui.overlayVisible);
        assertEquals(CameraForegroundService.HiddenPreviewPolicy.MASKED_STATUS_TEXT, ui.statusText);
        assertFalse("遮蔽文案不得包含人名", ui.statusText.contains("Alice"));
        assertFalse("遮蔽文案不得包含置信度", ui.statusText.contains("%") || ui.statusText.contains("98"));
        assertTrue("开启防截屏偏好时必须置 FLAG_SECURE", ui.flagSecure);
        assertTrue("RTMP 推流活跃时叠加帧消费端仍必须活跃",
                CameraForegroundService.HiddenPreviewPolicy.isRtmpOverlayConsumerActive(true));
        assertFalse("无 RTMP 推流时不得虚报叠加消费端",
                CameraForegroundService.HiddenPreviewPolicy.isRtmpOverlayConsumerActive(false));
    }

    @Test
    public void hiddenPreviewWithoutFlagSecureLeavesWindowCapturable() {
        FakeUi ui = new FakeUi();
        CameraForegroundService.HiddenPreviewPolicy.apply(
                true, false, "Status: Running", ui);

        assertFalse(ui.previewVisible);
        assertEquals(CameraForegroundService.HiddenPreviewPolicy.MASKED_STATUS_TEXT, ui.statusText);
        assertFalse("未开启防截屏偏好时不得强制 FLAG_SECURE", ui.flagSecure);
    }

    @Test
    public void disablingHiddenPreviewRestoresNormalUi() {
        FakeUi ui = new FakeUi();
        CameraForegroundService.HiddenPreviewPolicy.apply(
                false, true, "Status: Running (Cam 0)", ui);

        assertTrue(ui.previewVisible);
        assertTrue(ui.recognitionPanelVisible);
        assertTrue(ui.overlayVisible);
        assertEquals("Status: Running (Cam 0)", ui.statusText);
        assertFalse("恢复可见后必须清除 FLAG_SECURE", ui.flagSecure);
    }
}
