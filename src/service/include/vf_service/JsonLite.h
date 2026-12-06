#pragma once
#include "ServiceNamespaceCompat.h"  // M2-2b: rk_win 兼容别名（M2-3b 移除）


// 兼容转发头（Phase E2-1）：JsonLite 的实现已下沉至 src/cpp（namespace rk_core），
// 以消除 src/cpp 对 src/service 的反向依赖。本头只为尚未迁出 src/service 的调用方保留旧 include
// 路径与 vf_service 名字空间别名；新代码请直接 #include "JsonLite.h" 并使用 rk_core。
//
// ⚠️ 必须用尖括号 include：本文件位于 src/service/include/vf_service/，若写 #include "JsonLite.h"，
//    引号搜索会先命中本文件自身（#pragma once 使其变成空操作），rk_core 符号不会引入。
#include <JsonLite.h>

namespace vf_service {
using rk_core::JsonValue;
using rk_core::deepMergeObject;
using rk_core::parseJson;
using rk_core::toJsonString;
}  // namespace vf_service
