#pragma once

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <new>
#include <string>
#include <utility>
#include <vector>

struct FaceSearchEntry;

// 就地擦除一条模板（embedding 全 0、id 全 '\0'），**不改变容器大小/容量、不释放任何缓冲**。
// FACE-ENROLL-009 的**单点实现**：`FaceSearchEntry` 析构（覆盖**本类型**的全部释放路径）与
// FaceSearch.cpp 中 reset 失败路径的守卫共用同一段逻辑，避免两处实现漂移。
// ⚠️ 「本类型」是必要限定：`id` 的**副本**（`FaceSearchHit::id`、桥接 `keepIds`）不在此列，见下方结构体注。
inline void eraseFaceSearchEntrySecrets(FaceSearchEntry& entry);

struct FaceSearchEntry {
    std::string id;
    std::vector<float> embedding;

    // ── 安全红线 FACE-ENROLL-009（§2.5-H）：析构时**就地清零**模板 ──
    // 把清零挂在**类型**的析构上，能一次性覆盖**本类型**的全部释放路径：
    //   ① reset 成功替换：M3-1 起索引不再持有 FaceSearchEntry——旧 SoA 矩阵由
    //      `AlignedFloatMatrix::resetAndZero` 先清零再释放，旧 `ids_` 由 `eraseIdsInPlace` 清零；
    //   ② FaceSearchLinearIndex 析构：同上（见 `~FaceSearchLinearIndex` 与矩阵析构）；
    //   ③ 桥接层 make_shared<const FaceSearchLinearIndex>(s.gallery) 的快照析构：同上；
    //   ④ reset 失败路径（此前已修；此处成为冗余但无害的第二道防线）；
    //   ⑤ 本头文件之外的一切 FaceSearchEntry 释放点（FaceInferStages / main 等）。
    // 逐点手写擦除正是本缺陷的根因（上一批只修了 ④，漏掉 ①②③）——类型级析构对**本类型**
    // （FaceSearchEntry）**不会「再漏一处」**；索引自身的矩阵/ids 另由上述 M3-1 清零路径覆盖。
    // 析构体先清零，随后成员析构才释放 embedding/id 的堆缓冲，故被释放的**堆块**不含模板明文。
    // ⚠️ **边界（勿读成「所有 id 明文均已覆盖」）——三条，逐条如实**：
    //   ① `id` 的**副本**不在其列：`searchTopK` 返回的 `FaceSearchHit::id` 与桥接层 `keepIds`
    //      都是普通 `std::string`，其容器析构**不清零**（按「不扩大范围」的决定只记录，待办见 §2.5）。
    //      embedding（红线首要对象）不在这些副本路径上。
    //   ② **moved-from 对象的 SSO 内联 id 会残留**（子代理3 用探针实证）：`FaceSearchEntry` 在
    //      `vector` 增长 / `push_back(std::move(..))` / 桥接 `entries.push_back(std::move(entry))`
    //      时**例行被 move**；被移出对象的**短 id** 满足 `size() == 0`，而其 SSO 缓冲仍留着旧字节，
    //      于是 `fill(id.begin(), id.end(), …)` **是 no-op** ⇒ 该对象析构时内联区仍有 id 明文尾。
    //      （长 id 走堆、移动时缓冲被偷，故源侧无残留；embedding 移动后 `capacity == 0`，亦无。）
    //      **判 Low**（仅身份标签、非 embedding），且标准不提供改写 `[size, capacity)` 的手段
    //      ⇒ **只如实记录、不修**。
    //   ③ `capacity > size` 的 slack 区（未构造元素）不在清零范围内：embedding 经
    //      `vector<float>(dim)` / `resize(dim)` 构造（实践上 capacity == size，但**标准并不保证**），
    //      当前无已知可达的明文残留路径。
    // 注：`FaceSearchLinearIndex::norms_`（L2 范数）亦不清零：它是**派生标量**（1 float/身份），
    //     不可逆推 512 维模板，不属红线对象。
    ~FaceSearchEntry() { eraseFaceSearchEntrySecrets(*this); }

