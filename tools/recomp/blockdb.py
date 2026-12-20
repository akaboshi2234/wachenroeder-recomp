#!/usr/bin/env python3
"""SQLite block database for the static recompilation pipeline (M1/M2).

Tracks basic blocks keyed by (cpu, physical_pc), fallback hit counts imported from runtime
JSONL logs, control-flow edges, and lift/verification status. The database file is generated
and should stay untracked (data/blocks/*.sqlite is gitignored).

Fallback log format (JSONL, one record per line, as written by the M1 runtime):
    {"cpu": "master", "pc": "0x06004000", "hits": 17, "size": 12,
     "module": "0;1", "first_frame": 3, "last_frame": 240,
     "edges": [{"to": "0x06004010", "kind": "fallthrough", "hits": 17}]}
``pc``/``to`` may be integers or "0x…" strings; ``cpu`` is "master" | "slave" | "m68k".
``size`` (bytes) and ``edges`` are optional.

Commands:
    init                       create the schema (idempotent)
    import-fallback LOG...     upsert blocks/edges from runtime JSONL fallback logs
    stats [--json]             coverage and hit summary
    list [--limit N] [--sort hits|pc|status] [--cpu CPU] [--unlifted] [--json]
    set-status --cpu C --pc P [--lift pending|lifted|verified|rejected] [--verify unverified|passed|failed] [--size N] [--module M] [--notes TEXT]
    report [--markdown]        coverage report weighted by fallback hits
"""
from __future__ import annotations

import argparse
import json
import sqlite3
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from wachlib.util import dump_json, setup_stdout  # noqa: E402

SCHEMA_VERSION = 1
CPUS = ("master", "slave", "m68k")
LIFT_STATUSES = ("pending", "lifted", "verified", "rejected")
VERIFY_STATUSES = ("unverified", "passed", "failed")
EDGE_KINDS = ("branch", "call", "fallthrough", "indirect")

SCHEMA = """
CREATE TABLE IF NOT EXISTS meta (
    key TEXT PRIMARY KEY,
    value TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS blocks (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    cpu TEXT NOT NULL,
    pc INTEGER NOT NULL,
    size INTEGER,
    module TEXT,
    hits INTEGER NOT NULL DEFAULT 0,
    fallback_hits INTEGER NOT NULL DEFAULT 0,
    first_frame INTEGER,
    last_frame INTEGER,
    lift_status TEXT NOT NULL DEFAULT 'pending',
    verify_status TEXT NOT NULL DEFAULT 'unverified',
    notes TEXT NOT NULL DEFAULT '',
    UNIQUE(cpu, pc)
);
CREATE TABLE IF NOT EXISTS edges (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    src_block_id INTEGER NOT NULL REFERENCES blocks(id) ON DELETE CASCADE,
    dst_cpu TEXT NOT NULL,
    dst_pc INTEGER NOT NULL,
    kind TEXT NOT NULL,
    hits INTEGER NOT NULL DEFAULT 0,
    UNIQUE(src_block_id, dst_cpu, dst_pc, kind)
);
CREATE INDEX IF NOT EXISTS idx_edges_src ON edges(src_block_id);
CREATE INDEX IF NOT EXISTS idx_edges_dst ON edges(dst_cpu, dst_pc);
CREATE TABLE IF NOT EXISTS imports (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    source TEXT NOT NULL,
    imported_at TEXT NOT NULL DEFAULT (datetime('now')),
    records INTEGER NOT NULL,
    blocks_touched INTEGER NOT NULL,
    edges_touched INTEGER NOT NULL
);
"""


class BlockDbError(RuntimeError):
    pass


def parse_pc(value) -> int:
    if isinstance(value, bool):
        raise ValueError("boolean is not a valid pc")
    if isinstance(value, int):
        if value < 0:
            raise ValueError("negative pc")
        return value
    if isinstance(value, str):
        text = value.strip()
        try:
            n = int(text, 0)
        except ValueError as exc:
            raise ValueError(f"invalid pc value {value!r}") from exc
        if n < 0:
            raise ValueError("negative pc")
        return n
    raise ValueError(f"invalid pc value {value!r}")


