#!/usr/bin/env python3
"""Stage the portable BYOA package (Linux or Windows).

Run from the repository root after building the portable preset:

    cmake --preset portable-linux && cmake --build --preset portable-linux
    python3 scripts/package-portable.py --build build-portable --platform linux

The package contains NO game files: the user selects their own Wachenröder
disc (CHD/CUE/BIN) on first run and everything derived from it is built
locally into a private data directory. This script rejects any game-derived,
generated or user file and verifies the archive listing afterwards.
"""
from __future__ import annotations

import argparse
import shutil
import sys
import tarfile
import zipfile
from hashlib import sha256
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
RUNTIME_HEADERS = ["aot_helpers.hpp", "abi.hpp", "recomp.hpp", "sh2.hpp", "bus.hpp", "device.hpp", "types.hpp"]
FORBIDDEN_SUFFIXES = {".iso", ".chd", ".cue", ".bin", ".img", ".ppm", ".bmp", ".so", ".dll", ".pyc", ".cpp"}
FORBIDDEN_NAMES = {
    "complete",
    "disc.json",
    "track1.iso",
    "blocks.json",
    "fallback.jsonl",
    "baseline_trace.jsonl",
    "libwachblocks.so",
    "wachblocks.dll",
}
FORBIDDEN_DIRS = {"generated", "extracted", "recompdata", "cache", "work", "saves", "logs"}


def check_source(path: Path, name: str) -> None:
    lower = path.name.lower()
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"not a regular file: {path}")
    if name != "WachRecomp.lib" and (
        path.suffix.lower() in FORBIDDEN_SUFFIXES
        or lower in FORBIDDEN_NAMES
        or (lower.startswith("blocks_gen_") and lower.endswith(".cpp"))
    ):
        raise ValueError(f"refusing to package game-derived or generated file: {path}")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", type=Path, default=Path("build-portable"))
    parser.add_argument("--platform", choices=("linux", "windows"), default="linux" if sys.platform != "win32" else "windows")
    parser.add_argument("--zig", type=Path, help="Optional Zig directory containing zig, LICENSE, README.md and lib/")
    args = parser.parse_args(argv)

    build = args.build if args.build.is_absolute() else REPO / args.build
    exe_name = "WachRecomp.exe" if args.platform == "windows" else "WachRecomp"
    exe = build / exe_name
    if not exe.is_file():
        raise SystemExit(f"Missing {exe}. Build with -DWACH_PORTABLE=ON first.")
    label = "Windows-x64" if args.platform == "windows" else "Linux-x64"
    out_dir = build / f"Wachenroeder-Recomp-{label}"
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True)

    files: dict[str, Path] = {}

    def add(src: Path, name: str | None = None) -> None:
        src = src if src.is_absolute() else REPO / src
        dest = name or src.name
        parts = Path(dest).parts
        if dest in files or ".." in parts or Path(dest).is_absolute():
            raise ValueError(f"invalid package path: {dest}")
        check_source(src, dest)
        files[dest] = src

    add(exe, exe_name)
    add(REPO / "config.toml")
    add(REPO / "game.cfg")
    for locale in ("ja-JP", "en-US", "pt-BR"):
        add(REPO / "strings" / f"{locale}.json", f"strings/{locale}.json")
    for header in RUNTIME_HEADERS:
        add(REPO / "src" / "runtime" / header, f"include/runtime/{header}")
    add(REPO / "docs" / "PORTABLE.md", "README.md")
    add(REPO / "third_party/imgui/LICENSE.txt", "licenses/ImGui.txt")
    if args.platform == "windows":
        implib = build / "WachRecomp.lib"
        if not implib.is_file():
            raise SystemExit(f"Missing {implib}: the Windows portable build needs the executable import library.")
        files["WachRecomp.lib"] = implib
    if args.zig:
        zig = args.zig if args.zig.is_absolute() else (Path.cwd() / args.zig)
        zig_names = ["zig.exe" if args.platform == "windows" else "zig", "LICENSE", "README.md"]
        for name in zig_names:
            add(zig / name, f"tools/zig/{name}")
        lib_root = zig / "lib"
        if not lib_root.is_dir():
            raise SystemExit(f"Missing {lib_root} in Zig directory")
        for file in sorted(lib_root.rglob("*")):
            if file.is_file():
                add(file, "tools/zig/lib/" + file.relative_to(lib_root).as_posix())

    for name in sorted(files):
        target = out_dir / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(files[name], target)
    # Final guard over the staged tree.
    for target in out_dir.rglob("*"):
        if target.is_dir():
            continue
        rel = target.relative_to(out_dir)
        if rel.parts and rel.parts[0] in FORBIDDEN_DIRS:
            raise ValueError(f"package contains generated/user directory: {rel}")
        lower = target.name.lower()
        if target.suffix.lower() in FORBIDDEN_SUFFIXES or lower in FORBIDDEN_NAMES or (
            lower.startswith("blocks_gen_") and lower.endswith(".cpp")
        ):
            raise ValueError(f"package contains game-derived or generated file: {rel}")
    if (out_dir / "generated").exists() or (out_dir / "extracted").exists() or (out_dir / "recompdata").exists():
        raise ValueError("Package contains generated game data")

    expected = {f"{out_dir.name}/{name}" for name in files}
    if args.platform == "windows":
        out_archive = out_dir.parent / (out_dir.name + ".zip")
        tmp = out_archive.with_suffix(".zip.partial")
        with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED) as archive:
            for name in sorted(files):
                archive.write(out_dir / name, f"{out_dir.name}/{name}")
        with zipfile.ZipFile(tmp) as archive:
            if {info.filename for info in archive.infolist()} != expected:
                raise ValueError("Archive verification failed")
    else:
        out_archive = out_dir.parent / (out_dir.name + ".tar.gz")
        tmp = out_archive.with_suffix(".tar.gz.partial")
        with tarfile.open(tmp, "w:gz") as archive:
            archive.add(out_dir, arcname=out_dir.name)
        with tarfile.open(tmp) as archive:
            names = {member.name for member in archive.getmembers() if member.isfile()}
            if names != expected:
                raise ValueError("Archive verification failed")
    tmp.replace(out_archive)
    print(out_dir)
    print(out_archive, len(files), sha256(out_archive.read_bytes()).hexdigest())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
