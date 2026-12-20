#!/usr/bin/env python3
"""Cross-reference string-table entries with a locally extracted reference corpus.

The corpus is JSONL (one JSON object per line), as produced by extract_reference.py or a
future PAC/PS-aware extractor. Recognised record shapes:

    {"id": "evttk01.0001", "text": "..."}             exact id match
    {"context": "evttk/EVTTK01", "index": 3, "text": "..."}
    {"file": "EVTTK01.PAC;1", "lba": 1234, "offset": 96, "text": "..."}

Matching strategy:
    1. exact entry id == corpus id
    2. entry source_ref {file, offset} == corpus {file, offset}
    3. context + zero-based line index within that context: id suffix ".NNNN" or explicit index

The fan-translation corpus is a read-only local reference. --apply writes ref_en into a COPY
of the table (requires --out and refuses to overwrite the input in place).
"""
from __future__ import annotations

import argparse
import json
import sys
from collections import defaultdict
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from wachlib.util import dump_json, load_json, setup_stdout  # noqa: E402


def load_corpus(path: str) -> list[dict]:
    records: list[dict] = []
    with open(path, "r", encoding="utf-8-sig") as fh:
        for line_no, line in enumerate(fh, start=1):
            line = line.strip()
            if not line:
                continue
            try:
                obj = json.loads(line)
            except json.JSONDecodeError as exc:
                raise ValueError(f"{path}:{line_no}: invalid JSON: {exc}") from exc
            if isinstance(obj, dict) and isinstance(obj.get("text"), str):
                records.append(obj)
    return records


def _numeric_suffix(entry_id: str) -> int | None:
    tail = entry_id.rsplit(".", 1)[-1]
    return int(tail) if tail.isdigit() else None


def match_corpus(entries: list[dict], corpus: list[dict]) -> dict:
    by_id: dict[str, str] = {}
    by_ref: dict[tuple[str, int], str] = {}
    by_context_index: dict[tuple[str, int], str] = {}
    by_context_order: dict[str, list[str]] = defaultdict(list)
    for rec in corpus:
        text = rec["text"]
        if isinstance(rec.get("id"), str):
            by_id.setdefault(rec["id"], text)
        ref = rec.get("source_ref") if isinstance(rec.get("source_ref"), dict) else None
        file_name = rec.get("file") or (ref or {}).get("file")
        offset = rec.get("offset") if rec.get("offset") is not None else (ref or {}).get("offset")
        if isinstance(file_name, str) and isinstance(offset, int):
            by_ref.setdefault((file_name, offset), text)
        ctx = rec.get("context")
        if isinstance(ctx, str):
            by_context_order[ctx].append(text)
            if isinstance(rec.get("index"), int):
                by_context_index.setdefault((ctx, rec["index"]), text)

    matches: list[dict] = []
    matched_ids: set[str] = set()
    for entry in entries:
        eid = entry.get("id")
        if not isinstance(eid, str):
            continue
        text: str | None = None
        how = ""
        if eid in by_id:
            text, how = by_id[eid], "id"
        elif isinstance(entry.get("source_ref"), dict):
            ref = entry["source_ref"]
            key = (ref.get("file"), ref.get("offset"))
            if isinstance(key[0], str) and isinstance(key[1], int) and key in by_ref:
                text, how = by_ref[key], "source_ref"
        if text is None and isinstance(entry.get("context"), str):
            ctx = entry["context"]
            idx = _numeric_suffix(eid)
            if idx is not None and (ctx, idx) in by_context_index:
                text, how = by_context_index[(ctx, idx)], "context+index"
            elif idx is not None and 0 <= idx < len(by_context_order.get(ctx, [])):
                text, how = by_context_order[ctx][idx], "context+order"
        if text is not None:
            matched_ids.add(eid)
            matches.append(
                {
                    "id": eid,
                    "how": how,
                    "text": text,
                    "has_existing_ref_en": isinstance(entry.get("ref_en"), str) and bool(entry["ref_en"].strip()),
                }
            )
    corpus_ids = {r.get("id") for r in corpus if isinstance(r.get("id"), str)}
    return {
        "entries": len(entries),
        "corpus_records": len(corpus),
        "matched": len(matches),
        "unmatched_entries": len(entries) - len(matches),
        "unmatched_corpus_ids": sorted(corpus_ids - matched_ids),
        "matches": matches,
    }


def main(argv: list[str] | None = None) -> int:
    setup_stdout()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--table", required=True, help="string table JSON to cross-reference")
    parser.add_argument("--fan-corpus", required=True, help="JSONL corpus extracted from a local reference disc")
    parser.add_argument("--out", help="write report JSON here")
    parser.add_argument("--apply", action="store_true", help="copy table with matched ref_en filled (requires --out)")
    parser.add_argument("--apply-out", help="output path for the ref_en-filled COPY (never the input file)")
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args(argv)

    if args.apply and not args.apply_out:
        parser.error("--apply requires --apply-out")

    try:
        table = load_json(args.table)
        corpus = load_corpus(args.fan_corpus)
    except (OSError, json.JSONDecodeError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    if not isinstance(table, dict) or not isinstance(table.get("entries"), list):
        print("error: table must be a wach.stringtable/1 object with an 'entries' array", file=sys.stderr)
        return 2

    result = match_corpus(table["entries"], corpus)

    if args.apply:
        out_path = Path(args.apply_out).resolve()
        if out_path == Path(args.table).resolve():
            print("error: --apply-out must differ from --table (ref_en is a local reference; keep the source table clean)", file=sys.stderr)
            return 2
        matched = {m["id"]: m["text"] for m in result["matches"]}
        import copy

        clone = copy.deepcopy(table)
        applied = 0
        for entry in clone["entries"]:
            if isinstance(entry, dict) and entry.get("id") in matched and not entry.get("ref_en"):
                entry["ref_en"] = matched[entry["id"]]
                applied += 1
        dump_json(clone, out_path)
        result["applied"] = applied
        result["applied_out"] = str(out_path)

    if not args.quiet:
        print(
            f"Cross-reference: {result['matched']}/{result['entries']} entries matched "
            f"({result['corpus_records']} corpus records)"
        )
        for m in result["matches"][:20]:
            preview = m["text"].replace("\n", "\\n")
            if len(preview) > 80:
                preview = preview[:77] + "…"
            print(f"  {m['id']:16s} [{m['how']}] {preview}")
        if len(result["matches"]) > 20:
            print(f"  … and {len(result['matches']) - 20} more")
        if result["unmatched_corpus_ids"]:
            print(f"  corpus ids not referenced by the table: {len(result['unmatched_corpus_ids'])}")
        if "applied" in result:
            print(f"  applied ref_en to {result['applied']} entries -> {result['applied_out']}")
    if args.out:
        dump_json(result, args.out)
        print(f"report written to {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
