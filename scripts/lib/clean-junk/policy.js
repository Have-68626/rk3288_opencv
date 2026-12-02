"use strict";

// Task 5b（P-TOOL-01）：清理策略与匹配规则（自 scripts/clean-repo-junk.js 拆出，逻辑未改）。
const path = require("path");

function toPosixPath(p) {
  return p.replace(/\\/g, "/");
}


function normalizePattern(p) {
  return toPosixPath(p).replace(/^\.\//, "");
}


function escapeRegExp(s) {
  return s.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}


function globToRegExp(glob) {
  const g = normalizePattern(glob);
  let out = "^";
  for (let i = 0; i < g.length; i += 1) {
    const ch = g[i];
    if (ch === "*") {
      if (g[i + 1] === "*") {
        out += ".*";
        i += 1;
      } else {
        out += "[^/]*";
      }
      continue;
    }
    if (ch === "?") {
      out += "[^/]";
      continue;
    }
    out += escapeRegExp(ch);
  }
  out += "$";
  return new RegExp(out, "i");
}


function isGlobMatch(relPosixPath, pattern) {
  const re = globToRegExp(pattern);
  return re.test(normalizePattern(relPosixPath));
}


function isSubPath(child, parent) {
  const rel = path.relative(parent, child);
  return rel && !rel.startsWith("..") && !path.isAbsolute(rel);
}


function isSameOrSubPath(child, parent) {
  const c = path.resolve(child);
  const p = path.resolve(parent);
  if (c === p) return true;
  return isSubPath(c, p);
}


function safeRelPath(absPath, repoRoot) {
  const rel = path.relative(repoRoot, absPath);
  if (!rel || rel.startsWith("..") || path.isAbsolute(rel)) {
    throw new Error(`路径不在仓库根目录内: ${absPath}`);
  }
  return toPosixPath(rel);
}


function formatBytes(bytes) {
  if (!Number.isFinite(bytes)) return String(bytes);
  if (bytes < 1024) return `${bytes} B`;
  const units = ["KB", "MB", "GB", "TB"];
  let v = bytes;
  let idx = -1;
  while (v >= 1024 && idx < units.length - 1) {
    v /= 1024;
    idx += 1;
  }
  return `${v.toFixed(2)} ${units[idx]}`;
}


function createDefaultSnapshotOptions() {
  return {
    tree: {
      maxDepth: 6,
      maxEntries: 8000,
      maxChildrenPerDir: 200,
    },
    disk: {
      topN: 20,
    },
  };
}


function normalizeSnapshotOptions(cfg) {
  const base = createDefaultSnapshotOptions();
  const merged = {
    ...base,
    ...(cfg?.reports || {}),
    tree: { ...base.tree, ...(cfg?.reports?.tree || {}) },
    disk: { ...base.disk, ...(cfg?.reports?.disk || {}) },
  };
  const tree = merged.tree || base.tree;
  const disk = merged.disk || base.disk;
  return {
    tree: {
      maxDepth: Math.max(0, Number(tree.maxDepth) || base.tree.maxDepth),
      maxEntries: Math.max(100, Number(tree.maxEntries) || base.tree.maxEntries),
      maxChildrenPerDir: Math.max(10, Number(tree.maxChildrenPerDir) || base.tree.maxChildrenPerDir),
    },
    disk: {
      topN: Math.max(5, Number(disk.topN) || base.disk.topN),
    },
  };
}


function makeSnapshotLabel(cmd, stage) {
  return `${cmd}-${stage}`;
}


function shouldSkipDirName(name, skipDirNames) {
  return skipDirNames.some((d) => d.toLowerCase() === name.toLowerCase());
}


function segmentGlobToRegExp(seg) {
  let out = "^";
  for (let i = 0; i < seg.length; i += 1) {
    const ch = seg[i];
    if (ch === "*") out += ".*";
    else if (ch === "?") out += ".";
    else out += escapeRegExp(ch);
  }
  out += "$";
  return new RegExp(out, "i");
}


function toAbsPath(repoRoot, p, defaultBase) {
  if (!p) return null;
  if (path.isAbsolute(p)) return p;
  if (defaultBase) return path.join(defaultBase, p);
  return path.join(repoRoot, p);
}


function isProtectedByExtension(absPath, protectedExts) {
  const ext = path.extname(absPath).toLowerCase();
  return protectedExts.some((e) => e.toLowerCase() === ext);
}


function joinReasons(existing, add) {
  const s = new Set(existing || []);
  for (const r of add || []) s.add(r);
  return Array.from(s);
}


function defaultConfig() {
  return {
    schemaVersion: 1,
    outputDir: "ErrorLog/cleanup",
    quarantineDir: null,
    reports: createDefaultSnapshotOptions(),
    whitelist: [],
    protect: [
      ".git",
      ".git/**",
      ".trae",
      ".trae/**",
      "src",
      "src/**",
      "app",
      "app/**",
      "docs",
      "docs/**",
      "config",
      "config/**",
      "gradle",
      "gradle/**",
      "CMakeLists.txt",
      "README.md",
      "README_BUILD.md",
      "DEVELOP.md",
      "CREDITS.md",
      "CHANGELOG.md",
      ".gitignore",
      "**/*.keystore",
      "**/*.jks",
      "**/*.p12",
      "**/*.pfx",
      "**/*.pem",
      "**/*.key",
      "**/*.crt",
      "**/*.cer",
      "**/*.env",
    ],
    protectedFileExtensions: [
      ".c",
      ".cc",
      ".cpp",
      ".cxx",
      ".h",
      ".hpp",
      ".java",
      ".kt",
      ".kts",
      ".xml",
      ".gradle",
      ".cmake",
      ".mk",
      ".sln",
      ".vcxproj",
      ".props",
      ".targets",
      ".filters",
      ".bat",
      ".cmd",
      ".ps1",
      ".sh",
      ".yml",
      ".yaml",
      ".ini",
      ".json",
    ],
    scan: {
      skipDirs: [".git", ".trae"],
    },
    targets: [
      {
        id: "build_host",
        kind: "path",
        pattern: "build_host",
        action: "quarantine",
        reason: "构建产物目录（默认可重建）",
      },
      {
        id: "build_android_rk3288",
        kind: "path",
        pattern: "build_android_rk3288",
        action: "quarantine",
        reason: "构建产物/第三方源码镜像（默认可重建或可再拉取）",
      },
      {
        id: "build_win_wcfr",
        kind: "path",
        pattern: "build_win_wcfr",
        action: "quarantine",
        reason: "Windows 构建产物目录（默认可重建）",
      },
      {
        id: "system_garbage",
        kind: "glob",
        pattern: "**/.DS_Store",
        action: "delete",
        reason: "系统垃圾文件",
      },
      {
        id: "system_garbage_win",
        kind: "glob",
        pattern: "**/Thumbs.db",
        action: "delete",
        reason: "系统垃圾文件",
      },
      {
        id: "system_garbage_win2",
        kind: "glob",
        pattern: "**/desktop.ini",
        action: "delete",
        reason: "系统垃圾文件",
      },
    ],
  };
}
module.exports = {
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
};