def _normalize_cpu(cpu) -> str:
    if not isinstance(cpu, str):
        raise ValueError("cpu must be a string")
    c = cpu.strip().lower()
    if c in ("master", "sh2-master", "sh2_master", "msh2", "master-sh2"):
        return "master"
    if c in ("slave", "sh2-slave", "sh2_slave", "ssh2", "slave-sh2"):
        return "slave"
    if c in ("m68k", "68k", "mc68ec000", "mc68000", "sound"):
        return "m68k"
    if c in CPUS:
        return c
    raise ValueError(f"unknown cpu {cpu!r} (expected one of {CPUS})")


def connect(path: str | Path, *, create: bool = True) -> sqlite3.Connection:
    p = Path(path)
    if not create and not p.exists():
        raise BlockDbError(f"block database not found: {p} (run 'blockdb.py init' first)")
    if create:
        p.parent.mkdir(parents=True, exist_ok=True)
    conn = sqlite3.connect(str(p))
    conn.row_factory = sqlite3.Row
    conn.execute("PRAGMA foreign_keys = ON")
    return conn


def init_db(conn: sqlite3.Connection) -> None:
    conn.executescript(SCHEMA)
    conn.execute("INSERT OR IGNORE INTO meta(key, value) VALUES ('schema_version', ?)", (str(SCHEMA_VERSION),))
    conn.execute("INSERT OR IGNORE INTO meta(key, value) VALUES ('game', 'wachenroeder')")
    conn.commit()


def _parse_fallback_line(line: str, line_label: str) -> dict:
    try:
        obj = json.loads(line)
    except json.JSONDecodeError as exc:
        raise ValueError(f"{line_label}: invalid JSON: {exc}") from exc
    if not isinstance(obj, dict):
        raise ValueError(f"{line_label}: record must be a JSON object")
    if "pc" not in obj:
        raise ValueError(f"{line_label}: missing 'pc'")
    try:
        cpu = _normalize_cpu(obj.get("cpu", "master"))
        pc = parse_pc(obj["pc"])
        hits = obj.get("hits", 1)
        if isinstance(hits, bool) or not isinstance(hits, int) or hits < 0:
            raise ValueError("'hits' must be a non-negative integer")
        size = obj.get("size")
        if size is not None and (isinstance(size, bool) or not isinstance(size, int) or size <= 0):
            raise ValueError("'size' must be a positive integer when present")
        edges_in = obj.get("edges", [])
        if not isinstance(edges_in, list):
            raise ValueError("'edges' must be an array")
        edges = []
        for e in edges_in:
            if not isinstance(e, dict) or "to" not in e:
                raise ValueError("each edge must be an object with 'to'")
            dest = parse_pc(e["to"])
            kind = str(e.get("kind", "branch"))
            if kind not in EDGE_KINDS:
                raise ValueError(f"edge kind {kind!r} not in {EDGE_KINDS}")
            ehits = e.get("hits", 1)
            if isinstance(ehits, bool) or not isinstance(ehits, int) or ehits < 0:
                raise ValueError("edge 'hits' must be a non-negative integer")
            ecpu = _normalize_cpu(e.get("cpu", cpu))
            edges.append({"cpu": ecpu, "to": dest, "kind": kind, "hits": ehits})
    except ValueError as exc:
        raise ValueError(f"{line_label}: {exc}") from exc
    return {
        "cpu": cpu,
        "pc": pc,
        "hits": hits,
        "size": obj.get("size"),
        "module": obj.get("module"),
        "first_frame": obj.get("first_frame"),
        "last_frame": obj.get("last_frame"),
        "edges": edges,
    }


