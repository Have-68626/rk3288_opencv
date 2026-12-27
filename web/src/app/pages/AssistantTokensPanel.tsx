import { SafetyCertificateOutlined } from '@ant-design/icons'
import { Alert, Button, Card, Input, Space, Spin, Tag, message } from 'antd'
import { useEffect, useState } from 'react'

import { getErrorMessage } from '../api/error'
import {
  issueAssistantToken,
  listAssistantTokens,
  revokeAssistantToken,
  type AssistantTokenInfo,
} from './AssistantApi'
import { useI18n } from '../i18n'
import { useAppStore } from '../state/AppStore'

type State =
  | { status: 'loading' }
  | { status: 'ready'; tokens: AssistantTokenInfo[] }
  | { status: 'error'; message: string }

// L0/L1 作用域 Token 签发与吊销：签发返回的明文 Token 仅在本次结果区显示一次，
// 列表接口永不返回明文。
export function AssistantTokensPanel() {
  const { prefs } = useAppStore()
  const { t } = useI18n()
  const [state, setState] = useState<State>({ status: 'loading' })
  const [reloadKey, setReloadKey] = useState(0)
  const [label, setLabel] = useState('')
  const [issuedToken, setIssuedToken] = useState('')
  const [busy, setBusy] = useState(false)

  useEffect(() => {
    let alive = true
    listAssistantTokens(prefs)
      .then((env) => {
        if (!alive) return
        if (!env.ok) {
          setState({ status: 'error', message: env.error.message || t('assistant.loadFail') })
          return
        }
        setState({ status: 'ready', tokens: env.data.tokens })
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

  const handleIssue = async (scope: 'l0_read' | 'l1_write') => {
    setBusy(true)
    try {
      const env = await issueAssistantToken(prefs, scope, label.trim())
      if (!env.ok) {
        message.error(env.error.message)
        return
      }
      setIssuedToken(env.data.token)
      message.success(t('assistant.tokens.issued'))
      refresh()
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || t('assistant.tokens.issueFail'))
    } finally {
      setBusy(false)
    }
  }

  const handleRevoke = async (tokenId: string) => {
    setBusy(true)
    try {
      const env = await revokeAssistantToken(prefs, tokenId)
      if (!env.ok) {
        message.error(env.error.message)
        return
      }
      message.success(t('assistant.tokens.revokedOk'))
      refresh()
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || t('assistant.tokens.revokeFail'))
    } finally {
      setBusy(false)
    }
  }

  return (
    <Card title={t('assistant.tokens.title')}>
      <Space wrap>
        <Input
          placeholder={t('assistant.tokens.labelPlaceholder')}
          value={label}
          onChange={(e) => setLabel(e.target.value)}
          style={{ width: 240 }}
        />
        <Button
          icon={<SafetyCertificateOutlined />}
          loading={busy}
          onClick={() => { void handleIssue('l0_read') }}
        >
          {t('assistant.tokens.issueL0')}
        </Button>
        <Button
          icon={<SafetyCertificateOutlined />}
          loading={busy}
          onClick={() => { void handleIssue('l1_write') }}
        >
          {t('assistant.tokens.issueL1')}
        </Button>
      </Space>

      {issuedToken ? (
        <div style={{ marginTop: 12 }}>
          <Alert
            type="warning"
            showIcon
            message={t('assistant.tokens.issuedOnce')}
            description={issuedToken}
          />
        </div>
      ) : null}

      <div style={{ marginTop: 12 }}>
        {state.status === 'loading' ? (
          <Spin />
        ) : state.status === 'error' ? (
          <Alert
            type="error"
            showIcon
            message={t('assistant.tokens.title')}
            description={state.message}
            action={<Button size="small" onClick={refresh}>{t('common.retry')}</Button>}
          />
        ) : state.tokens.length === 0 ? (
          <Alert type="info" message={t('assistant.tokens.empty')} />
        ) : (
          <Space direction="vertical" size={8} style={{ width: '100%' }}>
            {state.tokens.map((token) => (
              <Space key={token.token_id} wrap>
                <Tag color={token.revoked ? 'default' : 'blue'}>{token.scope}</Tag>
                <span>{token.token_id}</span>
                <span>{token.label}</span>
                <Tag color={token.revoked ? 'red' : 'green'}>
                  {token.revoked ? t('assistant.tokens.revoked') : t('assistant.tokens.active')}
                </Tag>
                <Button
                  size="small"
                  danger
                  disabled={token.revoked || busy}
                  aria-label={t('assistant.tokens.revokeAria', { id: token.token_id })}
                  onClick={() => { void handleRevoke(token.token_id) }}
                >
                  {t('assistant.tokens.revoke')}
                </Button>
              </Space>
            ))}
          </Space>
        )}
      </div>
    </Card>
  )
}
