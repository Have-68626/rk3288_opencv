// Task 4b（P-WIN-01）：schema 前置规范化、告警通道与落盘闸门（自 WinJsonConfig.cpp 拆出，逻辑未改）。
#include "vf_service/WinJsonConfigInternal.h"

#include "vf_service/JsonSchemaValidator.h"

#include <cctype>

namespace vf_service {
namespace detail {
// ── FACE-ARCWIN-010 / FACE-CONFIG-017 / FACE-CONFIG-018 的规范化告警回传通道 ──
// 为什么用 thread_local 而不是出参：本批允许改动的文件**不含** src/service/include/vf_service/WinJsonConfig.h，
//   而 parseAndValidateSettingsDoc 的签名（jsonText, cfgOut, outErr）正是在那里声明的 ⇒ 无法新增出参，
//   也不能把告警塞进 outErr（它是**失败**原因，调用方按「非空且返回 false」解读；成功路径上非空 outErr
//   会与 `if (!parseAndValidateSettingsDoc(...))` 的判读习惯冲突）。
//   三个调用点（initialize / updateFromJsonBody / reloadFromDisk，另有 reloadFromDisk 的 .bak 复验）
//   **全部**位于本文件，且都是「同一线程内调用 → 立即读取」⇒ 线程局部变量既无跨线程竞争，
//   也不会跨调用串味；每次 parseAndValidateSettingsDoc 入口清空，语义等价于出参。
// 通道去向上限（如实登记）：只有 initialize 把它并入 warnOut（⇒ health 的 configWarning +
//   configStatus=degraded，即用户可见的那条通道；该告警**跨启动持续**，见合并处的登记）。PUT 路径
//   无可用的对外通道——HTTP 层只在**错误**响应里带 details（JsonEndpointHandlers 的 errJson），改它
//   超出本批允许改动的文件范围 ⇒ PUT 的规范化告警在对外响应里不可见。
//   「钳制结果本身可见」只是**部分**成立，分字段说明见 updateFromJsonBody 末尾的 takeNormalizeWarnings
//   处（log 段钳后值经 GET 可见；identifyThreshold 的 `> 64` 在 PUT 上是 schema **400 拒绝**，
//   钳制分支不可达）。原注释在此一概而论，已订正。
thread_local std::string g_normalizeWarnings;

void addNormalizeWarning(std::string msg) {
    if (msg.empty()) return;
    if (g_normalizeWarnings.empty()) {
        g_normalizeWarnings = std::move(msg);
    } else {
        g_normalizeWarnings += "; " + msg;
    }
}

// 读出即清空（消费一次）：调用方拿到本次 parseAndValidateSettingsDoc 的全部规范化告警。
std::string takeNormalizeWarnings() {
    std::string out = std::move(g_normalizeWarnings);
    g_normalizeWarnings.clear();
    return out;
}

// ── FACE-CONFIG-017：log 段 schema 上界的**镜像常量**（只用于「越界值不可送入整数转换」的护栏）──
// 为什么需要：规范化发生在 schema 校验**之前**，此时 doc 里的数值未经任何约束；对负数或超范围的
//   JSON number 做 static_cast 是未定义行为。故只对「明确落在 schema 合法区间内」的值做就地修正，
//   区间外的值一律**不动**，交回既有 schema 判据（保持「既有非法值仍被拒」的语义不被放宽）。
// ⚠️ 若 JsonSchemaValidator.cpp 的 log 段上界改了，这两个镜像必须同步（否则本闸门会漏纳或误纳）。
constexpr double kLogSchemaMaxFileBytes = 1073741824.0;  // = schema 的 maxFileBytes.maximum（1 GiB）
constexpr double kLogSchemaMaxRollFiles = 1000.0;        // = schema 的 maxRollFiles.maximum

AppConfig defaultAppConfig() {
    AppConfig cfg;
    // 路径默认与旧 INI 兼容：相对路径以 exeDir 为基准（见 WinConfig::resolvePathFromExeDir）
    cfg.recognition.cascadePath = resolvePathFromExeDir(L"assets/lbpcascade_frontalface.xml");
    cfg.recognition.databasePath = resolvePathFromExeDir(L"storage/win_face_db.yml");
    cfg.recognition.arcFaceModelPath = resolvePathFromExeDir(L"models/arcface_w600k_r50.onnx");
    cfg.dnn.modelPath = resolvePathFromExeDir(L"storage/models/opencv_face_detector_uint8.pb");
    cfg.dnn.configPath = resolvePathFromExeDir(L"storage/models/opencv_face_detector.pbtxt");
    cfg.log.logDir = resolvePathFromExeDir(L"storage/win_logs");
    return cfg;
}

bool getNumber(const JsonValue& o, const char* k, double& out) {
    const JsonValue* v = o.find(k);
    if (!v || !v->isNumber()) return false;
    out = v->n;
    return true;
}

bool getBool(const JsonValue& o, const char* k, bool& out) {
    const JsonValue* v = o.find(k);
    if (!v || !v->isBool()) return false;
    out = v->b;
    return true;
}

bool getString(const JsonValue& o, const char* k, std::string& out) {
    const JsonValue* v = o.find(k);
    if (!v || !v->isString()) return false;
    out = v->s;
    return true;
}

// FACE-ARCWIN-006/007 迁移过渡 + FACE-ARCWIN-010 阈值钳制：recognition 段的键级规范化。
// 本函数只做两件事：(1) 补 identifyThresholdArcFace 缺键；(2) 把 identifyThreshold 钳进 [1, 64]。
//
// (1) 为什么需要补缺键：identifyThresholdArcFace 已进入 schema.required（见 JsonSchemaValidator.cpp），
// 而既有部署的 config.json 没有该键（它随本批才进入序列化）。若不先补齐，老配置会在启动校验被拒
// ⇒ 降级为默认值运行。历史行为（修复前）：initialize 在校验失败时并不 return，而是穿透到 INI 迁移分支、
// 以 INI/默认值**覆盖写 config.json**（仅留一条 warn），用户配置即被丢弃。
// 现行为（FACE-CONFIG-001）：校验被拒时先把坏配置改名另存再以默认值启动，不再覆盖销毁；但缺键的既有
// 配置仍会降级运行，故仍须在此补齐，使其走「加载成功」路径。
//
// (2) 为什么必须钳 identifyThreshold（FACE-ARCWIN-010）：本批把 schema 的该键上界从 100000 收紧到
// 64（卡方距离的物理上界）。若不在此**先**就地把越界值钳到上界，任何既有 config.json 里 > 64 的值会
// 从「合法」突变为「不合法」⇒ 启动校验失败 ⇒ 隔离 + 默认值运行（用户配置被弃用，即红线）。
// 钳制 ↔ schema 收紧必须**同批**且钳制**在前**。下界同取 1.0（与三方 schema 的 minimum 同值），
// 使 clamp 输出恒落在 schema 合法区间内 —— 详细取舍见 WinConfig.cpp 的 clampIdentifyThreshold。
//
// 边界（刻意的最小改动）：除上述两项外，不推广到 recognition 段其余键——其余 7 个键的接受/拒绝语义
// 属历史契约，本批不改。若一并补默认，「删除 cascadePath 等必填键」会从「校验失败 ⇒ 回滚 .bak」静默
// 变成「以默认值接受」——属未声明的行为放宽。补入值与解析侧「键缺失保留结构体默认」同源，故本规范化
// 不改变任何**已被接受**配置的解析结果，只让新增的 required / 收紧的 maximum 校验能通过。
void normalizeRecognitionKeys(JsonValue& doc) {
    JsonValue* rec = doc.find("recognition");
    if (!rec || !rec->isObject()) return;
    if (!rec->find("identifyThresholdArcFace")) {
        rec->o["identifyThresholdArcFace"] =
            JsonValue::makeNumber(defaultAppConfig().recognition.identifyThresholdArcFace);
    }
    // 只处理「超过物理上界」的值 ⇒ **不**放宽下界的既有拒绝语义（< 1 的值照旧被 schema 拒，与改动前
    //   一致；只有 > 64 这一侧从「被接受」改判为「钳到 64 并告警」，属不让任何既有配置失效的**收紧**方向）。
    if (JsonValue* thr = rec->find("identifyThreshold"); thr && thr->isNumber() && thr->n > kIdentifyThresholdMax) {
        const double raw = thr->n;
        thr->n = clampIdentifyThreshold(raw);
        addNormalizeWarning("recognition.identifyThreshold=" + std::to_string(raw) +
                            " 超过 LBPH 卡方距离的物理上界 " + std::to_string(kIdentifyThresholdMax) +
                            "（超过该值时「距离 <= 阈值」恒真、阈值形同虚设），已就地钳为 " +
                            std::to_string(thr->n));
    }
}

// FACE-CONFIG-017（S-3）：log 段写放大总预算——**只钳不拒**，且必须在 schema 校验**前**完成。
// 为什么在 schema 前：落盘面按**最多 4 份**文件集记账（服务进程实际写 recognition.csv、recognition.jsonl
//   与 event_log.jsonl —— 后者复用同一对 cfg.log 上限与同一 logDir；第 4 份为历史扩展预留，
//   旧版 UI 的 render_metrics.jsonl 已随 Task 4a-2 下线）各占 maxFileBytes × (maxRollFiles + 1) 字节；
//   而 schema 本身允许单份 1 GiB × 1001（四份最坏约 4 TiB）⇒ 只靠 schema 拦不住磁盘耗尽。此处把两者
//   钳进 512 MiB 总预算的**均分额**（kLogPerSetBudgetBytes = 512 MiB / 4 = 134217728 字节）内，schema
//   校验随后照常执行（**不动** schema 的 log 段上下界——收紧会让既有合法配置突然失效，即红线；故本项
//   只做运行时钳制，schema 仍允许大值 ⇒ 「配置声明值 ≠ 生效值」是本项刻意保留的残留）。
// 为什么在此**不做**「钳后仍不合法」的兜底：钳制只往下压，从不抬升下界；区间外的值（负数 / 0 /
//   超 schema 上界 / 非有限值）一律不动，交回既有 schema 判据 ⇒ 「既有非法值仍被拒」的语义不变。
void normalizeLogBudgetKeys(JsonValue& doc) {
    JsonValue* lg = doc.find("log");
    if (!lg || !lg->isObject()) return;

    JsonValue* mfb = lg->find("maxFileBytes");
    // 只对「均分额内单文件上限 < 值 ≤ schema 上界」这一段做就地修正：落在该区间外时**不做**整数转换
    //   （对负数 / 非有限值 / 超 u64 范围的 double 做 static_cast 是未定义行为），一律交回 schema 判据。
    const bool mfbFixable = mfb && mfb->isNumber() && mfb->n > static_cast<double>(kLogMaxFileBytesCap) &&
                            mfb->n <= kLogSchemaMaxFileBytes;
    if (mfbFixable) {
        const std::uint64_t raw = static_cast<std::uint64_t>(mfb->n);
        const std::uint64_t clamped = clampLogMaxFileBytes(raw);
        if (clamped != raw) {
            mfb->n = static_cast<double>(clamped);
            addNormalizeWarning("log.maxFileBytes=" + std::to_string(raw) + " 超出日志写放大总预算（总预算 " +
                                std::to_string(kLogBudgetBytes) + " 字节由 " + std::to_string(kLogFileSetCount) +
                                " 份文件集（recognition.csv / recognition.jsonl / event_log.jsonl，"
                                "另 1 份为历史扩展预留）均分 ⇒ 单份上界 " +
                                std::to_string(kLogPerSetBudgetBytes) +
                                " 字节 = maxFileBytes × (maxRollFiles + 1)），已就地钳为 " +
                                std::to_string(clamped));
        }
    }

    JsonValue* mrf = lg->find("maxRollFiles");
    if (!mrf || !mrf->isNumber() || mrf->n < 1.0 || mrf->n > kLogSchemaMaxRollFiles) return;  // 区间外交回 schema
    // 用**钳后**的 maxFileBytes 反推上界（与 clampLogMaxRollFiles 的约定一致；用原值会算出偏小的上界）。
    //   maxFileBytes 缺失 / 非数 / 越出可安全转换的区间时，取「均分额内单文件上限」作为保守输入——
    //   这样转换必安全，且这些形态本就会被 schema 的 required / 上下界拒掉（本闸门不改其判定）。
    const double mfbSafe = (mfb && mfb->isNumber() && mfb->n >= 0.0 && mfb->n <= kLogSchemaMaxFileBytes)
                               ? mfb->n
                               : static_cast<double>(kLogMaxFileBytesCap);
    const std::uint64_t mfbForBudget = clampLogMaxFileBytes(static_cast<std::uint64_t>(mfbSafe));
    const int raw = static_cast<int>(mrf->n);  // 已确认落在 [1, 1000] ⇒ 转换安全
    const int clamped = clampLogMaxRollFiles(mfbForBudget, raw);
    if (clamped != raw) {
        mrf->n = clamped;
        addNormalizeWarning("log.maxRollFiles=" + std::to_string(raw) + " 超出日志写放大总预算（总预算 " +
                            std::to_string(kLogBudgetBytes) + " 字节由 " + std::to_string(kLogFileSetCount) +
                            " 份文件集均分 ⇒ 单份上界 " + std::to_string(kLogPerSetBudgetBytes) +
                            " 字节 = maxFileBytes × (maxRollFiles + 1)），已就地钳为 " +
                            std::to_string(clamped));
    }
}

// FACE-CONFIG-018（S-1）：6 个路径字段的强化校验——**本处只告警**。
// ⚠️ 红线（最高优先）：本函数在**启动期**（initialize 与热重载都经 parseAndValidateSettingsDoc）运行，
//   此处**绝不**能返回 false —— 启动校验失败 ⇒ 隔离 + 默认值运行 ⇒ 用户配置被弃用。
//   故所有路径违规在此一律降级为告警（并入 warnOut ⇒ health 的 configWarning + configStatus=degraded），
//   真正的「拒绝」只发生在 PUT 路径（updateFromJsonBody 对 patch 内**显式携带**的写型字段）。
// 为什么对读型字段也只告警、不拒绝（分阶段登记）：读型字段的误伤面与写型相同（绝对路径是官方用法），
//   而它们的风险（读到别处文件）远低于写型（create_directories + 覆写/滚动删除）；本批只做「可见化」，
//   把写型先落到 PUT 拒绝。后续若要收紧，应连同可写根白名单一起做（AppConfig 目前没有该字段）。
void warnUnsafeConfigPaths(JsonValue& doc) {
    // 写型字段排在前：其风险含「写入/创建目录/滚动删除」，是本次加固的重点。
    struct PathField {
        const char* section;
        const char* key;
        bool writeType;
    };
    static const PathField kFields[] = {
        {"recognition", "databasePath", true},   // FaceDatabase::save：create_directories(parent) + 原子替换覆写目标
        {"log", "logDir", true},                 // StructuredLogger/EventLogger：create_directories + 写固定名文件 + 滚动 rename/remove
        {"recognition", "cascadePath", false},   // 只读
        {"recognition", "arcFaceModelPath", false},
        {"dnn", "modelPath", false},
        {"dnn", "configPath", false},
        {"model", "faceProfileDir", false},
    };
    for (const PathField& f : kFields) {
        const JsonValue* sec = doc.find(f.section);
        if (!sec || !sec->isObject()) continue;
        const JsonValue* v = sec->find(f.key);
        if (!v || !v->isString()) continue;
        std::string why;
        // 路径按 JSON 里的**原样字符串**构造（与解析侧 resolvePathFromExeDir 的入参同源）：
        //   `..` 在相对与绝对两种形态下都存在于该字符串中，判别不受是否已拼接 exeDir 影响。
        if (!checkConfigPath(std::filesystem::path(v->s), PathPolicy::Warn, why)) {
            addNormalizeWarning(std::string(f.writeType ? "写型" : "读型") + "路径字段 " + f.section + "." + f.key + "：" + why);
        }
    }
}

// 落盘前置闸门：序列化产物必须能通过 settings schema。
// 为什么必须有：密钥不可用（config.key.dpapi 损坏 / 跨用户复制 / DPAPI 不可用）时，
//   buildSettingsJson 返回 {"schemaVersion":1,"_error":"..."} 错误 stub。它一旦落盘，
//   下次启动必被 schema 拒 ⇒ 再隔离一次、再写同一份 stub ⇒ 隔离文件无清理地累积，
//   且 health 的 configStatus 永久 rejected。拒写非法产物即打断该自持续循环
//   （下次启动 config.json 不存在，走正常分支）。
// whyNot 回传具体原因，供 warnOut 做「失败要有可见性」输出。
bool serializedDocIsWritable(const std::string& pretty, std::string& whyNot) {
    whyNot.clear();
    JsonValue doc;
    std::string perr;
    if (!parseJson(pretty, doc, perr)) {
        whyNot = "序列化产物不是合法 JSON: " + perr;
        return false;
    }
    std::string serr;
    if (!JsonSchemaValidator::validate(JsonSchemaValidator::buildSettingsDocSchema(), doc, &serr)) {
        whyNot = "序列化产物未通过 schema: " + serr;
        return false;
    }
    return true;
}

// A6：PUT 的 poster.postUrl **新实际值**的形状判据（后端独立实现，不复用前端代码、但判据同源）。
//   语义与前端 isValidMaskedPostUrl 对齐：空串（trim 后）= 显式清空 ⇒ 放行；含内嵌空白 ⇒ 拒；
//   其余仅接受 http/https 且 hostname 非空。
//   ⚠️ 入参在此**必是已解密的明文**（补丁里的加密对象由调用方先经原解密链路还原）——绝不对 ciphertext 做 scheme 匹配。
bool isValidPostUrlScheme(const std::string& raw) {
    std::size_t b = 0, e = raw.size();
    while (b < e && std::isspace(static_cast<unsigned char>(raw[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(raw[e - 1]))) --e;
    const std::string s = raw.substr(b, e - b);
    if (s.empty()) return true;                                         // 显式清空
    if (s.find_first_of(" \t\r\n") != std::string::npos) return false;  // 内嵌空白
    const std::string lower = asciiLower(s);
    const auto schemeOk = [&](const char* sch) -> bool {
        const std::size_t n = std::char_traits<char>::length(sch);
        if (lower.size() < n + 3) return false;
        if (lower.compare(0, n, sch) != 0) return false;
        if (lower.compare(n, 3, "://") != 0) return false;
        const std::size_t hostStart = n + 3;
        if (hostStart >= s.size()) return false;                        // 无 host
        const char c = s[hostStart];
        return c != '/' && c != '?' && c != '#';                        // hostname 非空
    };
    return schemeOk("http") || schemeOk("https");
}

}  // namespace detail

// B8（便携包 P1-1）：便携双根默认配置。只读资产/模型走 exeDir，可写运行态走 dataDir；
// 便携模式 DNN 默认优先 <exeDir>/models/ 并兼容 <exeDir>/storage/models/（避免清理 data/ 误删模型）。
// 系统模式（portableMode=false）与 detail::defaultAppConfig() 逐字段同值。
AppConfig makeDefaultAppConfig(const ServicePathRoots& roots) {
    AppConfig cfg;
    cfg.recognition.cascadePath = resolveReadOnlyAssetPath(roots, L"assets/lbpcascade_frontalface.xml");
    cfg.recognition.databasePath = resolveWritableStatePath(roots, L"storage/win_face_db.yml");
    cfg.recognition.arcFaceModelPath = resolveReadOnlyAssetPath(roots, L"models/arcface_w600k_r50.onnx");
    if (roots.portableMode) {
        cfg.dnn.modelPath = resolvePortableDnnDefaultPath(roots.exeDir, L"opencv_face_detector_uint8.pb");
        cfg.dnn.configPath = resolvePortableDnnDefaultPath(roots.exeDir, L"opencv_face_detector.pbtxt");
    } else {
        cfg.dnn.modelPath = resolvePathFromExeDir(L"storage/models/opencv_face_detector_uint8.pb");
        cfg.dnn.configPath = resolvePathFromExeDir(L"storage/models/opencv_face_detector.pbtxt");
    }
    cfg.log.logDir = resolveWritableStatePath(roots, L"storage/win_logs");
    return cfg;
}

}  // namespace vf_service