def import_fallback(conn: sqlite3.Connection, log_path: str | Path, *, source_label: str | None = None) -> dict:
    """Import a JSONL fallback log. Idempotent per record in the sense that hits are additive
    across imports (each import represents one execution run)."""
    path = Path(log_path)
    if not path.is_file():
        raise BlockDbError(f"fallback log not found: {path}")
    records = 0
    blocks_touched = 0
    edges_touched = 0
    with open(path, "r", encoding="utf-8-sig") as fh:
        lines = fh.readlines()
    cur = conn.cursor()
    for line_no, raw in enumerate(lines, start=1):
        line = raw.strip()
        if not line:
            continue
        rec = _parse_fallback_line(line, f"{path.name}:{line_no}")
        records += 1
        cur.execute(
            """
            INSERT INTO blocks(cpu, pc, size, module, hits, fallback_hits, first_frame, last_frame)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?)
            ON CONFLICT(cpu, pc) DO UPDATE SET
                hits = blocks.hits + excluded.hits,
                fallback_hits = blocks.fallback_hits + excluded.fallback_hits,
                size = COALESCE(excluded.size, blocks.size),
                module = COALESCE(excluded.module, blocks.module),
                first_frame = CASE
                    WHEN blocks.first_frame IS NULL THEN excluded.first_frame
                    WHEN excluded.first_frame IS NULL THEN blocks.first_frame
                    ELSE MIN(blocks.first_frame, excluded.first_frame) END,
                last_frame = CASE
                    WHEN blocks.last_frame IS NULL THEN excluded.last_frame
                    WHEN excluded.last_frame IS NULL THEN blocks.last_frame
                    ELSE MAX(blocks.last_frame, excluded.last_frame) END
            """,
            (rec["cpu"], rec["pc"], rec["size"], rec["module"], rec["hits"], rec["hits"], rec["first_frame"], rec["last_frame"]),
        )
        blocks_touched += 1
        row = cur.execute("SELECT id, hits FROM blocks WHERE cpu = ? AND pc = ?", (rec["cpu"], rec["pc"])).fetchone()
        src_id = row["id"]
        for e in rec["edges"]:
            cur.execute(
                """
                INSERT INTO edges(src_block_id, dst_cpu, dst_pc, kind, hits)
                VALUES (?, ?, ?, ?, ?)
                ON CONFLICT(src_block_id, dst_cpu, dst_pc, kind) DO UPDATE SET hits = edges.hits + excluded.hits
                """,
                (src_id, e["cpu"], e["to"], e["kind"], e["hits"]),
            )
            edges_touched += 1
    cur.execute(
        "INSERT INTO imports(source, records, blocks_touched, edges_touched) VALUES (?, ?, ?, ?)",
        (source_label or str(path), records, blocks_touched, edges_touched),
    )
    conn.commit()
    return {"source": source_label or str(path), "records": records, "blocks_touched": blocks_touched, "edges_touched": edges_touched}


def collect_stats(conn: sqlite3.Connection) -> dict:
    by_cpu: dict[str, dict] = {}
    for row in conn.execute(
        """
        SELECT cpu, COUNT(*) AS blocks, COALESCE(SUM(hits),0) AS hits, COALESCE(SUM(fallback_hits),0) AS fallback_hits
        FROM blocks GROUP BY cpu ORDER BY cpu
        """
    ):
        by_cpu[row["cpu"]] = {"blocks": row["blocks"], "hits": row["hits"], "fallback_hits": row["fallback_hits"]}
    by_lift = {s: 0 for s in LIFT_STATUSES}
    for row in conn.execute("SELECT lift_status, COUNT(*) AS n FROM blocks GROUP BY lift_status"):
        by_lift[row["lift_status"]] = row["n"]
    by_verify = {s: 0 for s in VERIFY_STATUSES}
    for row in conn.execute("SELECT verify_status, COUNT(*) AS n FROM blocks GROUP BY verify_status"):
        by_verify[row["verify_status"]] = row["n"]
    total_blocks = conn.execute("SELECT COUNT(*) FROM blocks").fetchone()[0]
    total_hits = conn.execute("SELECT COALESCE(SUM(hits),0) FROM blocks").fetchone()[0]
    total_edges = conn.execute("SELECT COUNT(*) FROM edges").fetchone()[0]
    lifted_hits = conn.execute(
        "SELECT COALESCE(SUM(hits),0) FROM blocks WHERE lift_status IN ('lifted','verified')"
    ).fetchone()[0]
    verified_hits = conn.execute("SELECT COALESCE(SUM(hits),0) FROM blocks WHERE verify_status = 'passed'").fetchone()[0]
    imports = [dict(r) for r in conn.execute("SELECT source, imported_at, records, blocks_touched, edges_touched FROM imports ORDER BY id")]
    unresolved_targets = conn.execute(
        """
        SELECT COUNT(*) FROM (
            SELECT DISTINCT e.dst_cpu, e.dst_pc FROM edges e
            LEFT JOIN blocks b ON b.cpu = e.dst_cpu AND b.pc = e.dst_pc
            WHERE b.id IS NULL
        )
        """
    ).fetchone()[0]

    def pct(a: int, b: int) -> float:
        return round(100.0 * a / b, 2) if b else 0.0

    return {
        "schema_version": SCHEMA_VERSION,
        "total_blocks": total_blocks,
        "total_hits": total_hits,
        "total_edges": total_edges,
        "by_cpu": by_cpu,
        "by_lift_status": by_lift,
        "by_verify_status": by_verify,
        "lifted_hits": lifted_hits,
        "verified_hits": verified_hits,
        "hit_coverage_lifted_pct": pct(lifted_hits, total_hits),
        "hit_coverage_verified_pct": pct(verified_hits, total_hits),
        "edge_targets_without_block": unresolved_targets,
        "imports": imports,
    }


