/**
 * @file rk_checked_arith.h
 * @brief 兼容转发头（M2-1）：主定义已迁至 vf_checked_arith.h 的 vf_jni。
 */
#pragma once

#include "vf_checked_arith.h"

// M2-1 兼容桥：存量调用点继续使用 rk_jni，清理步再收口。
namespace rk_jni = vf_jni;
