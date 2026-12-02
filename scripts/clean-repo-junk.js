const fs = require("fs");
const fsp = require("fs/promises");
const path = require("path");
const os = require("os");
const crypto = require("crypto");
const readline = require("readline");
const { createSnapshotIO } = require('./lib/snapshot-io');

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
} = require("./lib/clean-junk/policy");
const {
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
} = require("./lib/clean-junk/executor");


function parseArgs(argv) {
  const out = {
    cmd: argv[2] || "",
    dryRun: true,
    yes: false,
    ci: false,
    configPath: null,
    outputDir: null,
    quarantineDir: null,
    manifestPath: null,
    rootDir: null,
  };

  const args = argv.slice(3);
  for (let i = 0; i < args.length; i += 1) {
    const a = args[i];
    if (a === "--dry-run") {
      out.dryRun = true;
      continue;
    }
    if (a === "--no-dry-run") {
      out.dryRun = false;
      continue;
    }
    if (a === "--yes" || a === "-y") {
      out.yes = true;
      continue;
    }
    if (a === "--ci") {
      out.ci = true;
      continue;
    }
    if (a === "--config") {
      out.configPath = args[i + 1] || null;
      i += 1;
      continue;
    }
    if (a === "--output-dir") {
      out.outputDir = args[i + 1] || null;
      i += 1;
      continue;
    }
    if (a === "--quarantine-dir") {
      out.quarantineDir = args[i + 1] || null;
      i += 1;
      continue;
    }
    if (a === "--manifest") {
      out.manifestPath = args[i + 1] || null;
      i += 1;
      continue;
    }
    if (a === "--root") {
      out.rootDir = args[i + 1] || null;
      i += 1;
      continue;
    }
    throw new Error(`未知参数: ${a}`);
  }

  if (out.ci) {
    out.yes = true;
    if (!args.includes("--no-dry-run")) out.dryRun = true;
  }

  return out;
}


function usage() {
  return [
    "用法:",
    "  node scripts/clean-repo-junk.js scan [--config <json>] [--dry-run|--no-dry-run] [--output-dir <dir>]",
    "  node scripts/clean-repo-junk.js clean [--config <json>] [--dry-run|--no-dry-run] [--yes] [--ci] [--output-dir <dir>] [--quarantine-dir <dir>]",
    "  node scripts/clean-repo-junk.js restore [--manifest <json>] [--dry-run|--no-dry-run] [--yes] [--ci] [--output-dir <dir>]",
    "",
    "默认行为:",
    "  - 默认 dry-run：不会移动/删除任何内容",
    "  - clean 默认“移动隔离”到系统临时目录，并生成 manifest",
    "  - scan 纯检查，默认报告定向系统临时区（不写仓库文件）；clean/restore 输出写入 ErrorLog/cleanup/",
  ].join("\n");
}


async function detectRepoRoot(startDir) {
  let cur = path.resolve(startDir);
  for (let i = 0; i < 20; i += 1) {
    const marker = path.join(cur, ".trae", "specs", "clean-repo-junk", "spec.md");
    if (await pathExists(marker)) return cur;
    const parent = path.dirname(cur);
    if (parent === cur) break;
    cur = parent;
  }
  return path.resolve(startDir);
}


async function runScan(repoRoot, cfg, outputDir, runId) {
  const plan = await buildPlan(repoRoot, cfg, createSnapshotIO());
  const report = {
    schemaVersion: 1,
    createdAt: new Date().toISOString(),
    repoRoot,
    runId,
    cmd: "scan",
    totals: plan.totals,
    candidates: plan.candidates,
    refused: plan.refused,
    skipped: plan.skipped,
  };

  const jsonPath = path.join(outputDir, `scan-report-${runId}.json`);
  const txtPath = path.join(outputDir, `scan-report-${runId}.txt`);
  await writeJson(jsonPath, report);
  await writeText(txtPath, renderPlanText("scan", runId, plan, outputDir, null));
  return { plan, reportPath: jsonPath };
}


