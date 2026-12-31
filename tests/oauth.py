"""OAuth integration against a local identity fixture, never a real account.

Build the gateway with PULSE_TEST_IDENTITY enabled and pass --exe PATH.
Uses loopback ports 1455 and 51121, plus a dynamic Agy fallback port.
"""

import argparse
import asyncio
import base64
from collections import Counter
import hashlib
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
from urllib.parse import parse_qs, urlencode, urlsplit

import aiohttp
from aiohttp import web

from integration import ROOT, free_port

HOST = "127.0.0.1"
ADMIN = {"X-Pulse-UI": "1", "X-Pulse-Admin": "fixture-admin-only"}
CLIENT = {"Authorization": "Bearer fixture-local-client"}
APP = "fixture-owner.apps.googleusercontent.com"
CODEX_APP = "fixture-openai-client"
SECRET = "fixture-app-secret"
CALLBACKS = {"openai": "http://localhost:1455/auth/callback",
             "agy": "http://127.0.0.1:51121/oauth-callback"}
CODEX = "chatgpt.com/backend-api/codex"
AGY = "daily-cloudcode-pa.googleapis.com"
MODELS = {"openai": "fixture-codex", "agy": "gemini-3"}
CODEX_VERSION = "0.180.0"
VISIBLE = [MODELS["openai"], "fixture-legacy", "fixture-model-field"]
EXTRA = [f"fixture-large-{i:03d}" for i in range(32)]
CATALOG = VISIBLE + EXTRA


def codex_catalog(shape):
    if shape == "forbidden":
        return web.json_response(
            {"error": {"message": "fixture-private-error: Bearer fixture-access-openai"}},
            headers={"X-Provider-Note": "fixture-private-error"}, status=403)
    entries = [{"slug": "codex-auto-review"},
               {"slug": "fixture-hidden", "visibility": "hide"},
               {"slug": "fixture-internal", "visibility": "none"}]
    if shape != "internal":
        entries += [{"slug": VISIBLE[0], "id": "backend-row-id", "visibility": "list",
                     "supported_in_api": False, "supported_reasoning_levels": [
                         {"effort": "low", "description": "fixture-private-error"},
                         {"effort": "xhigh"}], "default_reasoning_level": "low"},
                    {"id": VISIBLE[1]}, {"model": VISIBLE[2]}, {"slug": VISIBLE[0]}]
    if shape in ("nested", "data", "array"):
        entries.extend({"slug": slug, "visibility": "list"} for slug in EXTRA)
        if shape == "nested":
            return web.json_response({"data": {"models": entries}})
        return web.json_response({"data": entries} if shape == "data" else entries)
    return web.json_response({"models": entries})


def check_models(actual, expected):
    assert len(actual) == len(expected) and set(actual) == set(expected), actual


def confidential(text):
    for marker in (SECRET, "fixture-access-", "fixture-refresh-", "fixture-code-",
                   "fixture-local-client", "fixture-admin-only", "fixture-private-error"):
        assert marker not in text, "sensitive value escaped the gateway"


def sse(*events):
    body = "".join("data: " + json.dumps(e) + "\n\n" for e in events)
    return web.Response(text=body, content_type="text/event-stream")


