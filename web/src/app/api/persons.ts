import type { ApiEnvelope, PersonsData } from './types'
import { fetchJson } from './http'
import type { LocalPrefs } from '../state/prefs'
import { API, personPath } from './paths'

// M4-3a 服务端人员图库 CRUD 的前端封装。
// 统一走 fetchJson（超时 / Bearer Token 透传 / 错误归一），GET 不参与缓存：
// 人员图库可被后端其他入口变更，缓存会展示过期列表。
export function listPersons(prefs: LocalPrefs) {
  return fetchJson<ApiEnvelope<PersonsData>>(API.persons, {
    method: 'GET',
    timeoutMs: prefs.apiTimeoutMs,
    logLevel: prefs.logLevel,
    cacheStrategy: 'no-cache',
  })
}

export function removePerson(prefs: LocalPrefs, personId: string) {
  return fetchJson<ApiEnvelope<Record<string, never>>>(personPath(personId), {
    method: 'DELETE',
    timeoutMs: prefs.apiTimeoutMs,
    logLevel: prefs.logLevel,
    cacheStrategy: 'no-cache',
  })
}

export function renamePerson(prefs: LocalPrefs, personId: string, newPersonId: string) {
  return fetchJson<ApiEnvelope<Record<string, never>>>(personPath(personId), {
    method: 'PATCH',
    body: JSON.stringify({ newPersonId }),
    timeoutMs: prefs.apiTimeoutMs,
    logLevel: prefs.logLevel,
    cacheStrategy: 'no-cache',
  })
}
