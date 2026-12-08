#include "FaceSearch.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#define VF_FACESEARCH_X86 1
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#endif

namespace {

static float dotProductScalar(const float* a, const float* b, std::size_t dim) {
    float dot = 0.0f;
    for (std::size_t i = 0; i < dim; i++) {
        dot += a[i] * b[i];
    }
    return dot;
}

[[maybe_unused]] static float l2NormScalar(const float* v, std::size_t dim) {
    float s = 0.0f;
    for (std::size_t i = 0; i < dim; i++) {
        const float x = v[i];
        s += x * x;
    }
    const float n = std::sqrt(s);
    if (!(n > 0.0f)) return 0.0f;
    return n;
}

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
static float reduceAdd(float32x4_t v) {
    float32x2_t sum = vadd_f32(vget_low_f32(v), vget_high_f32(v));
    sum = vpadd_f32(sum, sum);
    return vget_lane_f32(sum, 0);
}

static float dotProductNeon(const float* a, const float* b, std::size_t dim) {
    // Task 1.2.1：直接使用 NEON 加载。浮点数组满足 float 自然对齐（alignof(float)==4）即可，
    // 不再要求双指针 16 字节对齐——该要求会让 RK3288（32 位，仅 8 字节对齐）约 75% 调用退化标量。
    std::size_t i = 0;
    float32x4_t acc = vdupq_n_f32(0.0f);
    for (; i + 4 <= dim; i += 4) {
        acc = vmlaq_f32(acc, vld1q_f32(a + i), vld1q_f32(b + i));
    }
    float dot = reduceAdd(acc);
    for (; i < dim; i++) {
        dot += a[i] * b[i];
    }
    return dot;
}

static float l2NormNeon(const float* v, std::size_t dim) {
    // Task 1.2.1：同 dotProductNeon，去掉 16 字节对齐门槛（仅要求 float 自然对齐）。
    std::size_t i = 0;
    float32x4_t acc = vdupq_n_f32(0.0f);
    for (; i + 4 <= dim; i += 4) {
        const float32x4_t x = vld1q_f32(v + i);
        acc = vmlaq_f32(acc, x, x);
    }
    float s = reduceAdd(acc);
    for (; i < dim; i++) {
        const float x = v[i];
        s += x * x;
    }
    const float n = std::sqrt(s);
    if (!(n > 0.0f)) return 0.0f;
    return n;
}
#endif

// ── M3-1：x86_64 AVX2/FMA 与 SSE4.1 点积内核 + 运行时 CPUID 分发 ──
// GCC/Clang 用 target 属性按函数生成 AVX2 代码（同一 TU 内可安全分发）；
// MSVC 对 AVX2 intrinsic 要求整 TU 的 /arch:AVX2，故 MSVC 路径提供 SSE4.1 内核
// （x86_64 的最低保证向量路径），运行时经 CPUID 检查后选择，不支持则回退标量。
// 所有内核使用 unaligned load（行指针虽 32B 对齐，但 dim 尾部与查询向量无对齐保证）。
#if defined(VF_FACESEARCH_X86)
// 32 位 x86 基线可能无 SSE2（-mno-sse），故显式声明 sse2 目标；x86_64 本身即 SSE2 基线。
#if defined(__GNUC__) || defined(__clang__)
__attribute__((target("sse2")))
#endif
[[maybe_unused]] static float hsum128(__m128 v) {
    // SSE2-only 水平求和（不依赖 SSE3 的 hadd），MSVC 默认编译集可用。
    __m128 shuf = _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 3, 0, 1));
    __m128 sums = _mm_add_ps(v, shuf);
    shuf = _mm_shuffle_ps(sums, sums, _MM_SHUFFLE(1, 0, 3, 2));
    sums = _mm_add_ps(sums, shuf);
    return _mm_cvtss_f32(sums);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((target("avx")))
static float hsum256(__m256 v) {
    const __m128 lo = _mm256_castps256_ps128(v);
    const __m128 hi = _mm256_extractf128_ps(v, 1);
    return hsum128(_mm_add_ps(lo, hi));
}

