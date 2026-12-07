#pragma once

// 服务层 JSON 门面：实现位于核心层 src/cpp/include/JsonLite.h。
// 服务装配代码在 vf_service 命名空间内工作，这里集中导入核心 JSON 类型，
// 避免每处书写 vf_core:: 前缀；不包含任何旧命名兼容别名。
#include <JsonLite.h>

namespace vf_service {
using vf_core::JsonValue;
using vf_core::deepMergeObject;
using vf_core::parseJson;
using vf_core::toJsonString;
}  // namespace vf_service
