import { KeyOutlined } from '@ant-design/icons'
import { Alert, Button, Card, Input, Space, Spin, message } from 'antd'
import { useEffect, useRef, useState } from 'react'

import { getErrorMessage } from '../api/error'
import {
  getAssistantPolicy,
  rotateAssistantPin,
  updateAssistantPolicy,
  type AssistantPolicy,
} from './AssistantApi'
import { useI18n } from '../i18n'
import { useAppStore } from '../state/AppStore'

type State =
  | { status: 'loading' }
  | { status: 'ready'; policy: AssistantPolicy }
  | { status: 'error'; message: string }

function splitCsv(text: string): string[] {
  return text
    .split(/[,，\s]+/)
    .map((s) => s.trim())
    .filter((s) => s.length > 0)
}

// 解析无操作回锁秒数：必须是十进制整数且在 1–86400 之间；非法返回 null。
// 用正则而非 Number() 是为了拒绝 "1e3"/"1.5"/"-1"/"0x10" 这类会被 Number 宽松接受的写法。
function parseIdleSec(raw: string): number | null {
  const text = raw.trim()
  if (!/^\d+$/.test(text)) return null
  const n = Number(text)
  if (!Number.isInteger(n) || n < 1 || n > 86400) return null
  return n
}

// 解析锁屏人脸阈值：必须是非空有限数字且在 0–1 之间；非法返回 null。
// 先判空串：Number('') === 0，若直接转数字会把空输入静默当成合法 0。
function parseFaceThreshold(raw: string): number | null {
  const text = raw.trim()
  if (text === '') return null
  const n = Number(text)
  if (!Number.isFinite(n) || n < 0 || n > 1) return null
  return n
}

// PIN 长度按 UTF-8 字节计（后端约束 6–64 字节），不能用 String.length：
// 一个汉字占 3 字节，按字符计数会误放行超长 PIN。
function utf8ByteLength(text: string): number {
  return new TextEncoder().encode(text).length
}

