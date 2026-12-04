package com.example.rk3288_opencv;

/**
 * 纯文本 JSON 取值工具 + 加速能力状态行的取值/渲染链。
 *
 * <p>Task 2.1a：实现自 {@code MainActivity} 的静态嵌套类下沉为顶层类（原嵌套类保留同名薄委托，
 * 以维持 {@code MainActivityJsonTextTest} 的包名/签名调用）。本类不依赖 Activity 实例、Android API、
 * {@code NativeFaceBridge} 与 {@code AppLog}，故可被纯 JVM 单测直接覆盖。
 *
 * <p>⚠️ <b>不变量（必须遵守，不得放宽）</b>：本类必须与 Android 平台完全解耦——不得引入
 * {@code android.*} 引用、不得引用 {@code NativeFaceBridge}（自带 {@code System.loadLibrary}）
 * 或 {@code AppLog}（依赖 {@code android.util.Log}）。违反后纯 JVM 单测会以
 * {@code UnsatisfiedLinkError} / {@code RuntimeException} 失败，而非断言失败。
 *
 * <p>⚠️ <b>边界如实说明</b>：{@link #extractRawValue}/{@link #extractObject} 是<b>通用</b>扫描；
 * 其余成员内嵌的是<b>加速能力矩阵的业务语义</b>——{@link #capObject} 的
 * 「{@code accelerators.<cap>}」结构、{@link #jsonGetCapBool} 的「缺失→null ≠ false」三态、
 * {@link #capLine} 的「compiled ≠ effective」渲染规则。若将来它被复用或长大，应迁到独立的
 * 能力矩阵领域类。
 */
final class JsonText {

    private JsonText() {
    }

    /**
     * 提取 {@code "key":} 后的原始值 token（字符串含引号，保留转义）；<b>仅匹配顶层键</b>，
     * 缺失返回 null。
     *
     * <p>限定顶层是为了避免误取 {@code accelerators.<cap>.*} 内的同名键（如 effective/reason）：
     * 嵌套取值必须先 {@link #extractObject}（{@link #capObject}）缩小到子对象体，
     * 再对子对象体调用本方法——此时子对象体的键仍处于其自身顶层。
     */
    static String extractRawValue(String json, String key) {
        if (json == null || key == null) return null;
        String needle = "\"" + key + "\"";
        int idx = indexOfTopLevelKey(json, needle);
        if (idx < 0) return null;
        int i = idx + needle.length();
        while (i < json.length() && Character.isWhitespace(json.charAt(i))) i++;
        if (i >= json.length() || json.charAt(i) != ':') return null;
        i++;
        while (i < json.length() && Character.isWhitespace(json.charAt(i))) i++;
        if (i >= json.length()) return null;
        char c = json.charAt(i);
        if (c == '"') {
            StringBuilder sb = new StringBuilder();
            int j = i + 1;
            while (j < json.length()) {
                char ch = json.charAt(j);
                if (ch == '\\' && j + 1 < json.length()) {
                    sb.append(ch).append(json.charAt(j + 1));
                    j += 2;
                    continue;
                }
                if (ch == '"') {
                    return "\"" + sb + "\"";
                }
                sb.append(ch);
                j++;
            }
            return null;  // 引号未闭合
        }
        int j = i;
        while (j < json.length()) {
            char ch = json.charAt(j);
            if (ch == ',' || ch == '}' || ch == ']' || Character.isWhitespace(ch)) break;
            j++;
        }
        return j > i ? json.substring(i, j) : null;
    }

    /**
     * 提取 {@code "key":} 后**顶层**对象的值子串（含花括号；按花括号配平、忽略字符串内的括号）；
     * 键缺失、或该键的值不是对象时返回 null。
     *
     * <p>为什么必须限定顶层：旧实现用整串 {@code indexOf} 取**首个** {@code "key"}，
     * 于是两种情形会取到错的对象——更早处存在**同名嵌套键**，或更早处有字符串值恰好等于该键名。
     * 这与 {@link #extractRawValue} 的顶层纪律同源。
     */
    static String extractObject(String json, String key) {
        if (json == null || key == null) return null;
        String needle = "\"" + key + "\"";
        int idx = indexOfTopLevelKey(json, needle);
        if (idx < 0) return null;
        int i = idx + needle.length();
        while (i < json.length() && Character.isWhitespace(json.charAt(i))) i++;
        if (i >= json.length() || json.charAt(i) != ':') return null;
        i++;
        while (i < json.length() && Character.isWhitespace(json.charAt(i))) i++;
        if (i >= json.length() || json.charAt(i) != '{') return null;

        int open = i;
        int depth = 0;
        boolean inStr = false;
        boolean esc = false;
        for (int j = open; j < json.length(); j++) {
            char ch = json.charAt(j);
            if (inStr) {
                if (esc) {
                    esc = false;
                } else if (ch == '\\') {
                    esc = true;
                } else if (ch == '"') {
                    inStr = false;
                }
                continue;
            }
            if (ch == '"') {
                inStr = true;
            } else if (ch == '{') {
                depth++;
            } else if (ch == '}') {
                depth--;
                if (depth == 0) return json.substring(open, j + 1);
            }
        }
        return null;
    }

