#pragma once

#include "NamespaceCompat.h"

#include <filesystem>
#include <string>

namespace vf_core {
    std::string calculateSHA256(const std::filesystem::path& filePath);
}

// M2-1 兼容桥：存量调用点继续使用 rk_wcfr，清理步再收口。
namespace rk_wcfr {
    using vf_core::calculateSHA256;
}
