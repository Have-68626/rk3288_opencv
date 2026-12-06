/**
 * @file EnvCompat.h
 * @brief M2-1 环境变量兼容桥：先读 VF_*，未设置时回退 RK_*，并对旧名做一次去重告警。
 *
 * 设计约束（见 docs/specs/2026-12-05-vision-core-service-evolution-design.md §5.3）：
 *  - 优先级：VF_*（主） > RK_*（旧） > 默认值；
 *  - 旧名命中时只提示一次，避免每帧/每次查询刷屏；
 *  - 告警出口可注入（默认不输出）：生产侧在 M2-2 接入 vflog，测试用替身验证去重，
 *    本头因此不强制依赖日志实现，可在无 OpenCV 的核心单测目标中独立编译。
 */
#pragma once

#include <cstdlib>
#include <mutex>
#include <optional>
#include <set>
#include <string>

namespace vf_core {

using EnvWarningSink = void (*)(const char* legacyName, const char* primaryName);

// 告警出口（可注入；默认 nullptr ⇒ 不输出）。跨 TU 共享同一实例。
inline EnvWarningSink& envWarningSinkStorage() {
    static EnvWarningSink sink = nullptr;
    return sink;
}

inline void setEnvWarningSink(EnvWarningSink sink) {
    envWarningSinkStorage() = sink;
}

// VF_* 优先；未设置时回退 RK_*（同一次进程内每个旧名只告警一次）。
// 两者都未设置返回 std::nullopt，由调用方决定默认值。
inline std::optional<std::string> getEnvWithFallback(const char* primaryName,
                                                     const char* legacyName = nullptr) {
    if (primaryName != nullptr && primaryName[0] != '\0') {
        if (const char* value = std::getenv(primaryName)) {
            return std::string(value);
        }
    }
    if (legacyName == nullptr || legacyName[0] == '\0') {
        return std::nullopt;
    }
    const char* legacyValue = std::getenv(legacyName);
    if (legacyValue == nullptr) {
        return std::nullopt;
    }
    bool firstUse = false;
    {
        static std::mutex mu;
        static std::set<std::string> warned;
        std::lock_guard<std::mutex> lock(mu);
        firstUse = warned.insert(legacyName).second;
    }
    if (firstUse) {
        if (const auto sink = envWarningSinkStorage()) {
            sink(legacyName, primaryName);
        }
    }
    return std::string(legacyValue);
}

}  // namespace vf_core

// ── M2-1 过渡宏：新代码可先读 VF_HAVE_*，实际取值暂由 RK_HAVE_* 提供 ──
// 仅在旧宏已定义且新宏未定义时镜像，避免覆盖显式传入的 VF_HAVE_*。
#if defined(RK_HAVE_NCNN) && !defined(VF_HAVE_NCNN)
#define VF_HAVE_NCNN RK_HAVE_NCNN
#endif
#if defined(RK_HAVE_MPP) && !defined(VF_HAVE_MPP)
#define VF_HAVE_MPP RK_HAVE_MPP
#endif
#if defined(RK_HAVE_QUALCOMM) && !defined(VF_HAVE_QUALCOMM)
#define VF_HAVE_QUALCOMM RK_HAVE_QUALCOMM
#endif
#if defined(RK_HAVE_LIBYUV) && !defined(VF_HAVE_LIBYUV)
#define VF_HAVE_LIBYUV RK_HAVE_LIBYUV
#endif
#if defined(RK_HAVE_INT8_MODELS) && !defined(VF_HAVE_INT8_MODELS)
#define VF_HAVE_INT8_MODELS RK_HAVE_INT8_MODELS
#endif
