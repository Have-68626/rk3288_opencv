"use strict";

// Task 5b（P-TOOL-01）：Markdown 文本与排版工具（自 scripts/docs-sync-audit.js 拆出，逻辑未改）。
const path = require("path");
const { execSync } = require("child_process");


function toPosix(p) {
  return p.replace(/\\/g, "/");
}


function isHttpUrl(s) {
  return /^https?:\/\/\S+$/i.test(s);
}

// Task 5b：裸 URL 后紧跟全角标点/中文说明时（如 `https://x（说明）`），字符类正则会把这些字符
// 吞进 URL，导致合法地址被判为 404。读取侧在「URL 不可能包含」的首个字符处截断即可。
const BARE_URL_STOP = new Set([..."（）【】《》，。；：、！？\"'<>`"]);
function trimBareUrl(raw) {
  const s = String(raw || "");
  for (let i = 0; i < s.length; i += 1) {
    const ch = s[i];
    if (/\s/.test(ch) || ch === ")" || ch === "]" || ch === ">" || BARE_URL_STOP.has(ch)) {
      return s.slice(0, i);
    }
  }
  return s;
}


function stripInlineCode(text) {
  const parts = [];
  let inCode = false;
  let cur = "";
  for (let i = 0; i < text.length; i += 1) {
    const ch = text[i];
    if (ch === "`") {
      parts.push({ t: cur, code: inCode });
      cur = "";
      inCode = !inCode;
      continue;
    }
    cur += ch;
  }
  parts.push({ t: cur, code: inCode });
  return parts.filter((p) => !p.code).map((p) => p.t).join("");
}


