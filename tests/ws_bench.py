"""Validated loopback Responses WebSocket benchmark. Python 3.10+, websockets 15–16.

python tests/ws_bench.py --baseline OLD --candidate NEW --output result.json

One client socket per session. Every turn resends the current chain of user
messages. The mock accepts only the next input and the exact prior response ID.
The first turn of a new chain must reset the ID on that same socket. Counts,
latencies and throughput use completions within the fixed window. Warmup and
drain are separate. Errors, reconnects or idle sessions fail the benchmark.
"""
import argparse
import asyncio
from collections import Counter
import contextlib
from http.client import HTTPConnection
import json
import math
import multiprocessing
import os
from pathlib import Path
import platform
import socket
import subprocess
import tempfile
import time

import websockets

HOST = "127.0.0.1"
MODEL = "bench-model"
PATH = "/v1/responses"
PREFIX = '{"type":"response.create","model":"' + MODEL + '","input":['
OPTS = dict(compression=None, ping_interval=None, close_timeout=.5)
clock = time.perf_counter


def item(sid, turn, size):
    text = f"{sid}:{turn:09d}".ljust(size, "x")
    return ('{"type":"message","role":"user","content":[{"type":"input_text","text":"'
            + text + '"}]}')


def answer(sid, turn):
    return ('{"type":"response.completed","response":{"id":"resp_'
            + f"{sid}_{turn}" + '","status":"completed","output":[]}}')


async def mock(pipe, chain, size):
    counts = Counter()
    failures = Counter()

    async def receive(ws):
        sid = None
        turn = 0
        counts["connections"] += 1
        try:
            req = ws.request
            if req.path != PATH or req.headers.get("Authorization") != "Bearer bench-upstream":
                raise ValueError("upstream path or authorization")
            session = req.headers.get("x-session-id", "")
            async for wire in ws:
                if not isinstance(wire, str):
                    raise ValueError("expected text frame")
                body = json.loads(wire)
                if body.get("type") != "response.create" or body.get("model") != MODEL:
                    raise ValueError("wrong request envelope")
                inputs = body["input"]
                if sid is None:
                    sid = inputs[0]["content"][0]["text"].split(":", 1)[0]
                    if session != sid and not session.startswith("ses_"):
                        raise ValueError("wrong upstream session")
                if inputs != [json.loads(item(sid, turn, size))]:
                    raise ValueError("expected only the new 1-message delta")
                delta = bool(turn % chain)
                if delta:
                    if body.get("previous_response_id") != f"resp_{sid}_{turn-1}":
                        raise ValueError("wrong previous_response_id")
                elif "previous_response_id" in body:
                    raise ValueError("chain didn't reset")
                await ws.send(answer(sid, turn))
                counts["delta" if delta else "full"] += 1
                turn += 1
        except websockets.ConnectionClosed:
            # No in-flight response may disappear. The client reports a
            # failed receive, and counts are reconciled after the drain.
            pass
        except (KeyError, IndexError, TypeError, AttributeError, ValueError) as exc:
            failures[str(exc)[:100]] += 1
            await ws.close(1008, "fixture mismatch")

    async with websockets.serve(receive, HOST, 0, backlog=512, **OPTS) as server:
        pipe.send(server.sockets[0].getsockname()[1])
        while not pipe.poll():
            await asyncio.sleep(.05)
        pipe.recv()
    pipe.send(dict(counts=counts, failures=failures))


def run_mock(pipe, chain, size):
    asyncio.run(mock(pipe, chain, size))


def sample(proc):
    """Gateway CPU seconds (user + kernel) and resident bytes, excluding harness."""
    if os.name != "nt":
        stat = Path(f"/proc/{proc.pid}/stat").read_bytes().rsplit(b") ", 1)[1].split()
        return ((int(stat[11])+int(stat[12])) / os.sysconf("SC_CLK_TCK"),
                int(stat[21])*os.sysconf("SC_PAGE_SIZE"))
    import ctypes as c
    from ctypes import wintypes as w

    class Memory(c.Structure):
        _fields_ = [("cb", w.DWORD), ("faults", w.DWORD), ("peak", c.c_size_t),
                    ("rss", c.c_size_t), ("other", c.c_size_t * 6)]

    mem = Memory()
    start, stop, kernel, user = (c.c_uint64() for _ in range(4))
    handle = w.HANDLE(int(proc._handle))
    if not c.windll.kernel32.GetProcessTimes(
            handle, c.byref(start), c.byref(stop), c.byref(kernel), c.byref(user)):
        raise c.WinError()
    if not c.windll.psapi.GetProcessMemoryInfo(handle, c.byref(mem), c.sizeof(mem)):
        raise c.WinError()
    return (kernel.value + user.value)/10_000_000, mem.rss


