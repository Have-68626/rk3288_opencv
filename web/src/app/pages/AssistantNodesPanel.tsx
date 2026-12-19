import { ReloadOutlined } from '@ant-design/icons'
import { Alert, Button, Card, Space, Spin, Tag, Typography } from 'antd'
import { useEffect, useState } from 'react'

import { getErrorMessage } from '../api/error'
import { listAssistantNodes, type AssistantNodeStatus } from './AssistantApi'
import { useI18n } from '../i18n'
import { useAppStore } from '../state/AppStore'

type State =
  | { status: 'loading' }
  | { status: 'ready'; nodes: AssistantNodeStatus[] }
  | { status: 'error'; message: string }

const KNOWN_NODES = ['laptop', 'node_a', 'node_b']

// 三节点在线/锁屏/同步健康度卡片（laptop / node_a / node_b）。
export function AssistantNodesPanel() {
  const { prefs } = useAppStore()
  const { t } = useI18n()
  const [state, setState] = useState<State>({ status: 'loading' })
  const [reloadKey, setReloadKey] = useState(0)

  useEffect(() => {
    let alive = true
    listAssistantNodes(prefs)
      .then((env) => {
        if (!alive) return
        if (!env.ok) {
          setState({ status: 'error', message: env.error.message || t('assistant.loadFail') })
          return
        }
        setState({ status: 'ready', nodes: env.data.nodes })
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

  return (
    <Card
      title={t('assistant.nodes.title')}
      extra={
        <Button icon={<ReloadOutlined />} onClick={refresh} loading={state.status === 'loading'}>
          {t('common.refresh')}
        </Button>
      }
    >
      {state.status === 'loading' ? (
        <Spin />
      ) : state.status === 'error' ? (
        <Alert
          type="error"
          showIcon
          message={t('assistant.nodes.title')}
          description={state.message}
          action={<Button size="small" onClick={refresh}>{t('common.retry')}</Button>}
        />
      ) : (
        <Space wrap>
          {buildNodeIds(state.nodes).map((nodeId) => {
            const node = state.nodes.find((n) => n.node_id === nodeId)
            const connected = Boolean(node?.connected)
            return (
              <Card key={nodeId} size="small" title={t('assistant.nodeCardTitle', { id: nodeId })}>
                <Space direction="vertical" size={4}>
                  <Tag color={connected ? 'green' : 'default'}>
                    {connected ? t('assistant.nodes.connected') : t('assistant.nodes.disconnected')}
                  </Tag>
                  <Typography.Text type="secondary">
                    {node?.handshake_complete
                      ? t('assistant.nodes.handshake')
                      : t('assistant.nodes.noHandshake')}
                  </Typography.Text>
                  <Typography.Text>
                    {t('assistant.nodes.seqs', {
                      tx: node?.last_tx_seq ?? 0,
                      rx: node?.last_rx_seq ?? 0,
                    })}
                  </Typography.Text>
                </Space>
              </Card>
            )
          })}
        </Space>
      )}
    </Card>
  )
}

function buildNodeIds(nodes: AssistantNodeStatus[]): string[] {
  const ids = [...KNOWN_NODES]
  for (const n of nodes) {
    if (!ids.includes(n.node_id)) ids.push(n.node_id)
  }
  return ids
}
