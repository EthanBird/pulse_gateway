"""Headless UI checks. Uses its own configuration, never modifies config.json."""

import os, json, subprocess, tempfile, shutil, time, urllib.request
from pathlib import Path
from playwright.sync_api import sync_playwright
from integration import ROOT, EXE, free_port


def browser_path():
    """Prefer an installed browser, otherwise let Playwright use its own Chromium."""
    for binary in ("chromium", "google-chrome", "chrome", "msedge"):
        if path := shutil.which(binary):
            return path
    if os.name == "nt":
        for root in ("ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"):
            if not os.getenv(root):
                continue
            for app in ("Google/Chrome/Application/chrome.exe", "Microsoft/Edge/Application/msedge.exe"):
                path = Path(os.environ[root]) / app
                if path.is_file():
                    return str(path)
    return None


def check_providers(page, url, path):
    """Use the running gateway for edits. Intercept OAuth before opening any login page."""

    def tap(action):
        page.locator(f'dialog [data-up="{action}"]').click()

    def field(name):
        return page.locator(f'dialog [name="{name}"]')

    def status(label):
        page.locator("#up-oauth-state").filter(has_text=label).wait_for()

    def oauth(route):
        nonlocal configured, attempt, agy_checks
        request = route.request
        assert request.method == "POST"
        body = request.post_data_json
        op = request.url.rsplit("/", 1)[1]
        result = {"ok": True}
        if op == "client":
            assert body == {"auth": "agy", "client_id": "fixture-app", "client_secret": "fixture-secret"}
            configured = True
        elif op == "status" and "flow" not in body:
            if body["auth"] == "agy" and agy_checks < 2:
                agy_checks += 1
                return route.abort("connectionreset")
            result = {"status": "disconnected", "configured": configured or body["auth"] == "openai"}
        elif op == "start":
            attempt += 1
            agy = body["auth"] == "agy"
            result = {
                "flow": f"flow-{attempt}", "expires_in": 600,
                "url": "https://accounts.google.com/fixture" if agy else "https://auth.openai.com/fixture",
                "callback": "http://127.0.0.1:52019/oauth-callback" if agy else "http://localhost:1455/auth/callback",
            }
        elif op == "status":
            state = {"flow-2": "failed", "flow-3": "connected"}.get(body["flow"], "pending")
            result = {"status": state, "models": ["from-account"]}
        elif op == "complete":
            assert body == {"flow": "flow-4", "url": callback}
            result = {"status": "connected", "models": ["from-agy"]}
        else:
            assert op in {"cancel", "logout"}
        route.fulfill(json=result)

    page.set_viewport_size({"width": 1360, "height": 900})
    page.locator('[data-act="edit:0"]').click()
    page.locator("#up-form [type=submit]").click()
    page.locator("#up-form").wait_for(state="detached")
    legacy = json.loads(path.read_text(encoding="utf-8"))["providers"][0]
    assert not legacy.get("auth") and legacy["auth_header"] == "X-Legacy" and legacy["auth_prefix"] == "Legacy "

    with page.expect_response(url + "/admin/providers/detect") as discovery:
        page.locator('[data-act="template:browse"]').click()
    assert discovery.value.json() == {"available": ["PULSE_UP_DEEPSEEK"]}
    assert page.locator("[data-pick]").count() >= 59
    page.locator("#up-available").click()
    assert page.locator("[data-pick]").count() == 1
    page.locator('[data-pick="deepseek"]').click()
    assert field("api_key").is_visible() and field("api_key").input_value() == "PULSE_UP_DEEPSEEK"
    field("base_url").fill("http://127.0.0.1:9/v1")
    assert field("key_value").is_visible() and not field("api_key").input_value()
    assert "fixture-detected-key" not in page.content()
    page.locator("#up-available").click()
    page.locator("#up-find").fill("antigravity")
    page.locator('[data-pick="antigravity"]').click()
    assert not field("base_url").input_value()
    assert not page.locator("#up-oauth").count()
    field("base_url").fill("http://127.0.0.1:9/v1")
    page.locator("#up-form [type=submit]").click()
    page.locator("#up-form").wait_for(state="detached")
    bridge = json.loads(path.read_text(encoding="utf-8"))["providers"][-1]
    assert (bridge["template"], bridge["auth"], bridge["protocol"]) == ("antigravity", "bearer", "openai")

    page.locator('[data-act="template:browse"]').click()
    page.locator("#up-find").fill("openai-api")
    page.locator('[data-pick="openai-api"]').click()
    assert field("auth").input_value() == "bearer"
    assert field("key_value").get_attribute("type") == "password"
    field("base_url").fill("http://127.0.0.1:9/v1")
    field("key_value").fill("fixture-typed-key")
    tap("reset")
    page.locator("[data-model]").first.click()
    assert field("models").input_value()
    page.locator("#up-form [type=submit]").click()
    card = page.locator(".up-card").filter(has_text="openai-api")
    card.get_by_text("已配置密钥", exact=False).wait_for()
    assert "fixture-typed-key" not in path.read_text(encoding="utf-8") and "fixture-typed-key" not in page.content()
    card.locator('[data-act^="edit:"]').click()
    assert not field("key_value").input_value()
    tap("env")
    field("api_key").fill("PULSE_UP_UI_FIXTURE")
    page.locator("#up-form [type=submit]").click()
    page.locator("#up-form").wait_for(state="detached")
    assert json.loads(path.read_text(encoding="utf-8"))["providers"][-1]["api_key"] == "env:PULSE_UP_UI_FIXTURE"

    attempt, configured, agy_checks = 0, False, 0
    callback = "http://127.0.0.1:52019/oauth-callback?code=fake&state=fixture"
    page.route(url + "/admin/oauth/**", oauth)
    page.context.route("https://**", lambda route: route.fulfill(content_type="text/html", body="Mock login"))
    page.locator('[data-act="template:openai-codex"]').click()
    failed_starts = []

    def interrupt_login(route):
        failed_starts.append(route.request.url)
        route.abort("connectionreset")

    page.route(url + "/admin/oauth/start", interrupt_login)
    tap("login")
    status("登录未启动")
    assert len(failed_starts) == 1
    page.unroute(url + "/admin/oauth/start", interrupt_login)
    with page.expect_popup() as popup:
        tap("login")
    popup.value.wait_for_url("https://auth.openai.com/fixture")
    assert popup.value.evaluate("window.opener === null")
    with page.expect_request(url + "/admin/oauth/cancel"):
        tap("cancel")
    status("已取消")
    tap("login")
    status("登录失败")
    tap("login")
    status("已连接")
    assert field("models").input_value() == "from-account"
    page.once("dialog", lambda d: d.accept())
    tap("unlink")
    status("未连接")
    tap("close")

    page.set_viewport_size({"width": 360, "height": 860})
    page.locator('[data-act="template:agy"]').click()
    status("状态待确认")
    assert agy_checks == 2 and "Pulse" in page.locator("#up-oauth-error").inner_text()
    assert "登录失败" not in page.locator("#up-oauth").inner_text()
    tap("checkStatus")
    status("请先配置客户端")
    assert not page.locator('[data-up="login"]').count()
    assert "cloud-platform" in page.locator("#up-oauth").inner_text()
    page.get_by_role("button", name="配置 Google 登录").click()
    assert page.locator('[data-up="import"]').evaluate("el => el === document.activeElement")
    field("client_id").fill("fixture-app")
    upload = page.locator("#up-import")
    upload.set_input_files({"name": "large.json", "mimeType": "application/json", "buffer": b" " * 65537})
    page.locator("#up-import-status").filter(has_text="64 KiB").wait_for()
    client = {"client_id": "fixture-app", "client_secret": "fixture-secret", "unused": "private-fixture"}
    upload.set_input_files({
        "name": "desktop.json", "mimeType": "application/json",
        "buffer": json.dumps({"installed": client}).encode(),
    })
    page.locator("#up-import-status").filter(has_text="已在本机填入").wait_for()
    assert not configured and field("client_secret").input_value() == "fixture-secret"
    assert not upload.input_value()
    tap("client")
    page.get_by_role("button", name="使用 Google 账号登录").wait_for()
    assert not page.locator('[data-up="setup"]').count()
    page.locator('#up-client:not([open]) summary').click()
    assert field("client_id").is_visible() and not field("client_id").input_value()
    assert not field("client_secret").input_value()
    page.locator("#up-client summary").click()
    tap("login")
    page.locator("#up-progress summary").click()
    assert "52019" in page.locator("#up-tunnel").inner_text()
    field("callback_url").fill(callback)
    tap("complete")
    status("已连接")
    assert field("models").input_value() == "from-agy"
    assert page.evaluate("document.querySelector('.up-body').scrollWidth <= innerWidth")
    tap("close")
    print("PASS provider templates, secret storage, OAuth popups, retry, callback, logout and mobile editor")