__attribute__((target("avx2,fma")))
static float dotProductAvx2(const float* a, const float* b, std::size_t dim) {
    std::size_t i = 0;
    __m256 acc = _mm256_setzero_ps();
    for (; i + 8 <= dim; i += 8) {
        acc = _mm256_fmadd_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i), acc);
    }
    float dot = hsum256(acc);
    for (; i < dim; i++) {
        dot += a[i] * b[i];
    }
    return dot;
}
#endif  // __GNUC__ || __clang__

#if defined(__GNUC__) || defined(__clang__)
__attribute__((target("sse4.1")))
static float dotProductSse41(const float* a, const float* b, std::size_t dim) {
    std::size_t i = 0;
    __m128 acc = _mm_setzero_ps();
    for (; i + 4 <= dim; i += 4) {
        acc = _mm_add_ps(acc, _mm_dp_ps(_mm_loadu_ps(a + i), _mm_loadu_ps(b + i), 0xF1));
    }
    float dot = _mm_cvtss_f32(acc);
    for (; i < dim; i++) {
        dot += a[i] * b[i];
    }
    return dot;
}
#elif defined(_MSC_VER)
static float dotProductSse41(const float* a, const float* b, std::size_t dim) {
    std::size_t i = 0;
    __m128 acc = _mm_setzero_ps();
    for (; i + 4 <= dim; i += 4) {
        acc = _mm_add_ps(acc, _mm_dp_ps(_mm_loadu_ps(a + i), _mm_loadu_ps(b + i), 0xF1));
    }
    float dot = _mm_cvtss_f32(acc);
    for (; i < dim; i++) {
        dot += a[i] * b[i];
    }
    return dot;
}
#endif

using DotFn = float (*)(const float*, const float*, std::size_t);

static DotFn selectDotFn() {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_cpu_init();
    if (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma")) {
        return &dotProductAvx2;
    }
    if (__builtin_cpu_supports("sse4.1")) {
        return &dotProductSse41;
    }
#elif defined(_MSC_VER)
    int info[4] = {0, 0, 0, 0};
    __cpuid(info, 1);
    if ((info[2] & (1 << 19)) != 0) {  // ECX bit 19: SSE4.1
        return &dotProductSse41;
    }
#endif
    return &dotProductScalar;
}

static DotFn dotProductFn() {
    static const DotFn fn = selectDotFn();
    return fn;
}
#endif  // VF_FACESEARCH_X86

static float dotProduct(const float* a, const float* b, std::size_t dim) {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    return dotProductNeon(a, b, dim);
#elif defined(VF_FACESEARCH_X86)
    return dotProductFn()(a, b, dim);
#else
    return dotProductScalar(a, b, dim);
#endif
}

static float l2Norm(const float* v, std::size_t dim) {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    return l2NormNeon(v, dim);
#elif defined(VF_FACESEARCH_X86)
    const float s = dotProductFn()(v, v, dim);
    const float n = std::sqrt(s);
    if (!(n > 0.0f)) return 0.0f;
    return n;
#else
    return l2NormScalar(v, dim);
#endif
}

static float cosineSimilarity(const float* a, float aNorm, const float* b, float bNorm, std::size_t dim, bool assumeL2Normalized) {
    if (assumeL2Normalized) return dotProduct(a, b, dim);
    const float denom = aNorm * bNorm;
    if (!(denom > 0.0f)) return -1.0f;
    return dotProduct(a, b, dim) / denom;
}

// ═══ 生物特征模板就地擦除（安全红线 FACE-ENROLL-009）═══
// 就地清零而**不改变容器大小/容量**：擦除发生在调用方容器析构**之前**，故其析构释放的
// 堆块已是全零，不留模板明文残留；同时保留 size 使调用方/测试可观察到"已擦除"状态。
// id（身份标签）亦属模板内容，一并擦除。
// 实现收敛到 FaceSearch.h 的 `eraseFaceSearchEntrySecrets`——`FaceSearchEntry` 析构
// 亦调用同一函数，两处逻辑同源、不会漂移。
void eraseEntrySecretsInPlace(FaceSearchEntry& entry) {
    eraseFaceSearchEntrySecrets(entry);
}

