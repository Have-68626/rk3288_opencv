#pragma once

/**
 * @file GalleryDirLoader.h
 * @brief 从目录加载明文模板图库（CLI 与 face-infer 管线共用）。
 *
 * 两处调用方此前各有一份逐字重复的实现；抽到本头后保持单一事实源。
 * 安全约束：只读取文件字节并反序列化模板，不写日志、不回显内容。
 */

#include "ArcFaceEmbedder.h"
#include "FaceSearch.h"
#include "FaceTemplate.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace rk_core {
namespace gallery_detail {

inline bool readFileBytes(const std::filesystem::path& p,
                          std::vector<std::uint8_t>& out,
                          std::string& err) {
    err.clear();
    out.clear();
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f.is_open()) {
        err = "open_failed";
        return false;
    }
    const std::streamoff n = f.tellg();
    if (n < 0) {
        err = "tellg_failed";
        return false;
    }
    if (n == 0) {
        err = "empty_file";
        return false;
    }
    out.resize(static_cast<std::size_t>(n));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char*>(out.data()), n)) {
        err = "read_failed";
        out.clear();
        return false;
    }
    return true;
}

}  // namespace gallery_detail

/**
 * 加载目录下的所有模板文件。
 *
 * @param dir          目录；空串或不存在时返回 true（空图库）。
 * @param entriesOut   成功解析的条目（先清空）。
 * @param warningsOut  非致命问题（`id:io:<err>` / `id:parse:<err>` / `id:dim_mismatch`）。
 * @param err          致命错误（`gallery_not_directory` / `gallery_iter_failed`）。
 */
inline bool loadGalleryDir(const std::string& dir,
                           std::vector<FaceSearchEntry>& entriesOut,
                           std::vector<std::string>& warningsOut,
                           std::string& err) {
    err.clear();
    entriesOut.clear();
    warningsOut.clear();
    if (dir.empty()) return true;

    std::filesystem::path root(dir);
    std::error_code ec;
    if (!std::filesystem::exists(root, ec)) return true;
    if (!std::filesystem::is_directory(root, ec)) {
        err = "gallery_not_directory";
        return false;
    }

    for (const auto& it : std::filesystem::directory_iterator(root, ec)) {
        if (ec) break;
        if (!it.is_regular_file()) continue;

        const auto p = it.path();
        const std::string id = p.stem().string();
        if (id.empty()) continue;

        std::vector<std::uint8_t> bytes;
        std::string ioErr;
        if (!gallery_detail::readFileBytes(p, bytes, ioErr)) {
            warningsOut.push_back(id + ":io:" + ioErr);
            continue;
        }

        std::string parseErr;
        auto t = deserializeFaceTemplate(bytes, &parseErr);
        if (!t.has_value()) {
            warningsOut.push_back(id + ":parse:" + parseErr);
            continue;
        }

        FaceSearchEntry e;
        e.id = id;
        e.embedding = std::move(t->embedding);
        if (e.embedding.size() != static_cast<std::size_t>(ArcFaceEmbedding::kDim)) {
            warningsOut.push_back(id + ":dim_mismatch");
            continue;
        }
        entriesOut.push_back(std::move(e));
    }

    if (ec) {
        err = "gallery_iter_failed";
        return false;
    }
    return true;
}

}  // namespace rk_core
