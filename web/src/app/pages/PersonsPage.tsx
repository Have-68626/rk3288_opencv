import { DeleteOutlined, EditOutlined, ReloadOutlined } from '@ant-design/icons'
import {
  Alert,
  Button,
  Card,
  Empty,
  Input,
  Modal,
  Popconfirm,
  Space,
  Spin,
  Table,
  Typography,
  message,
} from 'antd'
import type { TableColumnsType } from 'antd'
import { useEffect, useState } from 'react'

import { getErrorMessage } from '../api/error'
import { ApiError } from '../api/http'
import { listPersons, removePerson, renamePerson } from '../api/persons'
import type { PersonSummary } from '../api/types'
import { useAppStore } from '../state/AppStore'

type LoadState =
  | { status: 'loading' }
  | { status: 'ready'; persons: PersonSummary[] }
  | { status: 'error'; message: string }

function formatTimestamp(ms: number): string {
  if (!Number.isFinite(ms) || ms <= 0) return '—'
  return new Date(ms).toLocaleString()
}

// 人员库页：展示服务端已注册人员（GET /api/v1/persons），并提供删除与重命名。
// ⚠️ 与 FacesPage（当前帧人脸快照 /api/v1/faces）物理隔离：本页不发该端点，
//    也不展示任何画面；身份列表只来自人员图库。
export function PersonsPage() {
  const { prefs } = useAppStore()
  const [state, setState] = useState<LoadState>({ status: 'loading' })
  // 刷新/重试自增计数器触发 effect 重跑（沿用 FacesPage 的 reloadKey 范式）。
  const [reloadKey, setReloadKey] = useState(0)
  const [renameTarget, setRenameTarget] = useState<PersonSummary | null>(null)
  const [renameValue, setRenameValue] = useState('')
  const [renameBusy, setRenameBusy] = useState(false)

  useEffect(() => {
    let alive = true
    listPersons(prefs)
      .then((env) => {
        if (!alive) return
        if (!env.ok) {
          setState({ status: 'error', message: env.error.message || '加载人员库失败' })
          return
        }
        setState({ status: 'ready', persons: env.data.persons })
      })
      .catch((e: unknown) => {
        if (!alive) return
        setState({ status: 'error', message: getErrorMessage(e) || '加载人员库失败' })
      })
    return () => {
      alive = false
    }
  }, [prefs, reloadKey])

  const handleRefresh = () => {
    setState({ status: 'loading' })
    setReloadKey((v) => v + 1)
  }

  const handleDelete = async (personId: string) => {
    try {
      await removePerson(prefs, personId)
      message.success(`已删除人员 ${personId}`)
      handleRefresh()
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || '删除人员失败')
    }
  }

  const openRename = (person: PersonSummary) => {
    setRenameTarget(person)
    setRenameValue(person.personId)
  }

  const submitRename = async () => {
    if (!renameTarget) return
    const newId = renameValue.trim()
    if (!newId || newId === renameTarget.personId) {
      message.warning('新人员 ID 不能为空或与旧值相同')
      return
    }
    setRenameBusy(true)
    try {
      await renamePerson(prefs, renameTarget.personId, newId)
      message.success('重命名成功')
      setRenameTarget(null)
      handleRefresh()
    } catch (e: unknown) {
      // 409 冲突：保留表格与弹窗，仅提示换名（不刷新、不改本地数据，避免“丢表”）。
      if (e instanceof ApiError && e.httpStatus === 409) {
        message.error('新人员 ID 已存在，请换一个')
      } else {
        message.error(getErrorMessage(e) || '重命名失败')
      }
    } finally {
      setRenameBusy(false)
    }
  }

  const columns: TableColumnsType<PersonSummary> = [
    { title: '人员 ID', dataIndex: 'personId', key: 'personId' },
    { title: '样本数', dataIndex: 'sampleCount', key: 'sampleCount', width: 100 },
    {
      title: '更新时间',
      key: 'updatedAtMs',
      width: 200,
      render: (_value, person) => formatTimestamp(person.updatedAtMs),
    },
    {
      title: '操作',
      key: 'actions',
      width: 200,
      render: (_value, person) => (
        <Space size={8}>
          <Button
            size="small"
            icon={<EditOutlined />}
            aria-label={`重命名 ${person.personId}`}
            onClick={() => openRename(person)}
          >
            重命名
          </Button>
          <Popconfirm
            title={`删除人员 ${person.personId}？此操作不可撤销`}
            okText="删除"
            cancelText="取消"
            onConfirm={() => handleDelete(person.personId)}
          >
            <Button size="small" danger icon={<DeleteOutlined />}>
              删除
            </Button>
          </Popconfirm>
        </Space>
      ),
    },
  ]

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      <Card
        title="人员库"
        extra={
          <Button
            icon={<ReloadOutlined />}
            onClick={handleRefresh}
            loading={state.status === 'loading'}
          >
            刷新
          </Button>
        }
      >
        <Typography.Paragraph type="secondary">
          本页展示服务端持久化的人员图库（与「人脸结果」页的当前帧快照不同）。删除与重命名会立即写入人脸库。
        </Typography.Paragraph>

        {state.status === 'loading' ? (
          <div style={{ padding: '32px 0', textAlign: 'center' }}>
            <Spin />
          </div>
        ) : state.status === 'error' ? (
          <Alert
            type="error"
            showIcon
            message="人员库不可用"
            description={state.message}
            action={
              <Button size="small" icon={<ReloadOutlined />} onClick={handleRefresh}>
                重试
              </Button>
            }
          />
        ) : state.persons.length === 0 ? (
          <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="人脸库中暂无人员" />
        ) : (
          <Table<PersonSummary>
            size="small"
            rowKey="personId"
            columns={columns}
            dataSource={state.persons}
            pagination={false}
          />
        )}
      </Card>

      <Modal
        title={renameTarget ? `重命名 ${renameTarget.personId}` : '重命名人员'}
        open={renameTarget !== null}
        okText="重命名"
        cancelText="取消"
        confirmLoading={renameBusy}
        onOk={submitRename}
        onCancel={() => setRenameTarget(null)}
      >
        <Input
          value={renameValue}
          onChange={(e) => setRenameValue(e.target.value)}
          placeholder="新的 personId"
        />
      </Modal>
    </Space>
  )
}
