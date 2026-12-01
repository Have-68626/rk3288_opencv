/**
 * @file jni/native_face_bridge.cpp
 * @brief 人脸桥接域 **薄入口层**（Task 2.2 拆分后）
 *
 * 职责仅剩两项：
 *   1. 声明本域 JNI 实现的入口（实现分布于 bridge_runtime.cpp / bridge_gallery.cpp /
 *      bridge_enrollment.cpp，共享状态与校验工具见 native_face_bridge_internal.h）；
 *   2. 向 JniMethodRegistry 注册 NativeFaceBridge 的静态方法组。
 *
 * 边界校验（direct ByteBuffer / 数量一致性 / 容量上限 / manifest-Abi 严格校验）仍在各实现
 * 文件的 JNI 边界完成；任何非法入参或内部异常都返回 JSON 失败（takeEnrollmentTemplate 返回
 * null），不崩溃。安全红线：模板与原始 embedding 向量**严禁写入日志**。
 */
#include <jni.h>

#include "JniMethodRegistry.h"
#include "jni_shared.h"

// 本域入口声明（定义分别在三个实现文件中；签名与注册表逐条对应）。
// 注：`loadProfile`/`getRuntimeStatus` 的声明刻意写成「函数名 (」——契约测试以
// 「jstring bridge_loadProfile(」「jstring bridge_getRuntimeStatus(」为唯一实现体锚点，
// 空格可避免声明被当作第二个锚点命中（判别力不因拆分而失效）。
namespace rk_facebridge {

jstring bridge_loadProfile (JNIEnv* env, jclass clazz, jstring manifestJson, jstring currentAbi);

jstring bridge_activateRuntime(JNIEnv* env, jclass clazz, jstring manifestJson,
                               jstring baseDir, jstring currentAbi, jstring galleryDir);

jstring bridge_replaceGallery(JNIEnv* env, jclass clazz, jstring templateSpaceId,
                              jobjectArray personIds, jobjectArray embeddings);

jstring bridge_beginEnrollment(JNIEnv* env, jclass clazz, jstring personId, jobject embedding);

jstring bridge_cancelEnrollment(JNIEnv* env, jclass clazz);

jstring bridge_getEnrollmentStatus(JNIEnv* env, jclass clazz);

jbyteArray bridge_takeEnrollmentTemplate(JNIEnv* env, jclass clazz);

jstring bridge_startEnrollmentCapture(JNIEnv* env, jclass clazz, jobject embeddingBuffer);

jstring bridge_stopEnrollmentCapture(JNIEnv* env, jclass clazz);

jstring bridge_getRuntimeStatus (JNIEnv* env, jclass clazz);

}  // namespace rk_facebridge

void registerFaceBridgeMethods(JniMethodRegistry& registry) {
    using namespace rk_facebridge;
    registry.add({
        {"loadProfile",
         "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
         reinterpret_cast<void*>(bridge_loadProfile)},
        {"activateRuntime",
         "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
         reinterpret_cast<void*>(bridge_activateRuntime)},
        {"replaceGallery",
         "(Ljava/lang/String;[Ljava/lang/String;[Ljava/nio/ByteBuffer;)Ljava/lang/String;",
         reinterpret_cast<void*>(bridge_replaceGallery)},
        {"beginEnrollment",
         "(Ljava/lang/String;Ljava/nio/ByteBuffer;)Ljava/lang/String;",
         reinterpret_cast<void*>(bridge_beginEnrollment)},
        {"cancelEnrollment",
         "()Ljava/lang/String;",
         reinterpret_cast<void*>(bridge_cancelEnrollment)},
        {"getEnrollmentStatus",
         "()Ljava/lang/String;",
         reinterpret_cast<void*>(bridge_getEnrollmentStatus)},
        {"takeEnrollmentTemplate",
         "()[B",
         reinterpret_cast<void*>(bridge_takeEnrollmentTemplate)},
        {"startEnrollmentCapture",
         "(Ljava/nio/ByteBuffer;)Ljava/lang/String;",
         reinterpret_cast<void*>(bridge_startEnrollmentCapture)},
        {"stopEnrollmentCapture",
         "()Ljava/lang/String;",
         reinterpret_cast<void*>(bridge_stopEnrollmentCapture)},
        {"getRuntimeStatus",
         "()Ljava/lang/String;",
         reinterpret_cast<void*>(bridge_getRuntimeStatus)},
    });
}
