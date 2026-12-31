'use strict'

// The catalog contains public defaults. Live credentials only go to the local
// administrative API and never enter the template store or browser storage.
const providerUI = (() => {
  const custom = { id: 'custom', label: '自定义上游', auth: 'bearer', protocol: 'openai', models: [] }
  const catalog = [custom, ...window.PULSE_CATALOG.filter((x) => x.id !== 'custom')]
  const find = (id) => catalog.find((t) => t.id === id)
  const oauth = (t) => ['openai', 'agy'].includes(t.auth)
  const authTypes = { bearer: 'Bearer', 'x-api-key': 'x-api-key', 'api-key': 'api-key', none: '无需密钥' }
  const protocolTypes = {
    openai: 'OpenAI 兼容',
    anthropic: 'Anthropic Messages',
    codex: 'Codex',
    agy: 'Antigravity',
  }
  const linked = (p) => p.oauth_status === 'connected'
  const saved = (p) =>
    oauth(p)
      ? catalog.find((t) => t.auth === p.auth)
      : catalog.find((t) => t.id === p.template && !oauth(t)) || custom
  const text = (x) => String(x || '').toLowerCase()
  const unique = (a) => [...new Set(a.filter((x) => typeof x === 'string' && x))]
  const usableModels = (auth, models) =>
    Array.isArray(models) ? unique(models).filter((m) => auth !== 'openai' || m !== 'codex-auto-review') : []
  const icon = (t, provider) => {
    const id = t.id
    if (id === 'agy')
      return `<svg class="provider-icon" viewBox="0 0 32 32" aria-hidden="true">
      <path d="M4 24Q8 24 12 13L14 8Q16 4 18 8L20 13" stroke="#64b7ff" fill="none" stroke-width="5" stroke-linecap="round"/>
      <path d="M19 11Q24 24 28 24" stroke="#bd9bff" fill="none" stroke-width="5" stroke-linecap="round"/>
      <circle cx="16" cy="22" r="3" fill="#68e8cc"/></svg>`
    if (id === 'custom')
      return provider ? logo(provider.name, provider) : I('sliders-horizontal', 'provider-icon')
    const key = id.match(/^(openai|anthropic|claude|opencode|gemini|deepseek)/)?.[1]
    if (key) return logo(key)
    return `<span class="up-monogram" aria-hidden="true">${esc(t.label.slice(0, 1).toUpperCase())}</span>`
  }
  const demo = (p) => p.base_url.startsWith('demo://')
  const currentModels = (p) => usableModels(p.auth, window.pulseModels?.(p) || p.models)
  const pinKey = 'pulse.pinnedProviders',
    pins = new Set()
  try {
    const names = JSON.parse(localStorage.getItem(pinKey))
    if (Array.isArray(names)) for (const name of unique(names)) pins.add(name)
  } catch {
    // Blocked or malformed browser storage should not prevent local pinning.
  }
  function orderCards() {
    const cards = $$('.up-card')
    const pinned = (card) => pins.has(cfg.providers[card.dataset.provider].name)
    // Keep the configuration index for every action, including after unpinning.
    cards.sort((a, b) => Number(pinned(b)) - Number(pinned(a)) || a.dataset.provider - b.dataset.provider)
    $('.providers').append(...cards)
  }
  function setPinLabel(button, name) {
    const pinned = pins.has(name)
    button.title = pinned ? '取消置顶' : '置顶上游'
    button.setAttribute('aria-label', button.title + ' ' + name)
    button.setAttribute('aria-pressed', String(pinned))
    button.textContent = pinned ? '★' : '☆'
  }
  function togglePin(button, name) {
    if (!pins.delete(name)) pins.add(name)
    try {
      localStorage.setItem(pinKey, JSON.stringify(providers().filter((id) => pins.has(id))))
    } catch {
      toast('浏览器无法保存置顶设置，仅在当前页面生效。')
    }
    setPinLabel(button, name)
    orderCards()
    button.focus({ preventScroll: true })
  }
  function credentials(p) {
    if (demo(p)) return '本地演示'
    if (oauth(p)) return linked(p) ? '账号已连接' : p.oauth_status === 'expired' ? '授权已过期' : '未连接账号'
    if (p.auth === 'none') return '无需密钥'
    return p.has_key ? '已配置密钥' : '未配置密钥'
  }
  function providerCard(p, i) {
    const t = saved(p),
      isDefault = p.name === cfg.default_provider,
      route = demo(p) ? 'Demo' : protocolTypes[p.protocol] || 'OpenAI 兼容'
    return `<section class="card up-card" data-provider="${i}">
      <div class="up-summary"><span class="up-icon">${icon(t, p)}</span>
      <div class="row up-id"><h2 title="${esc(p.name)}">${esc(p.name)}</h2>${isDefault ? '<span class="badge">默认</span>' : ''}</div>
      <div class="up-state"><span class="badge ${p.disabled ? '' : 'live'}">${p.disabled ? '已停用' : '已启用'}</span>
      <button type="button" class="tool up-pin"></button></div>
      <small>${esc(route)} · <span class="${oauth(p) ? (linked(p) ? 'positive' : 'up-attention') : ''}">${esc(credentials(p))}</span>
      ${oauth(p) && !linked(p) ? btn('connect:' + i, '登录', 'external-link', 'up-connect') : ''}</small></div>
      <div class="addr" title="${esc(p.base_url)}">${esc(p.base_url)}</div>
      <button type="button" class="chips" title="查看或编辑模型列表"></button>
      <div class="actions">
      ${btn('edit:' + i, '编辑', 'pencil')}
      ${isDefault ? '' : btn('default:' + i, '设为默认')}
      <span class="grow"></span>
      <button type="button" class="tool up-debug" title="调试此上游" aria-label="调试 ${esc(p.name)}" ${p.disabled ? 'disabled' : ''}>${I('play')}</button>
      ${tool('toggle:' + i, p.disabled ? '启用' : '停用', 'power')}
      ${tool('remove:' + i, '删除', 'trash-2')}</div></section>`
  }
  let filterSelection
  function list() {
    const demos = cfg.providers.filter(demo).length,
      total = cfg.providers.length,
      filter = $('#up-filter'),
      query = total && filter ? filter.value : '',
      status = total && $('#up-status')?.value
    // A background sync can also cause a full render after the state poll.
    filterSelection = total && filter === document.activeElement && [filter.selectionStart, filter.selectionEnd]
    const quick = (id, name, caption) => `<button class="up-fast ${id}" data-act="template:${id}">
      <span class="up-icon">${icon(find(id) || custom)}</span><span><b>${name}</b><small>${caption}</small></span>
      ${I('arrow-up-right')}</button>`
    return `<div class="up-shortcuts">
      ${quick('openai-codex', 'OpenAI · ChatGPT', '通过 ChatGPT 账号登录 Codex')}
      ${quick('agy', 'Google One · Agy', '授权 Google Antigravity 账号')}
      ${quick('browse', '浏览全部模板', '搜索 ' + (catalog.length - 1) + ' 个模板或自定义接入')}
    </div>
    <div class="row up-controls"><h2>已配置上游</h2><span id="up-count" class="badge" role="status">${total}</span>
      <div class="up-filters end" ${total ? '' : 'hidden'}>
        <div class="up-search">${I('search', 'tiny')}<input id="up-filter" type="search" value="${esc(query)}" placeholder="搜索上游、模型或地址" aria-label="搜索上游或模型"></div>
        <select id="up-status" aria-label="上游状态"><option value="all">全部状态</option>
          <option value="enabled" ${status === 'enabled' ? 'selected' : ''}>已启用</option>
          <option value="disabled" ${status === 'disabled' ? 'selected' : ''}>已停用</option></select>
      </div>
      ${demos ? `<button id="up-remove-demo" class="btn">${I('trash-2', 'tiny')}清除 Demo · ${demos}</button>` : ''}</div>
    <div class="grid providers">${cfg.providers.map(providerCard).join('')}</div>
    <p id="up-empty" class="muted" ${total ? 'hidden' : ''}>${total ? '没有匹配的上游，请调整状态筛选或搜索词。' : '暂无上游。请选择上方模板，或点击「添加上游」进行配置。'}</p>`
  }
  function removeDemo() {
    const count = cfg.providers.filter(demo).length
    if (!count) return
    openDialog(
      '清除 Demo 上游？',
      `<form class="form"><p class="note">将删除全部 ${count} 个地址以 <code>demo://</code> 开头的上游（含已停用项），以及关联的路由和别名。</p>
      <p class="note">${count === cfg.providers.length ? '清除后将没有可用上游，请添加新上游后再发送请求。' : '保留其他上游。若默认上游被删除，网关会重新选择默认上游。'}</p>
      <div class="row"><button type="button" class="btn end" data-act="close">取消</button>
      <button type="submit" id="up-confirm-demo" class="btn danger">确认清除</button></div></form>`,
      async () => {
        const submit = $('#up-confirm-demo')
        submit.textContent = '正在清除…'
        let result
        try {
          result = await api('edit', { action: 'remove_demo' })
        } catch (e) {
          submit.textContent = '确认清除'
          if (submit.isConnected && modal.open) throw e
          return toast(e.message)
        }
        if (submit.isConnected) modal.close()
        try {
          await refresh(true)
          toast(result.warning || `已清除 ${result.removed ?? count} 个 Demo 上游`)
        } catch (e) {
          toast('Demo 已清除，请刷新上游列表。' + e.message)
        }
      },
    )
  }
  // Discovery may complete while a model is being edited. Only update the
  // preview and search matches, leaving the active draft and focus intact.
  function refreshModels() {
    const filter = $('#up-filter')
    if (!filter) return
    const query = text(filter.value.trim()),
      status = $('#up-status').value
    let visible = 0
    $$('.up-card').forEach((card) => {
      const p = cfg.providers[card.dataset.provider]
      if (status !== 'all' && status !== (p.disabled ? 'disabled' : 'enabled')) {
        card.hidden = true
        return
      }
      const models = currentModels(p),
        matches = query ? models.filter((m) => text(m).includes(query)) : models
      card.hidden = !matches.length && ![p.name, p.base_url].some((v) => text(v).includes(query))
      if (card.hidden) return
      ++visible
      const sample = (matches.length ? matches : models).slice(0, 2)
      card.querySelector('.chips').innerHTML = `<span class="up-total">${I('layers', 'tiny')}${models.length} 个模型</span>${
        sample.map((m) => `<span class="badge" title="${esc(m)}">${esc(m)}</span>`).join('') ||
        `<small>${p.auto_models ? '自动同步' : '编辑模型列表'}</small>`
      }`
    })
    $('#up-count').textContent = query || status !== 'all' ? visible + ' / ' + cfg.providers.length : visible
    $('#up-empty').hidden = visible > 0
  }
  document.addEventListener('pulse:models', refreshModels)
  function bind() {
    const filter = $('#up-filter')
    filter.oninput = refreshModels
    $('#up-status').onchange = refreshModels
    if (filterSelection) {
      filter.focus({ preventScroll: true })
      filter.setSelectionRange(...filterSelection)
    }
    if ($('#up-remove-demo')) $('#up-remove-demo').onclick = removeDemo
    $$('.up-card').forEach((card) => {
      setPinLabel(card.querySelector('.up-pin'), cfg.providers[card.dataset.provider].name)
    })
    if (pins.size) orderCards()
    $('.providers').onclick = (e) => {
      const el = e.target.closest('button')
      if (!el || el.disabled || el.hasAttribute('data-act')) return
      const p = cfg.providers[el.closest('.up-card').dataset.provider]
      if (el.classList.contains('up-pin')) {
        togglePin(el, p.name)
        if (!e.detail) el.scrollIntoView({ block: 'nearest' })
      } else if (el.classList.contains('up-debug') && !p.disabled) {
        window.pulseDebug(p.name)
      } else if (el.classList.contains('chips')) {
        open(p)
        $('#up-model-list').focus()
      }
    }
    refreshModels()
  }

  const button = (id, label, svg = '', cls = 'btn') =>
    `<button type="button" class="${cls}" data-up="${id}">${svg ? I(svg, 'tiny') : ''}${label}</button>`
  const select = (label, name, choices, current) =>
    `<label>${label}<select name="${name}">${Object.entries(choices)
      .map(([id, v]) => `<option value="${id}" ${id === current ? 'selected' : ''}>${v}</option>`)
      .join('')}</select></label>`
  const secret = (label, id, hint) =>
    input(label, id, '', hint, 'type="password" autocomplete="new-password" spellcheck="false"')
  const makeName = (t) => {
    if (t === custom) return ''
    const ids = providers()
    let name = t.id
    for (let i = 2; ids.includes(name); ++i) name = t.id + '-' + i
    return name
  }
  function picker(selected, query, detected, only) {
    let group = '',
      html = ''
    for (const t of catalog) {
      const matched = detected.has(t.env)
      if (only && !matched) continue
      if (
        query &&
        ![
          t.id,
          t.label,
          t.group,
          t.description,
          t.base_url,
          t.env,
          ...(t.aliases || []),
          ...(t.models || []),
        ].some((x) => text(x).includes(text(query.trim())))
      )
        continue
      if (t.group && t.group !== group) {
        group = t.group
        html += `<div class="up-section">${esc(group)}</div>`
      }
      const hint = matched ? '已检测' : oauth(t) ? 'OAuth' : t.auth === 'bridge' ? '桥接' : ''
      html += `<button type="button" data-pick="${esc(t.id)}" aria-pressed="${t === selected}">
        ${icon(t)}<span>${esc(t.label)}</span>${hint ? `<small class="${matched ? 'up-match' : ''}">${hint}</small>` : ''}</button>`
    }
    return html || '<p class="up-hint">没有匹配的模板，试试服务名或模型 ID。</p>'
  }
  function credentialsForm(t, p) {
    const placeholder = p?.has_key ? '留空保留现有密钥' : '粘贴上游 API Key'
    return `<div id="up-credentials">
      <div class="up-mode" role="group" aria-label="密钥来源">
      ${button('direct', '直接输入', '', '') + button('env', '环境变量', '', '')}
      ${p?.has_key ? button('clear', '移除密钥', '', '') : ''}</div>
      <div data-source="direct">${secret('API Key', 'key_value', placeholder)}
      <small>保存到网关的私有凭据文件。仅向可信上游发送密钥。</small></div>
      <div data-source="env" hidden>${input('网关环境变量', 'api_key', '', t.env || 'PULSE_UP_NAME', 'spellcheck="false" autocomplete="off"')}
      <small id="up-env-state">请先在网关进程的环境中设置变量，保存时只引用变量名。</small></div>
      <div data-source="clear" hidden><small>保存后将清除当前上游的密钥引用。</small></div></div>`
  }
  function oauthForm(t) {
    const agy = t.auth === 'agy'
    return `<div id="up-oauth">
      <div class="row"><strong>${agy ? 'Google One · Antigravity' : 'ChatGPT · Codex'}</strong>
        <span id="up-oauth-state" role="status" class="end badge">正在检查</span></div>
      <p class="up-hint">${agy ? '需要 Antigravity 项目访问权限。授权会请求 Google Cloud 的 cloud-platform 范围，用于查询项目和模型并执行推理。使用 Gemini API 密钥请另选 Gemini API 模板。' : '请在 OpenAI 页面完成登录。使用开发者密钥请选择 OpenAI API 模板。'}</p>
      <div class="row" id="up-login-actions"></div>
      ${
        agy
          ? `<details id="up-client" hidden><summary>设置 Google OAuth 客户端</summary>
        <p class="up-hint">仅使用你获准访问 Antigravity 的 Google 桌面应用客户端。此设置由网关上的 Agy 账号共用。也可在网关设置 PULSE_AGY_CLIENT_ID 与 PULSE_AGY_CLIENT_SECRET。</p>
        ${button('import', '导入 Google 桌面客户端 JSON', 'file-text')}
        <input type="file" id="up-import" accept=".json,application/json" hidden>
        <small id="up-import-status" role="status">仅在本机读取 ID 和密钥，不上传文件。点击保存后生效。</small>
        <div class="up-pair">${secret('客户端 ID', 'client_id', 'Client ID') + secret('客户端密钥', 'client_secret', 'Client secret')}</div>
        ${button('client', '保存客户端', 'save')}</details>`
          : ''
      }
      <div id="up-progress" hidden>
        <p class="up-hint" id="up-login-hint" role="status"></p>
        <details><summary>远程网关或未自动返回</summary>
          <p class="up-hint">可在浏览器所在电脑上打开 SSH 隧道，将回调转发到网关。把 user@server 换成你的 SSH 地址。</p>
          <code id="up-tunnel"></code>
          <p class="up-hint">若登录后浏览器显示本机无法连接，请复制地址栏中以 <span id="up-callback"></span> 开头的完整网址，仅在此处提交。</p>
          ${secret('回调网址', 'callback_url', '粘贴登录后的完整网址')}
          ${button('complete', '提交回调', 'arrow-right')}</details>
      </div>
      <p id="up-oauth-error" class="err" role="alert"></p>
    </div>`
  }
  function fields(t, p) {
    const current = p || t,
      isOAuth = oauth(t),
      bridge = t.auth === 'bridge',
      models = p ? currentModels(p) : isOAuth ? [] : usableModels(t.auth, t.models)
    // A bridge template describes an external service. Configure the HTTP
    // protocol spoken by that service, not its upstream subscription type.
    const modes = { openai: protocolTypes.openai, anthropic: protocolTypes.anthropic }
    const protocol = current.protocol === 'anthropic' ? 'anthropic' : 'openai'
    const legacy = p && !p.auth
    const available = legacy ? { '': '沿用原配置', ...authTypes } : authTypes
    const auth = legacy ? '' : Object.hasOwn(authTypes, current.auth) ? current.auth : 'bearer'
    return `<div class="up-body">
      <div class="row up-selected">${icon(t, p)}<b>${esc(t.label)}</b>
        ${t.docs?.startsWith('https://') ? `<a class="end" href="${esc(t.docs)}" target="_blank" rel="noreferrer">接入参考${I('external-link', 'tiny')}</a>` : ''}
      </div>
      ${
        location.protocol === 'http:' && !['127.0.0.1', 'localhost', '[::1]'].includes(location.hostname)
          ? '<p class="up-warning">当前管理台连接未加密。输入凭据或回调网址前，请先使用 HTTPS 或 SSH 隧道。</p>'
          : ''
      }
      ${t.description ? `<p class="up-hint">${esc(t.description)}</p>` : ''}
      ${bridge ? '<p class="up-warning">需要你已部署的外部兼容桥接服务。请输入桥接地址及该服务要求的凭据。</p>' : ''}
      ${input('上游名称', 'name', p?.name || makeName(t), '如 my-provider', 'required maxlength="64" pattern="[a-zA-Z0-9._\\-]+" title="使用英文字母、数字、点、短横线或下划线" autocomplete="off" ' + (p ? 'readonly' : ''))}
      ${
        isOAuth
          ? oauthForm(t)
          : `
        ${input('上游地址', 'base_url', current.base_url, t.id === 'azure' ? 'https://<resource>.openai.azure.com/openai/v1' : 'https://api.example.com/v1', 'required spellcheck="false"')}
        <p class="up-warning" id="up-origin" hidden>变更地址后原有凭据及高级配置将清除，请重新确认设置。</p>
        <div class="up-pair">${select('接口协议', 'protocol', modes, protocol) + select('认证方式', 'auth', available, auth)}</div>
        ${credentialsForm(t, p)}`
      }
      <div class="up-models">
        <div class="row"><label for="up-model-list">模型列表</label><span class="end"></span>
          ${p && !demo(p) ? button('test', '获取模型', 'refresh-cw', 'up-link') : ''}
          ${button('all', '全选', '', 'up-link') + button('reset', '清空', '', 'up-link')}</div>
        <div class="row up-sync"><label><input type="checkbox" name="auto_models" ${!p || p.auto_models ? 'checked' : ''}>自动同步模型</label>
          <small>手动修改列表会关闭同步。</small></div>
        <input id="up-model-list" name="models" value="${esc(models.join(', '))}" placeholder="模型 ID，用逗号分隔" autocomplete="off" spellcheck="false">
        <small id="up-model-info" role="status">${isOAuth ? '登录后可查看账号模型，也可手动填写模型 ID。' : '点选推荐模型或直接编辑，实际可用范围取决于上游。'}</small>
        <input id="up-model-filter" type="search" aria-label="筛选模型" placeholder="筛选模型 ID" hidden>
        <div id="up-model-options"></div>
      </div>
      <details class="up-extra"><summary>${I('sliders-horizontal', 'tiny')}高级设置</summary>
        ${isOAuth ? `<div class="addr">${esc(current.base_url || t.base_url)}</div>` : ''}
        ${input('会话请求头', 'session_header', current.session_header, '例如 x-session-id')}
        ${
          isOAuth
            ? ''
            : `<div class="up-pair">${
                input('默认转发路径', 'default_path', current.default_path, '跟随请求路径') +
                input('模型目录路径', 'models_upstream', current.models_upstream, '/v1/models')
              }</div>`
        }
        <label><input type="checkbox" name="http1_only" ${p?.http1_only ? 'checked' : ''}>仅通过 HTTP/1.1 连接上游</label>
      </details></div>
      <div class="up-footer"><div class="err" role="alert" id="up-error"></div>
      <div class="row">${button('close', '取消', '', 'btn')}<button type="submit" class="btn primary">${I('check', 'tiny')}保存并应用</button></div></div>`
  }

  // Ownership is scoped to the current editor. A late result for a previously
  // selected account cannot alter a new provider or close a replacement dialog.
  let editor
  function dispose() {
    if (!editor) return
    editor.end()
    editor = undefined
    modal.classList.remove('up-dialog', 'up-editing', 'up-browsing')
    modal.querySelector('.up-layout')?.remove()
  }
  function open(p, id = '', connect = false) {
    const browse = id === 'browse'
    let t = p ? saved(p) : find(id) || custom
    openDialog(
      p ? '编辑上游' : '添加上游',
      `<div class="up-layout">
      ${
        p
          ? ''
          : `<div class="up-sidebar">
        ${button('back', '返回配置', 'chevron-left', 'up-mobile btn')}
        <div class="up-search">${I('search', 'tiny')}<input type="search" id="up-find" aria-label="搜索模板" placeholder="搜索模板、模型或服务"></div>
        <button type="button" id="up-available" aria-pressed="false" hidden></button>
        <div id="up-options"></div></div>`
      }
      <div class="up-config">${p ? '' : button('browse', '更换模板', 'layers', 'up-mobile btn')}
        <form class="form" id="up-form" method="dialog" autocomplete="off"></form>
      </div></div>`,
    )
    modal.classList.add('up-dialog')
    modal.classList.toggle('up-editing', !!p)
    const layout = $('.up-layout'),
      form = $('#up-form'),
      search = $('#up-find')
    const detected = new Set()
    let only = false
    function renderOptions() {
      $('#up-options').innerHTML = picker(t, search.value, detected, only)
    }
    async function detect() {
      const variables = unique(catalog.map((x) => x.env)).filter((k) => /^PULSE_UP_[A-Z0-9_]+$/.test(k))
      const control = $('#up-available')
      try {
        const result = await api('providers/detect', { variables })
        if (!layout.isConnected || !Array.isArray(result.available)) return
        // Retain only public catalog names, never arbitrary response fields.
        for (const key of variables) if (result.available.includes(key)) detected.add(key)
      } catch {
        // Detection is optional. Manual input and all templates remain usable.
        return
      }
      if (!detected.size) return
      control.hidden = false
      control.innerHTML = I('filter', 'tiny') + '只看已检测的环境变量 · ' + detected.size
      control.onclick = () => {
        only = !only
        control.setAttribute('aria-pressed', String(only))
        renderOptions()
        $('#up-options').scrollTop = 0
      }
      renderOptions()
      if (detected.has(t.env)) editor?.suggestEnv()
    }
    function togglePicker(show) {
      modal.classList.toggle('up-browsing', show)
      if (show) search?.focus()
    }
    function show(next) {
      editor?.end()
      t = next
      form.innerHTML = fields(t, p)
      form.querySelector('.up-body').scrollTop = 0
      if (search) {
        const options = $('#up-options')
        if (!options.childElementCount) renderOptions()
        else
          for (const choice of options.querySelectorAll('[data-pick]'))
            choice.setAttribute('aria-pressed', String(choice.dataset.pick === t.id))
      }
      togglePicker(false)
      editor = manage(form, t, p)
      if (detected.has(t.env)) editor.suggestEnv()
    }
    show(t)
    if (search) {
      detect()
      search.oninput = renderOptions
      search.onkeydown = (e) => {
        if (e.key === 'Enter' && !e.isComposing) $('#up-options button')?.click()
      }
      if (browse) togglePicker(true)
    }
    layout.onclick = (e) => {
      const el = e.target.closest('button')
      if (!el || el.disabled) return
      if (el.dataset.pick) {
        if (el.dataset.pick !== t.id) show(find(el.dataset.pick))
        else togglePicker(false)
        form.elements.namedItem('name').focus()
      }
      if (el.dataset.up === 'browse') togglePicker(true)
      if (el.dataset.up === 'back') togglePicker(false)
    }
    if (connect && t.auth === 'openai') editor.start()
  }
  function manage(form, t, p) {
    const f = form.elements,
      name = f.namedItem('name'),
      save = form.querySelector('[type=submit]'),
      isOAuth = oauth(t)
    const control = (k) => form.querySelector(`[data-up="${k}"]`)
    let active = true,
      source = 'direct',
      editedCredential = false,
      autoEnv = false,
      configured,
      managed = false,
      flow,
      checkTimer,
      version = 0
    const internalOnly = t.auth === 'openai' && p?.models?.length === 1 && p.models[0] === 'codex-auto-review'
    let choices = isOAuth ? [] : unique([...(t.models || []), ...(t.hints || []), ...csv(f.models.value)])
    let editedModels = false,
      cachedModels = [],
      loginModels = [],
      requestId = 0
    const identity = () => ({ name: name.value, auth: t.auth })
    function validateName() {
      name.setCustomValidity(
        !p && providers().includes(name.value) ? '已存在同名上游，请更换名称或编辑已有上游。' : '',
      )
      return name.checkValidity()
    }
    function error(message) {
      if (active) $('#up-error').textContent = message
    }
    function manualCredential() {
      editedCredential = true
      autoEnv = false
    }
    function manualModels() {
      editedModels = true
      f.auto_models.checked = false
    }
    function syncMode() {
      const local = !isOAuth && f.base_url.value.trim().startsWith('demo://')
      f.auto_models.disabled = local
      form.querySelector('.up-sync').hidden = local
    }
    function suggestEnv() {
      if (!active || p || isOAuth || editedCredential || f.key_value.value || f.api_key.value || !t.env)
        return
      if (t.base_url && f.base_url.value.trim() !== t.base_url) return
      sourceMode('env')
      autoEnv = true
      $('#up-env-state').textContent = '网关已检测到此变量。保存时只引用名称，可切换为直接输入。'
    }
    function sourceMode(next) {
      source = next
      $('#up-credentials').hidden = f.auth.value === 'none'
      for (const el of form.querySelectorAll('[data-source]')) {
        el.hidden = el.dataset.source !== source
        control(el.dataset.source)?.setAttribute('aria-pressed', String(!el.hidden))
      }
      if (source === 'env' && !f.api_key.value) f.api_key.value = t.env || ''
    }
    const modelFilter = $('#up-model-filter')
    const matches = (m) => text(m).includes(text(modelFilter.value.trim()))
    function drawModels() {
      const selected = new Set(csv(f.models.value))
      modelFilter.hidden = choices.length <= 12
      control('all').textContent = modelFilter.value ? '全选匹配项' : '全选'
      $('#up-model-options').innerHTML = choices
        .map((m, i) =>
          !matches(m)
            ? ''
            : `<button type="button" data-model="${i}" aria-pressed="${selected.has(m)}">${I('check', 'tiny')}${esc(m)}</button>`,
        )
        .join('')
      control('all').hidden = !choices.length
      if (!choices.length && !isOAuth)
        $('#up-model-info').textContent = '用逗号分隔多个模型。留空时尝试从上游获取。'
    }
    function showModels(list, source, note = '') {
      choices = usableModels(t.auth, list)
      modelFilter.value = ''
      const fresh = source !== 'cache'
      let message = note || ''
      if (choices.length) {
        if (isOAuth) cachedModels = choices
        const title = source === 'cache' ? '账号缓存' : source === 'login' ? '授权返回' : '上游实时返回'
        message += title + ' · ' + choices.length + ' 个模型。'
        const syncLogin = source === 'login' && f.auto_models.checked
        if (!editedModels && (syncLogin || (!f.models.value.trim() && (!p || fresh)))) {
          f.models.value = choices.join(', ')
          message += '已填入草稿，请点击「保存并应用」使其生效。'
        } else if (internalOnly && !f.models.value.trim())
          message += '旧目录仅含内部条目。请刷新模型或手动填写。'
      } else {
        message += '暂无可用模型目录，请手动填写模型 ID。'
      }
      drawModels()
      $('#up-model-info').dataset.directory = choices.length ? source : 'empty'
      $('#up-model-info').textContent = message
    }
    async function test() {
      const el = control('test'),
        id = ++requestId
      el.disabled = true
      $('#up-model-info').dataset.directory = ''
      $('#up-model-info').textContent = '正在使用已保存的配置连接上游…'
      try {
        const r = await api('providers/test', { name: p.name })
        if (!active || requestId !== id) return
        if (!r.ok) throw Error(r.message || '暂时无法获取上游模型。')
        const elapsed = Number.isFinite(r.ms) ? Math.round(r.ms) + ' ms · ' : ''
        showModels(r.models, 'live', r.message || elapsed)
      } catch (e) {
        if (!active || requestId !== id) return
        const reason = '刷新未完成。' + e.message + ' '
        if (!isOAuth) {
          $('#up-model-info').dataset.directory = 'empty'
          $('#up-model-info').textContent = reason
          return
        }
        // The login service can have a valid cached catalog even when a
        // proxy disconnects while waiting for a live discovery request.
        let cache = cachedModels
        try {
          const profile = await api('oauth/status', identity())
          if (!active || requestId !== id) return
          if (profile.status === 'connected') cache = profile.models
          else {
            cachedModels = []
            oauthView(profile.status, profile.message)
            showModels([], 'cache', reason)
            return
          }
        } catch {
          // A connection failure can affect both calls. Keep the last catalog
          // from this editor session, but never call it a live result.
        }
        if (active && requestId === id) showModels(cache, 'cache', reason)
      } finally {
        if (active && requestId === id) el.disabled = false
      }
    }

    // Use only the server's flow handle for polling. Popup visibility is
    // unreliable with OAuth providers that isolate browsing contexts.
    function oauthView(status, message = '') {
      if (!active) return
      const connected = status === 'connected',
        pending = status === 'pending',
        loading = status === 'starting'
      if (!connected) loginModels = []
      const badge = $('#up-oauth-state')
      badge.className =
        'end badge ' + (connected ? 'live' : pending || loading ? 'demo' : status === 'failed' ? 'fail' : '')
      badge.textContent =
        {
          connected: '已连接',
          pending: '等待授权',
          starting: '正在打开',
          expired: '授权已过期',
          checking: '正在检查',
          cancelled: '已取消',
          failed: '登录失败',
          unavailable: '状态待确认',
          notStarted: '登录未启动',
          disconnected: '未连接',
        }[status] || '未连接'
      if (control('test')) {
        ++requestId
        control('test').disabled = !connected
      }
      if (!connected && isOAuth && !choices.length)
        $('#up-model-info').textContent = '登录后可查看账号模型，也可手动填写模型 ID。'
      name.readOnly = !!p || pending || loading || connected
      save.disabled = pending || loading || (!connected && !p)
      $('#up-progress').hidden = !pending
      const setup = $('#up-client')
      const checking = status === 'checking' || status === 'unavailable'
      if (setup)
        setup.hidden = managed || configured === undefined || connected || pending || loading || checking
      let actions = ''
      if (connected) {
        actions =
          button('unlink', '退出登录', 'log-out') +
          (p
            ? '<small>授权已生效，退出登录可清除。</small>'
            : '<small>授权已保存，仍需保存上游配置。退出登录可清除授权。</small>')
      } else if (pending || loading) {
        actions =
          (pending ? button('reopen', '重新打开', 'external-link') : '') + button('cancel', '取消登录')
      } else if (status !== 'checking') {
        if (status === 'unavailable' || (setup && configured === undefined)) {
          actions = button('checkStatus', '重新检查', 'refresh-cw', 'btn primary')
        } else if (setup && !configured) {
          if (managed) {
            badge.textContent = '环境变量未配齐'
            message =
              '请在网关环境中补齐 PULSE_AGY_CLIENT_ID 和 PULSE_AGY_CLIENT_SECRET，重启 Pulse 后重新检查。也可同时移除两项并重启，再从此处配置。'
            actions = button('checkStatus', '重新检查', 'refresh-cw', 'btn primary')
          } else {
            badge.textContent = '请先配置客户端'
            actions = button('setup', '配置 Google 登录', 'settings', 'btn primary')
          }
        } else {
          const loginText = t.auth === 'agy' ? '使用 Google 账号登录' : '使用 ChatGPT 登录'
          actions = button(
            'login',
            ['failed', 'cancelled', 'expired'].includes(status) ? '重新登录' : loginText,
            'external-link',
            'btn primary',
          )
        }
      }
      $('#up-login-actions').innerHTML = actions
      $('#up-oauth-error').textContent = message
    }
    async function profile() {
      const id = ++version
      if (!validateName()) {
        oauthView('disconnected')
        return
      }
      oauthView('checking')
      try {
        const r = await api('oauth/status', identity())
        if (!active || version !== id) return
        configured = r.configured
        managed = !!r.client_managed
        oauthView(r.status, r.status === 'connected' ? '' : r.message)
        if (r.status === 'connected') showModels(r.models, 'cache', r.message)
      } catch (e) {
        if (active && version === id) oauthView('unavailable', '暂时无法检查账号状态。' + e.message)
      }
    }
    function stop(attempt, cancel) {
      if (!attempt) return
      clearTimeout(attempt.timer)
      if (flow === attempt) flow = undefined
      // A navigated OAuth window no longer has an opener. Only a blank,
      // same-origin popup awaiting the start response belongs to this page.
      try {
        attempt.popup?.close()
      } catch {}
      if (cancel && attempt.id) api('oauth/cancel', { flow: attempt.id }).catch(() => {})
    }
    function popup() {
      let win
      try {
        win = window.open('about:blank', '_blank', 'popup,width=540,height=740')
        if (win) {
          win.opener = null
          win.sessionStorage.removeItem('admin')
        }
        return win
      } catch {
        win?.close()
        return null
      }
    }
    function navigatePopup(a) {
      let opened = false
      try {
        if (a.popup && !a.popup.closed) {
          a.popup.location.replace(a.url)
          a.popup = null
          opened = true
        }
      } catch {}
      $('#up-login-hint').textContent = opened
        ? '完成授权后这里会自动更新。请保持管理台开启。'
        : '浏览器未能打开登录页，请允许弹窗并点击「重新打开」。'
    }
    function handleResult(a, r) {
      if (!active || flow !== a) return true
      if (r.status === 'connected') {
        stop(a, false)
        oauthView('connected')
        showModels(r.models, 'login', r.message)
        loginModels = choices
        if (p) refresh(true).catch((e) => error(e.message))
        f.callback_url.value = ''
        return true
      }
      if (['failed', 'expired', 'cancelled'].includes(r.status)) {
        stop(a, false)
        oauthView(r.status, r.message || '本次授权未完成，请重新登录。')
        return true
      }
      return false
    }
    async function poll(a) {
      if (!active || flow !== a || !a.id || a.polling || a.completing) return
      clearTimeout(a.timer)
      if (Date.now() >= a.until) {
        stop(a, true)
        oauthView('expired', '授权已超时，请重新登录。')
        return
      }
      a.polling = true
      try {
        const r = await api('oauth/status', { flow: a.id })
        if (handleResult(a, r)) return
        if (a.offline) $('#up-oauth-error').textContent = ''
        a.offline = false
      } catch (e) {
        if (!active || flow !== a) return
        a.offline = true
        $('#up-oauth-error').textContent = '未能查询授权结果，正在重试。' + e.message
      } finally {
        a.polling = false
      }
      if (active && flow === a) a.timer = setTimeout(() => poll(a), 1600)
    }
    async function start() {
      if (!active || flow || !isOAuth) return
      if (!validateName()) {
        name.reportValidity()
        return
      }
      clearTimeout(checkTimer)
      ++version
      const a = (flow = {})
      oauthView('starting')
      try {
        a.popup = popup()
        const r = await api('oauth/start', identity())
        a.id = r.flow
        if (!active || flow !== a) {
          stop(a, true)
          return
        }
        const url = new URL(r.url),
          callback = new URL(r.callback)
        const authHost = t.auth === 'agy' ? 'accounts.google.com' : 'auth.openai.com'
        if (
          !a.id ||
          url.protocol !== 'https:' ||
          url.hostname !== authHost ||
          callback.protocol !== 'http:' ||
          !['localhost', '127.0.0.1'].includes(callback.hostname) ||
          !callback.port
        )
          throw Error('授权服务返回的登录地址无效。')
        a.url = url.href
        a.callback = callback
        a.until = Date.now() + (r.expires_in || 600) * 1000
        $('#up-tunnel').textContent = `ssh -N -L ${callback.port}:127.0.0.1:${callback.port} user@server`
        $('#up-callback').textContent = callback.origin + callback.pathname
        oauthView('pending')
        navigatePopup(a)
        a.timer = setTimeout(() => poll(a), 1000)
      } catch (e) {
        if (!active || flow !== a) return
        stop(a, true)
        oauthView('notStarted', e.message)
      }
    }
    async function complete() {
      const a = flow
      if (!a || a.completing) return
      const value = f.callback_url.value.trim()
      let url
      try {
        url = new URL(value)
      } catch {}
      if (!url || url.origin !== a.callback.origin || url.pathname !== a.callback.pathname || !url.search) {
        $('#up-oauth-error').textContent = '请粘贴包含查询参数的完整回调网址。'
        return
      }
      a.completing = true
      $('#up-oauth-error').textContent = ''
      const el = control('complete')
      el.disabled = true
      f.callback_url.value = ''
      try {
        const r = await api('oauth/complete', { flow: a.id, url: value })
        if (handleResult(a, r)) return
      } catch (e) {
        if (active && flow === a) $('#up-oauth-error').textContent = e.message
      } finally {
        a.completing = false
        el.disabled = false
        if (active && flow === a) {
          clearTimeout(a.timer)
          a.timer = setTimeout(() => poll(a), 1600)
        }
      }
    }
    async function unlink() {
      if (!confirm('退出此账号并清除网关保存的授权？使用此账号的请求将中断。')) return
      await api('oauth/logout', identity())
      if (active) {
        cachedModels = []
        choices = []
        drawModels()
        $('#up-model-info').textContent = '已退出登录。请重新登录后查询模型。'
        oauthView('disconnected')
      }
      await refresh(true)
    }
    async function importClient(e) {
      const file = e.target.files[0]
      e.target.value = ''
      if (!file) return
      const status = $('#up-import-status')
      if (file.size > 65536) {
        status.textContent = '请选择不超过 64 KiB 的 Google 桌面客户端 JSON。'
        return
      }
      let client
      try {
        client = JSON.parse(await file.text())?.installed
      } catch {
        // Never show parser errors that could contain parts of a secret.
      }
      if (!active) return
      const keys = ['client_id', 'client_secret']
      if (!keys.every((k) => typeof client?.[k] === 'string' && client[k].trim())) {
        status.textContent = '无法读取桌面客户端信息。请选择包含 installed 字段的 JSON 文件。'
        return
      }
      if (keys.some((k) => f[k].value.trim() && f[k].value.trim() !== client[k].trim())) {
        status.textContent = '当前填写的信息与文件不匹配。请先清空已有内容。'
        return
      }
      for (const key of keys) if (!f[key].value.trim()) f[key].value = client[key].trim()
      status.textContent = '已在本机填入 ID 和密钥。点击「保存客户端」后生效。'
    }
    async function configure() {
      const client_id = f.client_id.value.trim(),
        client_secret = f.client_secret.value.trim()
      if (!client_id || !client_secret) throw Error('请填写 Google 桌面客户端 ID 和密钥。')
      if (configured && !confirm('更换共用的 Google 客户端可能需要所有 Agy 账号重新登录。继续更换？')) return
      const el = control('client'),
        idField = f.client_id,
        secretField = f.client_secret
      el.disabled = true
      try {
        await api('oauth/client', { auth: 'agy', client_id, client_secret })
        if (active) {
          configured = true
          $('#up-client').open = false
          $('#up-import-status').textContent = '已保存应用设置，需要更换时请重新填写。'
          await profile()
        }
      } finally {
        idField.value = secretField.value = ''
        el.disabled = false
      }
    }

    async function submit(e) {
      e.preventDefault()
      error('')
      if (save.disabled || !validateName()) {
        name.reportValidity()
        return
      }
      const payload = {
        action: 'provider',
        name: name.value,
        template: t.id,
        base_url: isOAuth ? t.base_url : f.base_url.value.trim(),
        auth: isOAuth ? t.auth : f.auth.value,
        protocol: isOAuth ? t.protocol : f.protocol.value,
        models: unique(csv(f.models.value)),
        auto_models: !f.auto_models.disabled && f.auto_models.checked,
        http1_only: f.http1_only.checked,
      }
      if (t.auth === 'openai' && payload.models.includes('codex-auto-review')) {
        error('codex-auto-review 是内部条目，请改用可调用的模型 ID。')
        return
      }
      // Explicit bearer would override a legacy auth_header / auth_prefix.
      if (!payload.auth) delete payload.auth
      if (p && !p.protocol && payload.protocol === 'openai') delete payload.protocol
      if (p && !p.template) delete payload.template
      if (p && p.http1_only == null && !payload.http1_only) delete payload.http1_only
      for (const k of ['session_header', 'default_path', 'models_upstream']) {
        if (f[k] && (f[k].value.trim() || p?.[k])) payload[k] = f[k].value.trim()
      }
      if (!isOAuth) {
        if (!payload.base_url) {
          error('请填写上游地址。')
          return
        }
        if (source === 'clear' || payload.auth === 'none') payload.api_key = ''
        else if (source === 'env') {
          const key = f.api_key.value.trim().replace(/^env:/, '')
          if (!/^PULSE_UP_[A-Za-z0-9_]+$/.test(key)) {
            error('环境变量名须以 PULSE_UP_ 开头。')
            return
          }
          payload.api_key = 'env:' + key
        } else if (f.key_value.value.trim()) payload.key_value = f.key_value.value.trim()
      }
      save.disabled = true
      try {
        const updated = await api('edit', payload)
        window.pulseInvalidate?.(payload.name)
        if (active) modal.close()
        await refresh(true)
        toast(updated.warning || '上游配置已保存并生效')
        // Only a successful login in this editor supplies a fresh catalog.
        const fromLogin =
          loginModels.length > 0 &&
          loginModels.length === payload.models.length &&
          loginModels.every((id, i) => id === payload.models[i])
        if (payload.auto_models && !fromLogin)
          void window.pulseDiscover?.(payload.name, { force: true })
      } catch (e) {
        if (active) error(e.message)
        else toast(e.message)
      } finally {
        save.disabled = false
      }
    }
    function onFocus() {
      if (flow) poll(flow)
    }
    const actions = {
      close: () => modal.close(),
      direct: () => sourceMode('direct'),
      env: () => sourceMode('env'),
      clear: () => sourceMode('clear'),
      all: () => {
        f.models.value = unique([...csv(f.models.value), ...choices.filter(matches)]).join(', ')
        drawModels()
      },
      reset: () => {
        f.models.value = ''
        drawModels()
      },
      import: () => $('#up-import').click(),
      setup: () => {
        $('#up-client').open = true
        control('import').focus()
      },
      client: configure,
      login: start,
      checkStatus: profile,
      unlink,
      complete,
      test,
      cancel: () => {
        stop(flow, true)
        f.callback_url.value = ''
        oauthView('cancelled')
      },
      reopen: () => {
        window.open(flow.url, '_blank', 'noopener,noreferrer')
      },
    }
    form.onsubmit = submit
    if (t.auth === 'agy') $('#up-import').onchange = importClient
    if (isOAuth) {
      for (const [field, action] of [
        [f.callback_url, 'complete'],
        [f.client_secret, 'client'],
      ]) {
        if (field)
          field.onkeydown = (e) => {
            if (e.key === 'Enter' && !e.isComposing) {
              e.preventDefault()
              control(action).click()
            }
          }
      }
    }
    form.onclick = async (e) => {
      const el = e.target.closest('button')
      if (!el || el.disabled) return
      error('')
      if (el.dataset.model !== undefined || ['all', 'reset'].includes(el.dataset.up)) manualModels()
      if (el.dataset.model !== undefined) {
        const selected = new Set(csv(f.models.value)),
          model = choices[+el.dataset.model]
        if (selected.has(model)) selected.delete(model)
        else selected.add(model)
        f.models.value = [...selected].join(', ')
        el.setAttribute('aria-pressed', String(selected.has(model)))
      }
      if (el.dataset.up) {
        if (['env', 'direct', 'clear'].includes(el.dataset.up)) manualCredential()
        try {
          await actions[el.dataset.up]()
        } catch (err) {
          error(err.message)
        }
      }
    }
    f.models.oninput = () => {
      manualModels()
      drawModels()
    }
    modelFilter.oninput = drawModels
    modelFilter.onkeydown = (e) => {
      if (e.key === 'Enter') e.preventDefault()
    }
    syncMode()
    drawModels()
    name.oninput = () => {
      validateName()
      if (isOAuth) {
        ++version
        clearTimeout(checkTimer)
        oauthView('checking')
        checkTimer = setTimeout(profile, 350)
      }
    }
    if (isOAuth) {
      window.addEventListener('focus', onFocus)
      profile()
    } else {
      sourceMode('direct')
      f.key_value.oninput = manualCredential
      f.api_key.oninput = () => {
        manualCredential()
        $('#up-env-state').textContent = '保存时只引用变量名。请确保网关环境已设置此变量。'
      }
      f.auth.onchange = () => {
        manualCredential()
        sourceMode(source)
      }
      f.base_url.oninput = () => {
        syncMode()
        // Do not automatically map a detected secret to a different origin.
        if (autoEnv && t.base_url && t.base_url !== f.base_url.value.trim()) {
          manualCredential()
          f.api_key.value = ''
          sourceMode('direct')
        }
        const same = !p || p.base_url === f.base_url.value.trim()
        $('#up-origin').hidden = same
        const legacy = f.auth.querySelector('option[value=""]')
        if (legacy) legacy.textContent = same ? '沿用原配置' : '默认 Bearer'
      }
    }
    return {
      start,
      suggestEnv,
      end() {
        active = false
        ++version
        stop(flow, true)
        clearTimeout(checkTimer)
        window.removeEventListener('focus', onFocus)
        form.onclick = form.onsubmit = null
      },
    }
  }
  return { list, bind, open, dispose }
})()
