"""Headless UI checks. Uses its own configuration, never modifies config.json."""

import os, json, subprocess, tempfile, shutil, time, urllib.request
from pathlib import Path
from playwright.sync_api import sync_playwright
from integration import ROOT, EXE, free_port

with tempfile.TemporaryDirectory(dir=ROOT / "build") as td, sync_playwright() as pw:
    cfg = json.loads((ROOT / "demo.json").read_text())
    cfg["port"] = free_port()
    path = Path(td) / "ui.json"
    path.write_text(json.dumps(cfg))
    url = f"http://127.0.0.1:{cfg['port']}"
    proc = subprocess.Popen(
        [str(EXE), "--config", str(path)], env={**os.environ, "PULSE_ADMIN_TOKEN": ""}
    )
    try:
        browser = pw.chromium.launch(
            executable_path=shutil.which("chromium"), headless=True
        )
        p = browser.new_page(viewport={"width": 1360, "height": 900})
        p.set_default_timeout(4000)
        errors = []
        p.on("pageerror", lambda e: errors.append(str(e)))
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
        p.wait_for_function(
            "document.querySelector('#result').textContent.includes('chatcmpl-local')"
        )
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
        p.locator("#rules button[type=submit]").click()
        p.wait_for_timeout(300)
        assert json.loads(path.read_text())["model_routes"][-1]["match"] == "test-"
        goto("keys")
        click("issue")
        fill("name", "ci")
        submit()
        p.wait_for_selector("#secret")
        key = p.locator("#secret").inner_text()
        assert key.startswith("pg_") and key not in path.read_text()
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
