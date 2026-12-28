const fs = require("fs");
const fsp = require("fs/promises");
const path = require("path");
const crypto = require("crypto");
const { execSync } = require("child_process");


const {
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
} = require("./lib/docs-audit/doc-meta");
const {
  auditAsOfDrift,
} = require("./lib/docs-audit/asof-drift");
const {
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
} = require("./lib/docs-audit/version-freshness");
const {
  REPO_REF_PREFIXES,
  REPO_REF_EXT,
  expandRepoPathRef,
  collectRepoPathRefs,
  auditRefPaths,
  classifyLinkResult,
  linkDefectMessage,
  headFetch,
  getFetchFallback,
  checkLinks,
  loadLinkCache,
  saveLinkCache,
  collectMdLinks,
  resolveCrossRefPath,
  auditCrossRefs,
  parseCrossRefs,
} = require("./lib/docs-audit/markdown-links");
const {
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
} = require("./lib/docs-audit/text-format");


function parseArgs(argv) {
  const args = {
    fix: false,
    outDir: "tests/reports/docs-sync-audit",
    json: true,
    md: true,
    spacingSampleLimit: 12,
    bspReleaseNotes: "docs/bsp/BSP_EVIDENCE_STATUS.md",
    runMarkdownlintCli2: false,
    skipLinks: false,
    linkConcurrency: 6,
    linkCache: "",
    linkCacheTtl: 86400,
    skipCheckPaths: [],
  };
  for (let i = 2; i < argv.length; i += 1) {
    const a = argv[i];
    if (a === "--fix") args.fix = true;
    else if (a === "--out-dir" && argv[i + 1]) {
      args.outDir = argv[i + 1];
      i += 1;
    } else if (a === "--no-json") args.json = false;
    else if (a === "--no-md") args.md = false;
    else if (a === "--spacing-samples" && argv[i + 1]) {
      args.spacingSampleLimit = Math.max(0, Number(argv[i + 1]) || 0);
      i += 1;
    } else if (a === "--bsp-release-notes" && argv[i + 1]) {
      args.bspReleaseNotes = argv[i + 1];
      i += 1;
    } else if (a === "--markdownlint-cli2") args.runMarkdownlintCli2 = true;
    else if (a === "--skip-links") args.skipLinks = true;
    else if (a === "--link-concurrency" && argv[i + 1]) {
      args.linkConcurrency = Math.max(1, Number(argv[i + 1]) || 1);
      i += 1;
    } else if (a === "--link-cache" && argv[i + 1]) {
      args.linkCache = argv[i + 1];
      i += 1;
    } else if (a === "--link-cache-ttl" && argv[i + 1]) {
      args.linkCacheTtl = Math.max(0, Number(argv[i + 1]) || 86400);
      i += 1;
    } else if (a === "--skip-check-paths" && argv[i + 1]) {
      // ⚠️ 这是整体替换而非追加，且会同时关闭 version 与 refpath 两条检查。
      // 它不是常规开关：CI 命令行中被断言不得出现该参数（见
      // tests/scripts/docs-sync-audit-gate.test.js），仅本地排查时使用。
      args.skipCheckPaths = argv[i + 1].split(",").map(s => s.trim()).filter(Boolean);
      i += 1;
    }
  }
  return args;
}


