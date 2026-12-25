// W3-2：AssistantApi 契约单测。
//
// 目的：不 mock AssistantApi 内部，而是走真实 fetchJson 路径，钉住 11 个助手 API 方法
// 的精确 URL、HTTP method、Content-Type / Authorization 请求头与 JSON 请求体，
// 防止后续重构悄悄改坏与后端 /api/v1/assistant/* 的接口契约。
import { afterEach, beforeEach, describe, expect, it, vi } from 'vitest'

import { API_TOKEN_STORAGE_KEY, defaultPrefs } from '../../state/prefs'
import {
  createAssistantTodo,
  deleteAssistantTodo,
  getAssistantPolicy,
  issueAssistantToken,
  listAssistantNodes,
  listAssistantTodos,
  listAssistantTokens,
  patchAssistantTodo,
  revokeAssistantToken,
  rotateAssistantPin,
  updateAssistantPolicy,
  type AssistantPolicy,
} from '../AssistantApi'

// 合成测试 Token：仅用于断言 Bearer 头透传，严禁换成真实凭据。
const TEST_TOKEN = 'test-assistant-token'
// 与实现保持同一来源：VITE_API_BASE 为空时基址为空串。
const BASE = (import.meta.env.VITE_API_BASE as string | undefined) || ''
const ASSISTANT = `${BASE}/api/v1/assistant`

interface RecordedCall {
  url: string
  init: RequestInit
}

let calls: RecordedCall[] = []
let nextEnvelope: unknown = { ok: true, data: {} }
const mockFetch = vi.fn()

// 指定下一次请求返回的 envelope（不用 mockResolvedValueOnce：它会覆盖
// mockImplementation，导致调用不被记录）。
function respondOnce(envelope: unknown) {
  nextEnvelope = envelope
}

function jsonResponse(body: unknown, status = 200) {
  return {
    ok: status >= 200 && status < 300,
    status,
    text: async () => JSON.stringify(body),
  } as unknown as Response
}

// 最小 localStorage 桩：getApiToken() 从该存储读取 Bearer token，
// 与 ServicePage.test.tsx 的全局桩风格一致。
function installStorage() {
  const backing = new Map<string, string>()
  backing.set(API_TOKEN_STORAGE_KEY, TEST_TOKEN)
  const storage = {
    getItem: (k: string) => backing.get(k) ?? null,
    setItem: (k: string, v: string) => {
      backing.set(k, String(v))
    },
    removeItem: (k: string) => {
      backing.delete(k)
    },
    clear: () => {
      backing.clear()
    },
  }
  vi.stubGlobal('localStorage', storage)
}

beforeEach(() => {
  calls = []
  nextEnvelope = { ok: true, data: {} }
  // fetchJson 用 window.setTimeout/clearTimeout —— node 环境无 window，指向全局。
  vi.stubGlobal('window', globalThis)
  installStorage()
  mockFetch.mockReset()
  mockFetch.mockImplementation(async (input: string, init?: RequestInit) => {
    calls.push({ url: String(input), init: init ?? {} })
    return jsonResponse(nextEnvelope)
  })
  vi.stubGlobal('fetch', mockFetch)
})

afterEach(() => {
  // 恢复全局桩，避免污染其它测试文件。
  vi.unstubAllGlobals()
})

// 断言本次调用有且仅有 1 次 fetch，并核对 URL / method / 请求头 / 请求体。
function assertSingleRequest(url: string, method: string, expectedBody?: unknown) {
  expect(calls).toHaveLength(1)
  const { url: actualUrl, init } = calls[0]
  expect(actualUrl).toBe(url)
  expect((init.method ?? 'GET').toUpperCase()).toBe(method)
  expect(init.headers).toEqual({
    'Content-Type': 'application/json',
    Authorization: `Bearer ${TEST_TOKEN}`,
  })
  if (expectedBody === undefined) {
    expect(init.body).toBeUndefined()
  } else {
    expect(typeof init.body).toBe('string')
    expect(JSON.parse(init.body as string)).toEqual(expectedBody)
  }
}

const policy: AssistantPolicy = {
  authorizedUserIds: ['owner'],
  publicLockCardTypes: ['weather', 'holiday'],
  mirrorWhitelistPackages: ['ph.spacedesk.beta'],
  autoLockIdleSec: 600,
  faceLockThreshold: 0.9,
}

