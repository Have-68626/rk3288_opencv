#pragma once

#include "NamespaceCompat.h"

#include <jni.h>
#include <memory>
#include <mutex>
#include <atomic>
#include <thread>
#include <string>

#include "PreviewWindowHolder.h"

struct ANativeWindow;
class JniMethodRegistry;

namespace vf_core {
class Engine;
struct FaceInferRequest;
} // namespace vf_core

// ========== 共享全局变量（定义在 native-lib.cpp） ==========
extern std::unique_ptr<vf_core::Engine> g_engine;
extern std::thread g_engineThread;
extern std::mutex g_engineThreadMutex;
extern JavaVM* g_vm;
extern jobject g_activity;
extern std::mutex g_activityMutex;
// 契约 #3：预览窗口与代次的唯一持有者（定义在 native-lib.cpp）。
// 所有 Set/Get/Clear 路径都必须经该持有者，不得再直接读写裸全局。
extern rk_jni::PreviewWindowHolder g_previewHolder;
extern std::atomic<bool> g_cancelInit;

// ========== 共享辅助函数（定义在 native-lib.cpp） ==========
void stopAndJoinEngineThreadIfRunning();
void sendRecognitionResult(const std::string& result);

// ========== 领域注册函数声明（定义在各 jni/*.cpp） ==========
void registerCameraMethods(JniMethodRegistry& registry);
void registerEngineMethods(JniMethodRegistry& registry);
void registerPreviewMethods(JniMethodRegistry& registry);
void registerConfigMethods(JniMethodRegistry& registry);
// 人脸运行时 / 注册域（NativeFaceBridge 静态方法组，任务13）
void registerFaceBridgeMethods(JniMethodRegistry& registry);

/**
 * 补激活待处理的实时管线（定义在 jni/bridge_runtime.cpp）。
 *
 * 时序原因：NativeFaceBridge.activateRuntime 可能早于 Engine 创建（nativeInit）被调用，
 * 此时只能把 (manifest, baseDir, abi, galleryDir) 暂存在 FaceBridgeState；Engine 创建后
 * 由 jni/engine.cpp 调用本函数消费 pending 参数并完成 setRealtimePipeline + reload。
 * 未挂起或无 Engine 时为空操作。
 */
void applyPendingFaceRuntimeActivation();

// 单图只绑定已生效模型与已解密图库，不能把 Android 密文目录交给明文读取器。
bool bindActiveFaceInferRequest(vf_core::FaceInferRequest& request, std::string& reason);

// ========== 全局注册入口（定义在 jni/registry.cpp） ==========
jint registerAllNativeMethods(JNIEnv* env);
