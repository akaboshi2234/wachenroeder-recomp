#!/usr/bin/env python3
"""Convert the data track of a Saturn disc dump into a cooked 2,048-byte/sector image.

The C++ runtime opens `.cue` CUE/BIN dumps and cooked `.iso` images directly. CHD v5
dumps are converted once, locally, into a cooked track-1 image (only 2,048-byte user
sectors of the data track) so the runtime does not need a CHD decoder or game files
inside this repository. Output stays on the user's machine (BYOA).

Examples:
    python tools/disc/cook_track1.py --disc "path/to/Wachenroeder (Japan).chd" --out cache/track1.iso
    python tools/disc/cook_track1.py --disc "path/to/Wachenroder - t148.cue" --out cache/track1.iso
"""
from __future__ import annotations

import argparse
import hashlib
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from wachlib.disc import DiscError, open_disc  # noqa: E402


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--disc", required=True, help="source dump (.chd, .cue, or .iso)")
    parser.add_argument("--out", required=True, help="output cooked .iso (2,048-byte user sectors of data track 1)")
    parser.add_argument("--force", action="store_true", help="overwrite --out if it already exists")
    parser.add_argument("--quiet", action="store_true", help="suppress progress lines")
    args = parser.parse_args(argv)

    out_path = Path(args.out)
    if out_path.exists() and not args.force:
        print(f"error: output already exists: {out_path} (pass --force to overwrite)", file=sys.stderr)
        return 1

    try:
        disc = open_disc(args.disc)
    except (DiscError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    started = time.time()
    count = disc.data_sector_count()
    digest = hashlib.sha256()
    try:
        out_path.parent.mkdir(parents=True, exist_ok=True)
        tmp_path = out_path.with_name(out_path.name + ".tmp")
        with open(tmp_path, "wb") as out:
            for lba in range(count):
                sector = disc.read_user_sector(lba)
                if len(sector) != 2048:
                    raise DiscError(f"short user sector at LBA {lba}")
                digest.update(sector)
                out.write(sector)
                if not args.quiet and lba % 40000 == 0:
                    print(f"  LBA {lba}/{count} ({time.time() - started:.1f}s)", flush=True)
        tmp_path.replace(out_path)
    except (DiscError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    finally:
        disc.close()

    size = out_path.stat().st_size
    print(f"wrote {out_path} ({size} bytes, {count} sectors, sha256 {digest.hexdigest()})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
