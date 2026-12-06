#pragma once

// 兼容包装：实现已下沉到 rk_core::internal::DnnSsdDetectorCore（契约 6：单向分层依赖）。
// 配置/结果类型以别名保留，rk_win 现有签名与字段访问不变。
#include "internal/DnnSsdDetectorCore.h"

namespace rk_win {

using DnnSsdConfig = rk_core::internal::DnnSsdDetectorConfig;
using DnnFaceDetection = rk_core::internal::DnnSsdDetection;

class DnnSsdFaceDetector : public rk_core::internal::DnnSsdDetectorCore {};

}  // namespace rk_win
