/**
 * @file jni/bridge_gallery.cpp
 * @brief 人脸图库域实现（Task 2.2 自 native_face_bridge.cpp 拆出）
 *
 * 内容：replaceGallery 的内存图库重建与 Engine 原子注入（换库 + 按新库有效身份精准撤销）。
 * 入口/注册仍保留在 native_face_bridge.cpp（薄层），共享状态与校验工具见
 * native_face_bridge_internal.h。
 *
 * 安全红线：模板与原始 embedding 向量**严禁写入日志**；本文件仅记录计数、状态等非敏感元数据。
 */
#include <jni.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine.h"
#include "FaceSearch.h"
#include "jni_shared.h"
#include "native_face_bridge_internal.h"

namespace vf_facebridge {

// 把当前图库快照注入 Engine 的图库覆盖接缝（Engine 未创建时为空操作）。
//
// 语义修正（上轮未覆盖项 B）：改用**原子提交** applyGalleryUpdate（换库 + 按新库有效身份
// 精准撤销身份），取代此前只换库、不撤销身份的单向接口。原因：activateRuntime 换
// 模型后，旧模型轨迹的 stableId 若不撤销会被持续保留——而新旧模型嵌入空间不同，残留 id 在新库
// 并无对应，表现为「换模型后持续 VERIFIED <旧id>」直至该人离开画面 2 帧。keepIds 取新库全部
// personId（FaceSearchLinearIndex::entries() 的 e.id，与 bridge_replaceGallery 同法），未命中者
// 身份清为 "Unknown"（保留轨迹本体与 bbox）。
bool injectGalleryToEngine(const std::shared_ptr<GallerySlot>& slot, const std::string& spaceId) {
    if (!g_engine) return true;
    std::shared_ptr<const FaceSearchLinearIndex> snap;
    {
        std::lock_guard<std::mutex> lock(slot->mutex);
        if (slot->spaceId == spaceId) snap = slot->snapshot;
    }
    // 由新图库快照构造有效身份集合；空快照 → 空 keepIds → 全部撤销（不丢框）。
    std::vector<std::string> keepIds;
    if (snap) {
        const std::vector<FaceSearchEntry>& entries = snap->entries();
        keepIds.reserve(entries.size());
        for (const FaceSearchEntry& e : entries) keepIds.push_back(e.id);
    }
    return g_engine->applyGalleryUpdate(std::move(snap), keepIds, spaceId);
}

// ========== replaceGallery ==========
jstring bridge_replaceGallery(JNIEnv* env, jclass /* clazz */,
                              jstring templateSpaceId, jobjectArray personIds, jobjectArray embeddings) {
    try {
        std::lock_guard<std::mutex> runtimeLock(state().runtimeMutex);
        if (!templateSpaceId) {
            return toJString(env, errJson("FACE_GALLERY_SPACE_INVALID", "必须显式指定图库空间"));
        }
        std::string spaceId;
        const auto status = readStringChecked(env, templateSpaceId, spaceId);
        if (status == ReadStringStatus::Oom) {
            return toJString(env, errJson("FACE_GALLERY_SPACE_OOM", "读取图库空间失败（内存不足）"));
        }
        if (!spaceId.empty() && !vf_core::FaceRuntimeManifest::isValidTemplateSpaceId(spaceId)) {
            return toJString(env, errJson("FACE_GALLERY_SPACE_INVALID", "图库空间标识无效"));
        }
        if (!personIds || !embeddings) {
            return toJString(env, errJson("FACE_GALLERY_NULL", "personIds/embeddings 为空"));
        }
        const jsize idCount = env->GetArrayLength(personIds);
        const jsize embCount = env->GetArrayLength(embeddings);
        // 边界：personIds 数必须等于 embedding 数。
        if (idCount != embCount) {
            return toJString(env, errJson("FACE_GALLERY_COUNT_MISMATCH",
                "personIds(" + std::to_string(idCount) + ") 与 embeddings(" +
                std::to_string(embCount) + ") 数量不一致"));
        }
        if (idCount < 0 || static_cast<std::size_t>(idCount) > kGalleryCapacity) {
            return toJString(env, errJson("FACE_GALLERY_TOO_LARGE",
                "gallery 条目数超过上限 " + std::to_string(kGalleryCapacity)));
        }

        std::vector<FaceSearchEntry> entries;
        entries.reserve(static_cast<std::size_t>(idCount));
        // 本次图库有效身份集合（personIds），供跟踪身份**精准撤销**（第三波审查 #1：
        // 只撤销已不在新图库中的身份，保留其他人的稳定身份）。仅作内存内临时集合，
        // 绝不写入日志（安全红线）。
        std::vector<std::string> keepIds;
        keepIds.reserve(static_cast<std::size_t>(idCount));
        // 红线：本循环内 early-return（空 id / 非法 embedding）或异常展开时，已累积条目的
        // embedding 必须清零——此时 entries 尚未被搬走，本守卫是**真覆盖**。
        // ⚠️ 与 FaceSearchLinearIndex::reset 的分工（FACE-ENROLL-009）：reset 的**失败**路径由 reset
        // 自行就地擦除，**勿依赖本守卫**。原因：新形参 `std::vector<FaceSearchEntry>&&` 是**不消费**的
        // —— reset 失败时不会执行 `std::move(entries)`，故那份 entries 并未被搬空，彼时本守卫析构会
        // **冗余地**再擦一遍（无害）。即本守卫在该路径上是**冗余的真覆盖**，不是"不起作用"。
        // （刻意不写行号：本注释在改动中曾两次因行号漂移失准，符号名才是不腐的锚点。）
        auto entriesGuard = makeScopeClearGuard([&entries] {
            for (auto& e : entries) secureClear(e.embedding);
        });
        for (jsize i = 0; i < idCount; ++i) {
            jstring idRef = static_cast<jstring>(env->GetObjectArrayElement(personIds, i));
            std::string id;
            const auto idStatus = readStringChecked(env, idRef, id);
            if (idRef) env->DeleteLocalRef(idRef);
            if (idStatus == ReadStringStatus::Oom) {
                return toJString(env, errJson("FACE_GALLERY_OOM", "读取 personId 内存不足"));
            }
            if (id.empty()) {
                return toJString(env, errJson("FACE_GALLERY_BAD_ID", "存在空 personId"));
            }

            jobject embRef = env->GetObjectArrayElement(embeddings, i);
            std::vector<float> vec;
            // 单条 embedding 局部队列：非有限值/异常路径都不留明文。
            auto vecGuard = makeScopeClearGuard([&vec] { secureClear(vec); });
            const char* code = nullptr;
            std::string message;
            const bool ok = readDirectEmbedding(env, embRef, vec, code, message);
            if (embRef) env->DeleteLocalRef(embRef);
            if (!ok) {
                return toJString(env, errJson(code, message));
            }

            FaceSearchEntry entry;
            // 若 push_back 因异常失败，本条目 embedding 仍在此作用域内，需清零。
            auto entryGuard = makeScopeClearGuard([&entry] { secureClear(entry.embedding); });
            entry.id = std::move(id);
            // 先复制 id 进有效身份集合，再随 entry 移入图库（entry.id 之后被 reset 移走）。
            keepIds.push_back(entry.id);
            entry.embedding = std::move(vec);
            entries.push_back(std::move(entry));
        }

        std::string indexErr;
        auto& s = state();
        FaceSearchLinearIndex candidate;
        if (!candidate.reset(std::move(entries), kEmbeddingDim, indexErr)) {
            return toJString(env, errJson("FACE_GALLERY_INVALID", indexErr));
        }
        const std::size_t count = candidate.size();
        const std::size_t dim = candidate.dim();
        auto gallerySnap = std::make_shared<const FaceSearchLinearIndex>(candidate);
        // 图库变化后同步到 Engine 的实时匹配接缝（Engine 未创建时忽略；激活时会重取快照）。
        if (g_engine) {
            // 删除人员 / 注册提交均经本 replaceGallery 路径。**原子提交（第三波审查 #4 残留竞态
            // 闭合）**：改由 applyGalleryUpdate 在**单一 tracksMu_ 临界区**内一次性完成
            //「换图库覆盖 + 按新库有效身份 keepIds 精准撤销跟踪身份」。
            // 因果：此前是「精准撤销(keepIds)」与「换图库(snap)」
            // **两次独立持锁调用**，二者之间的缝隙内引擎线程可用**旧图库**跑完一帧——该帧检测
            // 已认证（旧库含被删者）会把身份重新写入轨迹，随后新库（已无此人）生效却被持久保留，
            // 等同 #2 复发。合并为单次调用后，「换库」与「撤销」之间不存在可观测中间态：任何
            // 引擎帧要么看到（旧库 + 旧身份），要么看到（新库 + 已撤销身份）。
            // 精准撤销而非全清：多人场景删除/注册一人不再抹掉其他人的稳定身份（第三波审查 #1）；
            // 空图库 → keepIds 为空 → 全部清为 Unknown（不丢框）。
            // 注：Engine 侧 assignRealtimeIdentities 读库走 realtimeGalleryMu_（非 tracksMu_），
            // 故另有「读库→提交」更小窗口，已由 Engine 的图库代次作废机制闭合（见 applyGalleryUpdate）。
            if (!g_engine->applyGalleryUpdate(gallerySnap, keepIds, spaceId)) {
                return toJString(env, errJson("FACE_GALLERY_SPACE_MISMATCH", "图库不属于当前生效模型，已保留旧库"));
            }
        }

        {
            std::lock_guard<std::mutex> lock(s.mutex);
            s.gallery = std::move(candidate);
            s.galleryLoaded = true;
            std::lock_guard<std::mutex> slotLock(s.gallerySlot->mutex);
            s.gallerySlot->spaceId = spaceId;
            s.gallerySlot->snapshot = std::move(gallerySnap);
        }

        return toJString(env, okJson(
            "\"count\":" + std::to_string(count) +
            ",\"dim\":" + std::to_string(dim)));
    } catch (const std::exception& e) {
        return toJString(env, errJson("FACE_GALLERY_EXCEPTION", e.what()));
    } catch (...) {
        return toJString(env, errJson("FACE_GALLERY_UNKNOWN", "unknown error"));
    }
}

}  // namespace vf_facebridge
