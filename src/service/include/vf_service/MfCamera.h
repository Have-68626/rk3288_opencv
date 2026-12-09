#pragma once


// Windows Media Foundation 相机实现。接口与数据结构见 CameraSource.h（跨平台）。
// M4-1a 起同时实现 ICameraEnumerator：物理相机的「采集」与「枚举」能力由此拆成两个接口，
// 但同一实现类可同时提供两者。非 Windows 平台不提供本类；请使用 createCameraSource() /
// createCameraEnumerator()。

#include "vf_service/CameraSource.h"
#include "vf_service/ICameraEnumerator.h"

#ifdef _WIN32

namespace vf_service {

class MfCamera : public ICameraSource, public ICameraEnumerator {
public:
    MfCamera();
    ~MfCamera() override;

    MfCamera(const MfCamera&) = delete;
    MfCamera& operator=(const MfCamera&) = delete;

    // ICameraEnumerator：实例方法调用静态枚举实现。
    std::vector<CameraDevice> enumerateDevices() const override;
    // 原静态工厂语义保留（CameraSource.cpp 的兼容自由函数仍使用它）。
    static std::vector<CameraDevice> enumerateDevicesStatic();

    CameraOpenResult open(const std::wstring& deviceId, int width, int height, int fps) override;
    void close() override;

    bool isOpen() const override;
    CameraDevice currentDevice() const override;
    CameraFormat currentFormat() const override;

    CameraOpenResult readFrameBgr(cv::Mat& outBgr, std::uint64_t& outTimestamp100ns) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace vf_service

#endif
