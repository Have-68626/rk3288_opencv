import { fetchJson } from '../api/http'
import type { ApiEnvelope } from '../api/types'
import type { LocalPrefs } from '../state/prefs'

// Task W2-4（W-04）：服务管理页 REST 封装（对应 Task W2-3 的 /api/v1/service/* Admin 端点）。
// 字段名与 ServiceGuardHttp.cpp statusJson() 及 docs/windows-web-spa/openapi.yaml 逐字一致，
// 故意不做驼峰重命名，避免与后端 JSON 契约发生静默漂移。
// 鉴权（Bearer Admin Token）与错误归一（ApiError，含 503 service_guard_unavailable）由 fetchJson 统一处理。
const BASE = (import.meta.env.VITE_API_BASE as string | undefined) || ''
const SERVICE = `${BASE}/api/v1/service`

export interface ServiceStatus {
  pid: number
  port: number
  version: string
  uptime_ms: number
  last_exit_reason: string
  health: string
  restart_count: number
  next_restart_delay_ms: number
  bound_port: number
}

// 与 AssistantApi.ts 同口径：管理面状态必须实时（no-cache），并复用用户配置的超时与日志级别。
const opts = (prefs: LocalPrefs) => ({
  timeoutMs: prefs.apiTimeoutMs,
  logLevel: prefs.logLevel,
  cacheStrategy: 'no-cache' as const,
})

export function getServiceStatus(prefs: LocalPrefs) {
  return fetchJson<ApiEnvelope<ServiceStatus>>(`${SERVICE}/status`, {
    method: 'GET',
    ...opts(prefs),
  })
}

// 三个动作端点成功时都返回与 status 同构的守护快照（见 ServiceManageHandlers.cpp），
// 页面可直接用返回 data 更新状态，无需额外再发一次 GET。
function postAction(prefs: LocalPrefs, action: 'start' | 'stop' | 'restart') {
  return fetchJson<ApiEnvelope<ServiceStatus>>(`${SERVICE}/${action}`, {
    method: 'POST',
    ...opts(prefs),
  })
}

export function startService(prefs: LocalPrefs) {
  return postAction(prefs, 'start')
}

export function stopService(prefs: LocalPrefs) {
  return postAction(prefs, 'stop')
}

export function restartService(prefs: LocalPrefs) {
  return postAction(prefs, 'restart')
}
