/**
 * @file jni/bridge_enrollment.cpp
 * @brief 人脸注册域实现（Task 2.2 自 native_face_bridge.cpp 拆出）
 *
 * 内容：注册会话（begin/cancel/status/takeEnrollmentTemplate）、#1 注册采集逐帧回调
 * （onEnrollmentCaptureSample + 每线程 JNIEnv 缓存）与采集开关（start/stopEnrollmentCapture）。
 * 入口/注册仍保留在 native_face_bridge.cpp（薄层），共享状态与校验工具见
 * native_face_bridge_internal.h。
 *
 * 安全红线：模板与原始 embedding 向量**严禁写入日志**；本文件仅记录计数、状态等非敏感元数据。
 */
#include <jni.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "Engine.h"
#include "FaceTemplate.h"
#include "NativeLog.h"
#include "jni_shared.h"
#include "native_face_bridge_internal.h"

#define TAG "RK3288_JNI"

namespace vf_facebridge {

namespace {
// AttachCurrentThread 的 C++ 重载在 NDK（JNIEnv**）与桌面 JDK（void**）不同；
// 用 SFINAE 优先匹配 JNIEnv**，失败时回退 void**，避免按平台宏分支（CI 语法检查不定义 __ANDROID__）。
template <typename Vm>
auto attachCurrentThreadImpl(Vm* vm, JNIEnv** env, int)
    -> decltype(vm->AttachCurrentThread(env, nullptr)) {
    return vm->AttachCurrentThread(env, nullptr);
}

template <typename Vm>
jint attachCurrentThreadImpl(Vm* vm, JNIEnv** env, long) {
    return vm->AttachCurrentThread(reinterpret_cast<void**>(env), nullptr);
}

template <typename Vm>
jint attachCurrentThread(Vm* vm, JNIEnv** env) {
    return attachCurrentThreadImpl(vm, env, 0);
}
}  // namespace

// #1 注册采集回调的 metrics 打包数组长度（须与 Java 侧 NativeFaceBridge.ENROLL_METRICS_LEN 一致）：
//   [0]frameWidth [1]frameHeight [2]detScore [3]faceCount
//   [4]grayMean [5]grayStd [6]laplacianVariance [7]保留位（原 areaRatio，已删）
//   [8..11]bbox(left,top,right,bottom) [12..21]landmarks(x0,y0,...,x4,y4)
constexpr jsize kEnrollMetricsLen = 22;

// #4 每线程 JNIEnv 缓存：注册采集回调始终运行在同一 native 引擎线程，逐脸
// AttachCurrentThread/DetachCurrentThread 的开销在多人脸/30fps 下可观；改为本线程首次
// 回调时 Attach 一次并复用，线程退出时由缓存对象析构统一 Detach（仅 Detach 本线程
// 自己 Attach 的情形；Java 线程自带 env 不 Detach）。
struct ThreadEnvCache {
    JavaVM* vm = nullptr;
    JNIEnv* env = nullptr;
    bool attachedByUs = false;
    ~ThreadEnvCache() {
        if (attachedByUs && vm) vm->DetachCurrentThread();
    }
};

/**
 * 取本线程可用的 JNIEnv，必要时 Attach（仅首次）。
 * @return 可用 env；GetEnv 返回 JNI_EVERSION 等非 JNI_OK/JNI_EDETACHED 错误时返回 nullptr，
 *         调用方必须兜底早退，否则会在未初始化的 env 上解引用（NewFloatArray 等）崩溃。
 */
JNIEnv* acquireThreadEnv(JavaVM* vm) {
    static thread_local ThreadEnvCache cache;
    static thread_local bool failureLogged = false;
    if (vm == nullptr) return nullptr;
    if (cache.env != nullptr && cache.vm == vm) return cache.env;
    JNIEnv* env = nullptr;
    const jint st = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        // 本文件只由 Android 构建（cmake/android.cmake 的 native-lib）、CI 的 NDK 头语法检查
        // 与宿主 JNI 探针编译；NDK 头为 AttachCurrentThread(JNIEnv**, void*)，桌面 JDK 为
        // void**，由 attachCurrentThread 的 SFINAE 在编译期选择。
        const jint attached = attachCurrentThread(vm, &env);
        if (attached != JNI_OK || env == nullptr) {
            if (!failureLogged) {
                failureLogged = true;
                vflog::logWarn(TAG, "acquireThreadEnv",
                               "AttachCurrentThread failed status=" + std::to_string(static_cast<int>(attached)));
            }
            return nullptr;
        }
        cache.attachedByUs = true;
    } else if (st != JNI_OK || env == nullptr) {
        if (!failureLogged) {
            failureLogged = true;
            vflog::logWarn(TAG, "acquireThreadEnv",
                           "GetEnv failed status=" + std::to_string(static_cast<int>(st)));
        }
        return nullptr;  // 非 EDETACHED 的其他错误码：env 未初始化，直接放弃本帧
    } else {
        cache.attachedByUs = false;  // env 由 Java 线程自带，线程退出时不 Detach
    }
    cache.vm = vm;
    cache.env = env;
    return env;
}

