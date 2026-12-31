"""Train a Linux Blood PGO build using the local core benchmark."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OUT = ROOT / "build/opt/pgo"


def train(work, profdata):
    env = dict(os.environ, BLOOD_CPU="generic")

    def run(*args, **extra):
        subprocess.run(args, cwd=work, env={**env, **extra}, check=True)

    for name in ("src", "native", "web"):
        shutil.copytree(ROOT / name, work / name)
    for name in ("build.py", "tools/civet.py", "demo.json", "CMakeLists.txt",
                 "package.blood", "build/gateway.h", "build/pulse_json.hpp", "build/flow.wasm", "build/server.tar.gz"):
        (work / name).parent.mkdir(exist_ok=True)
        shutil.copyfile(ROOT / name, work / name)

    # Only cdylib/executable builds can link the LLVM profiling runtime.
    # The shared C++ probe provides both main() and all pg_* callbacks.
    manifest = work / "package.blood"
    original = manifest.read_text()
    if original.count("ffi: Ffi {") != 1 or "linux:" in original:
        sys.exit("Review the training FFI declaration for this package.blood")
    manifest.write_text(original.replace(
        "ffi: Ffi {", 'ffi: Ffi { linux: Link { lib_dirs: ["vendor/lib"], libs: ["pgprobe"] },'))
    lib = work / "vendor/lib"
    lib.mkdir(parents=True)
    cxx = env.get("CXX", "c++")
    run(cxx, "-std=c++17", "-O2", "-fPIC", "-shared", "-Ibuild", HERE / "probe.cpp",
        "-o", lib / "libpgprobe.so")
    build = ("blood", "build", "--release", "--opt", "3", "--lto", "full")
    run(*build, "--emit", "cdylib", "--pgo", f"generate={work}",
        "--emit-header", "gateway.h", "-o", "libgateway.so")
    if (work / "gateway.h").read_bytes() != (work / "build/gateway.h").read_bytes():
        sys.exit("Stale build/gateway.h. Run python3 build.py first.")
    run(cxx, "-Lvendor/lib", "-L.", "-Wl,--no-as-needed", "-lpgprobe", "-lgateway",
        "-o", "train")
    paths = [str(lib), str(work), env.get("LD_LIBRARY_PATH", "")]
    run("./train", "500", LD_LIBRARY_PATH=os.pathsep.join(filter(None, paths)),
        LLVM_PROFILE_FILE=str(work / "train.profraw"))
    run(profdata, "merge", "-o", "train.profdata", "train.profraw")

    # Restore the production FFI. Re-use the normal checksum and native build.
    manifest.write_text(original)
    run(*build, "--emit", "staticlib", "--pgo", f"use={work / 'train.profdata'}",
        "--emit-header", "build/gateway.h", "-o", "build/gateway.a")
    run(sys.executable, "build.py", "--assets")
    (work / "build/pulse").replace(OUT / "pulse")


def main():
    if sys.platform != "linux":
        sys.exit("This opt-in PGO build requires Linux.")
    override = os.environ.get("LLVM_PROFDATA")
    profdata = (shutil.which(override) if override else
                shutil.which("llvm-profdata-19") or shutil.which("llvm-profdata"))
    if not profdata:
        sys.exit("Set LLVM_PROFDATA to the matching llvm-profdata executable.")
    if not all((ROOT / "build" / f).is_file() for f in ("gateway.h", "flow.wasm", "server.tar.gz")):
        sys.exit("Run python3 build.py first.")
    OUT.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=OUT) as tmp:
        train(Path(tmp), Path(profdata).absolute())
    print(f"Built {OUT / 'pulse'}")


if __name__ == "__main__":
    main()
