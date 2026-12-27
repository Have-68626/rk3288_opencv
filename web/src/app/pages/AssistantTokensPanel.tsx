import { ReloadOutlined, SafetyCertificateOutlined } from '@ant-design/icons'
import { Alert, Button, Card, Input, Space, Spin, Tag, message } from 'antd'
import { useEffect, useRef, useState } from 'react'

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
  // 同步防重入锁：state 更新要等下一次渲染，同一事件循环内的连点只有 ref 能拦住。
  const busyRef = useRef(false)

  // 组件卸载时清空明文状态，避免已签发 Token 的明文残留在内存引用中。
  useEffect(() => {
    return () => {
      setIssuedToken('')
    }
  }, [])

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

  // 显式刷新/重试列表时先丢弃已展示的明文：用户主动刷新即表示已保存完毕。
  // 签发/吊销后的列表更新走 refresh()，不得清掉刚签发的明文。
  const handleRefreshList = () => {
    setIssuedToken('')
    refresh()
  }

  const handleClearToken = () => {
    setIssuedToken('')
  }

  const handleIssue = async (scope: 'l0_read' | 'l1_write') => {
    if (busyRef.current) return
    busyRef.current = true
    setBusy(true)
    try {
      const env = await issueAssistantToken(prefs, scope, label.trim())
      if (!env.ok) {
        message.error(env.error.message)
        return
      }
      setIssuedToken(env.data.token)
      message.success(t('assistant.tokens.issued'))
      // 刷新列表但保留刚签发的明文，用户需要时间复制保存。
      refresh()
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || t('assistant.tokens.issueFail'))
    } finally {
      busyRef.current = false
      setBusy(false)
    }
  }

  const handleRevoke = async (tokenId: string) => {
    if (busyRef.current) return
    busyRef.current = true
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
      busyRef.current = false
      setBusy(false)
    }
  }

  return (
    <Card
      title={t('assistant.tokens.title')}
      extra={
        <Button
          icon={<ReloadOutlined />}
          aria-label={t('assistant.tokens.refreshAria')}
          loading={state.status === 'loading'}
          disabled={busy}
          onClick={handleRefreshList}
        >
          {t('common.refresh')}
        </Button>
      }
    >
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
          disabled={busy}
          onClick={() => { void handleIssue('l0_read') }}
        >
          {t('assistant.tokens.issueL0')}
        </Button>
        <Button
          icon={<SafetyCertificateOutlined />}
          loading={busy}
          disabled={busy}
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
          <Button size="small" onClick={handleClearToken} style={{ marginTop: 8 }}>
            {t('assistant.tokens.clear')}
          </Button>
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
            action={<Button size="small" onClick={handleRefreshList}>{t('common.retry')}</Button>}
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
