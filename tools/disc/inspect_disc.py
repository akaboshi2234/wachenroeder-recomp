#!/usr/bin/env python3
"""Inspect a Sega Saturn disc image (CUE/BIN, CHD v5 or raw ISO) and report IP.BIN,
track layout and ISO9660 contents. Read-only: never modifies the input.

Usage:
    python tools/disc/inspect_disc.py --disc "path/to/game.cue"
    python tools/disc/inspect_disc.py --disc "path/to/game.chd" --list
    python tools/disc/inspect_disc.py --disc "path/to/game.chd" --json manifest.json
"""
from __future__ import annotations

import argparse
import sys
from collections import Counter
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from wachlib.disc import DiscError, DiscSource, open_disc  # noqa: E402
from wachlib.util import dump_json, human_size, setup_stdout  # noqa: E402


def _ext(name: str) -> str:
    if "." in name:
        return "." + name.rsplit(".", 1)[1].upper()
    return "(none)"


def build_manifest(disc: DiscSource, *, include_files: bool = True) -> dict:
    files = disc.list_files()
    audio_refs = [r for r in files if disc.is_audio_area_record(r)]
    data_files = [r for r in files if not disc.is_audio_area_record(r)]
    by_ext = Counter(_ext(r.display_name) for r in data_files)
    manifest: dict = {
        "schema": "wach.discmanifest/1",
        "source": disc.describe(),
        "ip_bin": {},
        "volume": {},
        "file_count": len(files),
        "data_file_count": len(data_files),
        "audio_area_reference_count": len(audio_refs),
        "audio_area_references": [r.name for r in audio_refs],
        "total_file_bytes": sum(r.size for r in data_files),
        "total_audio_area_bytes": sum(r.size for r in audio_refs),
        "files_by_extension": dict(sorted(by_ext.items())),
    }
    try:
        manifest["ip_bin"] = disc.ip_bin.to_dict()
    except DiscError as exc:
        manifest["ip_bin_error"] = str(exc)
    try:
        manifest["volume"] = disc.iso.volume.to_dict()
    except DiscError as exc:
        manifest["volume_error"] = str(exc)
    if include_files:
        manifest["files"] = [r.to_dict() for r in sorted(files, key=lambda r: (r.lba, r.name))]
    return manifest


def print_report(manifest: dict, *, list_files: bool = False) -> None:
    src = manifest["source"]
    print(f"Disc image : {src['path']}")
    print(f"Format     : {src['kind']}")
    print()
    print("Tracks")
    print("------")
    print(f"{'#':>2}  {'kind':5s} {'mode':10s} {'frames':>9s} {'pregap':>7s}  file")
    for t in src["tracks"]:
        print(
            f"{t['number']:>2}  {t['kind']:5s} {t['mode']:10s} {t['frames']:>9d} {t.get('pregap', 0):>7d}  {t.get('file', '')}"
        )
    total_frames = sum(t["frames"] for t in src["tracks"])
    print(f"Total frames: {total_frames} ({total_frames // 75 // 60}:{(total_frames // 75) % 60:02d} mm:ss)")
    print()

    ip = manifest.get("ip_bin") or {}
    print("IP.BIN")
    print("------")
    if ip:
        for key in (
            "hardware_id",
            "maker_id",
            "product_number",
            "version",
            "release_date",
            "device_info",
            "area_symbols",
            "peripherals",
            "title",
        ):
            print(f"  {key:16s}: {ip.get(key, '')!r}")
        print(
            f"  {'ip_size':16s}: 0x{ip['ip_size']:X}   first_read_address: 0x{ip['first_read_address']:08X}"
            f"   first_read_size: {ip['first_read_size']}"
        )
        print(f"  {'sha256':16s}: {ip['sha256']}")
        if not str(ip.get("hardware_id", "")).startswith("SEGA SEGASATURN"):
            print("  WARNING: hardware_id does not start with 'SEGA SEGASATURN'")
    else:
        print(f"  ERROR: {manifest.get('ip_bin_error', 'unavailable')}")
    print()

    vol = manifest.get("volume") or {}
    print("ISO9660")
    print("-------")
    if vol:
        print(f"  volume_id        : {vol['volume_id']!r}")
        print(f"  system_id        : {vol['system_id']!r}")
        print(f"  volume_space_size: {vol['volume_space_size']} sectors")
        print(f"  root record      : LBA {vol['root_record']['lba']} size {vol['root_record']['size']}")
        print(f"  creation_date    : {vol['creation_date']}")
        n_audio = manifest.get("audio_area_reference_count", 0)
        if n_audio:
            print(
                f"  root entries     : {manifest['file_count']} ({manifest['data_file_count']} data files, "
                f"{human_size(manifest['total_file_bytes'])}; {n_audio} audio-area refs: "
                + ", ".join(manifest.get("audio_area_references", []))
                + ")"
            )
            print("  WARNING          : audio-area refs point into CD-DA tracks, not ISO data; they are not extracted.")
        else:
            print(f"  files            : {manifest['file_count']} ({human_size(manifest['total_file_bytes'])})")
        print("  by extension     : " + ", ".join(f"{k}={v}" for k, v in manifest["files_by_extension"].items()))
    else:
        print(f"  ERROR: {manifest.get('volume_error', 'unavailable')}")
    print()
    if src["kind"] == "chd":
        chd = src.get("chd", {})
        print("CHD")
        print("---")
        print(f"  logical bytes : {chd.get('logical_bytes')}")
        print(f"  hunk / unit   : {chd.get('hunk_bytes')} / {chd.get('unit_bytes')}  ({chd.get('hunk_count')} hunks)")
        print(f"  compression   : {', '.join(c for c in chd.get('compression', []) if c)}")
        print(f"  raw sha1      : {chd.get('raw_sha1')}")
        print(f"  sha1          : {chd.get('sha1')}")
        print()

    if list_files and "files" in manifest:
        print("Files")
        print("-----")
        print(f"{'LBA':>8s} {'size':>10s}  name")
        for f in manifest["files"]:
            print(f"{f['lba']:>8d} {f['size']:>10d}  {f['name']}")


def main(argv: list[str] | None = None) -> int:
    setup_stdout()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--disc", required=True, help="path to .cue, .chd or .iso (or a directory with one .cue)")
    parser.add_argument("--list", action="store_true", help="list every ISO9660 root file with LBA and size")
    parser.add_argument("--json", metavar="PATH", help="write the full manifest as JSON")
    parser.add_argument("--no-files", action="store_true", help="omit the per-file array from the JSON manifest")
    parser.add_argument("--quiet", action="store_true", help="do not print the human-readable report")
    args = parser.parse_args(argv)

    try:
        with open_disc(args.disc) as disc:
            manifest = build_manifest(disc, include_files=not args.no_files)
    except DiscError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    if not args.quiet:
        print_report(manifest, list_files=args.list)
    if args.json:
        dump_json(manifest, args.json)
        print(f"manifest written to {args.json}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
