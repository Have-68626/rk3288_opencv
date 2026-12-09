#pragma once


// 通用帧采集源抽象（M4-1a）：把「本地服务只绑定物理摄像头」演进为多源可插拔。
// 物理相机（Windows MF / Linux V4L2）、视频文件与图片序列均实现本接口；
// 物理设备枚举能力单独拆到 ICameraEnumerator.h，帧源本身无须再空实现枚举方法。
// 本头不含平台条件编译，供 Windows / Linux / 服务层测试共同包含。

#include <cstdint>
#include <string>

#include "StructuredLogger.h"

#ifndef VF_SERVICE_HAS_OPENCV
#if __has_include(<opencv2/core.hpp>)
#define VF_SERVICE_HAS_OPENCV 1
#else
#define VF_SERVICE_HAS_OPENCV 0
#endif
#endif

#if VF_SERVICE_HAS_OPENCV
#include <opencv2/core.hpp>
#else
namespace cv {
struct Mat;
}
#endif

namespace vf_service {

enum class FrameSourceType {
    Camera = 0,
    VideoFile,
    ImageSequence,
    RtspStream,
};

// 打开帧源所需参数。type==Camera 时 uri 为设备 ID，width/height/fps 为期望采集格式；
// 其余类型由具体实现解释 uri（文件路径 / 目录 / URL），宽高与帧率可为 0（由源自行决定）。
struct FrameSourceSpec {
    FrameSourceType type = FrameSourceType::Camera;
    std::wstring uri;
    int width = 0;
    int height = 0;
    int fps = 0;
    bool loop = false;
};

// 打开结果。CameraSource.h 中 CameraOpenResult 是本类型的兼容别名，
// 旧物理相机调用方无需改动。
struct SourceOpenResult {
    bool ok = false;
    ErrorCategory category = ErrorCategory::Unknown;
    std::string code;
    std::string message;
};

enum class FrameReadStatusKind {
    Ok = 0,
    Timeout,
    EndOfStream,
    Error,
};

// 单帧读取结果：false 时由 kind 区分「流结束 / 超时 / 受控错误」，
// FramePipeline 据此决定是停止采集还是走重连路径。
struct FrameReadStatus {
    FrameReadStatusKind kind = FrameReadStatusKind::Ok;
    ErrorCategory category = ErrorCategory::None;
    std::string code;
    std::string message;

    bool ok() const { return kind == FrameReadStatusKind::Ok; }
};

// 已打开源的静态描述。帧尺寸在首帧到达前可能为 0。
struct SourceInfo {
    FrameSourceType type = FrameSourceType::Camera;
    int width = 0;
    int height = 0;
    int fps = 0;
    std::wstring displayName;
};

class IFrameSource {
public:
    virtual ~IFrameSource() = default;

    // 打开成功返回 true 并写 out；失败返回 false，out 携带受控错误码与可读信息。
    virtual bool open(const FrameSourceSpec& spec, SourceOpenResult& out) = 0;
    virtual void close() = 0;
    // 读到一帧返回 true；否则 status 说明原因（EndOfStream / Timeout / Error）。
    virtual bool readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTs100ns, FrameReadStatus& status) = 0;
    virtual bool isOpen() const = 0;
    virtual SourceInfo info() const = 0;
};

}  // namespace vf_service
