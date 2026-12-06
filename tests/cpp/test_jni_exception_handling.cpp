#include <gtest/gtest.h>

#include <jni.h>

#include <cstring>
#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../../src/cpp/jni/bridge_enrollment.cpp"
#include "../../src/cpp/jni/bridge_gallery.cpp"

// bridge_enrollment.cpp 引用的共享全局量（生产定义在 native-lib.cpp；本测试不链接 native-lib）。
std::unique_ptr<vf_core::Engine> g_engine;
std::thread g_engineThread;
std::mutex g_engineThreadMutex;
JavaVM* g_vm = nullptr;
jobject g_activity = nullptr;
std::mutex g_activityMutex;

namespace {

bool g_exceptionPending = false;
bool g_exceptionCleared = false;
int g_newFloatArrayCalls = 0;
int g_newByteArrayCalls = 0;
std::string g_lastJson;

jfloatArray JNICALL fakeNewFloatArray(JNIEnv*, jsize) {
    ++g_newFloatArrayCalls;
    g_exceptionPending = true; // 模拟 OOM：返回 null 且留下挂起异常
    return nullptr;
}

jbyteArray JNICALL fakeNewByteArray(JNIEnv*, jsize) {
    ++g_newByteArrayCalls;
    g_exceptionPending = true;
    return nullptr;
}

jboolean JNICALL fakeExceptionCheck(JNIEnv*) {
    return g_exceptionPending ? JNI_TRUE : JNI_FALSE;
}

void JNICALL fakeExceptionClear(JNIEnv*) {
    g_exceptionPending = false;
    g_exceptionCleared = true;
}

jstring JNICALL fakeNewStringUTF(JNIEnv*, const char* s) {
    g_lastJson = s ? s : "";
    return reinterpret_cast<jstring>(1);
}

jsize JNICALL fakeGetArrayLength(JNIEnv*, jarray) { return 1; }

jobject JNICALL fakeGetObjectArrayElement(JNIEnv*, jobjectArray, jsize) {
    return reinterpret_cast<jobject>(2);
}

void JNICALL fakeDeleteLocalRef(JNIEnv*, jobject) {}

// templateSpaceId 返回空串（兼容遗留空间），personIds 元素 OOM。
const char* JNICALL fakeGetStringUTFCharsSpaceOkPersonOom(JNIEnv*, jstring s, jboolean*) {
    if (s == reinterpret_cast<jstring>(1)) return "";
    g_exceptionPending = true;
    return nullptr;
}

const char* JNICALL fakeGetStringUTFChars(JNIEnv*, jstring, jboolean*) {
    g_exceptionPending = true; // 模拟 GetStringUTFChars 的 OOM 失败
    return nullptr;
}

void JNICALL fakeReleaseStringUTFChars(JNIEnv*, jstring, const char*) {}

jint JNICALL fakeGetEnv(JavaVM*, void** penv, jint) {
    static JNINativeInterface_ functions{};
    functions.NewFloatArray = fakeNewFloatArray;
    functions.GetStringUTFChars = fakeGetStringUTFChars;
    functions.ReleaseStringUTFChars = fakeReleaseStringUTFChars;
    functions.ExceptionCheck = fakeExceptionCheck;
    functions.ExceptionClear = fakeExceptionClear;
    static JNIEnv env{&functions};
    *penv = &env;
    return JNI_OK;
}

TEST(JniExceptionHandling, ReadStringClearsPendingOomAndReturnsEmpty) {
    g_exceptionPending = false;
    g_exceptionCleared = false;
    JNINativeInterface_ functions{};
    functions.GetStringUTFChars = fakeGetStringUTFChars;
    functions.ReleaseStringUTFChars = fakeReleaseStringUTFChars;
    functions.ExceptionCheck = fakeExceptionCheck;
    functions.ExceptionClear = fakeExceptionClear;
    JNIEnv env{&functions};
    const std::string out = rk_facebridge::readString(&env, reinterpret_cast<jstring>(1));
    EXPECT_TRUE(out.empty());
    EXPECT_TRUE(g_exceptionCleared);
    EXPECT_FALSE(g_exceptionPending);
}

TEST(JniExceptionHandling, EnrollmentCaptureOomClearsPendingException) {
    g_exceptionPending = false;
    g_exceptionCleared = false;
    g_newFloatArrayCalls = 0;

    JNIInvokeInterface_ invoke{};
    invoke.GetEnv = fakeGetEnv;
    JavaVM vm{&invoke};

    std::vector<float> embedding(512, 0.25f);
    std::vector<float> buffer(512, 0.0f);
    auto& slot = *rk_facebridge::state().captureSlot;
    slot.active = true;
    slot.embeddingBuffer = reinterpret_cast<jobject>(1);
    slot.bridgeClass = reinterpret_cast<jclass>(1);
    slot.onFrameMethod = reinterpret_cast<jmethodID>(1);
    slot.embeddingAddr = buffer.data();
    slot.vm = &vm;

    vf_core::EnrollmentCaptureSample sample{};
    sample.embedding = embedding;
    sample.frameWidth = 640;
    sample.frameHeight = 480;
    rk_facebridge::onEnrollmentCaptureSample(sample);

    EXPECT_EQ(g_newFloatArrayCalls, 1);
    EXPECT_TRUE(g_exceptionCleared);
    EXPECT_FALSE(g_exceptionPending);
    // NewFloatArray 失败时不得提前把明文 embedding 写入复用 direct buffer。
    EXPECT_EQ(std::count(buffer.begin(), buffer.end(), 0.0f),
              static_cast<std::ptrdiff_t>(buffer.size()));
    slot.active = false;
}

TEST(JniExceptionHandling, TakeEnrollmentTemplateByteArrayOomClearsPendingException) {
    g_exceptionPending = false;
    g_exceptionCleared = false;
    g_newByteArrayCalls = 0;

    JNINativeInterface_ functions{};
    functions.NewByteArray = fakeNewByteArray;
    functions.ExceptionCheck = fakeExceptionCheck;
    functions.ExceptionClear = fakeExceptionClear;
    JNIEnv env{&functions};

    auto& s = rk_facebridge::state();
    s.enrollActive = true;
    s.enrollPersonId = "person";
    s.enrollEmbedding.assign(512, 0.25f);

    EXPECT_EQ(rk_facebridge::bridge_takeEnrollmentTemplate(&env, nullptr), nullptr);
    EXPECT_EQ(g_newByteArrayCalls, 1);
    EXPECT_TRUE(g_exceptionCleared);
    EXPECT_FALSE(g_exceptionPending);
    EXPECT_FALSE(s.enrollActive);
    EXPECT_TRUE(s.enrollEmbedding.empty());
}

TEST(JniExceptionHandling, ReadStringCheckedDistinguishesNullAndOom) {
    JNINativeInterface_ functions{};
    functions.GetStringUTFChars = fakeGetStringUTFChars;
    functions.ReleaseStringUTFChars = fakeReleaseStringUTFChars;
    functions.ExceptionCheck = fakeExceptionCheck;
    functions.ExceptionClear = fakeExceptionClear;
    JNIEnv env{&functions};

    std::string out = "sentinel";
    EXPECT_EQ(rk_facebridge::readStringChecked(&env, nullptr, out),
              rk_facebridge::ReadStringStatus::Null);

    g_exceptionPending = false;
    g_exceptionCleared = false;
    EXPECT_EQ(rk_facebridge::readStringChecked(&env, reinterpret_cast<jstring>(1), out),
              rk_facebridge::ReadStringStatus::Oom);
    EXPECT_TRUE(g_exceptionCleared);
    EXPECT_FALSE(g_exceptionPending);
    EXPECT_TRUE(out.empty());
}

TEST(JniExceptionHandling, ReplaceGalleryPersonIdOomReturnsOomError) {
    g_exceptionPending = false;
    g_exceptionCleared = false;
    g_lastJson.clear();

    JNINativeInterface_ functions{};
    functions.GetStringUTFChars = fakeGetStringUTFCharsSpaceOkPersonOom;
    functions.ReleaseStringUTFChars = fakeReleaseStringUTFChars;
    functions.ExceptionCheck = fakeExceptionCheck;
    functions.ExceptionClear = fakeExceptionClear;
    functions.GetArrayLength = fakeGetArrayLength;
    functions.GetObjectArrayElement = fakeGetObjectArrayElement;
    functions.DeleteLocalRef = fakeDeleteLocalRef;
    functions.NewStringUTF = fakeNewStringUTF;
    JNIEnv env{&functions};

    jstring result = rk_facebridge::bridge_replaceGallery(
        &env, nullptr, reinterpret_cast<jstring>(1),
        reinterpret_cast<jobjectArray>(2), reinterpret_cast<jobjectArray>(3));
    EXPECT_NE(result, nullptr);
    EXPECT_NE(g_lastJson.find("FACE_GALLERY_OOM"), std::string::npos) << g_lastJson;
    EXPECT_TRUE(g_exceptionCleared);
    EXPECT_FALSE(g_exceptionPending);
}

}  // namespace
