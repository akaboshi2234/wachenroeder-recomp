#!/usr/bin/env python3
"""Drive the pre-battle character-select screen into the first battle.

This is a local integration helper for developers. It needs your own disc and
a slot-2 save captured while the character-select screen (``SELECTED`` /
``A: SELECT   START: BATTLE   X: STATUS``) is on screen. The save can come
from a normal run: save once with F5 or ``--save-slot 2`` on that screen.

The helper copies config/game.cfg/strings and the saves tree into a temporary
directory, sets WACH_PAD_SCRIPT to the verified route (Right, A, Start, then
the usual A/Start cadence) and runs the headless runtime for N frames. It
passes when the trace shows the machine left the static character-select
state after the input route. Nothing is downloaded, modified or committed.
Usage:
    python3 tools/m3_battle.py --disc cache/track1.iso --saves saves \
        --screenshot cache/audit/battle.ppm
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


def trace_states(trace_path: Path) -> list[tuple[int, str]]:
    """Read --trace-out JSONL and return (frame, master hash) pairs."""
    rows = []
    with trace_path.open() as handle:
        for line in handle:
            if not line.strip():
                continue
            entry = json.loads(line)
            rows.append((int(entry["frame"]), str(entry["hashes"]["master"])))
    return rows


def left_character_select(states: list[tuple[int, str]]) -> bool:
    """True when the master state changed after the input route started."""
    if len(states) < 2:
        return False
    initial = next((h for frame, h in states if frame <= 1), states[0][1])
    return any(frame > 1 and h != initial for frame, h in states)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", type=Path, default=Path("build/linux-release/wach"))
    parser.add_argument("--disc", type=Path, required=True, help="your cooked Track 1 ISO or CUE/BIN")
    parser.add_argument("--saves", type=Path, required=True,
                        help="directory containing 2/current.lstr at the character-select screen")
    parser.add_argument("--frames", type=int, default=900, help="frames to run after loading slot 2 (default 900; the first battle map is visible by frame 600 in the audited build)")
    parser.add_argument("--screenshot", type=Path, default=Path("cache/audit/battle.ppm"))
    parser.add_argument("--root", type=Path, default=Path("."), help="repository root with config.toml and strings/")
    args = parser.parse_args(argv)

    for name in ("config.toml", "game.cfg"):
        if not (args.root / name).is_file():
            parser.error(f"missing {args.root / name}")
    slot = args.saves / "2" / "current.lstr"
    if not slot.is_file():
        parser.error(f"missing character-select slot: {slot}")
    exe = args.exe.resolve()
    if not exe.is_file():
        parser.error(f"executable not found: {exe}")
    disc = args.disc.resolve()
    if not disc.is_file():
        parser.error(f"disc not found: {disc}")

    events = battle_events(args.frames)
    with tempfile.TemporaryDirectory(dir=args.screenshot.parent if args.screenshot.parent.exists() else None) as tmp:
        root = Path(tmp)
        for name in ("config.toml", "game.cfg"):
            shutil.copy(args.root / name, root / name)
        shutil.copytree(args.root / "strings", root / "strings")
        shutil.copytree(args.saves, root / "saves")
        trace = root / "trace.jsonl"
        shot = root / "battle.ppm"
        env = dict(os.environ, WACH_PAD_SCRIPT=encode_events(events))
        result = subprocess.run([str(exe), "--headless", "--config", str(root / "config.toml"),
                                 "--disc", str(disc), "--frames", str(args.frames),
                                 "--load-slot", "2", "--screenshot", str(shot), "--trace-out", str(trace)],
                                cwd=root, env=env, capture_output=True, text=True)
        if result.returncode != 0:
            sys.stderr.write(result.stderr)
            print(f"FAIL: runtime exited {result.returncode}", file=sys.stderr)
            return 1
        states = trace_states(trace)
        if not left_character_select(states):
            print("FAIL: the character-select screen did not react to the input route", file=sys.stderr)
            return 1
        args.screenshot.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(shot, args.screenshot)
        changed = sum(1 for (_, a), (_, b) in zip(states, states[1:]) if a != b)
        print(f"PASS: left the character-select screen ({len(states)} frames, {changed} master-state changes)")
        print(f"screenshot: {args.screenshot}")
        return 0


if __name__ == "__main__":
    raise SystemExit(main())
