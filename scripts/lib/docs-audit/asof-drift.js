"use strict";

// as_of 漂移检查（low，不阻断）：
// DOC_STANDARD §1.2 要求 living 文档改正文时同步更新 as_of；该要求此前完全靠人工。
// 这里以「最后一次触及该文件的提交」为基准：若提交日期晚于 as_of，且该提交对正文
// （frontmatter 之外）产生了非空白增删，则提示 as_of 可能未更新。
// 纯排版（仅空白/行尾）提交不提示；git 不可用或文件未跟踪时静默跳过。

const { execFileSync } = require("child_process");

const cache = new Map();
const baseCache = new Map();
const changedFilesCache = new Map();

function git(repoRoot, args) {
  return execFileSync("git", args, {
    cwd: repoRoot,
    encoding: "utf8",
    stdio: ["ignore", "pipe", "ignore"],
  });
}

function resolveBase(repoRoot, head) {
  const key = `${repoRoot}\0${head}`;
  if (baseCache.has(key)) return baseCache.get(key);
  let base = null;
  try {
    base = git(repoRoot, ["merge-base", "HEAD", "origin/master"]).trim() || null;
  } catch (_) {
    base = null;
  }
  // push 到 master（或单提交仓库）时 merge-base == HEAD，diff 恒为空；回退到 HEAD^。
  if (!base || base === head) {
    try {
      base = git(repoRoot, ["rev-parse", "HEAD^"]).trim() || null;
    } catch (_) {
      base = null;
    }
  }
  baseCache.set(key, base);
  return base;
}

function normalizeChanged(names) {
  return String(names)
    .split(/\r?\n/)
    .filter(Boolean)
    .map((name) => name.replace(/\\/g, "/"));
}

function getChangedFilesSet(repoRoot, head) {
  const key = `${repoRoot}\0${head}`;
  if (changedFilesCache.has(key)) return changedFilesCache.get(key);
  const changed = new Set();
  const base = resolveBase(repoRoot, head);
  if (base) {
    try {
      for (const name of normalizeChanged(git(repoRoot, ["diff", "--name-only", `${base}..HEAD`]))) {
        changed.add(name);
      }
    } catch (_) { /* 历史不可用：继续看工作区 */ }
  }
  try {
    for (const name of normalizeChanged(git(repoRoot, ["diff", "--name-only", "HEAD"]))) {
      changed.add(name);
    }
  } catch (_) { /* 工作区不可读：仅用已提交集合 */ }
  changedFilesCache.set(key, changed);
  return changed;
}

function isChangedInBranch(repoRoot, head, rel) {
  return getChangedFilesSet(repoRoot, head).has(rel.replace(/\\/g, "/"));
}

function diffTouchesAsOf(diff) {
  return String(diff).split(/\r?\n/).some((line) => /^\+as_of=/.test(line));
}

function readMeta(md) {
  const m = String(md).match(/<!--\s*DOCSYNC_DOC\s*\n([\s\S]*?)-->/);
  if (!m) return null;
  const meta = {};
  for (const line of m[1].split(/\r?\n/)) {
    const kv = line.match(/^\s*([A-Za-z_]+)\s*=\s*(.*?)\s*$/);
    if (kv) meta[kv[1]] = kv[2];
  }
  return meta;
}

const META_LINE = /^(type|status|as_of)=/;

function hasSubstantiveBodyChange(diff) {
  const added = [];
  const removed = [];
  let inFrontmatter = false;
  for (const raw of String(diff).split(/\r?\n/)) {
    if (!raw || raw.startsWith("diff --git") || raw.startsWith("index ")
        || raw.startsWith("--- ") || raw.startsWith("+++ ") || raw.startsWith("@@")) {
      continue;
    }
    if (raw[0] !== "+" && raw[0] !== "-") continue;
    const body = raw.slice(1);
    if (body.includes("<!-- DOCSYNC_DOC")) {
      inFrontmatter = raw[0] === "+" ? true : inFrontmatter;
      continue;
    }
    if (body.trim() === "-->") {
      inFrontmatter = false;
      continue;
    }
    if (inFrontmatter || META_LINE.test(body.trim())) continue;
    const normalized = body.trim().replace(/\s+/g, " ");
    if (!normalized) continue;
    (raw[0] === "+" ? added : removed).push(normalized);
  }
  // 纯粹空白/换行差异：增删行规范化后完全相同 ⇒ 视为排版调整。
  return added.sort().join("\n") !== removed.sort().join("\n");
}

function todayIso() {
  const d = new Date();
  const m = String(d.getMonth() + 1).padStart(2, "0");
  const day = String(d.getDate()).padStart(2, "0");
  return `${d.getFullYear()}-${m}-${day}`;
}

function auditAsOfDrift(rel, md, repoRoot) {
  const meta = readMeta(md);
  if (!meta || meta.status !== "living" || !/^\d{4}-\d{2}-\d{2}$/.test(meta.as_of || "")) {
    return [];
  }
  let head = "";
  try { head = git(repoRoot, ["rev-parse", "HEAD"]).trim(); } catch (_) { return []; }
  const key = `${repoRoot}\0${head}\0${rel}\0${meta.as_of}`;
  if (cache.has(key)) return cache.get(key);
  if (!isChangedInBranch(repoRoot, head, rel)) {
    cache.set(key, []);
    return [];
  }

  let result = [];
  try {
    // 未提交的正文变更：同样要求升 as_of。
    const workDiff = git(repoRoot, ["diff", "--unified=0", "HEAD", "--", rel]);
    // as_of 已是今天（当天就地修改）视为已更新：无法再升到「今天之后」。
    if (workDiff && meta.as_of < todayIso() && !diffTouchesAsOf(workDiff)
        && hasSubstantiveBodyChange(workDiff)) {
      result = [{
        type: "asof",
        severity: "low",
        file: rel,
        message: `living 文档正文有未提交变更，但 as_of=${meta.as_of} 未更新（DOC_STANDARD §1.2）`,
      }];
    }
    if (!result.length) {
      const log = git(repoRoot, ["log", "-1", "--format=%H%x00%cs", "--", rel]).trim();
      if (log) {
        const [sha, date] = log.split("\0");
        if (sha && date && date > meta.as_of) {
          const diff = git(repoRoot, ["show", "--format=", "--unified=0", sha, "--", rel]);
          if (!diffTouchesAsOf(diff) && hasSubstantiveBodyChange(diff)) {
            result = [{
              type: "asof",
              severity: "low",
              file: rel,
              message: `living 文档正文在 ${date} 变更，但 as_of=${meta.as_of} 未更新（DOC_STANDARD §1.2）`,
            }];
          }
        }
      }
    }
  } catch (_) {
    result = []; // git 不可用/未跟踪：不制造噪声
  }
  cache.set(key, result);
  return result;
}

module.exports = { auditAsOfDrift, hasSubstantiveBodyChange };
