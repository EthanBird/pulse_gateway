"""Check a real, same-user upgrade using exclusively synthetic local data."""

import argparse
import asyncio
import json
import os
import subprocess
import tempfile
from contextlib import asynccontextmanager
from pathlib import Path

import aiohttp
from aiohttp import web
from integration import EXE, ROOT, free_port

HOST = "127.0.0.1"
SAMPLE = "test-only-key-for-release-upgrade"
ADMIN = {"X-Pulse-UI": "1", "X-Pulse-Admin": "local-test-admin"}


@asynccontextmanager
async def gateway(exe, config, port):
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("PULSE_")}
    env.update(PULSE_ADMIN_TOKEN=ADMIN["X-Pulse-Admin"], NO_PROXY=HOST, no_proxy=HOST)
    proc = subprocess.Popen(
        [str(exe), "--config", str(config)], cwd=config.parent, env=env
    )
    try:
        async with aiohttp.ClientSession(
            f"http://{HOST}:{port}",
            headers=ADMIN,
            timeout=aiohttp.ClientTimeout(total=10),
        ) as http:
            for _ in range(200):
                if proc.poll() is not None:
                    raise RuntimeError(f"gateway exited with {proc.returncode}")
                try:
                    async with http.get("/healthz") as result:
                        if result.status == 200:
                            break
                except aiohttp.ClientError:
                    pass
                await asyncio.sleep(0.05)
            else:
                raise TimeoutError("gateway did not start")
            yield http
    finally:
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
            raise


async def exercise(old, new):
    seen = asyncio.Event()

    async def models(request):
        if request.headers.get("Authorization") != f"Bearer {SAMPLE}":
            raise web.HTTPUnauthorized()
        seen.set()
        return web.json_response({"data": [{"id": "local-example"}]})

    app = web.Application()
    app.router.add_get("/v1/models", models)
    runner = web.AppRunner(app)
    await runner.setup()
    try:
        upstream = free_port()
        await web.TCPSite(runner, HOST, upstream).start()
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as folder:
            config = Path(folder) / "config.json"
            port = free_port()
            demo = json.loads((ROOT / "demo.json").read_text(encoding="utf-8"))
            demo.update(listen=HOST, port=port, reload_secs=0)
            config.write_text(json.dumps(demo), encoding="utf-8")
            async with gateway(old, config, port) as http:
                payload = dict(
                    action="provider",
                    name="migrated",
                    base_url=f"http://{HOST}:{upstream}/v1",
                    template="custom",
                    auth="bearer",
                    protocol="openai",
                    models=[],
                    default_path="/chat/completions",
                    models_upstream="/models",
                    key_value=SAMPLE,
                )
                async with http.post("/admin/edit", json=payload) as result:
                    assert result.status == 200 and (await result.json())["ok"]
            previous = config.read_bytes()
            assert SAMPLE.encode() not in previous
            vault = Path(str(config) + ".pulse-secrets")
            files = list(vault.glob("*.dat"))
            assert files
            if os.name == "nt":
                assert all(SAMPLE.encode() not in item.read_bytes() for item in files)
            seen.clear()
            async with gateway(new, config, port) as http:
                async with http.get("/admin/state") as result:
                    state = await result.json()
                    assert SAMPLE not in json.dumps(state)
                    assert next(
                        row
                        for row in state["settings"]["providers"]
                        if row["name"] == "migrated"
                    )["has_key"]
                async with http.post(
                    "/admin/providers/test", json={"name": "migrated"}
                ) as result:
                    check = await result.json()
                    assert (
                        result.status == 200
                        and check["ok"]
                        and check["models"] == ["local-example"]
                    )
                assert seen.is_set()
            assert SAMPLE.encode() not in config.read_bytes()
            print("PASS previous config and credential store work with the C11 gateway")
    finally:
        await runner.cleanup()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--previous", type=Path, required=True)
    parser.add_argument("--exe", type=Path, default=EXE)
    opts = parser.parse_args()
    asyncio.run(exercise(opts.previous.resolve(), opts.exe.resolve()))
