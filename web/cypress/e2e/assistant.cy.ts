// A5-1：桌面助手管理页（#/assistant）E2E mock 冒烟。
import * as settingsFixture from '../fixtures/settings.json'

type Todo = {
  todo_id: string
  title: string
  note: string
  completed: boolean
  deleted: boolean
  doc_rev: number
  last_writer: string
  is_conflict_copy: boolean
}

type TokenInfo = { token_id: string; scope: string; label: string; revoked: boolean }

function serveBootstrap() {
  cy.intercept('/api/**', {
    statusCode: 503,
    body: { ok: false, error: { code: 'unavailable', message: 'mock 未提供此端点' } },
  })
  cy.intercept('GET', '/api/v1/health', {
    body: {
      ok: true,
      data: { name: 'rk_wcfr', port: 8080, configStatus: 'ok', status: 'ok', availableFeatures: [] },
    },
  })
  cy.intercept('GET', '/api/v1/settings', { body: { ok: true, data: settingsFixture } })
}

describe('桌面助手管理页（#/assistant，mock 冒烟）', () => {
  beforeEach(serveBootstrap)

  it('展示三节点状态、新增并勾选待办、轮换 PIN 不回显明文、签发与吊销 Token', () => {
    let todos: Todo[] = [
      {
        todo_id: 'todo-1',
        title: '完成文档复核',
        note: '',
        completed: false,
        deleted: false,
        doc_rev: 1,
        last_writer: 'laptop',
        is_conflict_copy: false,
      },
    ]
    let tokens: TokenInfo[] = [{ token_id: 'tok-1', scope: 'l0_read', label: 'browser', revoked: false }]

    cy.intercept('GET', '/api/v1/assistant/nodes', {
      body: {
        ok: true,
        data: {
          nodes: [
            { node_id: 'laptop', connected: true, handshake_complete: true, last_tx_seq: 5, last_rx_seq: 4 },
            { node_id: 'node_a', connected: true, handshake_complete: true, last_tx_seq: 3, last_rx_seq: 2 },
            { node_id: 'node_b', connected: false, handshake_complete: false, last_tx_seq: 0, last_rx_seq: 0 },
          ],
        },
      },
    }).as('nodes')
    cy.intercept('GET', '/api/v1/assistant/todos', (req) => req.reply({ body: { ok: true, data: { todos } } })).as('todos')
    cy.intercept('POST', '/api/v1/assistant/todos', (req) => {
      const body = req.body as { title: string }
      const created: Todo = {
        todo_id: 'todo-2',
        title: body.title,
        note: '',
        completed: false,
        deleted: false,
        doc_rev: 1,
        last_writer: 'laptop',
        is_conflict_copy: false,
      }
      todos = [...todos, created]
      req.reply({ body: { ok: true, data: created } })
    }).as('createTodo')
    cy.intercept('PATCH', '/api/v1/assistant/todos', (req) => {
      const body = req.body as { todo_id: string; completed?: boolean }
      todos = todos.map((t) => (t.todo_id === body.todo_id ? { ...t, completed: Boolean(body.completed) } : t))
      req.reply({ body: { ok: true, data: todos.find((t) => t.todo_id === body.todo_id) } })
    }).as('patchTodo')
    cy.intercept('DELETE', '/api/v1/assistant/todos', (req) => {
      const body = req.body as { todo_id: string }
      todos = todos.map((t) => (t.todo_id === body.todo_id ? { ...t, deleted: true } : t))
      req.reply({ body: { ok: true, data: todos.find((t) => t.todo_id === body.todo_id) } })
    }).as('deleteTodo')
    cy.intercept('GET', '/api/v1/assistant/policy', {
      body: {
        ok: true,
        data: {
          authorizedUserIds: ['owner'],
          publicLockCardTypes: ['weather', 'holiday', 'almanac'],
          mirrorWhitelistPackages: ['ph.spacedesk.beta'],
          autoLockIdleSec: 300,
          faceLockThreshold: 0.85,
        },
      },
    }).as('policy')
    cy.intercept('PUT', '/api/v1/assistant/pin', (req) => {
      expect((req.body as { pin: string }).pin).to.equal('Secret-Pin-246810')
      req.reply({ body: { ok: true, data: { version: 2, delivered: 2 } } })
    }).as('rotatePin')
    cy.intercept('GET', '/api/v1/assistant/tokens', (req) => req.reply({ body: { ok: true, data: { tokens } } })).as('tokens')
    cy.intercept('POST', '/api/v1/assistant/tokens', (req) => {
      const body = req.body as { scope: string; label: string }
      const created = {
        token_id: 'tok-new',
        token: body.scope === 'l0_read' ? 'plain-token-l0' : 'plain-token-l1',
        scope: body.scope,
      }
      tokens = [...tokens, { token_id: created.token_id, scope: created.scope, label: body.label, revoked: false }]
      req.reply({ body: { ok: true, data: created } })
    }).as('issueToken')
    cy.intercept('DELETE', '/api/v1/assistant/tokens', (req) => {
      const body = req.body as { token_id: string }
      tokens = tokens.map((t) => (t.token_id === body.token_id ? { ...t, revoked: true } : t))
      req.reply({ body: { ok: true, data: { token_id: body.token_id, revoked: true } } })
    }).as('revokeToken')

    cy.visit('/#/assistant')
    cy.wait('@nodes')
    cy.contains('三节点在线状态')
    cy.contains('节点 laptop')
    cy.contains('节点 node_a')
    cy.contains('节点 node_b')
    cy.contains('未连接')

    // 新增待办
    cy.get('input[placeholder="新增待办内容"]').type('买牛奶')
    cy.contains('button', /新增待办/).click()
    cy.wait('@createTodo')
    cy.contains('买牛奶')

    // 勾选待办
    cy.contains('完成文档复核').parent().find('input[type="checkbox"]').check({ force: true })
    cy.wait('@patchTodo')

    // 轮换 PIN：提交后输入框清空且页面不回显明文
    cy.get('input[placeholder*="PIN"]').type('Secret-Pin-246810')
    cy.contains('button', /轮换常规 PIN/).click()
    cy.wait('@rotatePin')
    cy.get('input[placeholder*="PIN"]').should('have.value', '')
    cy.contains('Secret-Pin-246810').should('not.exist')

    // 签发 L0 / L1 Token
    cy.contains('button', /签发 L0/).should('not.have.class', 'ant-btn-loading').click()
    cy.wait('@issueToken')
    cy.contains('plain-token-l0')
    cy.contains('button', /签发 L1/).should('not.have.class', 'ant-btn-loading').click()
    cy.contains('plain-token-l1')

    // 吊销 tok-1
    cy.get('button[aria-label="吊销 Token tok-1"]').should('not.have.class', 'ant-btn-loading').click()
    cy.wait('@revokeToken')

    // 删除待办
    cy.get('button[aria-label="删除待办 todo-1"]').should('not.be.disabled').click()
    cy.wait('@deleteTodo')
    cy.contains('完成文档复核').should('not.exist')
  })

  it('保存锁屏策略、PIN 长度校验、节点错误重试与空态展示', () => {
    // W3-3（W-07）：原用例用 nodesFailRemaining = 2 对齐 Vite dev 下 React StrictMode
    // 的双挂载请求次数，一旦组件挂载次数/请求次数变化就会假失败。改为语义开关：
    // 失败阶段一律返回 503，点击「重试」前置为成功；只断言交互后的可见状态，
    // 不依赖失败请求计数，也不用 cy.wait 绑定具体失败次数。
    let nodesShouldFail = true
    cy.intercept('GET', '/api/v1/assistant/nodes', (req) => {
      if (nodesShouldFail) {
        req.reply({
          statusCode: 503,
          body: { ok: false, error: { code: 'unavailable', message: '节点服务暂不可用' } },
        })
        return
      }
      req.reply({
        body: {
          ok: true,
          data: {
            nodes: [
              { node_id: 'laptop', connected: true, handshake_complete: true, last_tx_seq: 1, last_rx_seq: 1 },
            ],
          },
        },
      })
    })
    cy.intercept('GET', '/api/v1/assistant/todos', { body: { ok: true, data: { todos: [] } } }).as('emptyTodos')
    cy.intercept('GET', '/api/v1/assistant/tokens', { body: { ok: true, data: { tokens: [] } } }).as('emptyTokens')
    cy.intercept('GET', '/api/v1/assistant/policy', {
      body: {
        ok: true,
        data: {
          authorizedUserIds: ['owner'],
          publicLockCardTypes: ['weather', 'holiday', 'almanac'],
          mirrorWhitelistPackages: ['ph.spacedesk.beta'],
          autoLockIdleSec: 300,
          faceLockThreshold: 0.85,
        },
      },
    }).as('policyLoad')
    cy.intercept('PUT', '/api/v1/assistant/policy', (req) => {
      expect((req.body as { autoLockIdleSec: number }).autoLockIdleSec).to.equal(600)
      req.reply({ body: { ok: true, data: req.body } })
    }).as('savePolicy')
    cy.intercept('PUT', '/api/v1/assistant/pin', {
      body: { ok: true, data: { version: 3 } },
    }).as('pinShouldNotRun')

    cy.visit('/#/assistant')
    // 首次加载失败态出现（不关心 StrictMode 发了几次失败请求）。
    cy.contains('节点服务暂不可用')
    // Cypress 测试体同步入队后立即执行，开关必须在命令队列里切换，
    // 否则会在 cy.visit 真正运行前就被置为 false，导致首次请求直接成功。
    // M-8（W3-3 续）：内存拦截在同一事件循环内同步处理请求；翻转命令已排在点击之前，
    // StrictMode 第二次挂载的请求不存在晚于本轮 cy.then 才被处理的竞态，理论窗口不可达。
    cy.then(() => {
      nodesShouldFail = false
    })
    cy.contains('button', /重\s*试/).click()
    cy.contains('节点 laptop')
    cy.contains('已连接')
    cy.contains('节点服务暂不可用').should('not.exist')

    // 空待办、空 Token 列表正常展示。
    cy.contains('暂无待办')
    cy.contains('暂无作用域 Token')

    // PIN 长度不足仅提示，不发 PUT。
    cy.contains('button', /轮换常规 PIN/).click()
    cy.contains('PIN 至少 6 位')
    cy.get('@pinShouldNotRun.all').should('have.length', 0)

    // 修改无操作回锁秒数并保存策略。
    cy.get('input').then(($inputs) => {
      const target = $inputs.toArray().find((el) => (el as HTMLInputElement).value === '300')
      expect(target, '找到无操作回锁秒数输入框').to.not.equal(undefined)
      cy.wrap(target).clear().type('600')
    })
    cy.contains('button', /保存锁屏策略/).click()
    cy.wait('@savePolicy')
    cy.contains('锁屏策略已保存并推送在线节点')
  })

  it('错误拒绝与空输入校验分支', () => {
    // W3-3（W-07）：与上一条节点重试用例同理，改用语义开关而非 StrictMode 请求次数：
    // 失败阶段一律 503，点击「重试」前切到成功，只通过 ready 态专属控件判定恢复。
    let policyShouldFail = true
    cy.intercept('GET', '/api/v1/assistant/nodes', {
      body: {
        ok: true,
        data: {
          nodes: [
            { node_id: 'laptop', connected: true, handshake_complete: true, last_tx_seq: 1, last_rx_seq: 1 },
          ],
        },
      },
    })
    cy.intercept('GET', '/api/v1/assistant/todos', {
      body: {
        ok: true,
        data: {
          todos: [
            {
              todo_id: 'todo-err',
              title: '错误分支待办',
              note: '',
              completed: false,
              deleted: false,
              doc_rev: 1,
              last_writer: 'laptop',
              is_conflict_copy: false,
            },
          ],
        },
      },
    })
    cy.intercept('GET', '/api/v1/assistant/tokens', {
      body: {
        ok: true,
        data: { tokens: [{ token_id: 'tok-err', scope: 'l0_read', label: 't', revoked: false }] },
      },
    })
    cy.intercept('GET', '/api/v1/assistant/policy', (req) => {
      if (policyShouldFail) {
        req.reply({
          statusCode: 503,
          body: { ok: false, error: { code: 'x', message: '策略加载被拒绝' } },
        })
        return
      }
      req.reply({
        body: {
          ok: true,
          data: {
            authorizedUserIds: ['owner'],
            publicLockCardTypes: ['weather'],
            mirrorWhitelistPackages: ['ph.spacedesk.beta'],
            autoLockIdleSec: 300,
            faceLockThreshold: 0.85,
          },
        },
      })
    })
    cy.intercept('POST', '/api/v1/assistant/todos', {
      body: { ok: false, error: { code: 'denied', message: '待办写入拒绝' } },
    })
    cy.intercept('PATCH', '/api/v1/assistant/todos', {
      body: { ok: false, error: { code: 'denied', message: '更新被拒绝' } },
    })
    cy.intercept('DELETE', '/api/v1/assistant/todos', {
      body: { ok: false, error: { code: 'denied', message: '删除被拒绝' } },
    })
    cy.intercept('PUT', '/api/v1/assistant/policy', {
      body: { ok: false, error: { code: 'denied', message: '策略保存被拒绝' } },
    })
    cy.intercept('PUT', '/api/v1/assistant/pin', {
      body: { ok: false, error: { code: 'denied', message: 'PIN 轮换被拒绝' } },
    })
    cy.intercept('POST', '/api/v1/assistant/tokens', {
      body: { ok: false, error: { code: 'denied', message: '签发被拒绝' } },
    })
    cy.intercept('DELETE', '/api/v1/assistant/tokens', {
      body: { ok: false, error: { code: 'denied', message: '吊销被拒绝' } },
    })

    cy.visit('/#/assistant')
    // 首次策略加载失败态出现（不再等待固定次数的失败请求）。
    cy.contains('策略加载被拒绝')
    // 同节点用例：开关切换必须作为命令执行，不能同步发生在 cy.visit 入队之前。
    // M-8（W3-3 续）：内存拦截同步处理请求，且翻转命令排在点击之前；StrictMode 第二次挂载
    // 的请求不存在晚于 cy.then 才被处理的竞态，理论窗口不可达。
    cy.then(() => {
      policyShouldFail = false
    })
    cy.contains('button', /重\s*试/).click()
    // 标题在 Card 顶部无论 loading/error/ready 都存在，不能证明恢复；
    // 以仅 ready 态渲染的 PIN 输入框与会话控件判定重试成功后进入就绪态。
    cy.get('input[placeholder*="PIN"]').should('be.visible')
    cy.contains('策略加载被拒绝').should('not.exist')
    cy.contains('锁屏策略、授权白名单与常规 PIN')

    // 待办空标题校验与写入/更新/删除拒绝。
    cy.contains('button', /新增待办/).click()
    cy.contains('请输入待办内容')
    cy.get('input[placeholder="新增待办内容"]').type('被拒待办')
    cy.contains('button', /新增待办/).click()
    cy.contains('待办写入拒绝')
    cy.contains('错误分支待办').parent().find('input[type="checkbox"]').check({ force: true })
    cy.contains('更新被拒绝')
    cy.get('button[aria-label="删除待办 todo-err"]').click()
    cy.contains('删除被拒绝')

    // 策略保存拒绝与 PIN 轮换拒绝。
    cy.contains('button', /保存锁屏策略/).click()
    cy.contains('策略保存被拒绝')
    cy.get('input[placeholder*="PIN"]').type('123456')
    cy.contains('button', /轮换常规 PIN/).click()
    cy.contains('PIN 轮换被拒绝')
    cy.get('input[placeholder*="PIN"]').should('have.value', '')

    // Token 签发拒绝与吊销拒绝。
    cy.contains('button', /签发 L0/).click()
    cy.contains('签发被拒绝')
    cy.get('button[aria-label="吊销 Token tok-err"]').click()
    cy.contains('吊销被拒绝')
  })
})
