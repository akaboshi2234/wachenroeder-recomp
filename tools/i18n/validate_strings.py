#!/usr/bin/env python3
"""Validate external UTF-8 string tables (schema, placeholders, control codes, wrapping,
overflow, diacritics lint, glossary compliance) and optional pixel glyph metrics.

Exit codes: 0 = no errors (warnings allowed), 1 = validation errors, 2 = usage/IO error.

Examples:
    python tools/i18n/validate_strings.py strings/pt-BR.json --glossary glossary.json
    python tools/i18n/validate_strings.py strings/examples/demo.pt-BR.json --glossary glossary.json
    python tools/i18n/validate_strings.py strings/*.json --glossary glossary.json --metrics metrics.json
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from wachlib.stringtable import (  # noqa: E402
    Issue,
    WidthMetric,
    load_glossary,
    load_table,
    validate_glossary,
    validate_string_table,
)
from wachlib.util import dump_json, setup_stdout  # noqa: E402


def validate_paths(
    tables: list[str],
    glossary_path: str | None,
    *,
    width_mode: str = "columns",
    metrics_path: str | None = None,
    check_diacritics: bool = True,
) -> tuple[list[Issue], list[dict]]:
    """Validate glossary + tables; returns (issues, per-table results)."""
    issues: list[Issue] = []
    terms: list[dict] = []
    if glossary_path:
        try:
            glossary = load_glossary(glossary_path)
        except (OSError, json.JSONDecodeError) as exc:
            raise ValueError(f"cannot read glossary {glossary_path}: {exc}") from exc
        g_issues, terms = validate_glossary(glossary)
        issues.extend(g_issues)

    metric: WidthMetric
    if metrics_path:
        metric = WidthMetric.from_metrics_file(metrics_path)
    else:
        metric = WidthMetric("chars" if width_mode == "chars" else "columns")

    results: list[dict] = []
    for table_path in tables:
        try:
            table = load_table(table_path)
        except (OSError, json.JSONDecodeError) as exc:
            issues.append(Issue("error", "table.read", f"cannot read {table_path}: {exc}", Path(table_path).name))
            results.append({"path": table_path, "issues": [], "stats": {}})
            continue
        t_issues, stats = validate_string_table(
            table, terms, width_metric=metric, check_diacritics=check_diacritics
        )
        for issue in t_issues:
            issue.message = f"{table_path}: {issue.message}"
        issues.extend(t_issues)
        results.append({"path": table_path, "issues": t_issues, "stats": stats})
    return issues, results


def main(argv: list[str] | None = None) -> int:
    setup_stdout()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("tables", nargs="+", help="string table JSON file(s) (schema wach.stringtable/1)")
    parser.add_argument("--glossary", metavar="PATH", help="glossary.json (schema wach.glossary/1)")
    parser.add_argument("--metrics", metavar="PATH", help="glyph-width JSON map {\"a\": 5, ...} in pixels")
    parser.add_argument(
        "--width-mode",
        choices=("columns", "chars"),
        default="columns",
        help="width metric when --metrics is not given (default: columns; CJK/fullwidth = 2)",
    )
    parser.add_argument("--no-diacritics", action="store_true", help="disable the pt-BR diacritics hint linter")
    parser.add_argument("--strict-warnings", action="store_true", help="treat warnings as failures (exit 1)")
    parser.add_argument("--json", metavar="PATH", help="write machine-readable validation result")
    parser.add_argument("--quiet", action="store_true", help="only print errors/warnings, no summary")
    args = parser.parse_args(argv)

    try:
        issues, results = validate_paths(
            args.tables,
            args.glossary,
            width_mode=args.width_mode,
            metrics_path=args.metrics,
            check_diacritics=not args.no_diacritics,
        )
    except ValueError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    errors = [i for i in issues if i.severity == "error"]
    warnings = [i for i in issues if i.severity == "warning"]
    for issue in issues:
        print(str(issue))
    if not args.quiet:
        print()
        for res in results:
            stats = res.get("stats") or {}
            status_counts = stats.get("by_status", {})
            status_text = ", ".join(f"{k}={v}" for k, v in status_counts.items() if v)
            print(
                f"{res['path']}: {stats.get('total_entries', 0)} entries"
                + (f" ({status_text})" if status_text else "")
            )
        print(f"\n{len(errors)} error(s), {len(warnings)} warning(s)")
    if args.json:
        dump_json(
            {
                "schema": "wach.validation/1",
                "ok": not errors and (not args.strict_warnings or not warnings),
                "errors": len(errors),
                "warnings": len(warnings),
                "issues": [i.to_dict() for i in issues],
                "tables": [
                    {"path": r["path"], "stats": r.get("stats", {})} for r in results
                ],
            },
            args.json,
        )
    if errors:
        return 1
    if args.strict_warnings and warnings:
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