async function runClean(repoRoot, cfg, outputDir, quarantineDirBase, runId, dryRun, yes) {
  const plan = await buildPlan(repoRoot, cfg);
  const quarantineDir =
    quarantineDirBase ||
    path.join(os.tmpdir(), "rk3288_opencv-cleanup-quarantine", runId);
  await ensureDir(quarantineDir);

  const manifest = {
    schemaVersion: 1,
    createdAt: new Date().toISOString(),
    repoRoot,
    runId,
    cmd: "clean",
    dryRun,
    quarantineDir,
    items: [],
    totals: {
      plannedItems: plan.candidates.length,
      plannedBytes: plan.totals.bytes,
      movedItems: 0,
      movedBytes: 0,
      deletedItems: 0,
      deletedBytes: 0,
      skippedItems: plan.skipped.length,
      refusedItems: plan.refused.length,
      failedItems: 0,
    },
  };

  const manifestPath = path.join(outputDir, `clean-manifest-${runId}.json`);
  const txtPath = path.join(outputDir, `clean-report-${runId}.txt`);

  if (!dryRun && !yes) {
    const ok = await promptYesNo(
      `将执行清理（默认隔离），候选 ${plan.totals.items} 项，预估释放 ${formatBytes(plan.totals.bytes)}。继续？(y/N): `
    );
    if (!ok) {
      await writeText(
        txtPath,
        renderPlanText("clean(取消)", runId, plan, outputDir, manifestPath)
      );
      await writeJson(manifestPath, manifest);
      return { plan, manifestPath, cancelled: true };
    }
  }

  for (const it of plan.candidates) {
    const entry = {
      relPath: it.relPath,
      originalPath: it.absPath,
      quarantinePath: null,
      kind: it.kind,
      bytes: it.bytes,
      action: it.action || "quarantine",
      ruleIds: it.ruleIds || [],
      reasons: it.reasons || [],
      status: dryRun ? "planned" : "pending",
      error: null,
    };

    if (dryRun) {
      if (entry.action === "quarantine") {
        entry.quarantinePath = await uniqueQuarantinePath(quarantineDir, it.relPath);
      }
      manifest.items.push(entry);
      continue;
    }

    try {
      if (entry.action === "delete") {
        await removeRecursive(it.absPath);
        entry.status = "deleted";
        manifest.totals.deletedItems += 1;
        manifest.totals.deletedBytes += it.bytes || 0;
      } else {
        entry.quarantinePath = await uniqueQuarantinePath(quarantineDir, it.relPath);
        await movePath(it.absPath, entry.quarantinePath);
        entry.status = "moved";
        manifest.totals.movedItems += 1;
        manifest.totals.movedBytes += it.bytes || 0;
      }
    } catch (e) {
      entry.status = "failed";
      entry.error = e && e.message ? e.message : String(e);
      manifest.totals.failedItems += 1;
    }

    manifest.items.push(entry);
  }

  for (const it of plan.refused) {
    manifest.items.push({
      relPath: it.relPath,
      originalPath: it.absPath,
      quarantinePath: null,
      kind: it.kind,
      bytes: it.bytes,
      action: it.action || "quarantine",
      ruleIds: it.ruleIds || [],
      reasons: joinReasons(it.reasons || [], [it.refuseReason || "命中保护规则"]),
      status: "refused",
      error: it.refuseReason || "命中保护规则",
    });
  }

  for (const it of plan.skipped) {
    manifest.items.push({
      relPath: it.relPath,
      originalPath: it.absPath,
      quarantinePath: null,
      kind: null,
      bytes: null,
      action: it.action || "quarantine",
      ruleIds: it.ruleIds || [],
      reasons: joinReasons(it.reasons || [], ["白名单命中"]),
      status: "skipped",
      error: null,
    });
  }

  await writeJson(manifestPath, manifest);
  await writeText(txtPath, renderPlanText(dryRun ? "clean(dry-run)" : "clean", runId, plan, outputDir, manifestPath));
  return { plan, manifestPath, cancelled: false, failedItems: manifest.totals.failedItems };
}


