#!/usr/bin/env python3
"""Localization progress report for string tables (counts, context breakdown, validation gate).

Examples:
    python tools/i18n/progress_report.py strings/pt-BR.json --glossary glossary.json --markdown
    python tools/i18n/progress_report.py strings/pt-BR.json --json progress.json
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from wachlib.stringtable import (  # noqa: E402
    STATUSES,
    WidthMetric,
    compute_stats,
    load_glossary,
    load_table,
    validate_glossary,
    validate_string_table,
)
from wachlib.util import dump_json, setup_stdout  # noqa: E402


def build_report(paths: list[str], glossary_path: str | None) -> dict:
    terms: list[dict] = []
    glossary_issues: list[dict] = []
    if glossary_path:
        g_issues, terms = validate_glossary(load_glossary(glossary_path))
        glossary_issues = [i.to_dict() for i in g_issues]
    metric = WidthMetric("columns")
    tables: list[dict] = []
    combined_entries: list[dict] = []
    all_issues: list[dict] = list(glossary_issues)
    for table_path in paths:
        table = load_table(table_path)
        issues, stats = validate_string_table(table, terms, width_metric=metric)
        entries = table.get("entries", []) if isinstance(table, dict) else []
        combined_entries.extend(entries)
        table_issues = [i.to_dict() for i in issues]
        all_issues.extend(table_issues)
        tables.append(
            {
                "path": table_path,
                "locale": table.get("locale") if isinstance(table, dict) else None,
                "stats": stats,
                "issues": table_issues,
            }
        )
    combined = compute_stats(combined_entries)
    combined["errors"] = sum(1 for i in all_issues if i["severity"] == "error")
    combined["warnings"] = sum(1 for i in all_issues if i["severity"] == "warning")
    return {
        "schema": "wach.progress/1",
        "tables": tables,
        "combined": combined,
        "issues": all_issues,
    }


def render_markdown(report: dict) -> str:
    c = report["combined"]
    lines = ["# Localization progress", ""]
    lines.append("| Metric | Value |")
    lines.append("|---|---|")
    lines.append(f"| Entries | {c['total_entries']} |")
    lines.append(f"| Translated (draft+reviewed+approved+skip) | {c['translated']} ({c['translation_pct']}%) |")
    lines.append(f"| Complete (reviewed+approved+skip) | {c['complete']} ({c['completion_pct']}%) |")
    lines.append(f"| With original_jp | {c['with_original_jp']} |")
    lines.append(f"| With ref_en | {c['with_ref_en']} |")
    lines.append(f"| Validation errors / warnings | {c['errors']} / {c['warnings']} |")
    lines.append("")
    lines.append("## Status")
    lines.append("")
    lines.append("| Status | Count |")
    lines.append("|---|---|")
    for status in STATUSES:
        lines.append(f"| {status} | {c['by_status'].get(status, 0)} |")
    lines.append("")
    if c["by_context"]:
        lines.append("## By context group")
        lines.append("")
        lines.append("| Group | Total | " + " | ".join(STATUSES) + " |")
        lines.append("|---" * (len(STATUSES) + 2) + "|")
        for group, counts in c["by_context"].items():
            row = " | ".join(str(counts.get(s, 0)) for s in STATUSES)
            lines.append(f"| {group} | {counts['total']} | {row} |")
        lines.append("")
    if report["issues"]:
        lines.append("## Issues")
        lines.append("")
        for issue in report["issues"][:200]:
            scope = f"[{issue['entry_id']}] " if issue.get("entry_id") else ""
            lines.append(f"- **{issue['severity']}** `{issue['code']}` {scope}{issue['message']}")
        if len(report["issues"]) > 200:
            lines.append(f"- … and {len(report['issues']) - 200} more")
        lines.append("")
    return "\n".join(lines)


def print_text(report: dict) -> None:
    c = report["combined"]
    print("Localization progress")
    print("---------------------")
    for t in report["tables"]:
        st = t["stats"]
        print(f"  {t['path']} [{t.get('locale') or '?'}]: {st.get('total_entries', 0)} entries")
    print()
    print(f"  total entries      : {c['total_entries']}")
    for status in STATUSES:
        print(f"    {status:9s}: {c['by_status'].get(status, 0)}")
    print(f"  translated         : {c['translated']} ({c['translation_pct']}%)")
    print(f"  complete           : {c['complete']} ({c['completion_pct']}%)")
    print(f"  with original_jp   : {c['with_original_jp']}")
    print(f"  with ref_en        : {c['with_ref_en']}")
    print(f"  validation         : {c['errors']} error(s), {c['warnings']} warning(s)")
    if c["by_context"]:
        print()
        print("  by context group")
        for group, counts in c["by_context"].items():
            parts = ", ".join(f"{s}={counts.get(s, 0)}" for s in STATUSES if counts.get(s, 0))
            print(f"    {group:20s} total={counts['total']:<4d} {parts}")


def main(argv: list[str] | None = None) -> int:
    setup_stdout()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("tables", nargs="+", help="string table JSON file(s)")
    parser.add_argument("--glossary", metavar="PATH", help="glossary.json used for issue reporting")
    parser.add_argument("--markdown", action="store_true", help="print a Markdown report instead of plain text")
    parser.add_argument("--json", metavar="PATH", help="write the report as JSON")
    args = parser.parse_args(argv)

    try:
        report = build_report(args.tables, args.glossary)
    except (OSError, ValueError) as exc:  # json.JSONDecodeError derives from ValueError
        print(f"error: {exc}", file=sys.stderr)
        return 2

    if args.markdown:
        print(render_markdown(report), end="")
    else:
        print_text(report)
    if args.json:
        dump_json(report, args.json)
        print(f"report written to {args.json}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
