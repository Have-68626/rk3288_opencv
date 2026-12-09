import { Form, Input, InputNumber, Select, Space, Typography } from 'antd'

import FlipSwitch from '../../components/FlipSwitch'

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
  if (section === 'camera') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Typography.Text type="secondary">帧源（Source）</Typography.Text>
        <Form.Item
          label="帧源类型"
          name={['source', 'type']}
          tooltip="camera = 物理摄像头；video / images = 本地视频文件或图片序列；rtsp = 网络流。保存后需重启服务生效。"
        >
          <Select
            options={[
              { value: 'camera', label: '物理摄像头（camera）' },
              { value: 'video', label: '视频文件（video）' },
              { value: 'images', label: '图片序列（images）' },
              { value: 'rtsp', label: 'RTSP / HTTP 流（rtsp）' },
            ]}
          />
        </Form.Item>
        <Form.Item
          label="源地址（uri）"
          name={['source', 'uri']}
          tooltip="video/images 填本地路径；rtsp 填 rtsp://、rtsps://、http:// 或 https:// 地址。相机模式可留空。"
        >
          <Input placeholder="例如 rtsp://camera.local/stream 或 D:\media\demo.mp4" />
        </Form.Item>
        <Form.Item label="循环播放" name={['source', 'loop']} valuePropName="checked">
          <FlipSwitch checkedChildren="循环" unCheckedChildren="单遍" />
        </Form.Item>
        <Form.Item
          label="读帧超时（ms）"
          name={['source', 'readTimeoutMs']}
          tooltip="仅 RTSP 生效：读帧等待超过该值返回 Timeout，不阻塞采集主循环。"
        >
          <InputNumber min={100} max={60000} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label="重连基准间隔（ms）"
          name={['source', 'reconnectMs']}
          tooltip="仅 RTSP 生效：断线重连的指数退避起点。"
        >
          <InputNumber min={50} max={60000} style={{ width: '100%' }} />
        </Form.Item>

        <Typography.Text type="secondary">物理摄像头</Typography.Text>
        <Typography.Text type="secondary" style={{ fontSize: 12 }}>
          以下字段仅在 source.type 为 camera 时生效；帧源变更保存后需重启服务。
        </Typography.Text>
        <Form.Item
          label="首选设备 ID"
          name={['camera', 'preferredDeviceId']}
          tooltip="设备 ID 取自「预览」页扫描到的摄像头列表；留空表示由后端自行挑选。"
        >
          <Input placeholder="（留空 = 由后端挑选）" />
        </Form.Item>
        <Form.Item label="宽度" name={['camera', 'width']}>
          <InputNumber min={1} max={8192} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="高度" name={['camera', 'height']}>
          <InputNumber min={1} max={8192} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="帧率（fps）" name={['camera', 'fps']}>
          <InputNumber min={1} max={240} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  if (section === 'ui') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Form.Item label="窗口宽度" name={['ui', 'windowWidth']}>
          <InputNumber min={320} max={7680} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="窗口高度" name={['ui', 'windowHeight']}>
          <InputNumber min={240} max={4320} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item
          label="预览缩放模式"
          name={['ui', 'previewScaleMode']}
          tooltip="0 = 填充裁切（CropFill）／1 = 信箱（Letterbox），仅这两个取值合法。"
        >
          <InputNumber min={0} max={1} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  if (section === 'display') {
    return (
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Typography.Text type="secondary">输出与刷新</Typography.Text>
        <Form.Item label="输出序号" name={['display', 'outputIndex']}>
          <InputNumber min={0} max={32} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="宽度" name={['display', 'width']}>
          <InputNumber min={0} max={7680} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="高度" name={['display', 'height']}>
          <InputNumber min={0} max={4320} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="刷新率分子" name={['display', 'refreshNumerator']}>
          <InputNumber min={0} max={1000000} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="刷新率分母" name={['display', 'refreshDenominator']}>
          <InputNumber min={1} max={1000000} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="垂直同步（vsync）" name={['display', 'vsync']} valuePropName="checked">
          <FlipSwitch checkedChildren="启用" unCheckedChildren="禁用" />
        </Form.Item>
        <Form.Item label="交换链缓冲数" name={['display', 'swapchainBuffers']}>
          <InputNumber min={1} max={8} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="全屏" name={['display', 'fullscreen']} valuePropName="checked">
          <FlipSwitch checkedChildren="是" unCheckedChildren="否" />
        </Form.Item>
        <Form.Item label="允许系统切换显示模式" name={['display', 'allowSystemModeSwitch']} valuePropName="checked">
          <FlipSwitch checkedChildren="允许" unCheckedChildren="禁止" />
        </Form.Item>

        <Typography.Text type="secondary">色彩与画质</Typography.Text>
        <Form.Item label="sRGB" name={['display', 'enableSRGB']} valuePropName="checked">
          <FlipSwitch checkedChildren="启用" unCheckedChildren="禁用" />
        </Form.Item>
        <Form.Item label="Gamma" name={['display', 'gamma']}>
          <InputNumber min={0.1} max={10} step={0.1} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="色温（K）" name={['display', 'colorTempK']}>
          <InputNumber min={1000} max={20000} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="抗锯齿采样数" name={['display', 'aaSamples']}>
          <InputNumber min={1} max={16} style={{ width: '100%' }} />
        </Form.Item>
        <Form.Item label="各向异性过滤等级" name={['display', 'anisoLevel']}>
          <InputNumber min={1} max={16} style={{ width: '100%' }} />
        </Form.Item>
      </Space>
    )
  }

  return (
    <Space direction="vertical" size={12} style={{ width: '100%' }}>
      <Form.Item label="OpenCL 加速" name={['acceleration', 'enableOpenCL']} valuePropName="checked">
        <FlipSwitch checkedChildren="启用" unCheckedChildren="禁用" />
      </Form.Item>
      <Form.Item
        label="libyuv 加速（兼容保留）"
        name={['acceleration', 'enableLibyuv']}
        extra="已弃用：本开关仅用于兼容旧 config.json，运行期不读取。是否编入 libyuv 由构建宏 RK_ENABLE_LIBYUV 决定，运行时转换由环境变量 RK_USE_LIBYUV 控制。"
        tooltip="本键目前没有任何运行期消费方（全仓只有配置读写/序列化与 schema 引用它）：libyuv 是否可用由构建期的 CMake 开关 RK_ENABLE_LIBYUV 决定（CMake 缺省 Android=ON / Host=OFF，但 app/build.gradle 显式传 OFF ⇒ 标准 Android Gradle 构建与 Windows 构建都不编入），运行期转换路径读的是环境变量 RK_USE_LIBYUV（src/cpp/src/Engine.cpp）。故置 true 不会启用任何加速。"
      >
        {/* 禁用编辑：保留控件的只读展示（旧配置里的 true/false 仍可见），避免用户误以为拨动即可启用运行时 libyuv。 */}
        <FlipSwitch disabled checkedChildren="启用" unCheckedChildren="禁用" />
      </Form.Item>
      <Form.Item label="RK MPP 硬件解码" name={['acceleration', 'enableMpp']} valuePropName="checked">
        <FlipSwitch checkedChildren="启用" unCheckedChildren="禁用" />
      </Form.Item>
      <Form.Item label="Qualcomm SNPE 推理加速" name={['acceleration', 'enableQualcomm']} valuePropName="checked">
        <FlipSwitch checkedChildren="启用" unCheckedChildren="禁用" />
      </Form.Item>
    </Space>
  )
}
