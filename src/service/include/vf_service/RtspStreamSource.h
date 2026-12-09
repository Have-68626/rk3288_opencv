#pragma once


// RTSP / HTTP 网络流帧源（M4-1b）。
// 设计要点：
//   · 独立后台读帧线程负责 VideoCapture::read；readFrameBgr 只在条件变量上等待
//     readTimeoutMs，因此后端读帧阻塞不会拖住采集主循环（watchdog 不依赖
//     CAP_PROP_READ_TIMEOUT_MSEC）。
//   · 断线重连采用指数退避：起点 reconnectMinMs，逐次翻倍到 reconnectMaxMs。
//   · 仅接受 rtsp://、rtsps://、http://、https://；含凭据的 URL 只在内部使用，
//     对外 info()/状态文本统一走脱敏后的地址（永不把 user:pass 写入日志）。
//   · 抓取器可注入（IRtspGrabber），生产实现为 OpenCV VideoCapture；测试用假抓取器
//     模拟「阻塞读帧」与「连续断流后恢复」。

#include <functional>
#include <memory>
#include <string>

#include "vf_service/IFrameSource.h"

namespace vf_service {

class IRtspGrabber {
public:
    virtual ~IRtspGrabber() = default;
    // 打开流；url 为原始地址（可能含凭据），errOut 不得写入凭据。
    virtual bool open(const std::string& url, int width, int height, int fps, std::string& errOut) = 0;
    // 阻塞读一帧；失败时 errOut 为脱敏后的原因。close() 应尽快解除阻塞。
    virtual bool grab(cv::Mat& outBgr, std::string& errOut) = 0;
    virtual void close() = 0;
};

using RtspGrabberFactory = std::function<std::unique_ptr<IRtspGrabber>()>;

struct RtspStreamSettings {
    int readTimeoutMs = 3000;   // readFrameBgr 单次等待上限
    int reconnectMinMs = 1000;  // 指数退避起点
    int reconnectMaxMs = 16000; // 指数退避上限
};

class RtspStreamSource final : public IFrameSource {
public:
    explicit RtspStreamSource(RtspStreamSettings settings = {}, RtspGrabberFactory grabberFactory = {});
    ~RtspStreamSource() override;

    RtspStreamSource(const RtspStreamSource&) = delete;
    RtspStreamSource& operator=(const RtspStreamSource&) = delete;

    bool open(const FrameSourceSpec& spec, SourceOpenResult& out) override;
    void close() override;
    bool readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTs100ns, FrameReadStatus& status) override;
    bool isOpen() const override;
    SourceInfo info() const override;

    // 测试辅助：累计重连尝试次数（含首次打开失败与断流后的重连）。
    int reconnectAttemptsForTest() const;

private:
    void readerLoop();

    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace vf_service