async function runRestore(repoRoot, cfg, outputDir, manifestPathArg, runId, dryRun, yes) {
  const manifestPath =
    manifestPathArg ||
    (await findLatestManifest(outputDir));
  if (!manifestPath) {
    throw new Error("未找到 manifest，请使用 --manifest 指定 clean-manifest-*.json 路径");
  }

  const absManifest = path.isAbsolute(manifestPath) ? manifestPath : path.join(repoRoot, manifestPath);
  const raw = await fsp.readFile(absManifest, "utf8");
  const manifest = JSON.parse(raw);
  if (!manifest || typeof manifest !== "object" || !Array.isArray(manifest.items)) {
    throw new Error("manifest 文件格式无效");
  }

  const restoreItems = manifest.items.filter((it) => it && it.action === "quarantine" && it.quarantinePath && (it.status === "moved" || it.status === "planned" || it.status === "pending"));

  const restoreTotals = restoreItems.reduce(
    (acc, it) => {
      acc.items += 1;
      acc.bytes += Number(it.bytes) || 0;
      return acc;
    },
    { items: 0, bytes: 0 }
  );

  const report = {
    schemaVersion: 1,
    createdAt: new Date().toISOString(),
    repoRoot,
    runId,
    cmd: "restore",
    dryRun,
    manifestPath: absManifest,
    totals: {
      plannedItems: restoreTotals.items,
      plannedBytes: restoreTotals.bytes,
      restoredItems: 0,
      restoredBytes: 0,
      failedItems: 0,
      skippedItems: 0,
    },
    items: [],
  };

  const jsonPath = path.join(outputDir, `restore-report-${runId}.json`);
  const txtPath = path.join(outputDir, `restore-report-${runId}.txt`);

  if (!dryRun && !yes) {
    const ok = await promptYesNo(
      `将执行恢复（从隔离区移回原位置），共 ${restoreTotals.items} 项（${formatBytes(restoreTotals.bytes)}）。继续？(y/N): `
    );
    if (!ok) {
      await writeJson(jsonPath, report);
      await writeText(txtPath, `runId: ${runId}\ncmd: restore(取消)\nmanifest: ${absManifest}\n`);
      return { reportPath: jsonPath, cancelled: true };
    }
  }

  for (const it of restoreItems) {
    const original = it.originalPath;
    const quarantine = it.quarantinePath;
    const rel = safeRelPath(original, repoRoot);
    const outItem = {
      relPath: rel,
      originalPath: original,
      quarantinePath: quarantine,
      bytes: it.bytes || 0,
      status: dryRun ? "planned" : "pending",
      error: null,
    };

    if (dryRun) {
      report.items.push(outItem);
      continue;
    }

    try {
      if (await pathExists(original)) {
        outItem.status = "skipped";
        outItem.error = "目标路径已存在，跳过恢复";
        report.totals.skippedItems += 1;
        report.items.push(outItem);
        continue;
      }
      if (!(await pathExists(quarantine))) {
        outItem.status = "failed";
        outItem.error = "隔离区路径不存在";
        report.totals.failedItems += 1;
        report.items.push(outItem);
        continue;
      }
      await movePath(quarantine, original);
      outItem.status = "restored";
      report.totals.restoredItems += 1;
      report.totals.restoredBytes += Number(it.bytes) || 0;
    } catch (e) {
      outItem.status = "failed";
      outItem.error = e && e.message ? e.message : String(e);
      report.totals.failedItems += 1;
    }
    report.items.push(outItem);
  }

  await writeJson(jsonPath, report);
  const lines = [];
  lines.push(`runId: ${runId}`);
  lines.push(`cmd: restore`);
  lines.push(`manifest: ${absManifest}`);
  lines.push(`计划恢复: ${restoreTotals.items} 项，${formatBytes(restoreTotals.bytes)}`);
  lines.push(`实际恢复: ${report.totals.restoredItems} 项，${formatBytes(report.totals.restoredBytes)}`);
  lines.push(`失败: ${report.totals.failedItems} 项，跳过: ${report.totals.skippedItems} 项`);
  lines.push("");
  for (const r of report.items.slice(0, 200)) {
    lines.push(`- ${r.relPath}: ${r.status}${r.error ? ` (${r.error})` : ""}`);
  }
  if (report.items.length > 200) lines.push(`- ... 省略 ${report.items.length - 200} 项`);
  await writeText(txtPath, lines.join("\n"));
  return { reportPath: jsonPath, cancelled: false, manifestPath: absManifest, failedItems: report.totals.failedItems };
}


