"""Offline Pulse template checks. Pass a jcode checkout for a source comparison."""

import json
from pathlib import Path
import re
import sys
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parents[1]
# 55 inference entries from jcode 8c262f1 plus 3 Pulse variants.
EXPECTED = set("""
302ai agy alibaba-coding-plan anthropic-api antigravity azure azure-entra baseten
bedrock belvedir celeris cerebras chutes claude comtegra conifer copilot cortecs
cursor deepinfra deepseek firmware fireworks fpt gemini gemini-api grok-build groq
huggingface jcode kimi lmstudio meta-muse minimax minimax-cn mistral moonshotai
muse-subscription nebius novita nvidia-nim ollama openai-api openai-codex
openai-compatible opencode opencode-go openrouter orcarouter perplexity scaleway
stackit togetherai venice xai xiaomi-mimo yolo-auto zai
""".split())
BRIDGES = set("antigravity azure-entra bedrock claude copilot cursor gemini grok-build muse-subscription".split())
OAUTH = {
    "openai-codex": ("openai", "codex", "https://chatgpt.com/backend-api/codex"),
    "agy": ("agy", "agy", "https://daily-cloudcode-pa.googleapis.com"),
}


def check_catalog():
    raw = (ROOT / "web/catalog.js").read_text(encoding="utf-8").strip()
    prefix = "window.PULSE_CATALOG = "
    assert raw.startswith(prefix) and raw.endswith(";")
    rows = json.loads(raw[len(prefix):-1])
    providers = {p["id"]: p for p in rows}
    assert len(providers) == len(rows) and providers.keys() == EXPECTED
    names, envs = {}, set()
    for key, p in providers.items():
        auth, url = p["auth"], p["base_url"]
        for name in [key, *p["aliases"]]:
            assert re.fullmatch(r"[a-z0-9._-]{1,64}", name) and name not in names, name
            names[name] = key
        assert p["label"] and p["group"] and re.search("[一-鿿]", p["description"]), key
        assert p["docs"].startswith("https://") and urlsplit(p["docs"]).hostname, key
        assert isinstance(p["models"], list) and all(isinstance(m, str) and m for m in p["models"])
        assert len(set(p["models"])) == len(p["models"]), key
        if key in BRIDGES:
            assert (auth, p["protocol"], url) == ("bridge", "bridge", ""), key
        elif key in OAUTH:
            assert (auth, p["protocol"], url) == OAUTH[key], key
        else:
            assert p["protocol"] == ("anthropic" if key == "anthropic-api" else "openai")
            assert p["default_path"] == "/chat/completions" and p["models_upstream"] == "/models"
            if key == "azure":
                assert not url and p["endpoint_env"] == "AZURE_OPENAI_ENDPOINT"
                assert p["model_env"] == "AZURE_OPENAI_MODEL" and auth == "api-key"
            elif key in ("ollama", "lmstudio"):
                assert auth == "none" and urlsplit(url).hostname == "localhost"
            else:
                dst = urlsplit(url)
                assert dst.scheme == "https" and dst.hostname and not dst.username, key
                assert not dst.query and not dst.fragment, key
                assert auth == ("x-api-key" if key == "anthropic-api" else "bearer"), key
        if key in BRIDGES or key in OAUTH:
            assert "default_path" not in p and "models_upstream" not in p, key
        if auth in {"bearer", "x-api-key", "api-key"}:
            assert re.fullmatch(r"PULSE_UP_[A-Z0-9_]+", p["env"]) and p["env"] not in envs, key
            envs.add(p["env"])
        else:
            assert p["env"] == "", key
    for key in ("opencode", "opencode-go"):
        assert providers[key]["session_header"] == "x-opencode-session"
    assert names["openai"] == names["codex"] == "openai-codex"
    assert names["google-one"] == "agy" and names["ai-studio"] == "gemini-api"
    assert names["muse"] == "meta-muse" and names["muse-sub"] == "muse-subscription"
    assert providers["minimax-cn"]["base_url"] == "https://api.minimaxi.com/v1"
    print(f"Pulse verified {len(rows)} templates, {len(names) - len(rows)} aliases, {len(BRIDGES)} bridges")
    return providers


def compare_source(providers, checkout):
    metadata = checkout / "crates/jcode-provider-metadata/src"
    text = "\n".join((metadata / name).read_text(encoding="utf-8")
                     for name in ("catalog.rs", "catalog/native_compat.rs", "muse.rs"))

    def entries(kind):
        for block in re.findall(r"= " + kind + r" \{(.*?)\n\};", text, re.S):
            yield re.search(r'\bid: "([^"]+)"', block)[1], block

    logins = dict(entries("LoginProviderDescriptor"))
    profiles = dict(entries("OpenAiCompatibleProfile"))
    assert len(logins) == 57 and len(profiles) == 45
    for name, body in logins.items():
        if name in ("google", "auto-import"):  # Gmail and credential import
            continue
        row = providers["openai-codex" if name == "openai" else name]
        aliases = re.findall(r'"([^"]+)"', re.search(r"aliases: &\[(.*?)\]", body, re.S)[1])
        assert set(aliases) <= set(row["aliases"]), name
    for name, body in profiles.items():
        if name == "muse-subscription":  # device grant needs a separate adapter
            continue
        if name == "opencode-go":
            # jcode's pinned Go entry predates the public inference API.
            assert 'api_base: "https://opencode.ai/zen/go/v1"' in body
            assert providers[name]["base_url"] == "https://opencode.ai/inference/go/openai/v1"
            assert providers[name]["models"] == []
            continue
        assert providers[name]["base_url"] == re.search(r'api_base: "([^"]+)"', body)[1], name
        model = re.search(r'default_model: Some\("([^"]+)"\)', body)
        if model:
            assert providers[name]["models"][0] == model[1], name
    print("jcode verified 55 model providers and aliases, 43 original endpoints, 1 current Go endpoint and 1 device-flow bridge")


if __name__ == "__main__":
    catalog = check_catalog()
    if len(sys.argv) > 1:
        compare_source(catalog, Path(sys.argv[1]))
