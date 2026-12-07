<!-- DOCSYNC_DOC
type=architecture
status=living
as_of=2026-12-07
-->

# C++ 引擎架构文档

> 本文档描述 RK3288 AI Engine 核心 C++ 层的架构设计，涵盖状态机、数据流、模块依赖、工厂模式及命名空间层级。

---

## 1. Engine 状态机

`Engine` 类（`src/cpp/include/Engine.h`）使用两个独立的 `std::atomic<bool>` 标志位隐式表达状态，并非显式枚举状态机：

| 状态 | 条件 | 触发点 |
|------|------|--------|
| **IDLE** | `initialized_ == false`, `isRunning_ == false` | 构造完成/stop()之后 |
| **INITIALIZING** | `initialize()` 执行中 | `initCommon()` 将 `initialized_` 设为 `true` |
| **RUNNING** | `initialized_ == true`, `isRunning_ == true` | `run()` 入口将 `isRunning_` 设为 `true` |
| **STOPPED** | `isRunning_ == false` | `stop()` 将 `initialized_` 与 `isRunning_` 均设为 `false` |

状态跃迁：

```mermaid
stateDiagram-v2
    [*] --> IDLE: 构造 Engine
    IDLE --> INITIALIZING: initialize()
    INITIALIZING --> RUNNING: run()
    INITIALIZING --> IDLE: initCancelRequested_ == true
    RUNNING --> STOPPED: stop()
    STOPPED --> IDLE: 资源释放完毕
    IDLE --> INITIALIZING: re-initialize()
```

运行时还包含两个子枚举：

- **`MonitoringMode`**（`Types.h`）：`CONTINUOUS` / `MOTION_TRIGGERED`
- **`InferenceThrottleMode`**（`InferenceThrottle.h`）：`Off` / `Manual` / `Auto`

Engine 主循环（`Engine::run()`，位于 `src/cpp/src/Engine.cpp`）：

```mermaid
flowchart TD
    A[取帧] --> B{MOTION_TRIGGERED?}
    B -->|是| C{检测到运动?}
    C -->|否| D[发布 WAITING 帧]
    C -->|是| E[预处理: resize + flip]
    B -->|否| E
    D --> A
    E --> F[BioAuth::verifyMulti]
    F --> G[TrackCoordinator::update]
    G --> H[ResultPublisher::publish]
    H --> I[PerfReporter::submit]
    I --> A
```

---

## 2. FaceInferencePipeline 数据流

实时路径由 `Engine::run()` 编排；单图路径使用头文件声明的自由函数 `runFaceInferOnce(const FaceInferRequest&)`，不存在 `FaceInferencePipeline::process()` 成员入口。profile/模板空间与输入绑定是单图决策前提，相关接口以 `FaceInferencePipeline.h` 为准。

`FaceInferencePipeline` 提供两条路径：

### 2.1 端到端单次推理管线（`runFaceInferOnce`）

定义在 `FaceInferencePipeline.h` / `FaceInferencePipeline.cpp`。由 `FaceInferStages` 的 8 个静态方法编排：

```mermaid
flowchart LR
    A["FaceInferRequest"] --> B[loadImage]
    B --> C[detectFaces]
    C --> D[selectMainFace]
    D --> E[alignFace]
    E --> F[computeEmbedding]
    F --> G[loadGallery]
    G --> H[searchTopK]
    H --> I[makeDecision]
    I --> J["FaceInferOutcome (JSON)"]

    style A fill:#e1f5fe
    style J fill:#c8e6c9
```

各阶段详细说明：

