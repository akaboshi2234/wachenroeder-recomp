#!/usr/bin/env python3
"""Compare deterministic state-checkpoint traces between the recompiled runtime and an
external oracle emulator (Ymir / Mednafen harness, M2 — harness itself is TODO(M2)).

Checkpoint format (JSONL, one JSON object per line; mirrors src/runtime/verify.hpp):
    {"frame": 120, "hashes": {"master": "…64-bit FNV-1a hex…", "slave": "…",
                              "wram_h": "…", "vram": "…", "cram": "…", "sound_ram": "…"}}

Fields are compared by name for every frame present in both files. Values are compared as
lower-case hex strings (or numbers). Missing frames or fields are reported; by default they
are errors, pass --allow-missing to downgrade them to warnings.

Exit codes: 0 = identical on all compared checkpoints, 1 = mismatches, 2 = usage/IO error.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from wachlib.util import dump_json, setup_stdout  # noqa: E402


class TraceError(ValueError):
    pass


def _norm_value(value) -> str:
    if isinstance(value, bool):
        return "1" if value else "0"
    if isinstance(value, int):
        return f"{value:x}" if value >= 0 else str(value)
    if isinstance(value, str):
        return value.strip().lower().removeprefix("0x")
    return str(value)


def load_checkpoints(path: str | Path) -> dict[int, dict[str, str]]:
    """Load a checkpoint JSONL file into {frame: {field: normalized value}}."""
    frames: dict[int, dict[str, str]] = {}
    p = Path(path)
    with open(p, "r", encoding="utf-8-sig") as fh:
        for line_no, raw in enumerate(fh, start=1):
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            try:
                obj = json.loads(line)
            except json.JSONDecodeError as exc:
                raise TraceError(f"{p.name}:{line_no}: invalid JSON: {exc}") from exc
            if not isinstance(obj, dict):
                raise TraceError(f"{p.name}:{line_no}: checkpoint must be a JSON object")
            frame = obj.get("frame")
            hashes = obj.get("hashes")
            if isinstance(frame, bool) or not isinstance(frame, int) or frame < 0:
                raise TraceError(f"{p.name}:{line_no}: 'frame' must be a non-negative integer")
            if not isinstance(hashes, dict) or not hashes:
                raise TraceError(f"{p.name}:{line_no}: 'hashes' must be a non-empty object")
            if frame in frames:
                raise TraceError(f"{p.name}:{line_no}: duplicate checkpoint for frame {frame}")
            frames[frame] = {str(k): _norm_value(v) for k, v in hashes.items()}
    if not frames:
        raise TraceError(f"{p}: no checkpoints found")
    return frames


def compare_checkpoints(runtime: dict[int, dict[str, str]], oracle: dict[int, dict[str, str]], *, fields: list[str] | None = None) -> dict:
    """Compare two checkpoint maps. Returns a JSON-serialisable report."""
    all_frames = sorted(set(runtime) | set(oracle))
    mismatches: list[dict] = []
    missing_in_runtime: list[int] = []
    missing_in_oracle: list[int] = []
    compared_fields = 0
    compared_frames = 0
    for frame in all_frames:
        r = runtime.get(frame)
        o = oracle.get(frame)
        if r is None:
            missing_in_runtime.append(frame)
            continue
        if o is None:
            missing_in_oracle.append(frame)
            continue
        names = fields or sorted(set(r) & set(o))
        if fields:
            absent = [f for f in fields if f not in r or f not in o]
            if absent:
                mismatches.append({"frame": frame, "field": "*", "kind": "missing_field", "runtime": None, "oracle": None, "detail": absent})
                continue
        compared_frames += 1
        for name in names:
            compared_fields += 1
            if r[name] != o[name]:
                mismatches.append(
                    {"frame": frame, "field": name, "kind": "value_mismatch", "runtime": r[name], "oracle": o[name]}
                )
        # Fields present in only one side are flagged when no explicit field list was given.
        if not fields:
            only_r = sorted(set(r) - set(o))
            only_o = sorted(set(o) - set(r))
            if only_r or only_o:
                mismatches.append({"frame": frame, "field": "*", "kind": "field_set_mismatch", "runtime_only": only_r, "oracle_only": only_o})
    return {
        "schema": "wach.tracecompare/1",
        "frames_runtime": len(runtime),
        "frames_oracle": len(oracle),
        "frames_compared": compared_frames,
        "fields_compared": compared_fields,
        "first_mismatch_frame": mismatches[0]["frame"] if mismatches else None,
        "missing_in_runtime": missing_in_runtime,
        "missing_in_oracle": missing_in_oracle,
        "mismatches": mismatches,
        "ok": not mismatches and not missing_in_runtime and not missing_in_oracle,
    }


def main(argv: list[str] | None = None) -> int:
    setup_stdout()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--runtime", required=True, help="runtime checkpoint JSONL (from the recompiled build)")
    parser.add_argument("--oracle", required=True, help="oracle checkpoint JSONL (Ymir/Mednafen harness)")
    parser.add_argument("--field", action="append", default=[], help="only compare this hash field (repeatable; default: intersection of all)")
    parser.add_argument("--allow-missing", action="store_true", help="treat frames present in only one trace as warnings, not failures")
    parser.add_argument("--max-report", type=int, default=25, help="maximum mismatches to print (default 25)")
    parser.add_argument("--json", metavar="PATH", help="write the comparison report JSON")
    args = parser.parse_args(argv)

    try:
        runtime = load_checkpoints(args.runtime)
        oracle = load_checkpoints(args.oracle)
    except (OSError, TraceError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    report = compare_checkpoints(runtime, oracle, fields=args.field or None)

    print(
        f"Frames: runtime={report['frames_runtime']} oracle={report['frames_oracle']} "
        f"compared={report['frames_compared']}  fields compared={report['fields_compared']}"
    )
    if report["missing_in_runtime"]:
        print(f"  frames missing in runtime ({len(report['missing_in_runtime'])}): {report['missing_in_runtime'][:10]}")
    if report["missing_in_oracle"]:
        print(f"  frames missing in oracle ({len(report['missing_in_oracle'])}): {report['missing_in_oracle'][:10]}")
    for m in report["mismatches"][: args.max_report]:
        if m["kind"] == "value_mismatch":
            print(f"  frame {m['frame']} {m['field']}: runtime={m['runtime']} oracle={m['oracle']}")
        elif m["kind"] == "missing_field":
            print(f"  frame {m['frame']}: field(s) missing from one side: {m['detail']}")
        else:
            print(f"  frame {m['frame']}: field sets differ (runtime-only={m.get('runtime_only')}, oracle-only={m.get('oracle_only')})")
    if len(report["mismatches"]) > args.max_report:
        print(f"  … and {len(report['mismatches']) - args.max_report} more mismatch(es)")
    if args.json:
        dump_json(report, args.json)
    ok = report["ok"] or (
        args.allow_missing
        and not report["mismatches"]
        and report["frames_compared"] > 0
    )
    if ok:
        print("OK: traces match" + (" (missing frames ignored)" if not report["ok"] else ""))
        return 0
    print("FAILED: traces differ")
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
