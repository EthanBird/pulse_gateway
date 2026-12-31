"""Compare the actual Blood request core without the HTTP stack (Linux/macOS)."""

import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
from statistics import median
import subprocess
import sys
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def command(*argv, **kwargs):
    return subprocess.check_output(argv, **kwargs)


def build(source, folder, compiler, lto):
    folder.mkdir()
    if source == "worktree":
        shutil.copyfile(ROOT / "package.blood", folder / "package.blood")
        shutil.copytree(ROOT / "src", folder / "src")
        revision = source
    else:
        revision = command("git", "rev-parse", "--verify", "--end-of-options",
                           source + "^{commit}", cwd=ROOT, text=True).strip()
        tree = command("git", "archive", revision, "package.blood", "src", cwd=ROOT)
        with tarfile.open(fileobj=io.BytesIO(tree)) as tar:
            tar.extractall(folder, filter="data")
    digest = hashlib.sha256()
    for file in sorted([folder / "package.blood", *(folder / "src").rglob("*.blood")]):
        digest.update(str(file.relative_to(folder)).encode() + b"\0" + file.read_bytes())
    command("blood", "build", "--emit", "staticlib", "--emit-header", "gateway.h",
            "--release", "--opt", "3", "--lto", lto, "-o", "gateway.a", cwd=folder, env={**os.environ, "BLOOD_CPU": "generic"})
    command(compiler, "-std=c++17", "-O2", "-I.", "-c", HERE / "probe.cpp", "-o", "probe.o", cwd=folder)
    link = [compiler, "probe.o", "gateway.a", "-lm", "-ldl", "-pthread"]
    if sys.platform == "darwin":
        link += ["-framework", "Security", "-framework", "CoreFoundation"]
    command(*link, "-o", "timing", cwd=folder)
    if sys.platform.startswith("linux"):
        flags = ["-Wl,--wrap=" + name for name in ("malloc", "calloc", "realloc")]
        command(*link, HERE / "alloc.cpp", "-O2", *flags, "-o", "alloc", cwd=folder)
    return {"ref": source, "revision": revision, "source_sha256": digest.hexdigest()}


def run(folder, name, count):
    extra = ["alloc"] if name == "alloc" else []
    result = command(folder / name, str(count), *extra, cwd=folder, text=True)
    rows = [json.loads(line) for line in result.splitlines()]
    if len(rows) != 8:
        raise RuntimeError("expected eight scenarios")
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("refs", nargs="*", default=["worktree"], help="Git revisions or worktree")
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--iterations", type=int, default=500)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--lto", choices=("off", "thin", "full"), default="full")
    args = parser.parse_args()
    if args.rounds < 1 or args.iterations < 1 or os.name == "nt":
        parser.error("Use positive counts on Linux or macOS.")
    compiler = os.environ.get("CXX", "c++")
    report = {
        "blood": command("blood", "--version", text=True).strip(),
        "compiler": command(compiler, "--version", text=True).splitlines()[0],
        "rounds": args.rounds, "iterations": args.iterations,
        "body_bytes": 32768, "platform": sys.platform, "lto": args.lto, "variants": [],
    }
    with tempfile.TemporaryDirectory(prefix="pulse-core-") as base:
        folders = [Path(base) / str(i) for i in range(len(args.refs))]
        for source, folder in zip(args.refs, folders):
            info = build(source, folder, compiler, args.lto)
            rows = run(folder, "alloc" if (folder / "alloc").exists() else "timing", 8)
            info["cases"] = [{**r, "samples_us": []} for r in rows]
            report["variants"].append(info)
        for step in range(args.rounds):
            for i in range(len(folders)):
                idx = (i + step) % len(folders)
                variant = report["variants"][idx]
                timed = run(folders[idx], "timing", args.iterations)
                for case, sample in zip(variant["cases"], timed, strict=True):
                    if any(case[k] != sample[k] for k in ("entries", "path", "stats")):
                        raise RuntimeError("mismatched scenarios")
                    case["samples_us"].append(sample["cpu_us"])
    print("revision     size   path  stats    us/req    allocs   bytes/req")
    for variant in report["variants"]:
        for case in variant["cases"]:
            case["cpu_us"] = median(case["samples_us"])
            print(f"{variant['ref']:<12} {case['entries']:>4} {case['path']:>6} "
                  f"{str(case['stats']):>6} {case['cpu_us']:>9.3f} "
                  f"{str(case.get('allocations', '-')):>9} {str(case.get('bytes', '-')):>11}")
    if args.output:
        args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
