"""Make distributions from the ZIP artifacts of Native release builds."""
import argparse
import hashlib
from pathlib import Path
import shutil
import tarfile
import tempfile
import zipfile

TARGETS = ("linux-x86_64", "linux-arm64", "macos-arm64", "windows-x86_64")
root = Path(__file__).resolve().parents[1]


def package(target, source, dest, version):
    windows = target.startswith("windows")
    linux = target.startswith("linux")
    name = f"pulse-{version}-{target}"
    archive = dest / (name + (".zip" if windows else ".tar.gz"))
    with tempfile.TemporaryDirectory() as tmp:
        stage = Path(tmp) / name
        stage.mkdir()
        for filename in ("README.md", "LICENSE", "config.example.json", "demo.json"):
            shutil.copyfile(root / filename, stage / filename)
        shutil.copyfile(root / "demo.json", stage / "config.json")
        shutil.copytree(root / "docs", stage / "docs")
        shutil.copytree(root / "licenses", stage / "licenses",
                        ignore=None if linux else shutil.ignore_patterns("Linux"))
        shutil.copyfile(root / "deploy/README.md", stage / "START-HERE.md")
        if linux:
            for filename in ("install.py", "pulse-gateway.service"):
                shutil.copyfile(root / "deploy" / filename, stage / filename)
        with zipfile.ZipFile(source / f"pulse-{target}.zip") as z:
            for path in z.namelist():
                entry = Path(path)
                if len(entry.parts) == 1 and (
                    (windows and (path == "pulse.exe" or path.lower().endswith(".dll")))
                    or (not windows and path == "pulse")
                ):
                    (stage / path).write_bytes(z.read(path))
                elif windows and len(entry.parts) == 2 and entry.parts[0] == "notices" and path.endswith(".txt"):
                    licenses = stage / "licenses/windows"
                    licenses.mkdir(exist_ok=True)
                    (licenses / entry.name).write_bytes(z.read(path))
        if windows:
            if not (stage / "pulse.exe").is_file() or not (stage / "gateway.dll").is_file():
                raise RuntimeError("Missing Windows executable or Blood DLL")
            if not (stage / "licenses/windows").is_dir():
                raise RuntimeError("Missing vcpkg notices")
            shutil.make_archive(str(archive.with_suffix("")), "zip", tmp, name)
        else:
            exe = stage / "pulse"
            content = exe.read_bytes()
            if linux:
                arch = 62 if target.endswith("x86_64") else 183
                if content[:4] != b"\x7fELF" or int.from_bytes(content[18:20], "little") != arch:
                    raise RuntimeError("Unexpected ELF architecture")
            elif content[:8] != bytes.fromhex("cffaedfe0c000001"):
                raise RuntimeError("Expected a Mach-O ARM64 binary")
            def metadata(info):
                info.uid = info.gid = 0
                info.uname = info.gname = "root"
                info.mode = 0o755 if info.isdir() or info.name == name + "/pulse" else 0o644
                info.mtime = 0
                return info
            with tarfile.open(archive, "w:gz") as tar:
                tar.add(stage, arcname=name, filter=metadata)
    return archive


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifacts", type=Path, default=root / "build/artifacts")
    parser.add_argument("--output", type=Path, default=root / "build/dist")
    parser.add_argument("--target", choices=TARGETS, action="append")
    args = parser.parse_args()
    version = "v" + (root / "package.blood").read_text().split('version: "')[1].split('"')[0]
    args.output.mkdir(parents=True, exist_ok=True)
    files = [package(t, args.artifacts, args.output, version) for t in args.target or TARGETS]
    with (args.output / "SHA256SUMS.txt").open("w", encoding="ascii", newline="\n") as f:
        for path in files:
            print(hashlib.sha256(path.read_bytes()).hexdigest(), path.name, sep="  ", file=f)
            print(path)
