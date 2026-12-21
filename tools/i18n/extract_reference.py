#!/usr/bin/env python3
"""Extract plain-text reference candidates from a user-supplied disc into a JSONL corpus.

M0 status: this tool only finds *uncompressed* text runs (Shift-JIS / ASCII / UTF-8) inside
the selected ISO9660 files. On Wachenroder the scripts live inside compressed PAC/PS archives
(docs/translation-format.md), so on the real discs only the three Shift-JIS .TXT files and a
few incidental strings are found. Use extract_pac.py for compressed script tables.

Output JSONL records: {"file", "lba", "offset", "encoding", "text"}.
Keep the output outside the repository or in a gitignored directory: it contains game text
(or text from a fan translation) and must never be committed.

Usage:
    python tools/i18n/extract_reference.py --disc "Track.cue" --out reference/corpus.jsonl
    python tools/i18n/extract_reference.py --disc "disc.chd" --pattern "*.TXT" --out corpus.jsonl
"""
from __future__ import annotations

import argparse
import fnmatch
import json
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from wachlib.disc import DiscError, open_disc  # noqa: E402
from wachlib.util import setup_stdout  # noqa: E402

DEFAULT_PATTERNS = ("*.TXT", "*.TXT;1")


def is_shift_jis_text(data: bytes) -> bool:
    try:
        data.decode("shift_jis")
        return True
    except UnicodeDecodeError:
        return False


def find_text_runs(data: bytes, *, min_len: int = 8, max_records: int = 5000) -> list[dict]:
    """Locate runs of printable ASCII / Shift-JIS double-byte text.

    A run ends at NUL or control bytes. Offsets are relative to the start of *data*.
    """
    records: list[dict] = []
    n = len(data)
    i = 0
    while i < n and len(records) < max_records:
        b = data[i]
        # Start of a candidate run: printable ASCII or Shift-JIS lead byte (0x81-0x9F, 0xE0-0xEF)
        if not (0x20 <= b <= 0x7E or 0x81 <= b <= 0x9F or 0xE0 <= b <= 0xEF):
            i += 1
            continue
        start = i
        while i < n and len(records) < max_records:
            b = data[i]
            if 0x20 <= b <= 0x7E:
                i += 1
            elif 0x81 <= b <= 0x9F or 0xE0 <= b <= 0xEF:
                if i + 1 < n and (0x40 <= data[i + 1] <= 0x7E or 0x80 <= data[i + 1] <= 0xFC):
                    i += 2
                else:
                    break
            else:
                break
        raw = data[start:i]
        if len(raw) >= min_len:
            # Prefer Shift-JIS when it decodes and contains double-byte chars, else ASCII.
            try:
                text = raw.decode("shift_jis")
                encoding = "shift_jis" if any(ord(c) > 0x7F for c in text) else "ascii"
            except UnicodeDecodeError:
                text = raw.decode("ascii", errors="ignore")
                encoding = "ascii"
            text = text.strip()
            if len(text) >= min_len and any(c.isalpha() for c in text):
                records.append({"offset": start, "length": i - start, "encoding": encoding, "text": text})
        if i == start:
            i += 1
    return records


def main(argv: list[str] | None = None) -> int:
    setup_stdout()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--disc", required=True, help="path to .cue, .chd or .iso")
    parser.add_argument("--out", required=True, help="output JSONL path (keep outside the repo)")
    parser.add_argument("--pattern", action="append", default=[], help="glob to select files (repeatable; default *.TXT)")
    parser.add_argument("--name", action="append", default=[], help="explicit ISO file name to scan (repeatable)")
    parser.add_argument("--min-len", type=int, default=8, help="minimum text run length (default 8)")
    parser.add_argument("--min-alpha", type=int, default=2, help="minimum alphabetic characters (default 2)")
    parser.add_argument("--max-records-per-file", type=int, default=2000)
    args = parser.parse_args(argv)

    patterns = args.pattern or ([] if args.name else list(DEFAULT_PATTERNS))
    out_path = Path(args.out)
    repo = Path(__file__).resolve().parents[2]
    try:
        out_path.resolve().relative_to(repo)
        print("WARNING: output is inside the repository; extracted game text must not be committed.", file=sys.stderr)
    except ValueError:
        pass

    total = 0
    files_scanned = 0
    try:
        with open_disc(args.disc) as disc:
            records = []
            for rec in sorted(disc.list_files(), key=lambda r: (r.lba, r.name)):
                selected = rec.name in args.name or rec.display_name in args.name
                if not selected and patterns:
                    selected = any(fnmatch.fnmatch(rec.name.upper(), p.upper()) or fnmatch.fnmatch(rec.display_name.upper(), p.upper()) for p in patterns)
                if not selected:
                    continue
                if disc.is_audio_area_record(rec):
                    print(f"Skipping audio-area record {rec.name} (LBA {rec.lba} lies in the CD-DA tracks)", file=sys.stderr)
                    continue
                data = disc.read_file(rec)
                files_scanned += 1
                for run in find_text_runs(data, min_len=args.min_len, max_records=args.max_records_per_file):
                    if sum(1 for c in run["text"] if c.isalpha()) < args.min_alpha:
                        continue
                    records.append(
                        {
                            "file": rec.name,
                            "lba": rec.lba,
                            "offset": run["offset"],
                            "length": run["length"],
                            "encoding": run["encoding"],
                            "text": run["text"],
                        }
                    )
    except DiscError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with open(out_path, "w", encoding="utf-8", newline="\n") as fh:
        for rec in records:
            fh.write(json.dumps(rec, ensure_ascii=False) + "\n")
    total = len(records)
    print(f"Scanned {files_scanned} file(s); wrote {total} text run(s) to {out_path}")
    if total:
        print("NOTE: PAC/PS archives are compressed; run tools/recomp or the M4 decoder to extract their text.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