async function main() {
  const args = parseArgs(process.argv);
  if (!args.cmd || !["scan", "clean", "restore"].includes(args.cmd)) {
    console.error(usage());
    process.exitCode = 2;
    return;
  }

  const repoRoot = await detectRepoRoot(args.rootDir || process.cwd());
  const { config: cfg, configPathUsed } = await loadConfig(repoRoot, args.configPath);
  const runId = createRunId();

  // Q-CQ-B08-010：scan 是纯检查命令，不得改动仓库文件集。默认（未显式指定
  // --output-dir）把全部报告定向系统临时区，且不再创建仓库内 ErrorLog/——
  // 连续执行 scan --ci 不会改变仓库文件集。clean/restore 保持默认
  // ErrorLog/cleanup 行为不变。
  const explicitOutput =
    args.outputDir && args.outputDir !== "ErrorLog/cleanup"
      ? toAbsPath(repoRoot, args.outputDir, null)
      : null;
  let normalizedOutputDir;
  if (args.cmd === "scan" && !explicitOutput) {
    normalizedOutputDir = path.join(os.tmpdir(), "rk3288_opencv-clean-scan", runId);
  } else {
    const errorLogDir = await resolveErrorLogDir(repoRoot);
    const defaultOutputDir = path.join(errorLogDir, "cleanup");
    const outputDirInput = explicitOutput || args.outputDir || cfg.outputDir;
    const outputDir =
      outputDirInput && outputDirInput !== "ErrorLog/cleanup"
        ? toAbsPath(repoRoot, outputDirInput, null)
        : defaultOutputDir;
    normalizedOutputDir = path.isAbsolute(outputDir) ? outputDir : path.join(repoRoot, outputDir);
  }
  await ensureDir(normalizedOutputDir);

  const quarantineDirBase = toAbsPath(repoRoot, args.quarantineDir || cfg.quarantineDir, null);

  const metaPath = path.join(normalizedOutputDir, `run-meta-${runId}.json`);
  const runMeta = {
    schemaVersion: 1,
    createdAt: new Date().toISOString(),
    repoRoot,
    runId,
    cmd: args.cmd,
    dryRun: args.dryRun,
    yes: args.yes,
    ci: args.ci,
    configPathUsed,
    outputDir: normalizedOutputDir,
    quarantineDirBase,
  };
  await writeJson(metaPath, runMeta);

  let before = null;
  try {
    before = await writeWorkspaceSnapshots(repoRoot, normalizedOutputDir, cfg, runId, args.cmd, "before");
  } catch (e) {
    await writeSnapshotError(normalizedOutputDir, runId, args.cmd, "before", e);
  }

  if (args.cmd === "scan") {
    const r = await runScan(repoRoot, cfg, normalizedOutputDir, runId);
    if (before) {
      const afterTree = path.join(normalizedOutputDir, `tree-${makeSnapshotLabel(args.cmd, "after")}-${runId}.txt`);
      const afterDiskJson = path.join(
        normalizedOutputDir,
        `disk-usage-${makeSnapshotLabel(args.cmd, "after")}-${runId}.json`
      );
      const afterDiskTxt = path.join(
        normalizedOutputDir,
        `disk-usage-${makeSnapshotLabel(args.cmd, "after")}-${runId}.txt`
      );
      const treeContent = await fsp.readFile(before.treePath, "utf8");
      await writeText(afterTree, treeContent);
      await writeJson(afterDiskJson, before.diskReport);
      await writeText(afterDiskTxt, renderDiskUsageText(before.diskReport));

      const diff = diffDiskReports(before.diskReport, before.diskReport);
      const summaryJson = path.join(normalizedOutputDir, `snapshot-summary-${runId}.json`);
      const summaryTxt = path.join(normalizedOutputDir, `snapshot-summary-${runId}.txt`);
      await writeJson(summaryJson, { ...diff, runMeta });
      await writeText(summaryTxt, renderSnapshotSummaryText(runMeta, before.diskReport, before.diskReport, diff));
    }
    console.log(`scan 完成: ${r.reportPath}`);
    console.log(`候选项: ${r.plan.totals.items}，预估释放: ${formatBytes(r.plan.totals.bytes)}`);
    console.log(args.dryRun ? "dry-run: 未进行任何移动/删除" : "提示: scan 不执行移动/删除");
    return;
  }

  if (args.cmd === "clean") {
    const r = await runClean(repoRoot, cfg, normalizedOutputDir, quarantineDirBase, runId, args.dryRun, args.yes);
    let after = null;
    if (!args.dryRun && !r.cancelled && before) {
      try {
        after = await writeWorkspaceSnapshots(repoRoot, normalizedOutputDir, cfg, runId, args.cmd, "after");
      } catch (e) {
        await writeSnapshotError(normalizedOutputDir, runId, args.cmd, "after", e);
      }
    }
    if (before) {
      const summaryJson = path.join(normalizedOutputDir, `snapshot-summary-${runId}.json`);
      const summaryTxt = path.join(normalizedOutputDir, `snapshot-summary-${runId}.txt`);
      if (after) {
        const diff = diffDiskReports(before.diskReport, after.diskReport);
        await writeJson(summaryJson, { ...diff, runMeta });
        await writeText(summaryTxt, renderSnapshotSummaryText(runMeta, before.diskReport, after.diskReport, diff));
      } else {
        await writeJson(summaryJson, { schemaVersion: 1, runMeta, before: before.diskReport, after: null });
        await writeText(summaryTxt, renderSnapshotSummaryText(runMeta, before.diskReport, null, null));
      }
    }
    console.log(`clean 完成: ${r.manifestPath}`);
    console.log(`候选项: ${r.plan.totals.items}，预估释放: ${formatBytes(r.plan.totals.bytes)}`);
    console.log(args.dryRun ? "dry-run: 未进行任何移动/删除" : "已执行清理（默认隔离/或按规则删除）");
    if (r.failedItems > 0) {
      console.error(`清理失败项: ${r.failedItems}`);
      process.exitCode = 1;
    }
    if (r.cancelled) {
      console.log("已取消执行");
      process.exitCode = 3;
    }
    return;
  }

  if (args.cmd === "restore") {
    const r = await runRestore(repoRoot, cfg, normalizedOutputDir, args.manifestPath, runId, args.dryRun, args.yes);
    let after = null;
    if (!args.dryRun && !r.cancelled && before) {
      try {
        after = await writeWorkspaceSnapshots(repoRoot, normalizedOutputDir, cfg, runId, args.cmd, "after");
      } catch (e) {
        await writeSnapshotError(normalizedOutputDir, runId, args.cmd, "after", e);
      }
    }
    if (before) {
      const summaryJson = path.join(normalizedOutputDir, `snapshot-summary-${runId}.json`);
      const summaryTxt = path.join(normalizedOutputDir, `snapshot-summary-${runId}.txt`);
      if (after) {
        const diff = diffDiskReports(before.diskReport, after.diskReport);
        await writeJson(summaryJson, { ...diff, runMeta });
        await writeText(summaryTxt, renderSnapshotSummaryText(runMeta, before.diskReport, after.diskReport, diff));
      } else {
        await writeJson(summaryJson, { schemaVersion: 1, runMeta, before: before.diskReport, after: null });
        await writeText(summaryTxt, renderSnapshotSummaryText(runMeta, before.diskReport, null, null));
      }
    }
    console.log(`restore 完成: ${r.reportPath}`);
    console.log(args.dryRun ? "dry-run: 未进行任何移动/删除" : "已执行恢复");
    if (r.failedItems > 0) {
      console.error(`恢复失败项: ${r.failedItems}`);
      process.exitCode = 1;
    }
    if (r.cancelled) {
      console.log("已取消执行");
      process.exitCode = 3;
    }
    return;
  }
}

main().catch((e) => {
  console.error(e && e.stack ? e.stack : String(e));
  process.exitCode = 1;
});

