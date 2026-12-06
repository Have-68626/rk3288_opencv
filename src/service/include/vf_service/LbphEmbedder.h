#pragma once
#include "ServiceNamespaceCompat.h"  // M2-2b: rk_win 兼容别名（M2-3b 移除）


// 兼容包装：实现已下沉到 rk_core::internal::LbphEmbedderCore（契约 6：单向分层依赖）。
// 公开字段与方法签名由基类继承，vf_service::LbphEmbedder 调用方无需改动。
#include "internal/LbphEmbedderCore.h"

namespace vf_service {

class LbphEmbedder : public rk_core::internal::LbphEmbedderCore {};

}  // namespace vf_service