    /**
     * 定位某能力（cap）对应的对象体：优先 {@code accelerators.<cap>}，回退**顶层** {@code <cap>}；
     * 两者皆无则返回 null。
     *
     * <p>⚠️ <b>现状（勿高估覆盖）</b>：native 侧 {@code NativeFaceBridge.getRuntimeStatus()}
     * <b>当前并不输出 {@code accelerators}，也不输出任何 cap 对象</b>——它返回的顶层是
     * {@code ok/profileValidated/profileLoaded/profileId/embeddingDim/galleryLoaded/galleryCount/
     * galleryDim/enrollmentState/effective/reason}。⇒ 本方法在**现行生产数据上恒返回 null**，
     * {@code jsonGetCapString}/{@code jsonGetCapBool} 一律回落到默认值。
     * 本方法是为「native 后续暴露该形态」预留的**前向兼容**路径，**不是**已生效的生产路径。
     */
    static String capObject(String json, String cap) {
        if (json == null) return null;
        String acc = extractObject(json, "accelerators");
        if (acc != null) {
            String capObj = extractObject(acc, cap);
            if (capObj != null) return capObj;
        }
        return extractObject(json, cap);
    }

    /**
     * 只在顶层容器（深度 1）内定位键 token 的起始引号下标；未命中返回 -1。
     *
     * <p>顶层键后必须紧跟 {@code ':'}，从而把同名嵌套键（深度 &gt; 1）与字符串值排除在外，
     * 不会因 {@code indexOf} 的首个命中而误读管道级字段。
     */
    private static int indexOfTopLevelKey(String json, String needle) {
        int depth = 0;
        boolean inStr = false;
        boolean esc = false;
        for (int i = 0; i < json.length(); i++) {
            char ch = json.charAt(i);
            if (inStr) {
                if (esc) {
                    esc = false;
                } else if (ch == '\\') {
                    esc = true;
                } else if (ch == '"') {
                    inStr = false;
                }
                continue;
            }
            if (ch == '"') {
                if (depth == 1 && json.startsWith(needle, i)) {
                    int j = i + needle.length();
                    while (j < json.length() && Character.isWhitespace(json.charAt(j))) j++;
                    if (j < json.length() && json.charAt(j) == ':') {
                        return i;
                    }
                }
                inStr = true;
            } else if (ch == '{' || ch == '[') {
                depth++;
            } else if (ch == '}' || ch == ']') {
                depth--;
                if (depth <= 0) {
                    return -1;  // 顶层容器已闭合仍未命中
                }
            }
        }
        return -1;
    }

    // ═══════════════════════════════════════════════════════════════════════
    // 取值层：扁平字段 getter、cap 嵌套 getter 与能力行渲染
    // ═══════════════════════════════════════════════════════════════════════
    //
    // 这些方法此前是 MainActivity 的 private static 成员，纯 JVM 单测**无法**调用它们
    //（触到外层类即 System.loadLibrary），于是取值链的「组合层与上层」全部零覆盖——
    // 把 jsonGetCapBool 的「缺失→null」改成「→false」一条测试都不会红。

