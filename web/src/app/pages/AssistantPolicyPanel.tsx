import { KeyOutlined } from '@ant-design/icons'
import { Alert, Button, Card, Input, Space, Spin, message } from 'antd'
import { useEffect, useState } from 'react'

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
    const policy: AssistantPolicy = {
      authorizedUserIds: splitCsv(authIds),
      publicLockCardTypes: splitCsv(publicTypes),
      mirrorWhitelistPackages: splitCsv(mirrorPkgs),
      autoLockIdleSec: Number(idleSec) || 0,
      faceLockThreshold: Number(faceThreshold) || 0,
    }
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
    }
  }

  const handleRotatePin = async () => {
    const pin = pinValue.trim()
    if (pin.length < 6) {
      message.warning(t('assistant.pin.required'))
      return
    }
    // 提交瞬间清空输入框：明文不保留在页面状态中。
    setPinValue('')
    setBusy(true)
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
              onChange={(e) => setIdleSec(e.target.value)}
              style={{ width: 240 }}
            />
            <Input
              addonBefore={t('assistant.policy.faceThresholdLabel')}
              value={faceThreshold}
              onChange={(e) => setFaceThreshold(e.target.value)}
              style={{ width: 240 }}
            />
            <Button onClick={() => { void handleSavePolicy() }}>{t('assistant.policy.save')}</Button>
          </Space>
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
