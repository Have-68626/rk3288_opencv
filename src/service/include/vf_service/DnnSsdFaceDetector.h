#pragma once


// 兼容包装：实现已下沉到 vf_core::internal::DnnSsdDetectorCore（契约 6：单向分层依赖）。
// 配置/结果类型以别名保留，vf_service 现有签名与字段访问不变。
#include "internal/DnnSsdDetectorCore.h"

namespace vf_service {

using DnnSsdConfig = vf_core::internal::DnnSsdDetectorConfig;
using DnnFaceDetection = vf_core::internal::DnnSsdDetection;

class DnnSsdFaceDetector : public vf_core::internal::DnnSsdDetectorCore {};

}  // namespace vf_service
