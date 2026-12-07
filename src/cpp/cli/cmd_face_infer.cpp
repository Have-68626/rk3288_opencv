/**
 * @file cmd_face_infer.cpp
 * @brief `--yolo-face` / `--face-infer` / `--list-models` 子命令（自 main.cpp 逐字搬移，Task 1.3d）。
 */
#include "cli_commands.h"

#include "FaceInferencePipeline.h"
#include "InferenceBackendRegistry.h"
#include "ModelRegistry.h"
#include "Storage.h"
#include "YoloFaceDetector.h"
#include <opencv2/imgcodecs.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iomanip>
#include <memory>
#include <string>
#include <vector>

using namespace vf_core;

static std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) {
            char buf[8];
            snprintf(buf, sizeof(buf), "\\u%04x", static_cast<int>(c));
            out += buf;
        }
        else out.push_back(static_cast<char>(c));
    }
    return out;
}

struct YoloFaceCliArgs {
    std::string imagePath;
    std::string backend = "opencv";

    std::string modelPath;
    std::string configPath;
    std::string framework;
    std::string outputName;

#if defined(VF_HAVE_NCNN) && VF_HAVE_NCNN
    std::string ncnnParam;
    std::string ncnnBin;
    std::string ncnnInput = "data";
    std::string ncnnOutput = "output";
    int ncnnThreads = 1;
    bool ncnnLightmode = true;
#endif

    YoloFaceOptions opt;
    std::string outDir = "tests/metrics";
    std::string outPrefix = "yolo_face_detect";
};

