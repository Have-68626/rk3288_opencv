#pragma once
#include "ServiceNamespaceCompat.h"  // M2-2b: rk_win 兼容别名（M2-3b 移除）


// 兼容包装：实现已下沉到 rk_core::internal::CascadeDetectorCore（契约 6：单向分层依赖）。
// vf_service::FaceDetector 的公开签名保持不变，服务层与 tests/win 调用方无需改动。
#include "internal/CascadeDetectorCore.h"

namespace vf_service {

class FaceDetector : public rk_core::internal::CascadeDetectorCore {};

}  // namespace vf_service
