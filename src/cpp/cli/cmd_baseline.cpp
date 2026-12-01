/**
 * @file cmd_baseline.cpp
 * @brief `--face-baseline` 子命令及其独占辅助函数（自 main.cpp 逐字搬移，Task 1.3d）。
 */
#include "cli_commands.h"

#include "ArcFaceEmbedder.h"
#include "FaceAlign.h"
#include "FaceInferencePipeline.h"
#include "FaceSearch.h"
#include "FaceTemplate.h"
#include "Storage.h"
#include "YoloFaceDetector.h"
#include <opencv2/imgcodecs.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace rk_core;

static bool readAllBytes(const std::filesystem::path& p, std::vector<std::uint8_t>& bytesOut, std::string& err) {
    err.clear();
    bytesOut.clear();
    std::ifstream f(p, std::ios::binary);
    if (!f.is_open()) {
        err = "open_failed";
        return false;
    }
    f.seekg(0, std::ios::end);
    const std::streampos size = f.tellg();
    if (size < 0) {
        err = "tellg_failed";
        return false;
    }
    bytesOut.resize(static_cast<size_t>(size));
    f.seekg(0, std::ios::beg);
    if (!bytesOut.empty()) f.read(reinterpret_cast<char*>(bytesOut.data()), static_cast<std::streamsize>(bytesOut.size()));
    if (!f) {
        err = "read_failed";
        bytesOut.clear();
        return false;
    }
    return true;
}

// NOTE: 与 FaceInferStages.cpp:loadGalleryDir 逐字重复。
// 修改时请同步更新另一处，或后续抽出公共函数。
static bool loadGalleryDir(const std::string& dir,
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
        if (!readAllBytes(p, bytes, ioErr)) {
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
        if (e.embedding.size() != static_cast<size_t>(ArcFaceEmbedding::kDim)) {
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

static std::vector<std::string> listImagesInDir(const std::filesystem::path& dir) {
    std::vector<std::string> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec)) return out;
    for (const auto& it : std::filesystem::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!it.is_regular_file()) continue;
        const auto p = it.path();
        std::string ext = p.extension().string();
        for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".bmp") out.push_back(p.string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

// NOTE: 与 D3D11Renderer.cpp:percentileFromSorted **用途相同、算法不同**（原注释写「修改时请保持
// 逻辑一致」，会把人引向「两者应算出同一数值」——不成立，已订正）：
//   · 本函数 = **nearest-rank**（排序后取 ceil(q*n)-1，含端点），与
//     RealtimeFacePipeline.cpp 的 percentile95 同族，是本仓 CLI/基准口径的真源；
//   · D3D11Renderer 版 = **线性插值**（idx=(n-1)*q，在 i0/i1 间按 frac 插值），且 p<=0/>=1 分别
//     返回 front/back。两者在 n 与 q 相同的情况下给出**不同数值**，不得互相替换或「对齐」。
// main.cpp 需要独立实现（不依赖 Windows 渲染器）；若要统一，必须同时确认两侧用例与报告口径。
static double percentileNearestRank(std::vector<double> v, double q) {
    if (v.empty()) return 0.0;
    if (q <= 0.0) q = 0.0;
    if (q >= 1.0) q = 1.0;
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    const std::size_t idx = static_cast<std::size_t>(std::max<std::int64_t>(0, static_cast<std::int64_t>(std::ceil(q * static_cast<double>(n))) - 1));
    return v[std::min(idx, n - 1)];
}

static std::string joinCommandLine(int argc, char** argv) {
    std::size_t reserveSize = 0;
    for (int i = 0; i < argc; i++) {
        if (argv[i]) reserveSize += std::strlen(argv[i]) + 3;
    }
    std::string out;
    out.reserve(reserveSize);
    for (int i = 0; i < argc; i++) {
        if (i) out += " ";
        const std::string s = argv[i] ? argv[i] : "";
        if (s.find(' ') != std::string::npos) {
            out += "\"";
            out += s;
            out += "\"";
        } else {
            out += s;
        }
    }
    return out;
}

static std::size_t selectMainFaceIndex(const FaceDetections& faces, const std::string& policy) {
    if (faces.empty()) return 0;
    std::string p;
    p.reserve(policy.size());
    for (char c : policy) p.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));

    std::size_t bestIdx = 0;
    if (p == "first") return 0;
    if (p == "area" || p == "largest") {
        for (std::size_t i = 1; i < faces.size(); i++) {
            const auto& a = faces[i];
            const auto& b = faces[bestIdx];
            const float areaA = a.bbox.width * a.bbox.height;
            const float areaB = b.bbox.width * b.bbox.height;
            if (areaA > areaB) bestIdx = i;
        }
        return bestIdx;
    }
    for (std::size_t i = 1; i < faces.size(); i++) {
        const auto& a = faces[i];
        const auto& b = faces[bestIdx];
        const float areaA = a.bbox.width * a.bbox.height;
        const float areaB = b.bbox.width * b.bbox.height;
        if (a.score > b.score) bestIdx = i;
        else if (a.score == b.score && areaA > areaB) bestIdx = i;
    }
    return bestIdx;
}

