#pragma once

// 兼容包装：实现已下沉到 rk_core::internal::LbphEmbedderCore（契约 6：单向分层依赖）。
// 公开字段与方法签名由基类继承，rk_win::LbphEmbedder 调用方无需改动。
#include "internal/LbphEmbedderCore.h"

namespace rk_win {

class LbphEmbedder : public rk_core::internal::LbphEmbedderCore {};

}  // namespace rk_win
