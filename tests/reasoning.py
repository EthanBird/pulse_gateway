"""Offline reasoning selector and Chat Completions payload checks. Requires Node.js."""

from functools import partial
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
BRIDGE = """
global.window = {}
require('./web/catalog.js')
require('./web/reasoning.js')
const { profile, apply } = window.PulseReasoning
const base = Object.freeze({ model: 'alias', messages: [{role: 'user', content: 'hello'}], stream: false })
require('readline').createInterface({input: process.stdin}).on('line', (line) => {
  const [provider, model, meta] = JSON.parse(line)
  const { options, note } = profile(provider, model, meta)
  const results = {}
  for (const value of ['', 'none', 'minimal', 'low', 'medium', 'high', 'xhigh', 'max',
                       'disabled', 'enabled', 'ultra', 'persistent', '<unsafe>'])
    results[value] = apply(base, provider, model, value, meta)
  console.log(JSON.stringify({options, note, results}))
})
"""
BASE = {"model": "alias", "messages": [{"role": "user", "content": "hello"}], "stream": False}


def check(node, provider, model, expected="", meta=None):
    if isinstance(provider, str):
        provider = {"template": provider}
    node.stdin.write(json.dumps([provider, model, meta]) + "\n")
    node.stdin.flush()
    result = json.loads(node.stdout.readline())
    options = result["options"]
    values = [option["value"] for option in options]
    assert values == expected.split(), (model, values, expected)
    assert result["note"] and "<unsafe>" not in result["note"]
    assert all(o["label"] and "<unsafe>" not in o["label"] for o in options)
    fields = {}
    for value, body in result["results"].items():
        assert {k: body[k] for k in BASE} == BASE
        if value not in values:
            assert body == BASE, (model, value, body)
        else:
            fields[value] = {k: v for k, v in body.items() if k not in BASE}
            assert fields[value], (model, value)
    return fields


def check_discovery(check):
    go = "opencode-go"
    check(go, "glm-5.3", "low high max")
    check(go, "kimi-k3", "max")
    check(go, "mimo-v2.6-pro")
    check(go, "deepseek-v4-pro", "high max")
    fields = check(go, "qwen3.8-max", "none low medium xhigh")
    assert fields["none"] == {"reasoning_effort": "none"}
    assert fields["xhigh"] == {"reasoning_effort": "xhigh"}
    check(go, "minimax-m3", "none")
    check("opencode", "kimi-k3", "none low high max")
    check("opencode", "gpt-6.3-astra", "low medium high xhigh max")
    check({"base_url": "https://opencode.ai/zen/go/v1"}, "hy4", "none high")
    check(go, "gpt-6-luna", "none low medium high xhigh max")
    check(go, "gpt-6-luna", meta={"type": "decision", "reasoning": {"effort": ["high"]}})
    check(go, "glm-5.3", meta={"reasoning": {"supported": False, "effort": ["low"]}})
    check(go, "glm-5.3", meta={"reasoning": {"supported": True}})
    check(go, "glm-5.3", meta={"reasoning": {"effort": "high"}})
    meta = {
        "type": "chat", "api": "responses",
        "reasoning": {"supported": True, "effort": ["medium", "max", "max", "<unsafe>", {}, "ultra"],
                      "default": {"type": "effort", "value": "<unsafe>"}},
    }
    # The catalog supersedes the built-in set. A translated Chat Completions
    # call still uses its own request format, whatever the recommended API.
    fields = check(go, "glm-5.3", "medium max", meta)
    assert fields["medium"] == {"reasoning_effort": "medium"}
    meta["api"] = "messages"
    meta["reasoning"] = {"supported": True, "toggle": True}
    fields = check(go, "new-model", "none", meta)
    assert fields["none"] == {"reasoning_effort": "none"}
    meta["reasoning"]["effort"] = ["low", "high", "xhigh"]
    fields = check(go, "new-model", "none low high xhigh", meta)
    assert fields["none"] == {"reasoning_effort": "none"}
    assert fields["low"] == {"reasoning_effort": "low"}


