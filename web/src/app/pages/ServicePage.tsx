import { PlayCircleOutlined, ReloadOutlined, StopOutlined } from '@ant-design/icons'
import {
  Alert,
  Button,
  Card,
  Descriptions,
  Modal,
  Space,
  Spin,
  Tag,
  Typography,
  message,
} from 'antd'
import { useEffect, useRef, useState } from 'react'

import { getErrorMessage } from '../api/error'
import { ApiError } from '../api/http'
import { useAppStore } from '../state/AppStore'
import { useI18n } from '../i18n'
import {
  getServiceStatus,
  restartService,
  startService,
  stopService,
  type ServiceStatus,
} from './ServiceApi'

// W-04：服务管理页（#/service，路由级懒加载分包，禁止顶层静态导入本页）。
// 消费 W2-3 的 Admin 作用域端点 GET /api/v1/service/status 与 POST start|stop|restart：
//  - Windows 由 vf_service_guard 守护进程提供状态与引擎控制；
//  - Linux 等平台守护未配置，后端统一返回 503 service_guard_unavailable，页面降级为
//    「不可用」提示并禁用所有操作按钮（不展示误导性的可点击控件）。
type Action = 'start' | 'stop' | 'restart'
type ConfirmAction = 'stop' | 'restart'

type LoadState =
  | { status: 'loading' }
  | { status: 'ready'; data: ServiceStatus }
  | { status: 'unavailable'; message: string }
  | { status: 'error'; message: string }

// 仅当后端返回 503 service_guard_unavailable 时进入「不可用」降级态；
// 其他远端/网络错误走普通错误态（可重试）。
function isGuardUnavailable(e: unknown): boolean {
  return e instanceof ApiError && e.code === 'service_guard_unavailable'
}

// 运行时长格式化：< 1 小时显示 mm:ss，否则 hh:mm:ss；非法值回退占位符。
// 保持与 locale 无关，便于测试与 Cypress 断言。
function formatUptime(ms: number, fallback: string): string {
  if (!Number.isFinite(ms) || ms < 0) return fallback
  const total = Math.floor(ms / 1000)
  const h = Math.floor(total / 3600)
  const m = Math.floor((total % 3600) / 60)
  const s = total % 60
  const pad = (n: number) => String(n).padStart(2, '0')
  return h > 0 ? `${pad(h)}:${pad(m)}:${pad(s)}` : `${pad(m)}:${pad(s)}`
}

// 守护 health 原值（running/stopped/backoff 等）直接展示，仅按已知取值着色。
const HEALTH_COLOR: Record<string, string> = {
  running: 'green',
  stopped: 'default',
  backoff: 'orange',
}

