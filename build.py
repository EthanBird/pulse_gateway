"""Build the C11 gateway and its freestanding wasm32 module."""

import os, sys, tarfile, subprocess, hashlib, urllib.request, shutil
from tools import civet
from pathlib import Path

root = Path(__file__).resolve().parent
os.chdir(root)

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

# Pin the C JSON implementation and make its parse error cursor thread-local.
deps = out / "cdeps"
deps.mkdir(exist_ok=True)
archive = deps / "cjson.tgz"
if not archive.exists():
    urllib.request.urlretrieve(
        "https://codeload.github.com/DaveGamble/cJSON/tar.gz/refs/tags/v1.7.19", archive
    )
if (
    hashlib.sha256(archive.read_bytes()).hexdigest()
    != "7fa616e3046edfa7a28a32d5f9eacfd23f92900fe1f8ccd988c1662f30454562"
):
    sys.exit("cJSON checksum failed")
with tarfile.open(archive) as tar:
    for name in ("cJSON.c", "cJSON.h"):
        data = tar.extractfile("cJSON-1.7.19/" + name).read()
        if name == "cJSON.c":
            assert data.count(b"static error global_error") == 1
            data = data.replace(
                b"static error global_error",
                b"#ifdef _MSC_VER\n#define JSON_TLS __declspec(thread)\n#else\n#define JSON_TLS _Thread_local\n#endif\nstatic JSON_TLS error global_error",
            )
        dest = deps / name
        if not dest.exists() or dest.read_bytes() != data:
            dest.write_bytes(data)

revision = "dd573d8fa9264c646a400e96ce9f07dea6f156e4"
archive = deps / "pico.tgz"
if not archive.exists():
    urllib.request.urlretrieve(
        f"https://codeload.github.com/h2o/picohttpparser/tar.gz/{revision}", archive
    )
if (
    hashlib.sha256(archive.read_bytes()).hexdigest()
    != "242e0de712cbaf326a507028101916ab8310b34fd4eef112339c71fcbb02a753"
):
    sys.exit("picohttpparser checksum failed")
with tarfile.open(archive) as tar:
    for name in ("picohttpparser.c", "picohttpparser.h"):
        data = tar.extractfile(f"picohttpparser-{revision}/{name}").read()
        dest = deps / name
        if not dest.exists() or dest.read_bytes() != data:
            dest.write_bytes(data)


def run(*args):
    subprocess.run(args, cwd=root, check=True)


run(
    os.environ.get("WASM_CC", "clang"),
    "--target=wasm32-unknown-unknown",
    "-O3",
    "-ffreestanding",
    "-c",
    "graphics/visual.c",
    "-o",
    "build/visual.o",
)
run(
    os.environ.get("WASM_LD", "wasm-ld"),
    "--no-entry",
    "--strip-all",
    "--export=pulse_bins",
    "--export=pulse_curve",
    "--export=pulse_rows",
    "--export=pulse_output",
    "build/visual.o",
    "-o",
    "build/flow.wasm",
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
    print("static const struct Asset assets[]={" + ",\n".join(entries) + "};", file=f)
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
