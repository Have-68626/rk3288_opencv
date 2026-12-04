import { Button, Card, Descriptions, Form, Input, InputNumber, Select, Space, Spin, Tag, Typography, Alert } from 'antd'

import FlipSwitch from '../../components/FlipSwitch'
import type { ActiveModelInfo, ModelsResponse } from '../../api/types'

const READ_PATH_HINT = '读型路径：保存时不校验；含 `..` 段的相对路径只在后端启动期告警。'
const WRITE_PATH_HINT = '相对路径不得含 `..` 段：PUT 会被 400 拒绝且整次保存都不生效；绝对路径允许。'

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
  if (section === 'recognition') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Typography.Text type="secondary">路径</Typography.Text>
        <Form.Item label="级联分类器路径" name={['recognition', 'cascadePath']} tooltip={READ_PATH_HINT}>
          <Input placeholder="storage/models/haarcascade_frontalface_default.xml" />
        </Form.Item>
        <Form.Item label="人脸库路径" name={['recognition', 'databasePath']} tooltip={WRITE_PATH_HINT}>
          <Input placeholder="storage/face_db" />
        </Form.Item>
        <Form.Item label="ArcFace 模型路径" name={['recognition', 'arcFaceModelPath']} tooltip={READ_PATH_HINT}>
          <Input placeholder="storage/models/arcface.onnx" />
        </Form.Item>
        <Form.Item
          label="ArcFace 输入节点名"
          name={['recognition', 'arcFaceInputName']}
          tooltip="留空 = 由 OpenCV 自动取首个输入节点。图节点名与真实 ONNX 图不符会导致推理期取不到 blob。"
        >
          <Input placeholder="（留空 = 自动）" />
        </Form.Item>
        <Form.Item
          label="ArcFace 输出节点名"
          name={['recognition', 'arcFaceOutputName']}
          tooltip="留空 = 由 OpenCV 自动取首个输出节点。"
        >
          <Input placeholder="（留空 = 自动）" />
        </Form.Item>

        <Typography.Text type="secondary">阈值</Typography.Text>
        <Form.Item
          label="LBPH 识别阈值（卡方距离）"
          name={['recognition', 'identifyThreshold']}
          tooltip="LBPH 专用：卡方距离，判定为「距离 ≤ 该值」。物理值域 [1, 64]（64 是卡方距离上界）；取值 > 64 时判定恒真、阈值形同虚设。"
        >
          <InputNumber min={1} max={64} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label="ArcFace 识别阈值（余弦相似度）"
          name={['recognition', 'identifyThresholdArcFace']}
          tooltip="ArcFace 专用：余弦相似度，判定为「相似度 ≥ 该值」。值域 [0, 1]，与上面 LBPH 阈值的量纲不同，切勿互相照搬。"
        >
          <InputNumber min={0} max={1} step={0.01} style={{ width: '100%' }} />
        </Form.Item>

        <Typography.Text type="secondary">检测与注册</Typography.Text>
        <Form.Item label="最小人脸像素" name={['recognition', 'minFaceSizePx']}>
          <InputNumber min={10} max={10000} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="注册采样张数" name={['recognition', 'enrollSamples']}>
          <InputNumber min={1} max={1000} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  if (section === 'inference') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Form.Item
          label="节流模式"
          name={['inference', 'throttleMode']}
          tooltip="后端只认 auto / manual / off（大小写不敏感）；其它取值会被静默规范化为 auto。"
        >
          <Select
            style={{ width: '100%' }}
            options={[
              { value: 'auto', label: 'auto（自动）' },
              { value: 'manual', label: 'manual（手动指定间隔）' },
              { value: 'off', label: 'off（不节流）' },
            ]}
          />
        </Form.Item>
        <Form.Item label="间隔（ms）" name={['inference', 'intervalMs']}>
          <InputNumber min={80} max={500} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  if (section === 'dnn') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Typography.Text type="secondary">模型与输入</Typography.Text>
        <Form.Item label="启用" name={['dnn', 'enable']} valuePropName="checked">
          <FlipSwitch checkedChildren="启用" unCheckedChildren="禁用" />
        </Form.Item>
        <Form.Item label="模型路径" name={['dnn', 'modelPath']} tooltip={READ_PATH_HINT}>
          <Input placeholder="storage/models/opencv_face_detector_uint8.pb" />
        </Form.Item>
        <Form.Item label="模型配置路径" name={['dnn', 'configPath']} tooltip={READ_PATH_HINT}>
          <Input placeholder="storage/models/opencv_face_detector.pbtxt" />
        </Form.Item>
        <Form.Item label="输入宽度" name={['dnn', 'inputWidth']}>
          <InputNumber min={1} max={8192} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="输入高度" name={['dnn', 'inputHeight']}>
          <InputNumber min={1} max={8192} style={{ width: '100%' }} />
        </Form.Item>

        <Typography.Text type="secondary">预处理</Typography.Text>
        <Form.Item label="缩放系数（scale）" name={['dnn', 'scale']}>
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="均值 B" name={['dnn', 'meanB']}>
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="均值 G" name={['dnn', 'meanG']}>
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="均值 R" name={['dnn', 'meanR']}>
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="交换 R/B 通道" name={['dnn', 'swapRB']} valuePropName="checked">
          <FlipSwitch checkedChildren="是" unCheckedChildren="否" />
        </Form.Item>

        <Typography.Text type="secondary">后端与阈值</Typography.Text>
        <Form.Item label="置信度阈值" name={['dnn', 'confThreshold']} tooltip="值域 [0, 1]。">
          <InputNumber min={0} max={1} step={0.01} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="Backend" name={['dnn', 'backend']} tooltip="OpenCV dnn 的后端枚举值（0 = 默认）。">
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="Target" name={['dnn', 'target']} tooltip="OpenCV dnn 的目标设备枚举值（0 = 默认）。">
          <InputNumber style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  if (section === 'model') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Form.Item
          label="人脸 Profile 目录"
          name={['model', 'faceProfileDir']}
          tooltip={READ_PATH_HINT}
          extra="填写含 manifest.json 的目录后按清单装配检测与识别，精度和模板空间由清单决定；留空沿用旧模型配置。"
        >
          <Input placeholder="storage/profiles/face" />
        </Form.Item>
        <Form.Item label="检测模型 ID" name={['model', 'detection']} tooltip="模型 ID 字符串（如 yolo_face）。本 UI 与 schema 都不校验取值是否被后端支持，写错只会在运行期暴露。">
          <Input placeholder="yolo_face" />
        </Form.Item>
        <Form.Item label="识别模型 ID" name={['model', 'recognition']} tooltip="模型 ID 字符串（如 arcface）。本 UI 与 schema 都不校验取值是否被后端支持。">
          <Input placeholder="arcface" />
        </Form.Item>
        <Form.Item label="通用后端" name={['model', 'backend']} tooltip="后端名由后端规范化（如 opencv_dnn / ncnn）。">
          <Input placeholder="opencv_dnn" />
        </Form.Item>
        <Form.Item label="检测后端" name={['model', 'detectorBackend']} tooltip="留空时由后端回落到「通用后端」。">
          <Input placeholder="opencv_dnn" />
        </Form.Item>
        <Form.Item label="识别后端" name={['model', 'recognitionBackend']} tooltip="留空时由后端回落到「通用后端」。">
          <Input placeholder="opencv_dnn" />
        </Form.Item>
        <Form.Item label="失败自动回落" name={['model', 'autoFallback']} valuePropName="checked">
          <FlipSwitch checkedChildren="启用" unCheckedChildren="禁用" />
        </Form.Item>
        <Form.Item
          label="旧入口请求 INT8 模型"
          name={['model', 'int8Enabled']}
          tooltip="仅作用于旧模型入口：置 true 仍走 OpenCV FP32，并在模型状态显示已禁用的 int8_recognition。使用 Profile 时，FP32/INT8 由 manifest.json 决定，此开关不改变清单精度。"
        >
          <FlipSwitch checkedChildren="启用" unCheckedChildren="禁用" />
        </Form.Item>
      </Space>
    )
  }

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      {modelsStatus === 'loading' ? (
        <Spin tip="正在获取模型状态..." />
      ) : modelsStatus === 'error' ? (
        <Alert type="error" showIcon message="获取失败" description={modelsError} />
      ) : modelsData ? (
        <>
          {/* 摘要 */}
          <Space wrap size={[4, 8]}>
            <Tag>支持 {modelsData.summary.totalSupported}</Tag>
            <Tag>已配置 {modelsData.summary.totalConfigured}</Tag>
            <Tag color="green">已加载 {modelsData.summary.totalLoaded}</Tag>
            {modelsData.summary.totalFailed > 0 && (
              <Tag color="red">失败 {modelsData.summary.totalFailed}</Tag>
            )}
            {modelsData.summary.totalMissing > 0 && (
              <Tag color="orange">缺失 {modelsData.summary.totalMissing}</Tag>
            )}
            {disabledModels > 0 && (
              <Tag color="default">已禁用 {disabledModels}</Tag>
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
                    {m.status === 'loaded' ? '已加载' : m.status === 'failed' ? '失败' : m.status === 'disabled' ? '已禁用' : '缺失'}
                  </Tag>
                  {m.isInUse && <Tag color="blue">使用中</Tag>}
                </Space>
              }
              extra={
                <Button
                  size="small"
                  loading={reloadingId === m.id}
                  disabled={reloadingId !== null}
                  onClick={() => onReloadModel?.(m)}
                >
                  重载
                </Button>
              }
            >
              <Descriptions size="small" column={2}>
                <Descriptions.Item label="ID">{m.id}</Descriptions.Item>
                <Descriptions.Item label="后端">{m.backend}</Descriptions.Item>
                {m.hash && <Descriptions.Item label="Hash">{m.hash.substring(0, 16)}...</Descriptions.Item>}
                {m.modelVersion && <Descriptions.Item label="版本">{m.modelVersion}</Descriptions.Item>}
                <Descriptions.Item label="配置路径" span={2}>
                  <Typography.Text copyable style={{ fontSize: 12 }}>{m.configuredPath}</Typography.Text>
                </Descriptions.Item>
                {m.resolvedPath && (
                  <Descriptions.Item label="实际路径" span={2}>
                    <Typography.Text copyable style={{ fontSize: 12 }}>{m.resolvedPath}</Typography.Text>
                  </Descriptions.Item>
                )}
                {m.lastError && (
                  <Descriptions.Item label="错误信息" span={2}>
                    <Typography.Text type="danger" style={{ fontSize: 12 }}>{m.lastError}</Typography.Text>
                  </Descriptions.Item>
                )}
              </Descriptions>
            </Card>
          ))}

          {modelsData.activeModels.length === 0 && (
            <Typography.Text type="secondary">暂无活跃模型（管线未启动或无配置）</Typography.Text>
          )}
        </>
      ) : null}
    </Space>
  )
}
