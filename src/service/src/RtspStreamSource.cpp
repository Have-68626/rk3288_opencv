// RTSP / HTTP 网络流帧源实现（M4-1b）。读帧线程 + 条件变量看门狗 + 指数退避重连。
#include "vf_service/RtspStreamSource.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <thread>

#include <opencv2/videoio.hpp>

#include "vf_service/Platform.h"

namespace vf_service {

namespace {

std::uint64_t monotonicNow100ns() {
    static const auto epoch = std::chrono::steady_clock::now();
    const auto delta = std::chrono::steady_clock::now() - epoch;
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(delta).count() / 100);
}

std::string lowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool isAllowedScheme(const std::string& url, std::string& schemeOut) {
    const auto pos = url.find("://");
    if (pos == std::string::npos || pos == 0) return false;
    schemeOut = lowerAscii(url.substr(0, pos));
    return schemeOut == "rtsp" || schemeOut == "rtsps" || schemeOut == "http" || schemeOut == "https";
}

// 脱敏：去掉 scheme:// 与主机之间的 userinfo（user:pass@）。本函数是日志/info 的唯一出口，
// 含凭据的原始 URL 只保留在 State::url 供抓取器使用。
std::string sanitizeUrl(const std::string& url) {
    const auto schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos) return url;
    const auto at = url.find('@', schemeEnd + 3);
    if (at == std::string::npos) return url;
    return url.substr(0, schemeEnd + 3) + url.substr(at + 1);
}

// 生产抓取器：OpenCV VideoCapture。CAP_PROP_READ_TIMEOUT_MSEC 仅作 best-effort 兜底，
// 真正的超时保护由 readFrameBgr 的条件变量等待承担（见 RtspStreamSource.h 的设计说明）。
class OpenCvRtspGrabber final : public IRtspGrabber {
public:
    bool open(const std::string& url, int width, int height, int fps, std::string& errOut) override {
        if (!cap_.open(url, cv::CAP_ANY) || !cap_.isOpened()) {
            errOut = "无法打开网络流";
            return false;
        }
        cap_.set(cv::CAP_PROP_READ_TIMEOUT_MSEC, 5000);
        if (width > 0) cap_.set(cv::CAP_PROP_FRAME_WIDTH, width);
        if (height > 0) cap_.set(cv::CAP_PROP_FRAME_HEIGHT, height);
        if (fps > 0) cap_.set(cv::CAP_PROP_FPS, fps);
        return true;
    }

    bool grab(cv::Mat& outBgr, std::string& errOut) override {
        if (!cap_.isOpened()) {
            errOut = "网络流未打开";
            return false;
        }
        cv::Mat frame;
        if (!cap_.read(frame) || frame.empty()) {
            errOut = "网络流读帧失败";
            return false;
        }
        outBgr = frame;
        return true;
    }

    void close() override {
        if (cap_.isOpened()) cap_.release();
    }

private:
    cv::VideoCapture cap_;
};

}  // namespace

struct RtspStreamSource::State {
    RtspStreamSettings settings;
    RtspGrabberFactory factory;
    std::thread worker;
    std::mutex mu;
    std::condition_variable frameCv;
    std::condition_variable stopCv;
    cv::Mat latest;
    std::uint64_t latestTs = 0;
    std::uint64_t frameSeq = 0;
    std::uint64_t deliveredSeq = 0;
    bool running = false;
    bool connected = false;
    std::string url;      // 原始地址（可能含凭据，仅内部使用）
    std::string safeUrl;  // 脱敏地址（info/状态文本出口）
    std::string lastError;
    int width = 0;
    int height = 0;
    int fps = 0;
    int reconnectAttempts = 0;
    std::shared_ptr<IRtspGrabber> activeGrabber;
};

RtspStreamSource::RtspStreamSource(RtspStreamSettings settings, RtspGrabberFactory grabberFactory)
    : state_(std::make_unique<State>()) {
    state_->settings = settings;
    state_->factory = std::move(grabberFactory);
}

RtspStreamSource::~RtspStreamSource() {
    close();
}

