"use strict";

// Task 5b（P-TOOL-01）：安全文件执行器与快照/计划原语（自 scripts/clean-repo-junk.js 拆出，逻辑未改）。
const fs = require("fs");
const fsp = require("fs/promises");
const path = require("path");
const crypto = require("crypto");
const readline = require("readline");
const { createSnapshotIO } = require("../snapshot-io");
const {
  toPosixPath,
  normalizePattern,
  escapeRegExp,
  globToRegExp,
  isGlobMatch,
  isSubPath,
  isSameOrSubPath,
  safeRelPath,
  formatBytes,
  createDefaultSnapshotOptions,
  normalizeSnapshotOptions,
  makeSnapshotLabel,
  shouldSkipDirName,
  segmentGlobToRegExp,
  toAbsPath,
  isProtectedByExtension,
  joinReasons,
  defaultConfig,
} = require("./policy");


function createRunId() {
  const now = new Date();
  const stamp =
    `${now.getFullYear()}` +
    `${String(now.getMonth() + 1).padStart(2, "0")}` +
    `${String(now.getDate()).padStart(2, "0")}` +
    `T${String(now.getHours()).padStart(2, "0")}` +
    `${String(now.getMinutes()).padStart(2, "0")}` +
    `${String(now.getSeconds()).padStart(2, "0")}`;
  const rand = crypto.randomBytes(3).toString("hex");
  return `${stamp}-${rand}`;
}


async function pathExists(p) {
  try {
    await fsp.access(p);
    return true;
  } catch {
    return false;
  }
}


async function statSafe(p, io = fsp) {
  try {
    return await io.lstat(p);
  } catch {
    return null;
  }
}


async function ensureDir(p) {
  await fsp.mkdir(p, { recursive: true });
}


async function writeSnapshotError(outputDir, runId, cmd, stage, err) {
  const msg = err && err.stack ? err.stack : String(err);
  const p = path.join(outputDir, `snapshot-error-${makeSnapshotLabel(cmd, stage)}-${runId}.txt`);
  await writeText(p, msg);
  return p;
}


function shouldExcludeDirent(absPath, dirent, excludeDirNamesLower, excludeAbsPaths) {
  if (excludeAbsPaths && excludeAbsPaths.some((ex) => isSameOrSubPath(absPath, ex))) return true;
  if (dirent && dirent.isDirectory && dirent.isDirectory()) {
    const nameLower = String(dirent.name || "").toLowerCase();
    if (excludeDirNamesLower && excludeDirNamesLower.has(nameLower)) return true;
  }
  return false;
}


async function computeDirStatsWithExcludes(dirAbs, excludeDirNamesLower, excludeAbsPaths, io = fsp) {
  let bytes = 0;
  let filesCount = 0;
  let dirsCount = 0;
  const stack = [dirAbs];

  while (stack.length > 0) {
    const cur = stack.pop();
    if (excludeAbsPaths && excludeAbsPaths.some((ex) => isSameOrSubPath(cur, ex))) continue;
    let dirents;
    try {
      dirents = await io.readdir(cur, { withFileTypes: true });
    } catch {
      continue;
    }
    for (const d of dirents) {
      const p = path.join(cur, d.name);
      if (shouldExcludeDirent(p, d, excludeDirNamesLower, excludeAbsPaths)) continue;
      try {
        if (d.isDirectory()) {
          dirsCount += 1;
          stack.push(p);
        } else {
          const st = await io.lstat(p);
          filesCount += 1;
          if (st.isFile()) bytes += st.size;
        }
      } catch {
      }
    }
  }

  return { bytes, filesCount, dirsCount };
}


async function getPathStatsWithExcludes(absPath, excludeDirNamesLower, excludeAbsPaths, io = fsp) {
  if (excludeAbsPaths && excludeAbsPaths.some((ex) => isSameOrSubPath(absPath, ex))) return null;
  const st = await statSafe(absPath, io);
  if (!st) return null;
  if (st.isDirectory()) {
    const ds = await computeDirStatsWithExcludes(absPath, excludeDirNamesLower, excludeAbsPaths, io);
    return { kind: "dir", bytes: ds.bytes, filesCount: ds.filesCount, dirsCount: ds.dirsCount };
  }
  if (st.isFile()) {
    return { kind: "file", bytes: st.size, filesCount: 1, dirsCount: 0 };
  }
  return { kind: "other", bytes: 0, filesCount: 0, dirsCount: 0 };
}