describe('AssistantApi 契约（真实 fetchJson 路径）', () => {
  it('listAssistantNodes：GET /nodes 并透传 envelope', async () => {
    const envelope = { ok: true, data: { nodes: [] } }
    respondOnce(envelope)
    const res = await listAssistantNodes(defaultPrefs)
    assertSingleRequest(`${ASSISTANT}/nodes`, 'GET')
    expect(res).toEqual(envelope)
  })

  it('listAssistantTodos：GET /todos 并透传 envelope', async () => {
    const envelope = { ok: true, data: { todos: [] } }
    respondOnce(envelope)
    const res = await listAssistantTodos(defaultPrefs)
    assertSingleRequest(`${ASSISTANT}/todos`, 'GET')
    expect(res).toEqual(envelope)
  })

  it('createAssistantTodo：POST /todos 且 body 与入参一致', async () => {
    const envelope = { ok: true, data: { todo_id: 'todo-2' } }
    respondOnce(envelope)
    const draft = { title: '买牛奶', note: '两瓶' }
    const res = await createAssistantTodo(defaultPrefs, draft)
    assertSingleRequest(`${ASSISTANT}/todos`, 'POST', draft)
    expect(res).toEqual(envelope)
  })

  it('patchAssistantTodo：PATCH /todos 且 body 仅包含传入字段', async () => {
    const envelope = { ok: true, data: { todo_id: 'todo-1', completed: true } }
    respondOnce(envelope)
    const patch = { todo_id: 'todo-1', completed: true }
    const res = await patchAssistantTodo(defaultPrefs, patch)
    // 逐字比对：不得把未传入的 title/note/deleted 等缺省字段带进请求体。
    assertSingleRequest(`${ASSISTANT}/todos`, 'PATCH', patch)
    expect(res).toEqual(envelope)
  })

  it('deleteAssistantTodo：DELETE /todos 且 body 为 {todo_id}', async () => {
    const envelope = { ok: true, data: { todo_id: 'todo-1', deleted: true } }
    respondOnce(envelope)
    const res = await deleteAssistantTodo(defaultPrefs, 'todo-1')
    assertSingleRequest(`${ASSISTANT}/todos`, 'DELETE', { todo_id: 'todo-1' })
    expect(res).toEqual(envelope)
  })

  it('getAssistantPolicy：GET /policy 并透传 envelope', async () => {
    const envelope = { ok: true, data: policy }
    respondOnce(envelope)
    const res = await getAssistantPolicy(defaultPrefs)
    assertSingleRequest(`${ASSISTANT}/policy`, 'GET')
    expect(res).toEqual(envelope)
  })

  it('updateAssistantPolicy：PUT /policy 且 body 为完整策略对象', async () => {
    const envelope = { ok: true, data: policy }
    respondOnce(envelope)
    const res = await updateAssistantPolicy(defaultPrefs, policy)
    assertSingleRequest(`${ASSISTANT}/policy`, 'PUT', policy)
    expect(res).toEqual(envelope)
  })

  it('rotateAssistantPin：无 version 时 PUT /pin 仅携带 {pin}', async () => {
    const envelope = { ok: true, data: { version: 3, delivered: 1 } }
    respondOnce(envelope)
    const res = await rotateAssistantPin(defaultPrefs, '123456')
    assertSingleRequest(`${ASSISTANT}/pin`, 'PUT', { pin: '123456' })
    expect(res).toEqual(envelope)
  })

  it('rotateAssistantPin：正整数 version 时携带 {pin, version}', async () => {
    const envelope = { ok: true, data: { version: 4 } }
    respondOnce(envelope)
    const res = await rotateAssistantPin(defaultPrefs, '123456', 3)
    assertSingleRequest(`${ASSISTANT}/pin`, 'PUT', { pin: '123456', version: 3 })
    expect(res).toEqual(envelope)
  })

  it('rotateAssistantPin：version 为 0 时视为未提供，只发 {pin}', async () => {
    respondOnce({ ok: true, data: { version: 1 } })
    await rotateAssistantPin(defaultPrefs, '123456', 0)
    assertSingleRequest(`${ASSISTANT}/pin`, 'PUT', { pin: '123456' })
  })

  it('listAssistantTokens：GET /tokens 并透传 envelope', async () => {
    const envelope = { ok: true, data: { tokens: [] } }
    respondOnce(envelope)
    const res = await listAssistantTokens(defaultPrefs)
    assertSingleRequest(`${ASSISTANT}/tokens`, 'GET')
    expect(res).toEqual(envelope)
  })

  it('issueAssistantToken：POST /tokens 且 body 为 {scope, label}', async () => {
    const envelope = { ok: true, data: { token_id: 'tok-l0', token: 'plain-token-l0', scope: 'l0_read' } }
    respondOnce(envelope)
    const res = await issueAssistantToken(defaultPrefs, 'l0_read', 'browser')
    assertSingleRequest(`${ASSISTANT}/tokens`, 'POST', { scope: 'l0_read', label: 'browser' })
    expect(res).toEqual(envelope)
  })

  it('revokeAssistantToken：DELETE /tokens 且 body 为 {token_id}', async () => {
    const envelope = { ok: true, data: { token_id: 'tok-1', revoked: true } }
    respondOnce(envelope)
    const res = await revokeAssistantToken(defaultPrefs, 'tok-1')
    assertSingleRequest(`${ASSISTANT}/tokens`, 'DELETE', { token_id: 'tok-1' })
    expect(res).toEqual(envelope)
  })
})
