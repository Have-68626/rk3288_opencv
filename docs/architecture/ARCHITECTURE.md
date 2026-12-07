<!-- DOCSYNC_DOC
type=architecture
status=living
as_of=2026-12-08
-->

# RK3288 OpenCV 架构契约

## 背景

本文档定义所有 C++ 子系统（Core Engine / Windows Service / Linux Service / Android JNI）必须遵守的 6 条架构规则。每条规则附带已有正例（positive example）、违规清单和自动化检查方法。Linux 服务与 Windows 服务共用同一份 `HttpFacesServer` / `FramePipeline` / `FaceDatabase` 源码，平台差异由 `vf_service::platform`、`vf_service::net` 与相机工厂收敛，因此两者受同一套契约约束。

---

## 契约 1: RAII 资源封装

### 规则

所有 `lock/unlock`、`open/close`、`allocate/free`、`begin/end` 配对必须封装为 RAII 类型后方可使用。裸配对在 code review 中直接拒绝。

### 已有正例

- `SocketGuard`（`src/service/src/HttpFacesServer.cpp`）— `createTcp` / `acceptFrom` 静态工厂封装，析构自动 `closeSocket`
- `ScopedFile`（`src/cpp/include/ScopedFile.h`）— `open` 静态工厂封装，析构自动 `std::fclose`
- `ScopedFd`（`src/cpp/include/ScopedFd.h`）— `open` 静态工厂封装，析构跨平台关闭（POSIX `::close` / Windows `::_close`）
- `WindowReleaser`（`src/cpp/jni/preview.cpp`）— 析构自动 `ANativeWindow_release`
- `ScopedWindowLock`（`src/cpp/jni/preview.cpp`）— 析构自动 `ANativeWindow_unlockAndPost`
- `ScopedBitmapLock`（`src/cpp/jni/preview.cpp`）— 析构自动 `AndroidBitmap_unlockPixels`

### 违规清单

| 文件 | 行号 | 裸调用 | 优先级 |
|------|------|--------|--------|
| （无，仅限下方 6 族机械扫描范围） | — | — | — |

原 `native-lib.cpp` 的两处裸配对（`ANativeWindow_lock`/`unlockAndPost`、`AndroidBitmap_lockPixels`/`unlockPixels`）已由 `src/cpp/jni/preview.cpp` 的 RAII 类封装（#444）。历史审计（2026-09-26）登记的 `src/cpp/src/pipeline/PerfReporter.cpp`、`src/cpp/src/MppDecoder.cpp`、`src/service/src/HttpFacesServer.cpp` 等文件中的 `fopen/fclose`、`open/close` 与 `socket/closesocket` 裸调用，已随 Stage 1 / 4 / 5c 收口为 `ScopedFile`、`ScopedFd` 与工厂化 `SocketGuard`。

> ⚠️ **上表「（无）」的范围限定 —— 请勿读成「契约 #1 整体已闭环」**：
> 机械检查（`scripts/check-raii-violations.sh` → `scripts/check-raii-violations.py` + `scripts/testing/raii.py`）当前覆盖 **6 个词法符号族** —— `ANDROID_LOCK`（`ANativeWindow_lock` / `unlockAndPost`、`AndroidBitmap_lockPixels` / `unlockPixels`）、`FILE_HANDLE`（`fopen` / `fclose`）、`POSIX_FD`（`open` / `close` / `_open` / `_close`）、`SOCKET_HANDLE`（`socket` / `closesocket` / `closeSocket`）、`HTTP_CLIENT_HANDLE`（`WinHttpOpen` / `WinHttpConnect` / `WinHttpOpenRequest` / `WinHttpCloseHandle`、`curl_easy_init` / `curl_easy_cleanup` / `curl_slist_free_all`）与 `C_ALLOC`（`malloc` / `calloc` / `realloc` / `free`），且仅扫描生产目录 `src/cpp/` 与 `src/service/`（跳过 `src/service/third_party/`），目前实测 0 违规。
> 而**本契约的规则原文还覆盖 `begin/end` 及更多平台句柄配对族**，这些家族目前尚无全仓机械检查；同时词法边界检查本身**不证明资源配对、`release()` 所有权移交或对象生命周期正确**。因此仍不得据此宣称契约 #1 全体族均已完成机械闭环。

### 自动检查

```bash
scripts/check-raii-violations.sh
```

脚本转调 `scripts/check-raii-violations.py` 与 `scripts/testing/raii.py`，对 `src/cpp/` 与 `src/service/`（排除 `src/service/third_party/`）下全部受跟踪 C/C++ 源/头文件做**轻量词法边界检查**：先过滤注释与字符串/raw string/字符字面量，识别 `.`、`->`、`::` 成员/命名空间限定（避免 `cap_.open(...)` 等成员方法调用误报）与函数声明形态，再按符号族匹配同族包装类（`ScopedWindowLock`、`ScopedBitmapLock`、`ScopedFile`、`ScopedFd`、`SocketGuard`、`WinHttpHandleGuard`/`CurlEasyGuard`/`CurlSlistGuard`、`ScopedMalloc`）或显式登记包装函数（`closeSocket`）的花括号作用域；落在同族作用域之外的裸原语调用记为违规，作用域至文件末尾未闭合则报 `UNCLOSED_SCOPE` 失败（由 `tests/scripts/test_raii_scanner.py` 回归约束）。获取动作应像 `ScopedFd::open` / `CurlEasyGuard::init` 一样收敛进包装类作用域；零实参原语（`curl_easy_init`）不适用「无参 ⇒ 成员自调用」豁免。

