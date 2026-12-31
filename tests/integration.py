"""End-to-end with isolated ports, no external calls or user credentials."""

import asyncio, hashlib, json, os, socket, subprocess, time, sys, tempfile
from pathlib import Path
import aiohttp
from aiohttp import web

ROOT = Path(__file__).resolve().parents[1]
EXE = ROOT / "build" / ("pulse.exe" if os.name == "nt" else "pulse")


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


async def suite():
    frames, requests = [], []
    src = free_port()

    async def mock(req):
        if req.headers.get("Upgrade", "").lower() == "websocket":
            ws = web.WebSocketResponse()
            await ws.prepare(req)
            async for msg in ws:
                if msg.data == "ping":
                    await ws.send_str("pong")
                    continue
                frame = msg.json()
                frames.append((id(ws), frame))
                await ws.send_json(
                    {"type": "response.created", "response": {"id": "r"}}
                )
                await ws.send_json(
                    {
                        "type": "response.completed",
                        "response": {
                            "id": "r",
                            "status": "completed",
                            "usage": {"input_tokens": 2},
                        },
                    }
                )
            return ws
        body = await req.read()
        if req.path.endswith("/models"):
            return web.json_response({"data": [{"id": "live"}, {"id": "second"}]})
        if req.path.endswith("/bench"):
            return web.Response(body=b'{"choices":[]}', content_type="application/json")
        requests.append((req.path_qs, req.headers, body))
        if req.path.endswith("/events"):
            res = web.StreamResponse(headers={"Content-Type": "text/event-stream"})
            await res.prepare(req)
            await res.write(b'data: {"choices":[{"delta":{"content":"Hi"}}]}\n\n')
            await asyncio.sleep(0.12)
            await res.write(
                b'data: {"choices":[],"usage":{"prompt_tokens":31,"completion_tokens":4,"prompt_tokens_details":{"cached_tokens":21}}}\n\ndata: [DONE]\n\n'
            )
            return res
        if req.path.endswith("/bad"):
            return web.Response(status=429, body=b"overloaded")
        return web.Response(body=body, content_type="application/json")

    app = web.Application(client_max_size=32 * 1024**2)
    app.router.add_route("*", "/{path:.*}", mock)
    runner = web.AppRunner(app)
    await runner.setup()
    await web.TCPSite(runner, "127.0.0.1", src).start()
    port = free_port()
    base = f"http://127.0.0.1:{port}"
    upstream = f"127.0.0.1:{src}"
    cfg = dict(
        port=port,
        providers=[
            dict(
                name="alpha",
                base_url=f"http://{upstream}/v1",
                api_key="env:PULSE_UP_TEST",
                ws_base_url=f"ws://{upstream}",
                ws_path="/ws",
                session_header="X-Session",
                static_headers={"X-Company": "demo"},
                proxy_no_proxy="127.0.0.1",
                models=["static"],
            ),
            dict(
                name="beta",
                base_url=f"http://{upstream}/beta",
                proxy_no_proxy="127.0.0.1",
            ),
        ],
        model_routes=[{"match": "deep", "lane": "beta"}],
        model_aliases={"fast": {"provider": "alpha", "model": "pro"}},
        stats={"enabled": True},
        models_include_upstream=True,
        reload_secs=1,
        ws_http_bridge=True,
        client_keys=[
            dict(sha256="file:check.sha", allow=["127.0.0.0/8"], label="team"),
            dict(key="expired", expires=1),
            dict(key="other", allow=["10.0.0.0/8"]),
        ],
    )
    with tempfile.TemporaryDirectory(dir=ROOT / "build") as td:
        f = Path(td) / "case.json"

        def save():
            f.write_text(json.dumps(cfg))

        save()
        keyfile = Path(td) / "check.sha"
        keyfile.write_text(hashlib.sha256(b"test-key").hexdigest())
        proc = subprocess.Popen(
            [str(EXE), "--config", str(f)],
            cwd=td,
            env=dict(
                os.environ, PULSE_UP_TEST="for-upstream", PULSE_ADMIN_TOKEN="admin-test"
            ),
        )
        try:
            h = {"Authorization": "Bearer test-key", "X-Session-Seed": "thread-1"}
            admin = {"X-Pulse-UI": "1", "X-Pulse-Admin": "admin-test"}
            async with aiohttp.ClientSession(
                base, timeout=aiohttp.ClientTimeout(total=10)
            ) as s:
                for _ in range(100):
                    if proc.poll() is not None:
                        raise RuntimeError("startup failed")
                    try:
                        if (await s.get("/healthz")).status == 200:
                            break
                    except aiohttp.ClientError:
                        await asyncio.sleep(0.05)
                for key in ["", "expired", "other"]:
                    assert (
                        await s.get(
                            "/v1/models",
                            headers={"X-Api-Key": key, "X-Forwarded-For": "10.0.0.1"},
                        )
                    ).status == 401
                assert (await s.get("/admin/state", headers=h)).status == 401
                assert (
                    await s.get(
                        "/admin/state",
                        headers={**admin, "Origin": "http://example.org"},
                    )
                ).status == 401
                resp = await s.get("/admin/state", headers=admin)
                assert "for-upstream" not in await resp.text()
                catalog = await (await s.get("/v1/models", headers=h)).json()
                assert {v["id"] for v in catalog["data"]} == {
                    "live",
                    "second",
                    "static",
                    "fast",
                }, catalog
                print("PASS auth, CIDR, expiry, redaction, catalog")
                raw = b' { "model" : "fast",  "messages" : [{"role":"user","content":"fast"}]} '
                scoped = await s.post(
                    "/p/alpha/v1/chat/completions?test=1", data=raw, headers=h
                )
                assert await scoped.read() == raw
                path, headers, data = requests[-1]
                assert (
                    path == "/v1/chat/completions?test=1"
                    and headers["Authorization"] == "Bearer for-upstream"
                    and headers["X-Company"] == "demo"
                )
                sid = headers["X-Session"]
                plain = await s.post("/v1/chat/completions", data=raw, headers=h)
                assert await plain.read() == raw.replace(b'"fast"', b'"pro"', 1)
                assert requests[-1][1]["X-Session"] == sid
                await s.post(
                    "/v1/chat/completions", json={"model": "deepseek"}, headers=h
                )
                assert (
                    requests[-1][0] == "/beta/v1/chat/completions"
                    and "Authorization" not in requests[-1][1]
                )
                print(
                    "PASS scoped raw body, query, alias, headers, sessions and routing"
                )
                a = time.monotonic()
                resp = await s.post("/v1/events", headers=h, json={"stream": True})
                first = await resp.content.readline()
                assert b"Hi" in first and time.monotonic() - a < 0.11
                assert b"[DONE]" in await resp.read()
                folded = await s.post("/v1/events", headers=h, json={"stream": False})
                assert (await folded.json())["choices"][0]["message"]["content"] == "Hi"
                bad = await s.get("/v1/bad", headers=h)
                assert bad.status == 429 and await bad.read() == b"overloaded"
                stats = await (await s.get("/stats.json", headers=h)).json()
                assert (
                    stats["input"] == 62
                    and stats["cached"] == 42
                    and stats["errors"] == 1
                ), stats
                print("PASS SSE first byte, folding, counters, 429 propagation")
                for i in range(2):
                    r = await s.post(
                        "/v1/responses",
                        headers=h,
                        json={"model": "m", "input": [1, 2][: i + 1], "stream": i == 0},
                    )
                    b = await r.text()
                    assert r.status == 200 and (
                        "event: response.completed" in b
                        if not i
                        else json.loads(b)["id"] == "r"
                    ), (r.status, b)
                assert (
                    frames[0][0] == frames[1][0]
                    and frames[1][1]["input"] == [2]
                    and frames[1][1]["previous_response_id"] == "r"
                ), frames
                async with s.ws_connect("/v1/responses", headers=h) as ws:
                    await ws.send_str("ping")
                    assert (await ws.receive(timeout=5)).data == "pong"
                print("PASS persistent WS, continuation, live WS relay")
                if "--bench" in sys.argv:
                    await bench(s, h)
                f.write_text("{")
                await asyncio.sleep(1.4)
                health = await (await s.get("/healthz")).json()
                assert (
                    health["reload"]["last_error"]
                    and (await s.get("/v1/models", headers=h)).status == 200
                )
                save()
                keyfile.write_text(hashlib.sha256(b"rotated").hexdigest())
                await asyncio.sleep(1.4)
                assert (await s.get("/v1/models", headers=h)).status == 401
                assert (
                    await s.get("/v1/models", headers={"X-Api-Key": "rotated"})
                ).status == 200
                edit = await s.post(
                    "/admin/edit",
                    headers=admin,
                    json={"action": "default", "name": "beta"},
                )
                assert edit.status == 200, await edit.text()
                assert json.loads(f.read_text())["default_provider"] == "beta"
                assert (
                    await s.post(
                        "/admin/edit",
                        headers=admin,
                        json={"action": "remove", "name": "alpha"},
                    )
                ).status == 409
                assert len(json.loads(f.read_text())["providers"]) == 2
                print("PASS bad reload rollback, key rotation, atomic admin writes")
        finally:
            proc.terminate()
            try:
                proc.wait(3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
            await runner.cleanup()


async def bench(s, h):
    payload = b'{"value":"' + b"x" * 32756 + b'"}'
    latencies = []

    async def worker(n):
        for _ in range(n):
            t = time.perf_counter()
            async with s.post("/p/alpha/v1/bench", data=payload, headers=h) as r:
                assert r.status == 200 and await r.read() == b'{"choices":[]}'
            latencies.append((time.perf_counter() - t) * 1000)

    await asyncio.gather(*(worker(10) for _ in range(16)))
    latencies.clear()
    start = time.perf_counter()
    await asyncio.gather(*(worker(150) for _ in range(16)))
    duration = time.perf_counter() - start
    latencies.sort()
    print(
        "32KiB concurrency 16, 2400 ok, %.0f req/s, p50 %.2f ms, p99 %.2f ms"
        % (2400 / duration, latencies[1200], latencies[2376])
    )


if __name__ == "__main__":
    asyncio.run(suite())