class Identity:
    def __init__(self):
        self.calls = Counter()
        self.authorizations = {}
        self.error = None
        self.catalog = "initial"
        self.project_available = False
        self.partial = False

    async def handle(self, req):
        try:
            # Local administrative and client credentials must stay at Pulse.
            for name in ("X-Pulse-Admin", "X-Pulse-UI", "X-Api-Key", "Cookie"):
                assert name not in req.headers, name
            assert "fixture-local-client" not in str(req.headers)
            if req.path == "/auth.openai.com/oauth/token":
                return await self.token(req, "openai")
            if req.path == "/oauth2.googleapis.com/token":
                return await self.token(req, "agy")
            if req.path.startswith("/" + CODEX + "/"):
                return await self.codex(req)
            if req.path.startswith("/" + AGY + "/"):
                return await self.agy(req)
            raise AssertionError(f"unexpected fixture path {req.path}")
        except Exception as exc:
            self.error = exc
            return web.json_response({"error": "fixture validation failed"}, status=400)

    async def token(self, req, auth):
        assert req.method == "POST"
        data = await req.json() if req.content_type == "application/json" else await req.post()
        grant = data["grant_type"]
        query = self.authorizations[auth]
        assert data["client_id"] == query["client_id"]
        if auth == "agy":
            assert data["client_secret"] == SECRET
        if grant == "authorization_code":
            assert data["code"] == "fixture-code-" + auth
            assert data["redirect_uri"] == query["redirect_uri"]
            verifier = data["code_verifier"].encode("ascii")
            assert 43 <= len(verifier) <= 128
            challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier).digest()).rstrip(b"=")
            assert challenge.decode() == query["code_challenge"], "PKCE mismatch"
        else:
            assert auth == "openai" and grant == "refresh_token"
            assert data["refresh_token"] == "fixture-refresh-openai"
        self.calls[auth, grant] += 1
        assert self.calls[auth, grant] == 1, "duplicate token grant"
        short = auth == "openai" and grant == "authorization_code"
        token = dict(access_token="fixture-access-" + ("short" if short else auth),
                     token_type="Bearer", expires_in=30 if short else 3600)
        if grant == "authorization_code":
            token["refresh_token"] = "fixture-refresh-" + auth
            if auth == "openai":
                token["account_id"] = "mock-account"
        return web.json_response(token)

    async def codex(self, req):
        assert req.headers["ChatGPT-Account-Id"] == "mock-account"
        bearer = req.headers["Authorization"]
        if req.path == f"/{CODEX}/models":
            assert req.method == "GET" and req.query.getall("client_version") == [CODEX_VERSION]
            assert req.headers["version"] == CODEX_VERSION
            assert req.headers["Accept"] == "application/json" and "OpenAI-Beta" not in req.headers
            assert bearer in ("Bearer fixture-access-openai", "Bearer fixture-access-short")
            self.calls["openai", "models"] += 1
            return codex_catalog(self.catalog)
        assert req.method == "POST" and req.path == f"/{CODEX}/responses"
        assert bearer == "Bearer fixture-access-openai", "expired token reused"
        body = await req.json()
        assert body["model"] == MODELS["openai"] and body["stream"] is True and body["store"] is False
        assert "hello fixture" in json.dumps(body["input"])
        self.calls["openai", "inference"] += 1
        return sse({"type": "response.output_text.delta", "delta": "codex-ok"},
                   {"type": "response.completed", "response": {
                       "id": "resp_fixture", "status": "completed", "model": MODELS["openai"],
                       "output": [{"type": "message", "role": "assistant", "content": [
                           {"type": "output_text", "text": "codex-ok"}]}],
                       "usage": {"input_tokens": 4, "output_tokens": 2}}})

    async def agy(self, req):
        assert req.method == "POST" and req.headers["Authorization"] == "Bearer fixture-access-agy"
        assert "ChatGPT-Account-Id" not in req.headers
        rpc = req.path.removeprefix(f"/{AGY}/v1internal:")
        self.calls["agy", rpc] += 1
        if rpc == "loadCodeAssist":
            assert (await req.json())["metadata"]["ideType"] == "ANTIGRAVITY"
            if not self.project_available:
                return web.json_response({"cloudaicompanionProject": None})
            return web.json_response({"cloudaicompanionProject": {"id": "demo"}})
        if rpc == "fetchAvailableModels":
            assert (await req.json())["project"] == "demo"
            return web.json_response({"models": {MODELS["agy"]: {}}})
        assert rpc in ("generateContent", "streamGenerateContent")
        body = await req.json()
        assert body["project"] == "demo" and body["model"] == MODELS["agy"]
        assert "hello fixture" in json.dumps(body["request"]["contents"])
        response = {"response": {"candidates": [{
            "content": {"role": "model", "parts": [{"text": "agy-ok"}]},
            "finishReason": "STOP"}], "usageMetadata": {
                "promptTokenCount": 4, "candidatesTokenCount": 2, "totalTokenCount": 6}}}
        if rpc == "streamGenerateContent":
            assert req.query["alt"] == "sse"
            if self.partial:
                del response["response"]["candidates"][0]["finishReason"]
            return sse(response)
        return web.json_response(response)