| 阶段 | 函数 | 输入 | 输出 |
|------|------|------|------|
| 1. 加载图像 | `loadImage()` | 图像路径 | `ctx.img`（BGR Mat） |
| 2. 人脸检测 | `detectFaces()` | 图像 | `ctx.faces`（FaceDetections） |
| 3. 选取主脸 | `selectMainFace()` | 人脸列表 | `ctx.mainFace`（选最大/高分） |
| 4. 人脸对齐 | `alignFace()` | 主脸+图像 | `ctx.aligned112`（112x112 对齐图） |
| 5. 特征提取 | `computeEmbedding()` | 对齐图 | `ctx.embedding`（512D 向量） |
| 6. 加载库 | `loadGallery()` | gallery 目录 | `ctx.galleryEntries` |
| 7. 搜索 TopK | `searchTopK()` | 特征+库 | `ctx.hits`（余弦相似度排序） |
| 8. 阈值判决 | `makeDecision()` | hits | 决策含 passStreak/triggered |

### 2.2 Engine 内联管线

Engine 主循环内的 `run()` 使用更简化的管线：

```mermaid
flowchart LR
    A["VideoManager/ExternalFrame"] --> B[YUV→BGR 转换]
    B --> C[resize 640x480]
    C --> D[可选 flip]
    D --> E[BioAuth::verifyMulti]
    E --> F[→ TrackCoordinator]
```

### 2.3 核心数据结构

定义在 `FaceInferPipelineData.h`，`FaceInferContext` 为管线状态袋：

```cpp
struct FaceInferContext {
    cv::Mat img;                    // 加载的 BGR 图像
    FaceDetections faces;            // 检测结果列表
    bool hasFace;
    FaceDetection mainFace;         // 主脸
    cv::Mat aligned112;             // 112×112 对齐裁剪
    std::vector<float> embedding;   // 512D 特征向量
    std::vector<FaceSearchEntry> galleryEntries;
    std::unique_ptr<FaceSearchLinearIndex> index;
    std::vector<FaceSearchHit> hits;
    float bestScore;
    bool hasCandidate;
};
```

---

## 3. 模块依赖图

```mermaid
graph TD
    Engine-->VideoManager
    Engine-->MotionDetector
    Engine-->BioAuth
    Engine-->EventManager
    Engine-->FrameInputChannel
    Engine-->pipeline_TrackCoordinator["pipeline::TrackCoordinator"]
    Engine-->pipeline_ResultPublisher["pipeline::ResultPublisher"]
    Engine-->pipeline_PerfReporter["pipeline::PerfReporter"]
    Engine-->InferenceThrottle
    Engine-->Config
    Engine-->Storage
    Engine-->rk_accel_Accel["vf_accel 自检"]

    BioAuth-->Storage
    BioAuth-->Types

    EventManager-->Types
    EventManager-->Storage

    VideoManager-->MotionDetector

    subgraph "FaceInferencePipeline (独立路径)"
        runFaceInferOnce["runFaceInferOnce()"]-->FaceInferStages
        FaceInferStages-->YoloFaceDetector
        FaceInferStages-->FaceAlign
        FaceInferStages-->ArcFaceEmbedder
        FaceInferStages-->ModelRegistry
        FaceInferStages-->FaceSearch["FaceSearchLinearIndex"]
        FaceInferStages-->ThresholdPolicy["ThresholdDecisionPolicy"]
        FaceInferStages-->FaceTemplate
    end

    subgraph "ModelRegistry 工厂"
        ModelRegistry-->FaceDetector["FaceDetector（接口）"]
        ModelRegistry-->Embedder["Embedder（接口）"]
        FaceDetector-->YoloFaceAdapter
        FaceDetector-->ScrfdNcnnAdapter
        FaceDetector-->YuNetAdapter
        FaceDetector-->CascadeAdapter
        FaceDetector-->DnnSsdAdapter
        Embedder-->ArcFaceAdapter
        Embedder-->MobileFaceNetAdapter
        Embedder-->SFaceAdapter
        Embedder-->LbphAdapter
    end

    subgraph "Pipeline 命名空间"
        pipeline_TrackCoordinator
        pipeline_ResultPublisher
        pipeline_PerfReporter
    end
```

