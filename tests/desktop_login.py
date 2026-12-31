"""Drive real Pulse UI, local OAuth listeners, storage and model HTTP calls.

Only the external login page and providers are fixtures. No user profile,
provider tokens, real login pages or external network calls are required.
"""
import asyncio
import json
import shutil
import sys
from pathlib import Path
from urllib.parse import parse_qs, urlencode, urlsplit

from playwright.async_api import async_playwright

from oauth import ADMIN, APP, SECRET, CATALOG, VISIBLE, confidential, suite


async def scenario(http, base, config, identity, busy):
    async with async_playwright() as pw:
        browser = await pw.chromium.launch(executable_path=shutil.which("chromium"), headless=True,
                                           args=["--proxy-server=http://127.0.0.1:9"])
        try:
            context = await browser.new_context(viewport={"width": 1280, "height": 880})
            context.set_default_timeout(30000)
            unexpected = []

            async def login(route):
                url = urlsplit(route.request.url)
                if url.hostname in ("127.0.0.1","localhost"):
                    return await route.continue_()
                auth = {"auth.openai.com": "openai", "accounts.google.com": "agy"}.get(url.hostname)
                if not auth:
                    unexpected.append(url.hostname)
                    return await route.abort()
                query = {k: v[0] for k, v in parse_qs(url.query).items()}
                identity.authorizations[auth] = query
                target = urlsplit(query["redirect_uri"])
                assert target.hostname in ("localhost", "127.0.0.1")
                callback = query["redirect_uri"] + "?" + urlencode({
                    "state": query["state"], "code": "fixture-code-" + auth})
                await route.fulfill(content_type="text/html",
                                    body='<a href="' + callback + '">Continue</a>')

            await context.route("**/*", login)
            page = await context.new_page()
            await page.goto(base)
            await page.locator('#login [name="token"]').fill(ADMIN["X-Pulse-Admin"])
            await page.locator('#login button').click()
            await page.locator('nav [href="#providers"]').click()

            async def tap(name):
                await page.locator(f'dialog [data-up="{name}"]').click()

            async def authorize():
                async with context.expect_page() as opened:
                    await tap("login")
                popup = await opened.value
                await popup.wait_for_url(lambda link: link.startswith("https://"), wait_until="commit")
                await popup.get_by_text("Continue").click()
                await popup.get_by_text("账号已连接").wait_for()
                await popup.close()
                await page.locator("#up-oauth-state").filter(has_text="已连接").wait_for()
                assert not identity.error, identity.error

            await page.locator('[data-act="template:openai-codex"]').click()
            await authorize()
            models = page.locator("#up-model-list")
            assert VISIBLE[0] in await models.input_value()
            assert "codex-auto-review" not in await models.input_value()
            await page.locator("#up-form [type=submit]").click()
            card = page.locator(".up-card").filter(has_text="openai-codex")
            await card.locator('[data-act^="edit:"]').click()
            await page.locator("#up-oauth-state").filter(has_text="已连接").wait_for()
            identity.catalog = "nested"
            await asyncio.sleep(3.05)
            await tap("test")
            await page.locator("#up-model-info").filter(has_text="实时返回").wait_for()
            assert await page.locator("[data-model]").count() == len(CATALOG)
            await tap("close")
            await page.locator('[data-act="template:agy"]').click()
            await page.locator("#up-oauth-state").filter(has_text="请先配置").wait_for()
            action = page.locator("#up-login-actions button").first
            assert await action.is_enabled()
            await action.click()
            await page.locator("#up-import").set_input_files({
                "name": "desktop.json", "mimeType": "application/json",
                "buffer": json.dumps({"installed": {"client_id": APP, "client_secret": SECRET}}).encode()
            })
            await page.locator("#up-import-status").filter(has_text="已在本机填入").wait_for()
            await tap("client")
            identity.project_available = True
            await authorize()
            assert not unexpected and identity.calls["agy", "loadCodeAssist"] == 1
            assert identity.calls["openai", "models"] == 2
            confidential(config.read_text(encoding="utf-8"))
            confidential(await page.content())
            print("PASS desktop Codex OAuth -> catalog after poll -> Agy setup -> Google OAuth callback")
        finally:
            await browser.close()


if __name__ == "__main__":
    asyncio.run(suite(Path(sys.argv[1]).resolve(), scenario=scenario))
