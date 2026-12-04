/**
 * @file jni/bridge_runtime.cpp
 * @brief 人脸运行时域实现（Task 2.2 自 native_face_bridge.cpp 拆出）
 *
 * 内容：profile 校验暂存（loadProfile）、实时管线激活（activateRuntime，含 Engine 未创建时的
 * pending 补激活与失败还原）、运行时状态查询（getRuntimeStatus），以及供 JNI 内部消费的
 * bindActiveFaceInferRequest / applyPendingFaceRuntimeActivation。
 * 入口/注册仍保留在 native_face_bridge.cpp（薄层），共享状态与校验工具见
 * native_face_bridge_internal.h。
 *
 * 安全红线：模板与原始 embedding 向量**严禁写入日志**；本文件仅记录状态/契约 reason。
 */
#include <jni.h>

#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine.h"
#include "FaceInferencePipeline.h"
#include "FaceRuntimeProfile.h"
#include "NativeLog.h"
#include "jni_shared.h"
#include "native_face_bridge_internal.h"
#include "pipeline/RealtimeFacePipeline.h"

#define TAG "RK3288_JNI"

namespace rk_facebridge {

// 构造带真实 hooks 的实时管线：默认装配（manifest 校验 / SCRFD / ArcFace / 自检 / 基准），
// 仅覆盖 loadGallery —— 返回进程内已注册的不可变图库快照（空快照 = 合法空图库），
// 使 reload 产出的快照图库与 NativeFaceBridge.replaceGallery 的内存注册一致。
// galleryDir 参数保留契约位：当前图库来自内存注册，不读磁盘，故有意忽略。
rk_core::RealtimePipelineHooks makeActivatedHooks(const std::shared_ptr<GallerySlot>& slot) {
    rk_core::RealtimePipelineHooks hooks = rk_core::makeDefaultRealtimePipelineHooks();
    hooks.loadGallery =
        [slot](const rk_core::FaceRuntimeProfile& profile, const std::string&,
               std::string& err) -> std::shared_ptr<const FaceSearchLinearIndex> {
        err.clear();
        std::lock_guard<std::mutex> lock(slot->mutex);
        return slot->spaceId == profile.templateSpaceId ? slot->snapshot : nullptr;
    };
    return hooks;
}

// ========== loadProfile ==========
/**
 * 校验并暂存 profile（语义澄清，P1-2）：
 * parseV1 只做格式/ABI/路径/SHA 字段格式校验，**不加载推理管线、不做模型文件存在性校验、
 * 不跑自检**。因此本方法只返回 validated/staged（effective 恒为 false），绝不谎报「已加载生效」。
 *
 * 「加载并生效」的唯一入口是 bridge_activateRuntime；文件级校验由两条正式路径承担：
 *   - Java FaceModelManager.verifyModelFiles（导入/切换前对稳定目录的存在性 + LFS + SHA-256）；
 *   - activateRuntime → RealtimeFacePipeline::reload → hooks.verifyFiles
 *     （= FaceRuntimeManifest::verifyFiles，对真实 baseDir 复核）。
 * 之所以不给本方法加 baseDir：会与上述两条路径重复，且扩大 JNI 面而不增加安全网。
 */
jstring bridge_loadProfile(JNIEnv* env, jclass /* clazz */,
                           jstring manifestJson, jstring currentAbi) {
    try {
        std::string manifest;
        std::string abi;
        if (readStringChecked(env, manifestJson, manifest) == ReadStringStatus::Oom ||
            readStringChecked(env, currentAbi, abi) == ReadStringStatus::Oom) {
            return toJString(env, errJson("FACE_PROFILE_OOM", "读取 profile 参数内存不足"));
        }
        if (manifest.empty()) {
            return toJString(env, errJson("FACE_PROFILE_EMPTY", "manifest 为空"));
        }
        if (abi.empty()) {
            return toJString(env, errJson("FACE_PROFILE_ABI_EMPTY", "currentAbi 为空"));
        }

        rk_core::FaceRuntimeProfile profile;
        std::string err;
        if (!rk_core::FaceRuntimeManifest::parseV1(manifest, abi, profile, err)) {
            return toJString(env, errJson("FACE_PROFILE_INVALID", err));
        }

        auto& s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        s.profile = std::move(profile);
        // 仅置「已校验暂存」位；不放行 effective，避免被解释为管线已生效。
        s.profileValidated = true;
        // 仅记录 profileId/modelVersion 等非敏感元数据。
        rklog::logInfo(TAG, __func__, "face runtime profile validated (staged)");

        return toJString(env, okJson(
            "\"validated\":true,\"staged\":true,\"effective\":false"
            ",\"profileId\":\"" + jsonEscape(s.profile.profileId) +
            "\",\"modelVersion\":\"" + jsonEscape(s.profile.modelVersion) +
            "\",\"embeddingDim\":" + std::to_string(s.profile.embeddingDim)));
    } catch (const std::exception& e) {
        return toJString(env, errJson("FACE_PROFILE_EXCEPTION", e.what()));
    } catch (...) {
        return toJString(env, errJson("FACE_PROFILE_UNKNOWN", "unknown error"));
    }
}

// ========== activateRuntime ==========
/**
 * 激活实时管线：把 (manifest, baseDir, abi, galleryDir) 绑定到 Engine 的
 * RealtimeFacePipeline，使 Android 端从「仅预览 missing_model」切换到真实检测/识别。
 *
 * 两条路径：
 * - Engine 已创建：先让候选管线 reload，**成功才** setRealtimePipeline(新管线)；
 *   失败不替换，旧管线与 Engine 的 realtimeGallery_ 原样保留（#2 修复）。
 * - Engine 未创建：把参数暂存 FaceBridgeState（pendingActivation），待 jni/engine.cpp
 *   创建 Engine 后调用 applyPendingFaceRuntimeActivation() 补一次激活。
 *
 * 返回 JSON 仅含状态元数据（pending/effective/reason/generation），不含模板/向量。
 * reload 失败时返回 ok=false + reason/evidence。⚠️ 这**不是**「供 Java 侧回滚激活指针」：
 * Java 侧 FaceModelManager.activate 在 ok=false 时**不写任何指针**（激活指针的唯一写点
 * persistActive 只在激活成功后才落定），故旧配置天然保留、**无需回滚**；「运行态回滚」由
 * bestEffortReactivate 在**若干持久化失败路径**上承担（不限于 persistActive 一处：导入路径的
 * writeCommitWitness 写入失败、导入路径与切换路径的 persistActive 写入失败——共 3 个调用点，
 * 见 FaceModelManager），与本次 reload 失败**无关**。JNI 暴露面也没有任何 profile 复位接口。
 * 与之配套：本函数失败分支自行还原 native 侧的 s.profile/s.profileValidated（该还原在生产流程下的
 * 可见性见下方快照处的注记）。
 */
jstring bridge_activateRuntime(JNIEnv* env, jclass /* clazz */, jstring manifestJson,
                              jstring baseDir, jstring currentAbi, jstring galleryDir) {
    try {
        std::lock_guard<std::mutex> runtimeLock(state().runtimeMutex);
        std::string manifest;
        std::string base;
        std::string abi;
        std::string gallery;
        if (readStringChecked(env, manifestJson, manifest) == ReadStringStatus::Oom) {
            return toJString(env, errJson("FACE_PROFILE_OOM", "读取 manifest 内存不足"));
        }
        if (readStringChecked(env, baseDir, base) == ReadStringStatus::Oom ||
            readStringChecked(env, currentAbi, abi) == ReadStringStatus::Oom ||
            readStringChecked(env, galleryDir, gallery) == ReadStringStatus::Oom) {
            return toJString(env, errJson("FACE_RUNTIME_OOM", "读取运行时参数内存不足"));
        }
        if (manifest.empty()) {
            return toJString(env, errJson("FACE_PROFILE_EMPTY", "manifest 为空"));
        }
        if (abi.empty()) {
            return toJString(env, errJson("FACE_PROFILE_ABI_EMPTY", "currentAbi 为空"));
        }
        if (base.empty()) {
            return toJString(env, errJson("FACE_RUNTIME_BASEDIR_EMPTY", "baseDir 为空"));
        }

        // 复用与 loadProfile 相同的严格 manifest 校验（ABI/路径/SHA 格式）。
        rk_core::FaceRuntimeProfile profile;
        std::string perr;
        if (!rk_core::FaceRuntimeManifest::parseV1(manifest, abi, profile, perr)) {
            return toJString(env, errJson("FACE_PROFILE_INVALID", perr));
        }

        auto& s = state();
        std::shared_ptr<GallerySlot> slot;
        // 失败还原用：先取「进入本次调用前」的 profile 快照。本临界区在 reload 之前就写入了
        // s.profile/s.profileValidated，若不以快照回退，一次**失败**的激活会留下「已校验并
        // 暂存了新 profile」的假象——getRuntimeStatus 会报出一个并未生效的 profileId/
        // embeddingDim（而 effective 仍为 false，两者互相打架）。还原见下方 !reload.ok 分支。
        // ⚠️ 只涉及 s.profile / s.profileValidated：pendingActivation* 四件套是**有意保留**的。
        // ⚠️⚠️ **还原在 Android 生产 Java 流程下是 no-op**（如实登记，勿把它读成生产可见的回滚）：
        //    FaceModelManager 的两条生产路径（importZip ⑥ 与 activate）都在调 nativeActivateRuntime
        //    **之前**先调 nativeValidateProfile（= 本文件的 bridge_loadProfile），而它已把
        //    s.profile/s.profileValidated 写成**同一个 manifest** ⇒ 此处快照 prevProfile 与本次新
        //    profile **逐字段相等**，还原等于把新值写回自己。
        //    只有**绕过 loadProfile 直接调 activateRuntime** 的调用方（直接的 JNI 调用方、测试）
        //    才可见差异——对它们本还原仍然正确，故保留而非删除。
        rk_core::FaceRuntimeProfile prevProfile;
        bool prevValidated = false;
        {
            std::lock_guard<std::mutex> lock(s.mutex);
            prevProfile = s.profile;
            prevValidated = s.profileValidated;
            s.profile = profile;
            // 校验暂存位；是否真正生效仍以 reload.ok（下文的 effective）为准。
            s.profileValidated = true;
            // 先登记 pending 参数：若 Engine 尚未创建，engine.cpp 创建后据此补激活；
            // Engine 已存在且本次 reload 成功提交后才消费（见下）。激活失败保留该标记，
            // 既允许后续重试，也绝不制造「已生效」假象。
            s.pendingActivation = true;
            s.pendingManifest = manifest;
            s.pendingBaseDir = base;
            s.pendingAbi = abi;
            s.pendingGalleryDir = gallery;
            slot = s.gallerySlot;
        }

        bool pending = false;
        rk_core::RealtimeReloadResult reload;  // 默认 ok=false/reason 空/generation=0
        if (g_engine) {
            // #2 修复：候选管线先在 Engine 之外完成 reload，成功才提交替换。
            // 旧实现先 setRealtimePipeline（替换旧管线并清空 realtimeGallery_）再 reload，
            // reload 失败无法回滚 -> 旧配置被丢弃且仍报成功。此处 reload 失败时旧管线与
            // realtimeGallery_ 原样保留，绝不提交半成品。
            auto pipe = std::make_shared<rk_core::RealtimeFacePipeline>(makeActivatedHooks(slot));
            reload = pipe->reload(manifest, base, abi, gallery);
            if (reload.ok) {
                if (!g_engine->setRealtimePipeline(pipe)) {
                    return toJString(env, errJson("FACE_RUNTIME_COMMIT_REJECTED", "模型提交被拒绝，保留原运行态"));
                }
                if (!injectGalleryToEngine(slot, profile.templateSpaceId)) {
                    return toJString(env, errJson("FACE_GALLERY_SPACE_MISMATCH", "生效模型与图库空间不一致"));
                }
                // 提交成功才消费 pending，避免 Engine 重建（若未来发生）时重复激活。
                std::lock_guard<std::mutex> lock(s.mutex);
                s.pendingActivation = false;
                s.effectiveBaseDir = base;
                s.effectiveSpaceId = profile.templateSpaceId;
            }
            // reload 失败：不替换旧管线、不消费 pending（保留参数以便重试）；
            // effective 仍由旧快照决定，不会留下「已生效」假象。
            // （s.profile / s.profileValidated 的还原不在此处，而在下方 !reload.ok 返回分支。）
        } else {
            pending = true;  // 不在此创建 Engine：由 nativeInit 负责，创建后补激活
        }

        if (pending) {
            // pending 属正常时序（Engine 尚未创建），effective 恒 false。
            // ⚠️ 本路径**不还原** s.profile/s.profileValidated（如实登记，本批只登记不改行为）：
            //    冷启动顺序下（Java 先 loadProfile 再 activateRuntime、此时 Engine 尚未创建）s.profile
            //    已是**尚未生效**的新 profile 而 profileValidated=true ⇒ getRuntimeStatus 会报出该
            //    profileId/embeddingDim，与 effective=false 不一致。
            //    为何本批不修：pending 是**正常时序**而非失败，与失败分支的「还原」语义不同——此处
            //    还原会把上一 profile 写回，反而让 getRuntimeStatus 与「待补激活」队列更矛盾；彻底修需要
            //    给「已暂存但未生效」一个明确状态语义（改契约，超出本批注释改动面）。
            rklog::logInfo(TAG, __func__, "realtime activation pending");
            return toJString(env, okJson(
                "\"pending\":true,\"effective\":false,\"reason\":\"pending\",\"generation\":0"));
        }
        if (!reload.ok) {
            // 激活失败：ok=false + reason/evidence。Java 侧据「ok=false」**保留原配置且不写激活
            // 指针**——指针从未被写过，所以这里没有「回滚」动作可做（详见函数头注释）。
            // 下面还原的是 **native 侧**刚写入的 s.profile / s.profileValidated，与 Java 指针无关：
            // 二者必须与「未生效」这一结论一致，否则 getRuntimeStatus 的 profileValidated/
            // profileId/embeddingDim 会描述一个并未生效的 profile。pendingActivation* 四件套
            // **不还原**（有意保留以便重试）。
            // ⚠️ 生产 Android 流程下 prevProfile 与本次 profile 逐字段相等（因 activateRuntime 之前
            //    必先经 loadProfile 写入同一个 manifest，见上方快照注记）⇒ 本次还原在生产下是
            //    **no-op**，只在「绕过 loadProfile 直连 activateRuntime」的调用方处可见差异。
            {
                // 与本次赋值同锁；getRuntimeStatus 亦持该锁，故还原无撕裂读窗口。
                std::lock_guard<std::mutex> lock(s.mutex);
                s.profile = std::move(prevProfile);
                s.profileValidated = prevValidated;
            }
            rklog::logWarn(TAG, __func__, "realtime activation failed reason=" + reload.reason);
            return toJString(env,
                std::string("{\"ok\":false,\"pending\":false,\"effective\":false,\"reason\":\"") +
                jsonEscape(reload.reason) + "\",\"generation\":" +
                std::to_string(reload.generation) +
                ",\"error\":{\"code\":\"FACE_RUNTIME_ACTIVATE_FAILED\",\"message\":\"" +
                jsonEscape(reload.evidence.empty() ? reload.reason : reload.evidence) +
                "\"}}");
        }
        // 仅记录状态/契约 reason，不含任何模型内容或向量。
        rklog::logInfo(TAG, __func__, "realtime activation ok reason=" + reload.reason);
        return toJString(env, okJson(
            "\"pending\":false,\"effective\":true,\"reason\":\"ok\",\"generation\":" +
            std::to_string(reload.generation)));
    } catch (const std::exception& e) {
        return toJString(env, errJson("FACE_RUNTIME_ACTIVATE_EXCEPTION", e.what()));
    } catch (...) {
        return toJString(env, errJson("FACE_RUNTIME_ACTIVATE_UNKNOWN", "unknown error"));
    }
}

// ========== getRuntimeStatus ==========
jstring bridge_getRuntimeStatus(JNIEnv* env, jclass /* clazz */) {
    try {
        // Engine 侧实时快照状态（不持 FaceBridgeState 锁，避免与 Engine 线程潜在锁序问题）。
        // effective：模型/自检/基准全部通过；reason：最近一次实时路径契约码。
        bool effective = false;
        std::string reason;
        if (g_engine) {
            effective = g_engine->getRealtimeEffective();
            reason = g_engine->getRealtimeReason();
        }
        // 尚未跑帧时 Engine reason 为空：按快照是否生效给出确定值，UI 不再误报就绪。
        if (reason.empty()) {
            reason = effective ? "ok" : "missing_model";
        }

        auto& s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        const std::size_t galleryCount = s.galleryLoaded ? s.gallery.size() : 0;
        const std::size_t galleryDim = s.galleryLoaded ? s.gallery.dim() : 0;
        return toJString(env, okJson(
            // profileValidated：manifest 已校验并暂存（磁盘/格式层面），**不代表**管线已生效；
            // profileLoaded：仅为旧消费方（MainActivity 兜底）保留的同值别名，语义同 validated。
            // 是否「已加载生效」只看 effective/reason（来自 Engine 实时快照）。
            std::string("\"profileValidated\":") + boolJson(s.profileValidated) +
            ",\"profileLoaded\":" + boolJson(s.profileValidated) +
            ",\"profileId\":\"" + jsonEscape(s.profileValidated ? s.profile.profileId : std::string()) + "\"" +
            ",\"embeddingDim\":" + std::to_string(s.profileValidated ? s.profile.embeddingDim : 0) +
            ",\"galleryLoaded\":" + boolJson(s.galleryLoaded) +
            ",\"galleryCount\":" + std::to_string(galleryCount) +
            ",\"galleryDim\":" + std::to_string(galleryDim) +
            ",\"enrollmentState\":\"" + (s.enrollActive ? "ENROLLING" : "IDLE") + "\"" +
            ",\"effective\":" + boolJson(effective) +
            ",\"reason\":\"" + jsonEscape(reason) + "\""));
    } catch (const std::exception& e) {
        return toJString(env, errJson("FACE_RUNTIME_STATUS_EXCEPTION", e.what()));
    } catch (...) {
        return toJString(env, errJson("FACE_RUNTIME_STATUS_UNKNOWN", "unknown error"));
    }
}

}  // namespace rk_facebridge

