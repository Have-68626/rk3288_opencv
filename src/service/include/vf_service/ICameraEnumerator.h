#pragma once


// 物理摄像头枚举能力（M4-1a）：从原 ICameraSource 剥离。
// 视频文件 / 图片序列 / 网络流等通用帧源不实现本接口，因而无须空实现硬件枚举。
// Windows MF 与 Linux V4L2 的相机实现同时提供 IFrameSource 与 ICameraEnumerator。

#include <memory>
#include <vector>

#include "vf_service/CameraSource.h"

namespace vf_service {

class ICameraEnumerator {
public:
    virtual ~ICameraEnumerator() = default;
    virtual std::vector<CameraDevice> enumerateDevices() const = 0;
};

// 平台默认枚举器工厂：Windows 返回 MfCamera，Linux 返回 V4L2 实现（无 OpenCV 时为受控空实现）。
std::unique_ptr<ICameraEnumerator> createCameraEnumerator();

}  // namespace vf_service
