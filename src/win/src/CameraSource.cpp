#include "rk_win/CameraSource.h"
#include "rk_win/Platform.h"

#ifdef _WIN32
#include "rk_win/MfCamera.h"
#else
#include <opencv2/videoio.hpp>

#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <filesystem>

#include "ScopedFd.h"
#include "rk_win/CameraFormatEnumeration.h"
#endif

namespace rk_win {

#ifdef _WIN32

std::unique_ptr<ICameraSource> createCameraSource() {
    return std::make_unique<MfCamera>();
}

std::vector<CameraDevice> enumerateCameraDevices() {
    return MfCamera::enumerateDevices();
}

#else

namespace {

// Task 5a（P-LNX-02）：V4L2 设备枚举辅助。全部是只读 ioctl；打开失败/非采集节点一律跳过。
std::wstring fourccToWide(std::uint32_t pixelFormat) {
    const wchar_t chars[4] = {
        static_cast<wchar_t>(pixelFormat & 0xFFu),
        static_cast<wchar_t>((pixelFormat >> 8) & 0xFFu),
        static_cast<wchar_t>((pixelFormat >> 16) & 0xFFu),
        static_cast<wchar_t>((pixelFormat >> 24) & 0xFFu),
    };
    std::wstring out;
    for (const wchar_t c : chars) {
        if (c) out.push_back(c);
    }
    return out;
}

int xioctl(int fd, unsigned long request, void* arg) {
    return detail::retryOnEintr([&] { return ::ioctl(fd, request, arg); });
}

detail::FrameInterval mapInterval(const v4l2_frmivalenum& in) {
    detail::FrameInterval out;
    switch (in.type) {
        case V4L2_FRMIVAL_TYPE_DISCRETE:
            out.type = detail::FrameIntervalType::Discrete;
            out.numerator = static_cast<int>(in.discrete.numerator);
            out.denominator = static_cast<int>(in.discrete.denominator);
            break;
        case V4L2_FRMIVAL_TYPE_CONTINUOUS:
            out.type = detail::FrameIntervalType::Continuous;
            out.minNumerator = static_cast<int>(in.stepwise.min.numerator);
            out.minDenominator = static_cast<int>(in.stepwise.min.denominator);
            out.maxNumerator = static_cast<int>(in.stepwise.max.numerator);
            out.maxDenominator = static_cast<int>(in.stepwise.max.denominator);
            out.stepNumerator = static_cast<int>(in.stepwise.step.numerator);
            out.stepDenominator = static_cast<int>(in.stepwise.step.denominator);
            break;
        default:
            out.type = detail::FrameIntervalType::Stepwise;
            out.minNumerator = static_cast<int>(in.stepwise.min.numerator);
            out.minDenominator = static_cast<int>(in.stepwise.min.denominator);
            out.maxNumerator = static_cast<int>(in.stepwise.max.numerator);
            out.maxDenominator = static_cast<int>(in.stepwise.max.denominator);
            out.stepNumerator = static_cast<int>(in.stepwise.step.numerator);
            out.stepDenominator = static_cast<int>(in.stepwise.step.denominator);
            break;
    }
    return out;
}

detail::FrameSize mapSize(const v4l2_frmsizeenum& in) {
    detail::FrameSize out;
    switch (in.type) {
        case V4L2_FRMSIZE_TYPE_DISCRETE:
            out.type = detail::FrameSizeType::Discrete;
            out.width = static_cast<int>(in.discrete.width);
            out.height = static_cast<int>(in.discrete.height);
            break;
        case V4L2_FRMSIZE_TYPE_CONTINUOUS:
            out.type = detail::FrameSizeType::Continuous;
            out.minWidth = static_cast<int>(in.stepwise.min_width);
            out.maxWidth = static_cast<int>(in.stepwise.max_width);
            out.stepWidth = static_cast<int>(in.stepwise.step_width);
            out.minHeight = static_cast<int>(in.stepwise.min_height);
            out.maxHeight = static_cast<int>(in.stepwise.max_height);
            out.stepHeight = static_cast<int>(in.stepwise.step_height);
            break;
        default:
            out.type = detail::FrameSizeType::Stepwise;
            out.minWidth = static_cast<int>(in.stepwise.min_width);
            out.maxWidth = static_cast<int>(in.stepwise.max_width);
            out.stepWidth = static_cast<int>(in.stepwise.step_width);
            out.minHeight = static_cast<int>(in.stepwise.min_height);
            out.maxHeight = static_cast<int>(in.stepwise.max_height);
            out.stepHeight = static_cast<int>(in.stepwise.step_height);
            break;
    }
    return out;
}

std::vector<CameraFormat> readFormats(int fd, std::uint32_t pixelFormat, const std::wstring& subtype) {
    detail::FrameFormatSource source;
    source.enumSize = [fd, pixelFormat](unsigned index, detail::FrameSize& out) {
        v4l2_frmsizeenum size{};
        size.index = index;
        size.pixel_format = pixelFormat;
        if (xioctl(fd, VIDIOC_ENUM_FRAMESIZES, &size) != 0) return false;
        out = mapSize(size);
        return true;
    };
    source.enumInterval = [fd, pixelFormat](unsigned index, int width, int height,
                                           detail::FrameInterval& out) {
        v4l2_frmivalenum interval{};
        interval.index = index;
        interval.pixel_format = pixelFormat;
        interval.width = static_cast<std::uint32_t>(width);
        interval.height = static_cast<std::uint32_t>(height);
        if (xioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &interval) != 0) return false;
        out = mapInterval(interval);
        return true;
    };
    source.current = [fd](int& width, int& height, int& fps) {
        v4l2_format format{};
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(fd, VIDIOC_G_FMT, &format) != 0) return false;
        width = static_cast<int>(format.fmt.pix.width);
        height = static_cast<int>(format.fmt.pix.height);
        fps = 0;
        v4l2_streamparm parm{};
        parm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (xioctl(fd, VIDIOC_G_PARM, &parm) == 0) {
            const auto& tf = parm.parm.capture.timeperframe;
            fps = detail::fpsFromFraction(static_cast<int>(tf.numerator),
                                          static_cast<int>(tf.denominator));
        }
        return width > 0 && height > 0;
    };
    return detail::buildCameraFormats(subtype, source);
}

