#!/usr/bin/env python3
"""Compare two Saturn disc images (e.g. original JP CHD vs. English fan-translated CUE/BIN)
at ISO9660 file granularity. Read-only on both inputs.

Reports identical / relocated-identical / modified-in-place / relocated-with-changes /
resized-and-relocated / added / removed files, plus extension summaries. Optionally writes
JSON and Markdown reports (write those outside the repo unless you have checked that they do
not embed game text; this tool only records names, LBAs, sizes and hashes).

Usage:
    python tools/disc/compare_discs.py --original orig.chd --translated "Wachenroder - t148.cue" \
        --json reference/disc-diff.json --markdown reference/disc-diff.md
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from wachlib.disc import DiscError, open_disc  # noqa: E402
from wachlib.discdiff import diff_discs  # noqa: E402
from wachlib.util import dump_json, human_size, setup_stdout  # noqa: E402


def _progress(step: int, total: int, label: str) -> None:
    if step == 1 or step == total or step % 50 == 0:
        sys.stderr.write(f"\r  [{step:>4d}/{total}] {label:<40s}")
        sys.stderr.flush()
        if step == total:
            sys.stderr.write("\n")


def render_markdown(report: dict) -> str:
    s = report["summary"]
    lines: list[str] = []
    lines.append("# Disc comparison report")
    lines.append("")
    lines.append(f"- Original: `{report['original']['path']}` ({report['original']['kind']})")
    lines.append(f"- Translated: `{report['translated']['path']}` ({report['translated']['kind']})")
    lines.append("")
    lines.append("## Summary")
    lines.append("")
    lines.append("| Metric | Value |")
    lines.append("|---|---|")
    lines.append(f"| Files considered | {s['files_considered']} |")
    lines.append(f"| Identical content | {s['identical_content']} |")
    lines.append(f"| Changed content | {s['changed_content']} |")
    if s.get("audio_area_references"):
        lines.append(
            f"| Audio-area records (CDDA placeholders, not hashed) | {s['audio_area_references']} |"
        )
    lines.append(f"| Changed original bytes | {s['changed_orig_bytes']} |")
    lines.append(f"| Changed translated bytes | {s['changed_trans_bytes']} |")
    lines.append(f"| Changed bytes delta | {s['changed_bytes_delta']:+d} |")
    lines.append("")
    lines.append("| Classification | Count |")
    lines.append("|---|---|")
    for cls, count in s["counts"].items():
        lines.append(f"| {cls} | {count} |")
    lines.append("")
    if s["changed_by_ext"]:
        lines.append("### Changed files by extension")
        lines.append("")
        lines.append("| Extension | Changed | Identical |")
        lines.append("|---|---|---|")
        exts = sorted(set(s["changed_by_ext"]) | set(s["identical_by_ext"]))
        for ext in exts:
            lines.append(f"| {ext} | {s['changed_by_ext'].get(ext, 0)} | {s['identical_by_ext'].get(ext, 0)} |")
        lines.append("")
    lines.append("## Changed files")
    lines.append("")
    lines.append("| Name | Class | Orig LBA | Orig size | New LBA | New size | Delta |")
    lines.append("|---|---|---:|---:|---:|---:|---:|")
    for f in report["files"]:
        if f["classification"] in ("identical", "relocated_identical", "audio_area_reference"):
            continue
        o = f.get("original") or {}
        t = f.get("translated") or {}
        lines.append(
            f"| `{f['name']}` | {f['classification']} | {o.get('lba', '')} | {o.get('size', '')} | "
            f"{t.get('lba', '')} | {t.get('size', '')} | {f['size_delta']:+d} |"
        )
    lines.append("")
    lines.append("## All files")
    lines.append("")
    lines.append("| Name | Class | Same location | Same content | Size delta |")
    lines.append("|---|---|---|---|---:|")
    for f in report["files"]:
        same_content = f["same_content"]
        content_text = "n/a" if same_content is None else ("yes" if same_content else "no")
        lines.append(
            f"| `{f['name']}` | {f['classification']} | {'yes' if f['same_location'] else 'no'} | "
            f"{content_text} | {f['size_delta']:+d} |"
        )
    lines.append("")
    return "\n".join(lines)


def print_summary(report: dict) -> None:
    s = report["summary"]
    print("Disc comparison")
    print("---------------")
    print(f"  original   : {report['original']['path']} [{report['original']['kind']}]")
    print(f"  translated : {report['translated']['path']} [{report['translated']['kind']}]")
    print()
    print(f"  files considered : {s['files_considered']}")
    print(f"  identical        : {s['identical_content']}")
    print(f"  changed          : {s['changed_content']}")
    if s.get("audio_area_references"):
        print(f"  audio-area refs  : {s['audio_area_references']} (CDDA placeholders, content not hashed)")
    for cls, count in s["counts"].items():
        if cls in ("identical", "relocated_identical", "audio_area_reference"):
            continue
        print(f"      {cls:26s}: {count}")
    print(
        f"  changed sizes    : {s['changed_orig_bytes']} -> {s['changed_trans_bytes']} "
        f"({s['changed_bytes_delta']:+d} B)"
    )
    print("  changed by ext   : " + ", ".join(f"{k}={v}" for k, v in s["changed_by_ext"].items()))
    print()
    changed = [
        f for f in report["files"]
        if f["classification"] not in ("identical", "relocated_identical", "audio_area_reference")
    ]
    if changed:
        print("Changed files")
        print("-------------")
        for f in changed:
            o = f.get("original") or {}
            t = f.get("translated") or {}
            print(
                f"  {f['name']:18s} {f['classification']:26s} lba {o.get('lba', '-'):>7} -> {t.get('lba', '-'):>7}  "
                f"size {o.get('size', '-'):>8} -> {t.get('size', '-'):>8}  ({f['size_delta']:+d})"
            )


def main(argv: list[str] | None = None) -> int:
    setup_stdout()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--original", required=True, help="original disc (.chd, .cue, .iso)")
    parser.add_argument("--translated", required=True, help="other disc (.cue, .chd, .iso)")
    parser.add_argument("--json", metavar="PATH", help="write full JSON report")
    parser.add_argument("--markdown", metavar="PATH", help="write Markdown report")
    parser.add_argument("--no-progress", action="store_true", help="suppress progress output on stderr")
    parser.add_argument("--quiet", action="store_true", help="suppress the human-readable summary")
    args = parser.parse_args(argv)

    try:
        with open_disc(args.original) as original, open_disc(args.translated) as translated:
            report = diff_discs(original, translated, progress=None if args.no_progress else _progress)
    except DiscError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    if not args.quiet:
        print_summary(report)
    if args.json:
        dump_json(report, args.json)
        print(f"JSON report written to {args.json}")
    if args.markdown:
        md = Path(args.markdown)
        md.parent.mkdir(parents=True, exist_ok=True)
        md.write_text(render_markdown(report), encoding="utf-8", newline="\n")
        print(f"Markdown report written to {args.markdown}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
