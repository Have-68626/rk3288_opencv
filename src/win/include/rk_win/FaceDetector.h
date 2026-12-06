#pragma once

// 兼容包装：实现已下沉到 rk_core::internal::CascadeDetectorCore（契约 6：单向分层依赖）。
// rk_win::FaceDetector 的公开签名保持不变，服务层与 tests/win 调用方无需改动。
#include "internal/CascadeDetectorCore.h"

namespace rk_win {

class FaceDetector : public rk_core::internal::CascadeDetectorCore {};

}  // namespace rk_win