int runYoloFaceDetect(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Usage: vf_cli --yolo-face <imagePath> --model <model.onnx> [--backend opencv|ncnn] [--out-dir <dir>] [--out-prefix <name>]" << std::endl;
        return 2;
    }

    YoloFaceCliArgs a;
    a.imagePath = argv[2];

    for (int i = 3; i < argc; i++) {
        const std::string k = argv[i];
        auto nextStr = [&](std::string& v) {
            if (i + 1 < argc) v = argv[++i];
        };
        auto nextInt = [&](int& v) {
            if (i + 1 < argc) v = std::stoi(argv[++i]);
        };
        auto nextFloat = [&](float& v) {
            if (i + 1 < argc) v = std::stof(argv[++i]);
        };
        auto nextBool = [&](bool& v) {
            if (i + 1 < argc) v = isFlagTrue(argv[++i]);
        };

        if (k == "--backend") nextStr(a.backend);
        else if (k == "--model") nextStr(a.modelPath);
        else if (k == "--config") nextStr(a.configPath);
        else if (k == "--framework") nextStr(a.framework);
        else if (k == "--output-name") nextStr(a.outputName);
        else if (k == "--w") nextInt(a.opt.inputW);
        else if (k == "--h") nextInt(a.opt.inputH);
        else if (k == "--score") nextFloat(a.opt.scoreThreshold);
        else if (k == "--nms") nextFloat(a.opt.nmsIouThreshold);
        else if (k == "--kps5") nextBool(a.opt.enableKeypoints5);
        else if (k == "--letterbox") nextBool(a.opt.letterbox);
        else if (k == "--swap-rb") nextBool(a.opt.swapRB);
        else if (k == "--scale") nextFloat(a.opt.scale);
        else if (k == "--mean-b") nextInt(a.opt.meanB);
        else if (k == "--mean-g") nextInt(a.opt.meanG);
        else if (k == "--mean-r") nextInt(a.opt.meanR);
        else if (k == "--opencv-backend") nextInt(a.opt.opencvBackend);
        else if (k == "--opencv-target") nextInt(a.opt.opencvTarget);
        else if (k == "--out-dir") nextStr(a.outDir);
        else if (k == "--out-prefix") nextStr(a.outPrefix);
#if defined(VF_HAVE_NCNN) && VF_HAVE_NCNN
        else if (k == "--ncnn-param") nextStr(a.ncnnParam);
        else if (k == "--ncnn-bin") nextStr(a.ncnnBin);
        else if (k == "--ncnn-input") nextStr(a.ncnnInput);
        else if (k == "--ncnn-output") nextStr(a.ncnnOutput);
        else if (k == "--ncnn-threads") nextInt(a.ncnnThreads);
        else if (k == "--ncnn-lightmode") nextBool(a.ncnnLightmode);
#endif
    }

    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    cv::Mat img = cv::imread(a.imagePath, cv::IMREAD_COLOR);
    const auto t1 = std::chrono::steady_clock::now();
    const long long msLoad = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

    bool ok = true;
    FaceDetections faces;
    std::string backendName;
    long long msDetect = 0;

    if (img.empty()) {
        ok = false;
        err = "image_load_failed";
    } else {
        // M2-4：单图检测与 --face-infer 共用 InferenceBackendRegistry 的后端分派，
        // 不再在 CLI 内散落 VF_HAVE_NCNN 分支。qualcomm 在 CLI 历史即不支持（与
        // FaceInferencePipeline 的 CPU 回落口径不同），保留原错误。
        std::unique_ptr<FaceDetector> det;
        if (normalizeBackendKey(a.backend) == "qualcomm") {
            ok = false;
            err = "backend_unsupported";
        } else {
            DetectorBackendOptions opts;
            opts.backend = a.backend;
            opts.modelPath = a.modelPath;
            opts.configPath = a.configPath;
            opts.framework = a.framework;
            opts.outputName = a.outputName;
            opts.inputW = a.opt.inputW;
            opts.inputH = a.opt.inputH;
            opts.scoreThreshold = a.opt.scoreThreshold;
            opts.nmsIouThreshold = a.opt.nmsIouThreshold;
            opts.enableKeypoints5 = a.opt.enableKeypoints5;
            opts.letterbox = a.opt.letterbox;
            opts.swapRB = a.opt.swapRB;
            opts.scale = a.opt.scale;
            opts.meanB = a.opt.meanB;
            opts.meanG = a.opt.meanG;
            opts.meanR = a.opt.meanR;
            opts.opencvBackend = a.opt.opencvBackend;
            opts.opencvTarget = a.opt.opencvTarget;
#if defined(VF_HAVE_NCNN) && VF_HAVE_NCNN
            opts.ncnnParam = a.ncnnParam;
            opts.ncnnBin = a.ncnnBin;
            opts.ncnnInput = a.ncnnInput;
            opts.ncnnOutput = a.ncnnOutput;
            opts.ncnnThreads = a.ncnnThreads;
            opts.ncnnLightmode = a.ncnnLightmode;
#endif
            det = InferenceBackendRegistry::instance().createDetector(a.backend, opts, err);
            if (!det) {
                ok = false;
                if (err.empty()) err = "backend_unsupported";
            }
        }

        if (ok && det) {
            const std::string loadPath =
#if defined(VF_HAVE_NCNN) && VF_HAVE_NCNN
                a.modelPath.empty() ? a.ncnnParam : a.modelPath;
#else
                a.modelPath;
#endif
            if (!det->load(loadPath, err)) {
                ok = false;
            } else {
                backendName = det->name();
                const auto t2 = std::chrono::steady_clock::now();
                faces = det->detect(img, err);
                const auto t3 = std::chrono::steady_clock::now();
                msDetect = std::chrono::duration_cast<std::chrono::milliseconds>(t3 - t2).count();
                if (!err.empty()) ok = false;
            }
        }
    }

    const auto tEnd = std::chrono::steady_clock::now();
    const long long msTotal = std::chrono::duration_cast<std::chrono::milliseconds>(tEnd - t0).count();
    const long long tsMs = nowEpochMillis();

    std::string jout;
    jout.reserve(512 + faces.size() * 128);
    jout += "{";
    jout += "\"ok\":"; jout += (ok ? "true" : "false"); jout += ",";
    jout += "\"backend\":\""; jout += jsonEscape(backendName.empty() ? a.backend : backendName); jout += "\",";
    jout += "\"image\":\""; jout += jsonEscape(a.imagePath); jout += "\",";
    jout += "\"width\":"; jout += std::to_string(img.cols); jout += ",";
    jout += "\"height\":"; jout += std::to_string(img.rows); jout += ",";
    jout += "\"input_w\":"; jout += std::to_string(a.opt.inputW); jout += ",";
    jout += "\"input_h\":"; jout += std::to_string(a.opt.inputH); jout += ",";

    char dBuf[64];
    snprintf(dBuf, sizeof(dBuf), "%g", static_cast<double>(a.opt.scoreThreshold));
    jout += "\"score_threshold\":"; jout += dBuf; jout += ",";

    snprintf(dBuf, sizeof(dBuf), "%g", static_cast<double>(a.opt.nmsIouThreshold));
    jout += "\"nms_iou_threshold\":"; jout += dBuf; jout += ",";

    jout += "\"enable_keypoints5\":"; jout += (a.opt.enableKeypoints5 ? "true" : "false"); jout += ",";
    jout += "\"ms_load\":"; jout += std::to_string(msLoad); jout += ",";
    jout += "\"ms_detect\":"; jout += std::to_string(msDetect); jout += ",";
    jout += "\"ms_total\":"; jout += std::to_string(msTotal); jout += ",";
    jout += "\"timestamp_ms\":"; jout += std::to_string(tsMs); jout += ",";
    jout += "\"faces\":[";
    for (size_t i = 0; i < faces.size(); i++) {
        if (i > 0) jout += ",";
        const auto& f = faces[i];
        jout += "{";
        jout += "\"bbox\":{";

        snprintf(dBuf, sizeof(dBuf), "%g", static_cast<double>(f.bbox.x));
        jout += "\"x\":"; jout += dBuf; jout += ",";

        snprintf(dBuf, sizeof(dBuf), "%g", static_cast<double>(f.bbox.y));
        jout += "\"y\":"; jout += dBuf; jout += ",";

        snprintf(dBuf, sizeof(dBuf), "%g", static_cast<double>(f.bbox.width));
        jout += "\"w\":"; jout += dBuf; jout += ",";

        snprintf(dBuf, sizeof(dBuf), "%g", static_cast<double>(f.bbox.height));
        jout += "\"h\":"; jout += dBuf;

        jout += "},";

        snprintf(dBuf, sizeof(dBuf), "%g", static_cast<double>(f.score));
        jout += "\"score\":"; jout += dBuf;

        if (f.keypoints5.has_value()) {
            jout += ",\"keypoints5\":[";
            const auto& kps = *f.keypoints5;
            for (size_t j = 0; j < kps.size(); j++) {
                if (j > 0) jout += ",";
                char kBuf[128];
                snprintf(kBuf, sizeof(kBuf), "{\"x\":%g,\"y\":%g}", static_cast<double>(kps[j].x), static_cast<double>(kps[j].y));
                jout += kBuf;
            }
            jout += "]";
        }
        jout += "}";
    }
    jout += "],";
    jout += "\"err\":\""; jout += jsonEscape(err); jout += "\"";
    jout += "}";

    const std::string json = jout;
    std::cout << json << std::endl;

    std::filesystem::path dir = ok ? std::filesystem::path(a.outDir) : std::filesystem::path("ErrorLog");
    Storage::ensureDirectory(dir.string());
    const std::string filename = a.outPrefix + "_" + std::to_string(tsMs) + ".json";
    const std::filesystem::path outPath = dir / filename;
    {
        std::ofstream f(outPath, std::ios::out | std::ios::trunc);
        if (f.is_open()) f << json << std::endl;
    }

    return ok ? 0 : 1;
}

