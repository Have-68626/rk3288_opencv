import { Button, Card, Descriptions, Form, Input, InputNumber, Select, Space, Spin, Tag, Typography, Alert } from 'antd'

import FlipSwitch from '../../components/FlipSwitch'
import type { ActiveModelInfo, ModelsResponse } from '../../api/types'
import { useI18n } from '../../i18n'

/**
 * 模型与阈值段（Task 2.3 起自 ServerSettingsTab 拆出）：
 * recognition / inference / dnn / model / models（模型状态）面板内容。
 *
 * <p>受控子组件只渲染 panel 内容，Form 上下文由父级 `&lt;Form&gt;` 提供；模型状态的加载/重载由父级
 * 持有并回调，避免本组件直接触碰 AppStore 与 API。
 */
export function ModelThresholdSection({
  section,
  modelsStatus,
  modelsError,
  modelsData,
  disabledModels = 0,
  reloadingId = null,
  onReloadModel,
}: {
  section: 'recognition' | 'inference' | 'dnn' | 'model' | 'models'
  modelsStatus?: 'idle' | 'loading' | 'loaded' | 'error'
  modelsError?: string
  modelsData?: ModelsResponse | null
  disabledModels?: number
  reloadingId?: string | null
  onReloadModel?: (model: ActiveModelInfo) => void
}) {
  const { t } = useI18n()
  const readPathHint = t('section.readPathHint')
  const writePathHint = t('section.writePathHint')
  const enableText = t('common.enable')
  const disableText = t('common.disable')

  if (section === 'recognition') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Typography.Text type="secondary">{t('section.paths')}</Typography.Text>
        <Form.Item label={t('section.cascade')} name={['recognition', 'cascadePath']} tooltip={readPathHint}>
          <Input placeholder="storage/models/haarcascade_frontalface_default.xml" />
        </Form.Item>
        <Form.Item label={t('section.database')} name={['recognition', 'databasePath']} tooltip={writePathHint}>
          <Input placeholder="storage/face_db" />
        </Form.Item>
        <Form.Item label={t('section.arcfaceModel')} name={['recognition', 'arcFaceModelPath']} tooltip={readPathHint}>
          <Input placeholder="storage/models/arcface.onnx" />
        </Form.Item>
        <Form.Item
          label={t('section.arcfaceInput')}
          name={['recognition', 'arcFaceInputName']}
          tooltip={t('section.arcfaceInputTooltip')}
        >
          <Input placeholder={t('section.autoEmpty')} />
        </Form.Item>
        <Form.Item
          label={t('section.arcfaceOutput')}
          name={['recognition', 'arcFaceOutputName']}
          tooltip={t('section.arcfaceOutputTooltip')}
        >
          <Input placeholder={t('section.autoEmpty')} />
        </Form.Item>

        <Typography.Text type="secondary">{t('section.thresholds')}</Typography.Text>
        <Form.Item
          label={t('section.lbphThreshold')}
          name={['recognition', 'identifyThreshold']}
          tooltip={t('section.lbphTooltip')}
        >
          <InputNumber min={1} max={64} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label={t('section.arcfaceThreshold')}
          name={['recognition', 'identifyThresholdArcFace']}
          tooltip={t('section.arcfaceTooltip')}
        >
          <InputNumber min={0} max={1} step={0.01} style={{ width: '100%' }} />
        </Form.Item>

        <Typography.Text type="secondary">{t('section.detectEnroll')}</Typography.Text>
        <Form.Item label={t('section.minFace')} name={['recognition', 'minFaceSizePx']}>
          <InputNumber min={10} max={10000} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.enrollSamples')} name={['recognition', 'enrollSamples']}>
          <InputNumber min={1} max={1000} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  if (section === 'inference') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Form.Item
          label={t('section.throttleMode')}
          name={['inference', 'throttleMode']}
          tooltip={t('section.throttleTooltip')}
        >
          <Select
            style={{ width: '100%' }}
            options={[
              { value: 'auto', label: t('section.throttleAuto') },
              { value: 'manual', label: t('section.throttleManual') },
              { value: 'off', label: t('section.throttleOff') },
            ]}
          />
        </Form.Item>
        <Form.Item label={t('section.interval')} name={['inference', 'intervalMs']}>
          <InputNumber min={80} max={500} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  if (section === 'dnn') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Typography.Text type="secondary">{t('section.modelInput')}</Typography.Text>
        <Form.Item label={t('section.enable')} name={['dnn', 'enable']} valuePropName="checked">
          <FlipSwitch checkedChildren={enableText} unCheckedChildren={disableText} />
        </Form.Item>
        <Form.Item label={t('section.modelPath')} name={['dnn', 'modelPath']} tooltip={readPathHint}>
          <Input placeholder="storage/models/opencv_face_detector_uint8.pb" />
        </Form.Item>
        <Form.Item label={t('section.configPath')} name={['dnn', 'configPath']} tooltip={readPathHint}>
          <Input placeholder="storage/models/opencv_face_detector.pbtxt" />
        </Form.Item>
        <Form.Item label={t('section.inputWidth')} name={['dnn', 'inputWidth']}>
          <InputNumber min={1} max={8192} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.inputHeight')} name={['dnn', 'inputHeight']}>
          <InputNumber min={1} max={8192} style={{ width: '100%' }} />
        </Form.Item>

        <Typography.Text type="secondary">{t('section.preprocess')}</Typography.Text>
        <Form.Item label={t('section.scale')} name={['dnn', 'scale']}>
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.meanB')} name={['dnn', 'meanB']}>
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.meanG')} name={['dnn', 'meanG']}>
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.meanR')} name={['dnn', 'meanR']}>
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.swapRB')} name={['dnn', 'swapRB']} valuePropName="checked">
          <FlipSwitch checkedChildren={t('common.yes')} unCheckedChildren={t('common.no')} />
        </Form.Item>

        <Typography.Text type="secondary">{t('section.backendThreshold')}</Typography.Text>
        <Form.Item label={t('section.confThreshold')} name={['dnn', 'confThreshold']} tooltip={t('section.confThresholdTooltip')}>
          <InputNumber min={0} max={1} step={0.01} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.backend')} name={['dnn', 'backend']} tooltip={t('section.backendTooltip')}>
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.target')} name={['dnn', 'target']} tooltip={t('section.targetTooltip')}>
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  if (section === 'model') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Form.Item
          label={t('section.faceProfile')}
          name={['model', 'faceProfileDir']}
          tooltip={readPathHint}
          extra={t('section.faceProfileExtra')}
        >
          <Input placeholder="storage/profiles/face" />
        </Form.Item>
        <Form.Item label={t('section.detectionId')} name={['model', 'detection']} tooltip={t('section.detectionTooltip')}>
          <Input placeholder="yolo_face" />
        </Form.Item>
        <Form.Item label={t('section.recognitionId')} name={['model', 'recognition']} tooltip={t('section.recognitionTooltip')}>
          <Input placeholder="arcface" />
        </Form.Item>
        <Form.Item label={t('section.genericBackend')} name={['model', 'backend']} tooltip={t('section.genericBackendTooltip')}>
          <Input placeholder="opencv_dnn" />
        </Form.Item>
        <Form.Item label={t('section.detectorBackend')} name={['model', 'detectorBackend']} tooltip={t('section.backendFallbackHint')}>
          <Input placeholder="opencv_dnn" />
        </Form.Item>
        <Form.Item label={t('section.recognitionBackend')} name={['model', 'recognitionBackend']} tooltip={t('section.backendFallbackHint')}>
          <Input placeholder="opencv_dnn" />
        </Form.Item>
        <Form.Item label={t('section.failFallback')} name={['model', 'autoFallback']} valuePropName="checked">
          <FlipSwitch checkedChildren={enableText} unCheckedChildren={disableText} />
        </Form.Item>
        <Form.Item
          label={t('section.int8')}
          name={['model', 'int8Enabled']}
          tooltip={t('section.int8Tooltip')}
        >
          <FlipSwitch checkedChildren={enableText} unCheckedChildren={disableText} />
        </Form.Item>
      </Space>
    )
  }

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      {modelsStatus === 'loading' ? (
        <Spin tip={t('section.modelsLoading')} />
      ) : modelsStatus === 'error' ? (
        <Alert type="error" showIcon message={t('section.modelsLoadFailed')} description={modelsError} />
      ) : modelsData ? (
        <>
          {/* 摘要 */}
          <Space wrap size={[4, 8]}>
            <Tag>{t('section.modelsSupported', { n: modelsData.summary.totalSupported })}</Tag>
            <Tag>{t('section.modelsConfigured', { n: modelsData.summary.totalConfigured })}</Tag>
            <Tag color="green">{t('section.modelsLoaded', { n: modelsData.summary.totalLoaded })}</Tag>
            {modelsData.summary.totalFailed > 0 && (
              <Tag color="red">{t('section.modelsFailed', { n: modelsData.summary.totalFailed })}</Tag>
            )}
            {modelsData.summary.totalMissing > 0 && (
              <Tag color="orange">{t('section.modelsMissing', { n: modelsData.summary.totalMissing })}</Tag>
            )}
            {disabledModels > 0 && (
              <Tag color="default">{t('section.modelsDisabled', { n: disabledModels })}</Tag>
            )}
          </Space>

          {/* 活跃模型 */}
          {modelsData.activeModels.map((m: ActiveModelInfo) => (
            <Card
              key={m.id}
              size="small"
              title={
                <Space>
                  <span>{m.displayName}</span>
                  <Tag
                    color={m.status === 'loaded' ? 'green' : m.status === 'failed' ? 'red' : m.status === 'disabled' ? 'default' : 'orange'}
                    style={{ marginRight: 0 }}
                  >
                    {m.status === 'loaded'
                      ? t('section.statusLoaded')
                      : m.status === 'failed'
                        ? t('section.statusFailed')
                        : m.status === 'disabled'
                          ? t('section.statusDisabled')
                          : t('section.statusMissing')}
                  </Tag>
                  {m.isInUse && <Tag color="blue">{t('section.inUse')}</Tag>}
                </Space>
              }
              extra={
                <Button
                  size="small"
                  loading={reloadingId === m.id}
                  disabled={reloadingId !== null}
                  onClick={() => onReloadModel?.(m)}
                >
                  {t('section.reload')}
                </Button>
              }
            >
              <Descriptions size="small" column={2}>
                <Descriptions.Item label={t('section.id')}>{m.id}</Descriptions.Item>
                <Descriptions.Item label={t('section.backendLabel')}>{m.backend}</Descriptions.Item>
                {m.hash && <Descriptions.Item label={t('section.hash')}>{m.hash.substring(0, 16)}...</Descriptions.Item>}
                {m.modelVersion && <Descriptions.Item label={t('section.version')}>{m.modelVersion}</Descriptions.Item>}
                <Descriptions.Item label={t('section.configuredPath')} span={2}>
                  <Typography.Text copyable style={{ fontSize: 12 }}>{m.configuredPath}</Typography.Text>
                </Descriptions.Item>
                {m.resolvedPath && (
                  <Descriptions.Item label={t('section.resolvedPath')} span={2}>
                    <Typography.Text copyable style={{ fontSize: 12 }}>{m.resolvedPath}</Typography.Text>
                  </Descriptions.Item>
                )}
                {m.lastError && (
                  <Descriptions.Item label={t('section.lastError')} span={2}>
                    <Typography.Text type="danger" style={{ fontSize: 12 }}>{m.lastError}</Typography.Text>
                  </Descriptions.Item>
                )}
              </Descriptions>
            </Card>
          ))}

          {modelsData.activeModels.length === 0 && (
            <Typography.Text type="secondary">{t('section.noActiveModels')}</Typography.Text>
          )}
        </>
      ) : null}
    </Space>
  )
}
