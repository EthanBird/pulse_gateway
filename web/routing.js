'use strict'

// Model catalogs are loaded only on demand, never in the inference path.
// The backend owns routing and persistence. This cache holds public hints.
const routeUI = (() => {
  const cache = new Map(),
    waiting = []
  let running = 0,
    nextProbe,
    pageUpdate
  const enabled = () => cfg.providers.filter((p) => !p.disabled)
  const provider = (name) => cfg.providers.find((p) => p.name === name)
  const signature = (p) =>
    JSON.stringify([
      p.base_url,
      p.template,
      p.auth,
      p.models_upstream,
      p.oauth_status,
      p.auto_models,
      p.has_key,
    ])
  function record(p) {
    let rec = cache.get(p.name)
    if (!rec || rec.signature !== signature(p)) {
      rec = { signature: signature(p), details: new Map(), at: 0 }
      cache.set(p.name, rec)
    }
    return rec
  }
  const eligible = (p) =>
    p &&
    !p.disabled &&
    !p.base_url.startsWith('demo://') &&
    (!p.oauth_status || p.oauth_status === 'connected')
  const models = (p) => (Array.isArray(p?.models) ? p.models : [])
  const known = (p) =>
    [...new Set([...models(p), ...(record(p).ids || [])])].filter(
      (id) => id && !(p.auth === 'openai' && id === 'codex-auto-review'),
    )
  let frame = 0
  const update = () => {
    if (frame) return
    frame = requestAnimationFrame(() => {
      frame = 0
      pageUpdate?.()
      suggest()
      document.dispatchEvent(new Event('pulse:models'))
    })
  }
  function pump() {
    while (running < 3 && waiting.length) {
      running++
      waiting
        .shift()()
        .finally(() => {
          running--
          pump()
        })
    }
  }
  function discover(name, { force = false } = {}) {
    const p = provider(name)
    if (!eligible(p)) return
    const rec = record(p)
    if (rec.pending) return rec.pending
    if (!force && Date.now() - rec.at < (rec.error ? 30000 : 300000)) return
    const current = () => eligible(provider(name)) && record(provider(name)) === rec
    rec.pending = new Promise((done) => {
      waiting.push(async () => {
        try {
          if (!current()) return
          const result = await api(p.auto_models ? 'providers/sync' : 'providers/test', { name })
          if (!current()) return
          rec.details = new Map((result.details || []).map((d) => [d.id, d]))
          rec.ids = result.models
          rec.error = result.truncated ? '目录过大，已截取前 4096 项' : ''
          if (p.auto_models) {
            provider(name).models = rec.ids
            if (result.changed && active === 'providers')
              await refresh(false).catch(() => toast('模型已同步，请刷新查看最新状态。'))
          }
        } catch (e) {
          rec.error = e.message
          if (force && active === 'providers' && current())
            toast(name + ' 同步失败，已保留原模型。' + e.message)
        } finally {
          rec.pending = null
          rec.at = Date.now()
          done()
          if (current()) update()
        }
      })
    })
    pump()
    return rec.pending
  }
  function discoverAll(force = false, name = '') {
    for (const key of cache.keys()) if (!provider(key)) cache.delete(key)
    for (const p of enabled()) if (!name || p.name === name) discover(p.name, { force })
    pageUpdate?.()
  }
  window.pulseDiscover = discover
  window.pulseModels = models
  window.pulseInvalidate = (name) => cache.delete(name)
  window.pulseDebug = (name, model = '') => {
    nextProbe = { provider: name, model }
    location.hash = 'play'
  }
  async function copyText(value) {
    try {
      await navigator.clipboard.writeText(value)
      toast('已复制')
    } catch {
      toast('浏览器未允许复制，请手动选择文本。')
    }
  }

  function empty() {
    return '<section class="card pad rt-empty"><h2>还没有可用上游</h2><p>添加或启用上游后，即可发现模型、设置路由和发送调试请求。</p><a class="btn primary" href="#providers">管理上游</a></section>'
  }

  function library() {
    return `<section id="library" class="card pad">
      <div class="rt-tools"><h2>上游模型 <span id="rt-count"></span></h2>
        <input type="search" id="rt-search" placeholder="搜索模型或上游" aria-label="搜索模型或上游">
        <select id="rt-provider" aria-label="筛选上游"><option value="">全部上游</option>${opts(enabled().map((p) => p.name))}</select>
        <button type="button" class="btn" id="rt-refresh">${I('refresh-cw')}重新检测</button>
      </div>
      <p id="rt-status" role="status"></p><div id="rt-errors"></div>
      <div id="rt-list"></div></section>`
  }
  function bindLibrary() {
    const library = $('#library'),
      search = $('#rt-search'),
      lane = $('#rt-provider'),
      list = $('#rt-list'),
      reload = $('#rt-refresh')
    let limit = 60,
      results = []
    function paint() {
      if (!library.isConnected) return
      const term = search.value.trim().toLowerCase(),
        errors = []
      const all = enabled().filter((p) => !lane.value || p.name === lane.value)
      let busy = 0,
        manual = 0
      results = []
      for (const p of all) {
        const rec = record(p),
          saved = new Set(models(p))
        if (rec.pending) busy++
        if (rec.error) errors.push(p.name + ' · ' + rec.error)
        if (p.oauth_status && p.oauth_status !== 'connected') errors.push(p.name + ' · 请先登录上游账号')
        for (const id of known(p)) {
          if (term && !(id + ' ' + p.name).toLowerCase().includes(term)) continue
          if (!saved.has(id)) manual++
          results.push({ p, id, saved: saved.has(id), type: rec.details.get(id)?.type })
        }
      }
      $('#rt-count').textContent = results.length
      reload.disabled = busy > 0 || !all.some(eligible)
      $('#rt-status').textContent = busy
        ? '正在检测 ' + busy + ' 个上游…'
        : manual
          ? '其中 ' + manual + ' 个仅供选择。可添加别名，或在上游管理开启自动同步。'
          : '按模型 ID 自动路由。多个上游提供同名模型时优先匹配默认上游，否则请指定上游。'
      $('#rt-errors').textContent = errors.length ? '保留已有模型。' + errors.join(' · ') : ''
      list.innerHTML =
        results
          .slice(0, limit)
          .map(
            ({ p, id, saved, type }, i) =>
              `<div class="rt-entry">
          <div><strong title="${esc(id)}">${esc(id)}</strong><small title="${esc(p.name)}">${esc(p.name)}${saved ? '' : ' · 未同步'}${type && type !== 'chat' ? ' · ' + esc(type) : ''}</small></div>
          <button class="tool" type="button" data-copy="${i}" title="复制模型 ID" aria-label="复制 ${esc(id)}">${I('copy')}</button>
          <button class="tool" type="button" data-alias="${i}" title="添加别名" aria-label="为 ${esc(id)} 添加别名">${I('plus')}</button>
          ${!type || type === 'chat' ? `<button class="tool rt-play" type="button" data-debug="${i}" title="指定此上游调试" aria-label="调试 ${esc(id)}">${I('play')}</button>` : ''}
        </div>`,
          )
          .join('') ||
        '<small>' +
          (busy
            ? '正在读取模型…'
            : term
              ? '没有匹配的模型'
              : '暂无模型，可在上游管理中手动填写或开启自动同步。') +
          '</small>'
      if (results.length > limit)
        list.insertAdjacentHTML('beforeend', '<button type="button" data-more class="btn">显示更多</button>')
    }
    list.onclick = (e) => {
      const b = e.target.closest('button')
      if (!b) return
      if (b.hasAttribute('data-more')) {
        limit += 60
        paint()
        return
      }
      const { p, id } = results[Number(b.dataset.alias ?? b.dataset.debug ?? b.dataset.copy)]
      if (b.hasAttribute('data-alias')) alias('', p.name, id)
      else if (b.hasAttribute('data-copy')) copyText(id)
      else window.pulseDebug(p.name, id)
    }
    search.oninput = lane.onchange = () => {
      limit = 60
      list.scrollTop = 0
      paint()
    }
    reload.onclick = () => discoverAll(true, lane.value)
    $('#ruleset').onchange = suggest
    $('#ruleset').onfocusin = suggest
    pageUpdate = paint
    suggest()
    discoverAll()
  }

  function suggest() {
    const hints = (name) => {
      const p = provider(name)
      return p ? opts(known(p).slice(0, 4096)) : ''
    }
    if (modal.open && $('#alias-models'))
      $('#alias-models').innerHTML = hints(modal.querySelector('[name=provider]').value)
    const rules = $('#ruleset')
    if (!rules) return
    let list = $('#rule-models')
    if (!list) {
      list = document.createElement('datalist')
      list.id = 'rule-models'
      rules.after(list)
    }
    // All rows share one list, populated only for the focused rule.
    for (const row of $$('.rule')) {
      const input = row.querySelector('input')
      input.setAttribute('list', list.id)
      if (row.contains(document.activeElement)) list.innerHTML = hints(row.querySelector('select').value)
    }
  }
  function alias(name = '', lane = '', id = '') {
    const a = cfg.model_aliases?.[name]
    openDialog(
      '模型别名',
      form(
        input('对外名称', 'name', name, 'fast', 'required ' + (name ? 'readonly' : '')) +
          '<label>目标上游<select name="provider">' +
          opts(providers(), lane || a?.provider || cfg.default_provider) +
          '</select></label>' +
          input(
            '实际上游模型',
            'model',
            id || a?.model,
            '选择模型或输入 ID',
            'required list="alias-models"',
          ) +
          '<datalist id="alias-models"></datalist>' +
          (a?.peak ? '<small>保存将覆盖现有分时策略。</small>' : ''),
      ),
      (b) => edit({ ...b, action: 'alias' }),
    )
    modal.querySelector('[name=provider]').onchange = suggest
    suggest()
  }

  function play() {
    if (!enabled().length) return empty()
    const pending = nextProbe
    nextProbe = null
    return `<div class="grid play"><section class="card pad"><h2>构造请求</h2>
      <form class="form" id="probe">
        <div class="rt-pair">
          <label>上游<select name="provider"><option value="">自动路由</option>${opts(
            enabled().map((p) => p.name),
            pending?.provider,
          )}</select></label>
          <label>模型 ID<input list="models" name="model" value="${esc(pending?.model)}" placeholder="输入或选择模型" required autocomplete="off"><datalist id="models"></datalist></label>
        </div>
        <div id="rt-target" role="status"></div>
        <label>推理强度<select name="effort" disabled><option value="">跟随模型默认</option></select></label>
        <small id="rt-note"></small>
        <label>用户消息<textarea name="text" required rows="6">你好，请简短介绍自己。</textarea></label>
        <small>使用管理员身份发送聊天请求。真实上游可能产生费用。按 Ctrl / ⌘ + Enter 发送。</small>
        <button type="submit" class="btn primary">${I('send')}发送请求</button>
      </form></section>
      <section class="card pad"><div class="rt-response"><h2>响应</h2><small class="mono" id="elapsed"></small>
      <button type="button" class="btn end" id="rt-format" hidden>查看回答</button>
      <button type="button" class="tool" id="rt-copy" title="复制当前内容" aria-label="复制当前内容" hidden>${I('copy')}</button></div><pre id="result" aria-live="polite">等待请求…</pre></section></div>`
  }
  function bindPlay() {
    const el = $('#probe'),
      { model, provider: lane, effort, text } = el.elements,
      target = $('#rt-target'),
      note = $('#rt-note'),
      send = el.querySelector('[type=submit]'),
      out = $('#result'),
      elapsed = $('#elapsed')
    const format = $('#rt-format'),
      copy = $('#rt-copy')
    copy.onclick = () => copyText(out.textContent)
    function response(result) {
      const raw = JSON.stringify(result, null, 2)
      const answer = result.choices?.[0]?.message?.content
      const tokens = result.usage?.total_tokens
      if (Number.isFinite(tokens)) elapsed.textContent += ' · ' + fmt(tokens) + ' tokens'
      out.textContent = raw
      copy.hidden = false
      format.hidden = typeof answer !== 'string' || !answer
      let showRaw = true
      format.textContent = '查看回答'
      format.onclick = () => {
        showRaw = !showRaw
        out.textContent = showRaw ? raw : answer
        format.textContent = showRaw ? '查看回答' : '查看 JSON'
      }
    }
    let timer,
      serial = 0,
      last = '',
      touched = false,
      busy = false
    const params = () => ({ model: model.value.trim(), provider: lane.value })
    function suggestions() {
      const sources = enabled().filter((p) => !lane.value || p.name === lane.value)
      const ids = new Set(lane.value ? [] : Object.keys(cfg.model_aliases || {}))
      for (const p of sources) {
        const details = record(p).details
        for (const id of lane.value ? known(p) : models(p)) {
          if ((details.get(id)?.type || 'chat') === 'chat') ids.add(id)
        }
      }
      $('#models').innerHTML = opts([...ids].slice(0, 4096))
      if (!model.value && !touched) model.value = ids.values().next().value || ''
    }
    function profile(p, id, meta) {
      const info = PulseReasoning.profile(p, id, meta)
      const key = p ? JSON.stringify([p.name, id]) : ''
      const keep = key === last ? effort.value : ''
      last = key
      effort.innerHTML =
        '<option value="">跟随模型默认</option>' +
        info.options.map((o) => `<option value="${esc(o.value)}">${esc(o.label)}</option>`).join('')
      if (info.options.some((o) => o.value === keep)) effort.value = keep
      effort.disabled = !info.options.length
      note.textContent = info.note
    }
    async function preview() {
      clearTimeout(timer)
      const n = ++serial,
        data = params()
      if (!data.model) {
        profile(null, '')
        target.textContent = '请选择模型或输入模型 ID'
        return
      }
      try {
        const route = await api('resolve', data)
        if (n !== serial || !el.isConnected) return
        const p = provider(route.provider)
        if (!p) throw new Error('上游已变化，请刷新后重试。')
        const rec = record(p),
          meta = rec.details.get(route.model)
        profile(p, route.model, meta)
        if (meta && meta.type !== 'chat') throw new Error('此模型不支持聊天调试，请选择聊天模型。')
        target.classList.remove('negative')
        target.textContent =
          p.name +
          '  →  ' +
          route.model +
          (rec.pending ? ' · 检测中' : rec.error ? ' · 目录获取失败，使用已有信息' : '')
        return { p, meta, route, data }
      } catch (e) {
        if (n !== serial || !el.isConnected) return
        profile(null, '')
        target.classList.add('negative')
        target.textContent = e.message
      }
    }
    model.oninput = () => {
      touched = true
      ++serial
      clearTimeout(timer)
      profile(null, '')
      target.textContent = '正在匹配上游…'
      timer = setTimeout(preview, 140)
    }
    lane.onchange = () => {
      touched = false
      model.value = ''
      last = ''
      discoverAll(false, lane.value)
    }
    model.onfocus = () => model.select()
    text.onkeydown = (e) => {
      if ((e.ctrlKey || e.metaKey) && e.key === 'Enter' && !e.isComposing && !e.repeat) {
        e.preventDefault()
        if (!busy) el.requestSubmit()
      }
    }
    el.onsubmit = async (e) => {
      e.preventDefault()
      if (busy) return
      busy = send.disabled = true
      const previous = last,
        chosen = effort.value,
        before = params(),
        message = text.value
      try {
        // Explicit routes only depend on one catalog. For automatic ID
        // matching, a late result could change the destination or collide.
        let resolved = await preview()
        if (!resolved) return
        const fixed =
          before.provider ||
          Object.hasOwn(cfg.model_aliases || {}, before.model) ||
          enabled().some((p) => before.model.startsWith(p.name + '/')) ||
          cfg.model_routes?.some((rule) => before.model.startsWith(rule.match))
        const pending = enabled()
          .filter((p) => p.name === resolved.p.name || (!fixed && p.auto_models))
          .map((p) => record(p).pending)
          .filter(Boolean)
        if (pending.length) {
          target.textContent = '正在等待模型同步完成…'
          let timeout
          try {
            await Promise.race([
              Promise.all(pending),
              new Promise((_, fail) => {
                timeout = setTimeout(
                  () => fail(new Error('模型目录仍在同步。请稍后重试，或指定目标上游。')),
                  6000,
                )
              }),
            ])
          } finally {
            clearTimeout(timeout)
          }
          if (!el.isConnected) return
          resolved = await preview()
          if (!resolved) return
        }
        const { p, meta, route, data } = resolved
        if (
          message !== text.value ||
          before.model !== data.model ||
          before.provider !== data.provider ||
          (previous && previous !== last) ||
          chosen !== effort.value
        )
          throw new Error('消息、路由或推理选项已变化，请核对后重新发送。')
        const body = PulseReasoning.apply(
          {
            model: data.model,
            messages: [{ role: 'user', content: message }],
            stream: false,
          },
          p,
          route.model,
          chosen,
          meta,
        )
        const started = performance.now()
        elapsed.textContent = ''
        format.hidden = copy.hidden = true
        out.textContent = '请求中…'
        const result = await api(
          'probe',
          body,
          data.provider ? { 'X-Pulse-Probe-Provider': data.provider } : {},
        )
        elapsed.textContent = (performance.now() - started).toFixed(1) + ' ms'
        response(result)
        await refresh(false).catch(() => toast('请求已完成，统计稍后刷新。'))
      } catch (e) {
        format.hidden = copy.hidden = true
        out.textContent = e.message
      } finally {
        busy = send.disabled = false
      }
    }
    pageUpdate = () => {
      if (!el.isConnected) return
      suggestions()
      if (!busy) preview()
    }
    discoverAll(false, lane.value)
  }

  function dispose() {
    pageUpdate = null
  }
  return { library, bindLibrary, play, bindPlay, alias, suggest, empty, dispose }
})()
