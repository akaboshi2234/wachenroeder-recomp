"""Unit tests for the static recompilation tooling (discover/lift/verify_trace).

Synthetic SH-2 module fixtures only: no game assets are required or read.
Run from the repository root:
    python3 -m unittest discover -s tools/tests -v
"""
from __future__ import annotations

import json
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
sys.path.insert(0, str(REPO / "tools" / "recomp"))

import blockdb  # noqa: E402
import discover  # noqa: E402
import lift  # noqa: E402


BASE = 0x06004000


def synthetic_module() -> bytes:
    """Tiny SH-2 image loaded at 0x06004000:
    0x06004000: MOV #8,R0       (E008)
    0x06004002: MOV.L R0,@R4    (2402)
    0x06004004: RTS             (000B)
    0x06004006: NOP             (0009)  ; delay slot
    0x06004020: NOP             (0009)
    0x06004022: SLEEP           (001B)
    """
    words = [0xE008, 0x2402, 0x000B, 0x0009]
    blob = bytearray(0x24)
    for i, word in enumerate(words):
        blob[i * 2 : i * 2 + 2] = word.to_bytes(2, "big")
    blob[0x20:0x22] = (0x0009).to_bytes(2, "big")
    blob[0x22:0x24] = (0x001B).to_bytes(2, "big")
    return bytes(blob)


def fallback_log_text() -> str:
    records = [
        {
            "cpu": "master",
            "pc": "0x06004000",
            "hits": 5,
            "size": 8,
            "module": "0;1",
            "edges": [{"to": "0x06004020", "kind": "branch", "hits": 2}],
        },
        {"cpu": "slave", "pc": "0x06004020", "hits": 1, "size": 4},
    ]
    return "\n".join(json.dumps(r) for r in records) + "\n"


