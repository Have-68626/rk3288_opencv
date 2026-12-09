// 本地视频文件帧源实现（M4-1a）：OpenCV VideoCapture + 可选按目标帧率节流。
#include "vf_service/VideoFileSource.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <system_error>
#include <thread>
#include <utility>

#include <opencv2/videoio.hpp>

#include "vf_service/Platform.h"

namespace vf_service {

namespace {

std::uint64_t monotonicNow100ns() {
    static const auto epoch = std::chrono::steady_clock::now();
    const auto delta = std::chrono::steady_clock::now() - epoch;
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(delta).count() / 100);
}

}  // namespace

struct VideoFileSource::Impl {
    cv::VideoCapture cap;
    std::filesystem::path path;
    bool loop = false;
    int declaredFps = 0;
    int width = 0;
    int height = 0;
    std::chrono::milliseconds interval{0};
    std::chrono::steady_clock::time_point nextFrame{};
};

VideoFileSource::VideoFileSource() : impl_(std::make_unique<Impl>()) {}

VideoFileSource::~VideoFileSource() = default;

bool VideoFileSource::open(const FrameSourceSpec& spec, SourceOpenResult& out) {
    close();
    out = SourceOpenResult{};

    const std::filesystem::path path(spec.uri);
    std::error_code ec;
    if (path.empty() || !std::filesystem::is_regular_file(path, ec)) {
        out.category = ErrorCategory::BackendFailure;
        out.code = "file_not_found";
        out.message = "视频文件不存在: " + platform::utf8FromWide(path.wstring());
        return false;
    }

    if (!impl_->cap.open(platform::utf8FromWide(path.wstring()), cv::CAP_ANY) || !impl_->cap.isOpened()) {
        out.category = ErrorCategory::BackendFailure;
        out.code = "open_failed";
        out.message = "无法打开视频文件: " + platform::utf8FromWide(path.wstring());
        return false;
    }

    impl_->path = path;
    impl_->loop = spec.loop;
    impl_->declaredFps = spec.fps;
    impl_->width = static_cast<int>(impl_->cap.get(cv::CAP_PROP_FRAME_WIDTH));
    impl_->height = static_cast<int>(impl_->cap.get(cv::CAP_PROP_FRAME_HEIGHT));

    // 节流帧率优先取显式 spec.fps，否则沿用文件自身帧率（真实速率回放）。
    double throttleFps = 0.0;
    if (spec.fps > 0) {
        throttleFps = static_cast<double>(spec.fps);
    } else {
        const double fileFps = impl_->cap.get(cv::CAP_PROP_FPS);
        if (std::isfinite(fileFps) && fileFps > 0.0) throttleFps = fileFps;
    }
    if (throttleFps >= 1.0) {
        const auto intervalMs = static_cast<long long>(std::llround(1000.0 / throttleFps));
        impl_->interval = std::chrono::milliseconds(std::max<long long>(intervalMs, 0));
    } else {
        impl_->interval = std::chrono::milliseconds(0);
    }
    impl_->nextFrame = std::chrono::steady_clock::now();

    out.ok = true;
    out.category = ErrorCategory::None;
    out.code = "ok";
    return true;
}

void VideoFileSource::close() {
    if (impl_ && impl_->cap.isOpened()) impl_->cap.release();
    if (impl_) {
        impl_->path.clear();
        impl_->loop = false;
        impl_->declaredFps = 0;
        impl_->width = 0;
        impl_->height = 0;
        impl_->interval = std::chrono::milliseconds(0);
    }
}

bool VideoFileSource::isOpen() const { return impl_ && impl_->cap.isOpened(); }

bool VideoFileSource::readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTs100ns, FrameReadStatus& status) {
    status = FrameReadStatus{};
    if (!impl_ || !impl_->cap.isOpened()) {
        status.kind = FrameReadStatusKind::Error;
        status.category = ErrorCategory::BackendFailure;
        status.code = "not_open";
        status.message = "视频文件未打开";
        return false;
    }

    if (impl_->interval.count() > 0) {
        const auto now = std::chrono::steady_clock::now();
        if (now < impl_->nextFrame) {
            std::this_thread::sleep_for(impl_->nextFrame - now);
        }
        const auto afterWait = std::chrono::steady_clock::now();
        impl_->nextFrame += impl_->interval;
        // 读取/解码落后超过一个间隔时重置基准，避免补帧式突发。
        if (impl_->nextFrame < afterWait) impl_->nextFrame = afterWait + impl_->interval;
    }

    cv::Mat frame;
    if (!impl_->cap.read(frame) || frame.empty()) {
        if (impl_->loop) {
            // 回到文件头重读；部分后端 set 失败时重新 open 作为兜底。
            frame.release();
            if (impl_->cap.set(cv::CAP_PROP_POS_FRAMES, 0)) {
                impl_->cap.read(frame);
            }
            if (frame.empty()) {
                impl_->cap.open(platform::utf8FromWide(impl_->path.wstring()), cv::CAP_ANY);
                if (impl_->cap.isOpened()) impl_->cap.read(frame);
            }
            if (frame.empty()) {
                status.kind = FrameReadStatusKind::Error;
                status.category = ErrorCategory::BackendFailure;
                status.code = "rewind_failed";
                status.message = "视频循环回到文件头失败: " + platform::utf8FromWide(impl_->path.wstring());
                return false;
            }
        } else {
            status.kind = FrameReadStatusKind::EndOfStream;
            status.category = ErrorCategory::None;
            status.code = "end_of_stream";
            status.message = "视频已播放完毕";
            return false;
        }
    }

    outBgr = frame;
    impl_->width = frame.cols;
    impl_->height = frame.rows;
    outTs100ns = monotonicNow100ns();

    status.kind = FrameReadStatusKind::Ok;
    status.category = ErrorCategory::None;
    status.code = "ok";
    return true;
}

SourceInfo VideoFileSource::info() const {
    SourceInfo si;
    si.type = FrameSourceType::VideoFile;
    if (impl_) {
        si.width = impl_->width;
        si.height = impl_->height;
        si.fps = impl_->declaredFps;
        si.displayName = impl_->path.wstring();
    }
    return si;
}

}  // namespace vf_service