void appendFormats(int fd, std::vector<CameraFormat>& out) {
    v4l2_fmtdesc desc{};
    desc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    for (desc.index = 0; xioctl(fd, VIDIOC_ENUM_FMT, &desc) == 0; ++desc.index) {
        const std::wstring subtype = fourccToWide(desc.pixelformat);
        auto formats = readFormats(fd, desc.pixelformat, subtype);
        out.insert(out.end(), std::make_move_iterator(formats.begin()),
                   std::make_move_iterator(formats.end()));
    }
}

#if RK_WIN_HAS_OPENCV
// Linux/Android：OpenCV VideoCapture 的 V4L2 后端。只实现 ICameraSource 的最小语义。
class OpenCvV4l2Camera : public ICameraSource {
public:
    CameraOpenResult open(const std::wstring& deviceId, int width, int height, int fps) override {
        close();
        CameraOpenResult r;
        const std::string dev = platform::utf8FromWide(deviceId);
        if (!cap_.open(dev, cv::CAP_V4L2)) {
            r.ok = false;
            r.category = ErrorCategory::BackendFailure;
            r.code = "open_failed";
            r.message = "无法打开 V4L2 设备: " + dev;
            return r;
        }
        if (width > 0) cap_.set(cv::CAP_PROP_FRAME_WIDTH, width);
        if (height > 0) cap_.set(cv::CAP_PROP_FRAME_HEIGHT, height);
        if (fps > 0) cap_.set(cv::CAP_PROP_FPS, fps);
        fmt_.width = static_cast<int>(cap_.get(cv::CAP_PROP_FRAME_WIDTH));
        fmt_.height = static_cast<int>(cap_.get(cv::CAP_PROP_FRAME_HEIGHT));
        fmt_.fps = static_cast<int>(cap_.get(cv::CAP_PROP_FPS));
        fmt_.subtype = L"BGR24";
        dev_.deviceId = deviceId;
        dev_.name = L"V4L2 " + deviceId;
        dev_.formats = {fmt_};
        r.ok = true;
        r.category = ErrorCategory::None;
        r.code = "ok";
        return r;
    }

    void close() override {
        if (cap_.isOpened()) cap_.release();
        open_ = false;
    }

