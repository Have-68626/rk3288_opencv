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

int fpsFromInterval(const v4l2_fract& interval) {
    if (interval.numerator == 0) return 0;
    const double fps = static_cast<double>(interval.denominator) / static_cast<double>(interval.numerator);
    if (fps <= 0.0 || fps > 1000.0) return 0;
    return static_cast<int>(fps + 0.5);
}

void appendFrameIntervals(int fd, std::uint32_t pixelFormat, int width, int height,
                          const std::wstring& subtype, std::vector<CameraFormat>& out) {
    v4l2_frmivalenum interval{};
    interval.pixel_format = pixelFormat;
    interval.width = static_cast<std::uint32_t>(width);
    interval.height = static_cast<std::uint32_t>(height);
    bool any = false;
    for (interval.index = 0; ::ioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &interval) == 0; ++interval.index) {
        int fps = 0;
        if (interval.type == V4L2_FRMIVAL_TYPE_DISCRETE) fps = fpsFromInterval(interval.discrete);
        if (fps <= 0) fps = 30;  // 步进/连续区间或非法分母：按口径兜底 30
        CameraFormat format;
        format.width = width;
        format.height = height;
        format.fps = fps;
        format.subtype = subtype;
        out.push_back(std::move(format));
        any = true;
        if (interval.type != V4L2_FRMIVAL_TYPE_DISCRETE) break;  // 非离散只取一项，避免重复
    }
    if (!any) {
        CameraFormat format;
        format.width = width;
        format.height = height;
        format.fps = 30;
        format.subtype = subtype;
        out.push_back(std::move(format));
    }
}

void appendFormats(int fd, std::vector<CameraFormat>& out) {
    v4l2_fmtdesc desc{};
    desc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    for (desc.index = 0; ::ioctl(fd, VIDIOC_ENUM_FMT, &desc) == 0; ++desc.index) {
        const std::wstring subtype = fourccToWide(desc.pixelformat);
        v4l2_frmsizeenum size{};
        size.pixel_format = desc.pixelformat;
        bool anySize = false;
        for (size.index = 0; ::ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &size) == 0; ++size.index) {
            anySize = true;
            if (size.type == V4L2_FRMSIZE_TYPE_DISCRETE) {
                appendFrameIntervals(fd, desc.pixelformat, static_cast<int>(size.discrete.width),
                                     static_cast<int>(size.discrete.height), subtype, out);
            } else {
                appendFrameIntervals(fd, desc.pixelformat, static_cast<int>(size.stepwise.max_width),
                                     static_cast<int>(size.stepwise.max_height), subtype, out);
            }
            if (size.type != V4L2_FRMSIZE_TYPE_DISCRETE) break;
        }
        if (!anySize) {
            CameraFormat format;
            format.fps = 30;
            format.subtype = subtype;
            out.push_back(std::move(format));
        }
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
        // 只读、非阻塞打开；ScopedFd 保证每个节点在继续前关闭。
        rk_core::ScopedFd fd = rk_core::ScopedFd::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (!fd) continue;

        v4l2_capability capability{};
        if (::ioctl(fd.get(), VIDIOC_QUERYCAP, &capability) != 0) continue;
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
        if (device.formats.empty()) {
            CameraFormat fallback;
            fallback.fps = 30;
            fallback.subtype = L"BGR24";
            device.formats.push_back(std::move(fallback));
        }
        devices.push_back(std::move(device));
    }
    return devices;
}

#endif  // _WIN32

}  // namespace rk_win