void eraseEntriesSecretsInPlace(std::vector<FaceSearchEntry>& entries) {
    for (auto& e : entries) eraseEntrySecretsInPlace(e);
}

static void eraseIdsSecretsInPlace(std::vector<std::string>& ids) {
    for (auto& id : ids) std::fill(id.begin(), id.end(), '\0');
}

// 作用域清零守卫（与 native_face_bridge_internal.h 的 ScopeClearGuard 同款 RAII 模式）：覆盖所有提前 return 分支
// 与异常展开路径，杜绝"手写漏一个 return"重新引入红线缺陷。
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

}  // namespace

bool FaceSearchLinearIndex::reset(std::vector<FaceSearchEntry>&& entries, std::size_t dim, std::string& err) {
    err.clear();
    // 安全红线（FACE-ENROLL-009）：任何校验失败都必须在容器析构前就地擦除生物特征模板，
    // 否则形参所绑定的调用方容器析构会把 embedding 明文释放到堆上。
    // committed 仅在成功且新状态已就位后置位；此前（即全部失败分支与异常展开路径）
    // 由守卫无条件擦除——守卫覆盖所有 return，杜绝手写漏项。
    bool committed = false;
    auto clearGuard = makeScopeClearGuard([&entries, &committed] {
        if (!committed) eraseEntriesSecretsInPlace(entries);
    });

    std::vector<float> norms;
    // 校验、范数与新状态构建全部纳入同一 try：任何 bad_alloc（含 norms 预留、错误文案
    // 的字符串分配）都经 clearGuard 擦除调用方模板后以 false 返回，旧索引保持不变。
    try {
        if (dim == 0) {
            err = "FaceSearchLinearIndex: dim 不能为 0";
            return false;
        }
        static constexpr std::size_t kMaxLinearEntries = 10000;
        if (entries.size() > kMaxLinearEntries) {
            err = "FaceSearchLinearIndex: N 超过 " + std::to_string(kMaxLinearEntries) + "（当前仅支持线性检索）";
            return false;
        }

        norms.reserve(entries.size());
        for (std::size_t i = 0; i < entries.size(); i++) {
            const auto& e = entries[i];
            if (e.id.empty()) {
                err = "FaceSearchLinearIndex: 存在空 id";
                return false;
            }
            if (e.embedding.size() != dim) {
                err = "FaceSearchLinearIndex: embedding dim 不一致";
                return false;
            }
            for (float v : e.embedding) {
                if (!std::isfinite(v)) {
                    err = std::isnan(v) ? "FaceSearchLinearIndex: embedding 包含 NaN"
                                        : "FaceSearchLinearIndex: embedding 包含 Inf";
                    return false;
                }
            }
            norms.push_back(l2Norm(e.embedding.data(), dim));
        }

        // 构建新状态（SoA 对齐矩阵 + ids + norms）。任何异常都由 clearGuard 擦除调用方模板后
        // 返回失败，旧索引保持不变（强异常安全）。
        AlignedFloatMatrix matrix;
        matrix.allocate(entries.size(), dim);
        std::vector<std::string> ids;
        ids.reserve(entries.size());
        auto idsGuard = makeScopeClearGuard([&ids] { eraseIdsSecretsInPlace(ids); });
        for (std::size_t i = 0; i < entries.size(); i++) {
            const auto& e = entries[i];
            std::memcpy(matrix.row(i), e.embedding.data(), dim * sizeof(float));
            ids.push_back(e.id);
        }
        // 成功替换：先清零旧 ids（string 缓冲在覆盖时释放），矩阵赋值内部清零旧矩阵，
        // 随后把新状态移入成员。
        eraseIdsInPlace();
        matrix_ = std::move(matrix);
        ids_ = std::move(ids);
        norms_ = std::move(norms);
        dim_ = dim;
    } catch (const std::bad_alloc&) {
        err = "FaceSearchLinearIndex: 内存不足";
        return false;
    }
    committed = true;  // 新状态已就位
    // 调用方容器中的模板副本在成功路径上同样就地擦除（不再以 move 方式搬空容器）。
    eraseEntriesSecretsInPlace(entries);
    return true;
}

