#!/usr/bin/env python3
"""Simulated upgrade path test: new launcher + prepared data from an old version.

No game disc is required. The script compiles a legacy block module (no ABI
exports, like the v0.1 package), creates a synthetic prepared data directory
with v1 metadata/profile/saves, and drives the new launcher through:

  1. --module-info on the legacy module (reports legacy ABI 1, compatible)
  2. --module-info on a future ABI module (rejected, exit 1)
  3. --upgrade: recompiles the module to the current ABI and updates disc.json
     and the complete marker while preserving launcher.json, saves/, music/
     and launcher/art/ byte for byte; a second --upgrade is a no-op
  4. --play on a fresh legacy data directory triggers the same automatic
     upgrade before booting (the dummy cooked image then fails to boot)
  5. legacy compatibility fallback: when regeneration is impossible the old
     ABI 1 module is kept with a warning instead of failing

Usage:
    python3 scripts/test-upgrade.py [--launcher build-portable/WachRecomp]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

MODULE_SOURCE = r"""#include "runtime/aot_helpers.hpp"
using namespace wach;
namespace {
void block_fixture(::wach::Sh2& cpu, ::wach::Bus& bus) {
    (void)bus;
    ::wach::Sh2State& s = cpu.state();
    s.pc += 2u;
    s.in_delay_slot = false;
    cpu.aot_finish_instruction(1u);
}
}  // namespace
WACH_REGISTER_BLOCK_META(CpuRole::Master, 0x06004000u, &block_fixture, 2u, 1u);
"""

FUTURE_SOURCE = r"""#if defined(_WIN32)
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif
extern "C" EXPORT unsigned wach_module_abi_version() { return 99u; }
extern "C" EXPORT unsigned wach_module_capabilities() { return 0u; }
"""

LEGACY_DISC_JSON = """{
  "schema": "wach.portable/1",
  "version": "0.1.0",
  "source": "/nonexistent/does-not-exist.cue",
  "product": "GS-9183",
  "title": "WACHENRODER",
  "boot_executable": "0;1",
  "blocks_lifted": 5207,
  "module": "libwachblocks.so",
  "launcher_art": ["title.ppm"],
  "music_complete": true
}
"""

LEGACY_MARKER = """WachenroederRecomp portable runtime
version 0.1.0
product GS-9183
source /nonexistent/does-not-exist.cue
blocks 5207
module libwachblocks.so
"""

LEGACY_CONFIG = """{
  "schema": "wach.launcher/1",
  "ui_language": "en-US",
  "game_language": "pt-BR",
  "fullscreen": true,
  "vsync": false,
  "music_volume": 35,
  "music_repeat": "one",
  "music_track": 12
}
"""

PRESERVED = [
    "launcher.json",
    "saves/2/current.lstr",
    "saves/backup_ram.bin",
    "music/manifest.json",
    "music/tracks/bgm_000.adx",
    "launcher/art/title.ppm",
]


def run(cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
    merged = dict(os.environ)
    merged.setdefault("SDL_VIDEODRIVER", "dummy")
    merged.setdefault("SDL_AUDIODRIVER", "dummy")
    if env:
        merged.update(env)
    return subprocess.run(cmd, cwd=str(cwd) if cwd else None, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, env=merged)


def fail(message: str, result: subprocess.CompletedProcess[str] | None = None) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    if result is not None:
        print(f"  command: {' '.join(result.args)}", file=sys.stderr)
        print(f"  exit: {result.returncode}", file=sys.stderr)
        print("  output:\n" + "\n".join("    " + line for line in result.stdout.splitlines()), file=sys.stderr)
    raise SystemExit(1)


def expect(condition: bool, message: str, result: subprocess.CompletedProcess[str] | None = None) -> None:
    if not condition:
        fail(message, result)


def expect_output(result: subprocess.CompletedProcess[str], *needles: str) -> None:
    for needle in needles:
        expect(needle in result.stdout, f"output missing {needle!r}", result)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def snapshot(root: Path) -> dict[str, str]:
    return {rel: sha256(root / rel) for rel in PRESERVED}


def compile_module(cxx: str, include_dir: Path, source_text: str, output: Path, extra: list[str] | None = None) -> None:
    src = output.with_suffix(".cpp")
    src.write_text(source_text, encoding="utf-8")
    cmd = [cxx, "-std=c++20", "-O1", "-shared", "-fPIC", "-I", str(include_dir), str(src), "-o", str(output)]
    if extra:
        cmd.extend(extra)
    result = run(cmd)
    if result.returncode != 0:
        fail(f"failed to compile fixture module {output.name}", result)
    src.unlink(missing_ok=True)


def make_legacy_data_dir(root: Path, cxx: str, include_dir: Path, *, with_generated: bool = True) -> Path:
    data = root
    data.mkdir(parents=True, exist_ok=True)
    (data / "disc.json").write_text(LEGACY_DISC_JSON, encoding="utf-8")
    (data / "complete").write_text(LEGACY_MARKER, encoding="utf-8")
    (data / "track1.iso").write_bytes(b"not a real cooked Track 1 image\n")
    for rel, content in {
        "launcher.json": LEGACY_CONFIG,
        "saves/2/current.lstr": "legacy save v1 sentinel\n",
        "saves/backup_ram.bin": "legacy backup ram sentinel\n",
        "music/manifest.json": '{"schema":"wach.music/1","complete":true,"tracks":[]}\n',
        "music/tracks/bgm_000.adx": "legacy music sentinel\n",
        "launcher/art/title.ppm": "P6\n1 1\n255\n\x01\x02\x03",
    }.items():
        path = data / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8", errors="surrogateescape")
    compile_module(cxx, include_dir, MODULE_SOURCE, data / "libwachblocks.so")
    if with_generated:
        generated = data / "generated"
        generated.mkdir(parents=True, exist_ok=True)
        (generated / "blocks_gen_000.cpp").write_text(MODULE_SOURCE, encoding="utf-8")
    (data / "work").mkdir(parents=True, exist_ok=True)
    return data


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    default_launcher = REPO / ("build-portable/WachRecomp.exe" if sys.platform == "win32" else "build-portable/WachRecomp")
    parser.add_argument("--launcher", type=Path, default=default_launcher)
    parser.add_argument("--include-dir", type=Path, default=REPO / "src")
    parser.add_argument("--config", type=Path, default=REPO / "config.toml")
    args = parser.parse_args(argv)

    launcher = args.launcher if args.launcher.is_absolute() else (REPO / args.launcher)
    if not launcher.is_file():
        print(f"error: launcher not found: {launcher}", file=sys.stderr)
        return 1
    if sys.platform == "win32":
        print("SKIP: simulated upgrade test uses POSIX shared-library fixtures (covered by wach_upgrade_test on Windows)")
        return 0
    cxx = os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
    if not cxx:
        print("error: no C++ compiler found in PATH", file=sys.stderr)
        return 1
    include_dir = args.include_dir if args.include_dir.is_absolute() else (REPO / args.include_dir)
    if not (include_dir / "runtime/abi.hpp").is_file():
        print(f"error: invalid runtime include directory: {include_dir}", file=sys.stderr)
        return 1
    config = args.config if args.config.is_absolute() else (REPO / args.config)

    work = Path(tempfile.mkdtemp(prefix="wach-upgrade-test-"))
    try:
        # 1. Legacy module (no ABI export) is reported as ABI 1 and compatible.
        data = make_legacy_data_dir(work / "upgrade", cxx, include_dir)
        before = snapshot(data)
        legacy_info = run([str(launcher), "--module-info", str(data / "libwachblocks.so")])
        expect(legacy_info.returncode == 0, "legacy module should be compatible", legacy_info)
        expect_output(legacy_info, "module ABI: 1 (legacy, no ABI export)", "module capabilities: 0x0",
                      "launcher ABI: ", "compatible: yes")

        # 2. Module from a newer launcher (ABI 99) is rejected with exit 1.
        future_module = work / "future.so"
        compile_module(cxx, include_dir, FUTURE_SOURCE, future_module)
        future_info = run([str(launcher), "--module-info", str(future_module)])
        expect(future_info.returncode == 1, "future ABI module must be rejected", future_info)
        expect_output(future_info, "module ABI: 99 (newer than launcher)", "compatible: no",
                      "newer than this launcher")

        # 3. --upgrade regenerates the module into ABI 2 preserving user data.
        upgraded = run([str(launcher), "--upgrade", "--data", str(data)])
        expect(upgraded.returncode == 0, "--upgrade failed", upgraded)
        expect_output(upgraded, "runtime upgrade: prepared data uses module ABI 1", "ABI 1 -> 2",
                      "runtime upgraded to module ABI 2")
        disc = json.loads((data / "disc.json").read_text(encoding="utf-8"))
        expect(disc.get("schema") == "wach.portable/2", f"disc.json schema not upgraded: {disc.get('schema')}")
        expect(disc.get("module_abi") == 2 and disc.get("runtime_abi") == 2, f"disc.json ABI not upgraded: {disc}")
        for key, value in {
            "source": "/nonexistent/does-not-exist.cue",
            "product": "GS-9183",
            "title": "WACHENRODER",
            "boot_executable": "0;1",
            "blocks_lifted": 5207,
            "module": "libwachblocks.so",
            "music_complete": True,
        }.items():
            expect(disc.get(key) == value, f"disc.json lost field {key}: {disc.get(key)!r}")
        expect(disc.get("launcher_art") == ["title.ppm"], "disc.json lost launcher_art")
        marker = (data / "complete").read_text(encoding="utf-8")
        expect(marker.count("runtime_abi 2\n") == 1, f"complete marker runtime_abi mismatch:\n{marker}")
        for line in ("version 0.1.0", "product GS-9183", "blocks 5207", "module libwachblocks.so"):
            expect(line in marker, f"complete marker lost {line!r}")
        expect(snapshot(data) == before, "profile/saves/music/launcher art changed during --upgrade")
        new_info = run([str(launcher), "--module-info", str(data / "libwachblocks.so")])
        expect(new_info.returncode == 0, "regenerated module should be compatible", new_info)
        expect_output(new_info, "module ABI: 2 (versioned)", "block-metadata", "abi-versioning", "compatible: yes")

        module_hash = sha256(data / "libwachblocks.so")
        again = run([str(launcher), "--upgrade", "--data", str(data)])
        expect(again.returncode == 0, "second --upgrade failed", again)
        expect_output(again, "runtime up to date (module ABI 2)")
        expect(sha256(data / "libwachblocks.so") == module_hash, "no-op --upgrade rewrote the module")
        expect(snapshot(data) == before, "no-op --upgrade changed preserved files")

        # 4. --play on a fresh legacy directory upgrades before loading/booting.
        play_data = make_legacy_data_dir(work / "play", cxx, include_dir)
        play_before = snapshot(play_data)
        played = run([str(launcher), "--play", "--data", str(play_data), "--headless", "--frames", "1",
                      "--config", str(config)])
        expect(played.returncode != 0, "dummy cooked image should not boot", played)
        expect_output(played, "runtime upgrade: prepared data uses module ABI 1", "runtime module regenerated: ABI 1 -> 2")
        play_disc = json.loads((play_data / "disc.json").read_text(encoding="utf-8"))
        expect(play_disc.get("schema") == "wach.portable/2" and play_disc.get("module_abi") == 2,
               f"--play did not auto-upgrade metadata: {play_disc}")
        expect(snapshot(play_data) == play_before, "--play upgrade changed preserved files")
        play_info = run([str(launcher), "--module-info", str(play_data / "libwachblocks.so")])
        expect_output(play_info, "module ABI: 2 (versioned)")

        # 5. Legacy fallback: no generated sources and no extracted/0 -> keep ABI 1.
        fallback_data = make_legacy_data_dir(work / "fallback", cxx, include_dir, with_generated=False)
        fallback_module = sha256(fallback_data / "libwachblocks.so")
        fallback = run([str(launcher), "--upgrade", "--data", str(fallback_data)])
        expect(fallback.returncode == 0, "legacy fallback should succeed with a warning", fallback)
        expect_output(fallback, "runtime upgrade failed", "continuing with legacy module ABI 1",
                      "runtime compatible with legacy module ABI 1")
        expect(sha256(fallback_data / "libwachblocks.so") == fallback_module, "fallback modified the legacy module")
        fallback_disc = json.loads((fallback_data / "disc.json").read_text(encoding="utf-8"))
        expect(fallback_disc.get("schema") == "wach.portable/1", "fallback should not rewrite disc.json")
    finally:
        shutil.rmtree(work, ignore_errors=True)

    print("PASS upgrade path (legacy ABI 1 module + new launcher, profile/saves preserved)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
