import { DeleteOutlined, ReloadOutlined, SafetyCertificateOutlined, UserAddOutlined } from '@ant-design/icons'
import {
  Alert,
  Button,
  Card,
  Divider,
  Empty,
  Form,
  Input,
  Popconfirm,
  Select,
  Space,
  Spin,
  Tooltip,
  Typography,
  message,
} from 'antd'
import { useEffect, useMemo, useRef, useState } from 'react'

import type { CameraDeviceInfo } from '../api/cameras'
import { getCameras } from '../api/cameras'
import type { ServerSettingsDoc } from '../api/types'
import { clearDb, enroll, openPrivacySettings, setFlip } from '../api/actions'
import { getErrorMessage } from '../api/error'
import { fetchMjpegStream } from '../api/mjpeg'
import { getApiToken } from '../state/prefs'
import { useAppStore } from '../state/AppStore'
import { useI18n } from '../i18n'
import FlipSwitch from '../components/FlipSwitch'

type LoadState =
  | { status: 'idle' }
  | { status: 'loading' }
  | { status: 'ready'; devices: CameraDeviceInfo[] }
  | { status: 'error'; message: string }

export function PreviewPage() {
  const { prefs, serverSettings, updateServerSettings } = useAppStore()
  const { t } = useI18n()
  const [cams, setCams] = useState<LoadState>({ status: 'idle' })
  const [camRetry, setCamRetry] = useState(0)
  const [previewKey, setPreviewKey] = useState(0)
  const [imgError, setImgError] = useState(false)
  // 流式渲染状态：idle=未启动（无 token 的原生 <img src> 路径）/ connecting=首帧前 / live=已出帧
  const [streamStatus, setStreamStatus] = useState<'idle' | 'connecting' | 'live'>('idle')
  const imgRef = useRef<HTMLImageElement>(null)
  // 当前 MJPEG 流的 AbortController：供 <img> 解码失败（onError）回调触达 effect 内的
  // 控制器并 abort 运行中的 fetch 流（P8-1 点2）；effect 每次启动/清理时同步此引用。
  const streamAbortRef = useRef<AbortController | null>(null)

  const apiBase = import.meta.env.VITE_API_BASE || ''
  const streamUrl = `${apiBase}/api/v1/preview.mjpeg`
  // token 提升为组件级常量：既是 hasToken 判据，也是 MJPEG effect 的依赖（P8-1 点4）。
  // token 中途变更（无导航）时 effect 依依赖重启流，避免旧凭据继续空转/失效流不重启。
  const token = getApiToken().trim()
  // token 非空才走 fetch 流式渲染；空 token 保留原生 <img src>（兼容无鉴权部署）
  const hasToken = token.length > 0

  const [flipX, setFlipX] = useState(false)
  const [flipY, setFlipY] = useState(false)
  const [isFlippingX, setIsFlippingX] = useState(false)
  const [isFlippingY, setIsFlippingY] = useState(false)
  const [personId, setPersonId] = useState('')
  const [isEnrolling, setIsEnrolling] = useState(false)
  const [isClearing, setIsClearing] = useState(false)
  const [isOpeningPrivacy, setIsOpeningPrivacy] = useState(false)

  const currentDeviceId = serverSettings.data?.camera?.preferredDeviceId ?? ''
  const currentW = serverSettings.data?.camera?.width ?? 640
  const currentH = serverSettings.data?.camera?.height ?? 480
  const currentFps = serverSettings.data?.camera?.fps ?? 30
  // M4-1b：通用帧源。非 camera 源时物理设备/分辨率控件禁用（后端启动时已跳过设备枚举）。
  const sourceType = serverSettings.data?.source?.type ?? 'camera'
  const physicalCamera = sourceType === 'camera'

  useEffect(() => {
    let alive = true
    setCams({ status: 'loading' })
    getCameras(prefs)
      .then((env) => {
        if (!alive) return
        if (!env.ok) {
          setCams({ status: 'error', message: env.error.message })
          return
        }
        setCams({ status: 'ready', devices: env.data.devices })
      })
      .catch((e: unknown) => {
        if (!alive) return
        setCams({ status: 'error', message: getErrorMessage(e) || t('preview.cameraLoadFail') })
      })
    return () => {
      alive = false
    }
  }, [prefs, camRetry, t])

  // 组件卸载时取消 MJPEG 流请求
  useEffect(() => {
    return () => {
      const img = document.querySelector('img[src*="preview.mjpeg"]');
      if (img) {
        (img as HTMLImageElement).src = '';
      }
    };
  }, [])

  // 有 token：改用 fetch + ReadableStream 按边界切帧，Blob URL 赋给 <img>。
  // 为什么不用 <img src> 直连：img 无法携带 Authorization 头，启用鉴权后必黑屏。
  // 无 token：直接 return，不发起任何请求，保留原生 <img src> 路径。
  // 错误/断流统一映射为 imgError（复用现有 Empty+重试，previewKey 刷新即重连）。
  useEffect(() => {
    if (!token) return
    // 重连（previewKey 刷新）时把流状态重置为 connecting，避免上一轮的 live 残留：
    // 否则重连期不显示 spinner、img src=undefined 闪裂图。
    setStreamStatus('connecting')
    const controller = new AbortController()
    streamAbortRef.current = controller
    let aborted = false
    let started = false
    let objectUrl: string | null = null

    void fetchMjpegStream({
      url: streamUrl,
      token,
      signal: controller.signal,
      onFrame: (jpegBytes) => {
        if (aborted || !imgRef.current) return
        // Blob 需要 ArrayBuffer 后备视图：把流切分出的 view 复制为独立快照再入 Blob
        const next = URL.createObjectURL(new Blob([new Uint8Array(jpegBytes)], { type: 'image/jpeg' }))
        imgRef.current.src = next
        // 上一帧 URL 及时回收，避免 blob: 泄漏
        if (objectUrl) URL.revokeObjectURL(objectUrl)
        objectUrl = next
        if (!started) {
          started = true
          setStreamStatus('live')
        }
      },
      onError: (err) => {
        if (aborted) return
        if ((err as Error)?.name === 'AbortError') return
        controller.abort() // 停止当前流，避免空转
        // 断流/错误路径同步回收当前 blob URL，避免 blob: 对象滞留
        if (objectUrl) {
          URL.revokeObjectURL(objectUrl)
          objectUrl = null
        }
        setImgError(true) // 复用现有错误+重试 UI（previewKey 刷新即重连）
      },
    })

    return () => {
      aborted = true
      streamAbortRef.current = null
      controller.abort()
      if (objectUrl) {
        URL.revokeObjectURL(objectUrl)
        objectUrl = null
      }
    }
  }, [previewKey, streamUrl, token])

  const deviceOptions = useMemo(() => {
    if (cams.status !== 'ready') return []
    return cams.devices.map((d) => ({
      value: d.deviceId,
      label: d.name || d.deviceId || `device-${d.index}`,
    }))
  }, [cams])

  const selectedDevice = useMemo(() => {
    if (cams.status !== 'ready') return undefined
    return cams.devices.find((d) => d.deviceId === currentDeviceId) ?? cams.devices[0]
  }, [cams, currentDeviceId])

  const formatOptions = useMemo(() => {
    const dev = selectedDevice
    if (!dev) return []
    return dev.formats.map((f) => ({
      value: `${f.w}x${f.h}@${f.fps}`,
      label: `${f.w}×${f.h} @ ${f.fps}fps`,
    }))
  }, [selectedDevice])

  const currentFormatKey = `${currentW}x${currentH}@${currentFps}`

  const handleEnroll = async () => {
    if (!personId.trim() || isEnrolling) return
    try {
      setIsEnrolling(true)
      await enroll(prefs, { personId })
      message.success(t('preview.enrollSent'))
      setPersonId('')
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || t('preview.enrollFail'))
    } finally {
      setIsEnrolling(false)
    }
  }

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      <Card
        title={t('preview.title')}
        extra={
          <Button
            icon={<ReloadOutlined />}
            onClick={() => {
              setImgError(false)
              setPreviewKey((v) => v + 1)
            }}
          >
            {t('preview.refresh')}
          </Button>
        }
      >
        <div
          style={{
            maxWidth: 1100,
            minHeight: 240,
            display: 'flex',
            flexDirection: 'column',
            justifyContent: 'center',
            alignItems: 'center',
            borderRadius: 8,
            border: '1px solid #f0f0f0',
            background: '#fafafa',
            overflow: 'hidden',
          }}
        >
          {imgError ? (
            <Empty
              image={Empty.PRESENTED_IMAGE_SIMPLE}
              description={
                <Typography.Text type="secondary">
                  {t('preview.streamError')}
                </Typography.Text>
              }
              style={{ margin: '40px 0' }}
            >
              <Button
                type="primary"
                onClick={() => {
                  setImgError(false)
                  setPreviewKey((v) => v + 1)
                }}
              >
                {t('common.retry')}
              </Button>
            </Empty>
          ) : (
            <div style={{ position: 'relative', width: '100%' }}>
              <img
                key={previewKey}
                ref={imgRef}
                src={hasToken ? undefined : streamUrl}
                style={{
                  width: '100%',
                  display: 'block',
                  visibility: hasToken && streamStatus !== 'live' ? 'hidden' : 'visible',
                }}
                alt={t('preview.cameraAlt')}
                // 两种路径的 JPEG 解码失败都映射到 imgError，复用 Empty+重试（token 分支不再静默）。
                // P8-1 点2：解码失败须 abort 运行中的 fetch 流 —— 否则连接残留到用户点重试、坏帧永久黑屏。
                // P8-1 点3：同时把 streamStatus 重置为非 live（'idle'）—— 否则 onError 后残留 'live'，
                //   重试首帧到达前不显示 spinner 而闪裂图。streamAbortRef 使 img 回调能触达 effect 内控制器。
                //   组件级（node 环境）不可测，abort 契约由 mjpeg.test.ts“中途 abort 不再投递/不重复上报”钉住。
                onError={() => {
                  if (hasToken && streamAbortRef.current) {
                    streamAbortRef.current.abort()
                    streamAbortRef.current = null
                  }
                  setStreamStatus('idle')
                  setImgError(true)
                }}
              />
              {hasToken && streamStatus !== 'live' ? (
                <div
                  style={{
                    position: 'absolute',
                    inset: 0,
                    display: 'flex',
                    alignItems: 'center',
                    justifyContent: 'center',
                  }}
                >
                  <Typography.Text type="secondary">
                    <Spin size="small" /> {t('preview.connecting')}
                  </Typography.Text>
                </div>
              ) : null}
            </div>
          )}
        </div>
        <Typography.Paragraph type="secondary" style={{ marginBottom: 0, marginTop: 8 }}>
          {t('preview.hint')}
        </Typography.Paragraph>
      </Card>

      <Card title={t('preview.cameraActions')}>
        {!physicalCamera ? (
          <Alert
            type="info"
            showIcon
            style={{ marginBottom: 12 }}
            message={t('preview.nonCameraSource', { type: sourceType })}
            description={t('preview.nonCameraHint')}
          />
        ) : null}
        {cams.status === 'error' ? (
          <Alert
            type="error"
            showIcon
            message={t('preview.cameraListUnavailable')}
            description={cams.message}
            action={
              <Button size="small" icon={<ReloadOutlined />} onClick={() => setCamRetry((v) => v + 1)}>
                {t('common.retry')}
              </Button>
            }
          />
        ) : null}

        <Form layout="vertical">
          <Form.Item
            htmlFor="preview-device-select"
            label={
              <Space>
                <span>{t('preview.device')}</span>
                <Tooltip title={t('preview.rescan')}>
                  <span
                    style={{ display: 'inline-block' }}
                    tabIndex={cams.status === 'loading' ? 0 : undefined}
                    role={cams.status === 'loading' ? 'button' : undefined}
                    aria-disabled={cams.status === 'loading' ? true : undefined}
                    aria-label={cams.status === 'loading' ? t('preview.rescanning') : undefined}
                  >
                    <Button
                      type="text"
                      size="small"
                      icon={<ReloadOutlined />}
                      aria-label={t('preview.rescanAria')}
                      onClick={(e) => {
                        e.stopPropagation();
                        setCamRetry((v) => v + 1);
                      }}
                      loading={cams.status === 'loading'}
                      style={cams.status === 'loading' ? { pointerEvents: 'none' } : undefined}
                    />
                  </span>
                </Tooltip>
                {cams.status === 'ready' && cams.devices.length === 0 ? (
                  <Tooltip title={t('preview.noDevicesHint')}>
                    <Typography.Text type="secondary" style={{ cursor: 'help' }}>
                      {t('preview.help')}
                    </Typography.Text>
                  </Tooltip>
                ) : null}
              </Space>
            }
          >
            <Select
              id="preview-device-select"
              loading={cams.status === 'loading'}
              placeholder={cams.status === 'loading' ? t('preview.loadingCameras') : t('preview.selectCamera')}
              notFoundContent={
                cams.status === 'loading'
                  ? t('preview.loading')
                  : t('preview.noCameras')
              }
              options={deviceOptions}
              value={selectedDevice?.deviceId}
              onChange={async (deviceId) => {
                const hide = message.loading(t('preview.switchingCamera'), 0)
                try {
                  await updateServerSettings({ camera: { preferredDeviceId: deviceId } } as Partial<ServerSettingsDoc>)
                  message.success(t('preview.switchOk'))
                } catch (e: unknown) {
                  message.error(getErrorMessage(e) || t('preview.switchFail'))
                } finally {
                  hide()
                }
              }}
              disabled={!physicalCamera || cams.status !== 'ready' || serverSettings.status === 'loading'}
            />
          </Form.Item>

          <Form.Item label={t('preview.resolution')} htmlFor="preview-format-select">
            <Select
              id="preview-format-select"
              placeholder={t('preview.selectCameraFirst')}
              notFoundContent={t('preview.noFormats')}
              options={formatOptions}
              value={currentFormatKey}
              onChange={async (k) => {
                const m = /^(\d+)x(\d+)@(\d+)$/.exec(k)
                if (!m) return
                const hide = message.loading(t('preview.changingResolution'), 0)
                try {
                  await updateServerSettings({
                    camera: {
                      width: Number(m[1]),
                      height: Number(m[2]),
                      fps: Number(m[3]),
                    },
                  } as Partial<ServerSettingsDoc>)
                  message.success(t('preview.resolutionOk'))
                } catch (e: unknown) {
                  message.error(getErrorMessage(e) || t('preview.resolutionFail'))
                } finally {
                  hide()
                }
              }}
              disabled={!physicalCamera || !selectedDevice || serverSettings.status === 'loading'}
            />
          </Form.Item>

          <Divider style={{ margin: '12px 0' }} />

          <Space wrap>
            <FlipSwitch
              label={t('preview.flipX')}
              checked={flipX}
              disabled={isFlippingY}
              loading={isFlippingX}
              onChange={async (v) => {
                const original = flipX
                setFlipX(v)
                setIsFlippingX(true)
                try {
                  await setFlip(prefs, { flipX: v, flipY })
                  message.success(t(v ? 'preview.flipOn' : 'preview.flipOff', { axis: 'X' }))
                } catch (e: unknown) {
                  setFlipX(original)
                  message.error(getErrorMessage(e) || t('preview.flipFail', { axis: 'X' }))
                } finally {
                  setIsFlippingX(false)
                }
              }}
            />
            <FlipSwitch
              label={t('preview.flipY')}
              checked={flipY}
              disabled={isFlippingX}
              loading={isFlippingY}
              onChange={async (v) => {
                const original = flipY
                setFlipY(v)
                setIsFlippingY(true)
                try {
                  await setFlip(prefs, { flipX, flipY: v })
                  message.success(t(v ? 'preview.flipOn' : 'preview.flipOff', { axis: 'Y' }))
                } catch (e: unknown) {
                  setFlipY(original)
                  message.error(getErrorMessage(e) || t('preview.flipFail', { axis: 'Y' }))
                } finally {
                  setIsFlippingY(false)
                }
              }}
            />
          </Space>

          <Divider style={{ margin: '12px 0' }} />

          <Form.Item
            rules={[{ required: true }]}
            label={t('preview.enrollLabel')}
            htmlFor="preview-person-id"
            extra={t('preview.enrollExtra')}
          >
            <Input
              id="preview-person-id"
              value={personId}
              maxLength={32}
              showCount
              allowClear
              onChange={(e) => setPersonId(e.target.value)}
              onPressEnter={handleEnroll}
              placeholder={t('preview.enrollPlaceholder')}
            />
          </Form.Item>

          <Space wrap>
            <Tooltip title={!personId.trim() ? t('preview.enrollRequired') : ''}>
              <span style={{ display: 'inline-block' }} tabIndex={!personId.trim() ? 0 : undefined} role={!personId.trim() ? 'button' : undefined} aria-disabled={!personId.trim() ? true : undefined} aria-label={t('preview.enroll')}>
                <Button
                  type="primary"
                  icon={<UserAddOutlined />}
                  onClick={handleEnroll}
                  disabled={!personId.trim()}
                  loading={isEnrolling}
                  style={{ pointerEvents: !personId.trim() ? 'none' : undefined }}
                >
                  {t('preview.enroll')}
                </Button>
              </span>
            </Tooltip>
            <Popconfirm
              title={t('preview.clearTitle')}
              description={t('preview.clearDesc')}
              onConfirm={async () => {
                try {
                  setIsClearing(true)
                  await clearDb(prefs)
                  message.success(t('preview.clearSent'))
                } catch (e: unknown) {
                  message.error(getErrorMessage(e) || t('preview.clearFail'))
                } finally {
                  setIsClearing(false)
                }
              }}
              okText={t('preview.clearOk')}
              cancelText={t('common.cancel')}
              okButtonProps={{ danger: true, loading: isClearing }}
            >
              <Button danger icon={<DeleteOutlined />} loading={isClearing}>
                {t('preview.clear')}
              </Button>
            </Popconfirm>
            <Button
              icon={<SafetyCertificateOutlined />}
              onClick={async () => {
                try {
                  setIsOpeningPrivacy(true)
                  await openPrivacySettings(prefs)
                  message.success(t('preview.privacySent'))
                } catch (e: unknown) {
                  message.error(getErrorMessage(e) || t('preview.privacyFail'))
                } finally {
                  setIsOpeningPrivacy(false)
                }
              }}
              loading={isOpeningPrivacy}
            >
              {t('preview.privacy')}
            </Button>
          </Space>
        </Form>

        {serverSettings.status === 'error' ? (
          <Alert
            style={{ marginTop: 12 }}
            type="error"
            showIcon
            message={t('preview.settingsError')}
            description={serverSettings.error.message}
          />
        ) : null}
      </Card>
    </Space>
  )
}
