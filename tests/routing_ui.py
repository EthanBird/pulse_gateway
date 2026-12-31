"""Exercise model selection and responsive layout using loopback fixtures only."""

import asyncio
import json
import os
import shutil
import tempfile
from pathlib import Path

from aiohttp import web
from playwright.async_api import async_playwright, expect

from integration import EXE, ROOT, free_port
from upgrade import ADMIN, HOST, gateway


async def check(page, base, config, sent):
    errors = []
    page.on("pageerror", lambda e: errors.append(str(e)))
    page.set_default_timeout(12000)
    await page.add_init_script(
        "sessionStorage.setItem('admin'," + json.dumps(ADMIN["X-Pulse-Admin"]) + ")"
    )
    await page.goto(base + "/#providers")

    async def viewport(width, height=960):
        await page.set_viewport_size({"width": width, "height": height})
        assert await page.evaluate("document.documentElement.scrollWidth <= innerWidth"), width

    async def capture(name):
        if folder := os.getenv("PULSE_UI_SCREENSHOTS"):
            dest = Path(folder)
            dest.mkdir(exist_ok=True, parents=True)
            await page.mouse.move(10, 10)
            await page.screenshot(path=dest / (name + ".png"), animations="disabled")

    locate = page.locator
    cards = locate(".up-card:visible")
    await expect(cards).to_have_count(14)
    for width, low, high in ((390, 1, 1), (1366, 3, 4), (1920, 4, 6), (3440, 7, 10)):
        await viewport(width)
        columns = await cards.evaluate_all(
            "cards=>cards.filter(c=>c.offsetTop===cards[0].offsetTop).length"
        )
        assert low <= columns <= high, (width, columns)
        print(f"{width}px: {columns} columns")
    pinned = cards.filter(has_text="opencode-go")
    await pinned.locator(".up-pin").click()
    await expect(cards.first).to_contain_text("opencode-go")
    await page.reload()
    await expect(cards.first).to_contain_text("opencode-go")
    await expect(cards.first.locator(".up-pin")).to_have_attribute("aria-pressed", "true")
    await capture("upstreams")
    await locate("#up-status").select_option("disabled")
    await expect(cards).to_have_count(0)
    await locate("#up-status").select_option("enabled")
    await expect(cards).to_have_count(14)
    await locate("#up-status").select_option("all")
    await locate("#up-filter").fill("lab-09")
    await expect(cards).to_have_count(1)
    await locate("#up-filter").fill("")
    await locate("#up-remove-demo").click()
    await page.keyboard.press("Escape")
    await expect(cards).to_have_count(14)
    await locate("#up-remove-demo").click()
    await locate("#up-confirm-demo").click()
    await expect(cards).to_have_count(2)
    assert len(json.loads(config.read_text(encoding="utf-8"))["providers"]) == 2

    await viewport(1500)
    await locate('nav [href="#routes"]').click()
    await expect(locate("#rt-count")).to_have_text("5")
    await expect(locate("#rt-refresh")).to_be_enabled()
    assert len(json.loads(config.read_text(encoding="utf-8"))["providers"][1]["models"]) == 4
    await capture("routes")
    await page.context.grant_permissions(["clipboard-read", "clipboard-write"], origin=base)
    await viewport(390, 850)
    await locate("#rt-search").fill("vector")
    await expect(locate(".rt-entry")).to_have_count(1)
    await expect(locate("[data-debug]")).to_have_count(0)
    await locate("#rt-search").fill("flash")
    await locate("[data-copy]").click()
    assert await page.evaluate("navigator.clipboard.readText()") == "deepseek-v4.1-flash"
    await locate("[data-alias]").click()
    await expect(locate("dialog [name=provider]")).to_have_value("opencode-go")
    await expect(locate("dialog [name=model]")).to_have_value("deepseek-v4.1-flash")
    await locate("dialog [name=name]").fill("quick")
    await locate("dialog [type=submit]").click()
    await expect(locate('td:text-is("quick")')).to_be_visible()
    await viewport(1440)
    await locate("#rt-search").fill("flash")
    await locate("[data-debug]").click()
    model = locate("#probe [name=model]")
    lane = locate("#probe [name=provider]")
    effort = locate("#probe [name=effort]")
    submit = locate("#probe [type=submit]")
    await expect(lane).to_have_value("opencode-go")
    await expect(model).to_have_value("deepseek-v4.1-flash")
    await expect(effort).to_be_enabled()
    assert await effort.locator("option").evaluate_all("opts => opts.map(o=>o.value)") == [
        "",
        "low",
        "max",
    ]
    await effort.select_option("low")

    async def send(expected):
        n = len(sent)
        async with page.expect_response(base + "/admin/probe") as result:
            if expected == "max":
                await locate("#probe textarea").press("Control+Enter")
            else:
                await submit.click()
        assert (await result.value).status == 200
        assert len(sent) == n + 1 and sent[-1]["model"] == "deepseek-v4.1-flash"
        assert sent[-1]["reasoning_effort"] == expected
        await expect(submit).to_be_enabled()

    await send("low")
    await lane.select_option("")
    await expect(model).to_have_value("quick")
    await expect(locate("#rt-target")).to_contain_text("opencode-go")
    await expect(effort).to_have_value("")
    await effort.select_option("max")
    await send("max")
    await locate("#rt-format").click()
    await expect(locate("#result")).to_have_text("本地调试通过。")
    await locate("#rt-copy").click()
    assert await page.evaluate("navigator.clipboard.readText()") == "本地调试通过。"
    await locate("#rt-format").click()
    await expect(locate("#result")).to_contain_text("finish_reason")
    await capture("debug")
    await viewport(390, 845)
    await capture("mobile")
    await model.fill("vector")
    await expect(locate("#rt-target")).to_contain_text("不支持聊天")
    await submit.click()
    assert len(sent) == 2
    await model.fill("plain")
    await expect(locate("#rt-target")).to_contain_text("plain")
    await expect(effort).to_be_disabled()
    await submit.click()
    await expect(submit).to_be_enabled()
    assert len(sent) == 3 and "reasoning_effort" not in sent[-1] and "thinking" not in sent[-1]
    await model.fill("switch")
    await expect(effort).to_be_enabled()
    await effort.select_option("none")
    await submit.click()
    await expect(submit).to_be_enabled()
    assert len(sent) == 4 and sent[-1]["reasoning_effort"] == "none"
    await viewport(1440)
    await locate('nav [href="#providers"]').click()
    await pinned.locator(".up-debug").click()
    await expect(lane).to_have_value("opencode-go")
    await expect(effort).to_be_enabled()
    # Editing a prompt while the target is being checked must never send
    # an unconfirmed message, or cause a duplicate inference.
    started, resume = asyncio.Event(), asyncio.Event()

    async def hold(route):
        started.set()
        await resume.wait()
        await route.continue_()

    await page.route(base + "/admin/resolve", hold, times=1)
    await submit.click()
    await asyncio.wait_for(started.wait(), timeout=6)
    await locate("#probe textarea").fill("Changed after submit")
    resume.set()
    await expect(locate("#result")).to_contain_text("核对")
    assert len(sent) == 4
    assert not errors, errors
    print(
        "PASS responsive providers, Demo cleanup, auto-discovery, alias, explicit probe and per-model effort"
    )