    // 显式声明全部五个特殊成员（缺一不可；"四个"通常指拷贝/移动构造 + 拷贝/移动赋值，
    // 此处连**默认构造**一并显式化，故共 5 条声明）：
    //   · 用户声明析构 ⇒ 抑制隐式**移动**，只加析构会让 std::vector<FaceSearchEntry> 在
    //     增长/重分配与 push_back(std::move(...)) 时退化为逐元素**拷贝**；
    //   · 显式声明移动 ⇒ 隐式**拷贝被删除**，而桥接层 make_shared<const
    //     FaceSearchLinearIndex>(s.gallery) 需要整个索引可拷贝 ⇒ 必须同时声明拷贝。
    // 五个一并 `= default`，行为与「原隐式版本」逐位一致。类型**在 C++17 下仍为聚合**：
    // `= default` 属 user-declared 而非 user-provided，而 C++17 聚合判据只排除
    // **user-provided / explicit / inherited** 构造函数（**析构函数不在其中**），
    // 故 `FaceSearchEntry{id, embedding}` 的聚合初始化继续有效（已由 static_assert(is_aggregate) 钉住）。
    // ⚠️ **C++20 起判据变为「无 user-declared 构造函数」** ⇒ 本类这 5 个显式 `= default` 会让它
    //    **不再是聚合**，届时所有 `FaceSearchEntry{a, b}` 聚合初始化会编译失败（编译期暴露、非静默）。
    //    若将来升到 C++20，须删掉这几个声明或改造调用点。
    FaceSearchEntry() = default;
    FaceSearchEntry(const FaceSearchEntry&) = default;
    FaceSearchEntry(FaceSearchEntry&&) = default;
    FaceSearchEntry& operator=(const FaceSearchEntry&) = default;
    FaceSearchEntry& operator=(FaceSearchEntry&&) = default;
};

inline void eraseFaceSearchEntrySecrets(FaceSearchEntry& entry) {
    std::fill(entry.embedding.begin(), entry.embedding.end(), 0.0f);
    std::fill(entry.id.begin(), entry.id.end(), '\0');
}

// ── M3-1：32 字节对齐的平坦连续浮点矩阵（SoA 存储）──
// 行主序 `rows × stride`，`stride = roundUp(dim, 8)`（AVX2 8 lane 对齐，尾部 padding 恒为 0）。
// 释放路径**先就地清零再释放**（FACE-ENROLL-009）：析构、拷贝赋值覆盖、move 赋值覆盖
// 都经 `resetAndZero()`；moved-from 对象交出缓冲后自身为空、无需清零。
class AlignedFloatMatrix {
public:
    static constexpr std::size_t kAlignment = 32;
    static constexpr std::size_t kStrideLanes = 8;

    AlignedFloatMatrix() = default;
    ~AlignedFloatMatrix() { resetAndZero(); }

    AlignedFloatMatrix(const AlignedFloatMatrix& other) { copyFrom(other); }
    AlignedFloatMatrix& operator=(const AlignedFloatMatrix& other) {
        if (this != &other) {
            AlignedFloatMatrix tmp(other);
            tmp.swap(*this);
        }  // tmp 持有旧缓冲，析构时清零并释放
        return *this;
    }

    AlignedFloatMatrix(AlignedFloatMatrix&& other) noexcept { steal(other); }
    AlignedFloatMatrix& operator=(AlignedFloatMatrix&& other) noexcept {
        if (this != &other) {
            resetAndZero();
            steal(other);
        }
        return *this;
    }

    // 分配 rows×dim（stride 向上取整到 8 lane），全量清零。rows==0 时为空矩阵。
    // 分配失败抛 std::bad_alloc；抛出时保持空矩阵（不提交半初始化状态）。
    void allocate(std::size_t rows, std::size_t dim) {
        resetAndZero();
        if (rows == 0 || dim == 0) return;
        const std::size_t stride = ((dim + kStrideLanes - 1) / kStrideLanes) * kStrideLanes;
        const std::size_t bytes = rows * stride * sizeof(float);
        void* raw = ::operator new(bytes, std::align_val_t(kAlignment));  // 抛出时不改状态
        std::memset(raw, 0, bytes);
        raw_ = raw;
        data_ = static_cast<float*>(raw);
        rows_ = rows;
        dim_ = dim;
        stride_ = stride;
    }

