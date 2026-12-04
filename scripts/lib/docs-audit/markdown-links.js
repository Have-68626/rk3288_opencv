"use strict";

// Task 5b（P-TOOL-01）：链接/交叉引用/仓库路径引用审计（自 scripts/docs-sync-audit.js 拆出，逻辑未改）。
const fs = require("fs");
const fsp = require("fs/promises");
const path = require("path");
const { splitMarkdownBlocks, stripInlineCode, collectAnchors, isHttpUrl, toPosix, trimBareUrl } = require("./text-format");


// refpath 检查只认这些顶层前缀，避免把 `try/catch`、`actions/setup-java` 之类
// 误判成仓库路径而制造噪声。
const REPO_REF_PREFIXES = [
  "src/", "app/", "web/", "docs/", "tests/", "scripts/",
  "cmake/", ".github/", "config/", "models/", "deps/", "patterns/",
];


const REPO_REF_EXT = /\.(md|js|mjs|cjs|ts|tsx|jsx|py|cpp|cc|h|hpp|json|yaml|yml|sh|ps1|bat|cmd|ini|toml|txt|xml|properties|gradle|cmake|cfg|kt|java)$/i;


// 把一处反引号引用展开成候选仓库路径。返回空数组表示「这不是一条仓库路径引用」——
// 过滤规则刻意保守：裸文件名、通配符、占位符、绝对路径、URL 一律不计，以免制造噪声。
function expandRepoPathRef(raw) {
  let s = String(raw || "").trim();
  if (!s) return [];
  s = s.replace(/[#:].*$/, ""); // 去掉 :行号 与 #锚点
  if (!s || /^https?:/i.test(s)) return [];
  if (/[*?<>{}]/.test(s) || s.includes("...")) return []; // 通配、花括号展开、占位符
  if (!s.includes("/")) return []; // 裸文件名歧义过大（同名文件散落多处），不计
  if (s.startsWith("/") || /^[A-Za-z]:/.test(s)) return [];
  const candidates = [];
  // `Foo.h/.cpp` 这类合并写法展开成 Foo.h 与 Foo.cpp
  const multi = s.match(/^(.*)\.([A-Za-z0-9]+)((?:\/\.[A-Za-z0-9]+)+)$/);
  if (multi) {
    candidates.push(`${multi[1]}.${multi[2]}`);
    for (const extra of multi[3].split("/")) candidates.push(`${multi[1]}${extra}`);
  } else {
    candidates.push(s);
  }
  // 只接受仓库根相对路径且落在已知顶层目录下：据此排除 `try/catch`、
  // `actions/setup-java`、`storage/...`（运行时路径，不入库）之类的误命中。
  return candidates.filter(
    (c) => REPO_REF_EXT.test(c) && REPO_REF_PREFIXES.some((pre) => c.startsWith(pre))
  );
}


// 提取正文（跳过围栏代码块）中反引号引用的仓库路径。
function collectRepoPathRefs(md) {
  const lines = md.split(/\r?\n/);
  const refs = [];
  let inFence = false;
  let fence = "```";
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
    const re = /`([^`]+)`/g;
    let m;
    while ((m = re.exec(line))) {
      for (const p of expandRepoPathRef(m[1])) refs.push({ path: p, line: i + 1 });
    }
  }
  return refs;
}


// 引用的仓库路径不存在 → low（提示，不阻断）。
// 实测本仓库上该检查的真阳性为零：命中的都是「上游第三方仓库同名文件」（如 CREDITS.md
// 引 ncnn 的 `src/paramdict.cpp`）、「运行时路径」（`storage/...`）与「计划中的路径」。
// 反引号里的路径本质上是歧义的，不像 .md 链接那样可判定，因此不能用作阻断条件——
// 否则会重蹈 version 时间戳检查的覆辙。
function auditRefPaths(refs, repoRoot, fromFile) {
  const defects = [];
  for (const r of refs) {
    if (fs.existsSync(path.resolve(repoRoot, r.path))) continue;
    // Task 5b：相对引用（如 docs/index.md 里的 `../guides/...`）以**引用文件所在目录**为基准解析；
    // 仍不改动 docs/index.md 的相对路径约定，只在审计侧接受这种合法形态。
    if (fromFile) {
      const relative = path.resolve(repoRoot, path.posix.dirname(fromFile), r.path);
      if (fs.existsSync(relative)) continue;
    }
    defects.push({
      type: "refpath",
      severity: "low",
      file: fromFile,
      message: `引用的仓库路径不存在：\`${r.path}\`（第 ${r.line} 行）`,
    });
  }
  return defects;
}


