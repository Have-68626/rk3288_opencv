/**
 * @file cmd_analyze.cpp
 * @brief `--analyze` 子命令（自 main.cpp 逐字搬移，Task 1.3d）。
 */
#include "cli_commands.h"

#include "Storage.h"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect.hpp>
#include <opencv2/features2d.hpp>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

using namespace vf_core;

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

static size_t getRssBytes() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        return static_cast<size_t>(pmc.WorkingSetSize);
    }
    return 0;
#else
    return 0;
#endif
}

int runAnalyze(const std::string& imagePath, const std::string& cascadePath, const std::string& outDir) {
    const auto t0 = std::chrono::steady_clock::now();

    cv::Mat img = cv::imread(imagePath, cv::IMREAD_COLOR);
    if (img.empty()) {
        std::cerr << "ANALYZE_ERROR image_load_failed path=" << imagePath << std::endl;
        return 2;
    }

    cv::CascadeClassifier cc;
    if (!cc.load(cascadePath)) {
        std::cerr << "ANALYZE_ERROR cascade_load_failed path=" << cascadePath << std::endl;
        return 3;
    }

    cv::Mat gray;
    cv::cvtColor(img, gray, cv::COLOR_BGR2GRAY);
    cv::equalizeHist(gray, gray);

    const auto t1 = std::chrono::steady_clock::now();
    std::vector<cv::Rect> faces;
    cc.detectMultiScale(gray, faces, 1.1, 3, 0, cv::Size(30, 30));
    const auto t2 = std::chrono::steady_clock::now();

    std::vector<cv::KeyPoint> kps;
    cv::Mat desc;
    auto orb = cv::ORB::create(1000);
    orb->detectAndCompute(gray, cv::noArray(), kps, desc);
    const auto t3 = std::chrono::steady_clock::now();

    if (!outDir.empty()) {
        Storage::ensureDirectory(outDir);
        for (const auto& r : faces) {
            cv::rectangle(img, r, cv::Scalar(0, 255, 0), 2);
        }
        std::filesystem::path p(imagePath);
        std::string outPath = (std::filesystem::path(outDir) / ("annotated_" + p.filename().string() + ".jpg")).string();
        Storage::saveImage(outPath, img);
    }

    const auto msDetect = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
    const auto msOrb = std::chrono::duration_cast<std::chrono::milliseconds>(t3 - t2).count();
    const auto msTotal = std::chrono::duration_cast<std::chrono::milliseconds>(t3 - t0).count();
    const auto rssBytes = getRssBytes();

    std::cout
        << "ANALYZE_OK"
        << " path=" << imagePath
        << " width=" << img.cols
        << " height=" << img.rows
        << " faces=" << faces.size()
        << " keypoints=" << kps.size()
        << " ms_detect=" << msDetect
        << " ms_orb=" << msOrb
        << " ms_total=" << msTotal
        << " rss_bytes=" << rssBytes
        << std::endl;

    return 0;
}