function relPathOrFallback(absPath, repoRoot) {
  try {
    return safeRelPath(absPath, repoRoot);
  } catch {
    return toPosixPath(path.relative(repoRoot, absPath));
  }
}


async function buildTreeSnapshotText(repoRoot, opts, io = fsp) {
  const createdAt = new Date().toISOString();
  const excludeDirNamesLower = new Set((opts.excludeDirNames || []).map((s) => String(s).toLowerCase()));
  const excludeAbsPaths = Array.isArray(opts.excludeAbsPaths) ? opts.excludeAbsPaths : [];
  const maxDepth = Number.isFinite(opts.maxDepth) ? opts.maxDepth : 6;
  const maxEntries = Number.isFinite(opts.maxEntries) ? opts.maxEntries : 8000;
  const maxChildrenPerDir = Number.isFinite(opts.maxChildrenPerDir) ? opts.maxChildrenPerDir : 200;

  const lines = [];
  lines.push(`createdAt: ${createdAt}`);
  lines.push(`repoRoot: ${repoRoot}`);
  lines.push(`maxDepth: ${maxDepth}`);
  lines.push(`maxEntries: ${maxEntries}`);
  lines.push(`maxChildrenPerDir: ${maxChildrenPerDir}`);
  lines.push(`excludeDirNames: ${(opts.excludeDirNames || []).join(", ")}`);
  lines.push(
    `excludePaths: ${excludeAbsPaths
      .map((p) => relPathOrFallback(p, repoRoot))
      .map((p) => p || ".")
      .join(", ")}`
  );
  lines.push("");

  let written = 0;
  const stack = [{ abs: repoRoot, depth: 0, indent: "" }];
  while (stack.length > 0) {
    const cur = stack.pop();
    if (cur.depth > maxDepth) continue;

    let dirents;
    try {
      dirents = await io.readdir(cur.abs, { withFileTypes: true });
    } catch {
      continue;
    }

    const filtered = dirents
      .filter((d) => {
        const p = path.join(cur.abs, d.name);
        return !shouldExcludeDirent(p, d, excludeDirNamesLower, excludeAbsPaths);
      })
      .sort((a, b) => {
        const ad = a.isDirectory();
        const bd = b.isDirectory();
        if (ad !== bd) return ad ? -1 : 1;
        return String(a.name).localeCompare(String(b.name), "zh-CN");
      })
      .slice(0, maxChildrenPerDir);

    const childItems = [];
    for (const d of filtered) {
      const abs = path.join(cur.abs, d.name);
      const rel = relPathOrFallback(abs, repoRoot);
      const name = cur.abs === repoRoot ? rel : d.name;
      const suffix = d.isDirectory() ? "/" : "";
      lines.push(`${cur.indent}- ${name}${suffix}`);
      written += 1;
      if (written >= maxEntries) {
        lines.push(`${cur.indent}- ...（已截断：达到 maxEntries=${maxEntries}）`);
        return lines.join("\n");
      }
      if (d.isDirectory() && cur.depth < maxDepth) {
        childItems.push({ abs, depth: cur.depth + 1, indent: `${cur.indent}  ` });
      }
    }
    for (let i = childItems.length - 1; i >= 0; i -= 1) stack.push(childItems[i]);
  }

  return lines.join("\n");
}