// 标记本线程正身处 Java 注册采集回调内。若 Java 监听器在回调内同步调用
// start/stopEnrollmentCapture，JNI 边界据此显式拒绝（返回错误 JSON），避免其与正在等待
// 在途回调的关闭路径争用生命周期锁形成死锁；文档见 NativeFaceBridge 对应方法。
thread_local bool t_inEnrollmentFrameCallback = false;

// ========== beginEnrollment ==========
jstring bridge_beginEnrollment(JNIEnv* env, jclass /* clazz */,
                               jstring personId, jobject embedding) {
    try {
        std::string id;
        const auto readStatus = readStringChecked(env, personId, id);
        if (readStatus == ReadStringStatus::Oom) {
            return toJString(env, errJson("FACE_ENROLL_OOM", "读取 personId 失败（内存不足）"));
        }
        if (id.empty()) {
            return toJString(env, errJson("FACE_ENROLL_BAD_ID", "personId 为空"));
        }

        std::vector<float> vec;
        // 红线：局部队列在失败/异常（含移入 state 之前抛错）时也必须清零。
        auto vecGuard = makeScopeClearGuard([&vec] { secureClear(vec); });
        const char* code = nullptr;
        std::string message;
        if (!readDirectEmbedding(env, embedding, vec, code, message)) {
            return toJString(env, errJson(code, message));
        }

        auto& s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        // 覆盖旧会话前先清零，避免上一人模板残留。
        secureClear(s.enrollEmbedding);
        s.enrollActive = true;
        s.enrollPersonId = id;
        s.enrollEmbedding = std::move(vec);
        // 仅记录状态，绝不记录 personId 或 embedding。
        vflog::logInfo(TAG, __func__, "enrollment session begun");

        return toJString(env, okJson("\"state\":\"ENROLLING\",\"staged\":true"));
    } catch (const std::exception& e) {
        return toJString(env, errJson("FACE_ENROLL_EXCEPTION", e.what()));
    } catch (...) {
        return toJString(env, errJson("FACE_ENROLL_UNKNOWN", "unknown error"));
    }
}

// ========== cancelEnrollment ==========
jstring bridge_cancelEnrollment(JNIEnv* env, jclass /* clazz */) {
    try {
        bool cleared = false;
        {
            auto& s = state();
            std::lock_guard<std::mutex> lock(s.mutex);
            cleared = s.enrollActive;
            s.enrollActive = false;
            s.enrollPersonId.clear();
            secureClear(s.enrollEmbedding);
        }
        vflog::logInfo(TAG, __func__, "enrollment session cancelled");
        return toJString(env, okJson(
            std::string("\"state\":\"IDLE\",\"cleared\":") + boolJson(cleared)));
    } catch (const std::exception& e) {
        return toJString(env, errJson("FACE_ENROLL_CANCEL_EXCEPTION", e.what()));
    } catch (...) {
        return toJString(env, errJson("FACE_ENROLL_CANCEL_UNKNOWN", "unknown error"));
    }
}

