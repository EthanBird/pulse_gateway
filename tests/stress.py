"""Offline WS relay and hot reload stress checks. Run python tests/stress.py [--exe PATH]."""

import argparse
import asyncio
import hashlib
import json
import os
import subprocess
import tempfile
from contextlib import asynccontextmanager
from pathlib import Path

import aiohttp
from aiohttp import web
import websockets

from integration import EXE, ROOT, free_port

HOST = "127.0.0.1"
LIMIT = 16 * 1024**2
ADMIN = {"X-Pulse-UI": "1", "X-Pulse-Admin": "stress-admin"}


@asynccontextmanager
async def gateway(exe, cfg, workers):
    with tempfile.TemporaryDirectory(dir=ROOT / "build") as folder:
        path = Path(folder) / "config.json"
        path.write_text(json.dumps(cfg), encoding="utf-8")
        env = {k: v for k, v in os.environ.items() if not k.upper().startswith("PULSE_")}
        env.update(PULSE_ADMIN_TOKEN=ADMIN["X-Pulse-Admin"], PULSE_TEST_KEY="old")
        proc = subprocess.Popen(
            [str(exe), "--config", str(path), "--threads", str(workers)], cwd=folder, env=env
        )
        try:
            async with aiohttp.ClientSession(
                f"http://{HOST}:{cfg['port']}", timeout=aiohttp.ClientTimeout(total=40)
            ) as http:
                for _ in range(200):
                    if proc.poll() is not None:
                        raise RuntimeError(f"gateway exited on startup with {proc.returncode}")
                    try:
                        async with http.get("/healthz") as res:
                            if res.status == 200:
                                break
                    except aiohttp.ClientError:
                        pass
                    await asyncio.sleep(0.05)
                else:
                    raise TimeoutError("gateway startup")
                yield http, path
                assert proc.poll() is None, f"gateway exited with {proc.returncode}"
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    await asyncio.to_thread(proc.wait, 10)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                    raise
                # TerminateProcess on Windows bypasses the program's signal handler.
                if os.name != "nt":
                    assert proc.returncode == 0, proc.returncode


async def handshake(port):
    # Send upgrade and masked "abc" in one write to exercise the HTTP parser's retained tail.
    reader, writer = await asyncio.open_connection(HOST, port)
    try:
        request = (
            f"GET /p/mock/v1/responses HTTP/1.1\r\nHost: {HOST}:{port}\r\n"
            "Connection: Keep-Alive, Upgrade\r\nUpgrade: websocket\r\n"
            "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n"
        )
        writer.write(request.encode() + b"\x81\x83\x01\x02\x03\x04\x60\x60\x60")
        headers = await reader.readuntil(b"\r\n\r\n")
        assert headers.startswith(b"HTTP/1.1 101 "), headers
        assert b"Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=" in headers
        assert await reader.readexactly(5) == b"\x81\x03abc"
        writer.write(b"\x81\x01x")  # Unmasked client frame must close with protocol error.
        assert await reader.readexactly(4) == b"\x88\x02\x03\xea"
    finally:
        writer.close()
        await writer.wait_closed()
    print("PASS coalesced handshake, first frame and unmasked frame rejection")


def connect(uri):
    return websockets.connect(
        uri, compression=None, proxy=None, ping_interval=None, max_size=LIMIT, close_timeout=3
    )


async def fragments(uri):
    async with connect(uri) as ws:
        for payload in ("", b"", "世界" * 20000, os.urandom(5 * 1024**2)):
            await ws.send(payload)
            assert await ws.recv() == payload
        await ws.send(["UTF-8", "片", "段"])
        assert await ws.recv() == "UTF-8片段"
        await ws.send("fragment")
        assert await ws.recv() == "hello"
        await ws.send("burst")
        for i in range(300):
            assert await ws.recv() == str(i)
        pong = await ws.ping(b"check")
        await pong
        await ws.send("bye")
        await ws.wait_closed()
        assert (ws.close_code, ws.close_reason) == (1000, "bye")
    print("PASS empty, UTF-8, binary, fragmented and burst messages, ping and close")