async function buildDiskUsageReport(repoRoot, outputDirAbs, cfg, io = fsp) {
  const createdAt = new Date().toISOString();
  const opts = normalizeSnapshotOptions(cfg);
  const topN = opts.disk.topN;

  const excludeDirNamesLower = new Set([".git", ".trae"].map((s) => s.toLowerCase()));
  const excludeAbsPaths = [];
  if (outputDirAbs && isSameOrSubPath(outputDirAbs, repoRoot)) excludeAbsPaths.push(outputDirAbs);

  let dirents;
  try {
    dirents = await io.readdir(repoRoot, { withFileTypes: true });
  } catch {
    dirents = [];
  }

  const topLevel = [];
  for (const d of dirents) {
    const abs = path.join(repoRoot, d.name);
    if (shouldExcludeDirent(abs, d, excludeDirNamesLower, excludeAbsPaths)) continue;
    const st = await getPathStatsWithExcludes(abs, excludeDirNamesLower, excludeAbsPaths, io);
    if (!st) continue;
    topLevel.push({
      name: d.name,
      relPath: relPathOrFallback(abs, repoRoot),
      kind: st.kind,
      bytes: st.bytes,
      filesCount: st.filesCount,
      dirsCount: st.dirsCount,
    });
  }

  topLevel.sort((a, b) => b.bytes - a.bytes);
  const limitedTop = topLevel.slice(0, topN);

  const totals = topLevel.reduce(
    (acc, it) => {
      acc.bytes += Number(it.bytes) || 0;
      acc.files += Number(it.filesCount) || 0;
      acc.dirs += Number(it.dirsCount) || 0;
      return acc;
    },
    { bytes: 0, files: 0, dirs: 0 }
  );

  return {
    schemaVersion: 1,
    createdAt,
    repoRoot,
    excludes: {
      dirNames: Array.from(excludeDirNamesLower),
      paths: excludeAbsPaths.map((p) => relPathOrFallback(p, repoRoot)),
    },
    totals,
    topLevel: limitedTop,
    topN,
  };
}


function renderDiskUsageText(report) {
  const lines = [];
  lines.push(`createdAt: ${report.createdAt}`);
  lines.push(`repoRoot: ${report.repoRoot}`);
  lines.push(`排除目录: ${(report.excludes?.dirNames || []).join(", ")}`);
  lines.push(`排除路径: ${(report.excludes?.paths || []).join(", ")}`);
  lines.push(`工作区总大小: ${formatBytes(report.totals?.bytes || 0)}`);
  lines.push(`文件数: ${report.totals?.files || 0}，目录数: ${report.totals?.dirs || 0}`);
  lines.push("");
  lines.push(`Top ${report.topN} 一级目录/文件（按大小降序）:`);
  for (const it of report.topLevel || []) {
    lines.push(
      `- ${it.relPath}${it.kind === "dir" ? "/" : ""}: ${formatBytes(it.bytes)} (${it.kind}, files=${it.filesCount}, dirs=${it.dirsCount})`
    );
  }
  return lines.join("\n");
}


function diffDiskReports(before, after) {
  const bBytes = Number(before?.totals?.bytes) || 0;
  const aBytes = Number(after?.totals?.bytes) || 0;
  const deltaBytes = aBytes - bBytes;

  const beforeMap = new Map((before?.topLevel || []).map((it, idx) => [it.relPath, { ...it, rank: idx + 1 }]));
  const afterMap = new Map((after?.topLevel || []).map((it, idx) => [it.relPath, { ...it, rank: idx + 1 }]));

  const changed = [];
  const keys = new Set([...beforeMap.keys(), ...afterMap.keys()]);
  for (const k of keys) {
    const b = beforeMap.get(k) || null;
    const a = afterMap.get(k) || null;
    if (b && a) {
      const db = (Number(a.bytes) || 0) - (Number(b.bytes) || 0);
      if (db !== 0 || b.rank !== a.rank) {
        changed.push({
          relPath: k,
          before: { rank: b.rank, bytes: b.bytes },
          after: { rank: a.rank, bytes: a.bytes },
          deltaBytes: db,
        });
      }
      continue;
    }
    if (b && !a) {
      changed.push({
        relPath: k,
        before: { rank: b.rank, bytes: b.bytes },
        after: null,
        deltaBytes: -(Number(b.bytes) || 0),
      });
      continue;
    }
    if (!b && a) {
      changed.push({
        relPath: k,
        before: null,
        after: { rank: a.rank, bytes: a.bytes },
        deltaBytes: Number(a.bytes) || 0,
      });
    }
  }

  changed.sort((x, y) => Math.abs(y.deltaBytes) - Math.abs(x.deltaBytes));

  return {
    schemaVersion: 1,
    before: {
      createdAt: before?.createdAt || null,
      totalsBytes: bBytes,
      topN: before?.topN || null,
    },
    after: {
      createdAt: after?.createdAt || null,
      totalsBytes: aBytes,
      topN: after?.topN || null,
    },
    delta: {
      bytes: deltaBytes,
      formatted: {
        before: formatBytes(bBytes),
        after: formatBytes(aBytes),
        delta: `${deltaBytes >= 0 ? "+" : ""}${formatBytes(deltaBytes)}`,
        freed: `${bBytes - aBytes >= 0 ? "" : "-"}${formatBytes(Math.abs(bBytes - aBytes))}`,
      },
    },
    topLevelChanged: changed.slice(0, Math.max(10, before?.topN || 20)),
  };
}