def check_protocols(check):
    check(None, "")
    check("custom", "unrecognized")
    check("custom", "prefix-gpt-5.4")
    check("openai-api", "gpt-4o")
    check("openai-api", "o3-mini", "low medium high")
    check("openai-api", "gpt-5-mini", "minimal low medium high")
    check("openai-api", "gpt-5.1", "none low medium high")
    fields = check("openai-api", "gpt-5.4-2026-03-05", "none low medium high xhigh")
    assert fields["none"] == {"reasoning_effort": "none"}
    check({"auth": "openai"}, "gpt-5.4", "low medium high xhigh")
    check({"protocol": "codex"}, "gpt-5.3-codex", "low medium high xhigh")
    check("openai-codex", "gpt-6.3-astra", "low medium high xhigh max")
    check("openai-api", "gpt-6.3-astra", "low medium high xhigh")
    check("openai-codex", "custom", "high max", {"reasoning": {"effort": ["high", "max", "ultra", "persistent"]}})

    fields = check({"protocol": "anthropic"}, "claude-sonnet-4-6", "disabled low medium high max")
    assert fields["high"] == {"thinking": {"type": "adaptive"}, "output_config": {"effort": "high"}}
    assert fields["disabled"] == {"thinking": {"type": "disabled"}}
    check("anthropic-api", "claude-opus-4-7", "disabled low medium high xhigh max")
    check("anthropic-api", "claude-opus-5-5", "low medium high xhigh max")
    fields = check("anthropic-api", "claude-haiku-4-5-20251001", "disabled enabled")
    assert fields["enabled"] == {"thinking": {"type": "enabled", "budget_tokens": 1024}}

    check("agy", "gemini-4-neon-low")
    check("agy", "gemini-3.1-pro-high")
    fields = check({"auth": "agy"}, "gemini-3-flash", "minimal low medium high")
    assert fields["minimal"] == {"thinking_config": {"thinkingLevel": "MINIMAL"}}
    fields = check("agy", "gemini-2.5-flash", "none low medium high")
    assert fields["none"] == {"thinking_config": {"thinkingBudget": 0}}
    assert fields["medium"] == {"thinking_config": {"thinkingBudget": 8192}}
    fields = check("agy", "gemini-2.5-flash", "none minimal", {"reasoning": {"toggle": True, "effort": ["minimal", "max"]}})
    assert fields["minimal"] == {"thinking_config": {"thinkingBudget": 1024}}
    fields = check("gemini-api", "gemini-2.5-pro", "low medium high")
    assert fields["high"] == {"reasoning_effort": "high"}
    check("gemini-api", "gemini-4-neon", "low medium high xhigh")

    fields = check("deepseek", "deepseek-v4-pro", "disabled enabled low high max")
    assert fields["max"] == {"thinking": {"type": "enabled"}, "reasoning_effort": "max"}
    check("deepseek", "deepseek-chat")
    check("moonshotai", "kimi-k3", "low high max")
    check("moonshotai", "kimi-k2.5", "disabled enabled")
    check("minimax", "MiniMax-M2.7")
    fields = check("minimax-cn", "MiniMax-M3", "disabled enabled")
    assert fields["enabled"] == {"thinking": {"type": "adaptive"}}
    assert fields["disabled"] == {"thinking": {"type": "disabled"}}
    check("zai", "glm-5.1", "disabled enabled")
    check("alibaba-coding-plan", "qwen3-coder-plus")
    fields = check("alibaba-coding-plan", "qwen3.8-flash", "disabled enabled low medium xhigh")
    assert fields["xhigh"] == {"enable_thinking": True, "reasoning_effort": "xhigh"}
    assert fields["disabled"] == {"enable_thinking": False}
    fields = check("openrouter", "vendor/id", "high max", {"reasoning": {"effort": ["max", "high"]}})
    assert fields["high"] == {"reasoning": {"effort": "high"}}
    fields = check("openrouter", "vendor/id", "disabled enabled", {"reasoning": {"toggle": True}})
    assert fields["disabled"] == {"reasoning": {"enabled": False}}
    assert fields["enabled"] == {"reasoning": {"enabled": True}}


def test_reasoning():
    with subprocess.Popen(["node", "-e", BRIDGE], cwd=ROOT, encoding="utf-8",
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE) as node:
        call = partial(check, node)
        check_discovery(call)
        check_protocols(call)
    assert node.returncode == 0


if __name__ == "__main__":
    test_reasoning()
    print("Pulse reasoning options and request fields verified")