std::vector<FaceSearchHit> FaceSearchLinearIndex::searchTopK(const std::vector<float>& query, std::size_t topK, const FaceSearchOptions& opt, std::string& err) const {
    err.clear();
    if (dim_ == 0) {
        err = "FaceSearchLinearIndex: index 未初始化";
        return {};
    }
    if (query.size() != dim_) {
        err = "FaceSearchLinearIndex: query dim 不匹配";
        return {};
    }
    for (float v : query) {
        if (!std::isfinite(v)) {
            err = std::isnan(v) ? "FaceSearchLinearIndex: query 包含 NaN"
                                : "FaceSearchLinearIndex: query 包含 Inf";
            return {};
        }
    }
    if (topK == 0 || ids_.empty()) return {};
    if (topK > ids_.size()) topK = ids_.size();

    const float qn = opt.assumeL2Normalized ? 1.0f : l2Norm(query.data(), dim_);

    struct FastHit {
        std::size_t index;
        float score;
    };

    std::vector<FastHit> fastHits;
    fastHits.reserve(ids_.size());
    for (std::size_t i = 0; i < ids_.size(); i++) {
        const float score = cosineSimilarity(query.data(), qn, matrix_.row(i), norms_[i], dim_, opt.assumeL2Normalized);
        fastHits.push_back({i, score});
    }

    const float eps = opt.tieEpsilon >= 0.0f ? opt.tieEpsilon : 0.0f;
    // 严格弱序（Task 1.2.1）：非有限值排在有限值之后；eps>0 时按量化桶排序、桶内按 index 打破平局。
    // 直接比较 score 差值（|a-b|<=eps 视为并列）会构成不可传递的比较环（A~B、B~C、A>C），
    // std::sort/std::partial_sort 在环上属未定义行为。
    const auto quantize = [eps](float score) -> long long {
        const double q = static_cast<double>(score) / static_cast<double>(eps);
        if (!std::isfinite(q)) {
            return q > 0.0 ? std::numeric_limits<long long>::max()
                           : std::numeric_limits<long long>::min();
        }
        if (q >= static_cast<double>(std::numeric_limits<long long>::max())) {
            return std::numeric_limits<long long>::max();
        }
        if (q <= static_cast<double>(std::numeric_limits<long long>::min())) {
            return std::numeric_limits<long long>::min();
        }
        return std::llround(q);
    };
    auto comp = [&](const FastHit& a, const FastHit& b) {
        const bool aFinite = std::isfinite(a.score);
        const bool bFinite = std::isfinite(b.score);
        if (aFinite != bFinite) return aFinite;
        if (!aFinite) return a.index < b.index;
        if (eps > 0.0f) {
            const long long qa = quantize(a.score);
            const long long qb = quantize(b.score);
            if (qa != qb) return qa > qb;
            return a.index < b.index;
        }
        if (a.score != b.score) return a.score > b.score;
        return a.index < b.index;
    };

    if (fastHits.size() > topK) {
        std::partial_sort(fastHits.begin(), fastHits.begin() + topK, fastHits.end(), comp);
        fastHits.resize(topK);
    } else {
        std::sort(fastHits.begin(), fastHits.end(), comp);
    }

    std::vector<FaceSearchHit> hits;
    hits.reserve(fastHits.size());
    for (const auto& fh : fastHits) {
        hits.push_back(FaceSearchHit{ids_[fh.index], fh.index, fh.score});
    }
    return hits;
}