@contextlib.contextmanager
def gateway(exe, upstream, args):
    with tempfile.TemporaryDirectory(prefix="pulse-ws-") as temp:
        with socket.socket() as reservation:
            reservation.bind((HOST, 0))
            port = reservation.getsockname()[1]
            address = f"{HOST}:{upstream}"
            provider = dict(name="mock", api_key="bench-upstream", session_header="x-session-id",
                            base_url=f"http://{address}", ws_base_url=f"ws://{address}",
                            ws_path=PATH, proxy_no_proxy=HOST)
            settings = dict(listen=HOST, port=port, stats={"enabled": args.stats}, reload_secs=0,
                            providers=[provider], default_provider="mock",
                            client_api_key="bench-client", ws_incremental_models=[MODEL])
            config = Path(temp) / "bench.json"
            config.write_text(json.dumps(settings), encoding="utf-8")
            command = [str(exe), "--config", str(config)]
            if args.threads:
                command += ["--threads", str(args.threads)]
            env = {k: v for k, v in os.environ.items()
                   if not k.upper().startswith("PULSE_") and not k.lower().endswith("_proxy")}
            env.update(PULSE_ADMIN_TOKEN="bench-only", NO_PROXY=HOST)
        proc = subprocess.Popen(command, cwd=temp, env=env, stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL)
        try:
            for _ in range(200):
                if proc.poll() is not None:
                    raise RuntimeError(f"Gateway exited at startup ({proc.returncode})")
                try:
                    with contextlib.closing(HTTPConnection(HOST, port, timeout=2)) as conn:
                        conn.request("GET", "/v1/models")
                        if conn.getresponse().status != 401:
                            raise RuntimeError("Gateway failed authentication check")
                    break
                except ConnectionRefusedError:
                    time.sleep(.025)
            else:
                raise RuntimeError("Gateway startup timeout")
            yield proc, f"ws://{HOST}:{port}/p/mock{PATH}"
        finally:
            if proc.poll() is None:
                proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()


async def measure(proc, url, concurrency, args):
    durations = []
    failures = Counter()
    sessions = [dict(session=i, success=0, errors=0, reconnects=0, warmup=0, drained=0,
                     delta=0, delta_all=0, max_drain_ms=0.)
                for i in range(concurrency)]
    start = clock() + args.warmup
    end = start + args.seconds

    async def client(row):
        attempts = 0
        while clock() < end:
            row["reconnects"] = attempts
            sid = f'{row["session"]}-{attempts}'
            headers = {"Authorization": "Bearer bench-client", "x-session-id": sid}
            attempts += 1
            turn = 0
            try:
                async with websockets.connect(url, additional_headers=headers, proxy=None,
                                              open_timeout=2, **OPTS) as ws:
                    history = ""
                    while clock() < end:
                        delta = bool(turn % args.chain)
                        history = (history + "," if delta else "") + item(sid, turn, args.size)
                        frame = PREFIX + history + "]}"
                        before = clock()
                        if before >= end:
                            break
                        await ws.send(frame)
                        reply = await ws.recv()
                        now = clock()
                        if reply != answer(sid, turn):
                            raise ValueError("wrong completion or response ID")
                        row["delta_all"] += int(delta)
                        if now < start:
                            row["warmup"] += 1
                        elif now >= end:
                            row["drained"] += 1
                            row["max_drain_ms"] = max(row["max_drain_ms"], round((now-end)*1000, 4))
                        else:
                            durations.append(now - before)
                            row["success"] += 1
                            row["delta"] += int(delta)
                        turn += 1
            except (websockets.WebSocketException, OSError, TimeoutError, ValueError) as exc:
                failures[type(exc).__name__ + ": " + str(exc)[:120]] += 1
                row["errors"] += 1
                await asyncio.sleep(.05)

    tasks = [asyncio.create_task(client(row)) for row in sessions]
    await asyncio.sleep(max(0, start-clock()))
    t1 = clock()
    cpu1, rss1 = sample(proc)
    await asyncio.sleep(max(0, end-clock()))
    t2 = clock()
    cpu2, rss2 = sample(proc)
    _, pending = await asyncio.wait(tasks, timeout=3)
    for i, task in enumerate(tasks):
        if task in pending:
            sessions[i]["errors"] += 1
            failures["drain_timeout"] += 1
            task.cancel()
    for result in await asyncio.gather(*tasks, return_exceptions=True):
        if isinstance(result, Exception):
            raise result
    durations.sort()
    count = len(durations)

    def ms(fraction):
        return round(durations[math.ceil(count*fraction)-1]*1000, 4) if count else None

    totals = {k: sum(s[k] for s in sessions) for k in ("success", "delta", "delta_all",
                                                      "reconnects", "errors", "warmup", "drained")}
    return dict(**totals, concurrency=concurrency, rps=round(count/args.seconds, 2),
                p50_ms=ms(.5), p99_ms=ms(.99), max_ms=ms(1), failures=failures,
                sessions_with_completions=sum(bool(s["success"]) for s in sessions),
                sessions=sessions, max_drain_ms=max(s["max_drain_ms"] for s in sessions),
                cpu_cores=round((cpu2-cpu1)/(t2-t1), 4),
                cpu_ms_per_turn=round((cpu2-cpu1)*1000/count, 6) if count else None,
                cpu_sample_seconds=round(t2-t1, 5), rss_start_bytes=rss1, rss_bytes=rss2)


