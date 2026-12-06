"use strict";

// Task 5b（P-TOOL-01）：文档元数据、索引与 Agent 指南审计（自 scripts/docs-sync-audit.js 拆出，逻辑未改）。
const fs = require("fs");
const path = require("path");
const crypto = require("crypto");
const { toPosix, splitMarkdownBlocks } = require("./text-format");
const { safeExec, shouldSkipVersionPath } = require("./version-freshness");


// 不要求文档元数据的「非项目文档」：第三方内容与工具配置（规范见 docs/DOC_STANDARD.md §1.4）。
// 这是唯一保留的按路径豁免概念 —— 一份文档是否豁免「跟随代码更新」的检查，不再由它
// 放在哪个目录决定，而由它头部的 status 自述决定（见 isLivingDoc）。
// 目录前缀条目以 `/` 结尾；文件级条目（不以 `/` 结尾）由 auditDocMetaExemptList 自检存在性，
// 防止清单里再长出指向已删除文件的死条目（历史上有两条根级工作台账已不存在）。
const DOC_META_EXEMPT_PATTERNS = [
  "deps/",
  "src/service/third_party/",
  ".claude/agents/",
];


// 「例外优先」于整树豁免：`src/service/third_party/**` 整树豁免，但本仓自撰的台账
// `civetweb/LEDGER.md` 仍需元数据块（docs/DOC_STANDARD.md §1.4 明确点名，type=security）。
const DOC_META_EXEMPT_UNLESS = [
  "src/service/third_party/civetweb/LEDGER.md",
];


// 文档元数据块（规范见 docs/DOC_STANDARD.md §1）。
// 它是「这份文档是什么 / 是否还需跟随代码」的唯一权威声明。此前的做法是按目录豁免
// （TIMEPOINT_DOC_PATTERNS）——把文档挪进 docs/research/ 即可免检，惩罚为 0，
// 是个实际生效的后门；改由自述决定后，豁免变成一处 review 时可见的声明。
const DOC_META_START = "<!-- DOCSYNC_DOC";

const DOC_META_TYPES = new Set([
  "guide",
  "architecture",
  "design",
  "plan",
  "audit",
  "research",
  "security",
  "runbook",
  "reference",
  "process",
]);

const DOC_META_STATUSES = new Set(["living", "snapshot", "frozen", "placeholder"]);


// 元数据块必须位于文件前 DOC_META_HEAD_LINES 行内（docs/DOC_STANDARD.md §1.3）。
const DOC_META_HEAD_LINES = 20;


// 取全文前 n 行的原始前缀（保留原换行），使 indexOf 偏移与全文对齐
// （若按换行符分割再拼接会归一化 CRLF，使偏移错位）。
function headLinesPrefix(md, n) {
  let end = 0;
  for (let i = 0; i < n; i += 1) {
    const nl = md.indexOf("\n", end);
    if (nl < 0) return md;
    end = nl + 1;
  }
  return md.slice(0, end);
}


// 只在前 DOC_META_HEAD_LINES 行内查找起始标记（此前是全文 indexOf，把块藏在正文
// 任意位置也算通过，与 §1.3「必须在文件最顶部、前 20 行内」不符）。闭合符仍在全文
// 查找，容忍块尾越过第 20 行。
function parseDocMeta(md) {
  const head = headLinesPrefix(md, DOC_META_HEAD_LINES);
  const start = head.indexOf(DOC_META_START);
  if (start < 0) return null;
  const end = md.indexOf("-->", start);
  if (end < 0) return null;
  const body = md.slice(start + DOC_META_START.length, end);
  const meta = {};
  for (const line of body.split(/\r?\n/)) {
    const m = line.trim().match(/^([a-z0-9_]+)\s*=\s*(.+)$/i);
    if (m) meta[m[1]] = m[2].trim();
  }
  return meta;
}


// 非围栏文本内 DOCSYNC_DOC 起始标记的数量与首个所在行号（1-based，未出现为 -1）。
// 围栏内的示例块（如 docs/DOC_STANDARD.md §1 自身的示范）不计入，否则规格文档会误报「多个块」。
function analyzeDocMetaMarkers(md) {
  let count = 0;
  let firstLine = -1;
  let lineNo = 1;
  for (const block of splitMarkdownBlocks(md)) {
    if (block.type !== "text") {
      lineNo += block.lines.length;
      continue;
    }
    for (const line of block.lines) {
      if (line.includes(DOC_META_START)) {
        count += 1;
        if (firstLine < 0) firstLine = lineNo;
      }
      lineNo += 1;
    }
  }
  return { count, firstLine };
}


