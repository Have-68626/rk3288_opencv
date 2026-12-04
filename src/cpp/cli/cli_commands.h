/**
 * @file cli_commands.h
 * @brief rk3288_cli 子命令入口（自 main.cpp 拆分，Task 1.3d）。
 *
 * 仅做函数声明与少量共用小工具；所有命令的调用方式、帮助文本与退出码
 * 保持与原 main.cpp 内联实现逐字一致。
 */
#pragma once

#include <cctype>
#include <chrono>
#include <string>

int runAnalyze(const std::string& imagePath, const std::string& cascadePath, const std::string& outDir);
int runYoloFaceDetect(int argc, char** argv);
int runFaceInferCli(int argc, char** argv);
int runFaceBaselineCli(int argc, char** argv);
int runListModels();

inline bool isFlagTrue(const std::string& v) {
    std::string s;
    s.reserve(v.size());
    for (char c : v) s.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return s == "1" || s == "true" || s == "yes" || s == "on";
}

// 原 main.cpp 的 static nowEpochMillis 原样移为 inline，供 cmd_face_infer 与 cmd_baseline 共用。
inline long long nowEpochMillis() {
    using clock = std::chrono::system_clock;
    const auto now = clock::now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
}
