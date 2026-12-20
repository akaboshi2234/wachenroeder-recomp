#!/usr/bin/env python3
"""End-to-end M2 pipeline: discover -> lift -> build AOT -> verify vs interpreter.

This is the reproducible acceptance test for static recompilation with a
locally supplied disc image (BYOA: nothing here is redistributed; every
intermediate stays inside the gitignored work directory):

  1. run the pure-interpreter build headlessly, collecting per-frame state
     checkpoint hashes and the fallback JSONL block log;
  2. extract the boot executable ``0;1`` from the user's disc image;
  3. ``discover.py`` (CFG recovery from the fallback log) and ``lift.py``
     (SH-2 -> C++20 blocks) generate ``blocks_gen_*.cpp`` under the workdir;
  4. configure/build the AOT executable with ``-DWACH_GENERATED_BLOCKS_DIR``;
  5. run the AOT build with the same deterministic input and compare both
     checkpoint traces with ``verify_trace.py``.

Exit codes: 0 = AOT and interpreter traces are identical, 1 = mismatch,
2 = setup/tool error.

Example:
    python3 tools/recomp/aot_pipeline.py --disc cache/track1.iso \\
        --frames 380 --workdir cache/aot --aot-build-dir build/aot \\
        --screenshot-png "$HOME/.hermes/reports/wachenroeder/latest.png"
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
TOOLS = Path(__file__).resolve().parent


def run(cmd: list[str], *, cwd: Path | None = None, log_path: Path | None = None) -> subprocess.CompletedProcess:
    proc = subprocess.run(cmd, cwd=cwd, text=True, capture_output=True, check=False)
    if log_path is not None:
        log_path.parent.mkdir(parents=True, exist_ok=True)
        log_path.write_text(
            "$ " + " ".join(str(c) for c in cmd) + "\n--- stdout ---\n" + proc.stdout + "\n--- stderr ---\n" + proc.stderr,
            encoding="utf-8",
        )
    return proc


def fail(message: str) -> int:
    print(f"error: {message}", file=sys.stderr)
    return 2


def parse_report_line(report_text: str, prefix: str) -> str:
    for line in report_text.splitlines():
        if line.startswith(prefix):
            return line.split(":", 1)[1].strip() if ":" in line else line.strip()
    return ""


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--disc", required=True, help="disc image (.cue, .chd or cooked .iso) supplied locally")
    parser.add_argument("--workdir", default="cache/aot", help="gitignored work directory (default: cache/aot)")
    parser.add_argument("--frames", type=int, default=380, help="frames to run/compare (default: 380)")
    parser.add_argument("--base", default="0x06004000", help="load address of 0;1 (default: 0x06004000)")
    parser.add_argument("--interp-build", default="build/linux-release/wach", help="pure-interpreter wach binary")
    parser.add_argument("--aot-build-dir", default="build/aot", help="CMake build directory for the AOT executable")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="parallel build jobs")
    parser.add_argument("--chunk-size", type=int, default=400, help="blocks per generated translation unit")
    parser.add_argument("--cmake", default="cmake", help="cmake executable (default: cmake)")
    parser.add_argument("--screenshot-png", default="", help="optional PNG output converted from the AOT frame 380 screenshot")
    args = parser.parse_args(argv)

    disc = Path(args.disc).resolve()
    if not disc.is_file():
        return fail(f"disc image not found: {disc}")
    if args.frames < 1:
        return fail("--frames must be >= 1")
    workdir = (REPO / args.workdir).resolve() if not Path(args.workdir).is_absolute() else Path(args.workdir)
    workdir.mkdir(parents=True, exist_ok=True)
    interp_bin = (REPO / args.interp_build) if not Path(args.interp_build).is_absolute() else Path(args.interp_build)
    aot_build_dir = (REPO / args.aot_build_dir) if not Path(args.aot_build_dir).is_absolute() else Path(args.aot_build_dir)
    if not interp_bin.is_file():
        return fail(
            f"interpreter baseline binary not found: {interp_bin}; configure/build it first: "
            f"{args.cmake} --preset linux-release && {args.cmake} --build --preset linux-release"
        )
    cmake = shutil.which(args.cmake) or args.cmake

    print(f"[1/7] interpreter baseline run ({args.frames} frames)")
    interp_trace = workdir / "interp_trace.jsonl"
    interp_fallback = workdir / "interp_fallback.jsonl"
    interp_report = workdir / "interp_report.txt"
    proc = run(
        [
            str(interp_bin),
            "--headless",
            "--frames",
            str(args.frames),
            "--disc",
            str(disc),
            "--trace-out",
            str(interp_trace),
            "--fallback-log",
            str(interp_fallback),
            "--screenshot",
            str(workdir / "interp_frame.ppm"),
        ],
        cwd=REPO,
    )
    if proc.returncode != 0:
        return fail(f"interpreter run failed ({proc.returncode}): {proc.stderr.strip()}")
    interp_report.write_text(proc.stdout, encoding="utf-8")

    print("[2/7] extract boot executable 0;1 from the local disc")
    extracted_dir = workdir / "extracted"
    manifest = extracted_dir / "manifest.json"
    proc = run(
        [
            sys.executable,
            str(REPO / "tools" / "disc" / "extract_files.py"),
            "--disc",
            str(disc),
            "--out",
            str(extracted_dir),
            "--name",
            "0;1",
            "--manifest",
            str(manifest),
        ],
        cwd=REPO,
    )
    if proc.returncode != 0:
        return fail(f"extract 0;1 failed ({proc.returncode}): {proc.stderr.strip()}")
    manifest_data = json.loads(manifest.read_text(encoding="utf-8"))
    files = manifest_data.get("files", manifest_data if isinstance(manifest_data, list) else [])
    if not files:
        return fail(f"extraction manifest has no entries: {manifest}")
    module_path = Path(files[0]["output"])
    if not module_path.is_file():
        return fail(f"extracted module missing: {module_path}")

    print("[3/7] discover.py (CFG recovery from fallback log)")
    blocks_json = workdir / "blocks.json"
    block_db = workdir / "blocks.sqlite"
    proc = run(
        [
            sys.executable,
            str(REPO / "tools" / "recomp" / "discover.py"),
            "--binary",
            str(module_path),
            "--base",
            args.base,
            "--fallback-log",
            str(interp_fallback),
            "--module",
            "0;1",
            "--out",
            str(blocks_json),
            "--db",
            str(block_db),
        ],
        cwd=REPO,
        log_path=workdir / "discover.log",
    )
    if proc.returncode != 0:
        return fail(f"discover.py failed: {proc.stderr.strip()}")
    print("  " + proc.stdout.strip().splitlines()[0])

    print("[4/7] lift.py (SH-2 -> C++20 blocks)")
    gen_dir = workdir / "generated"
    proc = run(
        [
            sys.executable,
            str(REPO / "tools" / "recomp" / "lift.py"),
            "--binary",
            str(module_path),
            "--base",
            args.base,
            "--blocks",
            str(blocks_json),
            "--out-dir",
            str(gen_dir),
            "--chunk-size",
            str(args.chunk_size),
        ],
        cwd=REPO,
        log_path=workdir / "lift.log",
    )
    if proc.returncode != 0:
        return fail(f"lift.py failed: {proc.stderr.strip()}")
    print("  " + proc.stdout.strip().splitlines()[0])

    print("[5/7] configure + build AOT executable (-DWACH_GENERATED_BLOCKS_DIR)")
    proc = run(
        [
            cmake,
            "-S",
            str(REPO),
            "-B",
            str(aot_build_dir),
            "-G",
            "Ninja",
            "-DCMAKE_BUILD_TYPE=Release",
            f"-DWACH_GENERATED_BLOCKS_DIR={gen_dir}",
        ],
        cwd=REPO,
        log_path=workdir / "cmake_configure.log",
    )
    if proc.returncode != 0:
        return fail(f"cmake configure failed: {proc.stderr.strip()[-800:]}")
    proc = run([cmake, "--build", str(aot_build_dir), "-j", str(args.jobs)], cwd=REPO, log_path=workdir / "cmake_build.log")
    if proc.returncode != 0:
        return fail(f"AOT build failed: {proc.stderr.strip()[-800:]}")
    aot_bin = aot_build_dir / "wach"
    if not aot_bin.is_file():
        return fail(f"AOT executable not found after build: {aot_bin}")

    print(f"[6/7] AOT run ({args.frames} frames, same deterministic input)")
    aot_trace = workdir / "aot_trace.jsonl"
    aot_fallback = workdir / "aot_fallback.jsonl"
    aot_report = workdir / "aot_report.txt"
    proc = run(
        [
            str(aot_bin),
            "--headless",
            "--frames",
            str(args.frames),
            "--disc",
            str(disc),
            "--trace-out",
            str(aot_trace),
            "--fallback-log",
            str(aot_fallback),
            "--screenshot",
            str(workdir / "aot_frame.ppm"),
        ],
        cwd=REPO,
    )
    if proc.returncode != 0:
        return fail(f"AOT run failed ({proc.returncode}): {proc.stderr.strip()}")
    aot_report.write_text(proc.stdout, encoding="utf-8")

    print("[7/7] verify_trace.py (AOT runtime vs interpreter trace)")
    report_json = workdir / "verify_report.json"
    proc = run(
        [
            sys.executable,
            str(REPO / "tools" / "recomp" / "verify_trace.py"),
            "--runtime",
            str(aot_trace),
            "--oracle",
            str(interp_trace),
            "--json",
            str(report_json),
        ],
        cwd=REPO,
        log_path=workdir / "verify.log",
    )
    print(proc.stdout.strip())
    if proc.stderr.strip():
        print(proc.stderr.strip(), file=sys.stderr)

    if args.screenshot_png:
        ffmpeg = shutil.which("ffmpeg")
        if ffmpeg is None:
            print("warning: ffmpeg not found; screenshot PNG not written", file=sys.stderr)
        else:
            out_png = Path(args.screenshot_png).expanduser()
            out_png.parent.mkdir(parents=True, exist_ok=True)
            conv = run([ffmpeg, "-y", "-v", "error", "-i", str(workdir / "aot_frame.ppm"), "-frames:v", "1", str(out_png)])
            if conv.returncode != 0:
                print(f"warning: PNG conversion failed: {conv.stderr.strip()}", file=sys.stderr)
            else:
                print(f"screenshot  : {out_png}")

    verify = json.loads(report_json.read_text(encoding="utf-8"))
    aot_text = aot_report.read_text(encoding="utf-8")
    print("summary:")
    print(f"  blocks    : {parse_report_line(aot_text, 'blocks')}")
    print(f"  engine    : {parse_report_line(aot_text, 'engine')}")
    print(f"  checkpoint: {parse_report_line(aot_text, 'checkpoint')}")
    print(
        f"  trace     : frames_compared={verify['frames_compared']} fields_compared={verify['fields_compared']} "
        f"mismatches={len(verify['mismatches'])} ok={verify['ok']}"
    )
    if proc.returncode != 0 or not verify.get("ok"):
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
