"""Python 3.12+. Run from any directory. No node or Rust toolchain required."""

import os, sys, tarfile, subprocess, hashlib, urllib.request, shutil
from tools import civet
from pathlib import Path

root = Path(__file__).resolve().parent
os.chdir(root)
os.environ.setdefault("BLOOD_CPU", "generic")
out = Path("build")
out.mkdir(exist_ok=True)
url = "https://codeload.github.com/civetweb/civetweb/tar.gz/refs/tags/v1.16"
expected = "f0e471c1bf4e7804a6cfb41ea9d13e7d623b2bcc7bc1e2a4dd54951a24d60285"
archive = out / "server.tar.gz"
if not archive.exists():
    urllib.request.urlretrieve(url, archive)
if hashlib.sha256(archive.read_bytes()).hexdigest() != expected:
    sys.exit("CivetWeb archive checksum failed")
if not (out / "civetweb-1.16/src/civetweb.c").exists():
    with tarfile.open(archive) as tar:
        tar.extractall(
            out,
            members=[
                m
                for m in tar
                if m.name.startswith(
                    (
                        "civetweb-1.16/src/",
                        "civetweb-1.16/include/",
                        "civetweb-1.16/LICENSE.md",
                    )
                )
            ],
            filter="data",
        )


civet.prepare(out / "civetweb-1.16/src")

# Keep the OAuth transport self-contained on all four release targets.
json_header = out / "pulse_json.hpp"
if not json_header.exists():
    urllib.request.urlretrieve(
        "https://raw.githubusercontent.com/nlohmann/json/v3.12.0/single_include/nlohmann/json.hpp",
        json_header,
    )
if hashlib.sha256(json_header.read_bytes()).hexdigest() != "aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63":
    sys.exit("nlohmann/json header checksum failed")


def run(*args, cwd=root):
    subprocess.run(args, cwd=cwd, check=True)


if "--assets" not in sys.argv:
    run(
        "blood",
        "build",
        "--target",
        "wasm32-unknown-unknown",
        "--emit",
        "cdylib",
        "--release",
        "-o",
        "../build/flow.wasm",
        cwd="graphics",
    )
    mode = ["--dev"] if "--dev" in sys.argv else ["--release", "--opt", "3", "--lto", "full"]
    if os.name == "nt":
        run(
            "blood",
            "build",
            "--emit",
            "cdylib",
            "--emit-header",
            "build/gateway.h",
            *mode,
            "-o",
            "build/gateway.dll",
        )
        (out / "imports.def").write_text("""LIBRARY gateway.dll
EXPORTS
  pulse_load
  pulse_handle
  pulse_snapshot
  pulse_transform
  pulse_should_fold
  pulse_release
  pulse_relay
  blood_thread_enter
  blood_thread_leave
  blood_last_trap_code
""")
        run(
            "lib.exe",
            "/nologo",
            "/machine:x64",
            "/def:build/imports.def",
            "/out:build/pulse_imports.lib",
        )
    else:
        run(
            "blood",
            "build",
            "--emit",
            "staticlib",
            "--emit-header",
            "build/gateway.h",
            *mode,
            "-o",
            "build/gateway.a",
        )

mime = {
    "js": "text/javascript",
    "html": "text/html; charset=utf-8",
    "css": "text/css",
    "svg": "image/svg+xml",
    "wasm": "application/wasm",
    "woff2": "font/woff2",
}
entries = []
with open(out / "assets.h", "w", encoding="utf-8") as f:
    print(
        "struct Asset{const char *path,*type;const unsigned char* bytes;size_t size;};",
        file=f,
    )
    for path in sorted([*Path("web").rglob("*.*"), out / "flow.wasm"]):
        ext = path.suffix[1:]
        if ext not in mime:
            continue
        name = "/" + (
            path.relative_to("web").as_posix() if ext != "wasm" else path.name
        )
        symbol = "asset_" + str(len(entries))
        b = path.read_bytes()
        print("static const unsigned char " + symbol + "[]={", file=f)
        for i in range(0, len(b), 64):
            print(",".join(map(str, b[i : i + 64])) + ",", file=f)
        print("};", file=f)
        entries.append('{"%s","%s",%s,%s}' % (name, mime[ext], symbol, len(b)))
    print("static const Asset assets[]={" + ",\n".join(entries) + "};", file=f)
if "--core-only" in sys.argv:
    sys.exit(0)
run(
    "cmake",
    "-S",
    ".",
    "-B",
    "build/native",
    "-DCMAKE_BUILD_TYPE=Release",
    *[a for a in sys.argv[1:] if a.startswith("-D")],
)
run("cmake", "--build", "build/native", "--config", "Release", "--parallel", "2")
if not Path("config.json").exists():
    shutil.copyfile("demo.json", "config.json")
