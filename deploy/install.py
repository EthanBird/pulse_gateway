#!/usr/bin/env python3
"""Install the unpacked Pulse Linux distribution on a fresh systemd host."""

import hashlib
import http.client
import json
import os
from pathlib import Path
import platform
import secrets
import shutil
import socket
import subprocess
import sys
import time

HERE = Path(__file__).resolve().parent
BIN = Path("/opt/pulse-gateway")
ETC = Path("/etc/pulse-gateway")
STATE = Path("/var/lib/pulse-gateway")
UNIT = Path("/etc/systemd/system/pulse-gateway.service")
PORT = 8126


def control(*args, check=True):
    return subprocess.run(["systemctl", *args], check=check)


def request(path, status, headers=None):
    # Never send local admin headers through a configured HTTP proxy.
    conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=3)
    try:
        conn.request("GET", path, headers=headers or {})
        resp = conn.getresponse()
        body = resp.read()
        if resp.status != status:
            raise RuntimeError(f"Unexpected HTTP {resp.status} for {path}")
        return body
    finally:
        conn.close()


def verify(admin, client):
    for _ in range(50):
        try:
            if json.loads(request("/healthz", 200)).get("ok"):
                break
        except OSError:
            pass
        time.sleep(0.2)
    else:
        raise RuntimeError("The health endpoint did not become ready")
    request("/", 200)
    request("/v1/models", 401)
    request("/admin/state", 401, {"X-Pulse-UI": "1"})
    request("/admin/state", 200, {"X-Pulse-UI": "1", "X-Pulse-Admin": admin})
    request("/v1/models", 200, {"Authorization": "Bearer " + client})


def install():
    if os.geteuid() != 0 or not Path("/run/systemd/system").is_dir():
        sys.exit("Run sudo python3 -I install.py on a Linux systemd host.")
    if not Path("/etc/ssl/certs/ca-certificates.crt").is_file():
        sys.exit("Install ca-certificates first.")
    arch = {"x86_64": 62, "aarch64": 183}.get(platform.machine())
    with (HERE / "pulse").open("rb") as f:
        header = f.read(20)
    if not arch or not header.startswith(b"\x7fELF") or int.from_bytes(header[18:20], "little") != arch:
        sys.exit("Choose the Linux release matching uname -m.")
    for path in [BIN, ETC, STATE, Path("/var/lib/private/pulse-gateway"), UNIT]:
        if os.path.lexists(path):
            sys.exit(f"Existing {path} detected. Refusing to replace this installation.")
    if control("cat", "--quiet", UNIT.name, check=False).returncode == 0:
        sys.exit("An existing systemd unit has this name.")
    with socket.socket() as sock:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind(("127.0.0.1", PORT))
    os.umask(0o077)
    admin, client = secrets.token_urlsafe(36), "pg_" + secrets.token_hex(32)
    cfg = json.loads((HERE / "demo.json").read_text(encoding="utf-8"))
    cfg.update(listen="127.0.0.1", port=PORT, client_keys=[{
        "label": "bootstrap", "sha256": hashlib.sha256(client.encode()).hexdigest()
    }])
    BIN.mkdir()
    BIN.chmod(0o755)
    shutil.copyfile(HERE / "pulse", BIN / "pulse")
    (BIN / "pulse").chmod(0o755)
    seed = BIN / "seed.json"
    seed.write_text(json.dumps(cfg, indent=2) + "\n")
    seed.chmod(0o644)
    ETC.mkdir(mode=0o700)
    (ETC / "admin.env").write_text("PULSE_ADMIN_TOKEN=" + admin + "\n")
    (ETC / "client.key").write_text(client + "\n")
    (ETC / "upstream.env").write_text("# PULSE_UP_OPENAI=...\n")
    shutil.copyfile(HERE / UNIT.name, UNIT)
    UNIT.chmod(0o644)
    try:
        control("daemon-reload")
        control("start", UNIT.name)
        verify(admin, client)
        control("is-active", "--quiet", UNIT.name)
        control("enable", UNIT.name)
    except BaseException:
        control("stop", UNIT.name, check=False)
        print("Service stopped. Check sudo journalctl -u pulse-gateway.service", file=sys.stderr)
        raise
    print("Pulse ready at 127.0.0.1:8126. Authentication checks passed.")
    print("Admin token: sudo cat /etc/pulse-gateway/admin.env")
    print("Client key:  sudo cat /etc/pulse-gateway/client.key")
    print("Demo providers only. Set upstream keys in /etc/pulse-gateway/upstream.env.")


if __name__ == "__main__":
    install()
