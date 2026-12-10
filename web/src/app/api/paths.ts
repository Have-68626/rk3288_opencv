/** Central API path constants. All modules MUST use these instead of literal strings. */
const BASE = (import.meta.env.VITE_API_BASE as string | undefined) || ''

export const API = {
  // Health
  health: `${BASE}/api/v1/health`,

  // Faces（当前帧人脸快照；**不套 Envelope**）
  faces: `${BASE}/api/v1/faces`,

  // Persons（人员图库：列表 / 删除 / 重命名，M4-3a 服务端 CRUD）
  persons: `${BASE}/api/v1/persons`,

  // Cameras
  cameras: `${BASE}/api/v1/cameras`,

  // Settings
  settings: `${BASE}/api/v1/settings`,
  settingsValidate: `${BASE}/api/v1/settings/validate`,

  // Models
  models: `${BASE}/api/v1/models`,
  modelsReload: `${BASE}/api/v1/models/reload`,

  // Actions
  enroll: `${BASE}/api/v1/actions/enroll`,
  clearDb: `${BASE}/api/v1/actions/db/clear`,
  openPrivacy: `${BASE}/api/v1/actions/privacy/open`,
  flip: `${BASE}/api/v1/camera/flip`,
  rotateKey: `${BASE}/api/v1/actions/crypto/rotate`,
} as const

// 人员 ID 作为路径参数：按 M4-3a 契约做 URL 编码（后端负责解码与合法性校验）。
export const personPath = (personId: string) => `${API.persons}/${encodeURIComponent(personId)}`