    void resetAndZero() noexcept {
        if (data_ != nullptr) {
            std::fill(data_, data_ + rows_ * stride_, 0.0f);
            ::operator delete(raw_, std::align_val_t(kAlignment));
        }
        raw_ = nullptr;
        data_ = nullptr;
        rows_ = 0;
        dim_ = 0;
        stride_ = 0;
    }

    float* row(std::size_t idx) { return data_ + idx * stride_; }
    const float* row(std::size_t idx) const { return data_ + idx * stride_; }
    std::size_t rows() const { return rows_; }
    std::size_t dim() const { return dim_; }
    std::size_t stride() const { return stride_; }
    bool empty() const { return rows_ == 0; }

private:
    void copyFrom(const AlignedFloatMatrix& other) {
        if (other.rows_ == 0 || other.dim_ == 0) return;
        allocate(other.rows_, other.dim_);
        std::memcpy(data_, other.data_, rows_ * stride_ * sizeof(float));
    }

    void steal(AlignedFloatMatrix& other) noexcept {
        raw_ = other.raw_;
        data_ = other.data_;
        rows_ = other.rows_;
        dim_ = other.dim_;
        stride_ = other.stride_;
        other.raw_ = nullptr;
        other.data_ = nullptr;
        other.rows_ = 0;
        other.dim_ = 0;
        other.stride_ = 0;
    }

    void swap(AlignedFloatMatrix& other) noexcept {
        std::swap(raw_, other.raw_);
        std::swap(data_, other.data_);
        std::swap(rows_, other.rows_);
        std::swap(dim_, other.dim_);
        std::swap(stride_, other.stride_);
    }

    void* raw_ = nullptr;
    float* data_ = nullptr;
    std::size_t rows_ = 0;
    std::size_t dim_ = 0;
    std::size_t stride_ = 0;
};

struct FaceSearchHit {
    std::string id;
    std::size_t index = 0;
    float score = -1.0f;
};

struct FaceSearchOptions {
    float tieEpsilon = 1e-6f;
    // ⚠️ 前置条件（当且仅当本项为 true 时生效）：**库条目与查询向量都必须已 L2 归一化**。
    // 为 true 时 cosineSimilarity 直接返回原始点积（省去两次开方），因此它等于余弦**仅当**
    // 两端都是单位向量。若喂入未归一化的向量，分数会随模长被放大/缩小 ⇒ **排序不再是余弦序**；
    // 极端情形下两个非单位模板可与查询**打平**，胜负退化为插入序（已实测发生过一次，
    // 见 test_engine.cpp 的 TwoToneEmbedder 用例）。
    // 生产侧由 ArcFace 输出单位嵌入保证；自定义嵌入器 / 测试夹具必须自行归一化。
    bool assumeL2Normalized = true;
};

class FaceSearchLinearIndex {
public:
    FaceSearchLinearIndex() = default;
    ~FaceSearchLinearIndex() { eraseIdsInPlace(); }