function splitMarkdownBlocks(md) {
  const lines = md.split(/\r?\n/);
  const blocks = [];
  let i = 0;
  let inFence = false;
  let fence = "```";
  let fenceLang = "";
  let cur = [];
  while (i < lines.length) {
    const line = lines[i];
    if (!inFence) {
      const m = line.match(/^(```+)(\s*)(.*)$/);
      if (m) {
        if (cur.length > 0) {
          blocks.push({ type: "text", lines: cur });
          cur = [];
        }
        inFence = true;
        fence = m[1];
        fenceLang = String(m[3] || "").trim();
        cur.push(line);
      } else {
        cur.push(line);
      }
      i += 1;
      continue;
    }
    cur.push(line);
    if (line.startsWith(fence)) {
      blocks.push({ type: "code", lines: cur, fence, fenceLang });
      cur = [];
      inFence = false;
      fence = "```";
      fenceLang = "";
    }
    i += 1;
  }
  if (cur.length > 0) blocks.push({ type: inFence ? "code" : "text", lines: cur, fence, fenceLang });
  return blocks;
}


function normalizeHeadingText(t) {
  return String(t || "")
    .trim()
    .replace(/\s+/g, " ")
    .replace(/[`*_]/g, "");
}


function slugifyHeadingForGitHub(t) {
  const s = normalizeHeadingText(t).toLowerCase();
  const cleaned = s
    .replace(/[^\p{Letter}\p{Mark}\p{Number}\p{Connector_Punctuation}\s-]/gu, "")
    .replace(/\s+/g, "-")
    .replace(/-+/g, "-")
    .replace(/^-|-$/g, "");
  return cleaned;
}


function collectAnchors(md) {
  const anchors = new Set();
  const lines = md.split(/\r?\n/);
  for (const line of lines) {
    const m = line.match(/<a\s+id="([^"]+)"\s*><\/a>/i);
    if (m) anchors.add(m[1]);
    const h = line.match(/^(#{1,6})\s+(.+?)\s*$/);
    if (h) anchors.add(slugifyHeadingForGitHub(h[2]));
  }
  return anchors;
}


function isLikelyTableLine(line) {
  const t = line.trim();
  if (!t.includes("|")) return false;
  if (/^\|/.test(t) || /\|$/.test(t)) return true;
  return false;
}


function isListLine(line) {
  return /^\s*([-*+]|\d+\.)\s+/.test(line);
}


function wrapLongLine(line, maxLen) {
  if (line.length <= maxLen) return [line];
  const out = [];
  let rest = line;
  while (rest.length > maxLen) {
    let cut = -1;
    const probe = rest.slice(0, maxLen + 1);
    for (let i = probe.length - 1; i >= 0; i -= 1) {
      if (probe[i] === " ") {
        cut = i;
        break;
      }
    }
    if (cut <= 0) {
      const punct = ["，", "。", "；", "：", "、", ",", ".", ";", ":"];
      for (let i = probe.length - 1; i >= 0; i -= 1) {
        if (punct.includes(probe[i])) {
          cut = i + 1;
          break;
        }
      }
    }
    if (cut <= 0) cut = maxLen;
    out.push(rest.slice(0, cut).trimEnd());
    rest = rest.slice(cut).trimStart();
  }
  if (rest.length > 0) out.push(rest);
  return out;
}


function inferFenceLang(codeLines) {
  const body = codeLines.slice(1, -1).join("\n").trim();
  if (!body) return "text";
  if (/^\s*\{[\s\S]*\}\s*$/.test(body)) return "json";
  if (/^\s*<\?xml/.test(body)) return "xml";
  if (/\bcmake\b|\bctest\b/i.test(body)) return "bash";
  if (/\badb\b|\bshell\b/i.test(body)) return "bash";
  if (/^\s*&\s*".+\.exe"/m.test(body) || /\$env:/m.test(body)) return "powershell";
  if (/^\s*#include\s+<|^\s*int\s+main\s*\(/m.test(body)) return "cpp";
  if (/^\s*package\s+[\w.]+;|^\s*import\s+android\./m.test(body)) return "java";
  if (/^graph\s+(TD|LR)|^sequenceDiagram/m.test(body)) return "mermaid";
  return "bash";
}


function fixMarkdown(md, defects) {
  const blocks = splitMarkdownBlocks(md);
  const fixedBlocks = [];
  for (const b of blocks) {
    if (b.type === "code") {
      if (b.lines.length > 0) {
        const first = b.lines[0];
        const m = first.match(/^(```+)(\s*)(.*)$/);
        if (m) {
          const lang = String(m[3] || "").trim();
          if (!lang) {
            const inferred = inferFenceLang(b.lines);
            defects.push({ type: "format", rule: "code_fence_lang", message: `代码块未声明语言，已补为 ${inferred}` });
            b.lines[0] = `${m[1]} ${inferred}`.trimEnd();
          }
        }
      }
      fixedBlocks.push(b.lines.join("\n"));
      continue;
    }
    const outLines = [];
    const headingCounts = new Map();
    for (let idx = 0; idx < b.lines.length; idx += 1) {
      const raw = b.lines[idx];
      const h = raw.match(/^(#{1,6})\s+(.+?)\s*$/);
      if (h) {
        const key = normalizeHeadingText(h[2]);
        const n = (headingCounts.get(key) || 0) + 1;
        headingCounts.set(key, n);
        if (n >= 2) {
          const newText = `${h[2]}（${n}）`;
          const id = `${slugifyHeadingForGitHub(h[2])}-${n}`;
          defects.push({ type: "markdownlint", rule: "MD024", message: `重复标题：${key}，已追加后缀并插入锚点 #${id}` });
          outLines.push(`<a id="${id}"></a>`);
          outLines.push(`${h[1]} ${newText}`);
          continue;
        }
      }

      const noInline = stripInlineCode(raw);
      const bareUrls = (noInline.match(/https?:\/\/[^\s)>\]]+/g) || []).map(trimBareUrl);
      let line = raw;
      if (bareUrls) {
        for (const u of bareUrls) {
          const esc = u.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
          const inLink = new RegExp(`\\]\\(${esc}\\)`).test(line);
          const inAngle = new RegExp(`<${esc}>`).test(line);
          if (!inLink && !inAngle) {
            line = line.replace(u, `<${u}>`);
            defects.push({ type: "markdownlint", rule: "MD034", message: `裸露链接已包裹为 <>：${u}` });
          }
        }
      }

      const maxLen = 120;
      if (line.length > maxLen && !isLikelyTableLine(line) && !isListLine(line) && !/^#{1,6}\s+/.test(line)) {
        const wrapped = wrapLongLine(line, maxLen);
        if (wrapped.length >= 2) {
          defects.push({ type: "markdownlint", rule: "MD013", message: `长行已自动换行（>${maxLen}）` });
          outLines.push(...wrapped);
          continue;
        }
      }

      outLines.push(line);
    }
    fixedBlocks.push(outLines.join("\n"));
  }
  return fixedBlocks.join("\n");
}


