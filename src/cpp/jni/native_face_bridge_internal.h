/**
 * @file jni/native_face_bridge_internal.h
 * @brief 人脸桥接域的内部共享声明（Task 2.2 拆分用；**不对外暴露**）
 *
 * 背景：native_face_bridge.cpp 已按「运行时 / 图库 / 注册」拆成三个实现文件
 * （bridge_runtime.cpp / bridge_gallery.cpp / bridge_enrollment.cpp），保留
 * native_face_bridge.cpp 作为薄入口（注册表 + 共享状态定义）。三组实现必须共享同一份
 * 进程内状态（profile、图库快照、注册会话、采集回调槽）与边界校验辅助，故把**声明**收敛到
 * 本内部头；实现仍分布在各 .cpp（state() 为 inline 函数局部静态，全进程唯一）。
 *
 * 安全红线不变：模板与原始 embedding 向量严禁写入日志；本头只提供内存态与校验工具。
 */
#pragma once

#include <jni.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "FaceRuntimeProfile.h"
#include "FaceSearch.h"

namespace vf_facebridge {

// 512 维 ArcFace/MobileFaceNet 模板；与 Java 侧 NativeFaceBridge.EMBEDDING_DIM 保持一致。
inline constexpr std::size_t kEmbeddingDim = 512;
inline constexpr std::size_t kEmbeddingBytes = kEmbeddingDim * sizeof(float);
// 内存人脸库容量上限（任务13 边界要求）。
inline constexpr std::size_t kGalleryCapacity = 1000;

// 不可变图库快照槽：reload 的 loadGallery 钩子与 replaceGallery 更新共用同一槽。
// 槽内只放 shared_ptr<const FaceSearchLinearIndex>，读侧加锁复制指针后即可在锁外安全使用，
// 避免「reload 读可变索引」与「replaceGallery 替换索引」并发导致的数据竞争。
struct GallerySlot {
    std::mutex mutex;
    std::string spaceId;
    std::shared_ptr<const FaceSearchLinearIndex> snapshot;
};

/**
 * #1 注册采集回调槽：持有 Java 侧 direct ByteBuffer 的全局引用与回调方法 ID，
 * 供 native 引擎线程逐帧回调。字段读写均在 mutex 下进行。
 *
 * 生命周期由 startEnrollmentCapture/stopEnrollmentCapture 管理：
 * stop 先经 Engine::setEnrollmentCapture(false) 静默在途回调，再释放全局引用。
 */
struct EnrollmentCaptureSlot {
    // 串行化 start/stop 的整段状态变更。slot 字段与 Engine 的 enabled/cb 分属两处，
    // 若 start 的「置 active=true → setEnrollmentCapture(true)」被并发 stop 穿插，会出现
    // enabled=true 而 active=false/cb_=nullptr 的谎报；持本锁可消除该穿插。
    // 注意：不可在持本锁时等待 Engine 在途回调（否则回调取 slot.mutex 时互等死锁）。
    std::mutex lifecycleMutex;
    std::mutex mutex;
    bool active = false;
    jobject embeddingBuffer = nullptr;  // direct ByteBuffer 全局引用（内嵌回传 512 维）
    void* embeddingAddr = nullptr;      // 上述 ByteBuffer 的底层地址（回调内 memcpy 写入）
    jclass bridgeClass = nullptr;       // NativeFaceBridge 全局引用（跨线程调用必需）
    jmethodID onFrameMethod = nullptr;  // onEnrollmentFrame(ByteBuffer, float[])
    JavaVM* vm = nullptr;               // 回调线程 Attach 用
};

// 进程内单例状态。除 captureSlot 这一「初始化后不再替换」的 shared_ptr 槽位（可无锁读取其
// 引用，见该字段注；回调线程刻意不持本锁）外，其余字段的读写都在 mutex 下进行；
// 注册会话模板仅驻内存，取走/取消即清零。
struct FaceBridgeState {
    // 激活与换库共用提交顺序，防止候选 reload 读完旧槽后覆盖刚提交的新图库。
    std::mutex runtimeMutex;
    std::mutex mutex;
    vf_core::FaceRuntimeProfile profile;
    // 仅表示 manifest 已通过格式/ABI 校验并暂存，**不代表**推理管线已加载生效。
    // 真正的「已加载生效」由 Engine 实时快照的 effective/reason 表达（getRuntimeStatus）。
    bool profileValidated = false;
    FaceSearchLinearIndex gallery;
    bool galleryLoaded = false;
    std::shared_ptr<GallerySlot> gallerySlot = std::make_shared<GallerySlot>();
    bool enrollActive = false;
    std::string enrollPersonId;
    std::vector<float> enrollEmbedding;

    // #1 注册采集回调槽（shared_ptr 仅初始化一次，不重置，故回调线程可无锁读取引用）。
    std::shared_ptr<EnrollmentCaptureSlot> captureSlot = std::make_shared<EnrollmentCaptureSlot>();

    // Engine 尚未创建时的待激活参数（activateRuntime 先于 nativeInit 调用）：
    // engine.cpp 创建 Engine 后经 applyPendingFaceRuntimeActivation() 一次性消费。
    bool pendingActivation = false;
    std::string pendingManifest;
    std::string pendingBaseDir;
    std::string pendingAbi;
    std::string pendingGalleryDir;
    std::string effectiveBaseDir;
    std::string effectiveSpaceId;
};

/** 进程内单例状态（inline 函数局部静态：跨 TU 唯一，定义随头文件分发）。 */
inline FaceBridgeState& state() {
    static FaceBridgeState s;
    return s;
}

inline const char* boolJson(bool v) { return v ? "true" : "false"; }

// 受限 JSON 转义：仅用于 profileId/modelVersion 等短标识，避免手写 JSON 被破坏。
inline std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                out += (static_cast<unsigned char>(c) < 0x20) ? ' ' : c;
                break;
        }
    }
    return out;
}

