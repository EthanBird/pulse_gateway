"""Loopback provider fixtures. Run python tests/providers.py [--exe PATH]."""

import argparse
import asyncio
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

import aiohttp
from aiohttp import web

from integration import EXE, free_port

HOST = "127.0.0.1"
ADMIN = {"X-Pulse-UI": "1", "X-Pulse-Admin": "fixture-admin"}
CLIENT = {"Authorization": "Bearer fixture-client"}
DIRECT = "fixture-direct-secret"
ENV_KEY = "fixture-environment-secret"
CHAT = {"model": "fixture", "messages": [{"role": "user", "content": "hello"}]}


def redacted(raw):
    for marker in (DIRECT, ENV_KEY, "fixture-client", "fixture-admin"):
        assert marker not in raw, "credential escaped the provider boundary"


class Upstream:
    def __init__(self):
        self.received = []
        self.release = asyncio.Event()

    async def handle(self, req):
        body = await req.json() if req.method == "POST" else None
        port = req.transport.get_extra_info("sockname")[1]
        self.received.append((port, req.path, req.headers.copy(), body))
        if req.path == "/v1/models":
            return web.json_response({"data": [{"id": "live"}, {"id": "sibling"}]})
        if req.path == "/v1/chat/completions":
            return web.json_response({"choices": [{"message": {"content": "ok"}}]})
        if req.path != "/v1/messages":
            raise web.HTTPNotFound()
        if body["model"] == "fail":
            # Diagnostics from the upstream are not safe to return verbatim.
            return web.json_response({"error": {"message": DIRECT}}, status=429)
        if not body.get("stream"):
            return web.json_response({
                "id": "msg_fixture", "type": "message", "role": "assistant",
                "content": [{"type": "text", "text": "answer"}],
                "stop_reason": "end_turn",
                "usage": {"input_tokens": 19, "output_tokens": 4},
            })
        response = web.StreamResponse(headers={"Content-Type": "text/event-stream"})
        await response.prepare(req)

        async def emit(kind, **data):
            event = json.dumps(dict(type=kind, **data), ensure_ascii=False)
            frame = f"event: {kind}\r\ndata: {event}\r\n\r\n".encode()
            split = frame.find("你".encode()) + 1
            if split:
                await response.write(frame[:split])
                await asyncio.sleep(.01)
            await response.write(frame[split:])

        await emit("message_start", message={"id": "msg_stream", "usage": {
            "input_tokens": 8, "cache_read_input_tokens": 2}})
        await emit("content_block_delta", index=0,
                   delta={"type": "text_delta", "text": "你好"})
        # Do not complete until the client has actually received the first delta.
        await asyncio.wait_for(self.release.wait(), timeout=8)
        await emit("message_delta", delta={"stop_reason": "end_turn"},
                   usage={"output_tokens": 3})
        await emit("message_stop")
        return response

    def check(self, port, path, auth, key=""):
        actual_port, actual_path, headers, body = self.received[-1]
        assert (actual_port, actual_path) == (port, path), actual_path
        fields = {k.lower(): v for k, v in headers.items()
                  if k.lower() in {"authorization", "api-key", "x-api-key"}}
        expected = {} if not key else {auth: key}
        if auth == "bearer" and key:
            expected = {"authorization": f"Bearer {key}"}
        assert fields == expected, "wrong upstream credential or header"
        assert "X-Pulse-Admin" not in headers and "X-Pulse-UI" not in headers
        if path == "/v1/messages":
            assert headers["anthropic-version"] == "2023-06-01"
        return body


