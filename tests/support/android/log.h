#pragma once

// 宿主（非 Android）上编译 JNI 包装层时的最小 <android/log.h> 替身。
// 只提供被测代码用到的常量与可变参数函数；输出丢弃，不影响断言。

enum {
    ANDROID_LOG_UNKNOWN = 0,
    ANDROID_LOG_DEFAULT = 1,
    ANDROID_LOG_VERBOSE = 2,
    ANDROID_LOG_DEBUG = 3,
    ANDROID_LOG_INFO = 4,
    ANDROID_LOG_WARN = 5,
    ANDROID_LOG_ERROR = 6,
    ANDROID_LOG_FATAL = 7,
    ANDROID_LOG_SILENT = 8,
};

static inline int __android_log_print(int, const char*, const char*, ...) {
    return 0;
}

static inline int __android_log_write(int, const char*, const char*) {
    return 0;
}