struct FaceBaselineRow {
    std::string input;
    int runIndex = 0;
    bool ok = false;
    std::string stage;
    std::string message;
    bool hasFace = false;
    std::size_t faces = 0;
    long long msLoad = 0;
    long long msDetect = 0;
    long long msAlign = 0;
    long long msEmbed = 0;
    long long msSearch = 0;
    long long msTotal = 0;
};

struct FaceBaselineStats {
    std::size_t n = 0;
    double p50 = 0.0;
    double p95 = 0.0;
};

static FaceBaselineStats computeStats(const std::vector<double>& values) {
    FaceBaselineStats s;
    s.n = values.size();
    s.p50 = percentileNearestRank(values, 0.50);
    s.p95 = percentileNearestRank(values, 0.95);
    return s;
}

static bool writeFaceBaselineRawCsv(const std::filesystem::path& path, long long tsMs, const std::vector<FaceBaselineRow>& rows) {
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) return false;
    out << "ts_ms,input,run_index,ok,stage,message,has_face,faces,ms_load,ms_detect,ms_align,ms_embed,ms_search,ms_total\n";
    for (const auto& r : rows) {
        out << tsMs << ","
            << r.input << ","
            << r.runIndex << ","
            << (r.ok ? 1 : 0) << ","
            << r.stage << ","
            << r.message << ","
            << (r.hasFace ? 1 : 0) << ","
            << r.faces << ","
            << r.msLoad << ","
            << r.msDetect << ","
            << r.msAlign << ","
            << r.msEmbed << ","
            << r.msSearch << ","
            << r.msTotal
            << "\n";
    }
    return true;
}

static bool writeFaceBaselineSummaryCsv(const std::filesystem::path& path,
                                       long long tsMs,
                                       const std::string& inputPath,
                                       int warmup,
                                       int repeat,
                                       int detectStride,
                                       bool includeLoad,
                                       const FaceInferRequest& req,
                                       const FaceBaselineStats& total,
                                       const FaceBaselineStats& det,
                                       const FaceBaselineStats& emb,
                                       const FaceBaselineStats& sea,
                                       std::size_t okRuns,
                                       std::size_t errRuns) {
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) return false;
    out << "ts_ms,input_path,warmup,repeat,detect_stride,include_load,yolo_backend,arc_backend,yolo_w,yolo_h,arc_w,arc_h,topk,face_select_policy,ok_runs,err_runs,"
           "n_total,p50_total_ms,p95_total_ms,n_detect,p50_detect_ms,p95_detect_ms,n_embed,p50_embed_ms,p95_embed_ms,n_search,p50_search_ms,p95_search_ms\n";
    out << tsMs << ","
        << inputPath << ","
        << warmup << ","
        << repeat << ","
        << detectStride << ","
        << (includeLoad ? 1 : 0) << ","
        << req.yoloBackend << ","
        << req.arcBackend << ","
        << req.yoloInputW << ","
        << req.yoloInputH << ","
        << req.arcInputW << ","
        << req.arcInputH << ","
        << req.topK << ","
        << req.faceSelectPolicy << ","
        << okRuns << ","
        << errRuns << ","
        << total.n << ","
        << total.p50 << ","
        << total.p95 << ","
        << det.n << ","
        << det.p50 << ","
        << det.p95 << ","
        << emb.n << ","
        << emb.p50 << ","
        << emb.p95 << ","
        << sea.n << ","
        << sea.p50 << ","
        << sea.p95
        << "\n";
    return true;
}