class DiscoverTests(unittest.TestCase):
    def test_discover_cli_json_and_blockdb(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            binary = root / "0.bin"
            binary.write_bytes(synthetic_module())
            log = root / "fallback.jsonl"
            log.write_text(fallback_log_text(), encoding="utf-8")
            out = root / "blocks.json"
            db = root / "blocks.sqlite"
            rc = discover.main(
                [
                    "--binary",
                    str(binary),
                    "--base",
                    "0x06004000",
                    "--fallback-log",
                    str(log),
                    "--out",
                    str(out),
                    "--db",
                    str(db),
                    "--module",
                    "0;1",
                ]
            )
            self.assertEqual(rc, 0)
            doc = json.loads(out.read_text(encoding="utf-8"))
            self.assertEqual(doc["format"], discover.FORMAT)
            self.assertEqual(doc["base"], "0x06004000")
            self.assertEqual(doc["binary_size"], 0x24)
            blocks = {(b["cpu"], b["pc"]): b for b in doc["blocks"]}
            self.assertEqual(len(blocks), 3)
            master_first = blocks[("master", "0x06004000")]
            self.assertEqual(master_first["size"], 8)  # includes RTS delay slot
            self.assertEqual(master_first["instructions"], 4)
            self.assertEqual(master_first["end"], "delayed_rts")
            self.assertTrue(master_first["liftable"])
            master_sleep = blocks[("master", "0x06004020")]
            self.assertEqual(master_sleep["size"], 4)
            self.assertEqual(master_sleep["end"], "sleep")
            self.assertIn(("slave", "0x06004020"), blocks)

            conn = blockdb.connect(db, create=False)
            try:
                rows = {(r["cpu"], r["pc"]): r for r in conn.execute("SELECT cpu, pc, size FROM blocks")}
            finally:
                conn.close()
            self.assertEqual(rows[("master", 0x06004000)]["size"], 8)
            self.assertEqual(rows[("slave", 0x06004020)]["size"], 4)

    def test_discover_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            binary = root / "0.bin"
            binary.write_bytes(synthetic_module())
            bad = root / "bad.jsonl"
            bad.write_text("{not json}\n", encoding="utf-8")
            self.assertEqual(
                discover.main(["--binary", str(binary), "--fallback-log", str(bad), "--out", str(root / "out.json")]),
                2,
            )
            self.assertEqual(discover.main(["--binary", str(root / "missing.bin"), "--out", str(root / "out.json")]), 2)
            empty = root / "empty.bin"
            empty.write_bytes(b"")
            self.assertEqual(discover.main(["--binary", str(empty), "--out", str(root / "out.json")]), 2)
            # Seeds outside the module image are filtered, leaving an explicit empty set.
            rc = discover.main(["--binary", str(binary), "--base", "0x06004000", "--entry", "0x06009999", "--out", str(root / "filtered.json")])
            self.assertEqual(rc, 0)
            filtered = json.loads((root / "filtered.json").read_text(encoding="utf-8"))
            self.assertEqual(filtered["blocks"], [])


class LiftTests(unittest.TestCase):
    def _blocks_doc(self) -> dict:
        return {
            "format": discover.FORMAT,
            "base": "0x06004000",
            "binary_size": 0x24,
            "blocks": [
                {
                    "cpu": "master",
                    "pc": "0x06004000",
                    "size": 8,
                    "instructions": 4,
                    "liftable": True,
                    "end": "delayed_rts",
                },
                {
                    "cpu": "master",
                    "pc": "0x06004020",
                    "size": 4,
                    "instructions": 2,
                    "liftable": True,
                    "end": "sleep",
                },
                {
                    "cpu": "slave",
                    "pc": "0x06004020",
                    "size": 4,
                    "instructions": 2,
                    "liftable": True,
                    "end": "sleep",
                },
            ],
        }

    def test_lift_emits_registrations_and_mirrors_interpreter(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            binary = root / "0.bin"
            binary.write_bytes(synthetic_module())
            blocks = root / "blocks.json"
            blocks.write_text(json.dumps(self._blocks_doc()), encoding="utf-8")
            out = root / "blocks_gen.cpp"
            rc = lift.main(["--binary", str(binary), "--blocks", str(blocks), "--out", str(out)])
            self.assertEqual(rc, 0)
            text = out.read_text(encoding="utf-8")
            self.assertIn("void block_master_06004000(::wach::Sh2& cpu, ::wach::Bus& bus)", text)
            self.assertIn("aot::write32(cpu, bus, s.r[4], s.r[0]);", text)
            self.assertIn("delayed = true; delayed_target = s.pr; cycles = 2u;", text)
            self.assertIn("WACH_REGISTER_BLOCK_META(CpuRole::Master, 0x06004000u, &block_master_06004000, 8u, 5u);", text)
            self.assertIn("cpu.aot_set_sleeping(true);", text)
            self.assertIn("WACH_REGISTER_BLOCK_META(CpuRole::Slave, 0x06004020u, &block_slave_06004020, 4u, 4u);", text)

            out_dir = root / "gen"
            rc = lift.main(
                ["--binary", str(binary), "--blocks", str(blocks), "--out-dir", str(out_dir), "--chunk-size", "1"]
            )
            self.assertEqual(rc, 0)
            chunks = sorted(p.name for p in out_dir.glob("blocks_gen_*.cpp"))
            self.assertEqual(chunks, ["blocks_gen_000.cpp", "blocks_gen_001.cpp", "blocks_gen_002.cpp"])

            filtered = root / "master.cpp"
            rc = lift.main(["--binary", str(binary), "--blocks", str(blocks), "--out", str(filtered), "--cpu", "master", "--limit", "1"])
            self.assertEqual(rc, 0)
            self.assertIn("block_master_06004000", filtered.read_text(encoding="utf-8"))
            self.assertNotIn("block_master_06004020", filtered.read_text(encoding="utf-8"))

    def test_lift_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            binary = root / "0.bin"
            binary.write_bytes(synthetic_module())
            blocks = root / "blocks.json"
            blocks.write_text(json.dumps(self._blocks_doc()), encoding="utf-8")
            out = root / "gen.cpp"
            bad_format = root / "bad.json"
            bad_format.write_text(json.dumps({"format": "nope", "blocks": []}), encoding="utf-8")
            self.assertEqual(lift.main(["--binary", str(binary), "--blocks", str(bad_format), "--out", str(out)]), 2)
            outside = self._blocks_doc()
            outside["blocks"] = [dict(outside["blocks"][0], pc="0x06050000")]
            outside_path = root / "outside.json"
            outside_path.write_text(json.dumps(outside), encoding="utf-8")
            self.assertEqual(lift.main(["--binary", str(binary), "--blocks", str(outside_path), "--out", str(out)]), 2)
            odd = self._blocks_doc()
            odd["blocks"] = [dict(odd["blocks"][0], size=3)]
            odd_path = root / "odd.json"
            odd_path.write_text(json.dumps(odd), encoding="utf-8")
            self.assertEqual(lift.main(["--binary", str(binary), "--blocks", str(odd_path), "--out", str(out)]), 2)


if __name__ == "__main__":
    unittest.main()
