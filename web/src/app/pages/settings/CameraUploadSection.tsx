import { Form, Input, InputNumber, Select, Space, Typography } from 'antd'

import FlipSwitch from '../../components/FlipSwitch'
import { useI18n } from '../../i18n'

/**
 * 相机与显示段（Task 2.3 起自 ServerSettingsTab 拆出）：camera / display / ui / acceleration 面板内容。
 *
 * <p>受控子组件只渲染 panel 内容，Form 上下文由父级 `&lt;Form&gt;` 提供。
 */
export function CameraUploadSection({
  section,
}: {
  section: 'camera' | 'display' | 'ui' | 'acceleration'
}) {
  const { t } = useI18n()
  const enableText = t('common.enable')
  const disableText = t('common.disable')

  if (section === 'camera') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Typography.Text type="secondary">{t('section.source')}</Typography.Text>
        <Form.Item
          label={t('section.sourceType')}
          name={['source', 'type']}
          tooltip={t('section.sourceTypeTooltip')}
        >
          <Select
            options={[
              { value: 'camera', label: t('section.sourceCamera') },
              { value: 'video', label: t('section.sourceVideo') },
              { value: 'images', label: t('section.sourceImages') },
              { value: 'rtsp', label: t('section.sourceRtsp') },
            ]}
          />
        </Form.Item>
        <Form.Item
          label={t('section.sourceUri')}
          name={['source', 'uri']}
          tooltip={t('section.sourceUriTooltip')}
        >
          <Input placeholder={t('section.sourceUriPlaceholder')} />
        </Form.Item>
        <Form.Item label={t('section.loop')} name={['source', 'loop']} valuePropName="checked">
          <FlipSwitch checkedChildren={t('common.loop')} unCheckedChildren={t('common.once')} />
        </Form.Item>
        <Form.Item
          label={t('section.readTimeout')}
          name={['source', 'readTimeoutMs']}
          tooltip={t('section.readTimeoutTooltip')}
        >
          <InputNumber min={100} max={60000} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label={t('section.reconnect')}
          name={['source', 'reconnectMs']}
          tooltip={t('section.reconnectTooltip')}
        >
          <InputNumber min={50} max={60000} style={{ width: '100%' }} />
        </Form.Item>

        <Typography.Text type="secondary">{t('section.physicalCamera')}</Typography.Text>
        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
          {t('section.physicalCameraHint')}
        </Typography.Text>
        <Form.Item
          label={t('section.preferredDevice')}
          name={['camera', 'preferredDeviceId']}
          tooltip={t('section.preferredDeviceTooltip')}
        >
          <Input placeholder={t('section.preferredDevicePlaceholder')} />
        </Form.Item>
        <Form.Item label={t('section.width')} name={['camera', 'width']}>
          <InputNumber min={1} max={8192} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.height')} name={['camera', 'height']}>
          <InputNumber min={1} max={8192} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.fps')} name={['camera', 'fps']}>
          <InputNumber min={1} max={240} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  if (section === 'ui') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Form.Item label={t('section.windowWidth')} name={['ui', 'windowWidth']}>
          <InputNumber min={320} max={7680} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.windowHeight')} name={['ui', 'windowHeight']}>
          <InputNumber min={240} max={4320} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label={t('section.previewScale')}
          name={['ui', 'previewScaleMode']}
          tooltip={t('section.previewScaleTooltip')}
        >
          <InputNumber min={0} max={1} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  if (section === 'display') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Typography.Text type="secondary">{t('section.displaySection')}</Typography.Text>
        <Form.Item label={t('section.outputIndex')} name={['display', 'outputIndex']}>
          <InputNumber min={0} max={32} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.width')} name={['display', 'width']}>
          <InputNumber min={0} max={7680} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.height')} name={['display', 'height']}>
          <InputNumber min={0} max={4320} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.refreshNum')} name={['display', 'refreshNumerator']}>
          <InputNumber min={0} max={1000000} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.refreshDen')} name={['display', 'refreshDenominator']}>
          <InputNumber min={1} max={1000000} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.vsync')} name={['display', 'vsync']} valuePropName="checked">
          <FlipSwitch checkedChildren={enableText} unCheckedChildren={disableText} />
        </Form.Item>
        <Form.Item label={t('section.swapchain')} name={['display', 'swapchainBuffers']}>
          <InputNumber min={1} max={8} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.fullscreen')} name={['display', 'fullscreen']} valuePropName="checked">
          <FlipSwitch checkedChildren={t('common.yes')} unCheckedChildren={t('common.no')} />
        </Form.Item>
        <Form.Item label={t('section.allowModeSwitch')} name={['display', 'allowSystemModeSwitch']} valuePropName="checked">
          <FlipSwitch checkedChildren={t('common.allow')} unCheckedChildren={t('common.forbid')} />
        </Form.Item>

        <Typography.Text type="secondary">{t('section.colors')}</Typography.Text>
        <Form.Item label={t('section.srgb')} name={['display', 'enableSRGB']} valuePropName="checked">
          <FlipSwitch checkedChildren={enableText} unCheckedChildren={disableText} />
        </Form.Item>
        <Form.Item label={t('section.gamma')} name={['display', 'gamma']}>
          <InputNumber min={0.1} max={10} step={0.1} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.colorTemp')} name={['display', 'colorTempK']}>
          <InputNumber min={1000} max={20000} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.aaSamples')} name={['display', 'aaSamples']}>
          <InputNumber min={1} max={16} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label={t('section.aniso')} name={['display', 'anisoLevel']}>
          <InputNumber min={1} max={16} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Form.Item label={t('section.opencl')} name={['acceleration', 'enableOpenCL']} valuePropName="checked">
        <FlipSwitch checkedChildren={enableText} unCheckedChildren={disableText} />
      </Form.Item>
      <Form.Item
        label={t('section.libyuv')}
        name={['acceleration', 'enableLibyuv']}
        extra={t('section.libyuvExtra')}
        tooltip={t('section.libyuvTooltip')}
      >
        {/* 禁用编辑：保留控件的只读展示（旧配置里的 true/false 仍可见），避免用户误以为拨动即可启用运行时 libyuv。 */}
        <FlipSwitch disabled checkedChildren={enableText} unCheckedChildren={disableText} />
      </Form.Item>
      <Form.Item label={t('section.mpp')} name={['acceleration', 'enableMpp']} valuePropName="checked">
        <FlipSwitch checkedChildren={enableText} unCheckedChildren={disableText} />
      </Form.Item>
      <Form.Item label={t('section.qualcomm')} name={['acceleration', 'enableQualcomm']} valuePropName="checked">
        <FlipSwitch checkedChildren={enableText} unCheckedChildren={disableText} />
      </Form.Item>
    </Space>
  )
}
