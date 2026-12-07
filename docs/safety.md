<!-- DOCSYNC_DOC
type=process
status=living
as_of=2026-12-07
-->

# Safety — 高风险路径与 MCP 权限

## Path Denylist

Never modify without explicit human approval:
- `.env`, `.env.*`
- `auth/`, `payments/`, `secrets/`, `credentials/`
- Any file containing API keys, tokens, or passwords
- CI/CD configuration (`.github/workflows/`)
- Branch protection rules / merge configuration

## 人工授权后的合并检查

权限由 [AGENTS.md](../AGENTS.md) 统一定义：禁止自动合并 master，提交和推送也须分别取得用户确认。以下只是取得授权后的必要检查，不构成授权：

- 必需 CI 通过，审查意见处理完成。
- 使用 squash and merge，标题遵循 Conventional Commits。
- 不破坏测试；远端写入和删除分支仍需对应明确授权。

## MCP Scopes

| MCP Server | Allowed Tools | Risk Level |
|------------|--------------|------------|
| `fetch` | read-only URL content | low |
| `tavily-search` | web search | low |
| `firecrawl` | web search + scrape + crawl | medium |
| `exa-search` | AI search | low |
| `excel-mcp` | read-only Excel | low |
| `zotero` | reference management | low |
| `memory` | knowledge graph | low |
| `sequential-thinking` | reasoning | low |
| `ida-pro-mcp` | reverse engineering tools | medium |
| `desktop-commander` | terminal management | high |