// ========== getEnrollmentStatus ==========
jstring bridge_getEnrollmentStatus(JNIEnv* env, jclass /* clazz */) {
    try {
        auto& s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        // 只回状态与 personId，不回模板内容。
        return toJString(env, okJson(
            std::string("\"state\":\"") + (s.enrollActive ? "ENROLLING" : "IDLE") +
            "\",\"staged\":" + boolJson(s.enrollActive) +
            ",\"personId\":\"" + jsonEscape(s.enrollPersonId) + "\""));
    } catch (const std::exception& e) {
        return toJString(env, errJson("FACE_ENROLL_STATUS_EXCEPTION", e.what()));
    } catch (...) {
        return toJString(env, errJson("FACE_ENROLL_STATUS_UNKNOWN", "unknown error"));
    }
}

// ========== takeEnrollmentTemplate ==========
jbyteArray bridge_takeEnrollmentTemplate(JNIEnv* env, jclass /* clazz */) {
    try {
        std::vector<std::uint8_t> bytes;
        // 红线：序列化模板字节副本必须覆盖 NewByteArray 失败、异常、提前 return 等所有路径。
        auto bytesGuard = makeScopeClearGuard([&bytes] { secureClear(bytes); });
        {
            auto& s = state();
            std::lock_guard<std::mutex> lock(s.mutex);
            if (!s.enrollActive || s.enrollEmbedding.size() != kEmbeddingDim) {
                return nullptr;
            }

            // 红线：serializeFaceTemplate 抛异常（FaceTemplate.cpp 内的 reserve/push_back 分配失败）
            // 时，异常展开会**跳过**下方对 enrollActive / enrollPersonId / enrollEmbedding 的复位，
            // 后果有二：① 明文模板继续驻留在 s.enrollEmbedding（安全红线）；② Java 侧收到 nullptr
            // 视为失败，而 native 侧 getRuntimeStatus / getEnrollmentStatus 仍报 ENROLLING（会话其实
            // 还活着）——两语言对同一次取走得出相反结论。故把「复位 + 清零」注册为作用域守卫：
            // 正常与异常路径都执行（幂等）。位置在该早退（两条件合一）之后——「未激活」时不擦，
            // 语义不含混。声明在 lock_guard 之后 ⇒ 守卫析构（擦除）时仍持锁。
            auto sessionResetGuard = makeScopeClearGuard([&s] {
                s.enrollActive = false;
                s.enrollPersonId.clear();
                secureClear(s.enrollEmbedding);
            });

            FaceTemplate t;
            // t.embedding 是 s.enrollEmbedding 的拷贝，离开作用域（含异常展开）必须清零。
            auto templateGuard = makeScopeClearGuard([&t] { secureClear(t.embedding); });
            t.header.dim = static_cast<std::uint16_t>(kEmbeddingDim);
            t.header.payloadBytes = static_cast<std::uint32_t>(kEmbeddingBytes);
            t.embedding = s.enrollEmbedding;
            bytes = serializeFaceTemplate(t);

            // 一次性语义：取走即清空会话与内存中的模板。
            // （与上方 sessionResetGuard 同语义，此处显式写出更直观；重复执行幂等、无害。）
            s.enrollActive = false;
            s.enrollPersonId.clear();
            secureClear(s.enrollEmbedding);
        }

        if (bytes.empty()) return nullptr;
        jbyteArray out = env->NewByteArray(static_cast<jsize>(bytes.size()));
        if (!out) {
            if (env->ExceptionCheck()) env->ExceptionClear();
            vflog::logWarn(TAG, __func__, "NewByteArray failed; enrollment template dropped");
            return nullptr;
        }
        env->SetByteArrayRegion(out, 0, static_cast<jsize>(bytes.size()),
                                reinterpret_cast<const jbyte*>(bytes.data()));
        // bytesGuard 于函数作用域退出时清零 bytes，覆盖上述提前 return 与异常路径。
        // 仅记录“模板已取走”，不记录字节数之外的内容。
        vflog::logInfo(TAG, __func__, "enrollment template consumed");
        return out;
    } catch (const std::exception& e) {
        vflog::logWarn(TAG, __func__, std::string("enrollment template serialize failed: ") + e.what());
        return nullptr;
    } catch (...) {
        vflog::logWarn(TAG, __func__, "enrollment template serialize failed: unknown error");
        return nullptr;
    }
}

