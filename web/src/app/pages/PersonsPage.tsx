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
import { useI18n } from '../i18n'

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
  const { t } = useI18n()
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
          setState({ status: 'error', message: env.error.message || t('persons.loadFail') })
          return
        }
        setState({ status: 'ready', persons: env.data.persons })
      })
      .catch((e: unknown) => {
        if (!alive) return
        setState({ status: 'error', message: getErrorMessage(e) || t('persons.loadFail') })
      })
    return () => {
      alive = false
    }
  }, [prefs, reloadKey, t])

  const handleRefresh = () => {
    setState({ status: 'loading' })
    setReloadKey((v) => v + 1)
  }

  const handleDelete = async (personId: string) => {
    try {
      await removePerson(prefs, personId)
      message.success(t('persons.deleteOk', { id: personId }))
      handleRefresh()
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || t('persons.deleteFail'))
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
      message.warning(t('persons.renameInvalid'))
      return
    }
    setRenameBusy(true)
    try {
      await renamePerson(prefs, renameTarget.personId, newId)
      message.success(t('persons.renameOk'))
      setRenameTarget(null)
      handleRefresh()
    } catch (e: unknown) {
      // 409 冲突：保留表格与弹窗，仅提示换名（不刷新、不改本地数据，避免“丢表”）。
      if (e instanceof ApiError && e.httpStatus === 409) {
        message.error(t('persons.renameConflict'))
      } else {
        message.error(getErrorMessage(e) || t('persons.renameFail'))
      }
    } finally {
      setRenameBusy(false)
    }
  }

  const columns: TableColumnsType<PersonSummary> = [
    { title: t('persons.colId'), dataIndex: 'personId', key: 'personId' },
    { title: t('persons.colSamples'), dataIndex: 'sampleCount', key: 'sampleCount', width: 100 },
    {
      title: t('persons.colUpdated'),
      key: 'updatedAtMs',
      width: 200,
      render: (_value, person) => formatTimestamp(person.updatedAtMs),
    },
    {
      title: t('persons.colActions'),
      key: 'actions',
      width: 200,
      render: (_value, person) => (
        <Space size={8}>
          <Button
            size="small"
            icon={<EditOutlined />}
            aria-label={t('persons.renameAria', { id: person.personId })}
            onClick={() => openRename(person)}
          >
            {t('persons.rename')}
          </Button>
          <Popconfirm
            title={t('persons.deleteTitle', { id: person.personId })}
            okText={t('persons.delete')}
            cancelText={t('common.cancel')}
            onConfirm={() => handleDelete(person.personId)}
          >
            <Button size="small" danger icon={<DeleteOutlined />}>
              {t('persons.delete')}
            </Button>
          </Popconfirm>
        </Space>
      ),
    },
  ]

  return (
    <Space direction="vertical" size={16} style={{ width: '100%' }}>
      <Card
        title={t('persons.title')}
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
        <Typography.Paragraph type="secondary">{t('persons.description')}</Typography.Paragraph>

        {state.status === 'loading' ? (
          <div style={{ padding: '32px 0', textAlign: 'center' }}>
            <Spin />
          </div>
        ) : state.status === 'error' ? (
          <Alert
            type="error"
            showIcon
            message={t('persons.unavailable')}
            description={state.message}
            action={
              <Button size="small" icon={<ReloadOutlined />} onClick={handleRefresh}>
                {t('common.retry')}
              </Button>
            }
          />
        ) : state.persons.length === 0 ? (
          <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description={t('persons.empty')} />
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
        title={
          renameTarget
            ? t('persons.renameTitle', { id: renameTarget.personId })
            : t('persons.rename')
        }
        open={renameTarget !== null}
        okText={t('persons.rename')}
        cancelText={t('common.cancel')}
        confirmLoading={renameBusy}
        onOk={submitRename}
        onCancel={() => setRenameTarget(null)}
      >
        <Input
          value={renameValue}
          onChange={(e) => setRenameValue(e.target.value)}
          placeholder={t('persons.renamePlaceholder')}
        />
      </Modal>
    </Space>
  )
}