async def main():
    port, mock_port = free_port(), free_port()
    mock = f"http://{HOST}:{mock_port}"
    sent = []

    async def upstream(req):
        if req.method == "GET":
            if req.match_info["name"] == "fallback":
                return web.json_response({"data": [{"id": "custom-local"}]})
            return web.json_response(
                {
                    "data": [
                        {
                            "id": "deepseek-v4.1-flash",
                            "capabilities": {"reasoning": {"effort": ["low", "max"]}},
                        },
                        {"id": "vector", "type": "embedding"},
                        {"id": "plain", "reasoning": False},
                        {"id": "switch", "reasoning": {"supported": True, "toggle": True}},
                    ]
                }
            )
        assert req.match_info["name"] == "go"
        assert not any(k.lower().startswith("x-pulse-") for k in req.headers)
        sent.append(await req.json())
        return web.json_response(
            {
                "model": sent[-1]["model"],
                "choices": [
                    {
                        "message": {"role": "assistant", "content": "本地调试通过。"},
                        "finish_reason": "stop",
                    }
                ],
            }
        )

    app = web.Application()
    app.router.add_route("*", "/{name}/{path:.*}", upstream)
    runner = web.AppRunner(app)
    await runner.setup()
    await web.TCPSite(runner, HOST, mock_port).start()
    try:
        with tempfile.TemporaryDirectory(dir=ROOT / "build") as tmp:
            path = Path(tmp) / "routing.json"
            providers = [
                {"name": "fallback", "base_url": mock + "/fallback", "models": ["custom-local"]},
                {
                    "name": "opencode-go",
                    "base_url": mock + "/go",
                    "template": "opencode-go",
                    "auto_models": True,
                },
            ] + [
                {
                    "name": f"lab-{i:02}",
                    "base_url": f"demo://lab-{i:02}",
                    "models": [f"assistant-{i:02}", "shared"],
                }
                for i in range(12)
            ]
            path.write_text(
                json.dumps(
                    dict(listen=HOST, port=port, providers=providers, default_provider="fallback")
                ),
                encoding="utf-8",
            )
            async with gateway(EXE, path, port), async_playwright() as pw:
                browser = await pw.chromium.launch(executable_path=shutil.which("chromium"))
                try:
                    await check(await browser.new_page(), f"http://{HOST}:{port}", path, sent)
                finally:
                    await browser.close()
    finally:
        await runner.cleanup()


if __name__ == "__main__":
    asyncio.run(main())