// ========== #1 注册采集逐帧回调 ==========

/**
 * Engine 注册采集回调（由 run()/processFrameOnce 线程调用）。
 *
 * 数据流：Engine 逐脸产出 EnrollmentCaptureSample → 本函数把 512 维向量 memcpy 进 Java
 * 传入的 direct ByteBuffer（**绝不**经字符串/日志），再把几何/质量指标打包为 float[]，
 * 调用 NativeFaceBridge.onEnrollmentFrame(ByteBuffer, float[])。
 *
 * 线程：本函数运行在 native 引擎线程，非 JVM 线程。env 经 acquireThreadEnv 每线程只
 * Attach 一次并复用（不再逐脸 Attach/Detach），线程退出时由 ThreadEnvCache 统一 Detach。
 */
void onEnrollmentCaptureSample(const vf_core::EnrollmentCaptureSample& s) {
    // captureSlot 初始化后不再替换，引用稳定；不持 state().mutex 以免与激活路径争用。
    EnrollmentCaptureSlot& slot = *state().captureSlot;

    jobject bufGlobal = nullptr;
    jclass clsGlobal = nullptr;
    jmethodID mid = nullptr;
    void* addr = nullptr;
    JavaVM* vm = nullptr;
    {
        std::lock_guard<std::mutex> lock(slot.mutex);
        if (!slot.active) return;
        bufGlobal = slot.embeddingBuffer;
        clsGlobal = slot.bridgeClass;
        mid = slot.onFrameMethod;
        addr = slot.embeddingAddr;
        vm = slot.vm;
    }
    if (!bufGlobal || !clsGlobal || !mid || !addr || !vm) return;
    if (s.embedding.size() != kEmbeddingDim) return;

    // #2/#4 先取本线程 env（每线程仅 Attach 一次并复用）。GetEnv 非 EDETACHED 失败时
    // 返回 nullptr，必须兜底早退：否则后续 NewFloatArray 会在未初始化的 env 上解引用崩溃。
    JNIEnv* env = acquireThreadEnv(vm);
    if (env == nullptr) return;

    // 向量只写入 direct ByteBuffer，不进入任何字符串/日志（安全红线）。必须在
    // NewFloatArray 成功之后再写，避免分配失败时在复用缓冲区里残留本帧明文模板。

    // 无关键点时以 NaN 占位，Java 侧据此构造 landmarks=null（姿态判不定 → 拒收该帧）。
    const jfloat nan = std::numeric_limits<jfloat>::quiet_NaN();
    jfloat metrics[kEnrollMetricsLen];
    metrics[0] = static_cast<jfloat>(s.frameWidth);
    metrics[1] = static_cast<jfloat>(s.frameHeight);
    metrics[2] = static_cast<jfloat>(s.detScore);
    metrics[3] = static_cast<jfloat>(s.faceCount);
    metrics[4] = static_cast<jfloat>(s.grayMean);
    metrics[5] = static_cast<jfloat>(s.grayStd);
    metrics[6] = static_cast<jfloat>(s.laplacianVariance);
    // [7] 保留位（原 areaRatio 死负载，已删）：native 侧不再计算「人脸框面积 / 帧面积」，
    //     Java 侧本就自行计算（EnrollmentSession.ImageMetrics.areaRatio，有独立用例覆盖），
    //     native 那份**无任何读者**。
    //     ⚠️ 为何仍**显式写 0**（必要性归因要说准）：不是「怕读者拿到垃圾值」——唯一的读者
    //     MainActivity.onEnrollmentFrameFromNative **不读 [7]**，写不写都不影响它。真正的原因是
    //     `metrics` 是**未初始化的栈数组**，而下面 SetFloatArrayRegion 会**整体拷贝 22 槽**
    //     ⇒ 任何未写槽位都会构成「读取未初始化内存」（C++ 未定义行为，MSan 一类工具会直接报）。
    //     ⚠️ 另一个不变量：长度 22 与 [8..21] 下标**必须保持不变** —— 把数组压实成 21 会让
    //     [8..21] 前移，Java 侧 bbox / landmarks 全部错位。
    metrics[7] = 0.0f;
    metrics[8] = static_cast<jfloat>(s.bbox.x);
    metrics[9] = static_cast<jfloat>(s.bbox.y);
    metrics[10] = static_cast<jfloat>(s.bbox.x + s.bbox.width);
    metrics[11] = static_cast<jfloat>(s.bbox.y + s.bbox.height);
    for (int i = 0; i < 10; ++i) {
        metrics[12 + i] = s.hasLandmarks ? static_cast<jfloat>(s.landmarks[i]) : nan;
    }

    jfloatArray arr = env->NewFloatArray(kEnrollMetricsLen);
    if (arr == nullptr) {
        // OOM 时 NewFloatArray 会留下 OutOfMemoryError；本回调运行在 AttachCurrentThread 的
        // native 引擎线程，必须清除后才能继续下一帧的 JNI 调用（JNI 规范禁止带挂起异常调用）。
        if (env->ExceptionCheck()) env->ExceptionClear();
        static std::atomic<unsigned> allocFailures{0};
        if (allocFailures.fetch_add(1) % 100 == 0) {
            vflog::logWarn(TAG, __func__, "metrics array allocation failed; sample dropped");
        }
        return;
    }
    // 分配已成功，才把明文 embedding 写入复用 direct ByteBuffer。
    std::memcpy(addr, s.embedding.data(), kEmbeddingBytes);
    {
        env->SetFloatArrayRegion(arr, 0, kEnrollMetricsLen, metrics);
        // 标记本线程正身处回调内：Java 监听器若同步调用 start/stop 会被 JNI 边界拒绝，
        // 避免与等待在途回调的关闭路径争用生命周期锁死锁。
        t_inEnrollmentFrameCallback = true;
        // 真实向量不入参该方法（仅缓冲区引用），签名不含任何模板字符串。
        env->CallStaticVoidMethod(clsGlobal, mid, bufGlobal, arr);
        t_inEnrollmentFrameCallback = false;
        if (env->ExceptionCheck()) {
            // 回调异常不得穿透 native 边界：清除并放弃本帧样本，不记录向量内容。
            env->ExceptionClear();
        }
        env->DeleteLocalRef(arr);
    }
}