async def exchange(peers, turn):
    async def talk(i, ws):
        data = bytes((turn, i)) * 512
        await ws.send(data)
        assert await ws.recv() == data, (turn, i)

    await asyncio.gather(*(talk(i, ws) for i, ws in enumerate(peers)))


async def relay(exe):
    paused, resume_up, resume_down, sending = (asyncio.Event() for _ in range(4))

    async def echo(ws):
        try:
            async for msg in ws:
                if msg == "fragment":
                    await ws.send(["he", "llo"])
                elif msg == "burst":
                    for i in range(300):
                        await ws.send(str(i))
                elif msg == "bye":
                    await ws.close(1000, "bye")
                elif msg == "slow":
                    ws.transport.pause_reading()
                    paused.set()
                    await resume_up.wait()
                    ws.transport.resume_reading()
                    data = await ws.recv()
                    await ws.send(hashlib.sha256(data).digest())
                    await resume_down.wait()
                    sending.set()
                    await ws.send(data)
                else:
                    await ws.send(msg)
        except websockets.ConnectionClosed:
            pass

    async with websockets.serve(
        echo, HOST, 0, compression=None, max_size=LIMIT, ping_interval=None, close_timeout=3
    ) as upstream:
        addr = f"{HOST}:{upstream.sockets[0].getsockname()[1]}"
        provider = dict(
            name="mock",
            base_url=f"http://{addr}",
            ws_base_url=f"ws://{addr}",
            ws_path="/responses",
            proxy_no_proxy=HOST,
        )
        port = free_port()
        cfg = dict(listen=HOST, port=port, providers=[provider], default_provider="mock")
        uri = f"ws://{HOST}:{port}/p/mock/v1/responses"
        async with gateway(exe, cfg, 2) as (http, _):
            await handshake(port)
            await fragments(uri)
            peers = []
            try:
                # Fill in batches so this tests live capacity, not the OS listen backlog.
                while len(peers) < 154:
                    batch = [connect(uri) for _ in range(min(16, 154 - len(peers)))]
                    peers.extend(await asyncio.gather(*batch))
                for turn in range(6):
                    await exchange(peers, turn)
                async with http.get("/healthz") as res:
                    assert res.status == 200
                print("PASS 154 concurrent WebSockets with two HTTP workers")

                # Suspend the actual transports, not just application-level reads.
                slow = peers[-1]
                bulk = os.urandom(12 * 1024**2)
                await slow.send("slow")
                await paused.wait()
                await slow.send(bulk)
                await exchange(peers[:16], 6)
                resume_up.set()
                assert await slow.recv() == hashlib.sha256(bulk).digest()
                slow.transport.pause_reading()
                try:
                    resume_down.set()
                    await sending.wait()
                    await exchange(peers[:16], 7)
                finally:
                    slow.transport.resume_reading()
                assert await slow.recv() == bulk
                await exchange([slow], 8)
                print("PASS 12 MiB bidirectional backpressure, 16 independent peers and recovery")
            finally:
                resume_up.set()
                resume_down.set()
                await asyncio.gather(*(ws.close() for ws in peers))


async def wait_reload(http, valid, revision=0):
    for _ in range(100):
        async with http.get("/healthz") as res:
            state = (await res.json())["reload"]
        if (not state["last_error"]) == valid and state["applied"] >= revision:
            return state["applied"]
        await asyncio.sleep(0.1)
    raise AssertionError(state)


