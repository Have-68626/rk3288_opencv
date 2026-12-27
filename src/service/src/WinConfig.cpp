#include "vf_service/WinConfig.h"
#include "vf_service/Platform.h"
#include "AccelerationContract.h"
#include "NativeLog.h"

#ifdef _WIN32
#include <windows.h>
#include <Shlwapi.h>
#pragma comment(lib, "Shlwapi.lib")
#endif

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <set>
#include <vector>

namespace vf_service {
namespace {

constexpr int kInferenceIntervalDefaultMs = 150;
constexpr int kInferenceIntervalMinMs = 80;
constexpr int kInferenceIntervalMaxMs = 500;

// FACE-ARCWIN-010 / FACE-CONFIG-017 的边界常量（kIdentifyThresholdMin/Max、kLogBudgetBytes、
// kLogMaxFileBytesCap）已提到 WinConfig.h：WinJsonConfig.cpp 的规范化告警文本也要用同一份数值，
// 就地复制会漂移（头文件内含推导与取舍说明）。

std::wstring readIniW(const std::filesystem::path& iniPath, const wchar_t* section, const wchar_t* key, const wchar_t* def) {
#ifdef _WIN32
    wchar_t out[32768];
    DWORD n = GetPrivateProfileStringW(section, key, def, out, static_cast<DWORD>(std::size(out)), iniPath.wstring().c_str());
    // 若 n == size-1，值可能被截断；日志记录以便排查
    if (n >= static_cast<DWORD>(std::size(out)) - 1) {
        // LOG_BYPASS_OK: readIniW 发生在任何 logger 初始化之前，stderr 是唯一可用通道；仅截断时告警。
        std::cerr << "WinConfig: readIniW 缓冲区可能不足, key=" << (key ? "" : "null")
                  << " n=" << n << " max=" << (std::size(out) - 1) << std::endl;
    }
    return std::wstring(out, out + n);
#else
    (void)iniPath;
    (void)section;
    (void)key;
    return def ? std::wstring(def) : L"";
#endif
}

int readIniInt(const std::filesystem::path& iniPath, const wchar_t* section, const wchar_t* key, int def) {
#ifdef _WIN32
    return static_cast<int>(GetPrivateProfileIntW(section, key, def, iniPath.wstring().c_str()));
#else
    (void)iniPath;
    (void)section;
    (void)key;
    return def;
#endif
}

bool readIniBool(const std::filesystem::path& iniPath, const wchar_t* section, const wchar_t* key, bool def) {
    return readIniInt(iniPath, section, key, def ? 1 : 0) != 0;
}

std::uint64_t readIniU64(const std::filesystem::path& iniPath, const wchar_t* section, const wchar_t* key, std::uint64_t def) {
    const std::wstring s = readIniW(iniPath, section, key, L"");
    if (s.empty()) return def;
    try {
        return static_cast<std::uint64_t>(std::stoull(s));
    } catch (...) {
        std::wcerr << L"WinConfig: readIniU64 解析失败 value='" << s << L"'" << std::endl;
        return def;
    }
}

double readIniDouble(const std::filesystem::path& iniPath, const wchar_t* section, const wchar_t* key, double def) {
    const std::wstring s = readIniW(iniPath, section, key, L"");
    if (s.empty()) return def;
    try {
        return std::stod(s);
    } catch (...) {
        std::wcerr << L"WinConfig: readIniDouble 解析失败 value='" << s << L"'" << std::endl;
        return def;
    }
}

std::filesystem::path toPath(const std::wstring& ws) {
    if (ws.empty()) return {};
    return std::filesystem::path(ws);
}

bool writeIniW(const std::filesystem::path& iniPath, const wchar_t* section, const wchar_t* key, const std::wstring& value) {
#ifdef _WIN32
    return WritePrivateProfileStringW(section, key, value.c_str(), iniPath.wstring().c_str()) == TRUE;
#else
    (void)iniPath;
    (void)section;
    (void)key;
    (void)value;
    return false;
#endif
}

std::wstring toWStringInt(std::int64_t v) {
    return std::to_wstring(v);
}

std::wstring toWStringDouble(double v) {
    wchar_t buf[64];
#ifdef _WIN32
    swprintf_s(buf, L"%.6f", v);
#else
    std::swprintf(buf, 64, L"%.6f", v);
#endif
    return buf;
}

}  // namespace

// ─── 共享工具函数实现 ──────────────────────────────────────────

std::wstring getEnvW(const wchar_t* name) {
#ifdef _WIN32
    wchar_t buf[32768];
    DWORD n = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return L"";
    return std::wstring(buf, buf + n);
#else
    // POSIX 环境变量是字节串；按 UTF-8 解释（与 D5：内部统一 UTF-8 一致）。
    if (!name) return L"";
    const std::string key = platform::utf8FromWide(name);
    const char* value = std::getenv(key.c_str());
    return value ? platform::wideFromUtf8(value) : L"";
#endif
}

std::string utf8FromWide(const std::wstring& ws) {
    return platform::utf8FromWide(ws);
}

std::wstring wideFromUtf8(const std::string& s) {
    return platform::wideFromUtf8(s);
}

std::wstring getEnvWFallback(const wchar_t* primary, const wchar_t* legacy) {
    std::wstring value = getEnvW(primary);
    if (!value.empty() || legacy == nullptr || legacy[0] == L'\0') return value;
    value = getEnvW(legacy);
    if (value.empty()) return value;
    static std::mutex mu;
    static std::set<std::wstring> warned;
    bool firstUse = false;
    {
        std::lock_guard<std::mutex> lock(mu);
        firstUse = warned.insert(legacy).second;
    }
    if (firstUse) {
        vflog::logWarn("Config", "getEnvWFallback",
                       "环境变量 " + utf8FromWide(legacy) + " 已弃用，请改用 " + utf8FromWide(primary));
    }
    return value;
}

std::string asciiLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string normalizeInferenceThrottleMode(std::string s) {
    s = asciiLower(std::move(s));
    if (s == "auto" || s == "manual" || s == "off") return s;
    return "auto";
}

int clampInferenceIntervalMs(int v) {
    return std::clamp(v, 80, 500);
}

double clampIdentifyThreshold(double v) {
    // 钳制到 [1, 64]：上界 64 见 kIdentifyThresholdMax 的推导；下界取 1.
    // 取舍登记（本批**刻意**选 1 而非 0）：选 0 会使「配置里写 0」被放行，但运行时 schema 的
    //   minimum 仍是 1 ⇒ 会造出「clamp 后仍不合法 ⇒ 启动校验被拒 ⇒ 配置被隔离」的死角，正是
    //   本函数要消灭的形态。要选 0 就必须同步把三方 minimum 放宽到 0，而 docs/ 侧不在本次改动
    //   射程内 ⇒ 保持与三方同值的 [1, 64]。
    // ⚠️ 射程订正（原注释此处曾称「既有 config.json 里 < 1 的值改动后改判为『钳到 1 并告警』，
    //   即放宽」——**不实**，本次修复按 WinJsonConfig.cpp 的 normalizeRecognitionKeys 内那两句注释
    //   （「只处理『超过物理上界』的值 ⇒ 不放宽下界的既有拒绝语义」）的正确表述改写）：钳制只在下界
    //   被打到时才生效，而 JSON 侧的调用判据是 `thr->n > kIdentifyThresholdMax`，**不覆盖 `< 1`**
    //   ⇒ `< 1` 的值在此**不被钳**，仍交回 schema 的 `minimum: 1.0` 判**拒** ⇒ 启动期仍是
    //   「拒绝 + 隔离坏配置 + 以默认值启动」，**不是**「钳到 1 并告警」。越界值被钳的只有 `> 64`
    //   这一侧（从「被接受」改判为「钳到 64 并告警」，属不让既有配置失效的收紧方向）。
    //   唯一会在 `< 1` 时真的钳到 1 的入口是 **INI 读入**（loadConfigFromIniOrDefault /
    //   saveConfigToIni 无条件调用本函数），那条路径不经过运行时 schema。
    return std::clamp(v, kIdentifyThresholdMin, kIdentifyThresholdMax);
}

std::uint64_t clampLogMaxFileBytes(std::uint64_t v) {
    // 只压上界（不抬到 1024）：下界属既有 schema 契约，放宽会改变「既有非法配置被拒」的语义。
    // 上界 = 单份文件集均分额的一半（kLogPerSetBudgetBytes / 2 = 67108864），见 kLogMaxFileBytesCap 的推导。
    return std::min(v, kLogMaxFileBytesCap);
}

int clampLogMaxRollFiles(std::uint64_t maxFileBytes, int v) {
    // 按**单份均分额**反推上界：maxFileBytes × (maxRollFiles + 1) ≤ kLogPerSetBudgetBytes
    //   ⇒ maxRollFiles ≤ 均分额 / maxFileBytes − 1（无符号整数除法即下取整）。
    // ⚠️ 分子必须用**钳后**的 maxFileBytes：用原值会算出比真实上界更小的值（例：原值 1 GiB 时
    //    均分额/原值 = 134217728/1073741824 = 0 ⇒ 上界退化为 1，钳不住均分额；这正是 maxFileBytes
    //    也要钳的原因）。
    const std::uint64_t effective = clampLogMaxFileBytes(maxFileBytes);
    const std::uint64_t ratio = (effective == 0) ? 1 : (kLogPerSetBudgetBytes / effective);
    // effective ≤ kLogMaxFileBytesCap = 均分额/2 ⇒ ratio ≥ 2 ⇒ cap ≥ 1，恒不与 schema 的 minimum 1 冲突。
    const int cap = static_cast<int>(ratio > 1 ? ratio - 1 : 1);
    // 只压上界（不抬到 1）：同上，下界属既有 schema 契约。
    return std::min(v, cap);
}

bool checkConfigPath(const std::filesystem::path& p, PathPolicy pol, std::string& reasonOut) {
    reasonOut.clear();
    // 空串 = 「未设置」，由调用方的默认值兜底，不属于本校验射程。
    if (p.empty()) return true;

    // ① 逐**段**判 `..`：必须走 path 的段级迭代，不能用字符串子串匹配——`a/../b`（及其反斜杠形态）、
    //    盘符相对形式 `C:foo`（既非 is_absolute 也无前导分隔符）都会被单纯的前后缀匹配漏判；
    //    段级迭代同时覆盖正/反斜杠两种分隔符（Windows 上 std::filesystem 二者皆识别）。
    for (const auto& seg : p) {
        if (seg == std::filesystem::path(L"..")) {
            reasonOut = std::string((pol == PathPolicy::Strict) ? "拒绝" : "告警") +
                        "：路径含 `..` 段（可越出预期目录）: " + p.string();
            return false;
        }
    }

    // ② 绝对路径：**刻意不判违规**——这就是本次选定的逃生口。
    //    硬约束（用户明确要求）：本机官方用法就是绝对路径（CLAUDE.md 记录的
    //      `D:\ProgramData\NCNN\...`），且默认配置本身由 resolvePathFromExeDir 落成绝对路径、
    //      PUT 全量回写既有配置（tests/win/test_win_json_config.cpp 的 roundtrip 用例即此形态）
    //      必然携带绝对路径 ⇒ 任一档若把绝对路径判为违规，既有合法部署会立刻被 PUT 400 拒绝或被
    //      误报，属迁移破坏。故 Strict 与 Warn 在**判据上完全相同**（这就是头文件里那句
    //      「两档判据相同」的落地形态），差别只在调用方处置（拒绝 vs 告警）。
    //    ⚠️ 如实登记（残留）：这意味着「写型字段用绝对路径」在本批**没有**任何约束力。
    //      要真正约束需引入「可写根白名单」——AppConfig 当前没有该字段，而该字段与配套判据的落点都在
    //      WinJsonConfig.h / AppConfig（不在本批允许改动的文件清单内）⇒ 本批不实现，登记为后续项，
    //      勿把本函数误读为「已禁绝对路径」。
    //    ⚠️ 如实登记（残留 · **UNC / 网络路径同样放行**，此前漏登记）：`\\host\share\...`（UNC）与
    //      `\\?\UNC\host\share\...` 这类**网络路径**在 Windows 上 `is_absolute()` **为真**、且
    //      **不含 `..` 段** ⇒ 本函数在 **Strict 与 Warn 两档都放行**（判据只有 ① 的 `..` 段 ⇒ 网络
    //      路径连**告警**都不会产生，warnUnsafeConfigPaths 只在返回 false 时才记警告）。
    //      `resolvePathFromExeDir` 对绝对路径原样返回（**不判是否本地卷**），运行时 schema 对
    //      `log.logDir` 只要求 `type: string`（**无 `pattern`**，与 docs/windows-web-spa/config.schema.json
    //      同形）⇒ 没有第二道闸门。
    //      后果类别（写型字段，以 `log.logDir` 为例；S4-SEC 独立推演）：
    //      · 越界**写**面不限于本机：`StructuredLogger` / `EventLogger` 的 open 都会对该目录调
    //        `create_directories`（见 StructuredLogger::open 与 EventLogger::open）⇒ 先触发
    //        **向远端主机的 SMB 认证**（NTLM 凭据泄漏面），随后把**含明文 `person_id`** 的日志
    //        写到远端共享；
    //      · 该值可由**本机任意进程**经 `PUT /api/v1/settings` 写入：本函数在 PUT 侧虽为
    //        `PathPolicy::Strict`，但对网络路径不判违规；而 HTTP 层默认**无 token**
    //        （`authToken_` 取自环境变量 `RK_WCFR_HTTP_AUTH_TOKEN`，为空即全匿名放行）⇒ 无兜底。
    //      与 ③ 的两类并列，属**此前未登记**的同形绕过；真正的修法同为「可写根白名单」
    //      （需附「必须是本地卷」判据）。**不在本批**：只如实登记，不改行为。

    // ③ 判据射程（如实登记，勿高估本函数的强度）：本函数**只拦字面 `..` 段**，且只拦这一种形态。
    //    · 等价形态**一律放行**：分量带尾随空格 / 尾随点的 `".. \\evil"`（Win32 路径解析会忽略
    //      尾随空格与点 ⇒ 它实际仍指向父目录）、经 junction / 符号链接中转到目标目录之外的相对
    //      路径（该字符串自身不含 `..` 段）、以及 **UNC / 网络路径**（绝对路径形态，见上方 ② 末的
    //      残留登记）。
    //    · 本函数**不**做 realpath / 词法规范化，也不判「拼接 exeDir 后是否越界」⇒ 它**不声称已
    //      收窄写型字段的越界写面**。当前真正的约束只有上方的绝对路径逃生口登记（绝对路径与 UNC
    //      网络路径都**不**判违规）+ 缺失的可写根白名单；本函数的价值是「可见化 + 拦住最粗的一类
    //      越界写法」。
    return true;
}

// ─── 路径解析 ─────────────────────────────────────────────────

std::filesystem::path getExeDir() {
    return platform::executableDir();
}

std::filesystem::path resolvePathFromExeDir(const std::filesystem::path& p) {
    if (p.empty()) return p;
    if (p.is_absolute()) return p;
    return getExeDir() / p;
}

// ─── B8（便携包 P1-1）：双根解析原语 ─────────────────────────
// 系统模式（portableMode=false）一律回落 resolvePathFromExeDir，保证既有行为逐字不变。

std::filesystem::path resolveReadOnlyAssetPath(const ServicePathRoots& roots, const std::filesystem::path& p) {
    if (p.empty()) return p;
    if (!roots.portableMode) return resolvePathFromExeDir(p);
    // 便携模式：相对路径按 exeDir 解析；结果做词法规范化，避免内存路径长期携带 `.`/`..` 段。
    if (p.is_absolute()) return p.lexically_normal();
    const auto base = roots.exeDir.empty() ? getExeDir() : roots.exeDir;
    return (base / p).lexically_normal();
}

std::filesystem::path resolveWritableStatePath(const ServicePathRoots& roots, const std::filesystem::path& p) {
    if (p.empty()) return p;
    if (!roots.portableMode) return resolvePathFromExeDir(p);
    // 便携模式：相对路径按 dataDir 解析（dataDir 空回退 <exeDir>/data，相对 dataDir 按 exeDir 解析）；
    // 结果做词法规范化，避免内存路径携带 `.`/`..` 段。
    if (p.is_absolute()) return p.lexically_normal();
    const auto exeBase = roots.exeDir.empty() ? getExeDir() : roots.exeDir;
    std::filesystem::path dataBase = roots.dataDir;
    if (dataBase.empty()) {
        dataBase = exeBase / L"data";
    } else if (dataBase.is_relative()) {
        dataBase = exeBase / dataBase;
    }
    return (dataBase / p).lexically_normal();
}

std::filesystem::path resolvePortableDnnDefaultPath(const std::filesystem::path& exeDir, const wchar_t* fileName) {
    const auto base = exeDir.empty() ? getExeDir() : exeDir;
    const std::filesystem::path preferred = base / L"models" / fileName;
    std::error_code ec;
    if (std::filesystem::exists(preferred, ec)) return preferred;
    ec.clear();
    const std::filesystem::path compat = base / L"storage" / L"models" / fileName;
    if (std::filesystem::exists(compat, ec)) return compat;
    // 两者皆不存在：返回优先位置（便于用户按 <exeDir>/models/ 放置模型）。
    return preferred;
}

namespace {

bool pathComponentEquals(const std::filesystem::path& a, const std::filesystem::path& b) {
#ifdef _WIN32
    // Windows 路径大小写不敏感：统一为 `/` 分隔的泛型形式后做序数式大小写不敏感比较
    // （覆盖正/反斜杠写法差异与非 ASCII 大小写折叠），避免因写法不同被迫回退绝对路径。
    const std::wstring aw = a.generic_wstring();
    const std::wstring bw = b.generic_wstring();
    constexpr std::size_t kMaxOrdinalChars = 0x7fffffff;
    if (aw.size() > kMaxOrdinalChars || bw.size() > kMaxOrdinalChars) return false;
    return CompareStringOrdinal(aw.data(), static_cast<int>(aw.size()), bw.data(), static_cast<int>(bw.size()),
                                TRUE) == CSTR_EQUAL;
#else
    return a.generic_string() == b.generic_string();
#endif
}

bool isParentOrSuspiciousComponent(const std::filesystem::path& seg) {
    if (seg.empty()) return false;
#ifdef _WIN32
    // N2：Win32 会忽略分量尾随空格与点（`".. "`/`".. ."` 实际等同 `".."`）⇒ 先剔除尾随空格/点再判父目录引用；
    // 含尾随点/空格或首尾空白的可疑分量一律保守拒绝（返回 true）。POSIX 保持既有精确 `..` 语义。
    const std::wstring s = seg.wstring();
    if (s.empty()) return false;
    if (s.front() == L' ' || s.front() == L'\t' || s.front() == L'\r' || s.back() == L' ' || s.back() == L'\t' ||
        s.back() == L'\r') {
        return true;
    }
    std::wstring trimmed = s;
    while (!trimmed.empty() && (trimmed.back() == L' ' || trimmed.back() == L'.')) trimmed.pop_back();
    if (trimmed != s) return true;  // 含尾随点/空格（含 "."、".. ." 等）：保守拒绝
    return s == L"..";
#else
    return seg == std::filesystem::path("..");
#endif
}

bool hasParentRefComponent(const std::filesystem::path& p) {
    for (const auto& seg : p) {
        if (isParentOrSuspiciousComponent(seg)) return true;
    }
    return false;
}

std::vector<std::filesystem::path> pathComponentsNoEmpty(const std::filesystem::path& p) {
    std::vector<std::filesystem::path> out;
    for (const auto& seg : p) {
        if (!seg.empty()) out.push_back(seg);
    }
    return out;
}

}  // namespace

std::optional<std::filesystem::path> makePathRelativeToRoot(const std::filesystem::path& p,
                                                            const std::filesystem::path& root) {
    if (p.empty()) return std::nullopt;
    if (p.is_relative()) {
        // 已是相对路径：仅当各分量均非父目录引用/可疑写法（Windows 尾随空格或点、首尾空白）时按契约保留
        // 相对形式落盘；否则返回 nullopt（调用方按原值落盘，不把它当成根内相对路径）。
        if (hasParentRefComponent(p)) return std::nullopt;
        const auto norm = p.lexically_normal();
        // 跳过分量迭代中的空分量（尾分隔符产物），保证返回路径无尾分隔符歧义。
        std::filesystem::path cleaned;
        for (const auto& seg : pathComponentsNoEmpty(norm)) cleaned /= seg;
        if (cleaned.empty()) return std::nullopt;
        return cleaned;
    }
    if (root.empty() || !root.is_absolute()) return std::nullopt;

    // I1：必须先做词法规范化再比较——`<root>/./x` 归一到根内；`<root>/../x` 归一后前缀不再匹配 ⇒ 拒绝，
    // 防止越出根的绝对路径被误改成 `../x` 相对路径落盘（目录搬移后静默指向其它文件）。
    const auto normP = p.lexically_normal();
    const auto normRoot = root.lexically_normal();
    if (!normP.is_absolute() || normRoot.empty()) return std::nullopt;

    // 逐段前缀比较（不能用字符串前缀：需在段边界上匹配，避免 /a/bc 误判位于 /a/b 内）；
    // 跳过尾分隔符产生的空分量，使 p 与 root 等价（不论尾分隔符/大小写/正反斜杠写法差异）稳定判等。
    const auto rootParts = pathComponentsNoEmpty(normRoot);
    const auto pathParts = pathComponentsNoEmpty(normP);
    if (rootParts.empty() || pathParts.size() < rootParts.size()) return std::nullopt;
    for (std::size_t i = 0; i < rootParts.size(); ++i) {
        if (!pathComponentEquals(rootParts[i], pathParts[i])) return std::nullopt;
    }
    std::filesystem::path rel;
    for (std::size_t i = rootParts.size(); i < pathParts.size(); ++i) {
        if (isParentOrSuspiciousComponent(pathParts[i])) return std::nullopt;  // 防御：越界或 Win32 可疑分量
        rel /= pathParts[i];
    }
    // N3：p 与 root 等价（含 p==root 或仅写法/尾分隔符差异）固定返回 "."（generic_string 恒为 "."，
    // 不带尾分隔符歧义）；落盘 "." 后重载由 resolve*Path 的 lexically_normal() 规范化回 root 自身。
    if (rel.empty()) return std::filesystem::path(L".");
    return rel;
}

bool checkPortableWritablePath(const std::filesystem::path& p,
                               const std::filesystem::path& dataDir,
                               std::string& reasonOut) {
    reasonOut.clear();
    if (p.empty()) return true;
    if (p.is_relative()) {
        if (p.has_root_name() || hasParentRefComponent(p)) {
            reasonOut = "便携模式写型路径含父目录引用/可疑分量: " + p.string();
            return false;
        }
        return true;
    }
    if (dataDir.empty() || !dataDir.is_absolute()) {
        reasonOut = "便携模式数据根无效: " + dataDir.string();
        return false;
    }
    if (!makePathRelativeToRoot(p, dataDir).has_value()) {
        reasonOut = "便携模式写型路径必须位于数据根内: " + p.string();
        return false;
    }
    return true;
}

std::filesystem::path resolveAssistantDataDir(const ServicePathRoots& roots, const std::filesystem::path& configPath) {
    if (roots.portableMode) {
        // 便携：固定 <dataDir>/assistant；相对 dataDir 按 exeDir 解析，空 dataDir 回退 <exeDir>/data
        // （与 resolveWritableStatePath 同一口径）。
        const auto exeBase = roots.exeDir.empty() ? getExeDir() : roots.exeDir;
        std::filesystem::path dataDir = roots.dataDir;
        // 注意：空 path 的 is_relative() 为 true，必须先判空再判相对，否则空 dataDir 会被误解析为 exeDir。
        if (dataDir.empty()) {
            dataDir = exeBase / L"data";
        } else if (dataDir.is_relative()) {
            dataDir = exeBase / dataDir;
        }
        return (dataDir / L"assistant").lexically_normal();
    }
    // 系统模式：沿用配置所在目录（与 B8 前逐字一致）；配置无父目录时回落 cwd。
    const auto parent = configPath.parent_path();
    return parent.empty() ? std::filesystem::current_path() : parent;
}

AppConfig loadConfigFromIniOrDefault(AppConfig* envFreeOut, const ServicePathRoots* roots) {
    AppConfig cfg;

    // B8：roots 为空/系统模式时 pr.portableMode=false，下方解析与旧实现对逐字相同。
    ServicePathRoots pr;
    if (roots != nullptr) pr = *roots;
    const bool portable = pr.portableMode;

    std::filesystem::path iniPath = L"config/windows_camera_face_recognition.ini";
    const std::wstring envPath = getEnvWFallback(L"VF_SERVICE_CONFIG", L"RK_WCFR_CONFIG");
    if (!envPath.empty()) iniPath = envPath;

    cfg.configPath = resolveReadOnlyAssetPath(pr, iniPath);

    cfg.camera.preferredDeviceId = readIniW(cfg.configPath, L"camera", L"preferred_device_id", L"");
    cfg.camera.width = readIniInt(cfg.configPath, L"camera", L"width", cfg.camera.width);
    cfg.camera.height = readIniInt(cfg.configPath, L"camera", L"height", cfg.camera.height);
    cfg.camera.fps = readIniInt(cfg.configPath, L"camera", L"fps", cfg.camera.fps);

    cfg.recognition.cascadePath = resolveReadOnlyAssetPath(pr, toPath(readIniW(cfg.configPath, L"recognition", L"cascade_path", L"assets/lbpcascade_frontalface.xml")));
    cfg.recognition.databasePath = resolveWritableStatePath(pr, toPath(readIniW(cfg.configPath, L"recognition", L"database_path", L"storage/win_face_db.yml")));
    cfg.recognition.arcFaceModelPath = resolveReadOnlyAssetPath(pr, toPath(readIniW(cfg.configPath, L"recognition", L"arcface_model_path", L"models/arcface_w600k_r50.onnx")));
    cfg.recognition.minFaceSizePx = readIniInt(cfg.configPath, L"recognition", L"min_face_size_px", cfg.recognition.minFaceSizePx);
    // INI 读入点（FACE-ARCWIN-010）：钳到 [1, 64] 的物理合法区间后再进 cfg。
    //   处置理由：INI 路径**不**经过运行时 schema 校验（它只在 JSON 侧生效），若在此放行越界值，
    //   cfg 会带着越界阈值被 RuntimeBootstrap 注入 LBPH 识别器（阈值 > 64 ⇒ 判定恒真、形同虚设）。
    //   与 clampInferenceIntervalMs 在本函数内的既有先例同形态：读入即钳，只钳不拒。
    cfg.recognition.identifyThreshold = clampIdentifyThreshold(
        readIniDouble(cfg.configPath, L"recognition", L"identify_threshold", cfg.recognition.identifyThreshold));
    // ArcFace 专用阈值（余弦相似度，FACE-ARCWIN-006/007）：独立键，缺省保留结构体默认 0.45。
    cfg.recognition.identifyThresholdArcFace = readIniDouble(cfg.configPath, L"recognition", L"identify_threshold_arcface", cfg.recognition.identifyThresholdArcFace);
    cfg.recognition.enrollSamples = readIniInt(cfg.configPath, L"recognition", L"enroll_samples", cfg.recognition.enrollSamples);
    // ArcFace 节点名（FACE-ARCWIN-001）：键缺省为空串 ⇒ 自动（OpenCV 默认输入 / 首个输出）。
    cfg.recognition.arcFaceInputName = utf8FromWide(readIniW(cfg.configPath, L"recognition", L"arcface_input_name", L""));
    cfg.recognition.arcFaceOutputName = utf8FromWide(readIniW(cfg.configPath, L"recognition", L"arcface_output_name", L""));

    cfg.inference.throttleMode =
        normalizeInferenceThrottleMode(utf8FromWide(readIniW(cfg.configPath, L"inference", L"throttle_mode", L"auto")));
    cfg.inference.intervalMs =
        clampInferenceIntervalMs(readIniInt(cfg.configPath, L"inference", L"interval_ms", kInferenceIntervalDefaultMs));

    cfg.dnn.enable = readIniBool(cfg.configPath, L"dnn", L"enable", cfg.dnn.enable);
    {
        // A18：dnn 两路径此处**只读 INI**（不再内联套用 env）——env 覆盖统一移到函数末尾，
        //   以使中途可取到「套用 env 之前」的 env-free 来源快照。
        // B8：便携模式默认优先 <exeDir>/models/ 并兼容 <exeDir>/storage/models/（见 resolvePortableDnnDefaultPath）。
        const std::wstring mpDefault = portable ? L"" : L"storage/models/opencv_face_detector_uint8.pb";
        const std::wstring cpDefault = portable ? L"" : L"storage/models/opencv_face_detector.pbtxt";
        const std::wstring mpW = readIniW(cfg.configPath, L"dnn", L"model_path", mpDefault.c_str());
        const std::wstring cpW = readIniW(cfg.configPath, L"dnn", L"config_path", cpDefault.c_str());
        std::filesystem::path mp;
        std::filesystem::path cp;
        if (portable && mpW.empty()) {
            mp = resolvePortableDnnDefaultPath(pr.exeDir, L"opencv_face_detector_uint8.pb");
        } else {
            mp = resolveReadOnlyAssetPath(pr, toPath(mpW.empty() ? L"storage/models/opencv_face_detector_uint8.pb" : mpW));
        }
        if (portable && cpW.empty()) {
            cp = resolvePortableDnnDefaultPath(pr.exeDir, L"opencv_face_detector.pbtxt");
        } else {
            cp = resolveReadOnlyAssetPath(pr, toPath(cpW.empty() ? L"storage/models/opencv_face_detector.pbtxt" : cpW));
        }
        cfg.dnn.modelPath = mp;
        cfg.dnn.configPath = cp;
    }
    cfg.dnn.inputWidth = readIniInt(cfg.configPath, L"dnn", L"input_width", cfg.dnn.inputWidth);
    cfg.dnn.inputHeight = readIniInt(cfg.configPath, L"dnn", L"input_height", cfg.dnn.inputHeight);
    cfg.dnn.scale = readIniDouble(cfg.configPath, L"dnn", L"scale", cfg.dnn.scale);
    cfg.dnn.meanB = readIniInt(cfg.configPath, L"dnn", L"mean_b", cfg.dnn.meanB);
    cfg.dnn.meanG = readIniInt(cfg.configPath, L"dnn", L"mean_g", cfg.dnn.meanG);
    cfg.dnn.meanR = readIniInt(cfg.configPath, L"dnn", L"mean_r", cfg.dnn.meanR);
    cfg.dnn.swapRB = readIniBool(cfg.configPath, L"dnn", L"swap_rb", cfg.dnn.swapRB);
    cfg.dnn.confThreshold = readIniDouble(cfg.configPath, L"dnn", L"conf_threshold", cfg.dnn.confThreshold);
    cfg.dnn.backend = readIniInt(cfg.configPath, L"dnn", L"backend", cfg.dnn.backend);
    cfg.dnn.target = readIniInt(cfg.configPath, L"dnn", L"target", cfg.dnn.target);

    cfg.http.enable = readIniBool(cfg.configPath, L"http", L"enable", cfg.http.enable);
    cfg.http.port = readIniInt(cfg.configPath, L"http", L"port", cfg.http.port);
    // A18：http 端口的 env 覆盖移到函数末尾（见末尾统一覆盖块）。

    cfg.poster.enable = readIniBool(cfg.configPath, L"poster", L"enable", cfg.poster.enable);
    cfg.poster.postUrl = utf8FromWide(readIniW(cfg.configPath, L"poster", L"post_url", L""));
    cfg.poster.throttleMs = readIniInt(cfg.configPath, L"poster", L"throttle_ms", cfg.poster.throttleMs);
    cfg.poster.backoffMinMs = readIniInt(cfg.configPath, L"poster", L"backoff_min_ms", cfg.poster.backoffMinMs);
    cfg.poster.backoffMaxMs = readIniInt(cfg.configPath, L"poster", L"backoff_max_ms", cfg.poster.backoffMaxMs);
    // A18：postUrl 的 env 覆盖移到函数末尾（见末尾统一覆盖块）。

    cfg.log.logDir = resolveWritableStatePath(pr, toPath(readIniW(cfg.configPath, L"log", L"log_dir", L"storage/win_logs")));
    // INI 读入点（FACE-CONFIG-017）：先钳 maxFileBytes，再用**钳后值**反推 maxRollFiles 的上界
    //   （传原值会算出偏小的上界，见 clampLogMaxRollFiles 内注释）。同 identifyThreshold 处同源的「读入即钳」。
    cfg.log.maxFileBytes = clampLogMaxFileBytes(readIniU64(cfg.configPath, L"log", L"max_file_bytes", cfg.log.maxFileBytes));
    cfg.log.maxRollFiles = clampLogMaxRollFiles(cfg.log.maxFileBytes,
                                                readIniInt(cfg.configPath, L"log", L"max_roll_files", cfg.log.maxRollFiles));

    cfg.ui.windowWidth = readIniInt(cfg.configPath, L"ui", L"window_width", cfg.ui.windowWidth);
    cfg.ui.windowHeight = readIniInt(cfg.configPath, L"ui", L"window_height", cfg.ui.windowHeight);
    cfg.ui.previewScaleMode = readIniInt(cfg.configPath, L"ui", L"preview_scale_mode", cfg.ui.previewScaleMode);

    cfg.display.outputIndex = readIniInt(cfg.configPath, L"display", L"output_index", cfg.display.outputIndex);
    cfg.display.width = readIniInt(cfg.configPath, L"display", L"width", cfg.display.width);
    cfg.display.height = readIniInt(cfg.configPath, L"display", L"height", cfg.display.height);
    cfg.display.refreshNumerator = static_cast<std::uint32_t>(readIniInt(cfg.configPath, L"display", L"refresh_numerator", static_cast<int>(cfg.display.refreshNumerator)));
    cfg.display.refreshDenominator = static_cast<std::uint32_t>(readIniInt(cfg.configPath, L"display", L"refresh_denominator", static_cast<int>(cfg.display.refreshDenominator)));
    if (cfg.display.refreshDenominator == 0) cfg.display.refreshDenominator = 1;

    cfg.display.vsync = readIniBool(cfg.configPath, L"display", L"vsync", cfg.display.vsync);
    cfg.display.swapchainBuffers = readIniInt(cfg.configPath, L"display", L"swapchain_buffers", cfg.display.swapchainBuffers);
    cfg.display.fullscreen = readIniBool(cfg.configPath, L"display", L"fullscreen", cfg.display.fullscreen);
    cfg.display.allowSystemModeSwitch = readIniBool(cfg.configPath, L"display", L"allow_system_mode_switch", cfg.display.allowSystemModeSwitch);

    cfg.display.enableSRGB = readIniBool(cfg.configPath, L"display", L"enable_srgb", cfg.display.enableSRGB);
    cfg.display.gamma = readIniDouble(cfg.configPath, L"display", L"gamma", cfg.display.gamma);
    cfg.display.colorTempK = readIniInt(cfg.configPath, L"display", L"color_temp_k", cfg.display.colorTempK);

    cfg.display.aaSamples = readIniInt(cfg.configPath, L"display", L"aa_samples", cfg.display.aaSamples);
    cfg.display.anisoLevel = readIniInt(cfg.configPath, L"display", L"aniso_level", cfg.display.anisoLevel);

    cfg.acceleration.enableOpenCL = readIniBool(cfg.configPath, L"acceleration", L"enable_opencl", cfg.acceleration.enableOpenCL);
    cfg.acceleration.enableLibyuv = readIniBool(cfg.configPath, L"acceleration", L"enable_libyuv", cfg.acceleration.enableLibyuv);
    cfg.acceleration.enableMpp = readIniBool(cfg.configPath, L"acceleration", L"enable_mpp", cfg.acceleration.enableMpp);
    cfg.acceleration.enableQualcomm = readIniBool(cfg.configPath, L"acceleration", L"enable_qualcomm", cfg.acceleration.enableQualcomm);

    const auto profileDir = readIniW(cfg.configPath, L"model", L"face_profile_dir", L"");
    cfg.model.faceProfileDir = profileDir.empty() ? std::filesystem::path{} : resolveReadOnlyAssetPath(pr, profileDir);
    cfg.model.detection = utf8FromWide(readIniW(cfg.configPath, L"model", L"detection", wideFromUtf8(cfg.model.detection).c_str()));
    cfg.model.recognition = utf8FromWide(readIniW(cfg.configPath, L"model", L"recognition", wideFromUtf8(cfg.model.recognition).c_str()));
    cfg.model.backend = vf_accel::normalizeBackendName(
        utf8FromWide(readIniW(cfg.configPath, L"model", L"backend", wideFromUtf8(cfg.model.backend).c_str())),
        cfg.model.backend);
    cfg.model.detectorBackend = vf_accel::normalizeBackendName(
        utf8FromWide(readIniW(cfg.configPath, L"model", L"detector_backend", wideFromUtf8(cfg.model.backend).c_str())),
        cfg.model.backend);
    cfg.model.recognitionBackend = vf_accel::normalizeBackendName(
        utf8FromWide(readIniW(cfg.configPath, L"model", L"recognition_backend", wideFromUtf8(cfg.model.backend).c_str())),
        cfg.model.backend);
    cfg.model.autoFallback = readIniBool(cfg.configPath, L"model", L"auto_fallback", cfg.model.autoFallback);
    cfg.model.int8Enabled = readIniBool(cfg.configPath, L"model", L"int8_enabled", cfg.model.int8Enabled);

    // A18 ★来源快照：在套用下方 RK_WCFR_* **取值覆盖之前**，把此时（纯由 INI + 默认值 + 路径解析而得、
    //   未受任何取值覆盖影响）的 cfg 留存一份到 envFreeOut。落盘侧（WinJsonConfigStore::initialize 的
    //   INI 首装/回落分支）一律用该 env-free 快照序列化，故环境覆盖值不会被静默烤进 config.json；
    //   返回的运行 cfg 仍是 env-applied（load 时 env 照旧重放）。
    //   注：RK_WCFR_CONFIG 是**来源选择**（决定读哪个 INI），非取值覆盖 ⇒ 上面已生效、对快照与运行值同源。
    if (envFreeOut) *envFreeOut = cfg;

    // ── RK_WCFR_* 取值覆盖（唯一取值点；只改写返回的 cfg，不动上面的 env-free 快照）──
    {
        const std::wstring envModel = getEnvWFallback(L"VF_SERVICE_DNN_MODEL", L"RK_WCFR_DNN_MODEL");
        const std::wstring envConfig = getEnvWFallback(L"VF_SERVICE_DNN_CONFIG", L"RK_WCFR_DNN_CONFIG");
        if (!envModel.empty()) cfg.dnn.modelPath = resolveReadOnlyAssetPath(pr, std::filesystem::path(envModel));
        if (!envConfig.empty()) cfg.dnn.configPath = resolveReadOnlyAssetPath(pr, std::filesystem::path(envConfig));

        const std::wstring envPort = getEnvWFallback(L"VF_SERVICE_HTTP_PORT", L"RK_WCFR_HTTP_PORT");
        if (!envPort.empty()) {
            try {
                const int p = std::stoi(envPort);
                if (p >= 1 && p <= 65535) cfg.http.port = p;
            } catch (...) {
            }
        }

        const std::wstring envUrl = getEnvWFallback(L"VF_SERVICE_POST_URL", L"RK_WCFR_POST_URL");
        if (!envUrl.empty()) cfg.poster.postUrl = utf8FromWide(envUrl);
    }

    return cfg;
}

bool saveConfigToIni(const AppConfig& cfg) {
    if (cfg.configPath.empty()) return false;
    bool ok = true;

    ok = writeIniW(cfg.configPath, L"camera", L"preferred_device_id", cfg.camera.preferredDeviceId) && ok;
    ok = writeIniW(cfg.configPath, L"camera", L"width", toWStringInt(cfg.camera.width)) && ok;
    ok = writeIniW(cfg.configPath, L"camera", L"height", toWStringInt(cfg.camera.height)) && ok;
    ok = writeIniW(cfg.configPath, L"camera", L"fps", toWStringInt(cfg.camera.fps)) && ok;

    ok = writeIniW(cfg.configPath, L"recognition", L"cascade_path", cfg.recognition.cascadePath.wstring()) && ok;
    ok = writeIniW(cfg.configPath, L"recognition", L"database_path", cfg.recognition.databasePath.wstring()) && ok;
    ok = writeIniW(cfg.configPath, L"recognition", L"arcface_model_path", cfg.recognition.arcFaceModelPath.wstring()) && ok;
    ok = writeIniW(cfg.configPath, L"recognition", L"min_face_size_px", toWStringInt(cfg.recognition.minFaceSizePx)) && ok;
    // INI 写回点（FACE-ARCWIN-010）：与下方 interval_ms 的写回先例一致——写盘前再钳一次，
    //   使「磁盘上的 INI 值」与「内存 cfg 的合法区间」不会因调用方直接改 cfg 而漂移（钳是幂等的）。
    ok = writeIniW(cfg.configPath, L"recognition", L"identify_threshold", toWStringDouble(clampIdentifyThreshold(cfg.recognition.identifyThreshold))) && ok;
    ok = writeIniW(cfg.configPath, L"recognition", L"identify_threshold_arcface", toWStringDouble(cfg.recognition.identifyThresholdArcFace)) && ok;
    ok = writeIniW(cfg.configPath, L"recognition", L"enroll_samples", toWStringInt(cfg.recognition.enrollSamples)) && ok;
    ok = writeIniW(cfg.configPath, L"recognition", L"arcface_input_name", wideFromUtf8(cfg.recognition.arcFaceInputName)) && ok;
    ok = writeIniW(cfg.configPath, L"recognition", L"arcface_output_name", wideFromUtf8(cfg.recognition.arcFaceOutputName)) && ok;

    ok = writeIniW(cfg.configPath, L"inference", L"throttle_mode", wideFromUtf8(normalizeInferenceThrottleMode(cfg.inference.throttleMode))) && ok;
    ok = writeIniW(cfg.configPath, L"inference", L"interval_ms", toWStringInt(clampInferenceIntervalMs(cfg.inference.intervalMs))) && ok;

    ok = writeIniW(cfg.configPath, L"dnn", L"enable", toWStringInt(cfg.dnn.enable ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"model_path", cfg.dnn.modelPath.wstring()) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"config_path", cfg.dnn.configPath.wstring()) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"input_width", toWStringInt(cfg.dnn.inputWidth)) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"input_height", toWStringInt(cfg.dnn.inputHeight)) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"scale", toWStringDouble(cfg.dnn.scale)) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"mean_b", toWStringInt(cfg.dnn.meanB)) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"mean_g", toWStringInt(cfg.dnn.meanG)) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"mean_r", toWStringInt(cfg.dnn.meanR)) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"swap_rb", toWStringInt(cfg.dnn.swapRB ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"conf_threshold", toWStringDouble(cfg.dnn.confThreshold)) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"backend", toWStringInt(cfg.dnn.backend)) && ok;
    ok = writeIniW(cfg.configPath, L"dnn", L"target", toWStringInt(cfg.dnn.target)) && ok;

    ok = writeIniW(cfg.configPath, L"http", L"enable", toWStringInt(cfg.http.enable ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"http", L"port", toWStringInt(cfg.http.port)) && ok;

    ok = writeIniW(cfg.configPath, L"poster", L"enable", toWStringInt(cfg.poster.enable ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"poster", L"post_url", wideFromUtf8(cfg.poster.postUrl)) && ok;
    ok = writeIniW(cfg.configPath, L"poster", L"throttle_ms", toWStringInt(cfg.poster.throttleMs)) && ok;
    ok = writeIniW(cfg.configPath, L"poster", L"backoff_min_ms", toWStringInt(cfg.poster.backoffMinMs)) && ok;
    ok = writeIniW(cfg.configPath, L"poster", L"backoff_max_ms", toWStringInt(cfg.poster.backoffMaxMs)) && ok;

    ok = writeIniW(cfg.configPath, L"log", L"log_dir", cfg.log.logDir.wstring()) && ok;
    // INI 写回点（FACE-CONFIG-017）：同读入点的形态——先钳 maxFileBytes，再用**钳后值**反推
    //   maxRollFiles 上界，保证写盘产物满足总预算的**单份均分额**（⇔ 单份落盘量 ≤ 总预算；
    //   钳幂等，重复写不会持续变化）。
    {
        const std::uint64_t iniMaxFileBytes = clampLogMaxFileBytes(cfg.log.maxFileBytes);
        ok = writeIniW(cfg.configPath, L"log", L"max_file_bytes", toWStringInt(static_cast<std::int64_t>(iniMaxFileBytes))) && ok;
        ok = writeIniW(cfg.configPath, L"log", L"max_roll_files",
                       toWStringInt(clampLogMaxRollFiles(iniMaxFileBytes, cfg.log.maxRollFiles))) && ok;
    }

    ok = writeIniW(cfg.configPath, L"ui", L"window_width", toWStringInt(cfg.ui.windowWidth)) && ok;
    ok = writeIniW(cfg.configPath, L"ui", L"window_height", toWStringInt(cfg.ui.windowHeight)) && ok;
    ok = writeIniW(cfg.configPath, L"ui", L"preview_scale_mode", toWStringInt(cfg.ui.previewScaleMode)) && ok;

    ok = writeIniW(cfg.configPath, L"display", L"output_index", toWStringInt(cfg.display.outputIndex)) && ok;
    ok = writeIniW(cfg.configPath, L"display", L"width", toWStringInt(cfg.display.width)) && ok;
    ok = writeIniW(cfg.configPath, L"display", L"height", toWStringInt(cfg.display.height)) && ok;
    ok = writeIniW(cfg.configPath, L"display", L"refresh_numerator", toWStringInt(cfg.display.refreshNumerator)) && ok;
    ok = writeIniW(cfg.configPath, L"display", L"refresh_denominator", toWStringInt(cfg.display.refreshDenominator)) && ok;

    ok = writeIniW(cfg.configPath, L"display", L"vsync", toWStringInt(cfg.display.vsync ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"display", L"swapchain_buffers", toWStringInt(cfg.display.swapchainBuffers)) && ok;
    ok = writeIniW(cfg.configPath, L"display", L"fullscreen", toWStringInt(cfg.display.fullscreen ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"display", L"allow_system_mode_switch", toWStringInt(cfg.display.allowSystemModeSwitch ? 1 : 0)) && ok;

    ok = writeIniW(cfg.configPath, L"display", L"enable_srgb", toWStringInt(cfg.display.enableSRGB ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"display", L"gamma", toWStringDouble(cfg.display.gamma)) && ok;
    ok = writeIniW(cfg.configPath, L"display", L"color_temp_k", toWStringInt(cfg.display.colorTempK)) && ok;

    ok = writeIniW(cfg.configPath, L"display", L"aa_samples", toWStringInt(cfg.display.aaSamples)) && ok;
    ok = writeIniW(cfg.configPath, L"display", L"aniso_level", toWStringInt(cfg.display.anisoLevel)) && ok;
    ok = writeIniW(cfg.configPath, L"acceleration", L"enable_opencl", toWStringInt(cfg.acceleration.enableOpenCL ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"acceleration", L"enable_libyuv", toWStringInt(cfg.acceleration.enableLibyuv ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"acceleration", L"enable_mpp", toWStringInt(cfg.acceleration.enableMpp ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"acceleration", L"enable_qualcomm", toWStringInt(cfg.acceleration.enableQualcomm ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"model", L"face_profile_dir", cfg.model.faceProfileDir.wstring()) && ok;
    ok = writeIniW(cfg.configPath, L"model", L"detection", wideFromUtf8(cfg.model.detection)) && ok;
    ok = writeIniW(cfg.configPath, L"model", L"recognition", wideFromUtf8(cfg.model.recognition)) && ok;
    ok = writeIniW(cfg.configPath, L"model", L"backend", wideFromUtf8(vf_accel::normalizeBackendName(cfg.model.backend, "opencv_dnn"))) && ok;
    ok = writeIniW(cfg.configPath, L"model", L"detector_backend", wideFromUtf8(vf_accel::normalizeBackendName(cfg.model.detectorBackend, "opencv_dnn"))) && ok;
    ok = writeIniW(cfg.configPath, L"model", L"recognition_backend", wideFromUtf8(vf_accel::normalizeBackendName(cfg.model.recognitionBackend, "opencv_dnn"))) && ok;
    ok = writeIniW(cfg.configPath, L"model", L"auto_fallback", toWStringInt(cfg.model.autoFallback ? 1 : 0)) && ok;
    ok = writeIniW(cfg.configPath, L"model", L"int8_enabled", toWStringInt(cfg.model.int8Enabled ? 1 : 0)) && ok;

    return ok;
}

ChangeKind classifyChange(const AppConfig& prev, const AppConfig& next) {
    // 加速参数变化需要整管线重启。
    if (prev.acceleration.enableOpenCL != next.acceleration.enableOpenCL ||
        prev.acceleration.enableMpp != next.acceleration.enableMpp ||
        prev.acceleration.enableQualcomm != next.acceleration.enableQualcomm) {
        return ChangeKind::FullRestart;
    }
    // 帧源变化必须先于相机判定：切换 source 时即使 camera 段同时变化，也要先重建采集源。
    if (prev.source.type != next.source.type ||
        prev.source.uri != next.source.uri ||
        prev.source.loop != next.source.loop ||
        prev.source.readTimeoutMs != next.source.readTimeoutMs ||
        prev.source.reconnectMs != next.source.reconnectMs) {
        return ChangeKind::Source;
    }
    // 相机参数变化（仅切换摄像头，不重建模型）。翻转不在其中：只走 Preview 的 setFlip。
    if (prev.camera.preferredDeviceId != next.camera.preferredDeviceId ||
        prev.camera.width != next.camera.width ||
        prev.camera.height != next.camera.height ||
        prev.camera.fps != next.camera.fps) {
        return ChangeKind::Camera;
    }
    // 模型参数变化（重建 DNN + Recognizer）。
    if (prev.model.faceProfileDir != next.model.faceProfileDir ||
        prev.model.recognition != next.model.recognition ||
        prev.dnn.enable != next.dnn.enable ||
        prev.dnn.modelPath != next.dnn.modelPath ||
        prev.recognition.cascadePath != next.recognition.cascadePath ||
        prev.recognition.databasePath != next.recognition.databasePath) {
        return ChangeKind::Model;
    }
    // 预览/UI 参数变化（仅更新布局与翻转，不重开相机）。
    if (prev.ui.previewScaleMode != next.ui.previewScaleMode ||
        prev.camera.flipX != next.camera.flipX ||
        prev.camera.flipY != next.camera.flipY) {
        return ChangeKind::Preview;
    }
    return ChangeKind::None;
}

}  // namespace vf_service