// 链接检查结果的严重级别映射。独立成纯函数以便单测 —— 真实探测依赖网络，
// 无法在测试中稳定复现「不可校验 / 缓存失效 / 真实 4xx」三档分支。
// 只有确凿的失效（真实非 2xx-3xx 响应）才阻断门禁；网络抖动导致的请求失败
// 与缓存中的历史失效都不阻断，否则 CI 会因外网抖动而随机变红。
function classifyLinkResult(r) {
  if (r.ok) return null;
  if (r.unverifiable) return "low";
  if (r.method === "CACHE") return "low";
  return "medium";
}


function linkDefectMessage(r, severity) {
  if (severity === "low" && r.unverifiable) {
    return `链接无法验证（网络/证书/代理等导致请求失败）：${r.url}（${r.method} final=${r.finalUrl}${r.error ? ` err=${r.error}` : ""}）`;
  }
  if (severity === "low") {
    return `链接上次检查已失效（缓存）：${r.url}（status=${r.status || 0}）`;
  }
  return `失效链接：${r.url}（${r.method} status=${r.status || 0} final=${r.finalUrl}${r.error ? ` err=${r.error}` : ""}）`;
}


async function headFetch(url) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), 12000);
  try {
    const r = await fetch(url, { method: "HEAD", redirect: "follow", signal: controller.signal });
    return { ok: r.status >= 200 && r.status < 400, status: r.status, finalUrl: r.url };
  } catch (e) {
    return { ok: false, status: 0, finalUrl: url, error: String(e && e.message ? e.message : e), unverifiable: true };
  } finally {
    clearTimeout(timer);
  }
}


async function getFetchFallback(url) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), 12000);
  try {
    const r = await fetch(url, {
      method: "GET",
      redirect: "follow",
      headers: { Range: "bytes=0-0" },
      signal: controller.signal,
    });
    return { ok: r.status >= 200 && r.status < 400, status: r.status, finalUrl: r.url };
  } catch (e) {
    return { ok: false, status: 0, finalUrl: url, error: String(e && e.message ? e.message : e), unverifiable: true };
  } finally {
    clearTimeout(timer);
  }
}


async function checkLinks(urls, concurrency) {
  const uniq = Array.from(new Set(urls.filter((u) => isHttpUrl(u))));
  const results = new Array(uniq.length);
  let idx = 0;
  const withTimeout = async (p, ms) => {
    let timer;
    const timeout = new Promise((_, reject) => {
      timer = setTimeout(() => reject(new Error("Timeout")), ms);
    });
    try {
      return await Promise.race([p, timeout]);
    } finally {
      if (timer) clearTimeout(timer);
    }
  };
  const worker = async () => {
    while (true) {
      const cur = idx;
      idx += 1;
      if (cur >= uniq.length) return;
      const u = uniq[cur];
      try {
        const r = await withTimeout(headFetch(u), 15000);
        if (!r.ok && (r.status === 403 || r.status === 405 || r.status === 0)) {
          const r2 = await withTimeout(getFetchFallback(u), 15000);
          results[cur] = { url: u, ...r2, method: "GET_RANGE" };
        } else {
          results[cur] = { url: u, ...r, method: "HEAD" };
        }
      } catch (e) {
        results[cur] = {
          url: u,
          ok: false,
          status: 0,
          finalUrl: u,
          error: String(e && e.message ? e.message : e),
          unverifiable: true,
          method: "WORKER",
        };
      }
    }
  };
  const n = Math.min(Math.max(1, concurrency || 1), uniq.length || 1);
  await Promise.all(new Array(n).fill(0).map(() => worker()));
  return results.filter(Boolean);
}


