#pragma once


// 跨平台相机采集抽象：FramePipeline 只依赖通用 IFrameSource，具体实现按平台注入
// （Windows：MfCamera；Linux：V4L2 / OpenCV VideoCapture）。
// M4-1a 起本头保留的是物理相机兼容子接口 ICameraSource：它实现 IFrameSource 的
// 通用三方法桥接，旧的设备 ID + 宽高帧率打开语义保持不变；CameraOpenResult 为
// SourceOpenResult 的兼容别名。物理设备枚举已拆到 ICameraEnumerator.h。
// 本头不含任何平台条件编译，供 Windows / Android / Linux 共同包含。

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "StructuredLogger.h"
#include "vf_service/IFrameSource.h"

namespace vf_service {

struct CameraFormat {
    int width = 0;
    int height = 0;
    int fps = 0;
    std::wstring subtype;
};

struct CameraDevice {
    std::wstring name;
    std::wstring deviceId;
    std::vector<CameraFormat> formats;
};

// 兼容别名：M4-1a 前的打开结果命名，旧调用方与 MfCamera 接口继续使用。
using CameraOpenResult = SourceOpenResult;

// 物理相机兼容接口：FramePipeline 通过通用 IFrameSource 驱动采集；
// 便于测试注入假相机（记录 open 的设备、返回受控帧），验证"切换后采集源确实改变"。
class ICameraSource : public IFrameSource {
public:
    virtual ~ICameraSource() = default;

    // ── 旧物理相机 API ──
    virtual CameraOpenResult open(const std::wstring& deviceId, int width, int height, int fps) = 0;
    virtual void close() override = 0;
    virtual CameraOpenResult readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTimestamp100ns) = 0;
    virtual bool isOpen() const override = 0;
    virtual CameraDevice currentDevice() const = 0;
    virtual CameraFormat currentFormat() const = 0;

    // ── IFrameSource 桥接：物理相机实现无需重复编写通用接口 ──
    bool open(const FrameSourceSpec& spec, SourceOpenResult& out) override {
        // `this->` 明确这是成员虚调用（非 POSIX 裸 open）；RAII 词法扫描据此跳过。
        out = this->open(spec.uri, spec.width, spec.height, spec.fps);
        return out.ok;
    }

    bool readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTimestamp100ns, FrameReadStatus& status) override {
        const CameraOpenResult r = readFrameBgr(outBgr, outTimestamp100ns);
        status.kind = r.ok ? FrameReadStatusKind::Ok : FrameReadStatusKind::Error;
        status.category = r.category;
        status.code = r.code;
        status.message = r.message;
        return r.ok;
    }

    SourceInfo info() const override {
        SourceInfo si;
        si.type = FrameSourceType::Camera;
        const CameraFormat f = currentFormat();
        si.width = f.width;
        si.height = f.height;
        si.fps = f.fps;
        si.displayName = currentDevice().name;
        return si;
    }
};

// 平台工厂：FramePipeline 默认装配使用这两个入口。
std::unique_ptr<ICameraSource> createCameraSource();
std::vector<CameraDevice> enumerateCameraDevices();

}  // namespace vf_service