// 回写比对校验日历日期：本机 node 下 `new Date(Date.UTC(2026,1,31))` 会 rollover 成
// 3-03 而非 Invalid Date，单看 Date.parse 是否 NaN 会把 2026-02-31 当成合法 —— 必须
// 逐项回写年月日比对。
function isCalendarDate(value) {
  const m = /^(\d{4})-(\d{2})-(\d{2})$/.exec(String(value || ""));
  if (!m) return false;
  const y = Number(m[1]);
  const mo = Number(m[2]);
  const d = Number(m[3]);
  const dt = new Date(Date.UTC(y, mo - 1, d));
  return dt.getUTCFullYear() === y && dt.getUTCMonth() === mo - 1 && dt.getUTCDate() === d;
}


// 该文件是否属于「需要文档元数据守卫」的项目文档。
// 例外优先：整树豁免里被 §1.4 点名的自撰台账仍要求元数据。
function requiresDocMeta(rel) {
  if (shouldSkipVersionPath(rel, DOC_META_EXEMPT_UNLESS)) return true;
  return !shouldSkipVersionPath(rel, DOC_META_EXEMPT_PATTERNS);
}


// 活文档 = 声明 status=living。缺少元数据时保守地按 living 处理（缺失本身由
// doc-meta 规则单独报错），避免一个坏掉的块顺带关掉两条检查。
function isLivingDoc(md) {
  const meta = parseDocMeta(md);
  if (!meta) return true;
  return (meta.status || "living") === "living";
}


// 元数据块校验：存在、唯一、位于前 20 行、type/status 在闭集内、as_of 为合法日历日期。
function auditDocMeta(rel, md) {
  const defects = [];
  const push = (message) => defects.push({ type: "doc-meta", severity: "high", file: rel, message });
  const { count: markerCount, firstLine } = analyzeDocMetaMarkers(md);
  if (markerCount === 0) {
    push("缺少 DOCSYNC_DOC 元数据块（规范见 docs/DOC_STANDARD.md）");
    return defects;
  }
  if (markerCount > 1) {
    push(`DOCSYNC_DOC 元数据块出现 ${markerCount} 次，只能有一个（规范见 docs/DOC_STANDARD.md §1.3）`);
  }
  if (firstLine > DOC_META_HEAD_LINES) {
    push(`DOCSYNC_DOC 元数据块位于第 ${firstLine} 行，须在前 ${DOC_META_HEAD_LINES} 行内（规范见 docs/DOC_STANDARD.md §1.3）`);
  }
  const meta = parseDocMeta(md);
  if (!meta) {
    // 标记存在却解析不出块：只可能是块未闭合（起始行在前 20 行内时）。
    if (firstLine > 0 && firstLine <= DOC_META_HEAD_LINES) {
      push("DOCSYNC_DOC 元数据块未闭合（规范见 docs/DOC_STANDARD.md §1.3）");
    }
    return defects;
  }
  if (!DOC_META_TYPES.has(meta.type)) {
    push(`元数据 type 非法：${meta.type || "缺失"}（合法值：${[...DOC_META_TYPES].join(" / ")}）`);
  }
  if (!DOC_META_STATUSES.has(meta.status)) {
    push(`元数据 status 非法：${meta.status || "缺失"}（合法值：${[...DOC_META_STATUSES].join(" / ")}）`);
  }
  if (!isCalendarDate(meta.as_of)) {
    push(`元数据 as_of 非法：${meta.as_of || "缺失"}（需 YYYY-MM-DD 且为日历上存在的日期）`);
  }
  return defects;
}


// 豁免清单自检：文件级条目（不以 `/` 结尾者）必须真实存在，否则是死条目。
// 目录前缀条目（以 `/` 结尾）不检查存在性（目录可能按需创建）。
//
// 默认入参含 DOC_META_EXEMPT_UNLESS 的文件级条目（如 civetweb/LEDGER.md）——它们才是
// 文件级的、真正需要防「指向已删文件」的那批。按当前清单，DOC_META_EXEMPT_PATTERNS
// 的项全部以 `/` 结尾（前瞻性守卫，不参与存在性自检），故实际被检的是 UNLESS 的文件级项。
function auditDocMetaExemptList(repoRoot, patterns = [...DOC_META_EXEMPT_PATTERNS, ...DOC_META_EXEMPT_UNLESS]) {
  const defects = [];
  for (const raw of patterns) {
    const pattern = String(raw || "");
    if (!pattern || pattern.endsWith("/")) continue;
    const rel = toPosix(pattern);
    if (!fs.existsSync(path.resolve(repoRoot, rel))) {
      defects.push({
        type: "doc-meta-exempt",
        severity: "low",
        file: "scripts/docs-sync-audit.js",
        message: `元数据豁免清单的文件级条目不存在（死条目）：${pattern}`,
      });
    }
  }
  return defects;
}