struct FaceInferCliArgs {
    FaceInferRequest req;
};

int runFaceInferCli(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Usage: vf_cli --face-infer <imagePath> "
                     "[--yolo-backend opencv] [--yolo-model <path>] [--yolo-config <path>] [--yolo-framework <name>] [--yolo-output-name <name>] "
                     "[--yolo-w 320] [--yolo-h 320] [--yolo-score 0.25] [--yolo-nms 0.45] [--yolo-kps5 1|0] [--yolo-letterbox 1|0] "
                     "[--yolo-swap-rb 1|0] [--yolo-scale 0.0039215686] [--yolo-mean-b 0] [--yolo-mean-g 0] [--yolo-mean-r 0] "
                     "[--yolo-opencv-backend 0] [--yolo-opencv-target 0] "
                     "[--arc-backend opencv] [--arc-model <path>] [--arc-config <path>] [--arc-framework <name>] [--arc-output-name <name>] [--arc-input-name <name>] [--arc-w 112] [--arc-h 112] "
                     "[--arc-model-version 1] [--arc-preprocess-version 1] "
                     "[--gallery-dir <dir>] [--topk N] [--threshold T] [--threshold-version <id>] [--consecutive 1] "
                     "[--face-select score_area|score|area|first] "
                     "[--detector-id yolo_face|scrfd_0.5gf] [--embedder-id arcface|mobilefacenet] [--face-profile-dir <dir>] "
                     "[--fake-detect 1|0] [--fake-embedding 1|0] [--int8 1|0]"
                  << std::endl;
        return 2;
    }

    FaceInferCliArgs a;
    a.req.imagePath = argv[2];
    // §I3：profile 模式与显式模型/后端参数互斥（冲突明确拒绝，不按参数顺序悄悄覆盖）。
    bool explicitModelArg = false;

    for (int i = 3; i < argc; i++) {
        const std::string k = argv[i];
        auto nextStr = [&](std::string& v) {
            if (i + 1 < argc) v = argv[++i];
        };
        auto nextInt = [&](int& v) {
            if (i + 1 < argc) v = std::stoi(argv[++i]);
        };
        auto nextSizeT = [&](std::size_t& v) {
            if (i + 1 < argc) v = static_cast<std::size_t>(std::stoull(argv[++i]));
        };
        auto nextFloat = [&](float& v) {
            if (i + 1 < argc) v = std::stof(argv[++i]);
        };
        auto nextBool = [&](bool& v) {
            if (i + 1 < argc) v = isFlagTrue(argv[++i]);
        };

        if (k == "--detector-id") { nextStr(a.req.detectorId); explicitModelArg = true; }
        else if (k == "--embedder-id") { nextStr(a.req.embedderId); explicitModelArg = true; }
        else if (k == "--face-profile-dir") nextStr(a.req.faceProfileDir);
        else if (k == "--yolo-backend") { nextStr(a.req.yoloBackend); explicitModelArg = true; }
        else if (k == "--yolo-model") { nextStr(a.req.yoloModelPath); explicitModelArg = true; }
        else if (k == "--yolo-config") nextStr(a.req.yoloConfigPath);
        else if (k == "--yolo-framework") nextStr(a.req.yoloFramework);
        else if (k == "--yolo-output-name") nextStr(a.req.yoloOutputName);
        else if (k == "--yolo-w") nextInt(a.req.yoloInputW);
        else if (k == "--yolo-h") nextInt(a.req.yoloInputH);
        else if (k == "--yolo-score") nextFloat(a.req.yoloScoreThreshold);
        else if (k == "--yolo-nms") nextFloat(a.req.yoloNmsIouThreshold);
        else if (k == "--yolo-kps5") nextBool(a.req.yoloEnableKeypoints5);
        else if (k == "--yolo-letterbox") nextBool(a.req.yoloLetterbox);
        else if (k == "--yolo-swap-rb") nextBool(a.req.yoloSwapRB);
        else if (k == "--yolo-scale") nextFloat(a.req.yoloScale);
        else if (k == "--yolo-mean-b") nextInt(a.req.yoloMeanB);
        else if (k == "--yolo-mean-g") nextInt(a.req.yoloMeanG);
        else if (k == "--yolo-mean-r") nextInt(a.req.yoloMeanR);
        else if (k == "--yolo-opencv-backend") nextInt(a.req.yoloOpenCvBackend);
        else if (k == "--yolo-opencv-target") nextInt(a.req.yoloOpenCvTarget);

        else if (k == "--yolo-ncnn-param") nextStr(a.req.yoloNcnnParam);
        else if (k == "--yolo-ncnn-bin") nextStr(a.req.yoloNcnnBin);
        else if (k == "--yolo-ncnn-input") nextStr(a.req.yoloNcnnInput);
        else if (k == "--yolo-ncnn-output") nextStr(a.req.yoloNcnnOutput);
        else if (k == "--yolo-ncnn-threads") nextInt(a.req.yoloNcnnThreads);
        else if (k == "--yolo-ncnn-lightmode") nextBool(a.req.yoloNcnnLightmode);

        else if (k == "--arc-backend") { nextStr(a.req.arcBackend); explicitModelArg = true; }
        else if (k == "--arc-model") { nextStr(a.req.arcModelPath); explicitModelArg = true; }
        else if (k == "--arc-config") nextStr(a.req.arcConfigPath);
        else if (k == "--arc-framework") nextStr(a.req.arcFramework);
        else if (k == "--arc-output-name") nextStr(a.req.arcOutputName);
        else if (k == "--arc-input-name") nextStr(a.req.arcInputName);
        else if (k == "--arc-w") nextInt(a.req.arcInputW);
        else if (k == "--arc-h") nextInt(a.req.arcInputH);

        else if (k == "--arc-ncnn-param") nextStr(a.req.arcNcnnParam);
        else if (k == "--arc-ncnn-bin") nextStr(a.req.arcNcnnBin);
        else if (k == "--arc-ncnn-input") nextStr(a.req.arcNcnnInput);
        else if (k == "--arc-ncnn-output") nextStr(a.req.arcNcnnOutput);
        else if (k == "--arc-ncnn-threads") nextInt(a.req.arcNcnnThreads);
        else if (k == "--arc-ncnn-lightmode") nextBool(a.req.arcNcnnLightmode);

        else if (k == "--arc-model-version") {
            int v = 1;
            nextInt(v);
            a.req.arcModelVersion = static_cast<std::uint32_t>(std::max(0, v));
        } else if (k == "--arc-preprocess-version") {
            int v = 1;
            nextInt(v);
            a.req.arcPreprocessVersion = static_cast<std::uint32_t>(std::max(0, v));
        }

        else if (k == "--gallery-dir") nextStr(a.req.galleryDir);
        else if (k == "--topk") nextSizeT(a.req.topK);
        else if (k == "--threshold") {
            nextFloat(a.req.acceptThreshold);
            a.req.acceptThresholdExplicit = true;
        }
        else if (k == "--threshold-version") nextStr(a.req.thresholdVersionId);
        else if (k == "--consecutive") nextInt(a.req.consecutivePassesToTrigger);

        else if (k == "--face-select") nextStr(a.req.faceSelectPolicy);

        else if (k == "--fake-detect") nextBool(a.req.fakeDetect);
        else if (k == "--fake-embedding") nextBool(a.req.fakeEmbedding);

        // `--int8 1|0`：显式设置 FaceInferRequest::int8Enabled（「期望精度」标志）。
        // §I3 起语义已变：**不再是**「先试 INT8 条目、失败再回落 FP32」的回落开关——装配集中在
        // runFaceInferOnce，检测/嵌入各由 --detector-id/--embedder-id 唯一选定（无盲试式回落）。
        // 本标志只作为期望精度参与装配缓存 key 与一致性判据（int8=true 只允许 ncnn 且量化资产），
        // 不改变所选 ID。双 INT8 profile 自动置真；FP32 profile 不清除显式 INT8 要求。
        // 与 `--fake-embedding` 同形（`1|true|yes|on` 为真，见 isFlagTrue），不是裸开关。
        // 默认 false。
        else if (k == "--int8") nextBool(a.req.int8Enabled);
    }

    // §I3：--face-profile-dir 与显式模型/后端参数互斥——profile 会派生这些字段，
    // 同给会构成「按参数顺序悄悄覆盖」的歧义，故明确拒绝。
    if (!a.req.faceProfileDir.empty() && explicitModelArg) {
        std::cerr << "--face-profile-dir 不能与 --detector-id/--embedder-id/--yolo-backend/--yolo-model/"
                     "--arc-backend/--arc-model 同时使用（模型/后端由 profile 派生）" << std::endl;
        return 2;
    }

    const auto o = runFaceInferOnce(a.req);
    std::cout << o.json << std::endl;

    std::filesystem::path dir = std::filesystem::path(o.auditDir);
    Storage::ensureDirectory(dir.string());
    const std::filesystem::path outPath = dir / o.auditFilename;
    {
        std::ofstream f(outPath, std::ios::out | std::ios::trunc);
        if (f.is_open()) f << o.json << std::endl;
    }

    return o.ok ? 0 : 1;
}

int runListModels() {
    ModelRegistry::ensureBuiltinRegistered();
    auto& reg = ModelRegistry::instance();
    auto all = reg.listAll();
    if (all.empty()) {
        std::cout << "No models registered." << std::endl;
        return 0;
    }
    std::cout << "\nRegistered models (" << all.size() << "):\n";
    std::cout << "  " << std::left
              << std::setw(20) << "ID"
              << std::setw(30) << "Display Name"
              << std::setw(14) << "Task Type"
              << std::setw(16) << "Recommended"
              << "Notes" << std::endl;
    std::cout << "  " << std::string(110, '-') << std::endl;
    for (const auto& e : all) {
        std::cout << "  " << std::left
                  << std::setw(20) << e.id
                  << std::setw(30) << e.displayName
                  << std::setw(14) << e.taskType
                  << std::setw(16) << e.recommendedFor
                  << e.notes << std::endl;
    }
    std::cout << std::endl;
    return 0;
}