function renderSnapshotSummaryText(meta, beforeDisk, afterDisk, diff) {
  const lines = [];
  lines.push(`runId: ${meta.runId}`);
  lines.push(`cmd: ${meta.cmd}`);
  lines.push(`dryRun: ${meta.dryRun}`);
  lines.push(`createdAt: ${meta.createdAt}`);
  lines.push("");
  lines.push(`before 工作区总大小: ${formatBytes(Number(beforeDisk?.totals?.bytes) || 0)}`);
  if (!afterDisk) {
    lines.push("after 工作区总大小: （未生成：dry-run 或执行被取消）");
    return lines.join("\n");
  }
  lines.push(`after 工作区总大小:  ${formatBytes(Number(afterDisk?.totals?.bytes) || 0)}`);
  lines.push(`总大小变化: ${diff.delta.formatted.delta}`);
  lines.push(`释放空间:   ${diff.delta.formatted.freed}`);
  lines.push("");
  lines.push("Top 一级目录/文件变化（按影响大小降序，截取前若干项）:");
  for (const it of diff.topLevelChanged || []) {
    const b = it.before ? `#${it.before.rank} ${formatBytes(it.before.bytes)}` : "(无)";
    const a = it.after ? `#${it.after.rank} ${formatBytes(it.after.bytes)}` : "(无)";
    const delta = `${it.deltaBytes >= 0 ? "+" : ""}${formatBytes(it.deltaBytes)}`;
    lines.push(`- ${it.relPath}: ${b} -> ${a} (${delta})`);
  }
  return lines.join("\n");
}


async function writeWorkspaceSnapshots(repoRoot, outputDirAbs, cfg, runId, cmd, stage) {
  const io = createSnapshotIO();
  const opts = normalizeSnapshotOptions(cfg);
  const excludeAbsPaths = [];
  if (outputDirAbs && isSameOrSubPath(outputDirAbs, repoRoot)) excludeAbsPaths.push(outputDirAbs);

  const treeText = await buildTreeSnapshotText(repoRoot, {
    maxDepth: opts.tree.maxDepth,
    maxEntries: opts.tree.maxEntries,
    maxChildrenPerDir: opts.tree.maxChildrenPerDir,
    excludeDirNames: [".git", ".trae"],
    excludeAbsPaths,
  }, io);

  const treePath = path.join(outputDirAbs, `tree-${makeSnapshotLabel(cmd, stage)}-${runId}.txt`);
  await writeText(treePath, treeText);

  const diskReport = await buildDiskUsageReport(repoRoot, outputDirAbs, cfg, io);
  const diskJsonPath = path.join(outputDirAbs, `disk-usage-${makeSnapshotLabel(cmd, stage)}-${runId}.json`);
  const diskTxtPath = path.join(outputDirAbs, `disk-usage-${makeSnapshotLabel(cmd, stage)}-${runId}.txt`);
  await writeJson(diskJsonPath, diskReport);
  await writeText(diskTxtPath, renderDiskUsageText(diskReport));

  return { treePath, diskJsonPath, diskTxtPath, diskReport };
}


function resolveErrorLogDir(repoRoot) {
  const errorLog1 = path.join(repoRoot, "ErrorLog");
  return (async () => {
    if (await pathExists(errorLog1)) return errorLog1;
    await ensureDir(errorLog1);
    return errorLog1;
  })();
}