> 已知边界：
> - 仅作词法级作用域边界判据：**不证明跨方法或长生命周期句柄（如 `release()` 移交、`pthread`/`Win32 HANDLE` 等）的生命周期安全**。
> - 已在 `repo-hygiene` job 以**阻断 step** 运行（失败写 Step Summary 与 `raii-scan-failed` 注解并令 job 变红）。

---

## 契约 2: 纯函数管线

### 规则

核心业务逻辑必须实现为纯函数：输入 `const&`，输出通过返回值传递，不修改全局/成员状态。Side effects（I/O、日志、UI 绘制）在调用方边界集中处理。

### 已有正例

```cpp
// TrackCoordinator::update() — const 输入，值返回，无全局副作用
TrackResult TrackCoordinator::update(
    const std::vector<DetectedFace>& detections,
    const std::vector<TrackView>& existing,
    const TrackConfig& cfg);
```

### 已合规（M1-2，2026-12-06）

- `Engine::compositeFrame(tracks, isWaiting)` 已改为纯函数：只按最终轨迹/等待态返回 `std::vector<pipeline::DrawCommand>`，不接触帧像素；像素合成移交给 `ResultPublisher::getRenderFrame()` 在消费者副本上经 `applyDrawCommands()` 完成（JNI 预览/推流路径自动享受同一语义）。
- 发布路径不再在 `renderResults()` 内写像素，`WAITING` 文本也改为命令；`applyDrawCommands(compositeFrame(...))` 与旧 `drawTracks` 的像素输出由测试逐字节钉住等价。

---

## 契约 3: 原子状态提交（Transactional Copy）

### 规则

任何涉及多个字段的共享状态更新必须使用局部副本 → 修改 → 一次性 `atomic_store` / `std::move` 模式。禁止在持有锁期间执行 I/O 或回调。

### 模式模板

```cpp
auto snapshot = currentState.load();  // 读原子指针
auto updated = *snapshot;             // 复制到局部
updated.counter += 1;                 // 在副本上修改
currentState.store(
    std::make_shared<State>(std::move(updated)));  // 原子替换
```

### 适用场景

- 预览窗口与代次由 `vf_jni::PreviewWindowHolder`（`src/cpp/include/PreviewWindowHolder.h`）单一持有：`reset()` / `clear()` 是**唯一**释放点，读方经 `acquire()` 取得带 +1 引用的 `ScopedWindowRef`（窗口在渲染期间被替换也不会悬空）。全局持有者定义在 `src/cpp/native-lib.cpp`（注入 `ANativeWindow_acquire/release`），`src/cpp/jni/preview.cpp` 的 Set/Get 路径全部经它；宿主测试用计数替身验证引用计数与代次语义（M1-3，2026-12-06）
- `Engine::currentTracks_` 已演进为 `std::shared_ptr<const std::vector<TrackView>>` 不可变快照：写端持 `tracksMu_` 后经 C++17 自由函数 `std::atomic_store`/`std::atomic_load` 整体替换，读端无需取锁（C++20 的 `std::atomic<std::shared_ptr<T>>` 不可用，本项目为 C++17）

---

## 契约 4: 错误通道

### 规则

帧处理路径禁止 `throw`。使用 `std::optional<T>` 或 `std::expected<T, ErrorCode>` 传递可恢复错误。仅在初始化/配置阶段允许异常。

### 已有正例

```cpp
// ArcFaceEmbedder — 返回 optional，无异常
std::optional<ArcFaceEmbedding>
ArcFaceEmbedder::embedAlignedFaceBgr(
    const cv::Mat& faceBgr,
    const EmbedParams& params) noexcept;
```

### 已合规（无需修改）

- `BioAuth::verifyMulti()` — `9ec850d` 起返回 `AuthOutcome` 结构体，不再使用 `bool` + 输出参数（未引入 `Result<T>` 模板，按现行形态登记）
- `Config.h` — header-only 编译期常量，无运行时加载，无异常抛出
- `ArcFaceEmbedder::embedAlignedFaceBgr()` — 返回 `std::optional`，符合规范

---

## 契约 5: 接口隔离与符号隐藏

### 规则

跨子系统公共 API 必须是纯抽象接口（头文件仅有纯虚函数 + 工厂函数）。实现完全隐藏在 `.cpp` 中。非导出符号使用 `-fvisibility=hidden`。

### 已有正例