async def exercise(http, config, upstream, first, second):
    async def request(path, data=None, headers=ADMIN, status=200):
        method = "POST" if data is not None else "GET"
        async with http.request(method, path, json=data, headers=headers) as res:
            text = await res.text()
            redacted(text)
            assert res.status == status, (path, res.status, text[:160])
            return json.loads(text)

    async def save(name, auth, port=first, protocol="openai", **extra):
        payload = dict(action="provider", name=name, base_url=f"http://{HOST}:{port}/v1",
                       template="custom", auth=auth, protocol=protocol, models=[],
                       default_path="/chat/completions", models_upstream="/models")
        assert (await request("/admin/edit", {**payload, **extra}))["ok"]
        redacted(config.read_text(encoding="utf-8"))
        state = await request("/admin/state")
        return next(p for p in state["settings"]["providers"] if p["name"] == name)

    async def chat(name, body=CHAT, status=200):
        return await request(f"/p/{name}/v1/chat/completions", body, CLIENT, status)

    await request("/admin/providers/test", {"name": "offline"}, CLIENT, 401)
    detected = await request("/admin/providers/detect", {"variables": [
        "PULSE_UP_TEST", "PULSE_ADMIN_TOKEN", "PULSE_UP_TEST", "PATH", "PULSE_UP_MISSING"]})
    assert detected == {"available": ["PULSE_UP_TEST"]}
    row = await save("alpha", "bearer", key_value=DIRECT)
    assert row["has_key"] and "api_key" not in row
    assert "vault:" not in json.dumps(row)
    vault = Path(str(config) + ".pulse-secrets")
    files = list(vault.glob("*.dat"))
    assert files
    if os.name == "nt":
        assert all(DIRECT.encode() not in file.read_bytes() for file in files)
    else:
        assert not vault.stat().st_mode & 0o077
        assert all(not file.stat().st_mode & 0o077 for file in files)
    probe = await request("/admin/providers/test", {"name": "alpha"})
    assert probe["ok"] and set(probe["models"]) == {"live", "sibling"}
    assert isinstance(probe["ms"], (int, float)) and probe["ms"] >= 0
    upstream.check(first, "/v1/models", "bearer", DIRECT)
    assert (await save("alpha", "bearer", models=["live"]))["has_key"]
    await chat("alpha")
    upstream.check(first, "/v1/chat/completions", "bearer", DIRECT)
    assert not (await save("alpha", "bearer", port=second))["has_key"]
    assert not any(file.exists() for file in files)
    await chat("alpha")
    upstream.check(second, "/v1/chat/completions", "bearer")
    print("PASS secret storage, redaction, discovery and endpoint change")

    for auth in ("none", "api-key", "x-api-key"):
        field = "" if auth == "none" else "env:PULSE_UP_TEST"
        row = await save("alpha", auth, api_key=field)
        assert row["has_key"] == bool(field)
        await chat("alpha")
        upstream.check(first, "/v1/chat/completions", auth, ENV_KEY if field else "")
    assert not (await save("alpha", "x-api-key", api_key=""))["has_key"]
    await chat("alpha")
    upstream.check(first, "/v1/chat/completions", "x-api-key")
    print("PASS bearer, none, api-key, x-api-key, environment and explicit clearing")

    await save("claude", "x-api-key", protocol="anthropic", key_value=DIRECT)
    history = [{"role": "system", "content": "be brief"}, *CHAT["messages"]]
    response = await chat("claude", {**CHAT, "messages": history, "max_tokens": 33})
    assert response["choices"][0]["message"]["content"] == "answer"
    assert response["usage"]["total_tokens"] == 23
    message = upstream.check(first, "/v1/messages", "x-api-key", DIRECT)
    assert message["system"] == "be brief" and message["max_tokens"] == 33
    assert message["messages"][0]["content"][0]["text"] == "hello"
    native = {**CHAT, "max_tokens": 50}
    raw = await request("/p/claude/v1/messages", native, CLIENT)
    assert raw["type"] == "message" and raw["content"][0]["text"] == "answer"
    assert upstream.check(first, "/v1/messages", "x-api-key", DIRECT) == native
    await chat("claude", {**CHAT, "model": "fail"}, 429)
    print("PASS Anthropic native Messages, Chat conversion and redacted upstream error")

    async with http.post("/p/claude/v1/chat/completions", headers=CLIENT,
                         json={**CHAT, "stream": True}) as res:
        assert res.status == 200 and res.content_type == "text/event-stream"
        chunks, done = [], 0
        try:
            async for line in res.content:
                if not line.startswith(b"data:"):
                    continue
                data = line[5:].strip()
                if data == b"[DONE]":
                    done += 1
                    continue
                chunk = json.loads(data)
                assert chunk["object"] == "chat.completion.chunk"
                chunks.append(chunk)
                if chunk["choices"][0]["delta"].get("content") == "你好":
                    upstream.release.set()
            assert upstream.release.is_set() and done == 1
        finally:
            upstream.release.set()
    assert {chunk["id"] for chunk in chunks} == {"msg_stream"}
    assert chunks[-1]["choices"][0]["finish_reason"] == "stop"
    usage = chunks[-1]["usage"]
    assert usage["prompt_tokens"] == 10 and usage["completion_tokens"] == 3
    assert usage["prompt_tokens_details"]["cached_tokens"] == 2
    stats = await request("/stats.json", headers=CLIENT)
    assert any(row["provider"] == "claude" and row["input"] == 10 and
               row["output"] == 3 and row["cached"] == 2 for row in stats["recent"])
    print("PASS incremental Anthropic SSE, split UTF-8 and usage accounting")


async def suite(exe):
    upstream = Upstream()
    app = web.Application()
    app.router.add_route("*", "/{path:.*}", upstream.handle)
    runner = web.AppRunner(app, access_log=None)
    await runner.setup()
    try:
        for _ in range(2):
            await web.TCPSite(runner, HOST, 0).start()
        ports = [address[1] for address in runner.addresses]
        with tempfile.TemporaryDirectory(prefix="pulse-providers-") as tmp:
            config = Path(tmp) / "case.json"
            port = free_port()
            config.write_text(json.dumps({
                "listen": HOST, "port": port, "reload_secs": 0,
                "providers": [{"name": "offline", "base_url": "demo://offline"}],
                "client_keys": [{"sha256": hashlib.sha256(b"fixture-client").hexdigest()}],
                "stats": {"enabled": True},
            }), encoding="utf-8")
            env = {k: v for k, v in os.environ.items()
                   if not k.upper().startswith("PULSE_") and not k.lower().endswith("_proxy")}
            env.update(PULSE_UP_TEST=ENV_KEY, PULSE_ADMIN_TOKEN=ADMIN["X-Pulse-Admin"],
                       NO_PROXY=HOST)
            log = Path(tmp) / "log"
            with log.open("wb") as out:
                proc = subprocess.Popen([str(exe), "--config", str(config), "--threads", "4"],
                                        cwd=tmp, env=env, stdout=out, stderr=subprocess.STDOUT)
                try:
                    async with aiohttp.ClientSession(f"http://{HOST}:{port}",
                            timeout=aiohttp.ClientTimeout(total=10)) as http:
                        for _ in range(100):
                            if proc.poll() is not None:
                                raise RuntimeError("gateway failed to start")
                            try:
                                async with http.get("/healthz") as res:
                                    if res.status == 200:
                                        break
                            except aiohttp.ClientError:
                                pass
                            await asyncio.sleep(.05)
                        else:
                            raise TimeoutError("gateway did not become ready")
                        await exercise(http, config, upstream, *ports)
                finally:
                    proc.terminate()
                    try:
                        proc.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                    redacted(log.read_text(encoding="utf-8", errors="replace"))
    finally:
        await runner.cleanup()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=EXE)
    asyncio.run(suite(parser.parse_args().exe.resolve()))