// 全角字符分类。中文文档本就应当使用全角标点（，。；：），把它们算作问题会产生
// 海量假阳性（实测全仓 5086 行会被误报）。真正的问题是全角字母数字（ＡＢＣ１２３）
// 与全角空格 U+3000——它们会破坏搜索、复制与代码对齐。
// 用码点区间判断而非正则字面量，避免源文件里出现肉眼难辨的全角字符。
function classifyFullwidth(text) {
  let alnum = 0;
  let space = 0;
  let punct = 0;
  for (const ch of text) {
    const c = ch.codePointAt(0);
    if (c === 0x3000) space += 1;
    else if (
      (c >= 0xff10 && c <= 0xff19) ||
      (c >= 0xff21 && c <= 0xff3a) ||
      (c >= 0xff41 && c <= 0xff5a)
    ) {
      alnum += 1;
    } else if (c >= 0xff01 && c <= 0xff5e) {
      punct += 1;
    }
  }
  return { alnum, space, punct };
}


function scanTextConventions(md, sampleLimit) {
  const lines = md.split(/\r?\n/);
  let inFence = false;
  let fence = "```";
  let zhEnNoSpace = 0;
  let fullwidthAscii = 0;
  let fullwidthProblem = 0;
  const samples = [];
  const problemSamples = [];
  const fullwidthRe = /[\u3000\uFF01-\uFF5E]/u;
  for (let i = 0; i < lines.length; i += 1) {
    const line = lines[i];
    const fenceStart = line.match(/^(```+)/);
    if (fenceStart && !inFence) {
      inFence = true;
      fence = fenceStart[1];
      continue;
    }
    if (inFence) {
      if (line.startsWith(fence)) inFence = false;
      continue;
    }
    const t = stripInlineCode(line);
    const zhEn = /[\u4e00-\u9fff][A-Za-z0-9]/.test(t) || /[A-Za-z0-9][\u4e00-\u9fff]/.test(t);
    const fw = fullwidthRe.test(t);
    const cls = classifyFullwidth(t);
    if (zhEn) zhEnNoSpace += 1;
    if (fw) fullwidthAscii += 1;
    // 与中英混排分开维护样例池：否则中英混排行会挤占全角问题的样例，
    // 使 low 缺陷的 message 拼不出可定位的行号。
    if (cls.alnum > 0 || cls.space > 0) {
      fullwidthProblem += 1;
      if (problemSamples.length < sampleLimit) {
        const parts = [];
        if (cls.alnum > 0) parts.push(`全角字母数字 ×${cls.alnum}`);
        if (cls.space > 0) parts.push(`全角空格 ×${cls.space}`);
        problemSamples.push({ line: i + 1, message: parts.join(" + "), excerpt: t.trim().slice(0, 120) });
      }
    }
    if ((zhEn || fw) && samples.length < sampleLimit) {
      const msg = zhEn && fw ? "中英文混排缺空格 + 全角ASCII" : zhEn ? "中英文混排缺空格" : "全角ASCII/全角空格";
      samples.push({ line: i + 1, message: msg, excerpt: t.trim().slice(0, 120) });
    }
  }
  return { zhEnNoSpace, fullwidthAscii, fullwidthProblem, samples, problemSamples };
}


// 章节关键字命中判定。英文键按「双侧词边界」匹配（被匹配项两侧须分别是行首/非字母数字
// 与行尾/非字母数字）：此前用无锚定子串正则（`new RegExp(k,"i").test(hay)`），README 写一个
// `## Contest` 就能顶替「测试命令」、`## Rebuild` 顶替「构建命令」，`PR` 也能被 "Process" 顶替。
// 中文键（不含 ASCII 字母）不存在词边界概念，保持子串包含。
//
// 副作用需知：双侧边界下英文键只命中「完整单词」，词形变化不再命中——`debug` 不匹配
// "Debugging"、`style` 不匹配 "Styling"、`test` 不匹配 "Testing"。注意 `style` 对标题
// "Code Style" 是命中的（Style 是完整单词、双侧成界），并非词形变化反例。这些必填组
// 另有中文键兜底（`调试` / `代码规范` / `测试`），真实文档不受影响。
function sectionKeyHit(hay, key) {
  const k = String(key || "");
  if (!/[A-Za-z]/.test(k)) return hay.toLowerCase().includes(k.toLowerCase());
  const esc = k.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
  // 以 `_` 结尾的键（如 `CONFIG_`）表示「部分标识符 / 前缀」——右侧 `_` 后常直接接字母
  // （`CONFIG_FOO`），严格的右边界会让它对真实标题失效（`CONFIG_` 命中不了 `## CONFIG_FOO`）。
  // 故这类键只要求左边界；其余英文键仍走双侧边界。左边界保留，防止 `MYCONFIG_X` 被顶替。
  if (/_$/.test(k)) return new RegExp(`(^|[^A-Za-z0-9])${esc}`, "i").test(hay);
  return new RegExp(`(^|[^A-Za-z0-9])${esc}([^A-Za-z0-9]|$)`, "i").test(hay);
}


function findRequiredSections(md, required) {
  const headings = [];
  const lines = md.split(/\r?\n/);
  for (const line of lines) {
    const m = line.match(/^#{1,6}\s+(.+?)\s*$/);
    if (m) headings.push(m[1].trim());
  }
  const hay = headings.join("\n");
  const missing = [];
  for (const group of required) {
    const ok = group.anyOf.some((k) => sectionKeyHit(hay, k));
    if (!ok) missing.push(group.name);
  }
  return { headings, missing };
}


// 外部 markdownlint-cli2 默认规则集与本仓库的既有排版惯例冲突严重，故不纳入 CI。
// 实测（2026-09-15，83 个文件）：共约 5900 条违规，其中 MD060（表格管道紧凑样式）
// 2194 条、MD013（行长 80）2173 条 —— 中文长行与紧凑表格是本仓库的既有风格，不是缺陷。
// 启用前需先禁用 28 条规则中的 22 条，代价与收益不成比例。
// 等价的克制方案已内置：`--fix` 覆盖 MD040/MD024/MD034/MD013(120) 四条规则。
// 若要把这四条改为「报告模式」，实测会新增 362 条 low（MD013 197 / MD024 127），
// 同样以风格偏好为主，故亦不启用。本开关保留供按需手工排查。
function runMarkdownlintCli2(files, repoRoot) {
  const bin = "npx --yes markdownlint-cli2";
  const quoted = files.map((f) => `"${toPosix(path.relative(repoRoot, f))}"`).join(" ");
  // Q-CQ-B08-007 门禁语义：markdownlint-cli2 非零退出码即视为检查失败。
  // 此前 safeExec 吞掉非零退出码导致漏报，现需把退出码一并返回，由门禁阻断。
  try {
    return {
      ok: true,
      exitCode: 0,
      output: String(execSync(`${bin} ${quoted}`, { stdio: ["ignore", "pipe", "pipe"] })).trim(),
    };
  } catch (e) {
    const out = e && e.stdout ? String(e.stdout) : "";
    const err = e && e.stderr ? String(e.stderr) : "";
    const exitCode = e && typeof e.status === "number" ? e.status : 1;
    return { ok: false, exitCode, output: (out + "\n" + err).trim() };
  }
}


function isPlaceholderText(text) {
  return /(^|\n)\s*#\s*PLACEHOLDER\b/i.test(text) || /\bPLACEHOLDER\b/i.test(text);
}


function findDefconfigPath(developMd) {
  const lines = developMd.split(/\r?\n/);
  for (const line of lines) {
    const m = line.match(/`([^`]*defconfig[^`]*)`/i);
    if (m) return m[1];
  }
  return null;
}


function findKernelConfigSnapshotPath(developMd) {
  const lines = developMd.split(/\r?\n/);
  for (const line of lines) {
    const m = line.match(/`([^`]*kernel-config[^`]*)`/i);
    if (m) return m[1];
  }
  return null;
}


function parseKernelConfigMap(text) {
  const map = new Map();
  const lines = String(text || "").split(/\r?\n/);
  for (const line of lines) {
    const m1 = line.match(/^(CONFIG_[A-Z0-9_]+)=(.+?)\s*$/);
    if (m1) {
      map.set(m1[1], m1[2]);
      continue;
    }
    const m2 = line.match(/^#\s*(CONFIG_[A-Z0-9_]+)\s+is\s+not\s+set\s*$/);
    if (m2) {
      map.set(m2[1], "n");
    }
  }
  return map;
}


function parseKernelConfigPolicyFromConstraints(md) {
  const lines = String(md || "").split(/\r?\n/);
  let inBlock = false;
  let section = null;
  const must = new Set();
  const optional = new Set();
  const forbidden = new Set();

  for (const raw of lines) {
    const line = raw.trim();
    if (!inBlock) {
      if (line === "DOCSYNC_KERNEL_CONFIG_POLICY") inBlock = true;
      continue;
    }
    if (line.startsWith("```")) break;
    if (!line) continue;
    if (line === "[MUST]") {
      section = "must";
      continue;
    }
    if (line === "[OPTIONAL]") {
      section = "optional";
      continue;
    }
    if (line === "[FORBIDDEN]") {
      section = "forbidden";
      continue;
    }
    if (line.startsWith("#")) continue;
    if (!/^CONFIG_[A-Z0-9_]+$/.test(line)) continue;
    if (section === "must") must.add(line);
    else if (section === "optional") optional.add(line);
    else if (section === "forbidden") forbidden.add(line);
  }

  return {
    must: Array.from(must),
    optional: Array.from(optional),
    forbidden: Array.from(forbidden),
    enabled: must.size + optional.size + forbidden.size > 0,
  };
}


function parseConfigItems(text) {
  const out = new Set();
  const lines = text.split(/\r?\n/);
  for (const line of lines) {
    const re = /\b(CONFIG_[A-Z0-9_]+)\b/g;
    let m;
    while ((m = re.exec(line)) !== null) out.add(m[1]);
  }
  return out;
}

module.exports = {
  trimBareUrl,
  toPosix,
  isHttpUrl,
  stripInlineCode,
  splitMarkdownBlocks,
  normalizeHeadingText,
  slugifyHeadingForGitHub,
  collectAnchors,
  isLikelyTableLine,
  isListLine,
  wrapLongLine,
  inferFenceLang,
  fixMarkdown,
  classifyFullwidth,
  scanTextConventions,
  sectionKeyHit,
  findRequiredSections,
  runMarkdownlintCli2,
  isPlaceholderText,
  findDefconfigPath,
  findKernelConfigSnapshotPath,
  parseKernelConfigMap,
  parseKernelConfigPolicyFromConstraints,
  parseConfigItems,
};
