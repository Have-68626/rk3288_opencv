#pragma once

// V4L2 格式枚举的纯逻辑层（Task 5a 复审）：把「ioctl 返回什么」与「枚举结果如何组装」
// 分开，使离散/步进/连续与失败回退可以在无摄像头环境下单测。
// 本头不包含 linux/videodev2.h，可在 Windows/宿主测试中编译；生产适配器负责把 ioctl
// 结果映射为下面的平台无关结构。

#include "rk_win/CameraSource.h"

#include <algorithm>
#include <cerrno>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace rk_win {
namespace detail {

enum class FrameSizeType { Discrete, Stepwise, Continuous };

struct FrameSize {
    FrameSizeType type = FrameSizeType::Discrete;
    int width = 0;
    int height = 0;
    int minWidth = 0;
    int maxWidth = 0;
    int stepWidth = 0;
    int minHeight = 0;
    int maxHeight = 0;
    int stepHeight = 0;
};

enum class FrameIntervalType { Discrete, Stepwise, Continuous };

struct FrameInterval {
    FrameIntervalType type = FrameIntervalType::Discrete;
    int numerator = 0;
    int denominator = 0;
    int minNumerator = 0;
    int minDenominator = 0;
    int maxNumerator = 0;
    int maxDenominator = 0;
    int stepNumerator = 0;
    int stepDenominator = 0;
};

struct FrameFormatSource {
    // index 从 0 递增；返回 false 表示枚举结束或该 pixelformat 不支持尺寸枚举。
    std::function<bool(unsigned index, FrameSize& out)> enumSize;
    // 对指定宽高枚举帧间隔；返回 false 表示结束或该尺寸不支持间隔枚举。
    std::function<bool(unsigned index, int width, int height, FrameInterval& out)> enumInterval;
    // 回退：当前/默认格式（VIDIOC_G_FMT + VIDIOC_G_PARM）。成功时返回宽、高、fps（未知为 0）。
    std::function<bool(int& width, int& height, int& fps)> current;
};

// v4l2_fract（秒/帧）→ fps；非法或超过 1000 返回 0。
inline int fpsFromFraction(int numerator, int denominator) {
    if (numerator <= 0 || denominator <= 0) return 0;
    const double fps = static_cast<double>(denominator) / static_cast<double>(numerator);
    if (!(fps > 0.0) || fps > 1000.0) return 0;
    return static_cast<int>(fps + 0.5);
}

// ioctl 的 EINTR 重试（V4L2 通用做法）。返回最后一次调用的结果。
template <typename Fn>
inline int retryOnEintr(Fn&& fn) {
    int rc;
    do {
        rc = fn();
    } while (rc == -1 && errno == EINTR);
    return rc;
}

inline std::vector<CameraFormat> buildCameraFormats(const std::wstring& subtype,
                                                    const FrameFormatSource& source) {
    std::vector<CameraFormat> out;

    auto add = [&](int width, int height, int fps) {
        if (width <= 0 || height <= 0 || fps <= 0) return;
        out.push_back(CameraFormat{width, height, fps, subtype});
    };

    auto addForSize = [&](int width, int height) {
        std::vector<int> fpsList;
        if (source.enumInterval) {
            for (unsigned index = 0;; ++index) {
                FrameInterval interval;
                if (!source.enumInterval(index, width, height, interval)) break;
                if (interval.type == FrameIntervalType::Discrete) {
                    const int fps = fpsFromFraction(interval.numerator, interval.denominator);
                    if (fps > 0) fpsList.push_back(fps);
                } else {
                    const int lo = fpsFromFraction(interval.minNumerator, interval.minDenominator);
                    const int hi = fpsFromFraction(interval.maxNumerator, interval.maxDenominator);
                    if (lo > 0) fpsList.push_back(lo);
                    if (hi > 0 && hi != lo) fpsList.push_back(hi);
                    break; // 步进/连续只取一项
                }
            }
        }
        if (fpsList.empty() && source.current) {
            int cw = 0;
            int ch = 0;
            int cf = 0;
            if (source.current(cw, ch, cf) && cf > 0) fpsList.push_back(cf);
        }
        std::sort(fpsList.begin(), fpsList.end());
        fpsList.erase(std::unique(fpsList.begin(), fpsList.end()), fpsList.end());
        for (const int fps : fpsList) add(width, height, fps);
    };

    bool anySize = false;
    FrameSize first;
    if (source.enumSize && source.enumSize(0, first)) {
        anySize = true;
        if (first.type == FrameSizeType::Discrete) {
            for (unsigned index = 0;; ++index) {
                FrameSize size;
                if (!source.enumSize(index, size)) break;
                addForSize(size.width, size.height);
            }
        } else {
            addForSize(first.minWidth, first.minHeight);
            if (first.maxWidth != first.minWidth || first.maxHeight != first.minHeight) {
                addForSize(first.maxWidth, first.maxHeight);
            }
        }
    }

    if (!anySize && source.current) {
        int width = 0;
        int height = 0;
        int fps = 0;
        if (source.current(width, height, fps)) add(width, height, fps);
    }

    std::sort(out.begin(), out.end(), [](const CameraFormat& a, const CameraFormat& b) {
        if (a.width != b.width) return a.width < b.width;
        if (a.height != b.height) return a.height < b.height;
        return a.fps < b.fps;
    });
    out.erase(std::unique(out.begin(), out.end(), [](const CameraFormat& a, const CameraFormat& b) {
        return a.width == b.width && a.height == b.height && a.fps == b.fps;
    }), out.end());
    return out;
}

}  // namespace detail
}  // namespace rk_win
