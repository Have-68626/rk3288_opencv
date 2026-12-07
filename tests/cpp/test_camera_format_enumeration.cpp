#include <gtest/gtest.h>

#include "vf_service/CameraFormatEnumeration.h"

#include <algorithm>
#include <cerrno>
#include <utility>
#include <vector>

namespace {

using vf_service::CameraFormat;
using vf_service::detail::FrameFormatSource;
using vf_service::detail::FrameInterval;
using vf_service::detail::FrameIntervalType;
using vf_service::detail::FrameSize;
using vf_service::detail::FrameSizeType;
using vf_service::detail::buildCameraFormats;
using vf_service::detail::fpsFromFraction;
using vf_service::detail::retryOnEintr;

FrameSize discreteSize(int width, int height) {
    FrameSize size;
    size.type = FrameSizeType::Discrete;
    size.width = width;
    size.height = height;
    return size;
}

FrameInterval discreteInterval(int numerator, int denominator) {
    FrameInterval interval;
    interval.type = FrameIntervalType::Discrete;
    interval.numerator = numerator;
    interval.denominator = denominator;
    return interval;
}

TEST(CameraFormatEnumeration, DiscreteSizesAndIntervals) {
    const std::vector<FrameSize> sizes = {discreteSize(640, 480), discreteSize(1280, 720)};
    std::vector<std::pair<int, int>> requested;
    FrameFormatSource source;
    source.enumSize = [&](unsigned index, FrameSize& out) {
        if (index >= sizes.size()) return false;
        out = sizes[index];
        return true;
    };
    source.enumInterval = [&](unsigned index, int width, int height, FrameInterval& out) {
        requested.emplace_back(width, height);
        if (index == 0) { out = discreteInterval(1, 30); return true; }
        if (index == 1) { out = discreteInterval(1, 15); return true; }
        return false;
    };
    const auto formats = buildCameraFormats(L"YUYV", source);
    ASSERT_EQ(formats.size(), 4u);
    const auto asked640 = std::find(requested.begin(), requested.end(), std::make_pair(640, 480));
    const auto asked1280 = std::find(requested.begin(), requested.end(), std::make_pair(1280, 720));
    EXPECT_NE(asked640, requested.end());
    EXPECT_NE(asked1280, requested.end());
    EXPECT_EQ(formats[0].width, 640);
    EXPECT_EQ(formats[0].height, 480);
    EXPECT_EQ(formats[0].fps, 15);
    EXPECT_EQ(formats[3].width, 1280);
    EXPECT_EQ(formats[3].height, 720);
    EXPECT_EQ(formats[3].fps, 30);
}

TEST(CameraFormatEnumeration, StepwiseUsesMinAndMaxSizesAndFps) {
    FrameFormatSource source;
    source.enumSize = [](unsigned index, FrameSize& out) {
        if (index != 0) return false;
        out.type = FrameSizeType::Stepwise;
        out.minWidth = 320;
        out.minHeight = 240;
        out.maxWidth = 1920;
        out.maxHeight = 1080;
        out.stepWidth = 8;
        out.stepHeight = 8;
        return true;
    };
    source.enumInterval = [](unsigned index, int, int, FrameInterval& out) {
        if (index != 0) return false;
        out.type = FrameIntervalType::Stepwise;
        out.minNumerator = 1;
        out.minDenominator = 60;
        out.maxNumerator = 1;
        out.maxDenominator = 15;
        return true;
    };
    const auto formats = buildCameraFormats(L"YUYV", source);
    ASSERT_EQ(formats.size(), 4u);
    EXPECT_EQ(formats[0].width, 320);
    EXPECT_EQ(formats[0].fps, 15);
    EXPECT_EQ(formats[3].width, 1920);
    EXPECT_EQ(formats[3].fps, 60);
}

TEST(CameraFormatEnumeration, FallsBackToCurrentFormat) {
    FrameFormatSource source;
    source.enumSize = [](unsigned, FrameSize&) { return false; };
    source.enumInterval = [](unsigned, int, int, FrameInterval&) { return false; };
    source.current = [](int& width, int& height, int& fps) {
        width = 800;
        height = 600;
        fps = 25;
        return true;
    };
    const auto formats = buildCameraFormats(L"YUYV", source);
    ASSERT_EQ(formats.size(), 1u);
    EXPECT_EQ(formats[0].width, 800);
    EXPECT_EQ(formats[0].height, 600);
    EXPECT_EQ(formats[0].fps, 25);
}

TEST(CameraFormatEnumeration, NoCurrentFormatProducesNoZeroSizedEntry) {
    FrameFormatSource source;
    source.enumSize = [](unsigned, FrameSize&) { return false; };
    source.enumInterval = [](unsigned, int, int, FrameInterval&) { return false; };
    source.current = [](int&, int&, int&) { return false; };
    EXPECT_TRUE(buildCameraFormats(L"YUYV", source).empty());
}

TEST(CameraFormatEnumeration, FpsFromFractionBounds) {
    EXPECT_EQ(fpsFromFraction(1, 30), 30);
    EXPECT_EQ(fpsFromFraction(1, 15), 15);
    EXPECT_EQ(fpsFromFraction(0, 30), 0);
    EXPECT_EQ(fpsFromFraction(1, 0), 0);
    EXPECT_EQ(fpsFromFraction(1, 1001), 0); // > 1000 fps
}

TEST(CameraFormatEnumeration, RetryOnEintrRetriesThenSucceeds) {
    int calls = 0;
    const int rc = retryOnEintr([&] {
        ++calls;
        if (calls < 3) {
            errno = EINTR;
            return -1;
        }
        return 0;
    });
    EXPECT_EQ(rc, 0);
    EXPECT_EQ(calls, 3);
}

TEST(CameraFormatEnumeration, V4l2MappingPreservesTypeAndBounds) {
    const auto sizeDiscrete = vf_service::detail::makeFrameSize(1, 640, 480, 0, 0, 0, 0, 0, 0);
    EXPECT_EQ(sizeDiscrete.type, FrameSizeType::Discrete);
    EXPECT_EQ(sizeDiscrete.width, 640);
    EXPECT_EQ(sizeDiscrete.height, 480);

    const auto sizeContinuous = vf_service::detail::makeFrameSize(2, 0, 0, 320, 1920, 8, 240, 1080, 8);
    EXPECT_EQ(sizeContinuous.type, FrameSizeType::Continuous);
    EXPECT_EQ(sizeContinuous.minWidth, 320);
    EXPECT_EQ(sizeContinuous.maxHeight, 1080);

    const auto sizeStepwise = vf_service::detail::makeFrameSize(3, 0, 0, 320, 1920, 8, 240, 1080, 8);
    EXPECT_EQ(sizeStepwise.type, FrameSizeType::Stepwise);

    const auto intervalDiscrete = vf_service::detail::makeFrameInterval(1, 1, 30, 0, 0, 0, 0, 0, 0);
    EXPECT_EQ(intervalDiscrete.type, FrameIntervalType::Discrete);
    EXPECT_EQ(intervalDiscrete.denominator, 30);

    const auto intervalContinuous = vf_service::detail::makeFrameInterval(2, 0, 0, 1, 60, 1, 15, 1, 1);
    EXPECT_EQ(intervalContinuous.type, FrameIntervalType::Continuous);
    EXPECT_EQ(intervalContinuous.maxDenominator, 15);

    EXPECT_EQ(vf_service::detail::makeFrameInterval(3, 0, 0, 1, 60, 1, 15, 1, 1).type,
              FrameIntervalType::Stepwise);
}

TEST(CameraFormatEnumeration, ContinuousUsesMinAndMaxSizesAndFps) {
    FrameFormatSource source;
    source.enumSize = [](unsigned index, FrameSize& out) {
        if (index != 0) return false;
        out.type = FrameSizeType::Continuous;
        out.minWidth = 320;
        out.minHeight = 240;
        out.maxWidth = 1920;
        out.maxHeight = 1080;
        return true;
    };
    source.enumInterval = [](unsigned index, int, int, FrameInterval& out) {
        if (index != 0) return false;
        out.type = FrameIntervalType::Continuous;
        out.minNumerator = 1;
        out.minDenominator = 60;
        out.maxNumerator = 1;
        out.maxDenominator = 15;
        return true;
    };
    const auto formats = buildCameraFormats(L"YUYV", source);
    ASSERT_EQ(formats.size(), 4u);
    EXPECT_EQ(formats[0].width, 320);
    EXPECT_EQ(formats[3].width, 1920);
}

TEST(CameraFormatEnumeration, CurrentFpsNotAppliedToDifferentSize) {
    FrameFormatSource source;
    source.enumSize = [](unsigned index, FrameSize& out) {
        if (index != 0) return false;
        out = discreteSize(640, 480);
        return true;
    };
    source.enumInterval = [](unsigned, int, int, FrameInterval&) { return false; };
    source.current = [](int& width, int& height, int& fps) {
        width = 1920;
        height = 1080;
        fps = 30;
        return true;
    };
    const auto formats = buildCameraFormats(L"YUYV", source);
    // 允许整体回退到当前格式（1920x1080@30），但不得把该 fps 挂到枚举出的 640x480 上。
    for (const auto& f : formats) {
        EXPECT_FALSE(f.width == 640 && f.height == 480)
            << "不得把当前 1080p 格式的 fps 套到 640x480";
    }
    ASSERT_EQ(formats.size(), 1u);
    EXPECT_EQ(formats[0].width, 1920);
    EXPECT_EQ(formats[0].height, 1080);
}

TEST(CameraFormatEnumeration, CurrentFpsAppliedToMatchingSize) {
    FrameFormatSource source;
    source.enumSize = [](unsigned index, FrameSize& out) {
        if (index != 0) return false;
        out = discreteSize(640, 480);
        return true;
    };
    source.enumInterval = [](unsigned, int, int, FrameInterval&) { return false; };
    source.current = [](int& width, int& height, int& fps) {
        width = 640;
        height = 480;
        fps = 30;
        return true;
    };
    const auto formats = buildCameraFormats(L"YUYV", source);
    ASSERT_EQ(formats.size(), 1u);
    EXPECT_EQ(formats[0].fps, 30);
}

TEST(CameraFormatEnumeration, RetryOnEintrDoesNotRetryOtherErrors) {
    int calls = 0;
    const int rc = retryOnEintr([&] {
        ++calls;
        errno = EIO;
        return -1;
    });
    EXPECT_EQ(rc, -1);
    EXPECT_EQ(calls, 1);
}

TEST(CameraFormatEnumeration, DiscreteSizeDoesNotCallIndexZeroTwice) {
    std::vector<unsigned> sizeCalls;
    FrameFormatSource source;
    source.enumSize = [&](unsigned index, FrameSize& out) {
        sizeCalls.push_back(index);
        if (index >= 2) return false;
        out = discreteSize(index == 0 ? 640 : 1280, index == 0 ? 480 : 720);
        return true;
    };
    source.enumInterval = [](unsigned index, int, int, FrameInterval& out) {
        if (index != 0) return false;
        out = discreteInterval(1, 30);
        return true;
    };
    buildCameraFormats(L"YUYV", source);
    EXPECT_EQ(std::count(sizeCalls.begin(), sizeCalls.end(), 0u), 1)
        << "index 0 只能枚举一次，不得为取 first 重复调用";
}

TEST(CameraFormatEnumeration, NonPositiveSizeSkipsIntervalEnumeration) {
    int intervalCalls = 0;
    FrameFormatSource source;
    source.enumSize = [](unsigned index, FrameSize& out) {
        if (index != 0) return false;
        out = discreteSize(0, 480); // 非法宽度
        return true;
    };
    source.enumInterval = [&](unsigned, int, int, FrameInterval& out) {
        ++intervalCalls;
        out = discreteInterval(1, 30);
        return true;
    };
    const auto formats = buildCameraFormats(L"YUYV", source);
    EXPECT_EQ(intervalCalls, 0);
    EXPECT_TRUE(formats.empty());
}

}  // namespace
