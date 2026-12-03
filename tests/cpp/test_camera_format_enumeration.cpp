#include <gtest/gtest.h>

#include "rk_win/CameraFormatEnumeration.h"

#include <cerrno>
#include <vector>

namespace {

using rk_win::CameraFormat;
using rk_win::detail::FrameFormatSource;
using rk_win::detail::FrameInterval;
using rk_win::detail::FrameIntervalType;
using rk_win::detail::FrameSize;
using rk_win::detail::FrameSizeType;
using rk_win::detail::buildCameraFormats;
using rk_win::detail::fpsFromFraction;
using rk_win::detail::retryOnEintr;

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
    FrameFormatSource source;
    source.enumSize = [&](unsigned index, FrameSize& out) {
        if (index >= sizes.size()) return false;
        out = sizes[index];
        return true;
    };
    source.enumInterval = [](unsigned index, int /*width*/, int /*height*/, FrameInterval& out) {
        if (index == 0) { out = discreteInterval(1, 30); return true; }
        if (index == 1) { out = discreteInterval(1, 15); return true; }
        return false;
    };
    const auto formats = buildCameraFormats(L"YUYV", source);
    ASSERT_EQ(formats.size(), 4u);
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

}  // namespace