async def exercise(http, base, config, identity, busy):
    async def request(path, headers, payload=None, expected=(200,), *, session=http):
        url = path if path.startswith("http://") else base + path
        method = "GET" if payload is None else "POST"
        async with session.request(method, url, headers=headers, json=payload, allow_redirects=False) as res:
            raw = await res.text()
            if identity.error:
                raise identity.error
            confidential(raw)
            confidential(str(res.headers))
            assert res.status in expected, (urlsplit(url).path, res.status, raw[:250])
            return raw

    async def admin(path, payload=None):
        return json.loads(await request("/admin/" + path, ADMIN, payload))

    async def start(who):
        auth = who["auth"]
        # Returning the worker to the idle queue immediately must be safe even
        # after starting a nested listener (including a failed first bind).
        if busy:
            async with aiohttp.ClientSession(timeout=http.timeout) as starter:
                r = json.loads(await request("/admin/oauth/start", ADMIN, who, session=starter))
            await asyncio.sleep(0.1)
        else:
            r = await admin("oauth/start", who)
        url = urlsplit(r["url"])
        assert url.scheme == "https"
        assert url.hostname == ("auth.openai.com" if auth == "openai" else "accounts.google.com")
        query = {k: v[0] for k, v in parse_qs(url.query).items()}
        assert query["response_type"] == "code" and query["code_challenge_method"] == "S256"
        assert query["state"] and query["code_challenge"] and "code_verifier" not in query
        assert query["redirect_uri"] == r["callback"]
        if auth == "agy" and (busy or auth in identity.authorizations):
            port = urlsplit(r["callback"]).port
            assert port and (not busy or port != 51121)
            assert r["callback"] == f"http://{HOST}:{port}/oauth-callback"
        else:
            assert r["callback"] == CALLBACKS[auth]
        assert r["flow"] and r["flow"] != query["state"] and r["expires_in"] > 0
        assert query["client_id"] == (APP if auth == "agy" else CODEX_APP)
        identity.authorizations[auth] = query
        assert (await admin("oauth/status", {"flow": r["flow"]}))["status"] == "pending"
        return {"flow": r["flow"], "url": r["callback"] + "?" + urlencode({
            "state": query["state"], "code": "fixture-code-" + auth})}

    codex = {"name": "codex-fixture", "auth": "openai"}
    agy = {"name": "google-fixture", "auth": "agy"}
    client = {"auth": "agy", "client_id": APP, "client_secret": SECRET}
    rejected = (400,)
    if busy:
        await admin("oauth/client", client)
        identity.project_available = True
        callback = await start(agy)
        # A manual submission must use the port that was actually registered.
        wrong = CALLBACKS["agy"] + "?" + urlsplit(callback["url"]).query
        await request("/admin/oauth/complete", ADMIN, {**callback, "url": wrong}, rejected)
        assert not identity.calls
        await request(callback["url"], {})
        assert (await admin("oauth/status", agy))["status"] == "connected"
        assert identity.calls["agy", "authorization_code"] == 1
        await admin("oauth/logout", agy)
        print("PASS busy Agy port falls back to a matching loopback callback and token redirect")
        return

    await request("/admin/oauth/start", CLIENT, codex, (401,))
    await request("/admin/oauth/start", {**ADMIN, "Origin": "https://example.invalid"},
                  codex, (401,))
    assert (await admin("oauth/status", agy))["configured"] is False
    await request("/admin/oauth/start", ADMIN, agy, (409,))
    wrong = await start(codex)
    await request("/admin/oauth/complete", ADMIN,
                  {**wrong, "url": wrong["url"].replace("/auth/callback?", "/other?")}, rejected)
    wrong["url"] = wrong["url"].replace("state=", "state=wrong-")
    await request("/admin/oauth/complete", ADMIN, wrong, rejected)
    assert not identity.calls, "wrong state triggered a token exchange"
    assert (await admin("oauth/status", codex))["status"] == "disconnected"
    if (await admin("oauth/status", {"flow": wrong["flow"]}))["status"] == "pending":
        await admin("oauth/cancel", {"flow": wrong["flow"]})
    cancelled = await start(codex)
    await admin("oauth/cancel", {"flow": cancelled["flow"]})
    await request("/admin/oauth/complete", ADMIN, cancelled, rejected)
    assert not identity.calls, "cancelled login still redeemed a code"
    print("PASS administrator checks, invalid state and cancellation")

    await admin("oauth/client", client)
    assert (await admin("oauth/status", agy))["configured"] is True
    # A successful Google token exchange alone does not grant access to Agy.
    denied = await start(agy)
    await request(denied["url"], {}, expected=(400,))
    assert (await admin("oauth/status", {"flow": denied["flow"]}))["status"] == "failed"
    assert (await admin("oauth/status", agy))["status"] == "disconnected"
    assert identity.calls["agy", "authorization_code"] == identity.calls["agy", "loadCodeAssist"] == 1
    assert not identity.calls["agy", "fetchAvailableModels"]
    identity.calls.clear()
    identity.project_available = True
    print("PASS automatic Agy callback rejects an account without a Cloud Code project")

    for who, template, protocol, origin in (
        (codex, "openai-codex", "codex", CODEX), (agy, "agy", "agy", AGY)
    ):
        auth, name = who["auth"], who["name"]
        callback = await start(who)
        if auth == "openai":
            # No admin header travels with a browser's loopback redirect.
            await request(callback["url"], {})
        else:
            await admin("oauth/complete", callback)
        assert (await admin("oauth/status", {"flow": callback["flow"]}))["status"] == "connected"
        profile = await admin("oauth/status", who)
        assert profile["status"] == "connected"
        if auth == "openai":
            check_models(profile["models"], VISIBLE)
            identity.catalog = "nested"
        await request("/admin/oauth/complete", ADMIN, callback, rejected)
        assert identity.calls[auth, "authorization_code"] == 1, "callback replay"
        provider = {**who, "action": "provider", "template": template,
                    "protocol": protocol, "base_url": "https://" + origin, "models": []}
        await request("/admin/edit", ADMIN, {**provider, "base_url": base}, (409,))
        await admin("edit", provider)
        before = identity.calls["openai", "models"]
        probes = await asyncio.gather(*(admin("providers/test", {"name": name}) for _ in range(3)))
        if auth == "openai":
            # Even for long catalogs, each concurrent admin probe must make
            # exactly one upstream request.
            assert len(json.dumps(CATALOG).encode()) > 256
            assert identity.calls["openai", "models"] == before + len(probes)
        for probe in probes:
            assert probe["ok"] and MODELS[auth] in probe["models"] and probe["ms"] >= 0, probe
            if auth == "openai":
                check_models(probe["models"], CATALOG)
                assert probe["details"][0] == {
                    "id": VISIBLE[0], "type": "chat", "reasoning": {
                        "supported": True, "effort": ["low", "xhigh"],
                        "default": {"type": "effort", "value": "low"}}}
        directory = json.loads(await request("/p/" + name + "/v1/models", CLIENT))
        assert MODELS[auth] in {item["id"] for item in directory["data"]}
        state = await admin("state")
        saved = next(row for row in state["settings"]["providers"] if row["name"] == name)
        assert saved["auth"] == auth and saved["oauth_status"] == "connected"
        confidential(config.read_text(encoding="utf-8"))
    assert identity.calls["openai", "models"] and identity.calls["agy", "fetchAvailableModels"]
    assert identity.calls["agy", "loadCodeAssist"]
    print("PASS automatic and manual callbacks, replay protection, model discovery and provider saves")

    target = {"name": codex["name"]}
    for shape in ("data", "array"):
        identity.catalog = shape
        check_models((await admin("providers/test", target))["models"], CATALOG)
    for shape, code in (("forbidden", "forbidden"), ("internal", "no_visible_models")):
        identity.catalog = shape
        before = identity.calls["openai", "models"]
        raw = await request("/admin/providers/test", ADMIN, target, (502,))
        error = json.loads(raw)["error"]
        assert error["code"] == code and error["message"], error
        profile = await admin("oauth/status", codex)
        assert profile["status"] == "connected"
        check_models(profile["models"], CATALOG)
        directory = json.loads(await request("/p/codex-fixture/v1/models", CLIENT))
        check_models([m["id"] for m in directory["data"]], CATALOG)
        assert identity.calls["openai", "models"] == before + 1
    print("PASS versioned Codex catalogs, visibility, redacted errors and cache retention")

    first = "/p/codex-fixture/v1/responses"
    payload = {"input": "hello fixture", "model": MODELS["openai"], "stream": True}
    await request(first, {}, payload, (401,))
    text = await request(first, CLIENT, payload)
    assert "codex-ok" in text and "response.completed" in text
    assert identity.calls["openai", "refresh_token"] == identity.calls["openai", "inference"] == 1
    chat = {"messages": [{"role": "user", "content": "hello fixture"}]}
    for who, answer in ((codex, "codex-ok"), (agy, "agy-ok")):
        body = {**chat, "model": MODELS[who["auth"]]}
        path = "/p/" + who["name"] + "/v1/chat/completions"
        reply = json.loads(await request(path, CLIENT, {**body, "stream": False}))
        assert reply["choices"][0]["message"]["content"] == answer, reply
        stream = await request(path, CLIENT, {**body, "stream": True})
        assert answer in stream and "delta" in stream and "[DONE]" in stream, stream
    assert identity.calls["openai", "inference"] == 3
    assert identity.calls["agy", "generateContent"] == identity.calls["agy", "streamGenerateContent"] == 1
    print("PASS token refresh, Codex Responses SSE, Codex and Agy chat JSON/SSE")

    identity.partial = True
    async with http.post(base + "/p/google-fixture/v1/chat/completions", headers=CLIENT,
                         json={**chat, "model": MODELS["agy"], "stream": True}) as res:
        assert res.status == 200
        try:
            async for line in res.content:
                assert b"[DONE]" not in line
        except aiohttp.ClientPayloadError:
            pass
        else:
            raise AssertionError("missing finishReason must not be treated as stream completion")
    print("PASS truncated Agy stream omits the completion marker and closes the connection")

    vault = Path(str(config) + ".pulse-secrets")
    entries = set(vault.glob("*.dat"))
    assert len(entries) == 3, "expected two account records and one OAuth client"
    if os.name != "nt":
        assert vault.is_dir() and not (vault.stat().st_mode & 0o077)
        assert all(not (p.stat().st_mode & 0o077) for p in entries)
    for who in (codex, agy):
        await admin("oauth/logout", who)
        remaining = set(vault.glob("*.dat"))
        assert remaining < entries and len(remaining) == len(entries) - 1
        entries = remaining
        assert (await admin("oauth/status", who))["status"] == "disconnected"
        before = identity.calls.copy()
        path = "/p/" + who["name"] + "/v1/chat/completions"
        await request(path, CLIENT, {**chat, "model": MODELS[who["auth"]]}, (503,))
        assert identity.calls == before, "logged-out provider still used an upstream"
    await admin("state")
    confidential(config.read_text(encoding="utf-8"))
    print("PASS private credentials, redaction and logout")


