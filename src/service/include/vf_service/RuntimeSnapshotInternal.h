#pragma once
#include "ServiceNamespaceCompat.h"  // M2-2b: rk_win 兼容别名（M2-3b 移除）


// 运行时快照的内部共享定义（Task 4c 拆分的 ODR 修正）。
// 仅供 src/service 内部实现 TU 使用：FramePipeline.cpp 与 RuntimeReloadCoordinator.cpp
// 必须 include 本文件，不得再各自重复定义。

#include <memory>

namespace vf_service {

class IRecognizer;
class DnnSsdFaceDetector;
class FrameProcessor;

// 不可变运行时快照：recognizer/dnn 由快照持有所有权；processor 只借用同一快照中的 recognizer
// （其构造函数接收裸指针），因此三者必须由同一工厂一次性构造并在同一快照内发布。
// processLoop 在每次 run() 内持有；相机切换路径在 resetDetectorForStream 调用期间持有；
// reloadRuntime 原子替换快照，已持快照者不受影响（并发 reload/enroll 无 UAF）。
struct RuntimeSnapshot {
    std::shared_ptr<IRecognizer> recognizer;
    std::shared_ptr<DnnSsdFaceDetector> dnn;
    std::shared_ptr<FrameProcessor> processor;
};

}  // namespace vf_service