    // 快照拷贝（桥接层 make_shared<const FaceSearchLinearIndex>(s.gallery) 依赖）：
    // 深拷贝对齐矩阵 / ids / norms，两份索引生命周期互不影响。
    // ids 逐条拷贝并挂清零守卫：拷贝中途 bad_alloc 时，已构造的 id 明文先清零再释放
    // （FACE-ENROLL-009；vector 自身析构不清零 string 缓冲）。
    FaceSearchLinearIndex(const FaceSearchLinearIndex& other) : dim_(other.dim_) {
        AlignedFloatMatrix matrix(other.matrix_);
        std::vector<std::string> ids;
        ids.reserve(other.ids_.size());
        IdsZeroGuard idsGuard(ids);
        for (const auto& id : other.ids_) ids.push_back(id);
        std::vector<float> norms(other.norms_);
        matrix_ = std::move(matrix);
        ids_ = std::move(ids);
        norms_ = std::move(norms);
    }
    FaceSearchLinearIndex& operator=(const FaceSearchLinearIndex& other) {
        if (this != &other) {
            // 先完成新状态构造（异常时不破坏旧状态），再覆盖旧状态并清零旧 ids。
            AlignedFloatMatrix matrix(other.matrix_);
            std::vector<std::string> ids;
            ids.reserve(other.ids_.size());
            IdsZeroGuard idsGuard(ids);
            for (const auto& id : other.ids_) ids.push_back(id);
            std::vector<float> norms(other.norms_);
            eraseIdsInPlace();
            matrix_ = std::move(matrix);
            ids_ = std::move(ids);
            norms_ = std::move(norms);
            dim_ = other.dim_;
        }
        return *this;
    }
    FaceSearchLinearIndex(FaceSearchLinearIndex&& other) noexcept
        : dim_(other.dim_), matrix_(std::move(other.matrix_)), ids_(std::move(other.ids_)),
          norms_(std::move(other.norms_)) {
        other.dim_ = 0;
    }
    FaceSearchLinearIndex& operator=(FaceSearchLinearIndex&& other) noexcept {
        if (this != &other) {
            eraseIdsInPlace();
            matrix_ = std::move(other.matrix_);
            ids_ = std::move(other.ids_);
            norms_ = std::move(other.norms_);
            dim_ = other.dim_;
            other.dim_ = 0;
        }
        return *this;
    }

    // 右值引用形参（按引用）：调用方以 std::move / 临时量显式移交所有权。
    // 失败路径**就地擦除** embedding/id（安全红线 FACE-ENROLL-009：生物特征模板不得残留
    // 在随后被释放的堆内存中），且**不搬空**形参——调用方在失败后仍可观察到"已擦除"的容器。
    // 成功路径把 embedding 复制进 SoA 对齐矩阵后，同样就地擦除调用方容器中的模板副本。
    bool reset(std::vector<FaceSearchEntry>&& entries, std::size_t dim, std::string& err);

    std::size_t dim() const { return dim_; }
    std::size_t size() const { return ids_.size(); }

    // M3-1 新访问接口（替代原 entries()）：
    //   · ids()：只读身份表；
    //   · rowData(idx)：第 idx 行的只读首指针（32B 对齐，行内有效元素恰为 dim() 个，
    //     其后是 stride−dim 个恒 0 的 padding）。
    const std::vector<std::string>& ids() const { return ids_; }
    const float* rowData(std::size_t idx) const {
        return idx < ids_.size() ? matrix_.row(idx) : nullptr;
    }

    std::vector<FaceSearchHit> searchTopK(const std::vector<float>& query, std::size_t topK, const FaceSearchOptions& opt, std::string& err) const;

private:
    static void eraseIdStrings(std::vector<std::string>& ids) noexcept {
        for (auto& id : ids) std::fill(id.begin(), id.end(), '\0');
    }

    // 拷贝构造/赋值中途异常时，清零已构造的本副本 id（string 缓冲在 vector 析构中释放）。
    struct IdsZeroGuard {
        explicit IdsZeroGuard(std::vector<std::string>& v) : ids(v) {}
        ~IdsZeroGuard() { eraseIdStrings(ids); }
        IdsZeroGuard(const IdsZeroGuard&) = delete;
        IdsZeroGuard& operator=(const IdsZeroGuard&) = delete;
        std::vector<std::string>& ids;
    };

    void eraseIdsInPlace() noexcept { eraseIdStrings(ids_); }

    std::size_t dim_ = 0;
    AlignedFloatMatrix matrix_;      // 行主序 N × stride（32B 对齐）
    std::vector<std::string> ids_;   // 与矩阵行一一对应
    std::vector<float> norms_;       // L2 范数（assumeL2Normalized=false 时使用）
};