static bool writeFaceBaselineMarkdown(const std::filesystem::path& path,
                                     long long tsMs,
                                     const std::string& title,
                                     const std::string& cmdLine,
                                     const std::string& outDir,
                                     const std::string& stem,
                                     const FaceInferRequest& req,
                                     int warmup,
                                     int repeat,
                                     int detectStride,
                                     bool includeLoad,
                                     const FaceBaselineStats& total,
                                     const FaceBaselineStats& det,
                                     const FaceBaselineStats& emb,
                                     const FaceBaselineStats& sea,
                                     std::size_t okRuns,
                                     std::size_t errRuns) {
    std::ofstream out(path, std::ios::out | std::ios::trunc);
    if (!out.is_open()) return false;

    out << "# " << title << "\n\n";
    out << "- ts_ms: " << tsMs << "\n";
    out << "- 复现命令: `" << cmdLine << "`\n";
    out << "- 输出目录: `" << outDir << "`\n";
    out << "- 输出文件:\n";
    out << "  - raw_csv: `" << outDir << "/" << stem << "_raw.csv`\n";
    out << "  - summary_csv: `" << outDir << "/" << stem << "_summary.csv`\n";
    out << "  - report_md: `" << outDir << "/" << stem << ".md`\n\n";

    out << "## 参数\n\n";
    out << "- warmup: " << warmup << "\n";
    out << "- repeat: " << repeat << "\n";
    out << "- detect_stride: " << detectStride << "\n";
    out << "- include_load: " << (includeLoad ? 1 : 0) << "\n";
    out << "- yolo_backend: " << req.yoloBackend << "\n";
    out << "- yolo_input: " << req.yoloInputW << "x" << req.yoloInputH << "\n";
    out << "- yolo_score_threshold: " << req.yoloScoreThreshold << "\n";
    out << "- yolo_nms_iou_threshold: " << req.yoloNmsIouThreshold << "\n";
    out << "- yolo_kps5: " << (req.yoloEnableKeypoints5 ? 1 : 0) << "\n";
    out << "- arc_backend: " << req.arcBackend << "\n";
    out << "- arc_input: " << req.arcInputW << "x" << req.arcInputH << "\n";
    out << "- gallery_dir: " << req.galleryDir << "\n";
    out << "- topk: " << req.topK << "\n";
    out << "- face_select_policy: " << req.faceSelectPolicy << "\n\n";

    out << "## 统计口径\n\n";
    out << "- msDetect: 人脸检测（YOLO detect）耗时\n";
    out << "- msEmbed: ArcFace embedding 推理耗时\n";
    out << "- msSearch: 1:N 检索耗时\n";
    out << "- msTotal: 本次循环总耗时（包含 detect/align/embed/search；是否包含 load 由 include_load 决定；不包含模型初始化与 gallery 加载）\n\n";

    out << "## 汇总（P50/P95）\n\n";
    out << "- 统计样本: ok_runs=" << okRuns << " err_runs=" << errRuns << "\n\n";
    out << "| metric | n | p50_ms | p95_ms |\n";
    out << "|---|---:|---:|---:|\n";
    out << "| msTotal | " << total.n << " | " << total.p50 << " | " << total.p95 << " |\n";
    out << "| msDetect | " << det.n << " | " << det.p50 << " | " << det.p95 << " |\n";
    out << "| msEmbed | " << emb.n << " | " << emb.p50 << " | " << emb.p95 << " |\n";
    out << "| msSearch | " << sea.n << " | " << sea.p50 << " | " << sea.p95 << " |\n";

    return true;
}

struct FaceBaselineCliArgs {
    std::string inputPath;
    FaceInferRequest req;
    int warmup = 5;
    int repeat = 50;
    int detectStride = 1;
    bool includeLoad = false;
    std::string outDir = "tests/reports/face_baseline";
    std::string outPrefix = "face_baseline";
    std::size_t maxImages = 0;
};

