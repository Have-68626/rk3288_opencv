#include "InferenceBackendRegistry.h"

#include "NativeLog.h"
#include "adapters/YoloFaceAdapter.h"

#include <opencv2/core/ocl.hpp>

#include <exception>
#include <mutex>

using namespace vf_core;

namespace {

vf_accel::AccelContractStatus makeStatus(const std::string& key, bool requested, bool effective,
                                         const std::string& reason, const std::string& evidence) {
    vf_accel::AccelContractStatus status;
    status.key = key;
    status.requested = requested;
    status.effective = effective;
    status.reason = reason;
    status.evidence = evidence;
    return status;
}

std::unique_ptr<FaceDetector> createYoloAdapter(const DetectorBackendOptions& options,
                                                std::string& err) {
    auto adapter = std::make_unique<YoloFaceAdapter>();
    if (!adapter->configure(options, err)) {
        return nullptr;
    }
    return adapter;
}

}  // namespace

InferenceBackendRegistry& InferenceBackendRegistry::instance() {
    static InferenceBackendRegistry registry;
    return registry;
}

void InferenceBackendRegistry::ensureBuiltinRegistered() {
    static std::once_flag once;
    std::call_once(once, [] {
        auto& registry = instance();

        // opencv_dnn：恒可用；qualcomm 无独立实现，历史行为即回落 OpenCV DNN，故共用工厂，
        // 但二者能力自检分开报告。
        registry.registerDetectorBackend(
            "opencv_dnn", createYoloAdapter, [](bool requested) {
                return makeStatus("opencv_dnn", requested, true, "ok", "backend=opencv_dnn");
            });
        registry.registerDetectorBackend(
            "qualcomm", createYoloAdapter, [](bool requested) {
#if defined(VF_HAVE_QUALCOMM) && VF_HAVE_QUALCOMM
                return makeStatus("qualcomm", requested, false,
                                  requested ? "runtime_init_failed" : "build_disabled",
                                  "runtime_backend=not_implemented");
#else
                return makeStatus("qualcomm", requested, false,
                                  requested ? "missing_dependency" : "build_disabled",
                                  "runtime_backend=not_implemented");
#endif
            });

#if defined(VF_HAVE_NCNN) && VF_HAVE_NCNN
        registry.registerDetectorBackend(
            "ncnn", createYoloAdapter, [](bool requested) {
                return makeStatus("ncnn", requested, true,
                                  requested ? "ok" : "build_disabled", "build_enabled=1");
            });
#else
        // 未编译 ncnn：不提供工厂（createDetector 返回 standard "ncnn_backend_unavailable"），
        // 自检恒报 build_disabled（与 Engine 既有口径一致）。
        registry.registerDetectorBackend(
            "ncnn", DetectorFactory(), [](bool requested) {
                return makeStatus("ncnn", requested, false, "build_disabled", "build_enabled=0");
            });
#endif

        // mpp / opencl 只提供能力自检，不提供检测器工厂（解码/像素路径不在本注册表内）。
        registry.registerDetectorBackend(
            "mpp", DetectorFactory(), [](bool requested) {
#if defined(_WIN32)
                return makeStatus("mpp", requested, false, "unsupported_platform",
                                  "platform=windows");
#elif defined(VF_HAVE_MPP) && VF_HAVE_MPP
                return makeStatus("mpp", requested, true,
                                  requested ? "ok" : "build_disabled", "build_enabled=1");
#else
                return makeStatus("mpp", requested, false,
                                  requested ? "missing_dependency" : "build_disabled",
                                  "build_enabled=0");
#endif
            });
        registry.registerDetectorBackend(
            "opencl", DetectorFactory(), [](bool requested) {
                const bool have = cv::ocl::haveOpenCL();
                const bool use = cv::ocl::useOpenCL();
                std::string evidence = "useOpenCL=" + std::to_string(use ? 1 : 0) +
                                       " haveOpenCL=" + std::to_string(have ? 1 : 0);
                if (have) {
                    try {
                        const cv::ocl::Device device = cv::ocl::Device::getDefault();
                        evidence += " device=" + device.name() + " vendor=" + device.vendorName();
                    } catch (const std::exception& error) {
                        vflog::logWarn("InferenceBackendRegistry", "openclStatus",
                                       "OpenCL device info 获取异常: " + std::string(error.what()));
                    } catch (...) {
                        vflog::logWarn("InferenceBackendRegistry", "openclStatus",
                                       "OpenCL device info 获取异常 (unknown)");
                    }
                }
                return makeStatus("opencl", requested, use,
                                  use ? "ok" : (requested ? "missing_dependency" : "build_disabled"),
                                  evidence);
            });
    });
}

void InferenceBackendRegistry::registerDetectorBackend(const std::string& name,
                                                       DetectorFactory factory,
                                                       StatusProvider status) {
    const std::string key = normalizeBackendKey(name);
    if (key.empty()) return;
    std::unique_lock<std::shared_mutex> lock(mu_);
    backends_[key] = Slot{std::move(factory), std::move(status)};
}

bool InferenceBackendRegistry::hasDetectorBackend(const std::string& name) const {
    const std::string key = normalizeBackendKey(name);
    std::shared_lock<std::shared_mutex> lock(mu_);
    const auto it = backends_.find(key);
    return it != backends_.end() && static_cast<bool>(it->second.factory);
}

std::unique_ptr<FaceDetector> InferenceBackendRegistry::createDetector(
    const std::string& backend, const DetectorBackendOptions& options, std::string& err) {
    ensureBuiltinRegistered();
    const std::string key = normalizeBackendKey(backend);

    DetectorFactory factory;
    {
        std::shared_lock<std::shared_mutex> lock(mu_);
        const auto it = backends_.find(key);
        if (it != backends_.end()) factory = it->second.factory;
    }
    if (!factory) {
        // ncnn 未编译时保持历史错误串（pipeline/CLI 既有报告口径）。
        err = (key == "ncnn") ? std::string("ncnn_backend_unavailable")
                              : (key.empty() ? std::string("detector_backend_unsupported")
                                             : key + "_backend_unavailable");
        return nullptr;
    }
    std::string factoryErr;
    auto detector = factory(options, factoryErr);
    if (!detector) {
        err = factoryErr.empty() ? (key + "_backend_create_failed") : factoryErr;
    }
    return detector;
}

vf_accel::AccelContractStatus InferenceBackendRegistry::status(const std::string& name,
                                                               bool requested) const {
    ensureBuiltinRegistered();
    const std::string key = normalizeBackendKey(name);

    StatusProvider provider;
    {
        std::shared_lock<std::shared_mutex> lock(mu_);
        const auto it = backends_.find(key);
        if (it != backends_.end()) provider = it->second.status;
    }
    if (provider) return provider(requested);
    return makeStatus(key, requested, false,
                      requested ? "missing_dependency" : "build_disabled",
                      "no_status_provider");
}

std::vector<std::string> InferenceBackendRegistry::listDetectorBackends() const {
    std::shared_lock<std::shared_mutex> lock(mu_);
    std::vector<std::string> names;
    names.reserve(backends_.size());
    for (const auto& entry : backends_) {
        if (entry.second.factory) names.push_back(entry.first);
    }
    std::sort(names.begin(), names.end());
    return names;
}