// 索引里被引用的 .md 路径（反引号与 markdown 链接两种写法），按 docs/ 相对解析。
// 裸文件名只在它确实指向 docs/ 下的文件时才计入 —— 否则索引里顺带提到的
// `.claude/agents/android.md`、`FULL_PROJECT_AUDIT_….md` 之类会被误判成 docs/android.md。
function collectIndexEntries(indexMd, repoRoot) {
  const raw = new Set();
  let m;
  const tickRe = /`([^`]+)`/g;
  while ((m = tickRe.exec(indexMd))) raw.add(m[1].trim());
  const linkRe = /\[[^\]]*]\(([^)]+)\)/g;
  while ((m = linkRe.exec(indexMd))) {
    const href = m[1].trim();
    if (!/^https?:/i.test(href)) raw.add(href.replace(/#.*$/, ""));
  }
  const resolved = new Set();
  for (const r of raw) {
    if (!/\.md$/i.test(r)) continue;
    const rel = toPosix(path.posix.normalize(path.posix.join("docs", r)));
    const bare = !r.includes("/");
    if (bare && !fs.existsSync(path.resolve(repoRoot, rel))) continue;
    resolved.add(rel);
  }
  return resolved;
}


// 索引完整性（双向差集）：漏登 → high；索引条目指向不存在的文件 → medium。
// docs/index.md 此前自称受门禁保护，实际上完全不受检查——这条规则让它名副其实。
function auditDocIndex(indexMd, repoRoot, docFiles) {
  const defects = [];
  const indexed = collectIndexEntries(indexMd, repoRoot);
  for (const rel of docFiles) {
    if (!requiresDocMeta(rel)) continue;
    if (!indexed.has(rel)) {
      defects.push({
        type: "doc-index",
        severity: "high",
        file: rel,
        message: "未登记进 docs/index.md（规范见 docs/DOC_STANDARD.md §5）",
      });
    }
  }
  for (const rel of indexed) {
    if (fs.existsSync(path.resolve(repoRoot, rel))) continue;
    defects.push({
      type: "doc-index",
      severity: "medium",
      file: "docs/index.md",
      message: `索引条目指向不存在的文件：${rel}`,
    });
  }
  return defects;
}


const AGENT_GUIDE_FACTS_START = "<!-- DOCSYNC_AGENT_GUIDE_FACTS";

const AGENT_GUIDE_SHARED_START = "<!-- DOCSYNC_SHARED_GUIDE_START -->";

const AGENT_GUIDE_SHARED_END = "<!-- DOCSYNC_SHARED_GUIDE_END -->";


function parseAgentGuideFacts(md) {
  const start = md.indexOf(AGENT_GUIDE_FACTS_START);
  if (start < 0) return null;
  const end = md.indexOf("-->", start);
  if (end < 0) return null;
  const facts = {};
  const body = md.slice(start + AGENT_GUIDE_FACTS_START.length, end);
  for (const line of body.split(/\r?\n/)) {
    const match = line.trim().match(/^([a-z0-9_]+)\s*=\s*(.+)$/i);
    if (match) facts[match[1]] = match[2].trim();
  }
  return facts;
}


function extractSharedGuide(md) {
  const start = md.indexOf(AGENT_GUIDE_SHARED_START);
  const end = md.indexOf(AGENT_GUIDE_SHARED_END);
  if (start < 0 || end < 0 || end < start) return null;
  return md.slice(start + AGENT_GUIDE_SHARED_START.length, end).trim();
}


function extractWorkflowJobBlock(yaml, jobName) {
  const lines = yaml.split(/\r?\n/);
  const start = lines.findIndex((line) => new RegExp(`^  ${jobName}:\\s*$`).test(line));
  if (start < 0) return "";
  const block = [];
  for (let i = start + 1; i < lines.length; i += 1) {
    if (/^  [A-Za-z0-9_-]+:\s*$/.test(lines[i])) break;
    block.push(lines[i]);
  }
  return block.join("\n");
}


function detectAgentGuideFacts(repoRoot) {
  const read = (relativePath) => {
    const fullPath = path.join(repoRoot, relativePath);
    return fs.existsSync(fullPath) ? fs.readFileSync(fullPath, "utf8") : "";
  };
  const wrapper = read("gradle/wrapper/gradle-wrapper.properties");
  const workflow = read(".github/workflows/ci.yml");
  const androidJob = extractWorkflowJobBlock(workflow, "android");
  const windowsJob = extractWorkflowJobBlock(workflow, "windows");
  const gradleMatch = wrapper.match(/distributions\/(gradle-[0-9][A-Za-z0-9.-]*)-bin\.zip/);
  const javaMatch = androidJob.match(/java-version:\s*['\"]?([0-9]+)['\"]?/);
  const customRunners = [
    "tests/cpp/face_infer_unit_tests_main.cpp",
    "tests/win/win_unit_tests_main.cpp",
    "tests/cpp/ncnn_precision_test.cpp",
  ];
  // 这是仓库内框架的集合事实，单个工具改为独立 main 不会消除其他 bool 运行器。
  const hasCustomBool = customRunners.some((file) => /TestCase/.test(read(file)));
  const coreUnitMain = read("tests/cpp/core_unit_tests_main.cpp");
  const hasGoogleTest = /#include\s*<gtest\/gtest\.h>/.test(coreUnitMain) &&
    /RUN_ALL_TESTS\s*\(/.test(coreUnitMain) &&
    /add_executable\(core_gtest_tests/.test(read("CMakeLists.txt"));

  return {
    gradle_wrapper: gradleMatch ? gradleMatch[1] : "unknown",
    android_ci_java: javaMatch ? javaMatch[1] : "unknown",
    windows_ci_events: /github\.event_name\s*==\s*['"]pull_request['"]/.test(windowsJob) &&
      /github\.event_name\s*==\s*['"]push['"]/.test(windowsJob)
      ? "pull_request,push"
      : "unknown",
    windows_ci_workflow_dispatch: windowsJob.includes("workflow_dispatch") ? "true" : "false",
    test_frameworks: hasCustomBool && hasGoogleTest ? "custom_bool,googletest" : "unknown",
    merge_strategy: "squash_and_merge",
  };
}


function guideDefect(file, rule, message) {
  return { type: "agent-guide", severity: "high", file, rule, message };
}


function auditAgentGuides(repoRoot) {
  const expectedFacts = detectAgentGuideFacts(repoRoot);
  const guides = ["AGENTS.md", "CLAUDE.md"];
  const defects = [];
  const parsed = {};
  const shared = {};

  for (const file of guides) {
    const fullPath = path.join(repoRoot, file);
    if (!fs.existsSync(fullPath)) {
      defects.push(guideDefect(file, "agent_guide_missing", "缺少助手指南文件"));
      continue;
    }
    const md = fs.readFileSync(fullPath, "utf8");
    parsed[file] = parseAgentGuideFacts(md);
    shared[file] = extractSharedGuide(md);
    if (!parsed[file]) {
      defects.push(guideDefect(file, "agent_guide_facts_missing", "缺少 DOCSYNC_AGENT_GUIDE_FACTS 事实块"));
      continue;
    }
    for (const [key, expected] of Object.entries(expectedFacts)) {
      if (parsed[file][key] !== expected) {
        defects.push(guideDefect(file, "agent_guide_fact_drift", `事实 ${key} 应为 ${expected}，当前为 ${parsed[file][key] || "缺失"}`));
      }
    }
    if (shared[file] === null) {
      defects.push(guideDefect(file, "agent_guide_shared_missing", "缺少 DOCSYNC_SHARED_GUIDE_START/END 共享区间"));
    }
  }

  if (shared["AGENTS.md"] !== undefined && shared["CLAUDE.md"] !== undefined &&
      shared["AGENTS.md"] !== null && shared["CLAUDE.md"] !== null &&
      sha256Hex(shared["AGENTS.md"]) !== sha256Hex(shared["CLAUDE.md"])) {
    defects.push(guideDefect("CLAUDE.md", "agent_guide_mirror_drift", "共享指南正文与 AGENTS.md 不一致"));
  }

  return { expectedFacts, defects };
}


function sha256Hex(s) {
  return crypto.createHash("sha256").update(String(s)).digest("hex");
}

module.exports = {
  DOC_META_EXEMPT_PATTERNS,
  DOC_META_EXEMPT_UNLESS,
  DOC_META_START,
  DOC_META_TYPES,
  DOC_META_STATUSES,
  DOC_META_HEAD_LINES,
  headLinesPrefix,
  parseDocMeta,
  analyzeDocMetaMarkers,
  isCalendarDate,
  requiresDocMeta,
  isLivingDoc,
  auditDocMeta,
  auditDocMetaExemptList,
  collectIndexEntries,
  auditDocIndex,
  AGENT_GUIDE_FACTS_START,
  AGENT_GUIDE_SHARED_START,
  AGENT_GUIDE_SHARED_END,
  parseAgentGuideFacts,
  extractSharedGuide,
  extractWorkflowJobBlock,
  detectAgentGuideFacts,
  guideDefect,
  auditAgentGuides,
  sha256Hex,
};
