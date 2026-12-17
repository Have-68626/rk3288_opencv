package com.example.rk3288_opencv.assistant.lock;

import android.app.admin.DeviceAdminReceiver;
import android.content.Context;
import android.content.Intent;
import android.util.Log;

/**
 * 桌面助手设备管理器接收器（A4-2）：配合一次性 {@code dpm set-device-owner} 授权，
 * 为 {@link KioskLockController} 的 Lock Task 主路径提供 DeviceAdmin 身份。
 */
public class AssistantDeviceAdminReceiver extends DeviceAdminReceiver {

    private static final String TAG = "AssistantDeviceAdmin";

    @Override
    public void onEnabled(Context context, Intent intent) {
        super.onEnabled(context, intent);
        Log.i(TAG, "onEnabled");
    }

    @Override
    public void onDisabled(Context context, Intent intent) {
        super.onDisabled(context, intent);
        Log.i(TAG, "onDisabled");
    }

    @Override
    public CharSequence onDisableRequested(Context context, Intent intent) {
        return "关闭设备管理器将解除桌面助手设备锁保护";
    }
}
