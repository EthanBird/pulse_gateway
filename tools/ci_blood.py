"""Fetch the exact Blood toolchain for a GitHub-hosted runner."""
import hashlib
import os
from pathlib import Path
import shutil
import sys
import urllib.request

digests = {
    "linux-x86_64": "6722f48ec0407017595c0539682077132385607710f1657e3766884a6483365b",
    "linux-arm64": "657610f36a2c0b04148a651f2f1308f58ef304e11f2991a4b7e0ad2207db1bce",
    "macos-arm64": "67037f4b13d6e8eacfd9f320dac2a02f9f6fe393263bed06d02ba281db2d9ee1",
    "windows-x86_64": "096ab95093b94792736121437f43f5eed7a240d14030196c126db79dd1f6aa0b",
}
target = sys.argv[1]
archive = Path(os.environ["RUNNER_TEMP"]) / (
    f"blood-0.0.28-{target}" + (".zip" if os.name == "nt" else ".tar.gz")
)
url = f"https://github.com/anomalyco/blood/releases/download/v0.0.28/{archive.name}"
urllib.request.urlretrieve(url, archive)
with archive.open("rb") as stream:
    if hashlib.file_digest(stream, "sha256").hexdigest() != digests[target]:
        sys.exit("Unexpected Blood digest")
root = archive.parent / "blood-toolchain"
shutil.unpack_archive(archive, root)
exe = next(root.rglob("blood.exe" if os.name == "nt" else "blood"))
std = next(root.rglob("sysroot.k2")).parent
with open(os.environ["GITHUB_PATH"], "a", encoding="utf-8") as f:
    print(exe.parent, file=f)
with open(os.environ["GITHUB_ENV"], "a", encoding="utf-8") as f:
    print(f"BLOOD_STD_STORE={std}", file=f)
