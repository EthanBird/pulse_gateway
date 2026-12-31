'use strict'
const $ = (s) => document.querySelector(s),
  $$ = (s) => Array.from(document.querySelectorAll(s))
const esc = (x) =>
  String(x ?? '').replace(
    /[&<>"']/g,
    (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c],
  )
const I = (name, cls = '') =>
  '<svg class="ico ' +
  cls +
  '" fill="none" stroke="currentColor" viewBox="0 0 24 24" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true">' +
  (glyphs[name] || glyphs.box) +
  '</svg>'
const btn = (act, label, icon, cls = 'btn') =>
  '<button class="' + cls + '" data-act="' + esc(act) + '">' + (icon ? I(icon) : '') + label + '</button>'
const tool = (act, name, icon) =>
  '<button class="tool" title="' +
  esc(name) +
  '" aria-label="' +
  esc(name) +
  '" data-act="' +
  esc(act) +
  '">' +
  I(icon) +
  '</button>'
const colors = ['#51ebc1', '#709fff', '#b18cff', '#f8b960', '#fa8ca6', '#7bdaf4']
const pages = {
  home: ['layout-dashboard', '网关概览'],
  logs: ['scroll-text', '请求日志'],
  providers: ['server', '上游管理'],
  routes: ['route', '模型路由'],
  keys: ['key-round', '访问密钥'],
  play: ['square-terminal', '请求调试'],
  settings: ['settings', '网关设置'],
}
const logo = (name, provider) => {
  const label = String(name).trim().toLowerCase()
  // A provider name is user-defined. Prefer its saved template and recognize
  // older OpenCode configurations that only stored the Zen / Go endpoint.
  const openCode = (v) => /^opencode(?:[. _-]*(?:go|zen))?(?:[-_.]\d+)?$/i.test(v || '')
  const isOpenCode =
    openCode(provider?.template) ||
    openCode(label) ||
    /^https:\/\/opencode\.ai\/zen(?:\/go)?(?:\/v1)?\/?$/i.test(provider?.base_url || '')
  const key = isOpenCode
    ? 'opencode'
    : {
        openai: 'openai',
        anthropic: 'claude-color',
        claude: 'claude-color',
        'claude code': 'claude-color',
        deepseek: 'deepseek-color',
        gemini: 'gemini-color',
      }[label]
  return key
    ? '<img class="provider-icon" alt="" src="/icons/' + key + '.svg">'
    : I(name === 'API Client' ? 'braces' : 'box', 'provider-icon')
}
let state,
  cfg,
  wasm,
  inPtr,
  outPtr,
  active = 'home',
  sample = true,
  chart = '请求量',
  period = 3600000,
  paused = false,
  raf,
  animTime = 0,
  lastT = 0,
  filter = '',
  search = '',
  toastKey,
  token = sessionStorage.getItem('admin') || '',
  samples = [],
  spanEnd = 0,
  shown = [],
  refreshId = 0
let totals = [0, 0, 0, 0]
let samplesOn = () =>
  sample && cfg?.demo && cfg.providers.every((p) => p.base_url.startsWith('demo://')) && cfg.stats
const fmt = (n) => Math.round(n).toLocaleString('en-US')
const clock = (ms) => new Date(ms).toTimeString().slice(0, 8)
const short = (n) =>
  n >= 1e6 ? (n / 1e6).toFixed(2) + 'M' : n >= 1000 ? (n / 1000).toFixed(1) + 'K' : fmt(n)
const modal = $('#dialog')
function toast(s) {
  clearTimeout(toastKey)
  $('#toast').textContent = s
  $('#toast').style.display = 'block'
  toastKey = setTimeout(() => ($('#toast').style.display = 'none'), 2800)
}
// Only read-only queries can be replayed after a broken connection. In
// particular, never duplicate a login, credential update or inference call.
const queries = new Set(['state', 'providers/detect', 'providers/test', 'oauth/status'])
async function api(path, body) {
  const query = queries.has(path)
  const options = {
    method: body ? 'POST' : 'GET',
    headers: { 'X-Pulse-UI': '1', 'X-Pulse-Admin': token, 'Content-Type': 'application/json' },
    body: body ? JSON.stringify(body) : null,
    cache: 'no-store',
    redirect: 'error',
  }
  for (let attempt = 0; ; attempt++) {
    let r, j
    try {
      r = await fetch('/admin/' + path, options)
      j = await r.json()
    } catch (e) {
      // A proxy may send an HTML error page instead of the gateway JSON.
      if (!r || r.ok) {
        if (query && !attempt) {
          await new Promise((resolve) => setTimeout(resolve, 180))
          continue
        }
        if (e instanceof SyntaxError)
          throw new Error('Pulse 返回的内容格式异常，请检查管理台地址和反向代理设置。')
        throw new Error(
          query
            ? '与 Pulse 的连接中断，重试后仍未收到完整响应。请确认网关和网络连接。'
            : '与 Pulse 的连接中断，操作结果尚未确认。请刷新状态后再试。',
        )
      }
    }
    if (!r.ok) {
      if (r.status === 401) login()
      const message = j?.error?.message || 'Pulse 管理接口返回 HTTP ' + r.status
      throw Object.assign(new Error(message), { status: r.status, code: j?.error?.code })
    }
    if (!j || typeof j !== 'object') throw new Error('Pulse 返回了无效的管理数据，请刷新后重试。')
    return j
  }
}
modal.addEventListener('close', () => {
  if (!modal.open) providerUI.dispose()
})
function openDialog(title, body, submit) {
  providerUI.dispose()
  modal.innerHTML =
    '<div class="row"><h2 id="dialog-title">' +
    esc(title) +
    '</h2><div class="end"></div>' +
    tool('close', '关闭', 'x') +
    '</div>' +
    body +
    '<div class="err" role="alert"></div>'
  modal.setAttribute('aria-labelledby', 'dialog-title')
  modal.showModal()
  if (submit)
    modal.querySelector('form').onsubmit = async (e) => {
      e.preventDefault()
      let f = e.target,
        b = f.querySelector('[type=submit]')
      b.disabled = true
      try {
        await submit(Object.fromEntries(new FormData(f)))
      } catch (e) {
        modal.querySelector('.err').textContent = e.message
      } finally {
        b.disabled = false
      }
    }
}
function login() {
  if ($('#login')) return
  openDialog(
    '管理台登录',
    '<form id="login" class="form"><div class="note">远程连接需要网关启动时设置的 PULSE_ADMIN_TOKEN。令牌仅在当前标签页保存。</div><input placeholder="管理员令牌" required type="password" name="token"><button type="submit" class="btn primary">连接网关</button></form>',
    async (b) => {
      token = b.token
      await refresh(true)
      sessionStorage.setItem('admin', token)
      modal.close()
    },
  )
}
function shell() {
  $('#side').innerHTML =
    '<a class="brand" href="#home"><img src="/mark.svg" alt=""><span>Pulse</span><b>GATEWAY</b></a><nav>' +
    Object.entries(pages)
      .map(
        ([id, [icon, name]], i) =>
          (['监控中心', '', '网关管理', '', '', '开发工具', ''][i]
            ? '<div class="group">' + ['监控中心', '', '网关管理', '', '', '开发工具', ''][i] + '</div>'
            : '') +
          '<a href="#' +
          id +
          '" title="' +
          name +
          '" class="' +
          (active === id ? 'active' : '') +
          '">' +
          I(icon) +
          '<span>' +
          name +
          '</span>' +
          (id === 'providers' ? '<i>' + cfg.providers.length + '</i>' : '') +
          '</a>',
      )
      .join('') +
    '</nav><div class="foot"><div class="node"><div class="row">' +
    I('radio') +
    '网关实例<span class="dot end"></span></div><div class="mono">localhost:' +
    (cfg.port || 8126) +
    '</div></div><div class="version"><strong>Pulse v0.2.1</strong><span class="end">Blood</span>' +
    I('zap', 'tiny') +
    '</div></div>'
  $('#bar').innerHTML =
    tool('menu', '展开或收起侧栏', 'panel-left') +
    '<span class="divider"></span><span class="crumb">控制台</span>' +
    I('chevron-right', 'tiny sep') +
    '<b>' +
    pages[active][1] +
    '</b><span class="grow"></span>' +
    btn('search', '<span>快速跳转</span><kbd>⌘ K</kbd>', 'search', 'search') +
    '<span class="divider"></span><div class="row status"><i class="dot"></i>运行正常</div>' +
    tool('refresh', '刷新数据', 'refresh-cw') +
    btn('account', 'A', '', 'avatar')
}
function navigate() {
  const hash = location.hash.slice(1)
  active = Object.hasOwn(pages, hash) ? hash : 'home'
  document.body.classList.remove('expandedMenu')
  document.title = pages[active][1] + ' · Pulse'
  modal.close()
  $('#tip').style.display = 'none'
  filter = ''
  search = ''
  window.scrollTo(0, 0)
  if (state) {
    shell()
    render()
  }
}
window.addEventListener('hashchange', navigate)
function seeded(seed) {
  return () => {
    seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0
    return seed / 4294967296
  }
}
function mockSeries() {
  let rand = seeded(period),
    scale = period / 3600000,
    base = [
      42, 57, 45, 63, 32, 41, 28, 54, 60, 43, 53, 48, 63, 81, 75, 94, 66, 76, 59, 66, 37, 53, 45, 62, 54, 71,
      88, 69, 92, 81, 74, 56, 71, 44, 52, 67, 38, 42, 34, 50, 61, 85, 77, 93, 66, 72, 50, 64, 60, 70, 87, 82,
      94, 81, 72, 86, 66, 69, 83, 95,
    ]
  return base.map((x, i) => [
    Math.round((x + rand() * 10) * 8 * scale),
    Math.round(136 + 55 * Math.sin(i / 2) + rand() * 64),
    (x + rand() * 40) * 7200 * scale,
    99 + rand() * 0.99,
  ])
}
function compute() {
  spanEnd = state.health.now_ms || Date.now()
  shown = state.stats.recent.filter((r) => r.ts > spanEnd - period)
  samples = Array.from({ length: 60 }, () => [0, 0, 0, 0])
  if (samplesOn()) {
    samples = mockSeries()
    return
  }
  if (!wasm) return
  const input = new Float64Array(wasm.memory.buffer, inPtr, 5760 * 5),
    out = new Float64Array(wasm.memory.buffer, outPtr, 240)
  const points = state.stats.points || []
  points.forEach(([ts, n, us, tok, err], i) =>
    input.set([Math.max(0, Math.floor(spanEnd / 15000) * 15000 - ts), n, us, tok, err], 5 * i),
  )
  wasm.pulse_bins(inPtr, points.length * 5, outPtr, 240, period)
  totals = [0, 0, 0, 0]
  samples = samples.map((_, i) => {
    let j = i * 4,
      n = out[j]
    for (let k = 0; k < 4; k++) totals[k] += out[j + k]
    return [n, n ? out[j + 1] / n / 1000 : 0, out[j + 2], n ? 100 - (out[j + 3] / n) * 100 : 0]
  })
}
function linePath(v, w, h, low = 0, high = Math.max(...v, 1)) {
  const points = v.map((x, i) => [(i * w) / (v.length - 1), h - ((x - low) / (high - low)) * h])
  let d = 'M0 ' + points[0][1]
  for (let i = 1; i < v.length; i++) {
    let [x, y] = points[i],
      [x0, y0] = points[i - 1],
      mid = (x0 + x) / 2
    d += ' C' + mid + ' ' + y0 + ' ' + mid + ' ' + y + ' ' + x + ' ' + y
  }
  return d
}
function spark(i) {
  const v = samples.map((r) => r[i]).slice(-28),
    c = colors[i],
    d = linePath(v, 120, 38, Math.min(...v) * 0.996, Math.max(...v, 1) + 0.01)
  return (
    '<svg class="spark" viewBox="0 -3 120 50" preserveAspectRatio="none"><defs><linearGradient id="s' +
    i +
    '" x1="0" y1="0" x2="0" y2="1"><stop stop-color="' +
    c +
    '" stop-opacity=".29"/><stop offset="1" stop-color="' +
    c +
    '" stop-opacity="0"/></linearGradient></defs><path fill="url(#s' +
    i +
    ')" d="' +
    d +
    ' V48 H0 Z"/><path stroke="' +
    c +
    '" fill="none" stroke-width="1.7" vector-effect="non-scaling-stroke" d="' +
    d +
    '"/></svg>'
  )
}
function metrics() {
  const demo = samplesOn(),
    [n, us, tokens, failures] = totals
  const ok = n ? ((1 - failures / n) * 100).toFixed(2) : '—'
  const vals = demo
    ? [
        fmt(samples.reduce((n, x) => n + x[0], 0)),
        '186',
        short(samples.reduce((n, x) => n + x[2], 0)),
        '99.98',
      ]
    : [fmt(n), n ? (us / n / 1000).toFixed(1) : '—', short(tokens), ok]
  return ['请求总量', '平均延迟', 'Token 用量', '请求成功率']
    .map((label, i) => {
      const delta = demo
        ? '<b>' +
          I(i === 1 ? 'arrow-down-right' : 'arrow-up-right') +
          ['12.8%', '8.4%', '18.6%', '0.2%'][i] +
          '</b> 较上时段'
        : ['按所选时段累计', '端到端耗时', '输入 + 输出', '状态码 < 400'][i]
      return (
        '<div class="card metric" style="--color:' +
        colors[i] +
        '"><div class="kicker">' +
        I(['activity', 'timer', 'layers', 'circle-check'][i]) +
        label +
        '</div><strong>' +
        vals[i] +
        '<span>' +
        ['', 'ms', '', '%'][i] +
        '</span></strong><div class="delta">' +
        delta +
        '</div>' +
        spark(i) +
        '</div>'
      )
    })
    .join('')
}
function topology() {
  const demo = samplesOn()
  const clients = demo
    ? ['Claude Code', 'OpenCode', 'API Client']
    : [...new Set(shown.map((x) => x.client))].slice(0, 4)
  if (!clients.length) clients.push('API Client')
  const ends = cfg.providers.slice(0, 5)
  function node(p, i, right, n) {
    let name = right ? p.name : p
    let y = 50 + (i - (n - 1) / 2) * Math.min(29, 84 / n)
    let rows = shown.filter((x) => x.provider === name)
    let latency = demo
      ? [128, 215, 162, 184, 92][i] + ' ms'
      : rows.length
        ? (rows.reduce((a, b) => a + b.us, 0) / rows.length / 1000).toFixed(1) + ' ms'
        : '—'
    let color = right ? [colors[0], '#f2a56d', '#6c9cff', '#a592fa', '#72e2fa'][i] : colors[0]
    let inactive = p.disabled || (!demo && !(right ? rows : shown.filter((x) => x.client === name)).length)
    return (
      '<button data-act="' +
      (right ? 'edit:' + i : 'client:' + esc(name)) +
      '" class="endpoint ' +
      (right ? 'right' : 'left') +
      (p.disabled ? ' inactive' : '') +
      '" data-flow="' +
      (inactive ? '0' : '1') +
      '" style="top:' +
      y +
      '%;--wire:' +
      color +
      '">' +
      logo(name, right ? p : null) +
      '<span>' +
      esc(name) +
      '</span>' +
      (right
        ? '<small class="mono">' +
          (p.disabled ? '已停用' : latency) +
          '</small><i class="dot ' +
          (p.disabled || inactive ? 'off' : !demo && rows[0]?.status >= 400 ? 'bad' : '') +
          '"></i>'
        : '') +
      '</button>'
    )
  }
  return (
    '<section class="card topology"><div class="head">' +
    I('workflow') +
    '<h2>流量拓扑</h2><span class="live-tag"><i class="dot"></i>' +
    (paused ? 'PAUSED' : demo ? 'DEMO' : 'LIVE') +
    '</span><div class="row end"><span>' +
    ends.filter((p) => !p.disabled).length +
    ' / ' +
    cfg.providers.length +
    ' 上游启用</span><span class="divider"></span>' +
    tool('pause', paused ? '播放' : '暂停', paused ? 'play' : 'pause') +
    tool('expand', '切换全屏', 'maximize-2') +
    '</div></div><div class="map"><canvas></canvas>' +
    clients.map((p, i) => node(p, i, false, clients.length)).join('') +
    ends.map((p, i) => node(p, i, true, ends.length)).join('') +
    '<img class="core" src="/core.svg" alt=""><div class="coreLabel">Pulse Gateway<i>' +
    (demo ? '●  32.8 RPS' : state.health.active + ' ACTIVE') +
    '</i></div></div></section>'
  )
}
function animate() {
  cancelAnimationFrame(raf)
  const area = $('.map')
  if (!area) return
  const canvas = $('canvas'),
    ctx = canvas.getContext('2d'),
    dpr = Math.min(devicePixelRatio, 2)
  let paths = [],
    width = 0,
    height = 0
  function layout() {
    width = area.clientWidth
    height = area.clientHeight
    canvas.width = width * dpr
    canvas.height = height * dpr
    ctx.scale(dpr, dpr)
    const origin = area.getBoundingClientRect(),
      cx = width * (width < 630 ? 0.5 : 0.49),
      cy = height * 0.49
    paths = $$('.endpoint').map((el) => {
      let b = el.getBoundingClientRect(),
        right = el.classList.contains('right'),
        x = (right ? b.left : b.right) - origin.left,
        y = b.top - origin.top + b.height / 2
      let X = right ? [cx, x] : [x, cx],
        Y = right ? [cy, y] : [y, cy],
        gap = X[1] - X[0]
      return {
        x: X[0],
        y: Y[0],
        x2: X[1],
        y2: Y[1],
        a: X[0] + gap * 0.55,
        b: X[1] - gap * 0.55,
        color: el.style.getPropertyValue('--wire'),
        on: el.dataset.flow === '1',
      }
    })
  }
  const reduced = matchMedia('(prefers-reduced-motion: reduce)').matches
  function frame(t) {
    if (!area.isConnected) return
    if (area.clientWidth !== width || area.clientHeight !== height) layout()
    if (!paused && !reduced) animTime += Math.min(t - lastT, 60)
    lastT = t
    ctx.clearRect(0, 0, width, height)
    paths.forEach(({ x, y, x2, y2, a, b, color, on }, i) => {
      ctx.lineWidth = 1.4
      ctx.beginPath()
      ctx.moveTo(x, y)
      ctx.bezierCurveTo(a, y, b, y2, x2, y2)
      ctx.strokeStyle = on ? color + '7e' : '#314450'
      ctx.stroke()
      if (!on) return
      const curve = wasm.pulse_curve
      for (let j = 0; j < 2; j++) {
        let k = (animTime / (2600 + ((i * 37) % 330)) + i * 0.227 + j * 0.5) % 1
        ctx.beginPath()
        for (let n = 0; n <= 10; n++) {
          const q = Math.max(0, k - 0.11 + 0.011 * n)
          ctx.lineTo(curve(x, a, b, x2, q), curve(y, y, y2, y2, q))
        }
        const u = curve(x, a, b, x2, k),
          v = curve(y, y, y2, y2, k)
        const g = ctx.createLinearGradient(curve(x, a, b, x2, Math.max(0, k - 0.11)), v, u, v)
        g.addColorStop(0, color + '00')
        g.addColorStop(1, color)
        ctx.strokeStyle = g
        ctx.lineWidth = 2.5
        ctx.stroke()
        ctx.beginPath()
        ctx.arc(u, v, 2.4, 0, Math.PI * 2)
        ctx.shadowBlur = 9
        ctx.shadowColor = color
        ctx.fillStyle = '#dcfffb'
        ctx.fill()
        ctx.shadowBlur = 0
      }
    })
    if (!paused && !reduced) raf = requestAnimationFrame(frame)
  }
  frame(performance.now())
}
function traffic() {
  const tabs = ['请求量', '延迟', 'Token'],
    idx = tabs.indexOf(chart),
    v = samples.map((x) => x[idx])
  const high = Math.max(...v, 1),
    step = 10 ** Math.floor(Math.log10(high)),
    max = (Math.ceil((high / step) * 2) * step) / 2
  const d = linePath(v, 500, 140, 0, max),
    c = colors[idx]
  return (
    '<div class="head">' +
    I('chart-no-axes-combined') +
    '<h2>流量趋势</h2><div class="seg end">' +
    tabs.map((x) => btn('chart:' + x, x, '', x === chart ? 'active' : '')).join('') +
    '</div></div><div class="graph"><svg viewBox="0 0 550 180" preserveAspectRatio="none"><defs><linearGradient id="gradient" x2="0" y2="1"><stop stop-color="' +
    c +
    '" stop-opacity=".36"/><stop offset="1" stop-color="' +
    c +
    '" stop-opacity=".01"/></linearGradient></defs><g transform="translate(38 9)">' +
    Array.from(
      { length: 5 },
      (_, i) =>
        '<line x2="500" y1="' +
        35 * i +
        '" y2="' +
        35 * i +
        '" stroke="#27313a" stroke-dasharray="3 4"/><text fill="#778695" text-anchor="end" x="-10" y="' +
        (35 * i + 4) +
        '" font-size="11">' +
        short((max * (4 - i)) / 4) +
        '</text>',
    ).join('') +
    '<path d="' +
    d +
    ' V140H0Z" fill="url(#gradient)"/><path d="' +
    d +
    '" fill="none" stroke="' +
    c +
    '" stroke-width="2" vector-effect="non-scaling-stroke"/>' +
    Array.from(
      { length: 7 },
      (_, i) =>
        '<text x="' +
        (500 * i) / 6 +
        '" y="166" fill="#81909f" text-anchor="' +
        (i === 6 ? 'end' : i ? 'middle' : 'start') +
        '" font-size="11">' +
        clock(spanEnd - period * (1 - i / 6)).slice(0, 5) +
        '</text>',
    ).join('') +
    '</g></svg></div>'
  )
}
function distribution() {
  const map = new Map()
  for (const x of shown) map.set(x.model || '未解析', (map.get(x.model || '未解析') || 0) + 1)
  let entries = [...map].sort((a, b) => b[1] - a[1])
  if (entries.length > 5)
    entries = [...entries.slice(0, 4), ['其他', entries.slice(4).reduce((n, x) => n + x[1], 0)]]
  if (samplesOn())
    entries = [
      ['GPT-4o', 38.6],
      ['Claude Sonnet 4', 28.4],
      ['DeepSeek V3', 19.8],
      ['Gemini 2.5 Pro', 13.2],
    ]
  const total = entries.reduce((s, x) => s + x[1], 0)
  let start = 0
  let slices = entries
    .map(([name, count], i) => {
      const pct = (count / total) * 100
      let tag =
        '<circle cx="60" cy="60" r="50" stroke="' +
        colors[i] +
        '" pathLength="100" stroke-dasharray="' +
        Math.max(0.01, pct - 0.85) +
        ' 100" stroke-dashoffset="' +
        -start +
        '"><title>' +
        esc(name) +
        ' · ' +
        pct.toFixed(1) +
        '%</title></circle>'
      start += pct
      return tag
    })
    .join('')
  return (
    '<div class="head">' +
    I('chart-pie') +
    '<h2>模型分布</h2><small class="end">' +
    (samplesOn() ? '按请求量' : '最近 256 条内') +
    '</small></div><div class="donutbox"><div class="donut"><svg viewBox="0 0 120 120" fill="none" stroke-width="13" style="transform:rotate(-90deg)"><circle cx="60" cy="60" r="50" stroke="#1e262f"/>' +
    slices +
    '</svg><div><b>' +
    short(samplesOn() ? samples.reduce((s, x) => s + x[0], 0) : total) +
    '</b><small>总请求</small></div></div><div class="legendlist">' +
    (entries
      .map(
        ([name, n], i) =>
          '<div><i style="background:' +
          colors[i] +
          '"></i><span>' +
          esc(name) +
          '</span><b>' +
          ((100 * n) / total).toFixed(1) +
          '%</b></div>',
      )
      .join('') || '<small>暂无请求</small>') +
    '</div></div>'
  )
}
function logTable(home = false) {
  let rows = state.stats.recent
    .filter(
      (r) =>
        (!filter || r.provider === filter) &&
        [r.client, r.model, r.provider, String(r.status)].some((x) =>
          x.toLowerCase().includes(search.toLowerCase()),
        ),
    )
    .slice(0, home ? 6 : 256)
  return (
    '<div class="head">' +
    I('list') +
    '<h2>' +
    (home ? '最近请求' : '请求记录') +
    '</h2><small>仅真实记录</small>' +
    (home
      ? '<a href="#logs" class="end">查看全部 ' + I('arrow-right') + '</a>'
      : '<small class="end">' + rows.length + ' 条</small>') +
    '</div>' +
    (rows.length
      ? '<div class="table"><table><thead><tr>' +
        ['时间', '模型', '上游', '客户端', '状态', '延迟', 'Token', '协议']
          .map((s) => '<th>' + s + '</th>')
          .join('') +
        '</tr></thead><tbody>' +
        rows
          .map(
            (x) =>
              '<tr data-act="detail:' +
              x.id +
              '"><td class="mono muted">' +
              clock(x.ts) +
              '</td><td>' +
              esc(x.model || '透传') +
              '</td><td>' +
              logo(
                x.provider,
                cfg.providers.find((p) => p.name === x.provider),
              ) +
              esc(x.provider) +
              '</td><td>' +
              esc(x.client) +
              '</td><td><span class="badge ' +
              (x.status < 400 ? 'live' : 'fail') +
              '">' +
              x.status +
              '</span></td><td class="mono">' +
              (x.us / 1000).toFixed(2) +
              ' ms</td><td class="mono">' +
              fmt(x.input + x.output) +
              '</td><td class="mono">' +
              esc(x.protocol) +
              '</td></tr>',
          )
          .join('') +
        '</tbody></table></div>'
      : '<div class="empty">' +
        (cfg.stats ? '暂无匹配记录。可通过请求调试发送一次请求。' : '统计已关闭') +
        '</div>')
  )
}
const opts = (arr, sel) =>
  arr
    .map(
      (x) => '<option ' + (sel === x ? 'selected' : '') + ' value="' + esc(x) + '">' + esc(x) + '</option>',
    )
    .join('')
const providers = () => cfg.providers.map((x) => x.name)
function rule(r = {}) {
  return (
    '<div class="rule"><input placeholder="模型名前缀" value="' +
    esc(r.match) +
    '" required><select>' +
    opts(providers(), r.lane || r.provider || r.to) +
    '</select>' +
    tool('delrule', '删除规则', 'trash-2') +
    '</div>'
  )
}
function routes() {
  return (
    '<div class="grid"><section class="card pad"><h2>模型别名</h2><div class="table"><table><thead><tr><th>客户端名称</th><th>实际模型</th><th>上游</th><th></th></tr></thead><tbody>' +
    Object.entries(cfg.model_aliases || {})
      .map(
        ([k, x]) =>
          '<tr><td>' +
          esc(k) +
          '</td><td>' +
          esc(x.model || '分时路由') +
          '</td><td>' +
          esc(x.provider || cfg.default_provider) +
          '</td><td class="actions">' +
          tool('alias:' + k, '编辑', 'pencil') +
          tool('unalias:' + k, '删除', 'trash-2') +
          '</td></tr>',
      )
      .join('') +
    '</tbody></table></div></section><section class="card pad"><h2>前缀路由</h2><p>按列表顺序匹配模型名称。未命中规则时使用 ' +
    esc(cfg.default_provider) +
    '。</p><hr><form id="rules" class="form"><div class="grid" id="ruleset">' +
    (cfg.model_routes || []).map(rule).join('') +
    '</div><div class="row">' +
    btn('newrule', '新增规则', 'plus') +
    '<button class="btn primary end" type="submit">保存路由</button></div></form></section></div>'
  )
}
function keys() {
  return (
    '<section class="card pad"><h2>客户端密钥</h2><p>' +
    (cfg.client_keys.length
      ? '仅存储 SHA-256 摘要。密钥明文仅在创建时显示一次。'
      : '当前网关未开启客户端鉴权。添加第一把密钥后，推理接口会立即要求凭据。') +
    '</p><div class="table"><table><thead><tr><th>标签</th><th>IP 限制</th><th>过期时间</th><th></th></tr></thead><tbody>' +
    cfg.client_keys
      .map(
        (k, i) =>
          '<tr><td>' +
          esc(k.label) +
          '</td><td>' +
          esc(k.allow?.join('，') || '无限制') +
          '</td><td>' +
          (k.expires ? new Date(k.expires * 1000).toLocaleString() : '永久') +
          '</td><td>' +
          btn('revoke:' + i, '撤销', 'trash-2') +
          '</td></tr>',
      )
      .join('') +
    '</tbody></table></div></section>'
  )
}
function play() {
  const ids = [...Object.keys(cfg.model_aliases || {}), ...cfg.providers.flatMap((p) => p.models || [])]
  return (
    '<div class="grid play"><section class="card pad"><h2>构造请求</h2><form class="form" id="probe"><label>模型 ID<input list="models" name="model" value="' +
    esc(ids[0]) +
    '" required><datalist id="models">' +
    opts(ids) +
    '</datalist></label><label>用户消息<textarea name="text" required rows="7">你好，请简短介绍自己。</textarea></label><small>使用管理员身份经网关路由。真实上游可能产生费用。</small><button type="submit" class="btn primary">' +
    I('send') +
    '发送请求</button></form></section><section class="card pad"><h2>响应 <small class="mono" id="elapsed"></small></h2><pre id="result">等待请求…</pre></section></div>'
  )
}
function settings() {
  return (
    '<div class="grid"><section class="card pad"><h2>网关运行信息</h2><div class="detail"><b>监听端口</b><span>' +
    esc(cfg.port || 8126) +
    '</span><b>配置版本</b><span>' +
    state.health.reload.applied +
    '</span><b>热加载轮询</b><span>' +
    (cfg.reload_secs ?? 5) +
    ' 秒</span><b>运行时长</b><span>' +
    state.health.uptime +
    ' 秒</span><b>WebSocket 桥接</b><span>' +
    (cfg.ws_http_bridge ? '已开启' : '已关闭') +
    '</span><b>图形引擎</b><span>Blood 0.0.28 · WebAssembly</span><b>累计请求</b><span>' +
    fmt(state.stats.requests) +
    '</span><b>缓存命中 Token</b><span>' +
    fmt(state.stats.cached) +
    '</span></div></section><section class="card pad"><h2>统计与隐私</h2><div class="row"><p class="grow">内存记录最近 256 条请求的元数据，不记录提示词和响应正文。</p>' +
    btn('stats', cfg.stats ? '关闭统计' : '开启统计', 'activity') +
    btn('reset', '清空统计', 'trash-2') +
    '</div></section></div>'
  )
}
function render() {
  cancelAnimationFrame(raf)
  compute()
  let extra = '',
    s = '',
    demo = samplesOn()
  if (active === 'home') {
    extra =
      (cfg.demo
        ? btn('sample', demo ? '演示数据' : '真实记录', '', demo ? 'badge demo' : 'badge live')
        : '') +
      '<span class="end"></span><select aria-label="时间范围" class="period" id="period">' +
      [900000, 3600000, 21600000, 86400000]
        .map(
          (n, i) =>
            '<option value="' +
            n +
            '" ' +
            (n === period ? 'selected' : '') +
            '>' +
            ['近 15 分钟', '近 1 小时', '近 6 小时', '近 24 小时'][i] +
            '</option>',
        )
        .join('') +
      '</select>' +
      btn('probe', '请求调试', 'play', 'btn primary probe')
    s =
      '<div class="grid"><section class="grid metrics">' +
      metrics() +
      '</section>' +
      topology() +
      '<div class="grid two"><section id="traffic" class="card">' +
      traffic() +
      '</section><section class="card">' +
      distribution() +
      '</section></div><section id="logs" class="card">' +
      logTable(true) +
      '</section></div>'
  } else if (active === 'providers') {
    extra = '<span class="end"></span>' + btn('edit', '添加上游', 'plus', 'btn primary')
    s = providerUI.list()
  } else if (active === 'routes') {
    extra = '<span class="end"></span>' + btn('alias', '添加别名', 'plus', 'btn primary')
    s = routes()
  } else if (active === 'keys') {
    extra = '<span class="end"></span>' + btn('issue', '创建密钥', 'plus', 'btn primary')
    s = keys()
  } else if (active === 'logs') {
    extra =
      '<span class="end"></span><input id="query" placeholder="搜索模型、客户端或状态" value="' +
      esc(search) +
      '"><select id="filter" aria-label="上游筛选"><option value="">全部上游</option>' +
      opts(providers(), filter) +
      '</select>' +
      tool('export', '导出 JSON', 'download')
    s = '<section class="card" id="logs">' + logTable() + '</section>'
  } else if (active === 'play') s = play()
  else s = settings()
  $('#page').innerHTML =
    '<div class="title"><h1>' +
    pages[active][1] +
    '</h1>' +
    extra +
    '</div>' +
    (state.health.reload.last_error ? '<p class="negative">配置加载失败，仍在使用上一版配置。</p><br>' : '') +
    s
  if (active === 'home') animate()
  if (active === 'providers') providerUI.bind()
  if ($('#query'))
    $('#query').oninput = (e) => {
      search = e.target.value
      $('#logs').innerHTML = logTable()
    }
  if ($('#filter'))
    $('#filter').onchange = (e) => {
      filter = e.target.value
      $('#logs').innerHTML = logTable()
    }
  if ($('#period'))
    $('#period').onchange = (e) => {
      period = Number(e.target.value)
      render()
    }
  if ($('#rules'))
    $('#rules').onsubmit = async (e) => {
      e.preventDefault()
      await edit({
        action: 'routes',
        rules: $$('.rule').map((row) => ({
          match: row.querySelector('input').value,
          lane: row.querySelector('select').value,
        })),
      }).catch((e) => toast(e.message))
    }
  if ($('#probe'))
    $('#probe').onsubmit = async (e) => {
      e.preventDefault()
      const f = e.target,
        b = f.querySelector('button'),
        t = performance.now()
      b.disabled = true
      $('#result').innerText = '请求中…'
      try {
        let result = await api('probe', {
          model: f.model.value,
          messages: [{ role: 'user', content: f.text.value }],
          stream: false,
        })
        $('#result').textContent = JSON.stringify(result, null, 2)
        $('#elapsed').innerText = (performance.now() - t).toFixed(1) + ' ms'
        await refresh(false)
      } catch (e) {
        if ($('#result')) $('#result').textContent = e.message
      } finally {
        b.disabled = false
      }
    }
}

async function refresh(force = false) {
  const id = ++refreshId,
    next = await api('state')
  if (id !== refreshId) return
  const upstreamChanged =
    active === 'providers' &&
    (cfg?.default_provider !== next.settings.default_provider ||
      JSON.stringify(cfg?.providers) !== JSON.stringify(next.settings.providers))
  const changed =
    !state ||
    state.health.reload.applied !== next.health.reload.applied ||
    state.stats.requests !== next.stats.requests ||
    state.health.reload.last_error !== next.health.reload.last_error
  state = next
  cfg = state.settings
  if (!$('#bar').childElementCount || force || changed || upstreamChanged || $('.status .bad')) shell()
  const health = $('.status')
  if (next.health.reload.last_error) health.innerHTML = '<i class="dot bad"></i>热加载异常'
  if (
    force ||
    upstreamChanged ||
    !$('#page').childElementCount ||
    ((changed || (!samplesOn() && Date.now() - spanEnd > 15000)) && active === 'home' && !$('.expanded'))
  )
    render()
  else if (changed && active === 'logs') $('#logs').innerHTML = logTable()
}
async function edit(b) {
  const result = await api('edit', b)
  modal.close()
  await refresh(true)
  toast(result.warning || '配置已保存并生效')
  return result
}
const input = (label, name, v = '', placeholder = '', other = '') =>
  '<label>' +
  label +
  '<input name="' +
  name +
  '" value="' +
  esc(v) +
  '" placeholder="' +
  esc(placeholder) +
  '" ' +
  other +
  '></label>'
const form = (s, label = '保存并应用') =>
  '<form class="form">' + s + '<button type="submit" class="btn primary">' + label + '</button></form>'
function confirmEdit(s, b) {
  openDialog('确认更改', form('<p class="note">' + esc(s) + '</p>', '确认'), () => edit(b))
}
function csv(s) {
  return s
    .split(/[,，\n]/)
    .map((x) => x.trim())
    .filter(Boolean)
}
function command() {
  openDialog(
    '快速跳转',
    '<input id="quick" placeholder="输入页面名称" autocomplete="off"><div class="command">' +
      Object.entries(pages)
        .map(([k, [i, n]]) => '<a href="#' + k + '">' + I(i) + n + '</a>')
        .join('') +
      '</div>',
  )
  $('#quick').oninput = (e) =>
    $$('.command a').forEach(
      (a) => (a.style.display = a.innerText.includes(e.target.value) ? 'flex' : 'none'),
    )
  $('#quick').onkeydown = (e) => {
    if (e.key === 'Enter')
      $$('.command a')
        .find((a) => a.style.display !== 'none')
        ?.click()
  }
  $('#quick').focus()
}
async function action(act, el) {
  const [k, ...args] = act.split(':'),
    v = args.join(':'),
    p = v ? cfg.providers[Number(v)] : null
  if (k === 'close') modal.close()
  if (k === 'refresh') {
    await refresh(true)
    toast('已刷新')
  }
  if (k === 'menu') document.body.classList.toggle(innerWidth > 1030 ? 'collapsed' : 'expandedMenu')
  if (k === 'account')
    openDialog(
      '管理员',
      '<div class="note">Pulse Gateway · 端口 ' +
        esc(cfg.port || 8126) +
        '<br>当前会话' +
        (token ? '已使用管理员令牌验证' : '为本机访问') +
        '</div><hr>' +
        btn('logout', token ? '清除会话令牌' : '使用管理员令牌', 'lock-keyhole'),
    )
  if (k === 'logout') {
    sessionStorage.removeItem('admin')
    token = ''
    login()
  }
  if (k === 'search') command()
  if (k === 'sample') {
    sample = !sample
    render()
    toast(samplesOn() ? '正在显示模拟流量，日志仍为实际记录' : '已切换到真实记录，每 15 秒聚合一次')
  }
  if (k === 'probe') location.hash = 'play'
  if (k === 'client') {
    location.hash = 'logs'
    setTimeout(() => {
      if ($('#query') && !samplesOn()) {
        $('#query').value = v
        $('#query').dispatchEvent(new Event('input'))
      }
    }, 50)
  }
  if (k === 'pause') {
    paused = !paused
    const expand = $('.expanded')
    render()
    if (expand) $('.topology').classList.add('expanded')
    animate()
  }
  if (k === 'expand') {
    $('.topology').classList.toggle('expanded')
    animate()
  }
  if (k === 'chart') {
    chart = v
    $('#traffic').innerHTML = traffic()
  }
  if (k === 'edit') providerUI.open(p)
  if (k === 'template') providerUI.open(null, v)
  if (k === 'connect') providerUI.open(p, '', true)
  if (k === 'default' || k === 'toggle') await edit({ action: k, name: p.name })
  if (k === 'remove')
    confirmEdit('删除上游 ' + p.name + '？请先移除关联规则和别名。', { action: k, name: p.name })
  if (k === 'alias') {
    let a = cfg.model_aliases?.[v]
    openDialog(
      '模型别名',
      form(
        input('对外名称', 'name', v, 'fast', 'required ' + (v ? 'readonly' : '')) +
          '<label>目标上游<select name="provider">' +
          opts(providers(), a?.provider) +
          '</select></label>' +
          input('实际上游模型', 'model', a?.model, 'gpt-4o', 'required') +
          (a?.peak ? '<small>保存将覆盖现有分时策略。</small>' : ''),
      ),
      (b) => edit({ ...b, action: 'alias' }),
    )
  }
  if (k === 'unalias') confirmEdit('移除别名 ' + v + '？', { action: k, name: v })
  if (k === 'newrule') $('#ruleset').insertAdjacentHTML('beforeend', rule())
  if (k === 'delrule') el.closest('.rule').remove()
  if (k === 'issue')
    openDialog(
      '创建客户端密钥',
      form(
        input('标签', 'name', '', '团队或应用名称', 'required') +
          input('来源地址限制', 'allow', '', '可选，用逗号分隔 IP 或 CIDR') +
          input('过期时间', 'expires', '', '', 'type="datetime-local"') +
          '<small>启用后，客户端需要使用 Bearer 或 x-api-key 鉴权。</small>',
        '创建密钥',
      ),
      async (b) => {
        const result = await edit({
          action: k,
          name: b.name,
          allow: csv(b.allow),
          expires: b.expires ? Math.floor(new Date(b.expires).getTime() / 1000) : 0,
        })
        openDialog(
          '请立即保存密钥',
          '<div class="form"><p class="note">关闭后无法再次查看明文。</p><pre id="secret">' +
            esc(result.key) +
            '</pre>' +
            btn('copy', '复制', 'copy', 'btn primary') +
            '</div>',
        )
      },
    )
  if (k === 'copy') {
    await navigator.clipboard.writeText($('#secret').textContent)
    modal.close()
    toast('已复制')
  }
  if (k === 'revoke')
    confirmEdit('立即撤销 ' + cfg.client_keys[+v].label + ' 的访问权限？', { action: k, index: +v })
  if (k === 'stats') await edit({ action: 'stats', enabled: !cfg.stats })
  if (k === 'reset')
    openDialog('清空网关统计', form('<p>累计指标和历史请求记录将被删除。</p>', '确认清空'), async () => {
      await api('reset', {})
      modal.close()
      await refresh(true)
    })
  if (k === 'detail') {
    const x = state.stats.recent.find((x) => x.id === +v)
    if (!x) return
    openDialog(
      '请求详情 #' + v,
      '<div class="detail">' +
        Object.entries({
          时间: new Date(x.ts).toLocaleString(),
          上游: x.provider,
          客户端: x.client,
          模型: x.model || '透明透传',
          状态码: x.status,
          延迟: (x.us / 1000).toFixed(2) + ' ms',
          首字节: x.ttft_ms.toFixed(2) + ' ms',
          上传: fmt(x.upload_bytes) + ' B',
          '输入 Token': x.input,
          '输出 Token': x.output,
          '缓存 Token': x.cached,
          协议: x.protocol,
        })
          .map(([k, v]) => '<b>' + k + '</b><span class="mono">' + esc(v) + '</span>')
          .join('') +
        '</div>',
    )
  }
  if (k === 'export') {
    let a = document.createElement('a')
    a.download = 'pulse-requests.json'
    a.href = URL.createObjectURL(
      new Blob([JSON.stringify(state.stats.recent, null, 2)], { type: 'application/json' }),
    )
    a.click()
    setTimeout(() => URL.revokeObjectURL(a.href), 1000)
  }
}
document.addEventListener('click', (e) => {
  const el = e.target.closest('[data-act]')
  if (el) {
    e.preventDefault()
    action(el.dataset.act, el).catch((e) => toast(e.message))
  }
  if (e.target.closest('a:not([target="_blank"])')) {
    modal.close()
    document.body.classList.remove('expandedMenu')
  }
  if (e.target.id === 'shade') document.body.classList.remove('expandedMenu')
})
document.addEventListener('keydown', (e) => {
  if ((e.metaKey || e.ctrlKey) && e.key.toLowerCase() === 'k') {
    e.preventDefault()
    if (cfg) command()
  }
  if (e.key === 'Escape' && !modal.open) {
    $('.expanded')?.classList.remove('expanded')
    document.body.classList.remove('expandedMenu')
  }
})
document.addEventListener('mousemove', (e) => {
  let graph = e.target.closest('.graph'),
    tip = $('#tip')
  if (!graph) {
    tip.style.display = 'none'
    return
  }
  const b = graph.getBoundingClientRect(),
    n = Math.min(59, Math.max(0, Math.round(((((e.clientX - b.x) / b.width) * 550 - 38) / 500) * 59)))
  const s = samples[n]
  tip.textContent =
    clock(spanEnd - ((59 - n) * period) / 60) +
    '\n请求量  ' +
    fmt(s[0]) +
    '\n平均延迟  ' +
    s[1].toFixed(1) +
    ' ms\nToken  ' +
    fmt(s[2])
  Object.assign(tip.style, {
    display: 'block',
    left: Math.min(innerWidth - 175, e.clientX + 14) + 'px',
    top: Math.min(innerHeight - 135, e.clientY + 15) + 'px',
  })
})
async function start() {
  navigate()
  const buffer = await (await fetch('/flow.wasm')).arrayBuffer()
  wasm = (await WebAssembly.instantiate(buffer)).instance.exports
  wasm.__wasm_call_ctors?.()
  inPtr = wasm.blood_alloc(230400, 16)
  outPtr = wasm.blood_alloc(1920, 16)
  await refresh(true)
}
start().catch((e) => {
  if (!modal.open) toast(e.message)
})
setInterval(() => {
  if (!document.hidden && !modal.open && wasm)
    refresh().catch(() => {
      if ($('.status')) $('.status').innerHTML = '<i class="dot bad"></i>连接中断'
    })
}, 3000)