async function main() {
  const args = parseArgs(process.argv);
  const repoRoot = path.resolve(__dirname, "..");
  const allFiles = safeExec(
    `git ls-files --cached --others --exclude-standard "*.md"`
  ).split(/\r?\n/).filter(Boolean).map(f => path.resolve(repoRoot, f)).filter(f => fs.existsSync(f));
  const rootFiles = [
    path.join(repoRoot, "README.md"),
    path.join(repoRoot, "DEVELOP.md"),
    path.join(repoRoot, "docs", "rk3288-constraints.md"),
  ];
  const files = allFiles.length > 0 ? allFiles : rootFiles;

  const branch = getMainBranchName();
  const baselineTs = getCodeBaselineTs(branch);

  const report = {
    runId: `${nowIsoLocal()}-${sha256Hex(String(Date.now())).slice(0, 8)}`,
    branch,
    baselineTs,
    baselineIso: baselineTs ? new Date(baselineTs * 1000).toISOString() : null,
    files: {},
    defects: [],
    summary: { defectCount: 0, severity: { high: 0, medium: 0, low: 0 } },
  };

  const mdCache = {};
  for (const abs of files) {
    const rel = toPosix(path.relative(repoRoot, abs));
    const md = await fsp.readFile(abs, "utf8");
    mdCache[rel] = md;
    const headTs = extractHeadUpdateTime(md);
    const gitTs = getGitFileLastCommitTs(abs);
    const usedTs = headTs || gitTs;
    const lagDays = computeLagDays(baselineTs, usedTs);

    const links = collectMdLinks(md);
    const externalLinks = links.filter((u) => isHttpUrl(u));
    const conv = scanTextConventions(md, args.spacingSampleLimit);

    let fixed = md;
    if (args.fix) {
      fixed = fixMarkdown(fixed, report.defects);
      if (fixed !== md) await fsp.writeFile(abs, fixed, "utf8");
    }

    report.files[rel] = {
      path: rel,
      headUpdateTs: headTs,
      gitLastCommitTs: gitTs,
      usedUpdateTs: usedTs,
      usedUpdateIso: usedTs ? new Date(usedTs * 1000).toISOString() : null,
      lagDaysFromBaseline: lagDays,
      externalLinkCount: externalLinks.length,
      zhEnNoSpaceLineCount: conv.zhEnNoSpace,
      fullwidthAsciiLineCount: conv.fullwidthAscii,
      fullwidthProblemLineCount: conv.fullwidthProblem,
      // 保留 formatInfo 字段形状不变，避免破坏既有消费方
      formatInfo: { zhEnNoSpace: conv.zhEnNoSpace, fullwidthAscii: conv.fullwidthAscii },
    };

    // 元数据块是「这份文档是什么、是否还需跟随代码」的唯一权威声明
    if (requiresDocMeta(rel)) {
      report.defects.push(...auditDocMeta(rel, md));
      report.defects.push(...auditAsOfDrift(rel, md, repoRoot));
    }

    // 只有活文档（status=living）做滞后与路径存在性检查——时点快照引用「当时存在、
    // 现已消失」的路径是合法的。豁免依据是文档自述，不是它放在哪个目录。
    const skipChecks =
      !requiresDocMeta(rel) ||
      !isLivingDoc(md) ||
      shouldSkipVersionPath(rel, args.skipCheckPaths);

    // version 定为 low（复核清单，不阻断门禁）：时间戳无法证明内容陈旧——同一份文档
    // 只改一个字符的提交就能让它「通过」，而活跃仓库里任何活文档按此指标都会永久报红。
    if (!skipChecks && isVersionStale(lagDays)) {
      report.defects.push({
        type: "version",
        severity: "low",
        file: rel,
        message: `文档更新滞后：距最近一次代码变更已 ${lagDays} 天（阈值 ${VERSION_LAG_THRESHOLD_DAYS} 天）`,
      });
    }

    // 全角字母数字 / 全角空格是真实排版问题（破坏搜索、复制与代码对齐），记 low 不阻断；
    // 全角标点是中文文档的正确用法，不计入。
    if (conv.fullwidthProblem > 0) {
      const sample = conv.problemSamples
        .map((s) => `L${s.line}(${s.message}): ${s.excerpt}`)
        .join(" | ");
      report.defects.push({
        type: "format",
        severity: "low",
        file: rel,
        message: `存在全角字母数字或全角空格共 ${conv.fullwidthProblem} 行${sample ? `；样例：${sample}` : ""}`,
      });
    }

    if (!skipChecks) {
      for (const d of auditRefPaths(collectRepoPathRefs(md), repoRoot, rel)) {
        report.defects.push(d);
      }
    }
  }

  const agentGuideAudit = auditAgentGuides(repoRoot);
  report.agentGuideAudit = agentGuideAudit;
  report.defects.push(...agentGuideAudit.defects);

  // 索引完整性：docs/index.md 与实际文档集做双向差集
  if (mdCache["docs/index.md"] !== undefined) {
    report.defects.push(...auditDocIndex(mdCache["docs/index.md"], repoRoot, Object.keys(mdCache)));
  }

  // 元数据豁免清单自检（文件级条目存在性）——防止清单里再长出指向已删除文件的死条目
  report.defects.push(...auditDocMetaExemptList(repoRoot));

  const readme = await fsp.readFile(rootFiles[0], "utf8");
  const develop = await fsp.readFile(rootFiles[1], "utf8");
  const constraints = await fsp.readFile(rootFiles[2], "utf8");

  const readmeReq = [
    { name: "项目简介", anyOf: ["项目简介", "简介", "Overview"] },
    { name: "快速开始", anyOf: ["快速开始", "Quick Start"] },
    { name: "依赖列表", anyOf: ["依赖", "Dependencies", "环境要求"] },
    { name: "构建命令", anyOf: ["编译", "构建", "build", "assemble"] },
    { name: "测试命令", anyOf: ["测试", "ctest", "test"] },
    { name: "许可证", anyOf: ["许可证", "License"] },
  ];
  const developReq = [
    { name: "环境搭建", anyOf: ["环境", "安装", "SDK", "依赖"] },
    { name: "调试步骤", anyOf: ["调试", "debug", "log"] },
    { name: "分支策略", anyOf: ["分支", "branch"] },
    { name: "提交流程", anyOf: ["提交", "commit", "pull request", "PR"] },
    { name: "代码规范", anyOf: ["代码规范", "lint", "format", "style"] },
    { name: "发布流程", anyOf: ["发布", "release", "版本"] },
  ];
  const constraintsReq = [
    { name: "硬件限制", anyOf: ["硬件", "内存", "CPU", "GPU", "摄像头"] },
    { name: "内核配置", anyOf: ["内核", "kernel", "defconfig", "CONFIG_"] },
    { name: "驱动补丁", anyOf: ["驱动", "patch", "补丁"] },
    { name: "已知缺陷", anyOf: ["已知缺陷", "known issues", "问题"] },
  ];

  const r1 = findRequiredSections(readme, readmeReq);
  const r2 = findRequiredSections(develop, developReq);
  const r3 = findRequiredSections(constraints, constraintsReq);

  for (const m of r1.missing) report.defects.push({ type: "content", severity: "high", file: "README.md", message: `README 缺少章节：${m}` });
  for (const m of r2.missing) report.defects.push({ type: "content", severity: "medium", file: "DEVELOP.md", message: `DEVELOP 缺少内容段：${m}` });
  for (const m of r3.missing) report.defects.push({ type: "content", severity: "high", file: "docs/rk3288-constraints.md", message: `约束文档缺少内容：${m}` });

  const readmeHasArm64 = /Platform-[^\n]*ARMv8|同时兼容[^\n]*ARMv8|兼容[^\n]*arm64-v8a/i.test(readme);
  const constraintsArmv7Only = /只支持\s*`armeabi-v7a`/i.test(constraints);
  if (readmeHasArm64 && constraintsArmv7Only) {
    report.defects.push({
      type: "consistency",
      severity: "high",
      file: "README.md",
      message: "README 声称支持 arm64/ARMv8，但 rk3288-constraints.md 约束为仅 armeabi-v7a（需要统一口径）",
    });
  }

  const crossRefs = [];
  const anchorMap = {};
  for (const [rel, md] of Object.entries(mdCache)) {
    crossRefs.push(...parseCrossRefs(md, rel));
    anchorMap[rel] = collectAnchors(md);
  }
  report.defects.push(...auditCrossRefs(crossRefs, anchorMap));

  const defconfigPath = findDefconfigPath(develop);
  if (!defconfigPath) {
    report.defects.push({
      type: "bsp",
      severity: "high",
      file: "DEVELOP.md",
      message: "未在 DEVELOP.md 中定位到 defconfig 文件路径，无法执行“内核配置逐条 diff”检查",
    });
  } else {
    const absDef = path.resolve(repoRoot, defconfigPath);
    const exists = fs.existsSync(absDef);
    if (!exists) {
      report.defects.push({
        type: "bsp",
        severity: "high",
        file: "DEVELOP.md",
        message: `DEVELOP.md 引用了 defconfig 路径但文件不存在：${defconfigPath}`,
      });
    } else {
      const def = await fsp.readFile(absDef, "utf8");
      if (isPlaceholderText(def)) {
        report.defects.push({
          type: "bsp",
          severity: "high",
          file: defconfigPath,
          message: "defconfig 当前为占位文件（PLACEHOLDER），无法执行“约束文档 vs defconfig”的逐条 diff",
        });
      } else {
        const policy = parseKernelConfigPolicyFromConstraints(constraints);
        const defMap = parseKernelConfigMap(def);
        const isEnabled = (v) => v !== undefined && v !== null && String(v).trim() !== "" && String(v).trim() !== "n";

        if (policy.enabled) {
          const missingMust = [];
          for (const k of policy.must) {
            const v = defMap.get(k);
            if (!isEnabled(v)) missingMust.push(k);
          }
          const forbidden = [];
          for (const k of policy.forbidden) {
            const v = defMap.get(k);
            if (isEnabled(v)) forbidden.push(`${k}=${String(v).trim()}`);
          }
          const optionalMissing = [];
          for (const k of policy.optional) {
            const v = defMap.get(k);
            if (!isEnabled(v)) optionalMissing.push(k);
          }

          const base = Math.max(1, policy.must.length);
          const diffPct = missingMust.length / base;
          if (diffPct > 0.03) {
            report.defects.push({
              type: "bsp",
              severity: "high",
              file: defconfigPath,
              message: `内核配置不同步：defconfig 缺失 MUST 项 ${(diffPct * 100).toFixed(2)}%（阈值 3%），缺失项：${missingMust.join(", ")}`,
            });
          }
          if (forbidden.length > 0) {
            report.defects.push({
              type: "bsp",
              severity: "high",
              file: defconfigPath,
              message: `defconfig 出现 FORBIDDEN 项：${forbidden.join(", ")}`,
            });
          }
          if (optionalMissing.length > 0) {
            report.defects.push({
              type: "bsp",
              severity: "low",
              file: defconfigPath,
              message: `defconfig 缺失 OPTIONAL 项（按业务裁剪）：${optionalMissing.join(", ")}`,
            });
          }
        } else {
          const a = parseConfigItems(constraints);
          const b = parseConfigItems(def);
          if (a.size === 0) {
            report.defects.push({
              type: "bsp",
              severity: "high",
              file: "docs/rk3288-constraints.md",
              message: "rk3288-constraints.md 未列出任何 CONFIG_ 项，无法按要求与 defconfig 执行逐条 diff",
            });
          } else if (b.size === 0) {
            report.defects.push({ type: "bsp", severity: "high", file: defconfigPath, message: "defconfig 未解析到任何 CONFIG_ 项" });
          } else {
            let diffCount = 0;
            for (const k of a) if (!b.has(k)) diffCount += 1;
            for (const k of b) if (!a.has(k)) diffCount += 1;
            const base = Math.max(a.size, b.size);
            const diffPct = base === 0 ? 0 : diffCount / base;
            if (diffPct > 0.03) {
              report.defects.push({
                type: "bsp",
                severity: "high",
                file: "docs/rk3288-constraints.md",
                message: `内核配置不同步：约束文档与 defconfig 差异 ${(diffPct * 100).toFixed(2)}%（阈值 3%）`,
              });
            }
          }
        }
      }
    }
  }

  const bspAbs = path.resolve(repoRoot, args.bspReleaseNotes);
  if (!fs.existsSync(bspAbs)) {
    report.defects.push({
      type: "bsp",
      severity: "high",
      file: "docs/rk3288-constraints.md",
      message: `缺少 BSP Release Note 文件，无法核对“内核配置/驱动补丁/已知缺陷”一致性：${toPosix(args.bspReleaseNotes)}`,
    });
  } else {
    const bspText = await fsp.readFile(bspAbs, "utf8");
    const bspHash = sha256Hex(bspText);
    if (isPlaceholderText(bspText)) {
      report.defects.push({
        type: "bsp",
        severity: "high",
        file: toPosix(args.bspReleaseNotes),
        message: "BSP Release Note 当前为占位文件（PLACEHOLDER），需要替换为真实 Release Note 内容以完成同步核对",
      });
    }
    const ref = constraints.match(/BSP\s*(Release\s*)?Note\s*[:：]\s*(.+)$/im);
    if (!ref) {
      report.defects.push({
        type: "bsp",
        severity: "high",
        file: "docs/rk3288-constraints.md",
        message: `rk3288-constraints.md 未声明当前同步的 BSP Release Note 版本/来源（建议增加 “BSP Release Note: ...” 且记录 sha256=${bspHash.slice(0, 12)}）`,
      });
    }
  }

  const kernelCfgPath = findKernelConfigSnapshotPath(develop);
  if (!kernelCfgPath) {
    report.defects.push({
      type: "bsp",
      severity: "high",
      file: "DEVELOP.md",
      message: "未在 DEVELOP.md 中定位到 kernel config 快照路径（kernel-config），无法核对运行态内核配置",
    });
  } else {
    const absK = path.resolve(repoRoot, kernelCfgPath);
    if (!fs.existsSync(absK)) {
      report.defects.push({
        type: "bsp",
        severity: "high",
        file: "DEVELOP.md",
        message: `DEVELOP.md 引用了 kernel config 快照路径但文件不存在：${kernelCfgPath}`,
      });
    } else {
      const ktxt = await fsp.readFile(absK, "utf8");
      if (isPlaceholderText(ktxt)) {
        report.defects.push({
          type: "bsp",
          severity: "high",
          file: kernelCfgPath,
          message: "kernel config 快照当前为占位文件（PLACEHOLDER），需要按约束文档 2.4 节从设备导出后替换",
        });
      } else {
        const policy = parseKernelConfigPolicyFromConstraints(constraints);
        if (!policy.enabled) {
          report.defects.push({
            type: "bsp",
            severity: "high",
            file: "docs/rk3288-constraints.md",
            message: "缺少 DOCSYNC_KERNEL_CONFIG_POLICY 机器可读清单，无法执行 MUST/OPTIONAL/FORBIDDEN 量化检查",
          });
        } else {
          const kernelMap = parseKernelConfigMap(ktxt);
          const isEnabled = (v) => v !== undefined && v !== null && String(v).trim() !== "" && String(v).trim() !== "n";

          const missingMustKernel = [];
          for (const k of policy.must) {
            const vK = kernelMap.get(k);
            if (!isEnabled(vK)) missingMustKernel.push(k);
          }

          const forbiddenKernel = [];
          for (const k of policy.forbidden) {
            const vK = kernelMap.get(k);
            if (isEnabled(vK)) forbiddenKernel.push(`${k}=${String(vK).trim()}`);
          }

          const missingOptionalKernel = [];
          for (const k of policy.optional) {
            const vK = kernelMap.get(k);
            if (!isEnabled(vK)) missingOptionalKernel.push(k);
          }

          if (missingMustKernel.length > 0) {
            report.defects.push({
              type: "bsp",
              severity: "high",
              file: kernelCfgPath,
              message: `运行态内核配置缺失 MUST 项：${missingMustKernel.join(", ")}`,
            });
          }
          if (forbiddenKernel.length > 0) {
            report.defects.push({
              type: "bsp",
              severity: "high",
              file: kernelCfgPath,
              message: `运行态内核配置出现 FORBIDDEN 项：${forbiddenKernel.join(", ")}`,
            });
          }
          if (missingOptionalKernel.length > 0) {
            report.defects.push({
              type: "bsp",
              severity: "low",
              file: kernelCfgPath,
              message: `运行态内核配置缺失 OPTIONAL 项（按业务裁剪）：${missingOptionalKernel.join(", ")}`,
            });
          }
        }
      }
    }
  }

  if (args.runMarkdownlintCli2) {
    const lintResult = runMarkdownlintCli2(files, repoRoot);
    report.markdownlintCli2 = { enabled: true, output: lintResult.output, exitCode: lintResult.exitCode };
    if (!lintResult.ok) {
      // Q-CQ-B08-007 门禁语义：markdownlint 检查以非零退出码结束即存在违规，必须阻断门禁。
      report.defects.push({
        type: "markdownlint",
        severity: "high",
        file: "N/A",
        message: `markdownlint-cli2 检查未通过（退出码 ${lintResult.exitCode}），存在违规需修复后通过门禁`,
      });
    }
  } else {
    report.markdownlintCli2 = { enabled: false, output: "" };
  }

  const urlsAll = Array.from(new Set(Object.values(mdCache).flatMap(md => collectMdLinks(md))));
  let linkResults = [];
  if (!args.skipLinks) {
    let linkCache = {};
    let urlsToCheck = urlsAll;
    if (args.linkCache) {
      linkCache = await loadLinkCache(path.resolve(repoRoot, args.linkCache));
      const now = Date.now() / 1000;
      const uncached = [];
      for (const u of urlsAll) {
        const cached = linkCache[u];
        if (cached && (now - cached.ts) < args.linkCacheTtl) {
          if (cached.ok === false) {
            linkResults.push({ url: u, ok: false, method: "CACHE", status: cached.status || 0, finalUrl: u });
          }
          continue;
        }
        uncached.push(u);
      }
      urlsToCheck = uncached;
    }
    const freshResults = urlsToCheck.length > 0 ? await checkLinks(urlsToCheck, args.linkConcurrency) : [];
    if (args.linkCache && freshResults.length > 0) {
      for (const r of freshResults) {
        linkCache[r.url] = { ok: r.ok, ts: Date.now() / 1000, status: r.status, finalUrl: r.finalUrl };
      }
      await saveLinkCache(path.resolve(repoRoot, args.linkCache), linkCache);
    }
    linkResults = [...linkResults, ...freshResults];
  }
  report.linkChecks = linkResults;
  for (const r of linkResults) {
    const severity = classifyLinkResult(r);
    if (!severity) continue;
    report.defects.push({
      type: "link",
      severity,
      file: "N/A",
      message: linkDefectMessage(r, severity),
    });
  }

  report.summary.defectCount = report.defects.length;
  for (const d of report.defects) {
    const sev = d.severity || "low";
    if (report.summary.severity[sev] !== undefined) report.summary.severity[sev] += 1;
  }

  const outDirAbs = path.resolve(repoRoot, args.outDir);
  await fsp.mkdir(outDirAbs, { recursive: true });
  const stem = `docs_sync_audit_${report.runId.replace(/[:]/g, "-")}`;
  const jsonPath = path.join(outDirAbs, `${stem}.json`);
  const mdPath = path.join(outDirAbs, `${stem}.md`);

  if (args.json) await fsp.writeFile(jsonPath, JSON.stringify(report, null, 2) + "\n", "utf8");
  if (args.md) {
    const lines = [];
    lines.push(`# Docs Sync Audit Report`);
    lines.push("");
    lines.push(`- runId: \`${report.runId}\``);
    lines.push(`- branch: \`${report.branch}\``);
    lines.push(`- baseline: \`${report.baselineIso || "N/A"}\``);
    lines.push(`- defects: \`${report.summary.defectCount}\` (high=${report.summary.severity.high}, medium=${report.summary.severity.medium}, low=${report.summary.severity.low})`);
    lines.push("");
    lines.push(`## Files`);
    lines.push("");
    for (const k of Object.keys(report.files)) {
      const f = report.files[k];
      lines.push(
        `- \`${f.path}\` update=\`${f.usedUpdateIso || "N/A"}\` lagDays=\`${String(f.lagDaysFromBaseline)}\` links=\`${f.externalLinkCount}\` zhEnNoSpaceLines=\`${f.zhEnNoSpaceLineCount}\` fullwidthLines=\`${f.fullwidthAsciiLineCount}\``
      );
    }
    lines.push("");
    lines.push(`## Defects`);
    lines.push("");
    for (const d of report.defects) {
      lines.push(`- [${d.severity || "low"}] ${d.type}: ${d.file || "N/A"} - ${d.message}`);
    }
    lines.push("");
    lines.push(`## Link Checks`);
    lines.push("");
    for (const r of linkResults) {
      lines.push(`- ${r.ok ? "[OK]" : "[FAIL]"} ${r.url} (${r.method} status=${r.status || 0} final=${r.finalUrl})`);
    }
    lines.push("");
    await fsp.writeFile(mdPath, lines.join("\n") + "\n", "utf8");
  }

  const gatePassed = isGatePassed(report.summary.severity);
  const printed = {
    ok: gatePassed,
    outDir: toPosix(path.relative(repoRoot, outDirAbs)),
    json: args.json ? toPosix(path.relative(repoRoot, jsonPath)) : null,
    md: args.md ? toPosix(path.relative(repoRoot, mdPath)) : null,
    defects: report.summary,
  };
  process.stdout.write(JSON.stringify(printed, null, 2) + "\n");
  process.exit(gatePassed ? 0 : 2);
}


