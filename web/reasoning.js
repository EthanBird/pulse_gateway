'use strict'

// The selector and request builder share one capability check. Only the resolved
// model is used here. The original request can still refer to a gateway alias.
window.PulseReasoning = (() => {
  const labels = {
    disabled: '关闭思考',
    enabled: '开启思考',
    none: '关闭 · none',
    minimal: '最低 · minimal',
    low: '低 · low',
    medium: '中 · medium',
    high: '高 · high',
    xhigh: '超高 · xhigh',
    max: '最高 · max',
  }
  const standard = ['low', 'medium', 'high']
  const extended = [...standard, 'xhigh']
  const full = [...extended, 'max']
  const sparse = ['low', 'high', 'max']
  const toggle = ['disabled', 'enabled']
  const efforts = ['none', 'minimal', ...full]

  function service(p) {
    if (p.protocol === 'codex' || p.auth === 'openai') return 'openai-codex'
    if (p.protocol === 'agy' || p.auth === 'agy') return 'agy'
    if (p.protocol === 'anthropic') return 'anthropic-api'
    const key = p.template || p.id
    if (key && key !== 'custom' && key !== 'openai-compatible') return key
    const url = (p.base_url || '').replace(/\/+$/, '')
    if (/^https:\/\/opencode\.ai\/(zen|inference)\//.test(url)) return url.includes('/go/') ? 'opencode-go' : 'opencode'
    if (/^https:\/\/openrouter\.ai\//.test(url)) return 'openrouter'
    if (/^https:\/\/api\.deepseek\.com(\/v1)?$/.test(url)) return 'deepseek'
    if (/^https:\/\/(coding(-intl)?\.)?dashscope(-intl|-us)?\.aliyuncs\.com\//.test(url)) return 'alibaba-coding-plan'
    if (url === 'demo://gemini') return 'gemini-api'
    return window.PULSE_CATALOG?.find((t) => url && t.base_url === url)?.id || 'custom'
  }

  // OpenAI API model cards and codex-rs/models-manager/models.json. Codex
  // exposes a different set than Chat Completions, even for the same name.
  function openai(id, codex) {
    if (/^(o1|o3|o3-mini|o4-mini|gpt-oss-(20|120)b)$/.test(id)) return standard
    if (/^gpt-5(\.1)?-codex$/.test(id) || id === 'gpt-5.1-codex-mini') return standard
    if (/^gpt-5\.(1-codex-max|2-codex|3-codex(-spark)?)$/.test(id)) return extended
    if (codex) {
      if (/^gpt-(5\.6-(luna|terra|sol)|6-(luna|astra|sol)|6\.1-(terra|sol)|6\.2-(astra|sol)|6\.3-astra)$/.test(id))
        return full
      if (/^gpt-5\.[245]$/.test(id)) return extended
      if (/^gpt-5(\.1)?$/.test(id)) return standard
      return []
    }
    if (/^gpt-5(-mini|-nano)?$/.test(id)) return ['minimal', ...standard]
    if (id === 'gpt-5.1') return ['none', ...standard]
    if (/^gpt-5\.(2|4(-mini|-nano)?|5)$/.test(id)) return ['none', ...extended]
    if (/^gpt-(5\.6(-(luna|terra|sol))?|6-(luna|sol)|6\.1-terra)$/.test(id)) return ['none', ...full]
    if (/^gpt-6(-astra|\.1-sol|\.2-(astra|sol))$/.test(id)) return full
    if (id === 'gpt-6.3-astra') return extended
    return []
  }

  // https://platform.claude.com/docs/en/build-with-claude/thinking/reference/configuration
  const manual = /^claude-(3-7-sonnet|(sonnet|opus)-4(-[15])?|haiku-4-5)$/
  function anthropic(id) {
    if (id === 'claude-opus-4-5') return ['disabled', ...standard]
    if (manual.test(id)) return toggle
    if (/^claude-(opus|sonnet)-4-6$/.test(id)) return ['disabled', ...standard, 'max']
    if (/^claude-(opus-4-[78]|(opus|sonnet)-5|haiku-5-5)$/.test(id)) return ['disabled', ...full]
    if (/^claude-((fable|mythos)-5(-[12])?|(opus|sonnet)-5-[56])$/.test(id)) return full
    return []
  }

  // https://ai.google.dev/gemini-api/docs/openai#thinking
  const budgets = { none: 0, minimal: 1024, low: 1024, medium: 8192, high: 24576 }
  function gemini(id) {
    if (id === 'gemini-2.5-pro') return standard
    if (/^gemini-2\.5-flash(-lite)?$/.test(id)) return ['none', ...standard]
    if (/^gemini-3-pro(-preview)?$/.test(id)) return ['low', 'high']
    if (/^gemini-(3\.1-pro(-preview)?|3\.[78]-flash|4-(argon|carbon))$/.test(id)) return standard
    if (/^gemini-(3-flash(-agent)?|3\.1-flash-lite|3\.5-flash(-lite)?|3\.6-flash)(-preview)?$/.test(id))
      return ['minimal', ...standard]
    if (/^gemini-4-(neon|hydrogen)$/.test(id)) return extended
    if (id === 'gemini-helium') return ['minimal', ...extended]
    return []
  }

  // Fallback for saved IDs without live metadata. Go and pay-as-you-go
  // differ from each other and the original vendor (notably Kimi and DeepSeek).
  // https://opencode.ai/inference/{go/,}v1/models and https://models.dev/api.json
  function consoleModels(id, go) {
    if (id === 'kimi-k3') return go ? ['max'] : ['none', ...sparse]
    if (id === 'deepseek-v4-pro') return go ? ['high', 'max'] : ['none', 'high', 'max']
    if (id === 'deepseek-v4.1-flash' && go) return sparse
    if (/^deepseek-v4\.1-flash(-fast|-ultra-fast|-free)?$/.test(id)) return ['none', ...sparse]
    if (/^(glm-5\.(3(-flash)?|4)|kimi-k3\.(1-pro|2-flash)|subq-savant-1\.[45])$/.test(id)) return sparse
    if (/^(minimax-m3\.1-flash|minimax-m4|step-5|beam-contributor)$/.test(id)) return full
    if (/^gpt-(5\.6|6)-luna$/.test(id)) return ['none', ...full]
    if (/^grok-4\.[67]$/.test(id)) return extended
    if (id === 'gemini-4-argon') return standard
    if (id === 'claude-haiku-5-5') return ['none', ...full]
    if (/^muse-(ember-1\.[01](-free)?|wonder-1\.0)$/.test(id)) return ['minimal', ...full]
    if (/^hy4(-flash(-free)?)?$/.test(id)) return ['none', 'high']
    if (/^(minimax-m3|longcat-2\.5|kimi-k2\.[56]|qwen3\.[567]-plus)$/.test(id)) return ['none']
    if (/^qwen3\.8-(flash|max|omni-flash)$/.test(id)) return ['none', 'low', 'medium', 'xhigh']
    if (id === 'qwen4-max') return ['none', 'low', 'high', 'xhigh']
    if (go) return []
    if (id.startsWith('claude-')) return anthropic(id).filter((x) => !toggle.includes(x))
    if (id.startsWith('gemini-')) return gemini(id)
    if (id === 'gpt-6.3-astra' || id === 'amazon-ergo-1.0') return full
    if (id === 'gpt-5.3-codex') return ['none', ...extended]
    if (/^gpt-5\.[45]-pro$/.test(id)) return ['medium', 'high', 'xhigh']
    if (id === 'mistral-large-4' || id === 'grok-4.5') return standard
    if (/^muse-spark-1\.[23]$/.test(id)) return ['minimal', ...extended]
    if (id === 'nemotron-3.5-super-vl') return ['none']
    if (id === 'nemotron-3.5-super-vl-free') return ['none', 'minimal', ...extended]
    if (id === 'crux-alpha-free') return ['none', ...full]
    return openai(id, false)
  }

  function fallback(target, id) {
    if (target === 'opencode-go' || target === 'opencode') return consoleModels(id, target === 'opencode-go')
    if (target === 'anthropic-api') return anthropic(id)
    if (target === 'openai-codex') return openai(id, true)
    if (target === 'agy' || target === 'gemini-api') return gemini(id)
    // https://api-docs.deepseek.com/guides/thinking_mode
    if (target === 'deepseek' && /^deepseek-(flash|v4(-pro|-flash|\.1-flash))$/.test(id)) return [...toggle, ...sparse]
    if (target === 'alibaba-coding-plan') {
      // https://www.alibabacloud.com/help/en/model-studio/deep-thinking
      if (/^qwen4-(max|35b-a3b)$/.test(id)) return ['none', 'low', 'high', 'xhigh']
      if (/^qwen3\.8-(flash|max)$/.test(id)) return [...toggle, 'low', 'medium', 'xhigh']
      if (/^qwen(-plus|-flash|3\.[56]-(flash|plus|27b|35b-a3b)|3\.7-(max|flash|plus))$/.test(id)) return toggle
    }
    if (target === 'moonshotai' || target === 'kimi') {
      if (/^kimi-k2\.[56]$/.test(id)) return toggle
      if (/^kimi-k3(\.1-pro(-highspeed)?)?$/.test(id)) return sparse
      if (id === 'kimi-k3.2-flash') return full
    }
    if (target === 'zai') {
      if (/^glm-(4\.[567]v?(-air|-flash|-flashx)?|5(\.1|v?-turbo)?)$/.test(id)) return toggle
      if (id === 'glm-5.2') return [...toggle, 'high', 'max']
      if (/^glm-5\.(3(-flashx?)?|4)$/.test(id)) return sparse
    }
    if (target === 'minimax' || target === 'minimax-cn') {
      if (/^minimax-m(3\.1-flash|4(-highspeed)?)$/.test(id)) return full
      if (id === 'minimax-m3') return toggle
      if (id === 'deepseek-flash') return ['none', ...sparse]
    }
    if (target === 'xai') {
      if (id === 'grok-4.3') return ['none', ...extended]
      if (/^grok-4\.[567]$/.test(id)) return extended
    }
    if (/^openai\/gpt-oss-(20|120)b$/.test(id)) return standard
    return openai(id, false)
  }

  function resolve(provider, model, meta) {
    const target = service(provider || {})
    const id = String(model || '')
      .toLowerCase()
      .replace(/-(\d{8}|\d{4}-\d\d-\d\d)$/, '')
    const empty = (note) => ({ values: [], note })
    if (!id) return empty('匹配模型后显示可用的推理选项。')
    if (meta?.type && meta.type !== 'chat') return empty('该模型未提供聊天推理选项。')
    if (target === 'agy' && /-(minimal|low|medium|high|xhigh|thinking)$/.test(id))
      return empty('此模型的推理强度由模型 ID 指定，可切换模型更改。')
    const r = meta?.reasoning
    if (r === false || r?.supported === false) return empty('上游标记此模型不支持推理。')
    // Never infer effort levels from supported:true. Catalog values are
    // untrusted and cannot introduce new labels, JSON keys or request fields.
    let values
    if (r != null) {
      const levels = Array.isArray(r.effort) ? r.effort : []
      values = efforts.filter((level) => levels.includes(level))
      // OpenCode's openai-chat maps the off switch to 'none'. Toggle-only
      // enable is implicit, even when the model's native API is Messages.
      // anomalyco/opencode: packages/ai-rs/crates/opencode-ai/src/reasoning.rs
      if (r.toggle === true && !values.includes('none')) {
        const switches = [
          'openrouter',
          'anthropic-api',
          'deepseek',
          'moonshotai',
          'kimi',
          'zai',
          'minimax',
          'minimax-cn',
          'alibaba-coding-plan',
        ]
        values.unshift(...(switches.includes(target) ? toggle : ['none']))
      }
      if (target === 'agy')
        values = values.filter((value) =>
          id.startsWith('gemini-2.5-') ? Object.hasOwn(budgets, value) : !['none', 'max'].includes(value),
        )
    } else values = fallback(target, id)
    if (!values.length) return empty(r?.supported ? '该模型支持推理，强度由上游决定。' : '未发现可调的推理选项。')
    const d = r?.default?.value
    let note = values.includes(d) ? '上游默认值为「' + labels[d] + '」。' : '选择默认时不发送推理参数。'
    if (values.length === 1 && values[0] === 'none') note = '此接口可显式关闭思考，默认行为由上游决定。'
    if (target === 'anthropic-api' && manual.test(id)) note = '开启思考时使用 1,024 个推理 token 的预算。'
    return { target, id, values, note }
  }

  function profile(provider, model, meta) {
    const { values, note } = resolve(provider, model, meta)
    return { options: values.map((value) => ({ value, label: labels[value] })), note }
  }

  function apply(payload, provider, model, value, meta) {
    const { target, id, values } = resolve(provider, model, meta)
    if (!values.includes(value)) return payload
    const off = value === 'disabled' || value === 'none'
    const effort = toggle.includes(value) ? {} : { reasoning_effort: value }
    if (target === 'openrouter')
      return { ...payload, reasoning: toggle.includes(value) ? { enabled: !off } : { effort: value } }
    if (target === 'agy') {
      const config = id.startsWith('gemini-2.5-')
        ? { thinkingBudget: budgets[value] }
        : { thinkingLevel: value.toUpperCase() }
      return { ...payload, thinking_config: config }
    }
    if (target === 'anthropic-api') {
      if (off) return { ...payload, thinking: { type: 'disabled' } }
      const thinking = manual.test(id) ? { type: 'enabled', budget_tokens: 1024 } : { type: 'adaptive' }
      if (value === 'enabled') return { ...payload, thinking }
      return { ...payload, thinking, output_config: { ...payload.output_config, effort: value } }
    }
    if (target === 'alibaba-coding-plan')
      return off ? { ...payload, enable_thinking: false } : { ...payload, enable_thinking: true, ...effort }
    if ((target === 'minimax' || target === 'minimax-cn') && value === 'enabled')
      return { ...payload, thinking: { type: 'adaptive' } }
    if (toggle.includes(value) || target === 'deepseek' || target === 'zai')
      return off
        ? { ...payload, thinking: { type: 'disabled' } }
        : { ...payload, thinking: { type: 'enabled' }, ...effort }
    return { ...payload, ...effort }
  }

  return { profile, apply }
})()