int runFaceBaselineCli(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Usage: rk3288_cli --face-baseline <imagePath|dir> "
                     "[--warmup 5] [--repeat 50] [--detect-stride 1] [--include-load 0|1] "
                     "[--out-dir tests/reports/face_baseline] [--out-prefix face_baseline] [--max-images 0] "
                     "[--yolo-backend opencv] [--yolo-model <path>] [--yolo-config <path>] [--yolo-framework <name>] [--yolo-output-name <name>] "
                     "[--yolo-w 320] [--yolo-h 320] [--yolo-score 0.25] [--yolo-nms 0.45] [--yolo-kps5 1|0] [--yolo-letterbox 1|0] "
                     "[--yolo-swap-rb 1|0] [--yolo-scale 0.0039215686] [--yolo-mean-b 0] [--yolo-mean-g 0] [--yolo-mean-r 0] "
                     "[--yolo-opencv-backend 0] [--yolo-opencv-target 0] "
                     "[--arc-backend opencv] [--arc-model <path>] [--arc-config <path>] [--arc-framework <name>] [--arc-output-name <name>] [--arc-input-name <name>] [--arc-w 112] [--arc-h 112] "
                     "[--arc-model-version 1] [--arc-preprocess-version 1] "
                     "[--gallery-dir <dir>] [--topk N] [--face-select score_area|score|area|first] "
                     "[--fake-detect 1|0] [--fake-embedding 1|0] [--int8 1|0]"
                  << std::endl;
        return 2;
    }

    FaceBaselineCliArgs a;
    a.inputPath = argv[2];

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

        if (k == "--warmup") nextInt(a.warmup);
        else if (k == "--repeat") nextInt(a.repeat);
        else if (k == "--detect-stride") nextInt(a.detectStride);
        else if (k == "--include-load") nextBool(a.includeLoad);
        else if (k == "--out-dir") nextStr(a.outDir);
        else if (k == "--out-prefix") nextStr(a.outPrefix);
        else if (k == "--max-images") nextSizeT(a.maxImages);

        else if (k == "--yolo-backend") nextStr(a.req.yoloBackend);
        else if (k == "--yolo-model") nextStr(a.req.yoloModelPath);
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

        else if (k == "--arc-backend") nextStr(a.req.arcBackend);
        else if (k == "--arc-model") nextStr(a.req.arcModelPath);
        else if (k == "--arc-config") nextStr(a.req.arcConfigPath);
        else if (k == "--arc-framework") nextStr(a.req.arcFramework);
        else if (k == "--arc-output-name") nextStr(a.req.arcOutputName);
        else if (k == "--arc-input-name") nextStr(a.req.arcInputName);
        else if (k == "--arc-w") nextInt(a.req.arcInputW);
        else if (k == "--arc-h") nextInt(a.req.arcInputH);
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
        else if (k == "--face-select") nextStr(a.req.faceSelectPolicy);

        else if (k == "--fake-detect") nextBool(a.req.fakeDetect);
        else if (k == "--fake-embedding") nextBool(a.req.fakeEmbedding);
        // `--int8 1|0`：只**解析并写入** FaceInferRequest::int8Enabled（与 `--face-infer` 的
        // 同名参数写法一致，但**不是**同一条有效通路，见下）。
        // ⚠️ 本子命令（`--face-baseline`）**不消费**该字段：基准路径自建 det / emb（见下方
        //    CreateOpenCvDnnYoloFaceDetector / ArcFaceEmbedder 的直用），**不调用
        //    runFaceInferOnce**、也就**不经过** FaceInferStages 的 INT8 回落分支 ⇒ 在基准里该开关
        //    **零效果：不发生 INT8 尝试、0 行 warn**，读数本就是 FP32。
        //    （原注释「该开关只贡献一行 warn，读数照常回落 FP32」失真——那行 warn 属 `--face-infer`
        //    的检测回落段，本路径根本走不到，已订正。）真正消费该字段的是 `--face-infer`。
        // bench 读数不会因本开关失真——原因正是「本路径从不读它」，而非「读了但回落」。
        else if (k == "--int8") nextBool(a.req.int8Enabled);
    }

    const long long tsMs = nowEpochMillis();
    const std::string stem = a.outPrefix + "_" + std::to_string(tsMs);

    Storage::ensureDirectory(a.outDir);
    const auto rawCsvPath = std::filesystem::path(a.outDir) / (stem + "_raw.csv");
    const auto summaryCsvPath = std::filesystem::path(a.outDir) / (stem + "_summary.csv");
    const auto mdPath = std::filesystem::path(a.outDir) / (stem + ".md");

    std::vector<std::string> inputs;
    std::error_code ec;
    const std::filesystem::path ip(a.inputPath);
    if (std::filesystem::is_directory(ip, ec)) {
        inputs = listImagesInDir(ip);
    } else {
        inputs.push_back(a.inputPath);
    }
    if (a.maxImages > 0 && inputs.size() > a.maxImages) inputs.resize(a.maxImages);
    if (inputs.empty()) {
        std::cerr << "FACE_BASELINE_ERROR input_empty path=" << a.inputPath << std::endl;
        return 3;
    }

    std::vector<FaceSearchEntry> galleryEntries;
    std::vector<std::string> galleryWarnings;
    std::string galleryErr;
    if (!loadGalleryDir(a.req.galleryDir, galleryEntries, galleryWarnings, galleryErr)) {
        std::cerr << "FACE_BASELINE_ERROR gallery_load_failed err=" << galleryErr << std::endl;
        return 4;
    }

    FaceSearchLinearIndex index;
    std::string indexErr;
    if (!index.reset(std::move(galleryEntries), static_cast<std::size_t>(ArcFaceEmbedding::kDim), indexErr)) {
        std::cerr << "FACE_BASELINE_ERROR index_reset_failed err=" << indexErr << std::endl;
        return 5;
    }

    std::unique_ptr<YoloFaceDetector> det;
    std::string detInitErr;
    YoloFaceOptions detOpt;
    detOpt.inputW = a.req.yoloInputW;
    detOpt.inputH = a.req.yoloInputH;
    detOpt.scoreThreshold = a.req.yoloScoreThreshold;
    detOpt.nmsIouThreshold = a.req.yoloNmsIouThreshold;
    detOpt.enableKeypoints5 = a.req.yoloEnableKeypoints5;
    detOpt.letterbox = a.req.yoloLetterbox;
    detOpt.swapRB = a.req.yoloSwapRB;
    detOpt.scale = a.req.yoloScale;
    detOpt.meanB = a.req.yoloMeanB;
    detOpt.meanG = a.req.yoloMeanG;
    detOpt.meanR = a.req.yoloMeanR;
    detOpt.opencvBackend = a.req.yoloOpenCvBackend;
    detOpt.opencvTarget = a.req.yoloOpenCvTarget;

    if (!a.req.fakeDetect) {
        if (a.req.yoloBackend == "opencv" || a.req.yoloBackend == "opencv_dnn") {
            det = CreateOpenCvDnnYoloFaceDetector();
            YoloFaceModelSpec spec;
            spec.modelPath = a.req.yoloModelPath;
            spec.configPath = a.req.yoloConfigPath;
            spec.framework = a.req.yoloFramework;
            spec.outputName = a.req.yoloOutputName;
            if (!det->load(spec, detOpt, detInitErr)) {
                std::cerr << "FACE_BASELINE_ERROR yolo_load_failed err=" << detInitErr << std::endl;
                return 6;
            }
        } else if (a.req.yoloBackend == "ncnn") {
            std::cerr << "FACE_BASELINE_ERROR yolo_load_failed err=ncnn_backend_requires_param_bin_via_yolo_face_cli" << std::endl;
            return 6;
        } else {
            std::cerr << "FACE_BASELINE_ERROR yolo_load_failed err=yolo_backend_unsupported" << std::endl;
            return 6;
        }
    }

    ArcFaceEmbedder emb;
    bool embOk = false;
    std::string embInitErr;
    if (!a.req.fakeEmbedding) {
        ArcFaceEmbedderConfig cfg;
        cfg.inputW = a.req.arcInputW;
        cfg.inputH = a.req.arcInputH;
        cfg.modelVersion = a.req.arcModelVersion;
        cfg.preprocessVersion = a.req.arcPreprocessVersion;
        cfg.opencvModel = a.req.arcModelPath;
        cfg.opencvConfig = a.req.arcConfigPath;
        cfg.opencvFramework = a.req.arcFramework;
        cfg.opencvOutput = a.req.arcOutputName;
        cfg.opencvInput = a.req.arcInputName;
        if (a.req.arcBackend == "opencv" || a.req.arcBackend == "opencv_dnn") cfg.backend = ArcFaceEmbedderConfig::BackendType::OpenCvDnn;
        else if (a.req.arcBackend == "ncnn") cfg.backend = ArcFaceEmbedderConfig::BackendType::Ncnn;
        else {
            std::cerr << "FACE_BASELINE_ERROR arc_init_failed err=arc_backend_unsupported" << std::endl;
            return 7;
        }

        embOk = emb.initialize(cfg, &embInitErr);
        if (!embOk) {
            std::cerr << "FACE_BASELINE_ERROR arc_init_failed err=" << embInitErr << std::endl;
            return 7;
        }
    }

    const int warmup = std::max(0, a.warmup);
    const int repeat = std::max(1, a.repeat);
    const int detectStride = std::max(1, a.detectStride);

    std::vector<FaceBaselineRow> rows;
    rows.reserve(static_cast<std::size_t>(inputs.size() * repeat));

    using clock = std::chrono::steady_clock;

    for (const auto& input : inputs) {
        cv::Mat baseImg;
        if (!a.includeLoad) {
            baseImg = cv::imread(input, cv::IMREAD_COLOR);
            if (baseImg.empty()) {
                std::cerr << "FACE_BASELINE_ERROR image_load_failed path=" << input << std::endl;
                return 8;
            }
        }

        FaceDetections cachedFaces;
        bool hasCachedFaces = false;

        const int totalLoops = warmup + repeat;
        for (int i = 0; i < totalLoops; i++) {
            FaceBaselineRow r;
            r.input = input;
            r.runIndex = i - warmup;
            r.ok = true;
            r.stage = "done";
            r.message = "";

            const auto t0 = clock::now();

            cv::Mat img;
            if (a.includeLoad) {
                const auto tl0 = clock::now();
                img = cv::imread(input, cv::IMREAD_COLOR);
                const auto tl1 = clock::now();
                r.msLoad = std::chrono::duration_cast<std::chrono::milliseconds>(tl1 - tl0).count();
                if (img.empty()) {
                    r.ok = false;
                    r.stage = "image_load";
                    r.message = "image_load_failed";
                }
            } else {
                img = baseImg;
            }

            FaceDetections faces;
            if (r.ok) {
                const bool needDetect = (!hasCachedFaces) || ((i % detectStride) == 0);
                if (a.req.fakeDetect) {
                    FaceDetection d;
                    d.bbox = cv::Rect2f(img.cols * 0.275f, img.rows * 0.275f, img.cols * 0.45f, img.rows * 0.45f);
                    d.score = 1.0f;
                    faces = {d};
                    hasCachedFaces = true;
                    cachedFaces = faces;
                } else if (needDetect) {
                    std::string detErr2;
                    const auto td0 = clock::now();
                    faces = det->detect(img, detErr2);
                    const auto td1 = clock::now();
                    r.msDetect = std::chrono::duration_cast<std::chrono::milliseconds>(td1 - td0).count();
                    if (!detErr2.empty()) {
                        r.ok = false;
                        r.stage = "yolo_detect";
                        r.message = detErr2;
                    } else {
                        hasCachedFaces = true;
                        cachedFaces = faces;
                    }
                } else {
                    faces = cachedFaces;
                }
            }

            r.faces = faces.size();

            FaceDetection mainFace;
            if (r.ok && !faces.empty()) {
                r.hasFace = true;
                mainFace = faces[selectMainFaceIndex(faces, a.req.faceSelectPolicy)];
            }

            cv::Mat aligned;
            if (r.ok && r.hasFace) {
                FaceAlignOptions aopt;
                aopt.outW = a.req.arcInputW;
                aopt.outH = a.req.arcInputH;
                aopt.preferKeypoints5 = true;
                const auto ta0 = clock::now();
                const auto ar = alignFaceForArcFace112(img, mainFace, aopt);
                const auto ta1 = clock::now();
                r.msAlign = std::chrono::duration_cast<std::chrono::milliseconds>(ta1 - ta0).count();
                if (ar.alignedBgr.empty()) {
                    r.ok = false;
                    r.stage = "align";
                    r.message = ar.err.empty() ? "align_failed" : ar.err;
                } else {
                    aligned = ar.alignedBgr;
                }
            }

            std::vector<float> embedding;
            bool embeddingOk = false;
            if (r.ok && r.hasFace) {
                const auto te0 = clock::now();
                if (a.req.fakeEmbedding) {
                    embedding.assign(static_cast<std::size_t>(ArcFaceEmbedding::kDim), 0.0f);
                    embeddingOk = true;
                } else if (embOk) {
                    std::string embedErr;
                    auto e = emb.embedAlignedFaceBgr(aligned, &embedErr);
                    if (!e.has_value()) {
                        r.ok = false;
                        r.stage = "arc_embed";
                        r.message = embedErr.empty() ? "arc_embed_failed" : embedErr;
                    } else {
                        embedding = std::move(e->values);
                        embeddingOk = (embedding.size() == static_cast<std::size_t>(ArcFaceEmbedding::kDim));
                        if (!embeddingOk) {
                            r.ok = false;
                            r.stage = "arc_embed";
                            r.message = "embed_dim_mismatch";
                        }
                    }
                } else {
                    r.ok = false;
                    r.stage = "arc_init";
                    r.message = "arc_not_initialized";
                }
                const auto te1 = clock::now();
                r.msEmbed = std::chrono::duration_cast<std::chrono::milliseconds>(te1 - te0).count();
            }

            if (r.ok && r.hasFace && embeddingOk) {
                const auto ts0 = clock::now();
                std::string searchErr;
                if (index.size() > 0) {
                    FaceSearchOptions opt;
                    opt.assumeL2Normalized = true;
                    (void)index.searchTopK(embedding, a.req.topK, opt, searchErr);
                }
                const auto ts1 = clock::now();
                r.msSearch = std::chrono::duration_cast<std::chrono::milliseconds>(ts1 - ts0).count();
                if (!searchErr.empty()) {
                    r.ok = false;
                    r.stage = "search";
                    r.message = searchErr;
                }
            }

            const auto t1 = clock::now();
            r.msTotal = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

            if (i >= warmup) rows.push_back(std::move(r));
        }
    }

    std::size_t okRuns = 0;
    std::size_t errRuns = 0;
    std::vector<double> totalMs;
    std::vector<double> detMs;
    std::vector<double> embMs;
    std::vector<double> seaMs;
    totalMs.reserve(rows.size());
    detMs.reserve(rows.size());
    embMs.reserve(rows.size());
    seaMs.reserve(rows.size());

    for (const auto& r : rows) {
        if (r.ok) okRuns++;
        else errRuns++;
        if (!r.ok || !r.hasFace) continue;
        totalMs.push_back(static_cast<double>(r.msTotal));
        detMs.push_back(static_cast<double>(r.msDetect));
        embMs.push_back(static_cast<double>(r.msEmbed));
        seaMs.push_back(static_cast<double>(r.msSearch));
    }

    const auto total = computeStats(totalMs);
    const auto detS = computeStats(detMs);
    const auto embS = computeStats(embMs);
    const auto seaS = computeStats(seaMs);

    bool ok = true;
    ok = ok && writeFaceBaselineRawCsv(rawCsvPath, tsMs, rows);
    ok = ok && writeFaceBaselineSummaryCsv(summaryCsvPath, tsMs, a.inputPath, warmup, repeat, detectStride, a.includeLoad, a.req, total, detS, embS, seaS, okRuns, errRuns);
    ok = ok && writeFaceBaselineMarkdown(mdPath, tsMs, "RK3288 人脸推理性能基线报告", joinCommandLine(argc, argv), a.outDir, stem, a.req, warmup, repeat, detectStride, a.includeLoad, total, detS, embS, seaS, okRuns, errRuns);
    if (!ok) {
        std::cerr << "FACE_BASELINE_ERROR write_failed out_dir=" << a.outDir << std::endl;
        return 9;
    }

    std::cout << "FACE_BASELINE_RESULT"
              << " p50_total_ms=" << total.p50
              << " p95_total_ms=" << total.p95
              << " p50_detect_ms=" << detS.p50
              << " p95_detect_ms=" << detS.p95
              << " p50_embed_ms=" << embS.p50
              << " p95_embed_ms=" << embS.p95
              << " p50_search_ms=" << seaS.p50
              << " p95_search_ms=" << seaS.p95
              << " ok_runs=" << okRuns
              << " err_runs=" << errRuns
              << std::endl;

    std::cout << "FACE_BASELINE_OUTPUT"
              << " out_dir=" << a.outDir
              << " stem=" << stem
              << std::endl;

    return 0;
}