async def reload_stress(exe):
    entered, release = asyncio.Event(), asyncio.Event()

    async def mock(req):
        lane = req.match_info["lane"]
        assert req.headers["Authorization"] == "Bearer upstream-" + lane
        sid = req.headers["X-Session"]
        if req.headers.get("Upgrade", "").lower() == "websocket":
            ws = web.WebSocketResponse()
            await ws.prepare(req)
            async for msg in ws:
                await ws.send_str(f"{lane}:{sid}:{msg.data}")
            return ws
        if req.path.endswith("/hold"):
            entered.set()
            await release.wait()
        return web.json_response(dict(lane=lane, sid=sid, data=await req.json()))

    app = web.Application()
    app.router.add_route("*", "/{lane}/{tail:.*}", mock)
    runner = web.AppRunner(app)
    await runner.setup()
    try:
        await web.TCPSite(runner, HOST, 0).start()
        addr = f"{HOST}:{runner.addresses[0][1]}"
        cfg = dict(
            listen=HOST,
            port=free_port(),
            reload_secs=1,
            stats={"enabled": True},
            default_provider="a",
            client_keys=[dict(key="env:PULSE_TEST_KEY", label="test")],
            providers=[
                dict(
                    name=name,
                    api_key="upstream-" + name,
                    session_header="X-Session",
                    base_url=f"http://{addr}/{name}",
                    ws_base_url=f"ws://{addr}/{name}",
                    ws_path="/responses",
                    proxy_no_proxy=HOST,
                )
                for name in ("a", "b")
            ],
        )
        async with gateway(exe, cfg, 6) as (http, path):
            def headers(sid, key="old"):
                return {"Authorization": "Bearer " + key, "X-Session": sid}

            async def infer(sid, url="/v1/chat/completions", key="old"):
                data = dict(model="m", value=sid)
                async with http.post(url, headers=headers(sid, key), json=data) as res:
                    assert res.status == 200, (res.status, await res.text())
                    body = await res.json()
                    assert body["sid"] == sid and body["data"] == data, body
                    assert body["lane"] in ("a", "b")
                    return body["lane"]

            async def reader(n):
                for i in range(80):
                    await infer(f"reader-{n}-{i}")

            async def edit(n):
                for i in range(24):
                    update = dict(action="default", name="ba"[(i + n) % 2])
                    async with http.post("/admin/edit", headers=ADMIN, json=update) as res:
                        # The other writer may already have published a newer snapshot.
                        assert res.status in (200, 409), (res.status, await res.text())
                        await res.read()

            async with http.ws_connect("/p/a/v1/responses", headers=headers("sticky")) as ws:
                async def turns(count):
                    for i in range(count):
                        await ws.send_str(str(i))
                        assert await ws.receive_str() == f"a:sticky:{i}"

                # Keep both a detached WS and a live request across revision changes.
                held = asyncio.create_task(infer("held", "/p/a/hold"))
                try:
                    await asyncio.wait_for(entered.wait(), 10)
                    await asyncio.gather(*(reader(i) for i in range(8)), edit(0), edit(1), turns(90))
                    revision = await wait_reload(http, True, 2)
                    saved = json.loads(path.read_text(encoding="utf-8"))["default_provider"]
                    path.write_text("{", encoding="utf-8")
                    assert await wait_reload(http, False) == revision
                    assert await infer("rollback") == saved
                    # New traffic must use b even while old a connections finish.
                    cfg["client_keys"][0]["key"] = "changed"
                    cfg["default_provider"] = "b"
                    cfg["providers"] = cfg["providers"][1:]
                    path.write_text(json.dumps(cfg), encoding="utf-8")
                    await wait_reload(http, True, revision + 1)
                    assert await infer("new", key="changed") == "b"
                    async with http.get("/v1/models", headers=headers("revoked")) as res:
                        assert res.status == 401, res.status
                    await turns(1)
                finally:
                    release.set()
                    assert await held == "a"
                print("PASS concurrent readers, editors, rollback, key rotation and live HTTP/WS")
    finally:
        await runner.cleanup()


async def main(exe):
    await asyncio.wait_for(relay(exe), timeout=90)
    await asyncio.wait_for(reload_stress(exe), timeout=60)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=EXE)
    asyncio.run(main(parser.parse_args().exe.resolve()))