```cpp
class IRecognizer {
public:
    virtual ~IRecognizer() = default;
    virtual RecognitionResult recognize(const cv::Mat& face) = 0;
};
std::unique_ptr<IRecognizer> CreateArcFaceRecognizer(const RecognizerConfig&);
```

### 已合规（M1-5 复核，2026-12-06）

- `FaceInferencePipeline.h` 是跨子系统公开边界：只包含标准库头（`cstdint`/`memory`/`string`/`vector`），`FaceSearchLinearIndex` 以全局前置声明持有（不引入 `FaceSearch.h`），不暴露任何内部实现头；`FaceInferRequest`/`FaceInferOutcome` 为纯数据，`runFaceInferOnce(const FaceInferRequest&)` 为无私有状态的自由函数。
- 机械钉住：`tests/cpp/test_face_infer_pipeline.cpp` 的 `face_infer_public_header_boundary` 校验 include 白名单、禁止项目内包含、禁止 `detail`/`internal` 命名空间，并固定 `runFaceInferOnce` 签名；正则失效（零 include）也会报错而非静默通过。
- 符号隐藏：`rk_assert_contract_flags` 在 configure 期对 `RK_ENGINE_TARGETS` 断言 `-fvisibility=hidden`（GNU/Clang）；MSVC 侧由 `/EHsc` 契约覆盖，跨共享库/测试目标链接由全端构建验证。
- 评估结论：按现行数据/函数边界复核后**无需新增抽象类**，旧文档「按具体类公共方法计数」的待办不成立。

### 已合规（无需修改）

- `Engine` 类 — `9ec850d` 起提供 `Engine::Options` 配置对象，初始化顺序依赖收口到该结构

---

## 契约 6: 单向分层依赖

### 规则

`src/cpp/` 是核心层，**不得反向 `#include` 服务层头**（当前服务层头为 `src/service/include/vf_service/` 下的 `vf_service/...`）。平台相关的 OpenCV 检测/特征提取实现下沉到 `src/cpp/include/internal/` 与 `src/cpp/src/internal/`（命名空间 `vf_core::internal`），服务层头退化为兼容包装（继承或类型别名），核心适配器只包含核心接口与 internal 头。

### 已有正例

- `vf_core::internal::CascadeDetectorCore`、`vf_core::internal::DnnSsdDetectorCore`、`vf_core::internal::LbphEmbedderCore` 承载平台无关实现；
- `src/cpp/include/adapters/CascadeAdapter.h`、`DnnSsdAdapter.h`、`LbphAdapter.h` 仅包含 `FaceDetector.h` / `Embedder.h` 与 `internal/*`；
- `vf_service::FaceDetector`、`vf_service::DnnSsdFaceDetector`、`vf_service::LbphEmbedder` 为薄继承包装，服务层签名不变。

### 自动检查

`python scripts/check-layer-deps.py`（`repo-hygiene` 阻断 step）：扫描 `src/cpp/` 全部受跟踪 `.h`/`.hpp`/`.cpp`/`.cc`，剔除注释后拦截 `#include <vf_service/...>` 与 `#include "vf_service/..."`。当前 0 违规。判据是词法边界，不展开宏或包含链；新增服务层头目录时须同步扩展扫描器。

---

## 合规总表

| 契约 | 违规数 | 修复状态 |
|------|--------|----------|
| #1 RAII 资源封装 | 0 处（6 族词法检查：`ANativeWindow`/`AndroidBitmap`、`fopen/fclose`、`open/close`、`socket`、WinHTTP/libcurl 句柄、`malloc/calloc/realloc/free`；`begin/end` 待覆盖） | 6 个词法族已清零，不代表契约 #1 整体闭环（#444 + Stage 1/4/5c + M1-4） |
| #2 纯函数管线 | 0 处（`Engine::compositeFrame()` 已改为返回 `DrawCommand` 列表，像素合成移至 `ResultPublisher` 读取端） | 已落地（M1-2，2026-12-06） |
| #3 原子状态提交 | 0 处（预览窗口已收口 `PreviewWindowHolder`；`Engine::currentTracks_` 已为原子快照） | 已落地（M1-3，2026-12-06） |
| #4 错误通道 | 已知 0 处（`BioAuth::verifyMulti` 已落地；其余待复核） | `verifyMulti` 已落地，整体仍待复核 |
| #5 接口隔离与符号隐藏 | 0 处（公开头仅标准库包含 + 前置声明；`runFaceInferOnce` 无状态；配置期断言 `-fvisibility=hidden`） | 已复核落地（M1-5，2026-12-06） |
| #6 单向分层依赖 | 0 处（`src/cpp/` 对 `vf_service/` 反向 include；词法扫描） | `check-layer-deps.py` 已接入 `repo-hygiene` 阻断门禁 |

---

*本文件依据 `docs/specs/archive/2026-07-06-architecture-governance-design.md` 生成。*
*检查脚本: `scripts/check-raii-violations.sh`、`scripts/check-layer-deps.py`*
