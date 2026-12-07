"use strict";

// Task 5b（P-TOOL-01）：版本新鲜度与 git 辅助（自 scripts/docs-sync-audit.js 拆出，逻辑未改）。
const { execSync } = require("child_process");
const { toPosix } = require("./text-format");

function nowIsoLocal() {
  const d = new Date();
  const pad = (n) => String(n).padStart(2, "0");
  return (
    `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}` +
    `T${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`
  );
}


function safeExec(cmd) {
  try {
    return String(execSync(cmd, { stdio: ["ignore", "pipe", "pipe"] })).trim();
  } catch (e) {
    const out = e && e.stdout ? String(e.stdout) : "";
    const err = e && e.stderr ? String(e.stderr) : "";
    return (out + "\n" + err).trim();
  }
}


// 文档滞后基准的「代码路径」集合：文档描述的就是这些内容，只有它们变化才可能让文档陈旧。
// 不能用 `git log --merges` 作基准——本项目用 squash merge，master 上的 merge commit
// 只来自偶发的 `git pull`，基准会长期冻结（2026-09 曾因此产生 45 个假阳性 high 缺陷）。
const CODE_BASELINE_PATHS = [
  "src/",
  "app/",
  "web/src/",
  "tests/",
  "scripts/",
  "cmake/",
  ".github/",
  "gradle/",
  "config/",
  "CMakeLists.txt",
];


// 时间戳只能提示「该复核了」，无法证明内容陈旧（改一个字符即可让文档「通过」），
// 因此 version 缺陷定为 low：进报告作为复核清单，但不阻断门禁。
const VERSION_LAG_THRESHOLD_DAYS = 7;


// 严格校验 YYYY-MM-DD 为真实日历日期，返回 UTC 秒时间戳；非法返回 null。
// new Date("2026-02-31") 会 rollover 成 3-03 而非 Invalid Date，故必须回写比对。
function parseCalendarDateUtc(raw) {
  const m = /^(\d{4})-(\d{2})-(\d{2})$/.exec(String(raw || "").trim());
  if (!m) return null;
  const [y, mo, d] = m.slice(1).map(Number);
  const ts = Date.UTC(y, mo - 1, d);
  const dt = new Date(ts);
  if (dt.getUTCFullYear() !== y || dt.getUTCMonth() !== mo - 1 || dt.getUTCDate() !== d) {
    return null;
  }
  return Math.floor(ts / 1000);
}


function extractHeadUpdateTime(md) {
  // 只认文档头部（前 60 行）的元数据，正文里出现的日期不算。
  // 先归一化：剥掉粗体标记、行首引用符与列表符号，使 `**更新日期**:`、`> **最后复核**:`、
  // `- 最后复核：` 等写法与纯文本写法走同一条正则（此前 `[\s]*[:：]` 被 `**` 卡住，
  // 导致仓库里 15 个文件写的是 `**更新日期**: YYYY-MM-DD` 却完全不被识别）。
  const rawHead = md.split(/\r?\n/).slice(0, 60).join("\n");
  const head = md
    .split(/\r?\n/)
    .slice(0, 60)
    .map((l) => l.replace(/\*\*/g, "").replace(/^\s*[>-]\s*/, ""))
    .join("\n");
  const labels = ["最后更新", "更新时间", "更新日期", "最后复核"];
  const patterns = [
    ...labels.map((l) => new RegExp(`${l}[ \\t]*[:：][ \\t]*([0-9]{4}-[0-9]{2}-[0-9]{2})`, "i")),
    /last\s+updated[ \t]*[:：][ \t]*([0-9]{4}-[0-9]{2}-[0-9]{2})/i,
  ];
  // 命中优先级 = 标签在 labels 中的顺序；同一头部含多个标签时取先列出的那个（确定性）。
  for (const re of patterns) {
    const m = head.match(re);
    if (m) {
      const [y, mo, d] = m[1].split("-").map(Number);
      // 用 UTC 解释日期：基准时间戳来自 git（UTC），此处若按本地时区解释会产生
      // 恒定的 8 小时偏差，使同一文档在 Windows 本地与 ubuntu CI 上判定不一致。
      return Math.floor(Date.UTC(y, mo - 1, d) / 1000);
    }
  }
  // 回落：DOCSYNC_DOC 元数据块内的 as_of=YYYY-MM-DD（3A 治本，优先级低于所有显式标签）。
  // 只认注释块内部的取值；正文里出现的 as_of= 不算，非法日历日期同样拒绝。
  const block = rawHead.match(/<!--\s*DOCSYNC_DOC\s*([\s\S]*?)-->/);
  if (block) {
    const m = block[1].match(/(?:^|\n)[ \t]*as_of[ \t]*=[ \t]*(\d{4}-\d{2}-\d{2})[ \t]*(?:\r?\n|$)/);
    if (m) return parseCalendarDateUtc(m[1]);
  }
  return null;
}


