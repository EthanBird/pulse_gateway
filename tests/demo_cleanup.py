"""Exercise demo removal and recovery with a loopback upstream and synthetic credentials."""

import argparse
import asyncio
import hashlib
import json
import tempfile
from pathlib import Path

from aiohttp import web

from integration import EXE, ROOT, free_port
from upgrade import HOST, SAMPLE, gateway

CLIENT = {"Authorization": "Bearer local-cleanup-client"}
CLIENT_KEYS = [{"sha256": hashlib.sha256(b"local-cleanup-client").hexdigest()}]
CHAT = "/v1/chat/completions"


async def request(http, path, payload=None, status=200, headers=None):
    method = "GET" if payload is None else "POST"
    async with http.request(method, path, json=payload, headers=headers) as result:
        raw = await result.text()
        assert SAMPLE not in raw and "vault:" not in raw
        assert result.status == status, (path, result.status, raw[:160])
        return json.loads(raw)


async def edit(http, action, status=200, **params):
    return await request(http, "/admin/edit", dict(action=action, **params), status)


def read(config):
    raw = config.read_text(encoding="utf-8")
    assert SAMPLE not in raw
    return json.loads(raw)


async def empty(http):
    settings = (await request(http, "/admin/state"))["settings"]
    assert settings["providers"] == [] and not settings.get("default_provider")
    assert not settings.get("demo") and not settings.get("model_routes")
    assert not settings.get("model_aliases") and len(settings["client_keys"]) == 1
    await request(http, "/v1/models", status=401)
    for path in ("/v1/models", "/models"):
        assert await request(http, path, headers=CLIENT) == {"object": "list", "data": []}
    await request(http, CHAT, {"model": "fast"}, 503, CLIENT)
    await request(http, "/p/OpenAI" + CHAT, {"model": "fast"}, 404, CLIENT)
    await request(http, "/admin/probe", {"model": "fast"}, 503)


