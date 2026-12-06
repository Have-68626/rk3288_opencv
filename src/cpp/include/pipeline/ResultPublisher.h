#pragma once

#include "NamespaceCompat.h"
#include <functional>
#include <string>
#include <mutex>
#include <vector>
#include <opencv2/core.hpp>
#include "pipeline/DrawCommand.h"
#include "pipeline/TrackCoordinator.h"  // TrackView

namespace pipeline {

struct DomainEvent {
    std::string type;       // "VERIFIED" | "RECOGNIZING" | "AUTH_FAIL" | "NO_FACE" | "FACES"
    std::string message;
    long long timestampMs = 0;  // 事件时间，仅供消费者使用；不参与 ResultPublisher 的节流判据
};

struct PerfStats {
    double decodeMs = 0.0;
    double preMs = 0.0;
    double inferMs = 0.0;
    double postMs = 0.0;
    double renderMs = 0.0;
    long long rssBytes = 0;
};

struct FrameOutcome {
    cv::Mat renderFrame;
    std::vector<TrackView> tracks;
    std::vector<DomainEvent> events;
    PerfStats stats;
    // M1-2（契约 #2）：本帧的绘制命令。renderFrame 只承载底图像素，
    // 消费者经 getRenderFrame 取帧时在其副本上应用，发布路径不写像素。
    std::vector<DrawCommand> drawCommands;
};

class ResultPublisher {
public:
    using TextCallback = std::function<void(const std::string&)>;

    ResultPublisher();

    // 设置回调（JNI/Java 层注册）
    void setCallback(TextCallback cb);

    // 发布一帧的副作用：回调节流 + 渲染帧持久化 + 异常事件生产
    // 接受右值引用，使用移动语义消除内部深拷贝。
    // 发布完成后 outcome 内的 renderFrame 变为空。
    void publish(FrameOutcome&& outcome);

    // 获取最新渲染帧（线程安全）
    bool getRenderFrame(cv::Mat& out, uint64_t& seq);

#ifdef VF_ENABLE_TEST_SEAMS
    // 测试注入单调时钟（返回毫秒）。生产不设置 ⇒ 使用 steady_clock。
    // 必须在任何 publish() 之前调用；发布期间不得替换（无同步保护）。
    void setNowFnForTest(std::function<long long()> fn);
#endif

private:
    long long nowMs() const;
    // 回调读写互斥：setCallback（换回调）与 publish（读+调用）可能跨线程并发，
    // move 赋值会销毁正在执行的回调（UAF）。publish 锁内复制快照、锁外调用。
    std::mutex cbMu_;
    TextCallback callback_;

    // 节流计时器（Task 1.2.3：时间基准为单调钟毫秒；hasLast* 保证首帧必发，
    // 避免「last=0 哨兵 + steady_clock」在开机/容器启动不足一个窗口时吞掉首帧回调）
    bool hasLastNoFace_ = false;
    bool hasLastUnknown_ = false;
    bool hasLastVerified_ = false;
    bool hasLastPending_ = false;
    bool hasLastMulti_ = false;
    long long lastNoFaceMs_ = 0;
    long long lastUnknownMs_ = 0;
    long long lastVerifiedMs_ = 0;
    long long lastPendingMs_ = 0;
    long long lastMultiMs_ = 0;

    // 渲染帧
    cv::Mat renderFrame_;
    std::vector<DrawCommand> drawCommands_;
    uint64_t renderSeq_ = 0;
    std::mutex renderMu_;

#ifdef VF_ENABLE_TEST_SEAMS
    std::function<long long()> nowFn_;
#endif
};

}  // namespace pipeline
