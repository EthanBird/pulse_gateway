"""Loopback model discovery, durable synchronization, and routing checks."""

import argparse
import asyncio
import hashlib
import json
import tempfile
from pathlib import Path

from aiohttp import ClientTimeout, web

from integration import EXE, free_port
from upgrade import ADMIN, HOST, gateway

SYNC = "/admin/providers/sync"
TEST = "/admin/providers/test"
CHAT = "/v1/chat/completions"
CLIENT = {"Authorization": "Bearer local-discovery-client"}
PROBE_HEADER = "X-Pulse-Probe-Provider"
SECRET = "synthetic-discovery-key"
PRIVATE = "fixture-private-metadata"
ALPHA = ["new-a", "vector", "think", "shared-v2", "common-v2", "force-model", "force-alias"]
BETA = ["new-b-v2", "shared-v2", "common-v2"]
REASON = {"supported": True, "toggle": False, "effort": ["low", "high"],
          "default": {"type": "effort", "value": "high"}}


class Upstream:
    def __init__(self):
        self.catalogs = {
            "alpha": {"data": [
                {"id": "new-a", "recommended_api": "responses", "base_url": PRIVATE,
                 "capabilities": {"reasoning": {**REASON, "note": PRIVATE,
                                                "effort": ["low", "low", PRIVATE, "high"]}}},
                {"id": "new-a", "type": "image"},
                {"name": "vector", "type": "embedding", "recommended_api": PRIVATE, "reasoning": False},
                {"id": "think", "supported_reasoning_levels": [{"effort": "medium", "note": PRIVATE},
                                                               {"effort": "max"}],
                 "default_reasoning_level": "medium"},
                *ALPHA[3:], None, {}, "", "bad\nvalue", "x" * 257,
            ]},
            "beta": {"models": [
                {"id": "new-b-v2", "reasoning": {
                    "mandatory": True, "default_enabled": True, "default_effort": "high",
                    "supported_efforts": ["none", "low", "high"]}},
                {"id": "shared-v2", "reasoning": {"default_enabled": False}},
                "common-v2", "filtered", {"id": "shared-v2"},
            ]},
            "main": [{"id": "manual-preview"}],
        }
        self.fetches = []
        self.chats = []
        self.pending = {}

    def hold(self, name):
        self.pending[name] = (asyncio.Event(), asyncio.Event())
        return self.pending[name]

    async def handle(self, req):
        name = req.match_info["name"]
        assert not any(k.lower().startswith("x-pulse-") for k in req.headers)
        assert req.headers["Authorization"] == "Bearer " + SECRET
        assert req.headers["X-Local"] == "custom-fixture-header"
        if req.method == "POST":
            body = await req.json()
            self.chats.append((name, body))
            return web.json_response({"provider": name, "model": body["model"]})
        self.fetches.append(name)
        if name in self.pending:
            started, release = self.pending.pop(name)
            started.set()
            await release.wait()
        data = self.catalogs[name]
        if isinstance(data, web.Response):
            return data
        return web.json_response(data, headers={"X-Vendor-Metadata": PRIVATE})


async def request(http, path, body=None, status=200, headers=None):
    # The gateway's own upstream model query timeout is 15 seconds.
    async with http.request("POST" if body is not None else "GET", path, json=body,
                            headers=headers, timeout=ClientTimeout(total=25)) as res:
        raw = await res.text()
        for value in (SECRET, PRIVATE, ADMIN["X-Pulse-Admin"], "file:up.key", "custom-fixture-header"):
            assert value not in raw and value not in str(res.headers), "internal field leaked"
        assert res.status == status, (path, res.status, raw[:160])
        return json.loads(raw)