function getGitFileLastCommitTs(filePath) {
  const p = toPosix(filePath);
  const out = safeExec(`git log -n 1 --format=%ct -- "${p}"`);
  const n = Number(out);
  return Number.isFinite(n) && n > 0 ? n : null;
}


function getMainBranchName() {
  const hasMain = safeExec("git rev-parse --verify main").includes("fatal") ? false : true;
  if (hasMain) return "main";
  const hasMaster = safeExec("git rev-parse --verify master").includes("fatal") ? false : true;
  if (hasMaster) return "master";
  const out = safeExec("git branch --show-current");
  return out || "main";
}


// 保留旧基准实现，仅供对照/测试使用，主流程已改用 getCodeBaselineTs。
function getLastMergeTs(branch) {
  const out = safeExec(`git log ${branch} --merges -n 1 --format=%ct`);
  const n = Number(out);
  if (Number.isFinite(n) && n > 0) return n;
  const out2 = safeExec(`git log ${branch} -n 1 --format=%ct`);
  const n2 = Number(out2);
  return Number.isFinite(n2) && n2 > 0 ? n2 : null;
}


// 基准 = 最近一次触及「代码路径」的提交。语义是：代码变了，描述它的文档可能就旧了。
// 取不到时回退到全仓最后一次提交（而非返回 null），否则整个 version 检查会静默失效。
// runGit 可注入，使测试能断言命令内容（本次回归的本质就是「调错了 git 命令」）。
function getCodeBaselineTs(branch, runGit = safeExec) {
  const pathspecs = CODE_BASELINE_PATHS.map((p) => `"${p}"`).join(" ");
  const out = runGit(`git log ${branch} -n 1 --format=%ct -- ${pathspecs}`);
  const n = Number(out);
  if (Number.isFinite(n) && n > 0) return n;
  const out2 = runGit(`git log ${branch} -n 1 --format=%ct`);
  const n2 = Number(out2);
  return Number.isFinite(n2) && n2 > 0 ? n2 : null;
}


function dayDiff(aTs, bTs) {
  return Math.floor((aTs - bTs) / 86400);
}


// null 安全：基准或文档时间戳缺失时返回 null（而非 NaN），由调用方跳过该检查。
function computeLagDays(baselineTs, usedTs) {
  if (!baselineTs || !usedTs) return null;
  return dayDiff(baselineTs, usedTs);
}


function isVersionStale(lagDays, threshold = VERSION_LAG_THRESHOLD_DAYS) {
  return lagDays !== null && lagDays > threshold;
}


// 段匹配而非子串匹配：避免 `docs/bsp/kernel-config/` 连带豁免
// `docs/bsp/kernel-config-notes.md` 这类同前缀不同目录的文档。
// 空模式必须不匹配任何路径（裸 `rel.includes("")` 恒真，会静默豁免全部文档）。
function shouldSkipVersionPath(rel, patterns) {
  const p = toPosix(rel);
  return patterns.some((raw) => {
    const norm = toPosix(String(raw || "")).replace(/\/+$/, "");
    if (!norm) return false;
    return p === norm || p.startsWith(`${norm}/`);
  });
}

module.exports = {
  nowIsoLocal,
  safeExec,
  CODE_BASELINE_PATHS,
  VERSION_LAG_THRESHOLD_DAYS,
  extractHeadUpdateTime,
  getGitFileLastCommitTs,
  getMainBranchName,
  getLastMergeTs,
  getCodeBaselineTs,
  dayDiff,
  computeLagDays,
  isVersionStale,
  shouldSkipVersionPath,
};
