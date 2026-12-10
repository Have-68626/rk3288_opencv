// 顶栏连接徽标的判据（从 MainLayout 抽出，**刻意不依赖 antd / react-router**）。
// ★ 2026-09-28 新增（外部审查 [P2]「Web 后端断线后仍可能显示『已连接』」+ 独立复核）：
//   徽标此前**只**由 `serverSettings.status` 派生，而该状态只在「挂载时一次 + 用户手动刷新」时更新；
//   `GET /api/v1/health` 的周期检查结果只活在 `DegradedBanner` 的**局部** state 里
//   ⇒ 后端断线后徽标会**无限期**保持「已连接」。而 `docs/windows-web-spa/feature_parity.md` 明写
//   顶栏状态区就是健康检查的入口 ⇒ 这是**承诺与实现的错配**，不只是口味问题。
//
// 为什么抽成独立模块：这样这条判据能用**纯函数单测**覆盖，既不必为它搭 MainLayout 的渲染架子
// （Layout/Menu/react-router 全套），也不会让测试在 node 环境里因为 import antd 而失败。

import zhCN, { type TKey } from '../i18n/zh-CN'

export type ServerStatus = 'idle' | 'loading' | 'ready' | 'error'

// 文案取词器：MainLayout 传入 useI18n().t；默认使用中文词典，保持纯函数测试与
// 既有调用点的中文行为不变（M4-4）。
export type BadgeText = (key: TKey) => string
const defaultText: BadgeText = (key) => zhCN[key]

export function statusToBadge(status: ServerStatus, text: BadgeText = defaultText) {
  if (status === 'ready') return { status: 'success' as const, text: text('badge.connected') }
  if (status === 'loading') return { status: 'processing' as const, text: text('badge.requesting') }
  if (status === 'error') return { status: 'error' as const, text: text('badge.error') }
  return { status: 'default' as const, text: text('badge.notLoaded') }
}

// 徽标 = **健康检查优先**：最近一次健康检查失败 ⇒ 「未连接」；成功或**尚无判定**（`undefined`）
// ⇒ 沿用 settings 派生的状态（保持既有行为不变 —— `undefined` 是启动初期的常态，不得据此报警）。
export function badgeFor(
  serverStatus: ServerStatus,
  healthProbe: boolean | undefined,
  text: BadgeText = defaultText,
) {
  if (healthProbe === false) return { status: 'error' as const, text: text('badge.disconnected') }
  return statusToBadge(serverStatus, text)
}
