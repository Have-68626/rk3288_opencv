package com.example.rk3288_opencv.assistant.lock;

/** D11 设备锁状态（A4-1，设计规格 §6.2）。 */
public enum DeviceLockState {
    /** 锁定态：仅公开信息流 + 认证入口，默认停相机，Lock Task 锁死全屏。 */
    LOCKED,
    /** 解锁态：助手前台，完整信息流 + 待办交互，已停采省电。 */
    UNLOCKED_ASSISTANT,
    /** 解锁后切至后台：工控机原有桌面与其他应用，继续无操作回锁计时。 */
    UNLOCKED_BACKGROUND,
    /** 解锁后白名单投屏应用（如 spacedesk）前台：暂停回锁计时且不唤醒相机。 */
    UNLOCKED_MIRROR_WHITELIST,
}