def point(exe, concurrency, args):
    ctx = multiprocessing.get_context("spawn")
    parent, remote = ctx.Pipe()
    upstream = ctx.Process(target=run_mock, args=(remote, args.chain, args.size), daemon=True)
    upstream.start()
    remote.close()
    try:
        if not parent.poll(10):
            raise RuntimeError("Mock startup timeout")
        with gateway(exe, parent.recv(), args) as (proc, url):
            row = asyncio.run(measure(proc, url, concurrency, args))
        parent.send("stop")
        if not parent.poll(10):
            raise RuntimeError("Mock shutdown timeout")
        result = row["mock"] = parent.recv()
        counts = result["counts"]
        received = row["warmup"] + row["success"] + row["drained"]
        checks = {
            "upstream_validation": not result["failures"],
            "client_errors": not row["errors"],
            "reconnections": not row["reconnects"],
            "idle_sessions": row["sessions_with_completions"] == concurrency,
            "upstream_connections": counts.get("connections") == concurrency,
            "upstream_full_frames": counts.get("full", 0) == received-row["delta_all"],
            "upstream_delta_frames": counts.get("delta", 0) == row["delta_all"],
            "no_timed_deltas": row["delta"] > 0,
        }
        row["invalid_reasons"] = [name for name, ok in checks.items() if not ok]
        row["valid"] = not row["invalid_reasons"]
        return row
    finally:
        parent.close()
        upstream.join(timeout=1)
        if upstream.is_alive():
            upstream.terminate()
            upstream.join()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--baseline", type=Path)
    ap.add_argument("--candidate", type=Path, required=True)
    ap.add_argument("--concurrency", default="8,32,128")
    ap.add_argument("--warmup", type=float, default=1.5)
    ap.add_argument("--seconds", type=float, default=5)
    ap.add_argument("--chain", type=int, default=32)
    ap.add_argument("--size", type=int, default=1024)
    ap.add_argument("--threads", type=int)
    ap.add_argument("--stats", action="store_true")
    ap.add_argument("--output", type=Path, default=Path("ws_results.json"))
    args = ap.parse_args()
    levels = [int(n) for n in args.concurrency.split(",")]
    if not (0 <= args.warmup < 3600 and .05 <= args.seconds <= 3600 and args.chain >= 2 and
            args.size >= 32 and args.chain*(args.size+100) <= 8*1024*1024 and
            all(0 < n <= 4096 for n in levels)):
        ap.error("Invalid time, chain, message size or concurrency")
    report = dict(platform=platform.platform(), websockets=websockets.__version__,
                  options=vars(args), results=[])
    for n in levels:
        for label, exe in (("baseline", args.baseline), ("candidate", args.candidate)):
            if exe is None:
                continue
            try:
                row = point(exe.resolve(strict=True), n, args)
            except Exception as exc:
                row = dict(valid=False, errors=1, concurrency=n, failures={str(exc): 1})
            row["label"] = label
            report["results"].append(row)
            args.output.write_text(json.dumps(report, default=str, indent=2), encoding="utf-8")
            print(json.dumps({k: v for k, v in row.items() if k != "sessions"}), flush=True)
    return int(any(not row["valid"] for row in report["results"]))


if __name__ == "__main__":
    raise SystemExit(main())
