"""Verify Apple's relay initializer when only the Windows policy changed.

All other sources, including the rest of ws.c, must still match byte for byte.
No SDK is needed to compile this single self-contained integer assignment.
"""

import re
import subprocess
import sys


def git(*args):
    return subprocess.check_output(["git", *args])


def apple_projection(commit):
    entry = git("ls-tree", commit, "--", "native/ws.c")
    if not entry.startswith(b"100644 blob "):
        raise ValueError("Expected a regular C source file")
    source = git("show", commit + ":native/ws.c")
    start = source.index(b"\nvoid ws_init(int cpus) {")
    end = source.index(b"\n\nstatic bool init_wake(", start)
    init = source[start:end]
    # Only accept the existing integer policy, optionally guarded for Win32.
    policy = rb"shard_count = cpus <= [0-9]+ \? 2 : SHARDS;"
    guard = (
        rb"#ifdef _WIN32\s+(?:/\*(?:[^*]|\*(?!/))*\*/\s+)?" + policy + rb"\s+#else\s+"
    )
    if not re.fullmatch(
        rb"\nvoid ws_init\(int cpus\) \{\s+(?:"
        + guard
        + rb")?"
        + policy
        + rb"\s+(?:#endif\s+)?\}",
        init,
    ):
        raise ValueError("Unexpected changes to the relay initializer")
    # Compare both preprocessed tokens and the ARM64 Mach-O function object.
    args = ["clang", "--target=arm64-apple-macos15", "-O3", "-std=gnu11", "-x", "c"]
    unit = b"enum { SHARDS = 4 }; int shard_count;" + init + b"\n"
    active = subprocess.check_output(args + ["-E", "-P", "-"], input=unit)
    obj = subprocess.check_output(args + ["-c", "-o", "-", "-"], input=unit)
    return source[:start], source[end:], active.split(), obj


if __name__ == "__main__":
    if apple_projection(sys.argv[1]) != apple_projection(sys.argv[2]):
        sys.exit("Apple relay sources or compiled initializer differ")
    print("Unchanged Apple relay and identical arm64 initializer verified")