async def suite(exe, busy=False, scenario=exercise):
    if b"PULSE_TEST_PORT" not in exe.read_bytes():
        raise SystemExit("Use a test executable built with PULSE_TEST_IDENTITY")
    identity = Identity()
    app = web.Application()
    app.router.add_route("*", "/{tail:.*}", identity.handle)
    runner = web.AppRunner(app, access_log=None)
    await runner.setup()
    try:
        await web.TCPSite(runner, HOST, 0).start()
        mock_port = runner.addresses[0][1]
        with tempfile.TemporaryDirectory(prefix="pulse-oauth-") as temp:
            config = Path(temp) / "case.json"
            port = free_port()
            base = f"http://{HOST}:{port}"
            config.write_text(json.dumps({
                "listen": HOST, "port": port, "reload_secs": 0,
                "client_keys": [{"label": "fixture", "sha256": hashlib.sha256(
                    b"fixture-local-client").hexdigest()}],
                "providers": [{"name": "offline", "base_url": "demo://offline"}],
            }), encoding="utf-8")
            env = {k: v for k, v in os.environ.items()
                   if not k.upper().startswith("PULSE_") and not k.lower().endswith("_proxy")}
            env.update(PULSE_ADMIN_TOKEN=ADMIN["X-Pulse-Admin"], PULSE_TEST_PORT=str(mock_port),
                       PULSE_OPENAI_CLIENT_ID=CODEX_APP,
                       ALL_PROXY=f"http://{HOST}:{mock_port}", NO_PROXY="localhost,127.0.0.1,::1")
            log = Path(temp) / "gateway.log"
            with log.open("wb") as out:
                proc = subprocess.Popen([str(exe), "--config", str(config), "--threads", "4"],
                                        cwd=temp, env=env, stdout=out, stderr=subprocess.STDOUT)
                try:
                    async with aiohttp.ClientSession(timeout=aiohttp.ClientTimeout(total=10)) as http:
                        for _ in range(100):
                            if proc.poll() is not None:
                                raise RuntimeError("fixture gateway exited before startup")
                            try:
                                async with http.get(base + "/healthz") as res:
                                    if res.status == 200:
                                        break
                            except aiohttp.ClientError:
                                pass
                            await asyncio.sleep(.05)
                        else:
                            raise RuntimeError("fixture gateway did not become ready")
                        await scenario(http, base, config, identity, busy)
                        async with http.get(base + "/healthz") as res:
                            assert res.status == 200
                except Exception:
                    # Report startup or worker failures without printing auth data.
                    try:
                        code = proc.wait(timeout=1)
                    except subprocess.TimeoutExpired:
                        pass
                    else:
                        print(f"OAuth fixture exited with code 0x{code & 0xffffffff:08x}")
                    raise
                finally:
                    proc.terminate()
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                    confidential(log.read_text(encoding="utf-8", errors="replace"))
    finally:
        await runner.cleanup()


async def main(exe):
    # Isolate the fallback listener from the default callback lifecycle.
    with socket.socket() as occupied:
        if os.name == "nt":
            occupied.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        else:
            # Ignore TIME_WAIT after a recent test, but own the live listener.
            occupied.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        occupied.bind((HOST, 51121))
        occupied.listen()
        await suite(exe, busy=True)
    await suite(exe)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=ROOT / "build/providers/fixture")
    asyncio.run(main(parser.parse_args().exe.resolve()))