bool RtspStreamSource::open(const FrameSourceSpec& spec, SourceOpenResult& out) {
    close();
    out = SourceOpenResult{};

    const std::string url = platform::utf8FromWide(spec.uri);
    std::string scheme;
    if (!isAllowedScheme(url, scheme)) {
        out.category = ErrorCategory::BackendFailure;
        out.code = "unsupported_scheme";
        out.message = "仅支持 rtsp://、rtsps://、http:// 或 https:// 网络流地址";
        return false;
    }

    std::lock_guard<std::mutex> lock(state_->mu);
    state_->url = url;
    state_->safeUrl = sanitizeUrl(url);
    state_->width = spec.width;
    state_->height = spec.height;
    state_->fps = spec.fps;
    state_->latest.release();
    state_->latestTs = 0;
    state_->frameSeq = 0;
    state_->deliveredSeq = 0;
    state_->lastError.clear();
    state_->reconnectAttempts = 0;
    state_->connected = false;
    state_->running = true;
    state_->worker = std::thread(&RtspStreamSource::readerLoop, this);

    out.ok = true;
    out.category = ErrorCategory::None;
    out.code = "ok";
    return true;
}

void RtspStreamSource::close() {
    if (!state_) return;

    std::shared_ptr<IRtspGrabber> grabber;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        state_->running = false;
        grabber = state_->activeGrabber;
    }
    state_->stopCv.notify_all();
    state_->frameCv.notify_all();
    // 尽量解除阻塞中的 open/grab（VideoCapture::release 与并发读属于 best-effort；
    // 真正保证「读帧不阻塞消费者」的是 readFrameBgr 的超时等待）。
    if (grabber) grabber->close();
    if (state_->worker.joinable()) state_->worker.join();

    std::lock_guard<std::mutex> lock(state_->mu);
    state_->activeGrabber.reset();
    state_->connected = false;
    state_->latest.release();
    state_->frameSeq = 0;
    state_->deliveredSeq = 0;
}

void RtspStreamSource::readerLoop() {
    State& s = *state_;
    int backoffMs = std::clamp(s.settings.reconnectMinMs, 50, 60000);
    const int maxBackoffMs = std::clamp(s.settings.reconnectMaxMs, backoffMs, 60000);

    while (true) {
        {
            std::lock_guard<std::mutex> lock(s.mu);
            if (!s.running) return;
        }

        std::shared_ptr<IRtspGrabber> grabber;
        if (s.factory) {
            grabber = std::shared_ptr<IRtspGrabber>(s.factory());
        } else {
            grabber = std::make_shared<OpenCvRtspGrabber>();
        }
        if (!grabber) {
            std::lock_guard<std::mutex> lock(s.mu);
            s.connected = false;
            s.lastError = "grabber_factory_returned_null";
            ++s.reconnectAttempts;
        } else {
            // close() 可能在前两步之间并发发生：停止后不再发起新的（可能阻塞的）open。
            {
                std::lock_guard<std::mutex> lock(s.mu);
                if (!s.running) return;
            }
            // 先登记再 open：close() 可能在 open 阻塞期间被调用，需要能触达当前抓取器。
            {
                std::lock_guard<std::mutex> lock(s.mu);
                s.activeGrabber = grabber;
            }
            std::string err;
            if (grabber->open(s.url, s.width, s.height, s.fps, err)) {
                {
                    std::lock_guard<std::mutex> lock(s.mu);
                    s.connected = true;
                    s.lastError.clear();
                }
                bool reconnect = false;
                while (true) {
                    {
                        std::lock_guard<std::mutex> lock(s.mu);
                        if (!s.running) break;
                    }
                    cv::Mat frame;
                    std::string grabErr;
                    // 关键：grab 在锁外执行；读帧后端阻塞时不会挡住 readFrameBgr / close。
                    const bool got = grabber->grab(frame, grabErr);
                    if (got && !frame.empty()) {
                        {
                            std::lock_guard<std::mutex> lock(s.mu);
                            s.latest = frame;
                            s.latestTs = monotonicNow100ns();
                            ++s.frameSeq;
                            s.width = frame.cols;
                            s.height = frame.rows;
                            s.connected = true;
                            s.lastError.clear();
                        }
                        s.frameCv.notify_all();
                        backoffMs = std::clamp(s.settings.reconnectMinMs, 50, 60000);
                        continue;
                    }
                    {
                        std::lock_guard<std::mutex> lock(s.mu);
                        if (!s.running) break;
                        s.connected = false;
                        s.lastError = grabErr.empty() ? "grab_failed" : grabErr;
                        ++s.reconnectAttempts;
                    }
                    reconnect = true;
                    break;
                }
                grabber->close();
                {
                    std::lock_guard<std::mutex> lock(s.mu);
                    s.activeGrabber.reset();
                    if (!s.running) return;
                }
                if (reconnect) {
                    std::unique_lock<std::mutex> lock(s.mu);
                    if (s.stopCv.wait_for(lock, std::chrono::milliseconds(backoffMs),
                                          [&] { return !s.running; })) {
                        return;
                    }
                    backoffMs = std::min(backoffMs * 2, maxBackoffMs);
                }
                continue;
            }
            grabber->close();
            {
                std::lock_guard<std::mutex> lock(s.mu);
                s.activeGrabber.reset();
                s.connected = false;
                s.lastError = err.empty() ? "open_failed" : err;
                ++s.reconnectAttempts;
            }
        }

        std::unique_lock<std::mutex> lock(s.mu);
        if (s.stopCv.wait_for(lock, std::chrono::milliseconds(backoffMs),
                              [&] { return !s.running; })) {
            return;
        }
        backoffMs = std::min(backoffMs * 2, maxBackoffMs);
    }
}