async function loadConfig(repoRoot, configPath) {
  const base = defaultConfig();
  const p =
    configPath ||
    (await pathExists(path.join(repoRoot, "scripts", "clean-repo-junk.rules.json"))
      ? path.join(repoRoot, "scripts", "clean-repo-junk.rules.json")
      : null);
  if (!p) return { config: base, configPathUsed: null };

  const abs = path.isAbsolute(p) ? p : path.join(repoRoot, p);
  const raw = await fsp.readFile(abs, "utf8");
  const parsed = JSON.parse(raw);
  const merged = {
    ...base,
    ...parsed,
    scan: { ...base.scan, ...(parsed.scan || {}) },
    reports: {
      ...base.reports,
      ...(parsed.reports || {}),
      tree: { ...base.reports.tree, ...(parsed.reports?.tree || {}) },
      disk: { ...base.reports.disk, ...(parsed.reports?.disk || {}) },
    },
  };
  if (!merged || typeof merged !== "object") throw new Error("规则配置无效");
  if (!Array.isArray(merged.targets)) throw new Error("rules.targets 必须为数组");
  if (!Array.isArray(merged.whitelist)) throw new Error("rules.whitelist 必须为数组");
  if (!Array.isArray(merged.protect)) throw new Error("rules.protect 必须为数组");
  return { config: merged, configPathUsed: abs };
}


async function promptYesNo(question) {
  const rl = readline.createInterface({ input: process.stdin, output: process.stdout });
  const answer = await new Promise((resolve) => rl.question(question, resolve));
  rl.close();
  const a = String(answer || "").trim().toLowerCase();
  return a === "y" || a === "yes";
}


async function copyRecursive(src, dst) {
  const st = await fsp.lstat(src);
  if (st.isDirectory()) {
    await ensureDir(dst);
    const dirents = await fsp.readdir(src, { withFileTypes: true });
    for (const d of dirents) {
      await copyRecursive(path.join(src, d.name), path.join(dst, d.name));
    }
    return;
  }
  await ensureDir(path.dirname(dst));
  await fsp.copyFile(src, dst);
}


async function removeRecursive(p) {
  await fsp.rm(p, { recursive: true, force: true });
}


async function movePath(src, dst) {
  await ensureDir(path.dirname(dst));
  try {
    await fsp.rename(src, dst);
    return;
  } catch (e) {
    if (e && (e.code === "EXDEV" || e.code === "EPERM")) {
      await copyRecursive(src, dst);
      await removeRecursive(src);
      return;
    }
    throw e;
  }
}


async function uniqueQuarantinePath(quarantineBase, relPosixPath) {
  const relFs = relPosixPath.split("/").join(path.sep);
  const base = path.join(quarantineBase, "items", relFs);
  if (!(await pathExists(base))) return base;

  for (let i = 1; i <= 9999; i += 1) {
    const cand = `${base}__${i}`;
    if (!(await pathExists(cand))) return cand;
  }
  throw new Error(`无法生成唯一隔离路径: ${base}`);
}


async function writeJson(filePath, obj) {
  await ensureDir(path.dirname(filePath));
  await fsp.writeFile(filePath, JSON.stringify(obj, null, 2), "utf8");
}


async function writeText(filePath, text) {
  await ensureDir(path.dirname(filePath));
  await fsp.writeFile(filePath, text, "utf8");
}


function renderPlanText(cmd, runId, plan, outputDir, manifestPath) {
  const lines = [];
  lines.push(`runId: ${runId}`);
  lines.push(`cmd: ${cmd}`);
  lines.push(`候选项: ${plan.totals.items} 项，预估释放: ${formatBytes(plan.totals.bytes)}`);
  lines.push(`输出目录: ${outputDir}`);
  if (manifestPath) lines.push(`manifest: ${manifestPath}`);
  lines.push("");
  if (plan.refused.length > 0) {
    lines.push(`拒绝处理（保护规则命中）: ${plan.refused.length} 项`);
    for (const it of plan.refused.slice(0, 50)) {
      lines.push(`- ${it.relPath} (${formatBytes(it.bytes)}): ${it.refuseReason}`);
    }
    if (plan.refused.length > 50) lines.push(`- ... 省略 ${plan.refused.length - 50} 项`);
    lines.push("");
  }
  if (plan.skipped.length > 0) {
    lines.push(`跳过（白名单命中）: ${plan.skipped.length} 项`);
    for (const it of plan.skipped.slice(0, 50)) {
      lines.push(`- ${it.relPath}`);
    }
    if (plan.skipped.length > 50) lines.push(`- ... 省略 ${plan.skipped.length - 50} 项`);
    lines.push("");
  }
  lines.push("候选清理项（按大小降序，最多 200 项）:");
  for (const it of plan.candidates.slice(0, 200)) {
    lines.push(`- ${it.relPath} (${formatBytes(it.bytes)}) [${it.action}] (${it.ruleIds.join(", ")})`);
  }
  if (plan.candidates.length > 200) lines.push(`- ... 省略 ${plan.candidates.length - 200} 项`);
  return lines.join("\n");
}