async def sync(http, config, mock, expected):
    original = config.read_bytes()
    await request(http, SYNC, {"name": "alpha"}, 401, {"X-Pulse-Admin": "wrong"})
    await request(http, SYNC, {"name": "missing"}, 404)
    await request(http, SYNC, {"name": "paused"}, 409)
    await request(http, SYNC, {"name": "main"}, 409)
    assert not mock.fetches
    preview = await request(http, TEST, {"name": "main"})
    assert preview["models"] == ["manual-preview"] and "changed" not in preview
    await request(http, TEST, {"name": "alpha"})
    assert mock.fetches == ["main", "alpha"] and config.read_bytes() == original

    # Both requests take their snapshots before an independent settings edit.
    gates = [mock.hold(name) for name in ("alpha", "beta")]
    tasks = [asyncio.create_task(request(http, SYNC, {"name": name})) for name in ("alpha", "beta")]
    try:
        await asyncio.wait_for(asyncio.gather(*(start.wait() for start, _ in gates)), timeout=5)
        await request(http, "/admin/edit", {"action": "stats", "enabled": True})
    finally:
        for _, release in gates:
            release.set()
    alpha, beta = await asyncio.gather(*tasks)
    assert all(row["ok"] and row["changed"] and row["ms"] >= 0 for row in (alpha, beta))
    assert alpha["models"] == ALPHA and beta["models"] == BETA
    by_id = {row["id"]: row for row in alpha["details"]}
    assert by_id["new-a"] == {"id": "new-a", "type": "chat", "api": "responses", "reasoning": REASON}
    assert by_id["vector"] == {"id": "vector", "type": "embedding", "reasoning": {"supported": False}}
    assert by_id["think"]["reasoning"] == {
        "supported": True, "effort": ["medium", "max"], "default": {"type": "effort", "value": "medium"}}
    assert beta["details"] == [
        {"id": "new-b-v2", "type": "chat", "reasoning": REASON},
        {"id": "shared-v2", "type": "chat", "reasoning": {"supported": True, "toggle": True}},
    ]
    expected["stats"]["enabled"] = True
    expected["providers"][0]["models"] = ALPHA
    expected["providers"][1]["models"] = BETA
    assert json.loads(config.read_text(encoding="utf-8")) == expected
    state = await request(http, "/admin/state")
    revision = state["health"]["reload"]["applied"]
    assert (await request(http, SYNC, {"name": "alpha"}))["changed"] is False
    assert (await request(http, "/healthz"))["reload"]["applied"] == revision
    print("PASS read-only discovery, capability filtering, concurrent writes and unchanged revisions")


async def routes(http, mock):
    async def check(model, owner, target=None, explicit=None):
        before = len(mock.chats)
        args = {"model": model}
        if explicit:
            args["provider"] = explicit
        expected = {"provider": owner, "model": target or model}
        assert await request(http, "/admin/resolve", args) == expected
        assert len(mock.chats) == before
        body = {"model": model, "messages": [{"role": "user", "content": "hello"}],
                "reasoning_effort": "medium"}
        headers = {PROBE_HEADER: explicit} if explicit else {}
        assert await request(http, "/admin/probe", body, headers=headers) == expected
        path = f"/p/{explicit}{CHAT}" if explicit else CHAT
        # A caller cannot use the console-only override to change a normal request.
        assert await request(http, path, body, headers={**CLIENT, PROBE_HEADER: "main"}) == expected
        assert mock.chats[before:] == [(owner, {**body, "model": target or model})] * 2

    fetches = len(mock.fetches)
    catalog = await request(http, "/v1/models", headers=CLIENT)
    ids = [row["id"] for row in catalog["data"]]
    assert set(ids) == set(ALPHA + BETA + ["manual"]) and len(set(ids)) == len(ids)
    scoped = await request(http, "/p/alpha/v1/models", headers=CLIENT)
    assert [row["id"] for row in scoped["data"]] == ALPHA
    await check("new-a", "alpha")  # also listed by a disabled provider
    await check("new-b-v2", "beta")
    await check("common-v2", "main")
    await check("unknown", "main")
    await check("force-model", "beta")
    await check("force-alias", "alpha", "real-target")
    await check("alpha/shared-v2", "alpha", "shared-v2")
    await check("shared-v2", "beta", explicit="beta")
    await check("force-alias", "beta", explicit="beta")
    before = len(mock.chats)
    for model, resolve_code, forward_code in (("shared-v2", 409, 409), ("paused/new-a", 409, 503)):
        await request(http, "/admin/resolve", {"model": model}, resolve_code)
        await request(http, "/admin/probe", {"model": model}, forward_code)
        await request(http, CHAT, {"model": model}, forward_code, CLIENT)
    await request(http, "/admin/resolve", {"model": "new-a", "provider": "unknown"}, 404)
    await request(http, "/admin/probe", {"model": "new-a"}, 404, {PROBE_HEADER: "unknown"})
    assert len(mock.chats) == before and len(mock.fetches) == fetches
    print("PASS resolution, probe, and forwarding agree on model owners, overrides and conflicts")


