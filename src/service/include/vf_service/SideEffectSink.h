#pragma once

#include <opencv2/core.hpp>
#include <functional>
#include <vector>
#include <string>

#include "vf_service/FrameProcessor.h"

namespace vf_service {

// 前向声明（定义分别在 FramePipeline.h / StructuredLogger.h）
struct RenderState;
class StructuredLogger;
struct FrameLogEntry;

// 副作用收口：负责 Overlay 绘制、渲染态发布、结构化日志写入、回调通知
class SideEffectSink {
public:
    // logger 和 render 均可为 nullptr（单元测试时不传）
    SideEffectSink(StructuredLogger* logger, RenderState* render);

    // 调用方持渲染锁：Overlay 绘制 → 渲染态发布 → 结构化日志
    // logEntry 由调用方填充元数据（时间戳、相机名等），本方法补充 faces 后写入 logger_
    // drawOverlay=false 时跳过像素绘制（无活跃预览消费端，M3-3）；faces 发布与日志照常。
    void publish(FrameResult& result, FrameLogEntry& logEntry, bool drawOverlay = true);
    // 在渲染锁外通知，使回调可以读取当前帧快照。
    void notifyFaces(const std::vector<DetectMatch>& matches);

    // 可选回调：匹配结果通知调用方（如 WebSocket 广播）
    using FacesCallback = std::function<void(const std::vector<DetectMatch>&)>;
    void setFacesCallback(FacesCallback cb) { facesCb_ = std::move(cb); }

private:
    // 在 result.drawFrame 上绘制矩形 + 人员标签（已识别绿色，未识别红色）
    void drawFacesOverlay(cv::Mat& draw, const std::vector<DetectMatch>& matches);

    StructuredLogger* logger_;
    RenderState* render_;
    FacesCallback facesCb_;
};

}  // namespace vf_service