function isGatePassed(severity) {
  return severity.high === 0 && severity.medium === 0;
}

if (require.main === module) {
  main().catch((e) => {
    process.stderr.write(String(e && e.stack ? e.stack : e) + "\n");
    process.exit(1);
  });
}

module.exports = {
  auditAgentGuides,
  auditCrossRefs,
  isGatePassed,
  resolveCrossRefPath,
  // 以下导出供单测直接调用（此前 40+ 个函数全为模块私有，导致 version/lagDays、
  // bsp、--fix 等规则完全无法被单测覆盖）
  parseArgs,
  extractHeadUpdateTime,
  computeLagDays,
  isVersionStale,
  getCodeBaselineTs,
  getLastMergeTs,
  getMainBranchName,
  shouldSkipVersionPath,
  scanTextConventions,
  classifyFullwidth,
  collectRepoPathRefs,
  expandRepoPathRef,
  auditRefPaths,
  fixMarkdown,
  findRequiredSections,
  sectionKeyHit,
  parseDocMeta,
  auditDocMeta,
  auditAsOfDrift,
  analyzeDocMetaMarkers,
  isCalendarDate,
  auditDocMetaExemptList,
  DOC_META_HEAD_LINES,
  auditDocIndex,
  collectIndexEntries,
  requiresDocMeta,
  isLivingDoc,
  DOC_META_TYPES,
  DOC_META_STATUSES,
  DOC_META_EXEMPT_PATTERNS,
  DOC_META_EXEMPT_UNLESS,
  classifyLinkResult,
  linkDefectMessage,
  parseKernelConfigMap,
  parseKernelConfigPolicyFromConstraints,
  parseConfigItems,
  isPlaceholderText,
  findDefconfigPath,
  findKernelConfigSnapshotPath,
  CODE_BASELINE_PATHS,
  REPO_REF_PREFIXES,
  VERSION_LAG_THRESHOLD_DAYS,
};
