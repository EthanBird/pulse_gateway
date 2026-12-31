"""Run the upstream project's own tests on local mock servers only."""

import contextlib, json, os, sys, shutil, tempfile, subprocess, time, socket
from pathlib import Path
from integration import ROOT, EXE, free_port

repo = Path(sys.argv[1]).resolve()
suffix = ".exe" if os.name == "nt" else ""
rust = repo / "target/debug" / ("rustgw" + suffix)
python = sys.executable
base = repo / "tests/ws-relay"


@contextlib.contextmanager
def server(args, port, cwd):
    proc = subprocess.Popen(args, cwd=cwd)
    try:
        if args[1] == "mock_upstream.py":
            time.sleep(0.4)
            yield
            return
        for i in range(100):
            if proc.poll() is not None:
                raise RuntimeError("server exited")
            with socket.socket() as s:
                if not s.connect_ex(("127.0.0.1", port)):
                    break
            time.sleep(0.05)
        yield
    finally:
        proc.terminate()
        try:
            proc.wait(4)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


with tempfile.TemporaryDirectory(dir=ROOT / "build") as td:
    folder = Path(td).resolve()
    for name in (
        "mock_upstream",
        "relay_client",
        "http_bridge_check",
        "incremental_check",
        "stats_check",
        "failed_turn_check",
        "per_turn_check",
        "reasoning_tolerance_check",
    ):
        shutil.copyfile(base / (name + ".py"), folder / (name + ".py"))

    def check(name, *args):
        subprocess.run([python, name + ".py", *args], cwd=folder, check=True)

    upstream = free_port()
    with server([python, "mock_upstream.py", str(upstream)], upstream, folder):
        for mode in ["bridge", "incremental"]:
            port = free_port()
            cfg = json.loads(
                (base / ("_config." + mode + ".json"))
                .read_text(encoding="utf-8-sig")
                .replace(":9101/", ":%s/" % upstream)
                .replace(':9101"', ':%s"' % upstream)
            )
            cfg.update(port=port, proxy_no_proxy="localhost,127.0.0.1,::1")
            (folder / "cfg.json").write_text(json.dumps(cfg))
            http = "http://127.0.0.1:%d" % port
            ws = "ws://127.0.0.1:%d/p/mock/v1/responses" % port
            with server([str(EXE), "--config", "cfg.json"], port, folder):
                if mode == "bridge":
                    check(
                        "http_bridge_check", http, "deepseek-v4.1-flash", "gw-test-key"
                    )
                else:
                    # The upstream mock names captures by id(ws), which is not
                    # monotonic. Keep previous bridge handshakes out of the
                    # relay client's lexicographic "last handshake" lookup.
                    for old in (folder / "_capture").glob("handshake_*.json"):
                        old.rename(folder / ("bridge_" + old.name))
                    check("relay_client", ws, "gw-test-key", "up-test-key", "40")
                    check("per_turn_check", http)
                    check("incremental_check", ws)
                    check("incremental_check", ws, "other")
                    check("stats_check", http)
                    check("reasoning_tolerance_check", ws)
                    check("failed_turn_check", ws)
if rust.exists():
    subprocess.run(
        [python, repo / "tests/semantic_diff.py", "--old", rust, "--new", EXE],
        check=True,
        env={**os.environ, "TMPDIR": str(ROOT / "build")},
    )
