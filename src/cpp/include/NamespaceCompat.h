#pragma once

// M2-2a 过渡兼容头：核心定义已迁至 vf_core；服务层（M2-2b）与 JNI（M2-2c）在各自
// 批次完成前继续通过 rk_core 别名访问，别名在同一 TU 内可重复声明。
namespace vf_core {}

namespace rk_core = vf_core;