    /** 解转义（与 native jsonEscape 对齐，仅处理常用控制字符）。 */
    static String jsonUnescape(String s) {
        if (s.indexOf('\\') < 0) return s;
        StringBuilder out = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c != '\\' || i + 1 >= s.length()) {
                out.append(c);
                continue;
            }
            char n = s.charAt(++i);
            switch (n) {
                case 'n': out.append('\n'); break;
                case 'r': out.append('\r'); break;
                case 't': out.append('\t'); break;
                case '"': out.append('"'); break;
                case '\\': out.append('\\'); break;
                default: out.append(n); break;
            }
        }
        return out.toString();
    }

    /** 判断 flat JSON 中是否存在某顶层键。 */
    static boolean hasJsonKey(String json, String key) {
        return extractRawValue(json, key) != null;
    }

    /** 读取字符串字段；缺失或非法返回 def。非字符串 token 按字面返回。 */
    static String jsonGetString(String json, String key, String def) {
        String raw = extractRawValue(json, key);
        if (raw == null) return def;
        if (raw.length() >= 2 && raw.charAt(0) == '"' && raw.charAt(raw.length() - 1) == '"') {
            return jsonUnescape(raw.substring(1, raw.length() - 1));
        }
        return raw;
    }

    static boolean jsonGetBool(String json, String key, boolean def) {
        String raw = extractRawValue(json, key);
        if (raw == null) return def;
        if (raw.startsWith("true")) return true;
        if (raw.startsWith("false")) return false;
        return def;
    }

    static long jsonGetLong(String json, String key, long def) {
        String raw = extractRawValue(json, key);
        if (raw == null) return def;
        try {
            return Long.parseLong(raw.trim());
        } catch (NumberFormatException e) {
            return def;
        }
    }

    static double jsonGetDouble(String json, String key, double def) {
        String raw = extractRawValue(json, key);
        if (raw == null) return def;
        try {
            return Double.parseDouble(raw.trim());
        } catch (NumberFormatException e) {
            return def;
        }
    }

    /** 读取 accelerators.<cap>.<key>（或顶层 <cap>.<key>）字符串；缺失返回 def。 */
    static String jsonGetCapString(String json, String cap, String key, String def) {
        String sub = capObject(json, cap);
        return sub == null ? def : jsonGetString(sub, key, def);
    }

    /**
     * 读取 accelerators.<cap>.<key>（或顶层 <cap>.<key>）布尔；缺失返回 null（区别于 false）。
     *
     * <p>⚠️「缺失 → {@code null}」是与 {@code false} **并列**的第三态：{@link #capLine} 一律以
     * {@code x != null} 判定「native 是否暴露了该字段」——{@code null} ⇒ 渲染 {@code ?}（未知／加载中），
     * {@code false} ⇒ 渲染 {@code N}（未生效）。若把缺失退化为 {@code false}，两种语义即合并，
     * 能力状态区会对每个加速器恒显 {@code compiled=N installed=N}，「未知(?)」的表达能力彻底塌陷。
     * 该不变量由 {@code MainActivityJsonTextTest.capBoolDistinguishesMissingFromFalse} 钉住。
     */
    static Boolean jsonGetCapBool(String json, String cap, String key) {
        String sub = capObject(json, cap);
        if (sub == null || extractRawValue(sub, key) == null) return null;
        return jsonGetBool(sub, key, false);
    }

    static String yn(boolean v) {
        return v ? "Y" : "N";
    }

    /** 单行化并截断 evidence，避免长文本（含换行）撑爆状态区。 */
    static String sanitizeStatusDetail(String s) {
        if (s == null) return "";
        String flat = s.replace('\n', ' ').replace('\r', ' ').replace('\t', ' ').trim();
        return flat.length() > 96 ? flat.substring(0, 96) + "…" : flat;
    }

    /**
     * 生成单条能力状态行。优先采用 JSON 中 {@code accelerators.<cap>.*}（或顶层 cap 对象）字段；
     * 缺失时用调用方派生的保守值。effective 只在 native 明确置 true（或主推后端派生为 true）时为 Y，
     * 杜绝“compiled 即 effective”的误报。{@code installedDerived} 允许传 {@code null} 表示「未知」
     * （如模型状态仍在加载），此时 installed 渲染为 {@code ?}，绝不臆断为未安装。
     *
     * <p>⚠️ <b>判别力前提</b>：「未知({@code ?})」与「未生效({@code N})」的区分**完全**依赖
     * {@link #jsonGetCapBool} 的「缺失→null」与 {@link #yn} 的极性。
     */
    static String capLine(String json, String cap, String label, boolean requested,
                          Boolean compiledDerived, Boolean installedDerived,
                          Boolean effectiveDerived, String reasonDerived, String evidenceDerived) {
        Boolean compiledJson = jsonGetCapBool(json, cap, "compiled");
        Boolean installedJson = jsonGetCapBool(json, cap, "installed");
        Boolean requestedJson = jsonGetCapBool(json, cap, "requested");
        Boolean effectiveJson = jsonGetCapBool(json, cap, "effective");
        String reasonJson = jsonGetCapString(json, cap, "reason", null);
        String evidenceJson = jsonGetCapString(json, cap, "evidence", null);

        boolean req = (requestedJson != null) ? requestedJson : requested;
        String compiled = (compiledJson != null) ? yn(compiledJson)
                : (compiledDerived != null ? yn(compiledDerived) : "?");
        String installed = (installedJson != null) ? yn(installedJson)
                : (installedDerived != null ? yn(installedDerived) : "?");
        boolean eff;
        if (effectiveJson != null) {
            eff = effectiveJson;
        } else {
            eff = (effectiveDerived != null) && effectiveDerived;
        }
        String reason = (reasonJson != null) ? reasonJson : reasonDerived;
        String evidence = (evidenceJson != null) ? evidenceJson : evidenceDerived;
        return label + " compiled=" + compiled + " installed=" + installed
                + " req=" + yn(req) + " eff=" + yn(eff)
                + " reason=" + reason + " ev=" + sanitizeStatusDetail(evidence);
    }
}
