// Task 4c（P-WIN-02）：运行时热重载与模型清单自检（自 FramePipeline.cpp 拆出，逻辑未改）。
// 目的：把「候选装配 → 提交 → 诊断」从主 TU 剥离；FramePipeline.h 公共接口零变化。
#include "rk_win/FramePipeline.h"

#include "rk_win/DnnSsdFaceDetector.h"
#include "rk_win/EventLogger.h"
#include "rk_win/FrameProcessor.h"
#include "rk_win/RuntimeBootstrap.h"

#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace rk_win {

// ⚠️ ODR：本结构与 FramePipeline.cpp 内的同名定义必须逐字一致（拆分后没有共享的内部头；
//    本定义是唯一允许与该文件重复的形态，改动时两处必须同步）。
struct RuntimeSnapshot {
    std::shared_ptr<IRecognizer> recognizer;
    std::shared_ptr<DnnSsdFaceDetector> dnn;
    std::shared_ptr<FrameProcessor> processor;
};

namespace detail {
bool isPipelinePublishing(const FramePipeline* pipeline);  // 定义见 FramePipeline.cpp

void resetDetectorForStream(const std::shared_ptr<RuntimeSnapshot>& rt) {
    if (rt && rt->dnn && rt->dnn->ready()) {
        // dnnMu_ 已确认无共享不变式可护（A3）：快照保活 dnn 共享所有权，resetForStream 现为空操作；
        // 删除无用锁不改变线程安全语义（B06-014）
        rt->dnn->resetForStream();
    }
}
}  // namespace detail

// Manifest 自检：打印每个活动模型的 MODEL_MANIFEST_CHECK 诊断行（纯诊断、不阻塞）。
// 期望值须与 app/src/main/assets/lbpcascade_frontalface.xml 的 git blob（LF 规范）SHA256 同步。
// .gitattributes 已将 assets 声明 binary（不做行尾转换），checkout 后字节与 blob 一致，
// 故部署的 cascade 计算出的运行时 hash 恒等于此值（Q4-2 平台锚点，RW2/R2-3 双审 P2）。
// 更新模型文件后须更新此值。抽出为复用函数（Q4-4）：initialize 与 reloadRuntime 成功替换
// activeModels_ 后均调用，使日志反映重载后的 hash/manifest_match。调用方须已持有 modelsMu_ 锁。
void FramePipeline::checkModelManifestsLocked() const {
    for (const auto& m : activeModels_) {
        const char* match = "unknown";
        if (m.id == "cascade_frontalface") {
            match = (m.hash == "529f217132809f287aaed5cd35dc00d9bc9b2afebe46dd1fe90ecb67f1daad0d")
                ? "match" : "mismatch";
        }
        std::fprintf(stderr, "MODEL_MANIFEST_CHECK [id=%s] hash=%s manifest_match=%s\n",
            m.id.c_str(), m.hash.c_str(), match);
    }
}

bool FramePipeline::reloadRuntime(const AppConfig& cfg) {
    // 发布回调仍可只读回查；同步重载会形成 publication → lifecycle 的反向锁序，必须提前拒绝。
    if (detail::isPipelinePublishing(this)) return false;
    std::lock_guard<std::mutex> lifecycleLock(lifecycleMu_);
    // 候选装配会对同一 templateSpaceId 的加密库做整库 load；在途登记/清库帧的 run() 里同样
    // 会经 recognizer->saveDb() 整库落盘。二者必须互斥：否则候选读到旧快照，提交后新库的
    // 整库保存会把在途登记的人员覆盖掉（清库则可能被候选快照重新写回而复活人员）。
    // 锁序：lifecycleMu_ → databaseMutationMu_ → publicationMu_（见头文件字段注释）。
    std::unique_lock<std::mutex> databaseLock(databaseMutationMu_);
    auto bootstrap = RuntimeBootstrap::build(cfg);
    if (!bootstrap.ok) {
        // 候选装配失败不能丢弃仍可工作的配置、快照、模型清单与降级状态。
        bool initialFailure = false;
        {
            std::scoped_lock lock(mu_, runtimeMu_, modelsMu_);
            if (!runtime_) {
                // 初次装配没有可保留的旧运行时，须与 initialize 一样发布降级诊断，不能伪装仍在启动。
                auto failed = std::make_shared<RuntimeSnapshot>();
                failed->recognizer = std::move(bootstrap.recognizer);
                failed->dnn = std::move(bootstrap.detector);
                failed->processor = std::make_shared<FrameProcessor>(failed->recognizer.get());
                runtime_ = std::move(failed);
                cfg_ = cfg;
                activeModels_ = std::move(bootstrap.models);
                initialFailure = true;
            }
            runtimeReloadWarning_ = bootstrap.warning;
        }
        if (initialFailure) updateDegradedState(false, bootstrap.warning);
        {
            std::lock_guard<std::mutex> lock(renderMu_);
            render_.status = bootstrap.warning;
        }
        {
            std::lock_guard<std::mutex> lock(eventsMu_);
            if (events_) events_->append("model_init_failed", bootstrap.warning);
        }
        runtimeReloadGen_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    auto snap = std::make_shared<RuntimeSnapshot>();
    snap->recognizer = std::move(bootstrap.recognizer);
    snap->dnn = std::move(bootstrap.detector);
    snap->processor = std::make_shared<FrameProcessor>(snap->recognizer.get());
    // 装配在屏障外进行，旧预览可继续；提交与整帧发布互斥，不能在检查后释放再发布。
    std::lock_guard<std::mutex> publicationLock(publicationMu_);
    bool cancelledEnrollment = false;
    {
        // 配置读者使用 mu_；同一次成功提交发布配套的配置、运行时和模型快照。
        std::scoped_lock lock(mu_, runtimeMu_, modelsMu_);
        cfg_ = cfg;
        runtime_ = std::move(snap);
        // 登记与清库只作用于请求时的运行时；切换后必须重新发起，避免写入另一模型空间。
        ++enrollEpoch_;
        cancelledEnrollment = enrollRequested_.load();
        enrollRequested_ = false;
        enrollRemaining_ = 0;
        clearDbRequested_ = false;
        runtimeReloadWarning_.clear();
        activeModels_ = std::move(bootstrap.models);
        // Q4-4：重载成功后重跑 manifest 校验——activeModels_ 已替换为 reload 后的模型，
        // 校验随之重跑，使日志反映重载后的 hash/manifest_match（与 initialize 一致，纯诊断不阻塞）。
        checkModelManifestsLocked();
    }
    {
        std::lock_guard<std::mutex> lock(renderMu_);
        // 旧画面已绘制身份标签，必须连同结构化身份清空，避免新空间沿用旧叠加像素。
        render_.faces.clear();
        render_.bgr.release();
        render_.status = cancelledEnrollment ? "模型已切换，登记已取消" : "模型运行时已重载";
    }
    updateDegradedState(true, bootstrap.warning);
    // 重载完成，代次 +1：成功重载必然改变代次（B06-020 治理项，禁止"伪成功"——
    // reload 端点据此向调用方证明重载确实发生，而非仅返回占位状态）。
    runtimeReloadGen_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

}  // namespace rk_win