    CameraOpenResult readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTimestamp100ns) override {
        CameraOpenResult r;
        if (!cap_.isOpened()) {
            r.category = ErrorCategory::BackendFailure;
            r.code = "not_open";
            r.message = "相机未打开";
            return r;
        }
        cv::Mat frame;
        if (!cap_.read(frame) || frame.empty()) {
            r.category = ErrorCategory::BackendFailure;
            r.code = "read_failed";
            r.message = "V4L2 读取帧失败";
            return r;
        }
        outBgr = frame;
        // 时间戳：相对本进程首次读取的单调时钟，单位 100ns（与 Windows MF 样本时间同量纲，
        // 但基准是进程启动而非系统时间）。当前只用于渲染/日志展示。
        static const auto epoch = std::chrono::steady_clock::now();
        const auto delta = std::chrono::steady_clock::now() - epoch;
        outTimestamp100ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(delta).count() / 100);
        open_ = true;
        r.ok = true;
        r.category = ErrorCategory::None;
        r.code = "ok";
        return r;
    }

    bool isOpen() const override { return cap_.isOpened(); }
    CameraDevice currentDevice() const override { return dev_; }
    CameraFormat currentFormat() const override { return fmt_; }

private:
    cv::VideoCapture cap_;
    CameraDevice dev_;
    CameraFormat fmt_;
    bool open_ = false;
};
#endif  // RK_WIN_HAS_OPENCV

}  // namespace

std::unique_ptr<ICameraSource> createCameraSource() {
#if RK_WIN_HAS_OPENCV
    return std::make_unique<OpenCvV4l2Camera>();
#else
    // 无 OpenCV 构建：返回显式失败的桩，避免 FramePipeline 解引用空指针。
    class NullCamera final : public ICameraSource {
    public:
        CameraOpenResult open(const std::wstring&, int, int, int) override {
            return {false, ErrorCategory::BackendFailure, "no_camera_backend", "本次构建未启用 OpenCV 视频后端"};
        }
        void close() override {}
        CameraOpenResult readFrameBgr(cv::Mat&, std::uint64_t&) override {
            return {false, ErrorCategory::BackendFailure, "no_camera_backend", "本次构建未启用 OpenCV 视频后端"};
        }
        bool isOpen() const override { return false; }
        CameraDevice currentDevice() const override { return {}; }
        CameraFormat currentFormat() const override { return {}; }
    };
    return std::make_unique<NullCamera>();
#endif
}

std::vector<CameraDevice> enumerateCameraDevices() {
    std::vector<CameraDevice> devices;
    for (int i = 0; i < 64; ++i) {
        const std::filesystem::path path = "/dev/video" + std::to_string(i);
        // 采集驱动多数要求 O_RDWR；仅枚举时若权限不足再回退 O_RDONLY。
        // ScopedFd 保证每个节点在继续前关闭。
        rk_core::ScopedFd fd = rk_core::ScopedFd::open(
            path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (!fd) {
            fd = rk_core::ScopedFd::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        }
        if (!fd) continue;

        v4l2_capability capability{};
        if (xioctl(fd.get(), VIDIOC_QUERYCAP, &capability) != 0) continue;
        // 声明了 DEVICE_CAPS 时以 device_caps 为准（顶层 capabilities 可能是全能力合集）；
        // 纯元数据节点只声明 META_CAPTURE、不含 VIDEO_CAPTURE，随此判据一并排除。
        const std::uint32_t caps =
            (capability.capabilities & V4L2_CAP_DEVICE_CAPS) ? capability.device_caps : capability.capabilities;
        if ((caps & V4L2_CAP_VIDEO_CAPTURE) == 0) continue;

        CameraDevice device;
        device.deviceId = platform::wideFromUtf8(path.string());
        const char* card = reinterpret_cast<const char*>(capability.card);
        std::size_t cardLen = 0;
        while (cardLen < sizeof(capability.card) && card[cardLen] != '\0') ++cardLen;
        const std::string display = cardLen > 0 ? std::string(card, cardLen) : path.string();
        device.name = platform::wideFromUtf8(display);
        appendFormats(fd.get(), device.formats);
        // 无法枚举出任何“尺寸+fps”的节点不加入列表：宁可少列，也不伪造 0x0 或 30fps。
        if (device.formats.empty()) continue;
        devices.push_back(std::move(device));
    }
    return devices;
}

#endif  // _WIN32

}  // namespace rk_win