bool RtspStreamSource::readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTs100ns, FrameReadStatus& status) {
    status = FrameReadStatus{};
    std::unique_lock<std::mutex> lock(state_->mu);
    if (!state_->running) {
        status.kind = FrameReadStatusKind::Error;
        status.category = ErrorCategory::BackendFailure;
        status.code = "not_open";
        status.message = "RTSP 帧源未打开";
        return false;
    }

    const int timeoutMs = std::clamp(state_->settings.readTimeoutMs, 100, 60000);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (state_->running && state_->frameSeq == state_->deliveredSeq) {
        if (state_->frameCv.wait_until(lock, deadline) == std::cv_status::timeout) break;
    }

    if (!state_->running) {
        status.kind = FrameReadStatusKind::Error;
        status.category = ErrorCategory::BackendFailure;
        status.code = "closed";
        status.message = "RTSP 帧源已关闭";
        return false;
    }
    if (state_->frameSeq != state_->deliveredSeq) {
        outBgr = state_->latest;
        outTs100ns = state_->latestTs;
        state_->deliveredSeq = state_->frameSeq;
        status.kind = FrameReadStatusKind::Ok;
        status.category = ErrorCategory::None;
        status.code = "ok";
        return true;
    }

    // 关键语义：读帧后端可能正阻塞在 grab 里，但本函数只等 readTimeoutMs 即返回 Timeout，
    // 采集主循环因此不会被网络流拖住。
    status.kind = FrameReadStatusKind::Timeout;
    status.category = ErrorCategory::None;
    status.code = "read_timeout";
    status.message = "RTSP 读帧超时（" + std::to_string(timeoutMs) + "ms）";
    if (!state_->connected) {
        status.message += "；当前未连接";
        if (!state_->lastError.empty()) status.message += "：" + state_->lastError;
    }
    return false;
}

bool RtspStreamSource::isOpen() const {
    if (!state_) return false;
    std::lock_guard<std::mutex> lock(state_->mu);
    return state_->running;
}

SourceInfo RtspStreamSource::info() const {
    SourceInfo si;
    si.type = FrameSourceType::RtspStream;
    if (!state_) return si;
    std::lock_guard<std::mutex> lock(state_->mu);
    si.width = state_->width;
    si.height = state_->height;
    si.fps = state_->fps;
    si.displayName = platform::wideFromUtf8(state_->safeUrl);
    return si;
}

int RtspStreamSource::reconnectAttemptsForTest() const {
    if (!state_) return 0;
    std::lock_guard<std::mutex> lock(state_->mu);
    return state_->reconnectAttempts;
}

}  // namespace vf_service