export function ServicePage() {
  const { prefs } = useAppStore()
  const { t } = useI18n()
  const [state, setState] = useState<LoadState>({ status: 'loading' })
  // 刷新/重试自增计数器触发 effect 重跑（沿用 PersonsPage 的 reloadKey 范式）。
  const [reloadKey, setReloadKey] = useState(0)
  // pendingAction 同时充当 UI busy 标志与发起按钮的 loading 来源；
  // busyRef 是同步锁：React state 更新是异步的，仅靠 busy 会让同步连点放出第二次 POST。
  const [pendingAction, setPendingAction] = useState<Action | null>(null)
  const busyRef = useRef(false)
  const [confirmAction, setConfirmAction] = useState<ConfirmAction | null>(null)
  const busy = pendingAction !== null

  useEffect(() => {
    let alive = true
    getServiceStatus(prefs)
      .then((env) => {
        if (!alive) return
        if (!env.ok) {
          setState({ status: 'error', message: env.error.message || t('service.loadFail') })
          return
        }
        setState({ status: 'ready', data: env.data })
      })
      .catch((e: unknown) => {
        if (!alive) return
        if (isGuardUnavailable(e)) {
          setState({ status: 'unavailable', message: getErrorMessage(e) })
          return
        }
        setState({ status: 'error', message: getErrorMessage(e) || t('service.loadFail') })
      })
    return () => {
      alive = false
    }
  }, [prefs, reloadKey, t])

  const handleRefresh = () => {
    // POST 动作进行中屏蔽刷新：否则旧状态的 GET 响应可能晚于 POST 返回并覆盖刚更新的快照。
    if (busyRef.current) return
    setState({ status: 'loading' })
    setReloadKey((v) => v + 1)
  }

  // 仅 ready 且非 busy 时才允许发起操作；503 不可用/加载中/错误态一律禁用。
  const canAct = state.status === 'ready' && !busy

  const runAction = async (action: Action) => {
    // 同步锁兜底：连点时第二次调用直接返回，不产生第二个 POST。
    if (busyRef.current) return
    if (state.status !== 'ready') return
    busyRef.current = true
    setPendingAction(action)
    try {
      const env =
        action === 'start'
          ? await startService(prefs)
          : action === 'stop'
            ? await stopService(prefs)
            : await restartService(prefs)
      if (!env.ok) {
        message.error(env.error.message || t('service.actionFail'))
        return
      }
      // 动作端点返回的守护快照与 status 同构，直接用它更新页面即可反映最新状态。
      setState({ status: 'ready', data: env.data })
      message.success(
        action === 'start'
          ? t('service.startOk')
          : action === 'stop'
            ? t('service.stopOk')
            : t('service.restartOk'),
      )
    } catch (e: unknown) {
      if (isGuardUnavailable(e)) {
        // 操作途中守护失联：切到不可用态并禁用按钮，避免继续对不可用守护连点。
        setState({ status: 'unavailable', message: getErrorMessage(e) })
        message.error(t('service.unavailableHint'))
      } else {
        message.error(getErrorMessage(e) || t('service.actionFail'))
      }
    } finally {
      busyRef.current = false
      setPendingAction(null)
      setConfirmAction(null)
    }
  }

  const requestConfirm = (action: ConfirmAction) => {
    if (!canAct) return
    setConfirmAction(action)
  }

  const empty = t('service.emptyValue')

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      <Card
        title={t('service.title')}
        extra={
          <Button
            icon={<ReloadOutlined />}
            onClick={handleRefresh}
            loading={state.status === 'loading'}
            disabled={busy}
            data-testid="service-refresh"
          >
            {t('service.refresh')}
          </Button>
        }
      >
        <Typography.Paragraph type="secondary">{t('service.description')}</Typography.Paragraph>

        {state.status === 'loading' ? (
          <div style={{ padding: '32px 0', textAlign: 'center' }}>
            <Space direction="vertical" align="center">
              <Spin />
              <Typography.Text type="secondary">{t('service.loading')}</Typography.Text>
            </Space>
          </div>
        ) : state.status === 'unavailable' ? (
          <Alert
            type="warning"
            showIcon
            message={t('service.unavailableTitle')}
            description={
              <Space direction="vertical" size={4}>
                <Typography.Text>{t('service.unavailableHint')}</Typography.Text>
                {state.message ? (
                  <Typography.Text type="secondary">{state.message}</Typography.Text>
                ) : null}
              </Space>
            }
            action={
              <Button
                size="small"
                icon={<ReloadOutlined />}
                onClick={handleRefresh}
                data-testid="service-retry"
              >
                {t('common.retry')}
              </Button>
            }
          />
        ) : state.status === 'error' ? (
          <Alert
            type="error"
            showIcon
            message={t('service.loadFail')}
            description={<Typography.Text>{state.message}</Typography.Text>}
            action={
              <Button
                size="small"
                icon={<ReloadOutlined />}
                onClick={handleRefresh}
                data-testid="service-retry"
              >
                {t('common.retry')}
              </Button>
            }
          />
        ) : (
          <Descriptions column={2} size="small" bordered>
            <Descriptions.Item label={t('service.health')}>
              <span data-testid="service-health">
                <Tag color={HEALTH_COLOR[state.data.health] ?? 'default'}>{state.data.health}</Tag>
              </span>
            </Descriptions.Item>
            <Descriptions.Item label={t('service.pid')}>
              <span data-testid="service-pid">{String(state.data.pid)}</span>
            </Descriptions.Item>
            <Descriptions.Item label={t('service.port')}>
              <span data-testid="service-port">{String(state.data.port)}</span>
            </Descriptions.Item>
            <Descriptions.Item label={t('service.boundPort')}>
              <span data-testid="service-bound-port">{String(state.data.bound_port)}</span>
            </Descriptions.Item>
            <Descriptions.Item label={t('service.version')}>
              <span data-testid="service-version">{state.data.version || empty}</span>
            </Descriptions.Item>
            <Descriptions.Item label={t('service.uptime')}>
              <span data-testid="service-uptime">
                {formatUptime(state.data.uptime_ms, empty)}
              </span>
            </Descriptions.Item>
            <Descriptions.Item label={t('service.lastExitReason')}>
              <span data-testid="service-last-exit-reason">
                {state.data.last_exit_reason || empty}
              </span>
            </Descriptions.Item>
            <Descriptions.Item label={t('service.restartCount')}>
              <span data-testid="service-restart-count">{String(state.data.restart_count)}</span>
            </Descriptions.Item>
            <Descriptions.Item label={t('service.nextRestartDelay')}>
              <span data-testid="service-next-restart-delay">
                {Number.isFinite(state.data.next_restart_delay_ms) &&
                state.data.next_restart_delay_ms >= 0
                  ? t('service.unitMs', { value: state.data.next_restart_delay_ms })
                  : empty}
              </span>
            </Descriptions.Item>
          </Descriptions>
        )}

        {/* 操作区始终渲染，使 503 降级态也能明确呈现「禁用」而非按钮凭空消失。 */}
        <Space style={{ marginTop: 16 }} wrap>
          <Button
            type="primary"
            icon={<PlayCircleOutlined />}
            data-testid="service-start"
            disabled={!canAct}
            loading={pendingAction === 'start'}
            onClick={() => {
              if (canAct) void runAction('start')
            }}
          >
            {t('service.start')}
          </Button>
          <Button
            icon={<ReloadOutlined />}
            data-testid="service-restart"
            disabled={!canAct}
            loading={pendingAction === 'restart'}
            onClick={() => requestConfirm('restart')}
          >
            {t('service.restart')}
          </Button>
          <Button
            danger
            icon={<StopOutlined />}
            data-testid="service-stop"
            disabled={!canAct}
            loading={pendingAction === 'stop'}
            onClick={() => requestConfirm('stop')}
          >
            {t('service.stop')}
          </Button>
        </Space>
      </Card>

      {/* 停止/重启二次确认：未点确认绝不发 POST；busy 期间禁止取消以免状态悬空。
          点确认即关闭弹窗再由操作区 loading 呈现进行中，因此不再传 confirmLoading（弹窗已关闭，该属性无可见效果）。 */}
      <Modal
        open={confirmAction !== null}
        title={
          confirmAction === 'stop'
            ? t('service.stopConfirmTitle')
            : t('service.restartConfirmTitle')
        }
        okText={confirmAction === 'stop' ? t('service.confirmStop') : t('service.confirmRestart')}
        cancelText={t('common.cancel')}
        okButtonProps={{ danger: confirmAction === 'stop' }}
        onOk={() => {
          const action = confirmAction
          setConfirmAction(null)
          if (action) void runAction(action)
        }}
        onCancel={() => {
          if (!busy) setConfirmAction(null)
        }}
      >
        <Typography.Paragraph>
          {confirmAction === 'stop'
            ? t('service.stopConfirmBody')
            : t('service.restartConfirmBody')}
        </Typography.Paragraph>
      </Modal>
    </Space>
  )
}