---

## 4. ModelRegistry 工厂模式

`ModelRegistry`（`ModelRegistry.h`）是**单例工厂**，采用注册-创建模式：

```mermaid
classDiagram
    class ModelRegistry {
        -detectors_: map~string, DetectorSlot~
        -embedders_: map~string, EmbedderSlot~
        +instance() ModelRegistry&
        +ensureBuiltinRegistered()
        +registerDetector(id, factory, entry)
        +registerEmbedder(id, factory, entry)
        +createDetector(id) unique_ptr~FaceDetector~
        +createEmbedder(id) unique_ptr~Embedder~
        +reloadDetector(id, factory) bool
        +listAll() vector~ModelEntry~
    }

    class DetectorSlot {
        DetectorFactory factory
        ModelEntry entry
    }

    class EmbedderSlot {
        EmbedderFactory factory
        ModelEntry entry
    }

    class ModelEntry {
        +string id
        +string displayName
        +string taskType
        +string recommendedFor
        +int priority
    }

    class FaceDetector {
        <<interface>>
        +load(modelPath, err) bool
        +detect(bgr, err) FaceDetections
        +name() const char*
    }

    class Embedder {
        <<interface>>
        +load(modelPath, err) bool
        +embed(alignedFace, err) vector~float~
        +embeddingDim() int
        +name() const char*
    }

    ModelRegistry --> DetectorSlot
    ModelRegistry --> EmbedderSlot
    ModelRegistry ..> FaceDetector : creates
    ModelRegistry ..> Embedder : creates
```

### 内置模型注册表

**检测器（FaceDetector 接口）：**

| 注册 ID | 适配器 | 推荐场景 | 平台限制 |
|---------|--------|----------|----------|
| `yolo_face` | YoloFaceAdapter | 高精度 | 通用 |
| `scrfd_0.5gf` | ScrfdNcnnAdapter | 高速 | ⚠️ 经**注册表**默认构造无法正确解码（见下） |
| `yunet` | YuNetAdapter | 均衡 | 通用 |
| `dnn_ssd` | DnnSsdAdapter | 均衡 | 仅 Windows **注册** |
| `cascade_lbp` | CascadeAdapter | 高速 | 仅 Windows **注册** |
| `yolo_face_int8` | YoloFaceAdapter | 高速（INT8） | 条件编译 |

> **`scrfd_0.5gf` 的注册表路径限制**：经注册表装配时，工厂为
> `make_unique<ScrfdNcnnAdapter>()`（**默认构造**）后只调 `load(modelPath)` 填模型路径；默认
> `cfg_` 为 `decodeMode=kDelta` + `anchorsPerPos={1,1,1}`，且**不消费任何 profile**。
> 真实 SCRFD det_10g 需要 `kDistance` + 每位置 2 anchor ⇒ 经此路径取得的实例**必然解错框位**。
> 正确装配路径是**不经注册表**的 `RealtimeFacePipeline`（经
> `ScrfdNcnnAdapter::configFromProfile(profile, …)` 消费 profile 后再构造）。出处：
> `src/cpp/src/ModelRegistry.cpp`。

**特征提取器（Embedder 接口）：**

| 注册 ID | 适配器 | 输出维度 | 推荐场景 | 平台限制 |
|---------|--------|----------|----------|----------|
| `arcface` | ArcFaceAdapter | 512 | 高精度 | 通用 |
| `mobilefacenet` | MobileFaceNetAdapter | 512 | 高速 | 通用 |
| `sface` | SFaceAdapter | 128 | 高速 | 通用 |
| `lbph` | LbphAdapter | — | 高速 | 仅 Windows **注册** |
| `arcface_int8` | ArcFaceAdapter | 512 | 高速（INT8） | 条件编译 |
| `mobilefacenet_int8` | MobileFaceNetAdapter | 512 | 高速（INT8） | 条件编译 |

