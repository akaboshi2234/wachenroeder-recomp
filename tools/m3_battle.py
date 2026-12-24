#!/usr/bin/env python3
"""Drive the pre-battle character-select screen into the first battle.

This is a local integration helper for developers. It needs your own disc and
a slot-2 save captured while the character-select screen (``SELECTED`` /
``A: SELECT   START: BATTLE   X: STATUS``) is on screen, made with the same
runtime/state layout you are running. Save slots are local runtime snapshots,
not emulator memory cards: checksums can stay valid while an older runtime's
state layout is rejected. When a slot is rejected, create a fresh one on the
SELECTED screen with F5 / ``--save-slot 2`` in a normal run, or let this tool
replay from the title with ``--make-psel-save DIR`` (about 47,600 frames).

The helper copies config/game.cfg/strings and the saves tree into a temporary
directory, sets WACH_PAD_SCRIPT to the verified route (Right, A, Start, then
the usual A/Start cadence) and runs the headless runtime for N frames. It
passes only when the trace shows the VRAM leaving the static character-select
image and continuing to change as the first battle map runs. Nothing is
downloaded, modified or committed.

Usage:
    python3 tools/m3_battle.py --disc cache/track1.iso --saves saves \
        --screenshot cache/audit/battle.ppm
    python3 tools/m3_battle.py --disc cache/track1.iso \
        --make-psel-save cache/audit/psel_saves
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

# Verified route from the character-select screen (local frame numbers,
# inclusive, 1-based like WACH_PAD_SCRIPT). Right moves the cursor from
# Lucian to Carol, A selects her, Start accepts the mission.
PSEL_EVENTS = ((10, 14, 2), (30, 39, 128), (60, 100, 64))
# Frame where the title/prologue replay cadence reaches SELECTED.
PSEL_REPLAY_FRAMES = 47600
STALE_SAVE_HINT = (
    "the save slot was rejected (missing, damaged or incompatible). Save slots are "
    "local runtime snapshots tied to the current state layout; a slot from an older "
    "runtime can keep a valid checksum and still fail restore. Create a fresh slot 2 "
    "on the SELECTED screen with the current build (F5, --save-slot 2, or "
    "`tools/m3_battle.py --make-psel-save DIR`)."
)


def battle_events(frames: int) -> list[tuple[int, int, int]]:
    """Return the pad events from the character-select screen to the battle.

    After the Start press the game shows the mission-objective screen and
    loads the first battle map; the same A/Start cadence used by
    tools/m3_replay.py advances the dialogue and menus. Values are
    (first_frame, last_frame, Smpc::PadButton mask) as accepted by
    WACH_PAD_SCRIPT.
    """
    if frames < 1:
        raise ValueError("frames must be positive")
    events = [(min(a, frames), min(b, frames), m) for a, b, m in PSEL_EVENTS if a <= frames]
    i = 150
    while i <= frames:
        events.append((i, min(i + 9, frames), 128 if (i // 20) % 2 == 0 else 64))
        i += 20
    return events


def encode_events(events: list[tuple[int, int, int]]) -> str:
    return ",".join(f"{first} {last} {mask}" for first, last, mask in events)


def trace_hashes(trace_path: Path) -> list[tuple[int, dict[str, str]]]:
    """Read --trace-out JSONL and return (frame, hashes dict) rows."""
    rows = []
    with trace_path.open() as handle:
        for line in handle:
            if not line.strip():
                continue
            entry = json.loads(line)
            hashes = {str(k): str(v) for k, v in entry["hashes"].items()}
            rows.append((int(entry["frame"]), hashes))
    return rows


def trace_states(trace_path: Path) -> list[tuple[int, str]]:
    """Read --trace-out JSONL and return (frame, master hash) pairs."""
    return [(frame, hashes["master"]) for frame, hashes in trace_hashes(trace_path)]


def left_character_select(states: list[tuple[int, str]]) -> bool:
    """True when the master state changed after frame 1."""
    if len(states) < 2:
        return False
    initial = next((h for frame, h in states if frame <= 1), states[0][1])
    return any(frame > 1 and h != initial for frame, h in states)


def psel_static(rows: list[tuple[int, dict[str, str]]]) -> bool:
    """True when the last frames look like the static SELECTED screen.

    The SELECTED wait loop alternates at most two master checkpoints per frame
    while its VRAM hash stays constant; moving menus/dialogue change VRAM.
    """
    if len(rows) < 5:
        return False
    tail = rows[-30:]
    return len({h.get("vram") for _, h in tail}) == 1 and len({h.get("master") for _, h in tail}) <= 2


def reached_battle(rows: list[tuple[int, dict[str, str]]]) -> bool:
    """True when the trace left the initial VRAM image and the map animates.

    Master hashes alone change even on the static SELECTED screen (its wait
    loop alternates two checkpoints), so the battle check requires VRAM to
    differ from the loaded selection image and to keep changing through the
    final frames as the tactical map runs.
    """
    if len(rows) < 5:
        return False
    initial_vram = rows[0][1].get("vram")
    vram_changed = any(h.get("vram") != initial_vram for _, h in rows)
    tail = rows[-30:]
    distinct_tail = len({h.get("vram") for _, h in tail})
    return vram_changed and distinct_tail > 1 and tail[-1][1].get("vram") != initial_vram


def stale_save_message(stderr: str) -> str | None:
    """Return a diagnostic hint when the runtime rejected the loaded slot."""
    if "slot missing, damaged or incompatible" in stderr:
        return f"FAIL: {STALE_SAVE_HINT}"
    return None


def make_psel_events(frames: int = PSEL_REPLAY_FRAMES) -> list[tuple[int, int, int]]:
    """Pad route from boot to the SELECTED screen (title/prologue cadence)."""
    import m3_replay

    return m3_replay.replay_events(frames)


def _copy_root_defaults(root: Path, source_root: Path) -> None:
    for name in ("config.toml", "game.cfg"):
        shutil.copy(source_root / name, root / name)
    shutil.copytree(source_root / "strings", root / "strings")


def make_psel_save(args: argparse.Namespace, exe: Path, disc: Path) -> int:
    """Replay from boot to SELECTED and save a fresh slot 2 with --save-slot."""
    frames = args.frames if args.frames is not None else PSEL_REPLAY_FRAMES
    if frames < PSEL_REPLAY_FRAMES:
        print(f"FAIL: --make-psel-save needs at least {PSEL_REPLAY_FRAMES} frames", file=sys.stderr)
        return 1
    target = args.make_psel_save.resolve()
    if target.exists() and any(target.iterdir()):
        print(f"FAIL: destination is not empty: {target}", file=sys.stderr)
        return 1
    events = encode_events(make_psel_events(frames))
    with tempfile.TemporaryDirectory(dir=target.parent if target.parent.exists() else None) as tmp:
        root = Path(tmp)
        _copy_root_defaults(root, args.root)
        trace = root / "trace.jsonl"
        shot = root / "psel.ppm"
        env = dict(os.environ, WACH_PAD_SCRIPT=events)
        result = subprocess.run(
            [str(exe), "--headless", "--config", str(root / "config.toml"),
             "--disc", str(disc), "--frames", str(frames), "--save-slot", "2",
             "--screenshot", str(shot), "--trace-out", str(trace)],
            cwd=root, env=env, capture_output=True, text=True)
        if result.returncode != 0:
            sys.stderr.write(result.stderr)
            print(f"FAIL: runtime exited {result.returncode}", file=sys.stderr)
            return 1
        rows = trace_hashes(trace)
        if not psel_static(rows):
            print("FAIL: replay did not end on the static SELECTED screen; "
                  "adjust --frames or save manually on that screen", file=sys.stderr)
            return 1
        saves = root / "saves"
        if not (saves / "2" / "current.lstr").is_file():
            print("FAIL: runtime did not write saves/2/current.lstr", file=sys.stderr)
            return 1
        target.parent.mkdir(parents=True, exist_ok=True)
        if target.exists():
            shutil.rmtree(target)
        shutil.copytree(saves, target)
        print(f"PASS: wrote fresh character-select slot 2 ({len(rows)} frames, static VRAM at end)")
        print(f"saves: {target}")
        print(f"next: python3 tools/m3_battle.py --disc {disc} --saves {target} --screenshot cache/audit/battle.ppm")
        return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", type=Path, default=Path("build/linux-release/wach"))
    parser.add_argument("--disc", type=Path, required=True, help="your cooked Track 1 ISO or CUE/BIN")
    parser.add_argument("--saves", type=Path,
                        help="directory containing 2/current.lstr at the character-select screen")
    parser.add_argument("--make-psel-save", type=Path, metavar="DIR",
                        help=f"replay from boot to SELECTED (default {PSEL_REPLAY_FRAMES} frames) and write a fresh saves tree to DIR")
    parser.add_argument("--frames", type=int, default=None,
                        help="frames to run after loading slot 2 (default 900; the battle map is visible by then); "
                             "in --make-psel-save mode defaults to 47600")
    parser.add_argument("--screenshot", type=Path, default=Path("cache/audit/battle.ppm"))
    parser.add_argument("--root", type=Path, default=Path("."), help="repository root with config.toml and strings/")
    args = parser.parse_args(argv)

    for name in ("config.toml", "game.cfg"):
        if not (args.root / name).is_file():
            parser.error(f"missing {args.root / name}")
    exe = args.exe.resolve()
    if not exe.is_file():
        parser.error(f"executable not found: {exe}")
    disc = args.disc.resolve()
    if not disc.is_file():
        parser.error(f"disc not found: {disc}")
    if args.make_psel_save:
        return make_psel_save(args, exe, disc)
    if not args.saves:
        parser.error("--saves is required unless --make-psel-save is used")
    frames = args.frames if args.frames is not None else 900
    if frames < 1:
        parser.error("--frames must be positive")
    slot = args.saves / "2" / "current.lstr"
    if not slot.is_file():
        parser.error(f"missing character-select slot: {slot}")

    events = battle_events(frames)
    with tempfile.TemporaryDirectory(dir=args.screenshot.parent if args.screenshot.parent.exists() else None) as tmp:
        root = Path(tmp)
        _copy_root_defaults(root, args.root)
        shutil.copytree(args.saves, root / "saves")
        trace = root / "trace.jsonl"
        shot = root / "battle.ppm"
        env = dict(os.environ, WACH_PAD_SCRIPT=encode_events(events))
        result = subprocess.run([str(exe), "--headless", "--config", str(root / "config.toml"),
                                 "--disc", str(disc), "--frames", str(frames),
                                 "--load-slot", "2", "--screenshot", str(shot), "--trace-out", str(trace)],
                                cwd=root, env=env, capture_output=True, text=True)
        if result.returncode != 0:
            sys.stderr.write(result.stderr)
            hint = stale_save_message(result.stderr)
            if hint:
                print(hint, file=sys.stderr)
            print(f"FAIL: runtime exited {result.returncode}", file=sys.stderr)
            return 1
        rows = trace_hashes(trace)
        if not reached_battle(rows):
            print("FAIL: the character-select screen did not reach the animated battle map", file=sys.stderr)
            return 1
        args.screenshot.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(shot, args.screenshot)
        initial_vram = rows[0][1].get("vram", "")
        final_vram = rows[-1][1].get("vram", "")
        tail_distinct = len({h.get("vram") for _, h in rows[-30:]})
        print(f"PASS: reached the Battle 1 map ({len(rows)} frames; VRAM {initial_vram[:12]} -> "
              f"{final_vram[:12]}, {tail_distinct} distinct tail VRAM hashes)")
        print(f"screenshot: {args.screenshot}")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
