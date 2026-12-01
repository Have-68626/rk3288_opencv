/**
 * @file main.cpp
 * @brief Application entry point.
 *
 * Initializes the AI Engine and starts the main processing loop.
 * Handles signal interruption for graceful shutdown.
 *
 * CLI 子命令（--analyze / --yolo-face / --face-infer / --face-baseline / --list-models）
 * 已拆分至 src/cpp/cli/（Task 1.3d），本文件仅保留入口与调度。
 */
#include "Engine.h"
#include "cli/cli_commands.h"
#include <iostream>
#include <csignal>
#include <atomic>
#include <string>
#include <stdexcept>

using namespace rk_core;

// Global pointer for signal handler
std::atomic<Engine*> g_engine(nullptr);

void signalHandler(int signum) {
    std::cout << "\nInterrupt signal (" << signum << ") received." << std::endl;
    Engine* engine = g_engine.load();
    if (engine) {
        engine->stop();
    }
}

int main(int argc, char** argv) {
#ifndef BUILD_ID
#define BUILD_ID "unknown-dev"
#endif
    std::cout << "INFO: app_start version=" << BUILD_ID << std::endl;

    std::cout << "Starting RK3288 AI Engine (CLI Mode)..." << std::endl;

    if (argc > 1 && std::string(argv[1]) == "--list-models") {
        return runListModels();
    }

    if (argc > 1 && std::string(argv[1]) == "--analyze") {
        if (argc < 4) {
            std::cerr << "Usage: rk3288_cli --analyze <imagePath> <cascadePath> [outDir]" << std::endl;
            return 2;
        }
        std::string outDir = "";
        if (argc > 4) outDir = argv[4];
        return runAnalyze(argv[2], argv[3], outDir);
    }

    if (argc > 1 && std::string(argv[1]) == "--yolo-face") {
        return runYoloFaceDetect(argc, argv);
    }

    if (argc > 1 && std::string(argv[1]) == "--face-infer") {
        return runFaceInferCli(argc, argv);
    }

    if (argc > 1 && std::string(argv[1]) == "--face-baseline") {
        return runFaceBaselineCli(argc, argv);
    }

    // Parse command line arguments
    int cameraId = 0;
    std::string inputPath = "";
    bool useFile = false;
    std::string cascadePath = "tests/data/lbpcascade_frontalface.xml"; // Default for host test
    std::string storagePath = "host_storage";

#ifdef __ANDROID__
    cascadePath = "/data/local/tmp/lbpcascade_frontalface.xml";
    storagePath = "/data/local/tmp/rk3288_data";
#endif

    if (argc > 1) {
        try {
            size_t idx;
            cameraId = std::stoi(argv[1], &idx);
            if (idx < std::string(argv[1]).length()) {
                // Not a pure number, treat as file path
                throw std::invalid_argument("Not a number");
            }
            std::cout << "Using Camera ID: " << cameraId << std::endl;
        } catch (...) {
            // Treat as file path
            inputPath = argv[1];
            useFile = true;
            std::cout << "cameraId '" << argv[1] << "' is not a number, using as file path: " << inputPath << std::endl;
        }
    }

    if (argc > 2) {
        cascadePath = argv[2];
    }

    if (argc > 3) {
        storagePath = argv[3];
    }

    int maxFrames = 0;
    if (argc > 4) {
        const std::string rawMaxFrames = argv[4];
        try {
            // 显式只接受纯数字：std::stoi 会跳过前导空白并接受 '+' 号，单靠 pos==size 拦不住。
            if (rawMaxFrames.empty() ||
                rawMaxFrames.find_first_not_of("0123456789") != std::string::npos) {
                throw std::invalid_argument("max frames must be a positive integer");
            }
            std::size_t parsed = 0;
            const int parsedFrames = std::stoi(rawMaxFrames, &parsed);
            if (parsed != rawMaxFrames.size() || parsedFrames <= 0) {
                throw std::invalid_argument("max frames must be a positive integer");
            }
            maxFrames = parsedFrames;
        } catch (const std::exception&) {
            std::cerr << "Invalid max-frames value: '" << rawMaxFrames
                      << "' (expected a positive integer)" << std::endl;
            std::cerr << "Usage: rk3288_cli [cameraId|filePath] [cascadePath] [storagePath] [maxFrames]"
                      << std::endl;
            return 2;
        }
    }

    std::cout << "Cascade Path: " << cascadePath << std::endl;
    std::cout << "Storage Path: " << storagePath << std::endl;
    if (maxFrames > 0) std::cout << "Max Frames: " << maxFrames << std::endl;

    // Register signal handlers
    signal(SIGINT, signalHandler);
    signal(SIGTERM, signalHandler);

    Engine engine;
    if (maxFrames > 0) engine.setMaxFrames(maxFrames);
    g_engine.store(&engine);

    bool initResult = false;
    if (useFile) {
        initResult = engine.initialize(inputPath, cascadePath, storagePath);
    } else {
        initResult = engine.initialize(cameraId, cascadePath, storagePath);
    }

    if (!initResult) {
        std::cerr << "Engine initialization failed." << std::endl;
        return 1;
    }

    // Run the main loop (blocking)
    engine.run();

    std::cout << "Engine stopped. Exiting." << std::endl;
    return 0;
}
