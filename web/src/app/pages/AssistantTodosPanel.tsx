import { DeleteOutlined, PlusOutlined, ReloadOutlined } from '@ant-design/icons'
import { Alert, Button, Card, Checkbox, Input, Space, Spin, Tag, message } from 'antd'
import { useEffect, useRef, useState } from 'react'

import { getErrorMessage } from '../api/error'
import {
  createAssistantTodo,
  deleteAssistantTodo,
  listAssistantTodos,
  patchAssistantTodo,
  type AssistantTodo,
} from './AssistantApi'
import { useI18n } from '../i18n'
import { useAppStore } from '../state/AppStore'

type State =
  | { status: 'loading' }
  | { status: 'ready'; todos: AssistantTodo[] }
  | { status: 'error'; message: string }

export function AssistantTodosPanel() {
  const { prefs } = useAppStore()
  const { t } = useI18n()
  const [state, setState] = useState<State>({ status: 'loading' })
  const [reloadKey, setReloadKey] = useState(0)
  const [newTitle, setNewTitle] = useState('')
  // 写操作进行中禁用新增/勾选/删除按钮，并配合同步 ref 防同一事件循环内的连点。
  const [busy, setBusy] = useState(false)
  const busyRef = useRef(false)

  useEffect(() => {
    let alive = true
    listAssistantTodos(prefs)
      .then((env) => {
        if (!alive) return
        if (!env.ok) {
          setState({ status: 'error', message: env.error.message || t('assistant.loadFail') })
          return
        }
        setState({ status: 'ready', todos: env.data.todos.filter((x) => !x.deleted) })
      })
      .catch((e: unknown) => {
        if (!alive) return
        setState({ status: 'error', message: getErrorMessage(e) || t('assistant.loadFail') })
      })
    return () => {
      alive = false
    }
  }, [prefs, reloadKey, t])

  const refresh = () => {
    setState({ status: 'loading' })
    setReloadKey((v) => v + 1)
  }

  const handleAdd = async () => {
    if (busyRef.current) return
    const title = newTitle.trim()
    if (!title) {
      message.warning(t('assistant.todos.required'))
      return
    }
    busyRef.current = true
    setBusy(true)
    try {
      const env = await createAssistantTodo(prefs, { title })
      if (!env.ok) {
        message.error(env.error.message)
        return
      }
      setNewTitle('')
      message.success(t('assistant.todos.added'))
      refresh()
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || t('assistant.todos.addFail'))
    } finally {
      busyRef.current = false
      setBusy(false)
    }
  }

  const handleToggle = async (todo: AssistantTodo, completed: boolean) => {
    if (busyRef.current) return
    busyRef.current = true
    setBusy(true)
    try {
      const env = await patchAssistantTodo(prefs, { todo_id: todo.todo_id, completed })
      if (!env.ok) {
        message.error(env.error.message)
        return
      }
      refresh()
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || t('assistant.todos.updateFail'))
    } finally {
      busyRef.current = false
      setBusy(false)
    }
  }

  const handleDelete = async (todoId: string) => {
    if (busyRef.current) return
    busyRef.current = true
    setBusy(true)
    try {
      const env = await deleteAssistantTodo(prefs, todoId)
      if (!env.ok) {
        // 删除失败走独立文案，不再复用 updateFail 误导用户。
        message.error(env.error.message || t('assistant.todos.deleteFail'))
        return
      }
      refresh()
    } catch (e: unknown) {
      message.error(getErrorMessage(e) || t('assistant.todos.deleteFail'))
    } finally {
      busyRef.current = false
      setBusy(false)
    }
  }

  return (
    <Card
      title={t('assistant.todos.title')}
      extra={
        <Button
          icon={<ReloadOutlined />}
          onClick={refresh}
          loading={state.status === 'loading'}
          disabled={busy}
        >
          {t('common.refresh')}
        </Button>
      }
    >
      <Space style={{ width: '100%' }} wrap>
        <Input
          placeholder={t('assistant.todos.placeholder')}
          value={newTitle}
          onChange={(e) => setNewTitle(e.target.value)}
          style={{ width: 320 }}
        />
        <Button
          icon={<PlusOutlined />}
          loading={busy}
          disabled={busy}
          onClick={() => { void handleAdd() }}
        >
          {t('assistant.todos.add')}
        </Button>
      </Space>
      <div style={{ marginTop: 12 }}>
        {state.status === 'loading' ? (
          <Spin />
        ) : state.status === 'error' ? (
          <Alert
            type="error"
            showIcon
            message={t('assistant.todos.title')}
            description={state.message}
            action={<Button size="small" onClick={refresh}>{t('common.retry')}</Button>}
          />
        ) : state.todos.length === 0 ? (
          <Alert type="info" message={t('assistant.todos.empty')} />
        ) : (
          <Space direction="vertical" size={8} style={{ width: '100%' }}>
            {state.todos.map((todo) => (
              <Space key={todo.todo_id} wrap>
                <Checkbox
                  checked={todo.completed}
                  disabled={busy}
                  onChange={(e) => { void handleToggle(todo, e.target.checked) }}
                >
                  <span style={{ textDecoration: todo.completed ? 'line-through' : 'none' }}>
                    {todo.title}
                  </span>
                </Checkbox>
                {todo.is_conflict_copy ? <Tag color="red">{t('assistant.todos.conflict')}</Tag> : null}
                <Button
                  size="small"
                  danger
                  disabled={busy}
                  icon={<DeleteOutlined />}
                  aria-label={t('assistant.todos.deleteAria', { id: todo.todo_id })}
                  onClick={() => { void handleDelete(todo.todo_id) }}
                >
                  {t('assistant.todos.delete')}
                </Button>
              </Space>
            ))}
          </Space>
        )}
      </div>
    </Card>
  )
}