def check_model_refresh(page, url):
    """Simulate an upgraded account and a dropped admin connection without contacting a provider."""
    current = page.request.get(url + "/admin/state", headers={"X-Pulse-UI": "1"}).json()
    current["settings"]["providers"] = [
        {"name": "private-go", "template": "opencode-go", "base_url": "http://127.0.0.1:9/v1"},
        {"name": "old-codex", "auth": "openai", "protocol": "codex", "oauth_status": "connected",
         "base_url": "https://chatgpt.com/backend-api/codex", "models": ["codex-auto-review"]},
    ]
    current["stats"]["recent"] = [
        dict(id=1, ts=int(time.time() * 1000), provider="private-go", client="OpenCode Go",
             status=200, model="example", protocol="HTTP", us=500, input=1, output=1)
    ]
    page.route(url + "/admin/state", lambda r: r.fulfill(json=current))
    count, checks = 0, 0

    def models(route):
        nonlocal count
        count += 1
        if count in (1, 3, 4):
            return route.abort("connectionreset")
        if count == 2:
            return route.fulfill(json={"ok": True, "models": ["codex-auto-review", "usable"], "ms": 5})
        route.fulfill(status=502, json={"error": {"code": "proxy", "message": "代理连接异常"}})

    def profile(route):
        nonlocal checks
        if route.request.post_data_json["auth"] == "agy":
            checks += 1
            return route.fulfill(json={"status": "disconnected", "configured": False, "client_managed": checks == 1})
        ids = ["codex-auto-review"] if count == 0 else ["cache-only"]
        route.fulfill(json={"status": "connected", "models": ids, "configured": True})

    page.route(url + "/admin/oauth/status", profile)
    page.route(url + "/admin/providers/test", models)
    page.set_viewport_size({"width": 1360, "height": 900})
    page.reload()
    icon = 'img[src="/icons/opencode.svg"]'
    page.locator(".up-card " + icon).wait_for()
    page.locator('[data-act="template:browse"]').click()
    page.locator('[data-pick="opencode-go"] ' + icon).click()
    page.locator(".up-selected " + icon).wait_for()
    page.keyboard.press("Escape")
    page.locator('nav [href="#home"]').click()
    for scope in (".endpoint.left", ".endpoint.right", "#logs"):
        image = page.locator(scope + " " + icon).first
        image.wait_for()
        assert image.evaluate("async img => { await img.decode(); return img.naturalWidth > 0 }")
    page.locator('nav [href="#providers"]').click()
    page.locator('[data-act="edit:1"]').click()
    info, ids = page.locator("#up-model-info"), page.locator("#up-model-list")
    refresh = page.locator('[data-up="test"]')
    info.filter(has_text="手动填写").wait_for()
    assert not ids.input_value() and not page.locator("[data-model]").count()
    refresh.click()
    info.filter(has_text="保存并应用").wait_for()
    assert count == 2 and ids.input_value() == "usable"
    ids.fill("my-custom-alias")
    refresh.click()
    info.filter(has_text="账号缓存").wait_for()
    assert count == 4 and "Pulse" in info.inner_text() and "凭据" not in info.inner_text()
    assert page.locator("[data-model]").inner_text() == "cache-only"
    refresh.click()
    info.filter(has_text="代理连接异常").wait_for()
    assert count == 5 and ids.input_value() == "my-custom-alias"
    page.keyboard.press("Escape")
    page.locator('[data-act="template:agy"]').click()
    page.locator("#up-oauth-state").filter(has_text="环境变量未配齐").wait_for()
    assert "PULSE_AGY_CLIENT_SECRET" in page.locator("#up-oauth-error").inner_text()
    assert not page.locator('[data-up="login"]').count()
    page.get_by_role("button", name="重新检查").click()
    page.get_by_role("button", name="配置 Google 登录").click()
    assert page.locator('[data-up="import"]').is_visible()
    assert not ids.input_value() and not page.locator("[data-model]").count()
    page.keyboard.press("Escape")
    print("PASS OpenCode Go branding, legacy catalog repair, safe queries, cache labels and Codex to Agy switch")