> **「仅 Windows 注册」的含义（2026-11-06 澄清）**：`dnn_ssd` / `cascade_lbp` / `lbph` 三个适配器的源码在
> `cmake/face_infer.cmake` 中无条件纳入，Linux 全量构建同样编译它们；限制在
> `src/cpp/src/ModelRegistry.cpp` 的 `#ifdef _WIN32`——非 Windows 平台的**注册表不暴露**这三个 ID。
> 即：限制的是注册表可见性，不是能否编译。

---

## 5. 命名空间层级

```mermaid
graph TD
    subgraph "全局命名空间"
        Engine
        BioAuth
        VideoManager
        MotionDetector
        EventManager
        Storage
        FrameInputChannel
        ModelRegistry
        YoloFaceDetector
        ArcFaceEmbedder
        FaceInferStages
        FaceSearchLinearIndex
        ThresholdDecisionPolicy
        FaceTemplate
    end

    subgraph "pipeline::"
        TrackCoordinator
        ResultPublisher
        PerfReporter
        DetectedFace
        TrackView
        FrameOutcome
        DomainEvent
        PerfStats
    end

    subgraph "rk_log::"
        logInfo
        logWarn
        logError
        setLogDirs
    end

    subgraph "vf_accel::"
        AccelContractStatus
    end

    subgraph "rk_wcfr::"
        FileHasher
    end

    subgraph "Config::"
        FRAME_WIDTH
        FRAME_HEIGHT
        TARGET_FPS
        MAX_MEMORY_USAGE_BYTES
    end

    subgraph "adapters（子目录）"
        YoloFaceAdapter
        ScrfdNcnnAdapter
        YuNetAdapter
        CascadeAdapter
        DnnSsdAdapter
        ArcFaceAdapter
        MobileFaceNetAdapter
        SFaceAdapter
        LbphAdapter
    end

    ModelRegistry --> adapters
    FaceInferStages --> YoloFaceDetector
    FaceInferStages --> ArcFaceEmbedder
    FaceInferStages --> FaceSearchLinearIndex
    FaceInferStages --> ThresholdDecisionPolicy
```

### 命名空间一览

| 命名空间 | 头文件位置 | 内容 |
|----------|-----------|------|
| `全局` | `include/*.h` | 顶层类：Engine, BioAuth, VideoManager, EventManager, ModelRegistry, FaceInferStages |
| `pipeline` | `include/pipeline/*.h` | 管线组件：TrackCoordinator, ResultPublisher, PerfReporter |
| `Config` | `include/Config.h` | 全局常量内联命名空间 |
| `vflog` | `include/NativeLog.h` | 日志工具函数 |
| `vf_accel` | `include/AccelerationContract.h` | 加速器自检合约（AccelContractStatus） |
| `rk_wcfr` | `include/FileHash.h` | Wasserstein CRC 文件指纹工具 |
| `匿名` | 各 `.cpp` | 实现内部辅助函数（YUV 转换、环境变量解析等） |

---

> **相关文件索引：**
> - `src/cpp/include/Engine.h` / `src/cpp/src/Engine.cpp`
> - `src/cpp/include/FaceInferencePipeline.h` / `src/cpp/src/FaceInferencePipeline.cpp`
> - `src/cpp/include/FaceInferStages.h` / `src/cpp/src/FaceInferStages.cpp`
> - `src/cpp/include/FaceInferPipelineData.h`
> - `src/cpp/include/ModelRegistry.h` / `src/cpp/src/ModelRegistry.cpp`
> - `src/cpp/include/FaceDetector.h` / `src/cpp/include/Embedder.h`
> - `src/cpp/include/adapters/*.h`
> - `src/cpp/include/pipeline/*.h` / `src/cpp/src/pipeline/*.cpp`
> - `src/cpp/include/AccelerationContract.h`
> - `src/cpp/include/Config.h`
> - `src/cpp/include/Types.h`