async function findLatestManifest(outputDir) {
  let dirents;
  try {
    dirents = await fsp.readdir(outputDir, { withFileTypes: true });
  } catch {
    return null;
  }
  const candidates = dirents
    .filter((d) => d.isFile() && /^clean-manifest-.*\.json$/i.test(d.name))
    .map((d) => path.join(outputDir, d.name));

  let best = null;
  let bestMtime = 0;
  for (const p of candidates) {
    try {
      const st = await fsp.stat(p);
      const t = st.mtimeMs || 0;
      if (t > bestMtime) {
        bestMtime = t;
        best = p;
      }
    } catch {
    }
  }
  return best;
}


async function buildPlan(repoRoot, cfg, io = fsp) {
  const skipDirNames = Array.isArray(cfg.scan?.skipDirs) ? cfg.scan.skipDirs : [];
  const whitelist = cfg.whitelist.map(normalizePattern);
  const protect = cfg.protect.map(normalizePattern);
  const protectedExts = Array.isArray(cfg.protectedFileExtensions) ? cfg.protectedFileExtensions : [];

  const candidatesMap = new Map();

  for (const rule of cfg.targets) {
    if (!rule || typeof rule !== "object") continue;
    const kind = rule.kind;
    const pattern = rule.pattern;
    if (!kind || !pattern) continue;

    let matched = [];
    if (kind === "path") {
      const p = path.isAbsolute(pattern) ? pattern : path.join(repoRoot, pattern);
      if (await pathExists(p)) matched = [p];
    } else if (kind === "glob") {
      matched = await expandGlob(repoRoot, pattern, skipDirNames, io);
    } else {
      continue;
    }

    for (const absPath of matched) {
      if (!isSubPath(absPath, repoRoot)) continue;
      const rel = safeRelPath(absPath, repoRoot);
      const prev = candidatesMap.get(rel) || {
        absPath,
        relPath: rel,
        ruleIds: [],
        reasons: [],
        action: rule.action || "quarantine",
        allowInProtected: false,
      };
      prev.ruleIds = joinReasons(prev.ruleIds, [rule.id || "rule"]);
      prev.reasons = joinReasons(prev.reasons, [rule.reason || "命中规则"]);
      if (prev.action !== "delete" && rule.action === "delete") prev.action = "delete";
      if (rule.allowInProtected === true) prev.allowInProtected = true;
      candidatesMap.set(rel, prev);
    }
  }

  const candidates = [];
  const skipped = [];
  const refused = [];

  for (const item of candidatesMap.values()) {
    const rel = item.relPath;
    const whitelisted = whitelist.some((p) => isGlobMatch(rel, p));
    if (whitelisted) {
      skipped.push({ ...item, decision: "whitelist" });
      continue;
    }

    const protectedByPath = protect.some((p) => isGlobMatch(rel, p));
    const st = await getPathStats(item.absPath);
    if (!st) continue;

    const protectedByExt = st.kind === "file" && isProtectedByExtension(item.absPath, protectedExts);
    const protectedRefuse = protectedByPath && item.allowInProtected !== true;
    if (protectedRefuse || protectedByExt) {
      refused.push({
        ...item,
        kind: st.kind,
        bytes: st.bytes,
        decision: "refuse",
        refuseReason: protectedRefuse ? "命中保护规则" : "命中默认保护扩展名",
      });
      continue;
    }

    candidates.push({
      ...item,
      kind: st.kind,
      bytes: st.bytes,
      filesCount: st.filesCount,
      dirsCount: st.dirsCount,
      decision: "candidate",
    });
  }

  candidates.sort((a, b) => b.bytes - a.bytes);

  const totals = candidates.reduce(
    (acc, it) => {
      acc.items += 1;
      acc.bytes += it.bytes || 0;
      acc.files += it.filesCount || 0;
      acc.dirs += it.dirsCount || 0;
      return acc;
    },
    { items: 0, bytes: 0, files: 0, dirs: 0 }
  );

  return { candidates, skipped, refused, totals };
}


