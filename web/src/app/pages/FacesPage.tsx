import { ReloadOutlined } from '@ant-design/icons'
import { Alert, Button, Card, Descriptions, Empty, Space, Spin, Table, Typography } from 'antd'
import type { TableColumnsType } from 'antd'
import { useEffect, useState } from 'react'

import { getFacesSnapshot } from '../api/faces'
import type { FaceDetection, FacesSnapshot } from '../api/types'
import { getErrorMessage } from '../api/error'
import { useAppStore } from '../state/AppStore'
import { useI18n } from '../i18n'

type LoadState =
  | { status: 'loading' }
  | { status: 'ready'; data: FacesSnapshot }
  | { status: 'error'; message: string }

function formatTimestamp(ms: number): string {
  if (!Number.isFinite(ms) || ms <= 0) return '—'
  return new Date(ms).toLocaleString()
}

function formatNumber(v: number | null, digits = 2): string {
  return typeof v === 'number' && Number.isFinite(v) ? v.toFixed(digits) : '—'
}

// 人脸识别结果页：展示 GET /api/v1/faces 返回的**当前帧**人脸检测快照。
// ⚠️ 该端点不含 personId 等身份字段 —— 身份标签仅绘制在预览画面上（见 openapi.yaml）。
export function FacesPage() {
  const { prefs } = useAppStore()
  const { t } = useI18n()
  const [state, setState] = useState<LoadState>({ status: 'loading' })
  // 刷新/重试以自增计数器触发 effect 重跑（沿用 PreviewPage 的 camRetry 范式）。
  const [reloadKey, setReloadKey] = useState(0)

  // 说明：初始 state 即 'loading'，effect 内不做**同步** setState（只在 await 后的
  // .then/.catch 回调里 setState），避免触发 react-hooks/set-state-in-effect 级联渲染告警。
  useEffect(() => {
    let alive = true
    getFacesSnapshot(prefs)
      .then((snap) => {
        if (!alive) return
        setState({ status: 'ready', data: snap })
      })
      .catch((e: unknown) => {
        if (!alive) return
        setState({ status: 'error', message: getErrorMessage(e) || t('faces.loadFail') })
      })
    return () => {
      alive = false
    }
  }, [prefs, reloadKey, t])

  // 手动刷新/重试：事件回调里同步置 loading 是安全的。
  const handleRefresh = () => {
    setState({ status: 'loading' })
    setReloadKey((v) => v + 1)
  }

  const columns: TableColumnsType<FaceDetection> = [
    {
      title: t('faces.colIndex'),
      key: 'index',
      width: 56,
      render: (_v, _f, i) => i + 1,
    },
    {
      title: t('faces.colFrameBbox'),
      key: 'bbox',
      render: (_v, f) => `${f.bbox.x}, ${f.bbox.y}, ${f.bbox.w}, ${f.bbox.h}`,
    },
    {
      title: t('faces.colDisplayBbox'),
      key: 'display_bbox',
      render: (_v, f) =>
        `${f.display_bbox.x}, ${f.display_bbox.y}, ${f.display_bbox.w}, ${f.display_bbox.h}`,
    },
    {
      title: t('faces.colConfidence'),
      key: 'confidence',
      width: 120,
      render: (_v, f) => (typeof f.confidence === 'number' ? f.confidence.toFixed(4) : '—'),
    },
  ]

  const data = state.status === 'ready' ? state.data : undefined

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      <Card
        title={t('faces.title')}
        extra={
          <Button
            icon={<ReloadOutlined />}
            onClick={handleRefresh}
            loading={state.status === 'loading'}
          >
            {t('common.refresh')}
          </Button>
        }
      >
        <Typography.Paragraph type="secondary">{t('faces.description')}</Typography.Paragraph>

        {state.status === 'loading' ? (
          <div style={{ padding: '32px 0', textAlign: 'center' }}>
            <Spin />
          </div>
        ) : state.status === 'error' ? (
          <Alert
            type="error"
            showIcon
            message={t('faces.unavailable')}
            description={state.message}
            action={
              <Button size="small" icon={<ReloadOutlined />} onClick={handleRefresh}>
                {t('common.retry')}
              </Button>
            }
          />
        ) : data ? (
          <Space direction="vertical" size={16} style={{ width: '100%' }}>
            <Descriptions column={2} size="small">
              <Descriptions.Item label={t('faces.captureTime')}>{formatTimestamp(data.timestamp_ms)}</Descriptions.Item>
              <Descriptions.Item label={t('faces.faceCount')}>{data.faces.length}</Descriptions.Item>
              <Descriptions.Item label={t('faces.frameSize')}>
                {data.frame.w}×{data.frame.h}
              </Descriptions.Item>
              <Descriptions.Item label={t('faces.previewSize')}>
                {data.preview.w}×{data.preview.h}（{data.preview.scale_mode}）
              </Descriptions.Item>
              <Descriptions.Item label={t('faces.inferMs')}>{formatNumber(data.perf.infer_ms)}</Descriptions.Item>
              <Descriptions.Item label={t('faces.dropRate')}>{formatNumber(data.perf.drop_rate, 3)}</Descriptions.Item>
              <Descriptions.Item label={t('faces.stride')}>{data.perf.stride}</Descriptions.Item>
            </Descriptions>

            {data.faces.length === 0 ? (
              <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description={t('faces.empty')} />
            ) : (
              <Table<FaceDetection>
                size="small"
                rowKey={(_f, i) => String(i)}
                columns={columns}
                dataSource={data.faces}
                pagination={false}
              />
            )}
          </Space>
        ) : null}
      </Card>
    </Space>
  )
}