// ========== startEnrollmentCapture ==========
/**
 * 开启注册采集：注册 Engine 回调并启用逐帧采集模式。
 *
 * 重入约束：不得在 onEnrollmentFrame 回调内同步调用本方法，否则返回
 * {@code FACE_ENROLL_CAPTURE_REENTRANT}（见 stopEnrollmentCapture 说明）。
 *
 * @param embeddingBuffer Java 侧复用的 direct ByteBuffer（精确 512*4 字节，LE float32），
 *                        native 逐帧写入后经 onEnrollmentFrame 回传；不分配新缓冲区。
 * @return 成功 {"ok":true,"capturing":true,...}；失败返回错误 JSON（含 error.code）
 */
jstring bridge_startEnrollmentCapture(JNIEnv* env, jclass /* clazz */, jobject embeddingBuffer) {
    try {
        if (t_inEnrollmentFrameCallback) {
            return toJString(env, errJson("FACE_ENROLL_CAPTURE_REENTRANT",
                "禁止在注册采集回调内同步调用 startEnrollmentCapture"));
        }
        if (embeddingBuffer == nullptr) {
            return toJString(env, errJson("FACE_ENROLL_CAPTURE_NULL", "embedding 缓冲区为空"));
        }
        void* addr = env->GetDirectBufferAddress(embeddingBuffer);
        const jlong capacity = env->GetDirectBufferCapacity(embeddingBuffer);
        if (addr == nullptr || capacity < 0) {
            return toJString(env, errJson("FACE_ENROLL_CAPTURE_NOT_DIRECT",
                                          "embedding 必须为 direct ByteBuffer"));
        }
        if (capacity != static_cast<jlong>(kEmbeddingBytes)) {
            return toJString(env, errJson("FACE_ENROLL_CAPTURE_BAD_LENGTH",
                "embedding 长度必须精确为 " + std::to_string(kEmbeddingBytes) + " 字节"));
        }
        if (!g_engine) {
            return toJString(env, errJson("FACE_ENROLL_CAPTURE_NO_ENGINE", "引擎尚未创建"));
        }

        // #3 串行化 start/stop 的整段状态变更：防止并发 stop 穿插在「置 slot.active=true」
        // 与「setEnrollmentCapture(true)」之间，造成 enabled=true 而 active=false/cb_=nullptr
        // 的谎报（isEnrollmentCapture 失真）。本锁内不得等待 Engine 在途回调。
        auto& s = state();
        EnrollmentCaptureSlot& slot = *s.captureSlot;
        std::lock_guard<std::mutex> lifeLock(slot.lifecycleMutex);

        // 先静默旧采集（若存在）：setEnrollmentCapture(false) 返回即无跨线程在途回调，
        // 之后才能安全释放旧缓冲区/类的全局引用。重复 start 幂等。
        g_engine->setEnrollmentCapture(false);

        jobject oldBuf = nullptr;
        jclass oldCls = nullptr;
        {
            std::lock_guard<std::mutex> lock(slot.mutex);
            slot.active = false;
            oldBuf = slot.embeddingBuffer;
            oldCls = slot.bridgeClass;
            slot.embeddingBuffer = nullptr;
            slot.bridgeClass = nullptr;
            slot.embeddingAddr = nullptr;
            slot.onFrameMethod = nullptr;
        }
        if (oldBuf) env->DeleteGlobalRef(oldBuf);
        if (oldCls) env->DeleteGlobalRef(oldCls);

        jclass localCls = env->FindClass("com/example/rk3288_opencv/NativeFaceBridge");
        if (!localCls) {
            env->ExceptionClear();
            return toJString(env, errJson("FACE_ENROLL_CAPTURE_NO_CLASS", "找不到 NativeFaceBridge"));
        }
        jmethodID mid = env->GetStaticMethodID(
            localCls, "onEnrollmentFrame", "(Ljava/nio/ByteBuffer;[F)V");
        if (!mid) {
            env->ExceptionClear();
            env->DeleteLocalRef(localCls);
            return toJString(env, errJson("FACE_ENROLL_CAPTURE_NO_CALLBACK",
                                          "缺少 onEnrollmentFrame 回调声明"));
        }
        jobject bufGlobal = env->NewGlobalRef(embeddingBuffer);
        jclass clsGlobal = static_cast<jclass>(env->NewGlobalRef(localCls));
        env->DeleteLocalRef(localCls);
        if (!bufGlobal || !clsGlobal) {
            if (bufGlobal) env->DeleteGlobalRef(bufGlobal);
            if (clsGlobal) env->DeleteGlobalRef(clsGlobal);
            env->ExceptionClear();
            return toJString(env, errJson("FACE_ENROLL_CAPTURE_REF_FAILED", "全局引用创建失败"));
        }

        // 先注册回调，再置 active，最后开启 Engine 采集——保证首个样本回调时槽已就绪。
        g_engine->setEnrollmentCaptureCallback(onEnrollmentCaptureSample);
        {
            std::lock_guard<std::mutex> lock(slot.mutex);
            slot.embeddingBuffer = bufGlobal;
            slot.bridgeClass = clsGlobal;
            slot.embeddingAddr = addr;
            slot.onFrameMethod = mid;
            slot.vm = g_vm;
            slot.active = true;
        }
        g_engine->setEnrollmentCapture(true);
        vflog::logInfo(TAG, __func__, "enrollment capture started");
        return toJString(env, okJson("\"capturing\":true"));
    } catch (const std::exception& e) {
        return toJString(env, errJson("FACE_ENROLL_CAPTURE_EXCEPTION", e.what()));
    } catch (...) {
        return toJString(env, errJson("FACE_ENROLL_CAPTURE_UNKNOWN", "unknown error"));
    }
}