async def failures(http, config, mock):
    original = config.read_bytes()
    revision = (await request(http, "/healthz"))["reload"]["applied"]
    name = {"name": "alpha"}
    for invalid in ({"data": []}, {"data": [{}]}, web.Response(text="{" + PRIVATE),
                    web.json_response({"error": PRIVATE}, status=429)):
        mock.catalogs["alpha"] = invalid
        await request(http, SYNC, name, 502)
        assert config.read_bytes() == original
    mock.catalogs["alpha"] = [f"model-{i}" for i in range(4097)]
    preview = await request(http, TEST, name)
    assert preview["truncated"] and len(preview["models"]) == 4096
    await request(http, SYNC, name, 409)

    # Keep a valid catalog pending until the gateway cancels its own transfer.
    mock.catalogs["alpha"] = ["late-model"]
    started, release = mock.hold("alpha")
    timeout = asyncio.create_task(request(http, SYNC, name, 502))
    try:
        await asyncio.wait_for(started.wait(), timeout=5)
        await routes(http, mock)
        await timeout
    finally:
        release.set()
    assert config.read_bytes() == original
    assert (await request(http, "/healthz"))["reload"]["applied"] == revision

    # A late successful response cannot overwrite the same provider's newer settings.
    started, release = mock.hold("alpha")
    stale = asyncio.create_task(request(http, SYNC, name, 409))
    try:
        await asyncio.wait_for(started.wait(), timeout=5)
        await request(http, "/admin/edit", {"action": "toggle", **name})
        edited = config.read_bytes()
    finally:
        release.set()
    await stale
    assert config.read_bytes() == edited
    # Disabling one of two matching non-default providers resolves their conflict.
    shared = {"model": "shared-v2"}
    owner = await request(http, "/admin/resolve", shared)
    assert owner == {**shared, "provider": "beta"}
    assert await request(http, CHAT, shared, headers=CLIENT) == owner
    print("PASS empty, malformed, oversized, failed, timed-out and stale catalogs preserve saved data")


async def suite(exe):
    mock = Upstream()
    app = web.Application()
    app.router.add_get("/{name}/v1/models", mock.handle)
    app.router.add_post("/{name}" + CHAT, mock.handle)
    runner = web.AppRunner(app, access_log=None)
    await runner.setup()
    try:
        await web.TCPSite(runner, HOST, 0).start()
        base = f"http://{HOST}:{runner.addresses[0][1]}"
        port = free_port()

        def provider(name, models, **options):
            return dict(name=name, base_url=f"{base}/{name}", models=models, api_key="file:up.key",
                        static_headers={"X-Local": "custom-fixture-header"}, **options)

        cfg = dict(
            listen=HOST, port=port, reload_secs=0, stats={"enabled": False}, default_provider="main",
            providers=[provider("alpha", ["old-a"], auto_models=True),
                       provider("beta", ["old-b"], auto_models=True, models_filter="ends_with:-v2"),
                       provider("main", ["manual", "common-v2"]),
                       provider("paused", ["new-a", "hidden"], disabled=True, auto_models=True)],
            client_keys=[{"sha256": hashlib.sha256(b"local-discovery-client").hexdigest()}],
            models_include_upstream=True, model_routes=[{"match": "force-", "lane": "beta"}],
            model_aliases={"force-alias": {"provider": "alpha", "model": "real-target"}},
        )
        with tempfile.TemporaryDirectory(prefix="pulse-discovery-") as folder:
            config = Path(folder) / "case.json"
            config.write_text(json.dumps(cfg), encoding="utf-8")
            (config.parent / "up.key").write_text(SECRET, encoding="utf-8")
            async with gateway(exe, config, port) as http:
                await sync(http, config, mock, cfg)
                assert (await request(http, "/admin/resolve", {"model": "new-a"}))["provider"] == "alpha"
            async with gateway(exe, config, port) as http:
                await failures(http, config, mock)
    finally:
        await runner.cleanup()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=EXE)
    asyncio.run(suite(parser.parse_args().exe.resolve()))
