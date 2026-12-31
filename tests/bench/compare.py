"""Rotate isolated Windows binaries through the validated HTTP and WS drivers."""

import argparse
import csv
import hashlib
import json
import platform
import subprocess
from pathlib import Path
from statistics import median


def cases():
    for n in (8, 16, 32, 64, 128):
        yield "ws", n, []
    yield "ws-short", 32, ["--size", "256", "--chain", "8"]
    yield "ws-long", 32, ["--size", "4096", "--chain", "64"]
    yield "ws-stats", 32, ["--stats"]
    for stats in ("off", "on"):
        for path in ("scoped", "alias"):
            for n in (16, 32, 64, 128):
                yield f"{path}-{stats}", n, ["--path", path, "--stats", stats]


def metrics(row):
    ws = "cpu_ms_per_turn" in row
    return (row["rps"] if ws else row["effective_rps"],
            1000 * row["cpu_ms_per_turn" if ws else "cpu_ms_per_request"],
            row["p50_ms"], row["p99_ms"])


def summarize(rows):
    print("case,n,program,rate,cpu_us,p50_ms,p99_ms")
    groups = {}
    for case, n, _, _, program, row in rows:
        groups.setdefault((case, n, program), []).append(metrics(row))
    for key, values in groups.items():
        print(*key, *(f"{median(col):.5f}" for col in zip(*values)), sep=",")


def write_samples(folder, runs):
    with (folder / "samples.csv").open("w", newline="", encoding="utf-8") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow("case concurrency round position program success rate cpu_us p50_ms p99_ms "
                   "max_ms errors reconnects drained cpu_cores rss_bytes delta".split())
        for case, n, iteration, position, program, row in runs:
            w.writerow([case, n, iteration, position, program, row["success"], *metrics(row),
                        row["max_ms"], row["errors"], row["reconnects"], row["drained"],
                        row["cpu_cores"], row.get("rss_bytes", ""), row.get("delta", "")])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("http", "ws", "rust", "original", "pulse", "out"):
        parser.add_argument(f"--{name}", required=True, type=Path)
    parser.add_argument("--seconds", default=2.0, type=float)
    parser.add_argument("--warmup", default=0.75, type=float)
    available = {f"{case}-{n}" for case, n, _ in cases()}
    parser.add_argument("--case", choices=sorted(available), action="append",
                        help="Limit to one case. Repeat for more cases.")
    args = parser.parse_args()
    programs = ["rust", "original", "pulse"]
    paths = {k: getattr(args, k).resolve(strict=True) for k in programs + ["http", "ws"]}
    args.out.mkdir(parents=True, exist_ok=False)
    meta = dict(system=platform.platform(), cpu=platform.processor(), seconds=args.seconds,
                warmup=args.warmup, sha256={k: hashlib.sha256(p.read_bytes()).hexdigest()
                                          for k, p in paths.items()})
    (args.out / "run.json").write_bytes((json.dumps(meta, indent=2) + "\n").encode())
    rows = []
    for case, n, flags in cases():
        if args.case and f"{case}-{n}" not in args.case:
            continue
        ws = case.startswith("ws")
        driver = paths["ws" if ws else "http"]
        for i in range(3):
            for position, program in enumerate(programs[i:] + programs[:i], 1):
                report = args.out / f"{case}-{n}-{i+1}-{program}.json"
                cmd = [driver, "--candidate", paths[program], "--concurrency", str(n),
                       "--warmup", str(args.warmup), "--seconds", str(args.seconds),
                       "--output", report, *flags]
                if not ws and not (case == "scoped-off" and n == 16 and program == "rust"):
                    cmd.append("--skip-direct")
                print(report.name, flush=True)
                subprocess.run(cmd, check=True, timeout=120)
                data = json.loads(report.read_bytes())
                row, = [r for r in data["results"] if r["label"] == "candidate"]
                active = row["sessions_with_completions" if ws else "clients_with_completions"]
                if (active != n or row["errors"] or row["reconnects"] or not row["success"]
                        or (ws and not row["valid"])):
                    raise RuntimeError(f"Invalid measurements in {report}")
                rows.append((case, n, i + 1, position, program, row))
    write_samples(args.out, rows)
    summarize(rows)


if __name__ == "__main__":
    main()