async function computeDirStats(dirAbs) {
  let bytes = 0;
  let filesCount = 0;
  let dirsCount = 0;
  const stack = [dirAbs];

  while (stack.length > 0) {
    const cur = stack.pop();
    let dirents;
    try {
      dirents = await fsp.readdir(cur, { withFileTypes: true });
    } catch {
      continue;
    }
    for (const d of dirents) {
      const p = path.join(cur, d.name);
      try {
        if (d.isDirectory()) {
          dirsCount += 1;
          stack.push(p);
        } else {
          const st = await fsp.lstat(p);
          filesCount += 1;
          if (st.isFile()) bytes += st.size;
        }
      } catch {
      }
    }
  }

  return { bytes, filesCount, dirsCount };
}


async function getPathStats(absPath) {
  const st = await statSafe(absPath);
  if (!st) return null;
  if (st.isDirectory()) {
    const ds = await computeDirStats(absPath);
    return { kind: "dir", bytes: ds.bytes, filesCount: ds.filesCount, dirsCount: ds.dirsCount };
  }
  if (st.isFile()) {
    return { kind: "file", bytes: st.size, filesCount: 1, dirsCount: 0 };
  }
  return { kind: "other", bytes: 0, filesCount: 0, dirsCount: 0 };
}


async function expandGlob(repoRoot, pattern, skipDirNames, io = fsp) {
  const norm = normalizePattern(pattern);
  const segments = norm.split("/").filter((s) => s.length > 0);
  const results = new Set();

  async function rec(curAbs, idx) {
    if (idx >= segments.length) {
      if (await pathExists(curAbs)) results.add(curAbs);
      return;
    }

    const seg = segments[idx];
    if (seg === "**") {
      await rec(curAbs, idx + 1);
      let dirents;
      try {
        dirents = await io.readdir(curAbs, { withFileTypes: true });
      } catch {
        return;
      }
      for (const d of dirents) {
        if (!d.isDirectory()) continue;
        if (shouldSkipDirName(d.name, skipDirNames)) continue;
        await rec(path.join(curAbs, d.name), idx);
      }
      return;
    }

    const hasWild = seg.includes("*") || seg.includes("?");
    if (!hasWild) {
      const next = path.join(curAbs, seg);
      if (await pathExists(next)) await rec(next, idx + 1);
      return;
    }

    let dirents;
    try {
      dirents = await io.readdir(curAbs, { withFileTypes: true });
    } catch {
      return;
    }

    const segRe = segmentGlobToRegExp(seg);
    for (const d of dirents) {
      if (!segRe.test(d.name)) continue;
      await rec(path.join(curAbs, d.name), idx + 1);
    }
  }

  await rec(repoRoot, 0);
  return Array.from(results);
}
module.exports = {
  createRunId,
  pathExists,
  statSafe,
  ensureDir,
  writeSnapshotError,
  shouldExcludeDirent,
  computeDirStatsWithExcludes,
  getPathStatsWithExcludes,
  relPathOrFallback,
  buildTreeSnapshotText,
  buildDiskUsageReport,
  renderDiskUsageText,
  diffDiskReports,
  renderSnapshotSummaryText,
  writeWorkspaceSnapshots,
  resolveErrorLogDir,
  loadConfig,
  promptYesNo,
  copyRecursive,
  removeRecursive,
  movePath,
  uniqueQuarantinePath,
  writeJson,
  writeText,
  renderPlanText,
  findLatestManifest,
  buildPlan,
  computeDirStats,
  getPathStats,
  expandGlob,
};