// ========== stopEnrollmentCapture ==========
/**
 * 停止注册采集：先经 Engine 静默在途回调（跨线程 setEnrollmentCapture(false) 返回即无
 * 在途回调），再释放 direct ByteBuffer / 类的全局引用。
 *
 * 重入约束：不得在 onEnrollmentFrame 回调内同步调用本方法——此时返回
 * {@code FACE_ENROLL_CAPTURE_REENTRANT}。原因：关闭需等待在途回调归零，而回调正身处
 * 该线程，自等必死锁；若另一线程已在关闭中持生命周期锁，重入还会与在途回调互等。
 * 若确需在回调中停止采集，请切换到其他线程（如 post 到 UI 线程）后再调用。
 */
jstring bridge_stopEnrollmentCapture(JNIEnv* env, jclass /* clazz */) {
    try {
        if (t_inEnrollmentFrameCallback) {
            return toJString(env, errJson("FACE_ENROLL_CAPTURE_REENTRANT",
                "禁止在注册采集回调内同步调用 stopEnrollmentCapture"));
        }
        auto& s = state();
        EnrollmentCaptureSlot& slot = *s.captureSlot;
        // #3 与 start 共用生命周期锁，消除两者状态变更穿插。
        std::lock_guard<std::mutex> lifeLock(slot.lifecycleMutex);

        // 静默：Engine 关闭会等待在途回调返回，故返回后回调不再触达下方将被释放的引用。
        if (g_engine) {
            g_engine->setEnrollmentCapture(false);
            g_engine->setEnrollmentCaptureCallback(nullptr);
        }
        jobject buf = nullptr;
        jclass cls = nullptr;
        {
            std::lock_guard<std::mutex> lock(slot.mutex);
            slot.active = false;
            buf = slot.embeddingBuffer;
            cls = slot.bridgeClass;
            slot.embeddingBuffer = nullptr;
            slot.bridgeClass = nullptr;
            slot.embeddingAddr = nullptr;
            slot.onFrameMethod = nullptr;
        }
        if (buf) env->DeleteGlobalRef(buf);
        if (cls) env->DeleteGlobalRef(cls);
        vflog::logInfo(TAG, __func__, "enrollment capture stopped");
        return toJString(env, okJson("\"capturing\":false"));
    } catch (const std::exception& e) {
        return toJString(env, errJson("FACE_ENROLL_CAPTURE_STOP_EXCEPTION", e.what()));
    } catch (...) {
        return toJString(env, errJson("FACE_ENROLL_CAPTURE_STOP_UNKNOWN", "unknown error"));
    }
}

}  // namespace vf_facebridge