// 以下两项是 jni_shared.h 声明的进程内 API（非 JNI 导出），由 runtime 域实现。
bool bindActiveFaceInferRequest(rk_core::FaceInferRequest& request, std::string& reason) {
    auto& s = rk_facebridge::state();
    std::lock_guard<std::mutex> runtimeLock(s.runtimeMutex);
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!g_engine || !g_engine->getRealtimeEffective() || s.effectiveBaseDir.empty()) {
        reason = "missing_model";
        return false;
    }
    request.faceProfileDir = s.effectiveBaseDir;
    request.templateSpaceId = s.effectiveSpaceId;
    request.gallerySnapshotSpaceId = s.effectiveSpaceId;
    std::lock_guard<std::mutex> slotLock(s.gallerySlot->mutex);
    request.gallerySnapshot = s.gallerySlot->spaceId == s.effectiveSpaceId ? s.gallerySlot->snapshot : nullptr;
    if (!request.gallerySnapshot) request.gallerySnapshot = std::make_shared<const FaceSearchLinearIndex>();
    request.galleryDir.clear();
    reason.clear();
    return true;
}

void applyPendingFaceRuntimeActivation() {
    using rk_facebridge::GallerySlot;
    std::lock_guard<std::mutex> runtimeLock(rk_facebridge::state().runtimeMutex);
    // 仅在 Engine 已创建时由 jni/engine.cpp 调用；一次性消费 pending 参数。
    std::string manifest;
    std::string base;
    std::string abi;
    std::string gallery;
    std::shared_ptr<GallerySlot> slot;
    {
        auto& s = rk_facebridge::state();
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!s.pendingActivation) return;
        manifest = s.pendingManifest;
        base = s.pendingBaseDir;
        abi = s.pendingAbi;
        gallery = s.pendingGalleryDir;
        slot = s.gallerySlot;
        // 有意不在此处清 pending：只有候选管线 reload 成功提交后才消费，
        // 失败则保留标记（不制造「已生效」假象，且 Engine 重建时可重试）。
    }
    if (!g_engine || manifest.empty() || base.empty() || abi.empty()) return;

    // #2 修复：与 bridge_activateRuntime 同序——候选管线先 reload，成功才提交替换；
    // 失败保留 Engine 现有管线与 realtimeGallery_，绝不先替换再 reload。
    auto pipe = std::make_shared<rk_core::RealtimeFacePipeline>(
        rk_facebridge::makeActivatedHooks(slot));
    const rk_core::RealtimeReloadResult r = pipe->reload(manifest, base, abi, gallery);
    if (!r.ok) {
        // 待激活补做失败：显式记录契约 reason（模型缺失等），由 getRuntimeStatus 暴露。
        // ⚠️ 本路径**既不还原 s.profile/s.profileValidated、也不清 pendingActivation**（如实登记，
        //    本批只登记不改行为）：冷启动顺序下（loadProfile 已把同一个 profile 写入 s）s.profile
        //    恒为**未生效**的新 profile 而 profileValidated=true ⇒ getRuntimeStatus 会报出该
        //    profileId/embeddingDim（effective 仍为 false）。pendingActivation 保留则是**有意**的：
        //    Engine 重建/重试时可再补做（见上方取值处的注释）。
        //    为何本批不修：清 pending 会永久丢掉这次激活请求；而还原需要另存一份「激活前 profile」
        //    快照（新状态位），且与 bridge_activateRuntime 的快照语义需一并重新设计，超出本批注释面。
        rklog::logWarn(TAG, __func__, "pending activation failed reason=" + r.reason);
        return;
    }
    if (!g_engine->setRealtimePipeline(pipe)) return;
    const auto snapshot = pipe->snapshot();
    if (!snapshot || !rk_facebridge::injectGalleryToEngine(slot, snapshot->profile.templateSpaceId)) return;
    {
        // 提交成功才消费 pending。
        auto& s = rk_facebridge::state();
        std::lock_guard<std::mutex> lock(s.mutex);
        s.pendingActivation = false;
        s.effectiveBaseDir = base;
        s.effectiveSpaceId = snapshot->profile.templateSpaceId;
    }
    rklog::logInfo(TAG, __func__, "pending activation applied");
}
