import { fetchJson } from '../api/http'
import type { ApiEnvelope } from '../api/types'
import type { LocalPrefs } from '../state/prefs'

// A5-1：桌面助手管理页 REST 封装（对应 Task A2-3 的 /api/v1/assistant/* 端点）。
const BASE = (import.meta.env.VITE_API_BASE as string | undefined) || ''
const ASSISTANT = `${BASE}/api/v1/assistant`

export interface AssistantNodeStatus {
  node_id: string
  connected: boolean
  handshake_complete: boolean
  last_tx_seq: number
  last_rx_seq: number
}

export interface AssistantTodo {
  todo_id: string
  title: string
  note: string
  completed: boolean
  deleted: boolean
  doc_rev: number
  last_writer: string
  is_conflict_copy: boolean
}

export interface AssistantPolicy {
  authorizedUserIds: string[]
  publicLockCardTypes: string[]
  mirrorWhitelistPackages: string[]
  autoLockIdleSec: number
  faceLockThreshold: number
}

export interface AssistantTokenInfo {
  token_id: string
  scope: string
  label: string
  revoked: boolean
}

export interface AssistantIssuedToken {
  token_id: string
  token: string
  scope: string
}

export interface AssistantPinResult {
  version: number
  delivered?: number
}

const opts = (prefs: LocalPrefs) => ({
  timeoutMs: prefs.apiTimeoutMs,
  logLevel: prefs.logLevel,
  cacheStrategy: 'no-cache' as const,
})

export function listAssistantNodes(prefs: LocalPrefs) {
  return fetchJson<ApiEnvelope<{ nodes: AssistantNodeStatus[] }>>(`${ASSISTANT}/nodes`, {
    method: 'GET',
    ...opts(prefs),
  })
}

export function listAssistantTodos(prefs: LocalPrefs) {
  return fetchJson<ApiEnvelope<{ todos: AssistantTodo[] }>>(`${ASSISTANT}/todos`, {
    method: 'GET',
    ...opts(prefs),
  })
}

export function createAssistantTodo(prefs: LocalPrefs, draft: { title: string; note?: string }) {
  return fetchJson<ApiEnvelope<AssistantTodo>>(`${ASSISTANT}/todos`, {
    method: 'POST',
    body: JSON.stringify(draft),
    ...opts(prefs),
  })
}

export function patchAssistantTodo(
  prefs: LocalPrefs,
  patch: {
    todo_id: string
    title?: string
    note?: string
    completed?: boolean
    deleted?: boolean
  },
) {
  return fetchJson<ApiEnvelope<AssistantTodo>>(`${ASSISTANT}/todos`, {
    method: 'PATCH',
    body: JSON.stringify(patch),
    ...opts(prefs),
  })
}

export function deleteAssistantTodo(prefs: LocalPrefs, todoId: string) {
  return fetchJson<ApiEnvelope<AssistantTodo>>(`${ASSISTANT}/todos`, {
    method: 'DELETE',
    body: JSON.stringify({ todo_id: todoId }),
    ...opts(prefs),
  })
}

export function getAssistantPolicy(prefs: LocalPrefs) {
  return fetchJson<ApiEnvelope<AssistantPolicy>>(`${ASSISTANT}/policy`, {
    method: 'GET',
    ...opts(prefs),
  })
}

export function updateAssistantPolicy(prefs: LocalPrefs, policy: AssistantPolicy) {
  return fetchJson<ApiEnvelope<AssistantPolicy>>(`${ASSISTANT}/policy`, {
    method: 'PUT',
    body: JSON.stringify(policy),
    ...opts(prefs),
  })
}

export function rotateAssistantPin(prefs: LocalPrefs, pin: string, version?: number) {
  const body = version && version > 0 ? { pin, version } : { pin }
  return fetchJson<ApiEnvelope<AssistantPinResult>>(`${ASSISTANT}/pin`, {
    method: 'PUT',
    body: JSON.stringify(body),
    ...opts(prefs),
  })
}

export function listAssistantTokens(prefs: LocalPrefs) {
  return fetchJson<ApiEnvelope<{ tokens: AssistantTokenInfo[] }>>(`${ASSISTANT}/tokens`, {
    method: 'GET',
    ...opts(prefs),
  })
}

export function issueAssistantToken(
  prefs: LocalPrefs,
  scope: 'l0_read' | 'l1_write',
  label: string,
) {
  return fetchJson<ApiEnvelope<AssistantIssuedToken>>(`${ASSISTANT}/tokens`, {
    method: 'POST',
    body: JSON.stringify({ scope, label }),
    ...opts(prefs),
  })
}

export function revokeAssistantToken(prefs: LocalPrefs, tokenId: string) {
  return fetchJson<ApiEnvelope<{ token_id: string; revoked: boolean }>>(`${ASSISTANT}/tokens`, {
    method: 'DELETE',
    body: JSON.stringify({ token_id: tokenId }),
    ...opts(prefs),
  })
}
