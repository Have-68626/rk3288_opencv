#pragma once

#include "NamespaceCompat.h"

#include <string>

namespace vflog {
void setLogDirs(const std::string& internalDir, const std::string& externalDir, const std::string& filename = "rk3288.log");
void logDebug(const char* module, const char* function, const std::string& msg);
void logInfo(const char* module, const char* function, const std::string& msg);
void logWarn(const char* module, const char* function, const std::string& msg);
void logError(const char* module, const char* function, const std::string& msg);

// 通用日志脱敏（S-SEC-B07-001）：将消息中敏感 KV（password=/token=/api_key= 等）的值
// 掩码为 ***。纯函数，可独立单测（core_unit_tests 的可测 seam）。若消息不含任何敏感键
// 则原样返回（零分配、无正则开销）。
std::string maskSensitiveData(const std::string& msg);

// 取路径末段用于日志，避免把本机绝对路径写入日志（隐私与可移植性）。
// 同时接受 `/` 与 `\` 分隔符；尾部分隔符会被忽略（"/a/b/" → "b"）；
// 无分隔符或全为分隔符时分别返回原串/空串。
std::string basenameForLog(const std::string& path);
}  // namespace vflog

// M2-1 兼容桥：外部/存量调用点继续使用 vflog，清理步再收口。
namespace rklog = vflog;

#define RKLOG_ENTER(MODULE) vflog::logDebug((MODULE), __func__, "ENTER")
