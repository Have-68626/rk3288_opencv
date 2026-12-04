import { Form, Input, InputNumber, Space } from 'antd'

import FlipSwitch from '../../components/FlipSwitch'

const WRITE_PATH_HINT = '相对路径不得含 `..` 段：PUT 会被 400 拒绝且整次保存都不生效；绝对路径允许。'

/**
 * 服务与网络段（Task 2.3 起自 ServerSettingsTab 拆出）：HTTP 服务与日志面板内容。
 *
 * <p>受控子组件只渲染 panel 内容，Form 上下文由父级 `&lt;Form&gt;` 提供；`section` 决定渲染哪一块，
 * 以便父级 Collapse 的 key/label 保持不变。
 */
export function ServiceNetworkSection({ section }: { section: 'http' | 'log' }) {
  if (section === 'http') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Form.Item label="启用" name={['http', 'enable']} valuePropName="checked">
          <FlipSwitch checkedChildren="启用" unCheckedChildren="禁用" />
        </Form.Item>
        <Form.Item label="端口" name={['http', 'port']}>
          <InputNumber min={1} max={65535} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Form.Item label="日志目录" name={['log', 'logDir']} tooltip={WRITE_PATH_HINT}>
        <Input placeholder="storage/win_logs" />
      </Form.Item>
      <Form.Item
        label="单文件最大字节数"
        name={['log', 'maxFileBytes']}
        tooltip="声明上界 1 GiB；生效上界 64 MiB —— 运行期按 4 份文件集（recognition.csv / recognition.jsonl / event_log.jsonl，另 1 份为历史扩展预留；旧版 UI 的 render_metrics.jsonl 已随该目标下线）合计 512 MiB 的总预算只钳不拒地下调（单份均分额 128 MiB，本键取其一半）。填更大的值不会报错，只会被下调并告警（configStatus 转 degraded）；后端返回的是钳后生效值。"
      >
        <InputNumber min={1024} max={1024 * 1024 * 1024} style={{ width: '100%' }} />
      </Form.Item>
      <Form.Item
        label="滚动文件数"
        name={['log', 'maxRollFiles']}
        tooltip="声明上界 1000；生效上界由运行期按同一总预算下调 = 单份均分额（128 MiB）÷ 钳后的「单文件最大字节数」− 1（默认 10 MiB 时为 11）。填大于生效上界的值不会报错，只会被下调并告警（configStatus 转 degraded）；后端返回的是钳后生效值。"
      >
        <InputNumber min={1} max={1000} style={{ width: '100%' }} />
      </Form.Item>
    </Space>
  )
}