// 锁屏策略 / 授权白名单 / 常规 PIN 轮换。PIN 明文仅在提交请求体中出现一次，
// 输入框在提交瞬间清空，页面任何位置不回显明文。
export function AssistantPolicyPanel() {
  const { prefs } = useAppStore()
  const { t } = useI18n()
  const [state, setState] = useState<State>({ status: 'loading' })
  const [reloadKey, setReloadKey] = useState(0)
  const [authIds, setAuthIds] = useState('')
  const [publicTypes, setPublicTypes] = useState('')
  const [mirrorPkgs, setMirrorPkgs] = useState('')
  const [idleSec, setIdleSec] = useState('300')
  const [faceThreshold, setFaceThreshold] = useState('0.85')
  const [pinValue, setPinValue] = useState('')
  const [busy, setBusy] = useState(false)
  const [idleInvalid, setIdleInvalid] = useState(false)
  const [faceInvalid, setFaceInvalid] = useState(false)
  // 同步防重入锁：state 更新要等下一次渲染，同一事件循环内的连点只有 ref 能拦住。
  const busyRef = useRef(false)

  useEffect(() => {
    let alive = true
    getAssistantPolicy(prefs)
      .then((env) => {
        if (!alive) return
        if (!env.ok) {
          setState({ status: 'error', message: env.error.message || t('assistant.loadFail') })
          return
        }
        const p = env.data
        setState({ status: 'ready', policy: p })
        setAuthIds((p.authorizedUserIds ?? []).join(', '))
        setPublicTypes((p.publicLockCardTypes ?? []).join(', '))
        setMirrorPkgs((p.mirrorWhitelistPackages ?? []).join(', '))
        setIdleSec(String(p.autoLockIdleSec ?? 300))
        setFaceThreshold(String(p.faceLockThreshold ?? 0.85))
      })
      .catch((e: unknown) => {
        if (!alive) return
        setState({ status: 'error', message: getErrorMessage(e) || t('assistant.loadFail') })
      })
    return () => {
      alive = false
    }
  }, [prefs, reloadKey, t])

  const refresh = () => {
    setState({ status: 'loading' })
    setReloadKey((v) => v + 1)
  }

  const handleSavePolicy = async () => {
    if (busyRef.current) return
    const idle = parseIdleSec(idleSec)
    const threshold = parseFaceThreshold(faceThreshold)
    setIdleInvalid(idle === null)
    setFaceInvalid(threshold === null)
    // 非法输入直接阻止提交并展示字段错误，绝不把非法值静默归零后发给后端。
    if (idle === null || threshold === null) return
    const policy: AssistantPolicy = {
      authorizedUserIds: splitCsv(authIds),
      publicLockCardTypes: splitCsv(publicTypes),
      mirrorWhitelistPackages: splitCsv(mirrorPkgs),
      autoLockIdleSec: idle,
      faceLockThreshold: threshold,
    }
    busyRef.current = true
    setBusy(true)
    try {
      const env = await updateAssistantPolicy(prefs, policy)
      if (!env.ok) {
        message.error(env.error.message)
        return
      }
      message.success(t('assistant.policy.saved'))
      refresh()
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || t('assistant.policy.saveFail'))
    } finally {
      busyRef.current = false
      setBusy(false)
    }
  }

  const handleRotatePin = async () => {
    if (busyRef.current) return
    // 严禁 trim：PIN 的首尾空格也是明文的一部分，必须原样提交。
    const pin = pinValue
    const byteLen = utf8ByteLength(pin)
    if (byteLen < 6) {
      message.warning(t('assistant.pin.required'))
      return
    }
    if (byteLen > 64) {
      message.warning(t('assistant.pin.tooLong'))
      return
    }
    busyRef.current = true
    setBusy(true)
    // 提交瞬间清空输入框：明文不保留在页面状态中；校验失败时保留便于修改。
    setPinValue('')
    try {
      const env = await rotateAssistantPin(prefs, pin)
      if (!env.ok) {
        message.error(env.error.message)
        return
      }
      message.success(t('assistant.pin.rotated', { version: env.data.version }))
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || t('assistant.pin.rotateFail'))
    } finally {
      busyRef.current = false
      setBusy(false)
    }
  }

  return (
    <Card title={t('assistant.policy.title')}>
      {state.status === 'loading' ? (
        <Spin />
      ) : state.status === 'error' ? (
        <Alert
          type="error"
          showIcon
          message={t('assistant.policy.title')}
          description={state.message}
          action={<Button size="small" onClick={refresh}>{t('common.retry')}</Button>}
        />
      ) : (
        <Space direction="vertical" size={10} style={{ width: '100%' }}>
          <Input
            addonBefore={t('assistant.policy.authorizedIds')}
            value={authIds}
            onChange={(e) => setAuthIds(e.target.value)}
            placeholder={t('assistant.policy.authorizedIdsPlaceholder')}
          />
          <Input
            addonBefore={t('assistant.policy.publicCardTypes')}
            value={publicTypes}
            onChange={(e) => setPublicTypes(e.target.value)}
          />
          <Input
            addonBefore={t('assistant.policy.mirrorPackages')}
            value={mirrorPkgs}
            onChange={(e) => setMirrorPkgs(e.target.value)}
          />
          <Space wrap>
            <Input
              addonBefore={t('assistant.policy.idleSecLabel')}
              value={idleSec}
              status={idleInvalid ? 'error' : undefined}
              onChange={(e) => {
                setIdleSec(e.target.value)
                // 用户编辑后立即清除对应字段的旧错误，下一次提交重新校验。
                setIdleInvalid(false)
              }}
              style={{ width: 240 }}
            />
            <Input
              addonBefore={t('assistant.policy.faceThresholdLabel')}
              value={faceThreshold}
              status={faceInvalid ? 'error' : undefined}
              onChange={(e) => {
                setFaceThreshold(e.target.value)
                setFaceInvalid(false)
              }}
              style={{ width: 240 }}
            />
            <Button
              loading={busy}
              disabled={busy}
              onClick={() => { void handleSavePolicy() }}
            >
              {t('assistant.policy.save')}
            </Button>
          </Space>
          {idleInvalid ? (
            <Alert type="error" showIcon message={t('assistant.policy.idleSecInvalid')} />
          ) : null}
          {faceInvalid ? (
            <Alert type="error" showIcon message={t('assistant.policy.faceThresholdInvalid')} />
          ) : null}
          <Space wrap>
            <Input
              type="password"
              autoComplete="off"
              placeholder={t('assistant.pin.placeholder')}
              value={pinValue}
              onChange={(e) => setPinValue(e.target.value)}
              style={{ width: 320 }}
            />
            <Button
              icon={<KeyOutlined />}
              loading={busy}
              disabled={busy}
              onClick={() => { void handleRotatePin() }}
            >
              {t('assistant.pin.rotate')}
            </Button>
          </Space>
          <Alert type="info" message={t('assistant.pin.noEcho')} />
        </Space>
      )}
    </Card>
  )
}