inline std::string okJson(const std::string& kv) {
    return kv.empty() ? std::string("{\"ok\":true}") : std::string("{\"ok\":true,") + kv + "}";
}

inline std::string errJson(const char* code, const std::string& message) {
    if (!code) code = "FACE_UNKNOWN";
    return std::string("{\"ok\":false,\"error\":{\"code\":\"") + code +
           "\",\"message\":\"" + jsonEscape(message) + "\"}}";
}

inline jstring toJString(JNIEnv* env, const std::string& s) {
    return env->NewStringUTF(s.c_str());
}

enum class ReadStringStatus { Ok, Null, Oom };

// 读取 jstring 并区分「空引用 / OOM / 成功」。OOM 时清除挂起异常并返回 Oom，
// 调用方可据 status 返回 *_OOM，而不是把失败误报成「入参为空」。
inline ReadStringStatus readStringChecked(JNIEnv* env, jstring s, std::string& out) {
    out.clear();
    if (!s) return ReadStringStatus::Null;
    const char* c = env->GetStringUTFChars(s, nullptr);
    if (!c) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return ReadStringStatus::Oom;
    }
    out.assign(c);
    env->ReleaseStringUTFChars(s, c);
    return ReadStringStatus::Ok;
}

inline std::string readString(JNIEnv* env, jstring s) {
    std::string out;
    readStringChecked(env, s, out);
    return out;
}

// 就地清零向量的**全部元素**、再清空长度，降低模板在内存中的驻留时间。
// ⚠️ 准确语义（勿读成「清零并释放」）：v.clear() 只把 size 置 0，**不释放容量**，
//    capacity 与堆块原样保留（元素已由上面的 fill 全置 0，故保留的堆块内无明文）。
//    容量**刻意保留**（不 shrink）——真实理由是这个加速手段的**收益近零**，而非「普遍会抖动」；
//    若某调用方确需归还内存，请在调用后自行调用 shrink_to_fit。
inline void secureClear(std::vector<float>& v) {
    std::fill(v.begin(), v.end(), 0.0f);
    v.clear();
}
inline void secureClear(std::vector<std::uint8_t>& v) {
    std::fill(v.begin(), v.end(), static_cast<std::uint8_t>(0));
    v.clear();
}

/**
 * 通用 RAII 清零守卫：析构时执行清理函数。
 * 用于保证明文模板/向量的局部副本在正常 return、提前 return 以及异常展开等
 * 所有路径上都被清零（仅清零，不写入任何日志）。
 */
template <typename Fn>
class ScopeClearGuard {
public:
    explicit ScopeClearGuard(Fn fn) : fn_(std::move(fn)) {}
    ~ScopeClearGuard() { fn_(); }
    ScopeClearGuard(const ScopeClearGuard&) = delete;
    ScopeClearGuard& operator=(const ScopeClearGuard&) = delete;

private:
    Fn fn_;
};

template <typename Fn>
ScopeClearGuard<Fn> makeScopeClearGuard(Fn fn) {
    return ScopeClearGuard<Fn>(std::move(fn));
}

/**
 * 读取一个 direct ByteBuffer 作为单条 512 维 embedding。
 * 校验失败时写出错误码与消息并返回 false；不记录任何向量内容。
 */
inline bool readDirectEmbedding(JNIEnv* env, jobject buffer, std::vector<float>& out,
                                const char*& code, std::string& message) {
    if (!buffer) {
        code = "FACE_EMB_NULL";
        message = "embedding ByteBuffer 为空";
        return false;
    }
    void* addr = env->GetDirectBufferAddress(buffer);
    const jlong capacity = env->GetDirectBufferCapacity(buffer);
    // GetDirectBufferCapacity 对非 direct buffer 返回 -1，是与 GetDirectBufferAddress==nullptr 的双重守卫。
    if (addr == nullptr || capacity < 0) {
        code = "FACE_EMB_NOT_DIRECT";
        message = "embedding 必须为 direct ByteBuffer";
        return false;
    }
    if (capacity != static_cast<jlong>(kEmbeddingBytes)) {
        code = "FACE_EMB_BAD_LENGTH";
        message = "embedding 长度必须精确为 " + std::to_string(kEmbeddingBytes) + " 字节";
        return false;
    }
    out.resize(kEmbeddingDim);
    // memcpy 规避 direct buffer 可能的未对齐访问（UB）。
    std::memcpy(out.data(), addr, kEmbeddingBytes);
    for (float v : out) {
        if (!std::isfinite(v)) {
            secureClear(out);
            code = "FACE_EMB_NON_FINITE";
            message = "embedding 含 NaN/Inf";
            return false;
        }
    }
    return true;
}

// 图库快照注入 Engine（定义在 bridge_gallery.cpp；运行时激活路径也用它）。
// Engine 未创建时返回 true（空操作），与拆出前语义一致。
bool injectGalleryToEngine(const std::shared_ptr<GallerySlot>& slot, const std::string& spaceId);

}  // namespace vf_facebridge

// M2-2c 兼容桥：tests/cpp 等本批范围外的消费者继续使用旧名 rk_facebridge（M2-3b 清理）。
namespace rk_facebridge = vf_facebridge;