def _fmt_pc(pc: int) -> str:
    return f"0x{pc:08X}"


def main(argv: list[str] | None = None) -> int:
    setup_stdout()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--db", default="data/blocks/wachenroeder.sqlite", help="block database path (default: data/blocks/wachenroeder.sqlite)")
    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("init", help="create the database schema (idempotent)")

    p_imp = sub.add_parser("import-fallback", help="import JSONL fallback log(s)")
    p_imp.add_argument("logs", nargs="+", help="fallback log JSONL file(s)")
    p_imp.add_argument("--quiet", action="store_true")

    p_stats = sub.add_parser("stats", help="print coverage statistics")
    p_stats.add_argument("--json", action="store_true")

    p_list = sub.add_parser("list", help="list blocks")
    p_list.add_argument("--cpu", choices=CPUS)
    p_list.add_argument("--limit", type=int, default=40)
    p_list.add_argument("--sort", choices=("hits", "pc", "status"), default="hits")
    p_list.add_argument("--unlifted", action="store_true", help="only blocks with lift_status='pending'")
    p_list.add_argument("--min-hits", type=int, default=0)
    p_list.add_argument("--json", action="store_true")

    p_set = sub.add_parser("set-status", help="update lift/verification status of a block")
    p_set.add_argument("--cpu", choices=CPUS, default="master")
    p_set.add_argument("--pc", required=True)
    p_set.add_argument("--lift", choices=LIFT_STATUSES)
    p_set.add_argument("--verify", choices=VERIFY_STATUSES)
    p_set.add_argument("--size", type=int)
    p_set.add_argument("--module")
    p_set.add_argument("--notes")

    p_rep = sub.add_parser("report", help="coverage report weighted by fallback hits")
    p_rep.add_argument("--markdown", action="store_true")

    args = parser.parse_args(argv)
    try:
        conn = connect(args.db, create=args.command in ("init", "import-fallback"))
        if args.command in ("init", "import-fallback"):
            init_db(conn)
        if args.command == "init":
            print(f"initialized block database {args.db} (schema v{SCHEMA_VERSION})")
        elif args.command == "import-fallback":
            for log in args.logs:
                res = import_fallback(conn, log)
                if not args.quiet:
                    print(
                        f"imported {res['source']}: {res['records']} record(s), "
                        f"{res['blocks_touched']} block hit(s), {res['edges_touched']} edge hit(s)"
                    )
        elif args.command == "stats":
            stats = collect_stats(conn)
            if args.json:
                dump_json(stats)
            else:
                print(f"blocks: {stats['total_blocks']}   edges: {stats['total_edges']}   hits: {stats['total_hits']}")
                for cpu, c in stats["by_cpu"].items():
                    print(f"  {cpu:7s}: {c['blocks']:5d} blocks, {c['hits']} hits")
                print("  lift status  : " + ", ".join(f"{k}={v}" for k, v in stats["by_lift_status"].items()))
                print("  verify status: " + ", ".join(f"{k}={v}" for k, v in stats["by_verify_status"].items()))
                print(f"  lifted hit coverage  : {stats['hit_coverage_lifted_pct']}%")
                print(f"  verified hit coverage: {stats['hit_coverage_verified_pct']}%")
        elif args.command == "list":
            where = []
            params: list = []
            if args.cpu:
                where.append("cpu = ?")
                params.append(args.cpu)
            if args.unlifted:
                where.append("lift_status = 'pending'")
            if args.min_hits > 0:
                where.append("hits >= ?")
                params.append(args.min_hits)
            sql = "SELECT * FROM blocks"
            if where:
                sql += " WHERE " + " AND ".join(where)
            order = {"hits": "hits DESC, cpu, pc", "pc": "cpu, pc", "status": "lift_status, hits DESC"}[args.sort]
            sql += f" ORDER BY {order} LIMIT ?"
            params.append(args.limit)
            rows = [dict(r) for r in conn.execute(sql, params)]
            if args.json:
                dump_json(rows)
            else:
                print(f"{'cpu':7s} {'pc':>10s} {'size':>5s} {'hits':>9s} {'lift':9s} {'verify':11s} module")
                for r in rows:
                    print(
                        f"{r['cpu']:7s} {_fmt_pc(r['pc']):>10s} {str(r['size'] or '-'):>5s} {r['hits']:>9d} "
                        f"{r['lift_status']:9s} {r['verify_status']:11s} {r['module'] or ''}"
                    )
        elif args.command == "set-status":
            pc = parse_pc(args.pc)
            row = conn.execute("SELECT id FROM blocks WHERE cpu = ? AND pc = ?", (args.cpu, pc)).fetchone()
            if row is None:
                if args.size is None:
                    raise BlockDbError(f"block {args.cpu} {_fmt_pc(pc)} not found (pass --size to insert it)")
                conn.execute(
                    "INSERT INTO blocks(cpu, pc, size, module, lift_status, verify_status, notes) VALUES (?, ?, ?, ?, ?, ?, ?)",
                    (args.cpu, pc, args.size, args.module, args.lift or "pending", args.verify or "unverified", args.notes or ""),
                )
            else:
                sets = []
                params = []
                for col, val in (("lift_status", args.lift), ("verify_status", args.verify), ("size", args.size), ("module", args.module), ("notes", args.notes)):
                    if val is not None:
                        sets.append(f"{col} = ?")
                        params.append(val)
                if not sets:
                    raise BlockDbError("nothing to update: pass at least one of --lift/--verify/--size/--module/--notes")
                params.extend([args.cpu, pc])
                conn.execute(f"UPDATE blocks SET {', '.join(sets)} WHERE cpu = ? AND pc = ?", params)
            conn.commit()
            print(f"updated {args.cpu} {_fmt_pc(pc)}")
        elif args.command == "report":
            stats = collect_stats(conn)
            if args.markdown:
                print(render_markdown(stats))
            else:
                print(f"Block coverage report: {stats['total_blocks']} blocks, {stats['total_hits']} fallback hits")
                print(f"  lifted hit coverage  : {stats['hit_coverage_lifted_pct']}% ({stats['lifted_hits']}/{stats['total_hits']})")
                print(f"  verified hit coverage: {stats['hit_coverage_verified_pct']}% ({stats['verified_hits']}/{stats['total_hits']})")
                print(f"  edge targets missing from block table: {stats['edge_targets_without_block']}")
    except (BlockDbError, ValueError, sqlite3.Error, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    finally:
        try:
            conn.close()  # type: ignore[possibly-undefined]
        except Exception:
            pass
    return 0


def render_markdown(stats: dict) -> str:
    lines = ["# Recompilation block coverage", ""]
    lines.append("| Metric | Value |")
    lines.append("|---|---|")
    lines.append(f"| Blocks discovered | {stats['total_blocks']} |")
    lines.append(f"| Fallback hits (weighted) | {stats['total_hits']} |")
    lines.append(f"| Edges | {stats['total_edges']} |")
    lines.append(f"| Lifted hit coverage | {stats['hit_coverage_lifted_pct']}% |")
    lines.append(f"| Verified hit coverage | {stats['hit_coverage_verified_pct']}% |")
    lines.append(f"| Edge targets without block | {stats['edge_targets_without_block']} |")
    lines.append("")
    lines.append("## By CPU")
    lines.append("")
    lines.append("| CPU | Blocks | Hits |")
    lines.append("|---|---:|---:|")
    for cpu, c in stats["by_cpu"].items():
        lines.append(f"| {cpu} | {c['blocks']} | {c['hits']} |")
    lines.append("")
    lines.append("## Lift status")
    lines.append("")
    lines.append("| Status | Blocks |")
    lines.append("|---|---:|")
    for k, v in stats["by_lift_status"].items():
        lines.append(f"| {k} | {v} |")
    lines.append("")
    return "\n".join(lines)


if __name__ == "__main__":
    raise SystemExit(main())