with tempfile.TemporaryDirectory(dir=ROOT / "build") as td, sync_playwright() as pw:
    cfg = json.loads((ROOT / "demo.json").read_text(encoding="utf-8"))
    cfg["providers"][0].update(auth_header="X-Legacy", auth_prefix="Legacy ")
    cfg["port"] = free_port()
    path = Path(td) / "ui.json"
    path.write_text(json.dumps(cfg), encoding="utf-8")
    url = f"http://127.0.0.1:{cfg['port']}"
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("PULSE_UP_")}
    proc = subprocess.Popen(
        [str(EXE), "--config", str(path)],
        cwd=td,
        env={**env, "PULSE_ADMIN_TOKEN": "", "PULSE_UP_UI_FIXTURE": "fixture-ref-key",
             "PULSE_UP_DEEPSEEK": "fixture-detected-key"},
    )
    try:
        browser = pw.chromium.launch(executable_path=browser_path(), headless=True)
        p = browser.new_page(viewport={"width": 1360, "height": 900})
        p.set_default_timeout(10000)
        errors = []
        p.on("pageerror", lambda e: errors.append(str(e)))
        deadline = time.monotonic() + 10
        while True:
            try:
                with urllib.request.urlopen(url, timeout=1):
                    break
            except OSError:
                if proc.poll() is not None or time.monotonic() >= deadline:
                    raise
                time.sleep(0.1)
        p.goto(url)
        click = lambda act: p.locator(f'[data-act="{act}"]').first.click()
        goto = lambda name: p.locator(f'nav [href="#{name}"]').first.click()
        fill = lambda k, s: p.locator(f'dialog [name="{k}"]').fill(s)
        submit = lambda: p.locator("dialog [type=submit]").click()
        p.wait_for_selector(".core")
        click("pause")
        click("pause")
        click("expand")
        p.keyboard.press("Escape")
        click("chart:延迟")
        click("sample")
        click("probe")
        p.locator("#probe button").click()
        p.locator("#result").filter(has_text="chatcmpl-local").wait_for()
        goto("home")
        p.wait_for_selector(".metrics")
        assert p.locator(".metric strong").first.inner_text().strip() == "1"
        click("detail:1")
        click("close")
        goto("providers")
        click("edit")
        fill("name", "LocalTest")
        fill("base_url", "demo://test")
        fill("models", "m1,m2")
        submit()
        p.wait_for_selector('h2:text-is("LocalTest")')
        click("toggle:4")
        p.wait_for_selector('.badge:text-is("已停用")')
        click("toggle:4")
        p.wait_for_selector('.badge:text-is("已停用")', state="detached")
        goto("routes")
        click("alias")
        fill("name", "my-model")
        fill("model", "m1")
        p.locator("dialog select").select_option("LocalTest")
        submit()
        p.wait_for_selector('td:text-is("my-model")')
        click("newrule")
        p.locator("#ruleset input").last.fill("test-")
        with p.expect_response(url + "/admin/edit") as updated:
            p.locator("#rules button[type=submit]").click()
        assert updated.value.ok
        assert json.loads(path.read_text(encoding="utf-8"))["model_routes"][-1]["match"] == "test-"
        goto("keys")
        click("issue")
        fill("name", "ci")
        submit()
        p.wait_for_selector("#secret")
        key = p.locator("#secret").inner_text()
        assert key.startswith("pg_") and key not in path.read_text(encoding="utf-8")
        click("close")
        with urllib.request.urlopen(
            urllib.request.Request(
                url + "/v1/models", headers={"Authorization": "Bearer " + key}
            )
        ) as res:
            assert res.status == 200
        goto("logs")
        p.locator("#query").fill("Console")
        p.wait_for_selector('td:text-is("Console")')
        goto("settings")
        click("stats")
        p.wait_for_selector('button:has-text("开启统计")')
        click("stats")
        p.wait_for_selector('button:has-text("关闭统计")')
        goto("home")
        for width in (1440, 1080, 920, 768, 393, 360):
            p.set_viewport_size({"width": width, "height": 860})
            p.wait_for_timeout(90)
            assert p.evaluate("document.documentElement.scrollWidth<=innerWidth"), width
        click("menu")
        goto("providers")
        check_providers(p, url, path)
        check_model_refresh(p, url)
        assert not errors, errors
        print(
            "PASS UI navigation, plots, WASM bins, probes, provider edits, aliases, routes, issued keys, logs, stats, responsive layout"
        )
        browser.close()
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
