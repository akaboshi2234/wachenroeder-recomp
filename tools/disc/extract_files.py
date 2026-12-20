#!/usr/bin/env python3
"""Extract selected ISO9660 files from a user-supplied Saturn disc image.

BYOA: extracted files are game assets. Write them outside the repository (or into a
gitignored directory) and never commit or redistribute them.

Examples:
    python tools/disc/extract_files.py --disc "Track.cue" --out ./extracted --name "0;1"
    python tools/disc/extract_files.py --disc "disc.chd" --out ./extracted --name "EVTTK01.PAC"
"""
from __future__ import annotations

import argparse
import hashlib
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from wachlib.disc import DiscError, DiscSource, open_disc  # noqa: E402
from wachlib.iso9660 import IsoError, IsoRecord  # noqa: E402
from wachlib.util import setup_stdout  # noqa: E402


def _safe_local_name(display_name: str) -> str:
    """Turn an ISO identifier into a safe flat file name (no path separators)."""
    name = display_name.replace("\\", "_").replace("/", "_").replace(":", "_")
    name = name.strip(". ")
    if not name:
        name = "unnamed"
    return name


def extract_records(
    disc: DiscSource,
    records: list[IsoRecord],
    out_dir: Path,
    *,
    flat: bool = True,
) -> list[dict]:
    out_dir.mkdir(parents=True, exist_ok=True)
    results: list[dict] = []
    for rec in records:
        if disc.is_audio_area_record(rec):
            raise DiscError(
                f"{rec.name} is an audio-area record (LBA {rec.lba} lies in the CD-DA tracks); it holds no ISO data"
            )
        dest = out_dir / _safe_local_name(rec.display_name)
        digest = hashlib.sha256()
        written = 0
        with open(dest, "wb") as fh:
            for chunk in disc.iter_file_chunks(rec.lba, rec.size):
                fh.write(chunk)
                digest.update(chunk)
                written += len(chunk)
        results.append(
            {
                "name": rec.name,
                "display_name": rec.display_name,
                "lba": rec.lba,
                "size": rec.size,
                "written": written,
                "sha256": digest.hexdigest(),
                "output": str(dest),
            }
        )
    return results


def main(argv: list[str] | None = None) -> int:
    setup_stdout()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--disc", required=True, help="path to .cue, .chd or .iso")
    parser.add_argument("--out", required=True, help="output directory (use a path outside the repo or gitignored)")
    parser.add_argument("--name", action="append", default=[], help="file to extract (repeatable, e.g. '0;1', 'EVTTK01.PAC')")
    parser.add_argument("--all", action="store_true", help="extract every file in the root directory")
    parser.add_argument("--manifest", metavar="PATH", help="write extraction manifest JSON listing hashes")
    args = parser.parse_args(argv)

    if not args.name and not args.all:
        parser.error("pass at least one --name or --all")

    out_dir = Path(args.out).resolve()
    repo = Path(__file__).resolve().parents[2]
    try:
        out_dir.relative_to(repo)
        inside_repo = True
    except ValueError:
        inside_repo = False

    try:
        with open_disc(args.disc) as disc:
            records: list[IsoRecord] = []
            if args.all:
                all_records = sorted(disc.list_files(), key=lambda r: (r.lba, r.name))
                audio = [r for r in all_records if disc.is_audio_area_record(r)]
                records = [r for r in all_records if not disc.is_audio_area_record(r)]
                if audio:
                    print(
                        f"Skipping {len(audio)} audio-area record(s) (CD-DA placeholders, not ISO data): "
                        + ", ".join(r.name for r in audio)
                    )
            else:
                seen: set[str] = set()
                for name in args.name:
                    try:
                        rec = disc.find(name)
                    except IsoError as exc:
                        print(f"error: {exc}", file=sys.stderr)
                        return 2
                    if rec.name in seen:
                        continue
                    seen.add(rec.name)
                    records.append(rec)
            results = extract_records(disc, records, out_dir)
    except DiscError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    if inside_repo:
        print(f"WARNING: output directory {out_dir} is inside the repository. Do not commit extracted game assets.")
    print(f"Extracted {len(results)} file(s) to {out_dir}")
    for r in results:
        print(f"  {r['display_name']:16s} lba={r['lba']:<7d} size={r['size']:<9d} sha256={r['sha256'][:16]}…")
    if args.manifest:
        from wachlib.util import dump_json

        dump_json(
            {
                "schema": "wach.extractmanifest/1",
                "disc": str(args.disc),
                "files": results,
            },
            args.manifest,
        )
        print(f"manifest written to {args.manifest}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
