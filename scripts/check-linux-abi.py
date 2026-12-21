#!/usr/bin/env python3
"""Check a Linux portable release binary before publishing it.

Verifies that the launcher never requires a glibc newer than the release
baseline (Ubuntu 22.04 / glibc 2.35), that its libstdc++ symbol versions do
not exceed the matching toolchain, that every shared library resolves, and
that SDL3 is linked statically into the executable (the package does not ship
libSDL3.so).

Usage:
    python3 scripts/check-linux-abi.py path/to/WachRecomp [--max-glibc 2.35]
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path


def parse_version(text: str) -> tuple[int, ...]:
    return tuple(int(part) for part in text.split("."))


def version_text(parts: tuple[int, ...]) -> str:
    return ".".join(str(part) for part in parts)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("launcher", type=Path)
    parser.add_argument("--max-glibc", default="2.35", help="highest allowed GLIBC_* requirement (default 2.35)")
    parser.add_argument("--max-glibcxx", default="3.4.29",
                        help="highest allowed GLIBCXX_* requirement (default 3.4.29, GCC 11 / Ubuntu 22.04)")
    args = parser.parse_args(argv)

    try:
        exe = args.launcher.resolve(strict=True)
    except FileNotFoundError:
        print(f"error: launcher not found: {args.launcher}", file=sys.stderr)
        return 1
    if not exe.is_file():
        print(f"error: not a regular file: {exe}", file=sys.stderr)
        return 1
    env = dict(os.environ, LC_ALL="C")

    def run(cmd: list[str]) -> subprocess.CompletedProcess[str]:
        return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, env=env)

    readelf = run(["readelf", "--wide", "--version-info", exe])
    if readelf.returncode != 0:
        print(readelf.stdout, end="")
        print(f"error: readelf failed for {exe}", file=sys.stderr)
        return 1
    glibc_versions = re.findall(r"\bName:\s+GLIBC_(\d+(?:\.\d+)+)\b", readelf.stdout)
    if not glibc_versions:
        print(f"error: no GLIBC requirements found in {exe}", file=sys.stderr)
        return 1
    highest_glibc = max(parse_version(v) for v in glibc_versions)
    glibcxx_versions = re.findall(r"\bName:\s+GLIBCXX_(\d+(?:\.\d+)+)\b", readelf.stdout)
    highest_glibcxx = max((parse_version(v) for v in glibcxx_versions), default=(0,))
    print(f"Highest required GLIBC: {version_text(highest_glibc)} (limit {args.max_glibc})")
    print(f"Highest required GLIBCXX: {version_text(highest_glibcxx)} (limit {args.max_glibcxx})")

    failures: list[str] = []
    if highest_glibc > parse_version(args.max_glibc):
        failures.append(f"GLIBC_{version_text(highest_glibc)} exceeds GLIBC_{args.max_glibc}")
    if highest_glibcxx > parse_version(args.max_glibcxx):
        failures.append(f"GLIBCXX_{version_text(highest_glibcxx)} exceeds GLIBCXX_{args.max_glibcxx}")

    libs = run(["ldd", exe])
    print(libs.stdout, end="")
    if libs.returncode != 0 or "not found" in libs.stdout:
        failures.append("unresolved launcher shared-library dependencies")
    if "libSDL3.so" in libs.stdout:
        failures.append("the release launcher must link SDL3 statically")

    if failures:
        for failure in failures:
            print(f"error: {failure}", file=sys.stderr)
        return 1
    print("Linux ABI check OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