async def exercise(exe, config, url, seen):
    port = free_port()
    common = dict(listen=HOST, port=port, reload_secs=0, client_keys=CLIENT_KEYS)
    demo = read(ROOT / "demo.json")
    # A dormant legacy field must never become a live fallback after deletion.
    demo.update(**common, upstream=url + "/dormant")
    config.write_text(json.dumps(demo), encoding="utf-8")
    async with gateway(exe, config, port) as http:
        await request(http, "/admin/edit", {"action": "remove_demo"}, 401,
                      {"X-Pulse-Admin": "incorrect"})
        assert read(config) == demo
        original = config.read_bytes()
        config.write_bytes(original + b"\n")
        await edit(http, "remove_demo", 409)
        assert config.read_bytes() == original + b"\n"
        config.write_bytes(original)
        result = await edit(http, "remove_demo")
        assert result["ok"] and result["removed"] == len(demo["providers"])
        assert read(config)["providers"] == [] and read(config)["client_keys"] == CLIENT_KEYS
        await empty(http)
    async with gateway(exe, config, port) as http:
        await empty(http)
        await edit(http, "provider", name="single", base_url="demo://only")
        await edit(http, "alias", name="temporary", model="stub")
        await edit(http, "remove", name="single")
        await empty(http)
        assert not seen
        item = dict(name="primary", base_url=url, models=["live"])
        before = config.read_bytes()
        for invalid in [None, 1, "true"]:
            await edit(http, "provider", 400, **item, auto_models=invalid)
        assert config.read_bytes() == before
        await edit(http, "provider", **item, auto_models=True)
        await edit(http, "provider", **item)
        settings = (await request(http, "/admin/state"))["settings"]
        assert settings["default_provider"] == "primary"
        assert settings["providers"][0]["auto_models"] is True
        await edit(http, "provider", **item, auto_models=False)
        assert read(config)["providers"][0]["auto_models"] is False
        assert await request(http, CHAT, {"model": "live"}, headers=CLIENT) == {"model": "live"}
        assert len(seen) == 1
    print("PASS demo removal, empty restart, no fallback, adding the first live provider")

    live = {"provider": "demo", "model": "live"}
    implicit = {"model": "original"}
    paused = dict(name="paused", base_url=url, disabled=True, static_headers={"X-Extra": "kept"})
    mixed = dict(**common, demo=True, stats={"enabled": True}, models_publish=["public"],
                 providers=[dict(name="first", baseUrl="demo://one"), paused,
                            dict(name="second", upstream="demo://two", disabled=True)],
                 model_aliases={"automatic": implicit, "timed": {"peak": implicit, "off_peak": implicit},
                                "other": {"provider": "second", "model": "other"}},
                 model_routes=[{"match": "one", "lane": "first"}, {"match": "two", "to": "second"},
                               {"match": "slow", "provider": "paused"}])
    config.write_text(json.dumps(mixed), encoding="utf-8")
    async with gateway(exe, config, port) as http:
        await edit(http, "provider", name="demo", base_url=url, models=["live"], key_value=SAMPLE)
        await edit(http, "alias", name="active", **live)
    mixed = read(config)
    mixed["model_aliases"].update(split={"peak": live, "off_peak": implicit},
                                  retained={"peak": live, "off_peak": live})
    config.write_text(json.dumps(mixed), encoding="utf-8")
    vault = Path(str(config) + ".pulse-secrets")
    credentials = {file: file.read_bytes() for file in vault.glob("*.dat")}
    assert credentials and mixed["providers"][-1]["api_key"].startswith("vault:")
    async with gateway(exe, config, port) as http:
        assert (await edit(http, "remove", name="first"))["removed"] == 1
        current = read(config)
        assert current["default_provider"] == "demo" and current["demo"]
        assert set(current["model_aliases"]) == {"active", "retained", "other"}
        assert current["model_routes"] == mixed["model_routes"][1:]
        await edit(http, "alias", name="after", model="live")
        assert (await edit(http, "remove_demo"))["removed"] == 1
        current = read(config)
        assert not current.get("demo") and current["default_provider"] == "demo"
        assert current["providers"] == [paused, mixed["providers"][-1]]
        assert set(current["model_aliases"]) == {"active", "retained", "after"}
        assert current["model_routes"] == mixed["model_routes"][2:]
        for key in ("client_keys", "stats", "models_publish"):
            assert current[key] == mixed[key]
        before = config.read_bytes()
        assert (await edit(http, "remove_demo"))["removed"] == 0
        await edit(http, "remove", 409, name="demo")
        assert config.read_bytes() == before
        assert all(file.read_bytes() == data for file, data in credentials.items())
        await request(http, CHAT, {"model": "active"}, headers=CLIENT)
        assert seen[-1] == ("Bearer " + SAMPLE, {"model": "live"})
    print("PASS single and bulk removal preserve live routes, aliases, private keys and settings")

    legacy = dict(**common, upstream="demo://legacy", model_aliases={"old": implicit})
    config.write_text(json.dumps(legacy), encoding="utf-8")
    async with gateway(exe, config, port) as http:
        assert (await edit(http, "remove", name="default"))["removed"] == 1
        await empty(http)
        assert "upstream" not in read(config)
    print("PASS deleting the last legacy demo provider")


async def suite(exe):
    seen = []

    async def handle(req):
        seen.append((req.headers.get("Authorization"), await req.json() if req.can_read_body else None))
        return web.json_response(seen[-1][1])

    app = web.Application()
    app.router.add_route("*", "/{path:.*}", handle)
    runner = web.AppRunner(app, access_log=None)
    await runner.setup()
    try:
        await web.TCPSite(runner, HOST, 0).start()
        url = f"http://{HOST}:{runner.addresses[0][1]}"
        with tempfile.TemporaryDirectory(prefix="pulse-demo-") as folder:
            await exercise(exe, Path(folder) / "case.json", url, seen)
    finally:
        await runner.cleanup()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=EXE)
    asyncio.run(suite(parser.parse_args().exe.resolve()))