async function loadLinkCache(cachePath) {
  try {
    const data = await fsp.readFile(cachePath, "utf8");
    const parsed = JSON.parse(data);
    if (parsed && typeof parsed === "object" && !Array.isArray(parsed)) return parsed;
  } catch { /* ignore corrupt / missing */ }
  return {};
}


async function saveLinkCache(cachePath, cache) {
  await fsp.mkdir(path.dirname(cachePath), { recursive: true });
  await fsp.writeFile(cachePath, JSON.stringify(cache, null, 2) + "\n", "utf8");
}


function collectMdLinks(md) {
  const blocks = splitMarkdownBlocks(md);
  const links = [];
  for (const b of blocks) {
    if (b.type !== "text") continue;
    for (const line of b.lines) {
      const re = /\[[^\]]*]\(([^)]+)\)/g;
      let m;
      while ((m = re.exec(line)) !== null) {
        links.push(m[1]);
      }
      const bare = (stripInlineCode(line).match(/https?:\/\/[^\s)>\]]+/g) || []).map(trimBareUrl);
      if (bare) {
        for (const u of bare) links.push(u);
      }
    }
  }
  return links;
}


function resolveCrossRefPath(fromFile, rawPath) {
  const rootFiles = new Set(["README.md", "DEVELOP.md", "AGENTS.md", "CREDITS.md", "CHANGELOG.md"]);
  const raw = toPosix(rawPath);
  // P3-5 R2：裸名短路仅对根级文件生效（dirname="."）。非根文件（如 docs/research/appendix-e.md）
  // 写 [CHANGELOG.md] 时 GitHub 按当前目录相对解析为 docs/research/CHANGELOG.md（可能 404），
  // 短路会绕过相对解析导致漏报——故仅 dirname 为根时短路。
  if (rootFiles.has(raw) && path.posix.dirname(fromFile) === ".") return raw;
  if (raw === "RK3288_CONSTRAINTS.md") return "docs/RK3288_CONSTRAINTS.md";
  // P3-5 修复：docs/ 前缀链接此前一律按仓库根归一化，导致 docs/foo/bar.md 写 docs/other.md 时
  // 门禁查根级 docs/other.md 放行，但 GitHub 按当前文件目录相对解析为 docs/foo/docs/other.md（404），
  // 造成 xref 缺失漏报。现统一按引用文件所在目录相对解析（GitHub 语义）：
  // 根级文件的 dirname 为 "."，join 后等价于仓库根解析，天然兼容旧行为。
  return path.posix.normalize(path.posix.join(path.posix.dirname(fromFile), raw));
}


function auditCrossRefs(crossRefs, anchorMap) {
  const defects = [];
  for (const r of crossRefs) {
    const normalizedTo = resolveCrossRefPath(r.fromFile, r.toFile);
    if (!anchorMap[normalizedTo]) {
      // Q-CQ-B08-007 门禁语义：交叉引用指向不存在（或未被 git 跟踪）的目标 .md 文档，
      // 此前被 continue 静默跳过造成漏报；现计为必须阻断门禁的高危缺陷。
      defects.push({
        type: "xref",
        severity: "high",
        file: r.fromFile,
        message: `交叉引用目标文档缺失：${r.raw}（目标 ${normalizedTo} 不存在或未被跟踪）`,
      });
      continue;
    }
    if (r.anchor && !anchorMap[normalizedTo].has(r.anchor)) {
      defects.push({
        type: "xref",
        severity: "medium",
        file: r.fromFile,
        message: `交叉引用锚点不存在：${r.raw}（目标 ${normalizedTo} 缺少 #${r.anchor}）`,
      });
    }
  }
  return defects;
}


function parseCrossRefs(md, fromFile) {
  const links = collectMdLinks(md);
  const refs = [];
  for (const href of links) {
    if (href.startsWith("#")) {
      refs.push({ fromFile, toFile: fromFile, anchor: href.slice(1), raw: href });
      continue;
    }
    const m = href.match(/^([A-Za-z0-9_./-]+\.md)(#(.+))?$/);
    if (m) {
      refs.push({ fromFile, toFile: m[1], anchor: m[3] || null, raw: href });
    }
  }
  return refs;
}

module.exports = {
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
};
