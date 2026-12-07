#pragma once

#include <filesystem>
#include <string>

namespace vf_core {
    std::string calculateSHA256(const std::filesystem::path& filePath);
}

