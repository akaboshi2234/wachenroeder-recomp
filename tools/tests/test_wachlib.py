"""Unit tests for the Wachenroder Recomp Python tooling.

Run from the repository root:
    python -m unittest discover -s tools/tests -v

All fixtures are synthetic: no game assets are required or read.
"""
from __future__ import annotations

import copy
import json
import shutil
import struct
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools"))
sys.path.insert(0, str(REPO / "tools" / "recomp"))
sys.path.insert(0, str(REPO / "tools" / "i18n"))

from wachlib import chd as chd_mod  # noqa: E402
from wachlib.chd import Chd  # noqa: E402
from wachlib.cue import CueError, CueSheet, frames_to_msf, msf_to_frames  # noqa: E402
from wachlib.disc import DiscError, open_disc  # noqa: E402
from wachlib.discdiff import diff_discs  # noqa: E402
from wachlib.ipbin import parse_ip_bin  # noqa: E402
from wachlib.iso9660 import Iso9660  # noqa: E402
from wachlib.stringtable import (  # noqa: E402
    WidthMetric,
    compute_stats,
    diacritic_hints,
    validate_glossary,
    validate_string_table,
    wrap_line_metric,
    wrap_text_metric,
)
from wachlib.util import load_json  # noqa: E402

import blockdb  # noqa: E402
import crossref  # noqa: E402
import sh2_disasm  # noqa: E402
import verify_trace  # noqa: E402


# ---------------------------------------------------------------------------
# Synthetic disc fixtures
# ---------------------------------------------------------------------------
def make_ip_sector(title: str = "WACHENRODER") -> bytes:
    sector = bytearray(2048)

    def put(offset: int, text: str, length: int) -> None:
        raw = text.encode("ascii")[:length]
        sector[offset : offset + len(raw)] = raw

    put(0x00, "SEGA SEGASATURN ", 16)
    put(0x10, "SEGA ENTERPRISES", 16)
    put(0x20, "GS-9183   ", 10)
    put(0x2A, "V1.005", 6)
    put(0x30, "19980701", 8)
    put(0x38, "CD-1/1  ", 8)
    put(0x40, "JT", 10)
    put(0x50, "J", 16)
    put(0x60, title, 112)
    struct.pack_into(">I", sector, 0xE0, 0x1800)
    struct.pack_into(">I", sector, 0xF0, 0x06004000)
    return bytes(sector)


def _iso_dir_record(name: bytes, lba: int, size: int, flags: int) -> bytes:
    rec_len = 33 + len(name)
    if rec_len % 2:
        rec_len += 1
    rec = bytearray(rec_len)
    rec[0] = rec_len
    struct.pack_into("<I", rec, 2, lba)
    struct.pack_into(">I", rec, 6, lba)
    struct.pack_into("<I", rec, 10, size)
    struct.pack_into(">I", rec, 14, size)
    rec[18:25] = bytes([98, 7, 1, 0, 0, 0, 0])  # 1998-07-01
    rec[25] = flags
    struct.pack_into("<H", rec, 28, 1)
    struct.pack_into(">H", rec, 30, 1)
    rec[32] = len(name)
    rec[33 : 33 + len(name)] = name
    return bytes(rec)


def build_iso_sectors(files: dict[str, bytes], *, title: str = "WACHENRODER", volume_id: str = "WACHENRODER",
                      volume_space_size: int | None = None, ip_sector: bytes | None = None,
                      extra_records: list[tuple[str, int, int]] | None = None) -> tuple[list[bytes], dict[str, dict]]:
    """Build a minimal ISO9660 image (list of 2,048-byte sectors, LBA == list index)."""
    sectors: list[bytes] = [b"\x00" * 2048 for _ in range(21)]
    sectors[0] = ip_sector if ip_sector is not None else make_ip_sector(title)
    root_lba = 20
    layout: dict[str, dict] = {}
    data_sectors: list[bytes] = []
    next_lba = 21
    for name in sorted(files):
        data = files[name]
        rec_name = name if ";" in name else name + ";1"
        layout[rec_name] = {"display_name": name.split(";")[0] if ";" in name else name, "lba": next_lba, "size": len(data)}
        padded = data + b"\x00" * ((-len(data)) % 2048)
        chunk = [padded[i : i + 2048] for i in range(0, max(len(padded), 2048), 2048)]
        if not data:
            chunk = [b"\x00" * 2048]
        layout[rec_name]["lba"] = next_lba
        data_sectors.extend(chunk)
        next_lba += len(chunk)
    # Root directory at LBA 20, single sector (enough for tests)
    entries = bytearray()
    entries += _iso_dir_record(b"\x00", root_lba, 2048, 0x02)
    entries += _iso_dir_record(b"\x01", root_lba, 2048, 0x02)
    for rec_name in sorted(layout):
        info = layout[rec_name]
        entries += _iso_dir_record(rec_name.encode("ascii"), info["lba"], info["size"], 0x00)
    # Extra directory records that point outside the file data (e.g. CDDA1;1 audio placeholders).
    for extra_name, extra_lba, extra_size in extra_records or []:
        entries += _iso_dir_record(extra_name.encode("ascii"), extra_lba, extra_size, 0x00)
        layout[extra_name] = {"display_name": extra_name.split(";")[0], "lba": extra_lba, "size": extra_size}
    if len(entries) > 2048:
        raise ValueError("too many files for the single-sector root fixture")
    sectors[root_lba] = bytes(entries) + b"\x00" * (2048 - len(entries))
    sectors.extend(data_sectors)
    total_sectors = len(sectors)
    if volume_space_size is None:
        volume_space_size = total_sectors
    # Primary Volume Descriptor at LBA 16
    pvd = bytearray(2048)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[8:40] = b"SEGA SEGASATURN".ljust(32)
    pvd[40:72] = volume_id.encode("ascii").ljust(32)
    struct.pack_into("<I", pvd, 80, volume_space_size)
    struct.pack_into(">I", pvd, 84, volume_space_size)
    struct.pack_into("<H", pvd, 128, 2048)
    struct.pack_into(">H", pvd, 130, 2048)
    pvd[156:190] = _iso_dir_record(b"\x00", root_lba, 2048, 0x02)
    pvd[318:446] = b"PUBLISHER".ljust(128)
    pvd[813:830] = b"1998070100000000\x00"
    pvd[830:847] = b"1998070100000000\x00"
    sectors[16] = bytes(pvd)
    term = bytearray(2048)
    term[0] = 255
    term[1:6] = b"CD001"
    term[6] = 1
    sectors[17] = bytes(term)
    return sectors, layout


def to_mode1_raw(user_sector: bytes, lba: int) -> bytes:
    assert len(user_sector) == 2048
    bcd = lambda v: ((v // 10) << 4) | (v % 10)  # noqa: E731
    frames = lba + 150
    msf = bytes([bcd((frames // 75) // 60), bcd((frames // 75) % 60), bcd(frames % 75)])
    header = b"\x00" + b"\xff" * 10 + b"\x00" + msf + b"\x01"
    return header + user_sector + b"\x00" * 288


class SyntheticDisc:
    """Writes a CUE/BIN image with one MODE1/2352 data track and one AUDIO track."""

    def __init__(self, root: Path, files: dict[str, bytes], *, audio_frames: int = 75, **iso_kwargs):
        self.root = root
        root.mkdir(parents=True, exist_ok=True)
        self.sectors, self.layout = build_iso_sectors(files, **iso_kwargs)
        data = b"".join(to_mode1_raw(s, lba) for lba, s in enumerate(self.sectors))
        (root / "Track 1.bin").write_bytes(data)
        (root / "Track 2.bin").write_bytes(b"\x00" * (2352 * audio_frames))
        cue = (
            'FILE "Track 1.bin" BINARY\n'
            "  TRACK 01 MODE1/2352\n"
            "    INDEX 01 00:00:00\n"
            'FILE "Track 2.bin" BINARY\n'
            "  TRACK 02 AUDIO\n"
            "    INDEX 00 00:00:00\n"
            "    INDEX 01 00:02:00\n"
        )
        self.cue_path = root / "disc.cue"
        self.cue_path.write_text(cue, encoding="ascii")


# ---------------------------------------------------------------------------
# CUE
# ---------------------------------------------------------------------------
class CueTests(unittest.TestCase):
    def test_msf_roundtrip(self) -> None:
        for frames in (0, 1, 74, 75, 150, 4500, 123456):
            self.assertEqual(msf_to_frames(frames_to_msf(frames)), frames)
        self.assertEqual(msf_to_frames("00:02:00"), 150)
        self.assertEqual(msf_to_frames("00:01:74"), 149)

    def test_msf_validation(self) -> None:
        with self.assertRaises(CueError):
            msf_to_frames("00:60:00")
        with self.assertRaises(CueError):
            msf_to_frames("00:00:75")
        with self.assertRaises(CueError):
            msf_to_frames("bogus")

    def test_parse_and_frames(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            disc = SyntheticDisc(Path(tmp), {"A.BIN": b"abc"}, audio_frames=75)
            sheet = CueSheet.parse(disc.cue_path)
            self.assertEqual([t.number for t in sheet.tracks], [1, 2])
            self.assertEqual(sheet.data_track().mode, "MODE1/2352")
            audio = sheet.audio_tracks()[0]
            self.assertEqual(audio.effective_pregap, 150)
            self.assertEqual(sheet.frames_in_track(sheet.data_track()), len(disc.sectors))
            self.assertEqual(sheet.frames_in_track(audio), 75)
            info = sheet.track(2).to_dict()
            self.assertEqual(info["kind"], "audio")
            self.assertEqual(info["index00"], 0)
            self.assertEqual(info["index01"], 150)

    def test_missing_index01_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "t.bin").write_bytes(b"\x00" * 2352)
            cue = root / "bad.cue"
            cue.write_text('FILE "t.bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 00 00:00:00\n', encoding="ascii")
            with self.assertRaises(CueError):
                CueSheet.parse(cue)


# ---------------------------------------------------------------------------
# IP.BIN + ISO9660 + disc
# ---------------------------------------------------------------------------
class IpBinTests(unittest.TestCase):
    def test_parse(self) -> None:
        ip = parse_ip_bin(make_ip_sector())
        self.assertTrue(ip.looks_like_saturn)
        self.assertEqual(ip.maker_id, "SEGA ENTERPRISES")
        self.assertEqual(ip.product_number, "GS-9183")
        self.assertEqual(ip.version, "V1.005")
        self.assertEqual(ip.release_date, "19980701")
        self.assertEqual(ip.device_info, "CD-1/1")
        self.assertEqual(ip.area_symbols, "JT")
        self.assertEqual(ip.peripherals, "J")
        self.assertEqual(ip.title, "WACHENRODER")
        self.assertEqual(ip.ip_size, 0x1800)
        self.assertEqual(ip.first_read_address, 0x06004000)
        self.assertEqual(ip.first_read_size, 0)
        self.assertIsNone(ip.first_read_size_effective)
        self.assertEqual(len(ip.sha256), 64)

    def test_too_short(self) -> None:
        with self.assertRaises(ValueError):
            parse_ip_bin(b"\x00" * 16)


class DiscTests(unittest.TestCase):
    FILES = {
        "0;1": bytes(range(256)) * 9,
        "EVTTK01.PAC": b"PACDATA" * 100,
        "WACH_CPY.TXT": "テスト".encode("shift_jis") * 10,
    }

    def test_synthetic_cue_disc(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            disc = SyntheticDisc(Path(tmp), self.FILES)
            with open_disc(disc.cue_path) as src:
                self.assertEqual(src.kind, "cue/bin")
                ip = src.ip_bin
                self.assertEqual(ip.product_number, "GS-9183")
                names = {r.display_name for r in src.list_files()}
                self.assertEqual(names, {"0", "EVTTK01.PAC", "WACH_CPY.TXT"})
                self.assertEqual(src.read_file("0;1"), self.FILES["0;1"])
                self.assertEqual(src.read_file("EVTTK01.PAC"), self.FILES["EVTTK01.PAC"])
                self.assertEqual(src.read_file("wach_cpy.txt"), self.FILES["WACH_CPY.TXT"])
                self.assertEqual(src.iso.volume.volume_id, "WACHENRODER")
                self.assertEqual(src.iso.volume.volume_space_size, len(disc.sectors))
                tracks = src.tracks()
                self.assertEqual([t.kind for t in tracks], ["data", "audio"])
                self.assertEqual(tracks[1].pregap, 150)
                self.assertEqual(tracks[1].frames, 75)
            # directory auto-detection
            with open_disc(tmp) as src:
                self.assertEqual(len(src.list_files()), 3)
            # raw ISO source
            iso_path = Path(tmp) / "raw.iso"
            iso_path.write_bytes(b"".join(disc.sectors))
            with open_disc(iso_path) as src:
                self.assertEqual(src.kind, "raw-iso")
                self.assertEqual(src.read_file("EVTTK01.PAC"), self.FILES["EVTTK01.PAC"])

    def test_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(DiscError):
                open_disc(Path(tmp) / "missing.cue")
            bogus = Path(tmp) / "x.txt"
            bogus.write_text("nothing", encoding="ascii")
            with self.assertRaises(DiscError):
                open_disc(bogus)
            cue = Path(tmp) / "bad.cue"
            cue.write_text('FILE "nope.bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n', encoding="ascii")
            with self.assertRaises(DiscError):
                open_disc(cue)

    def test_audio_area_records(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            a = SyntheticDisc(root / "a", self.FILES, extra_records=[("CDDA1;1", 2000, 4096)])
            b = SyntheticDisc(root / "b", self.FILES, extra_records=[("CDDA1;1", 2000, 4096)])
            with open_disc(a.cue_path) as src:
                rec = src.find("CDDA1")
                self.assertEqual(rec.name, "CDDA1;1")
                self.assertTrue(src.is_audio_area_record(rec))
                self.assertFalse(src.is_audio_area_record(src.find("EVTTK01.PAC")))
                with self.assertRaises(DiscError):
                    src.read_file(rec)
                with self.assertRaises(DiscError):
                    src.read_user_sector(2000)
            with open_disc(a.cue_path) as da, open_disc(b.cue_path) as db:
                report = diff_discs(da, db)
            s = report["summary"]
            self.assertEqual(s["files_considered"], 4)
            self.assertEqual(s["audio_area_references"], 1)
            self.assertEqual(s["identical_content"], 3)
            self.assertEqual(s["changed_content"], 0)
            entry = {f["name"]: f for f in report["files"]}["CDDA1;1"]
            self.assertEqual(entry["classification"], "audio_area_reference")
            self.assertIsNone(entry["same_content"])
            self.assertTrue(entry["same_location"])
            self.assertNotIn("sha256", entry["original"])

    def test_iso_find(self) -> None:
        sectors, layout = build_iso_sectors(self.FILES)
        iso = Iso9660(lambda lba: sectors[lba])
        self.assertEqual(iso.find("EVTTK01.PAC").name, "EVTTK01.PAC;1")
        self.assertEqual(iso.find("0;1").display_name, "0")
        with self.assertRaises(Exception):
            iso.find("NOPE.BIN")
        self.assertIn("EVTTK01.PAC;1", layout)


# ---------------------------------------------------------------------------
# Synthetic CHD v5 (uncompressed hunks, CD 2448-byte frames)
# ---------------------------------------------------------------------------
def build_synthetic_chd(path: Path, sectors: list[bytes], hunks_override: dict[int, tuple] | None = None) -> None:
    """Build an uncompressed CHD plus optional SELF/SELF0 hunks.

    ``hunks_override`` maps hunk index -> ("self", target_hunk) or ("self0", None).
    """
    frames = [to_mode1_raw(s, lba) for lba, s in enumerate(sectors)]
    while len(frames) % 8:
        frames.append(b"\x00" * 2352)
    hunk_bytes = 2448 * 8
    raw = bytearray()
    for frame in frames:
        raw += frame + b"\x00" * 96
    hunks = [bytes(raw[i : i + hunk_bytes]) for i in range(0, len(raw), hunk_bytes)]
    hunk_count = len(hunks)
    overrides = hunks_override or {}
    self_bits = 16
    # Huffman tree (import_tree_rle, 4-bit node fields because maxbits = 8):
    # 16 symbols, all code length 4. With equal lengths the canonical scheme used by the
    # CHD map assigns symbol i the 4-bit code i.
    # Hunk types: 4 = uncompressed, 5 = SELF, 9 = SELF0.
    tree = bytes([0x44] * 8)  # 16 symbols * 4 bits
    bits_value = 0
    bits_len = 0

    def push_bits(value: int, count: int) -> None:
        nonlocal bits_value, bits_len
        bits_value = (bits_value << count) | (value & ((1 << count) - 1))
        bits_len += count

    # The CHD map stores all hunk-type codes first, then the per-hunk fields.
    kinds = []
    for h in range(hunk_count):
        override = overrides.get(h)
        if override is None:
            kinds.append(4)
        elif override[0] == "self":
            kinds.append(5)
        elif override[0] == "self0":
            kinds.append(9)
        else:
            raise ValueError(override[0])
    for kind in kinds:
        push_bits(kind, 4)
    for h, kind in enumerate(kinds):
        if kind == 4:
            push_bits(0x1234, 16)  # crc placeholder (not checked by the reader)
        elif kind == 5:
            push_bits(overrides[h][1], self_bits)  # target hunk index
        # SELF0 carries no per-hunk bits
    entry_len_bytes = (bits_len + 7) // 8
    entry_data = (bits_value << (entry_len_bytes * 8 - bits_len)).to_bytes(entry_len_bytes, "big")
    compressed_map = tree + entry_data
    meta_text = (
        f"TRACK:1 TYPE:MODE1_RAW SUBTYPE:NONE FRAMES:{len(frames)} PREGAP:0 PGTYPE:NONE PLBA:0"
    ).encode("ascii")
    meta_offset = 124
    meta_entry = b"CHT2" + bytes([1]) + len(meta_text).to_bytes(3, "big") + struct.pack(">Q", 0) + meta_text
    map_offset = meta_offset + len(meta_entry)
    first_offset = map_offset + 16 + len(compressed_map)
    header = bytearray(124)
    header[0:8] = b"MComprHD"
    struct.pack_into(">II", header, 8, 124, 5)
    header[16:20] = b"cdlz"  # slot 0 (unused); slots 1-3 zero
    logical = hunk_count * hunk_bytes
    struct.pack_into(">QQQ", header, 32, logical, map_offset, meta_offset)
    struct.pack_into(">II", header, 56, hunk_bytes, 2448)
    # 4-byte map length, 48-bit first-hunk file offset, 16-bit map CRC (unchecked),
    # length_bits, self_bits, parent_bits, reserved -> 16 bytes
    map_header = (
        struct.pack(">I", len(compressed_map))
        + first_offset.to_bytes(6, "big")
        + struct.pack(">H", 0)
        + bytes([0, self_bits, 0, 0])  # length_bits, self_bits, parent_bits, reserved
    )
    assert len(map_header) == 16
    with open(path, "wb") as fh:
        fh.write(header)
        fh.write(meta_entry)
        fh.write(map_header)
        fh.write(compressed_map)
        for h in hunks:
            fh.write(h)


class ChdTests(unittest.TestCase):
    def test_synthetic_uncompressed_chd(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            sectors, _ = build_iso_sectors(DiscTests.FILES, volume_space_size=24)
            sectors += [b"\x00" * 2048] * 3  # pad to 8-frame hunk
            path = Path(tmp) / "synthetic.chd"
            build_synthetic_chd(path, sectors)
            with Chd(path) as chd:
                info = chd.info()
                self.assertEqual(info["version"], 5)
                self.assertEqual(chd.hunk_bytes, 2448 * 8)
                self.assertEqual(chd.hunk_count, 4)  # 28 sectors padded to 32 frames = 4 hunks
                tracks = chd.tracks()
                self.assertEqual(tracks[0]["type"], "MODE1_RAW")
                self.assertEqual(tracks[0]["frames"], 32)
                frame = chd.read_frame(0)
                self.assertEqual(len(frame), 2448)
                self.assertEqual(chd.read_user_sector(16), sectors[16])
            with open_disc(path) as disc:
                self.assertEqual(disc.kind, "chd")
                self.assertEqual(disc.ip_bin.title, "WACHENRODER")
                files = {r.display_name for r in disc.list_files()}
                self.assertEqual(files, {"0", "EVTTK01.PAC", "WACH_CPY.TXT"})
                self.assertEqual(disc.read_file("EVTTK01.PAC"), DiscTests.FILES["EVTTK01.PAC"])
                self.assertEqual(disc.read_file("WACH_CPY.TXT"), DiscTests.FILES["WACH_CPY.TXT"])

    def test_self_and_self0_references(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            sectors, _ = build_iso_sectors(DiscTests.FILES, volume_space_size=48)
            sectors += [b"\x00" * 2048] * 20  # 48 sectors -> 6 hunks
            path = Path(tmp) / "selfref.chd"
            build_synthetic_chd(path, sectors, {4: ("self", 0), 5: ("self0", None)})
            with Chd(path) as chd:
                self.assertEqual(chd.hunk_count, 6)
                self.assertEqual(chd._entries[4][0], 5)  # SELF
                self.assertEqual(chd._entries[4][2], 0)  # target hunk
                self.assertEqual(chd._entries[5][0], 5)  # SELF0 converted to SELF
                self.assertEqual(chd._entries[5][2], 0)  # last self target
                self.assertEqual(chd.read_frame(32), chd.read_frame(0))
                self.assertEqual(chd.read_frame(40), chd.read_frame(0))
                self.assertEqual(chd.read_user_sector(0), sectors[0])
                # self-reference pointing forward/at itself is rejected
                bad = Path(tmp) / "badself.chd"
                build_synthetic_chd(bad, sectors, {4: ("self", 4)})
                with Chd(bad) as bad_chd:
                    with self.assertRaises(chd_mod.ChdError):
                        bad_chd.read_hunk(4)

    def test_flac_stream_header(self) -> None:
        stream = chd_mod.make_flac_stream(b"\xff\xf8", total_samples=4704)
        self.assertEqual(stream[:4], b"fLaC")
        self.assertEqual(stream[4], 0x80)
        self.assertEqual(int.from_bytes(stream[5:8], "big"), 34)
        bits = int.from_bytes(stream[8 + 10 : 8 + 18], "big")
        self.assertEqual(bits & 0xFFFFFFFF, 4704)
        self.assertEqual((bits >> 44) & 0xFFFFF, 44100)
        self.assertEqual(((bits >> 41) & 0x7) + 1, 2)
        self.assertEqual(((bits >> 36) & 0x1F) + 1, 16)

    def test_not_a_chd(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "x.chd"
            p.write_bytes(b"not a chd")
            with self.assertRaises(chd_mod.ChdError):
                Chd(p)


# ---------------------------------------------------------------------------
# Disc diff
# ---------------------------------------------------------------------------
class DiscDiffTests(unittest.TestCase):
    def test_diff_classification(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            orig_files = {
                "AAA_SAME.BIN": b"S" * 5000,
                "MODIFY.BIN": b"A" * 3000,
                "MOVE.BIN": b"M" * 4096,
                "ONLYOLD.BIN": b"O" * 100,
                "RESIZE.BIN": b"R" * 2500,
            }
            trans_files = {
                "AAA_SAME.BIN": b"S" * 5000,
                "MODIFY.BIN": b"B" * 3000,
                "MOVE.BIN": b"M" * 4096,
                "ONLYNEW.BIN": b"N" * 100,
                "RESIZE.BIN": b"R" * 3000,
            }
            # A filler sorting first shifts every later translated file to a new LBA, while
            # AAA_SAME.BIN stays in place at the first data LBA.
            trans_files_with_filler = {"AAB_FILLER.BIN": b"F" * 9000, **trans_files}
            a = SyntheticDisc(root / "orig", orig_files)
            b = SyntheticDisc(root / "trans", trans_files_with_filler)
            with open_disc(a.cue_path) as od, open_disc(b.cue_path) as td:
                report = diff_discs(od, td)
            s = report["summary"]
            by_name = {f["name"]: f for f in report["files"]}
            self.assertEqual(s["files_considered"], 7)
            self.assertEqual(by_name["AAA_SAME.BIN;1"]["classification"], "identical")
            self.assertEqual(by_name["MOVE.BIN;1"]["classification"], "relocated_identical")
            self.assertEqual(by_name["MODIFY.BIN;1"]["classification"], "relocated_content_changed")
            self.assertEqual(by_name["RESIZE.BIN;1"]["classification"], "resized_and_relocated")
            self.assertEqual(by_name["ONLYOLD.BIN;1"]["classification"], "removed")
            self.assertEqual(by_name["ONLYNEW.BIN;1"]["classification"], "added")
            self.assertEqual(by_name["AAB_FILLER.BIN;1"]["classification"], "added")
            self.assertEqual(s["identical_content"], 2)
            self.assertEqual(s["changed_content"], 5)
            # +9000 filler +100 added -100 removed +500 resize delta
            self.assertEqual(s["changed_bytes_delta"], 9000 + 100 - 100 + (3000 - 2500))
            self.assertEqual(s["counts"]["modified_in_place"], 0)
            self.assertEqual(s["counts"]["added"], 2)
            self.assertEqual(s["counts"]["removed"], 1)


# ---------------------------------------------------------------------------
# String tables, glossary, wrapping
# ---------------------------------------------------------------------------
class StringTableTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.glossary = load_json(REPO / "glossary.json")
        cls.terms = validate_glossary(cls.glossary)[1]
        cls.demo = load_json(REPO / "strings" / "examples" / "demo.pt-BR.json")

    def test_glossary_is_valid(self) -> None:
        issues, terms = validate_glossary(self.glossary)
        self.assertEqual([str(i) for i in issues], [])
        # Order: all terms, even with null original_jp
        self.assertEqual(len(terms), len(self.glossary["terms"]))
        ids = {t["id"] for t in terms}
        self.assertIn("title_wachenroeder", ids)
        self.assertIn("term_steam_refine_gear", ids)
        self.assertIn("char_sledge", ids)

    def test_repo_tables_are_valid(self) -> None:
        for rel in ("strings/pt-BR.json", "strings/ja-JP.json", "strings/en-US.json"):
            table = load_json(REPO / rel)
            issues, stats = validate_string_table(table, self.terms)
            self.assertEqual([str(i) for i in issues if i.severity == "error"], [], rel)
            if rel == "strings/pt-BR.json":
                self.assertGreater(stats["total_entries"], 0, rel)
                for entry in table["entries"]:
                    for field in ("original_jp", "ref_en", "speaker"):
                        self.assertIsNone(entry[field], (entry["id"], field))
            else:
                self.assertEqual(stats["total_entries"], 0, rel)

    def test_demo_table_passes(self) -> None:
        issues, stats = validate_string_table(self.demo, self.terms)
        errors = [str(i) for i in issues if i.severity == "error"]
        self.assertEqual(errors, [])
        self.assertEqual(stats["total_entries"], 6)
        self.assertEqual(stats["issues"]["error"], 0)
        # demo.0005 wraps onto two lines within max_width=16 / max_lines=2
        self.assertEqual(stats["by_status"]["draft"], 4)
        self.assertEqual(stats["by_status"]["reviewed"], 1)
        self.assertEqual(stats["by_status"]["skip"], 1)

    def _one(self, **overrides) -> dict:
        entry = {
            "id": "t.0001",
            "context": "test/case",
            "speaker": None,
            "original_jp": None,
            "ref_en": None,
            "target_pt_br": "Texto de teste.",
            "max_width": 40,
            "control_codes": [],
            "status": "draft",
        }
        entry.update(overrides)
        return {"schema": "wach.stringtable/1", "locale": "pt-BR", "game": "wachenroeder", "entries": [entry]}

    def _codes(self, table: dict, *, terms=None) -> set[str]:
        issues, _ = validate_string_table(table, terms or [], check_diacritics=False)
        return {i.code for i in issues if i.severity == "error"}

    def test_required_fields(self) -> None:
        table = self._one()
        del table["entries"][0]["control_codes"]
        self.assertIn("schema.required", self._codes(table))
        table = self._one(status="unknown")
        self.assertIn("status.invalid", self._codes(table))
        table = self._one(id="bad id!")
        self.assertIn("id.format", self._codes(table))
        table = self._one(target_pt_br=None, status="draft")
        self.assertIn("status.target_required", self._codes(table))
        table = self._one()
        table["entries"].append(copy.deepcopy(table["entries"][0]))
        self.assertIn("id.duplicate", self._codes(table))
        table = self._one()
        table["schema"] = "wrong"
        self.assertIn("table.schema", self._codes(table))

    def test_placeholder_rules(self) -> None:
        table = self._one(original_jp="{PLAYER}、こんにちは。%s", target_pt_br="{PLAYER}, olá.")
        self.assertIn("placeholder.mismatch", self._codes(table))
        table = self._one(ref_en="Hello {NAME}", original_jp=None, target_pt_br="Olá {NOME}.")
        self.assertIn("placeholder.mismatch", self._codes(table))
        table = self._one(ref_en="Hello {NAME}", original_jp=None, target_pt_br="Olá {NAME}.")
        self.assertNotIn("placeholder.mismatch", self._codes(table))
        # printf positional + width forms
        table = self._one(ref_en="%1$s: %d%%", target_pt_br="%1$s: %d%%")
        self.assertNotIn("placeholder.mismatch", self._codes(table))

    def test_control_code_rules(self) -> None:
        table = self._one(
            original_jp="[WAIT] こんにちは",
            target_pt_br="Olá",
            control_codes=["[WAIT]"],
        )
        self.assertIn("control.count", self._codes(table))
        table = self._one(original_jp="Olá", target_pt_br="[WAIT] Olá", control_codes=[])
        self.assertIn("control.unknown", self._codes(table))
        table = self._one(original_jp="Olá\nMundo", target_pt_br="Olá Mundo", control_codes=["\\n"])
        self.assertIn("control.missing", self._codes(table))
        table = self._one(original_jp="Olá\nMundo", ref_en="Hi\nWorld", target_pt_br="Olá\nMundo", control_codes=["\\n"], preserve_linebreaks=True)
        self.assertEqual(self._codes(table), set())
        table = self._one(original_jp="Olá\nMundo", target_pt_br="Olá Mundo", control_codes=["\\n"], preserve_linebreaks=True)
        self.assertIn("linebreak.preserve", self._codes(table))
        table = self._one(original_jp="Olá Mundo", target_pt_br="Olá  \n\nMundo", control_codes=["\\n"])
        self.assertIn("whitespace.blank_line", self._codes(table))
        self.assertIn("whitespace.edge", self._codes(table))

    def test_encoding_rules(self) -> None:
        table = self._one(target_pt_br="Nao e possivel, voce nao vai!")  # unaccented: warnings only
        issues, _ = validate_string_table(table, [], check_diacritics=True)
        self.assertEqual([i for i in issues if i.severity == "error"], [])
        self.assertTrue(any(i.code == "diacritics.hint" for i in issues))
        table = self._one(target_pt_br="ConfiguraÃ§Ã£o")  # mojibake
        self.assertIn("encoding.mojibake", self._codes(table))
        table = self._one(target_pt_br="Configurac\u0327a\u0303o")  # decomposed
        self.assertIn("encoding.nfc", self._codes(table))

    def test_layout_rules(self) -> None:
        # Wrap: "Equipamento de Refino a Vapor" at width 16 -> 2 lines
        table = self._one(
            ref_en="Steam Refine Gear",
            target_pt_br="Equipamento de Refino a Vapor",
            max_width=16,
            max_lines=2,
        )
        self.assertEqual(self._codes(table, terms=self.terms), set())
        table["entries"][0]["max_lines"] = 1
        self.assertIn("layout.overflow_lines", self._codes(table, terms=self.terms))
        # Unbreakable word too wide
        table = self._one(target_pt_br="Pneumoultramicroscopicossilicovulcanoconiose", max_width=10, max_lines=5)
        self.assertIn("layout.word_too_wide", self._codes(table))
        # max_width null disables wrap checks
        table = self._one(target_pt_br="Pneumoultramicroscopicossilicovulcanoconiose", max_width=None)
        self.assertEqual(self._codes(table), set())

    def test_glossary_rules(self) -> None:
        # translate: must use preferred pt-BR, must not keep English form
        table = self._one(ref_en="The Steam Refine Gear works.", target_pt_br="O Steam Refine Gear funciona.")
        codes = self._codes(table, terms=self.terms)
        self.assertIn("glossary.translate", codes)
        self.assertIn("glossary.forbidden", codes)
        table = self._one(ref_en="The Steam Refine Gear works.", target_pt_br="O Equipamento de Refino a Vapor funciona.")
        self.assertEqual(self._codes(table, terms=self.terms), set())
        # keep: must keep preferred with exact diacritics
        table = self._one(ref_en="Wachenröder awaits.", target_pt_br="Wachenroder aguarda.")
        self.assertIn("glossary.keep", self._codes(table, terms=self.terms))
        self.assertIn("glossary.forbidden", self._codes(table, terms=self.terms))
        table = self._one(ref_en="Wachenröder awaits.", target_pt_br="Wachenröder aguarda.")
        self.assertEqual(self._codes(table, terms=self.terms), set())
        # keep: Sledge
        table = self._one(ref_en="Sledge runs.", target_pt_br="Sledge corre.")
        self.assertEqual(self._codes(table, terms=self.terms), set())
        # term absent from source: no requirement
        table = self._one(ref_en="Nothing here.", target_pt_br="Nada aqui.")
        self.assertEqual(self._codes(table, terms=self.terms), set())

    def test_glossary_validation(self) -> None:
        bad = {
            "schema": "wach.glossary/1",
            "terms": [
                {"id": "Bad Id", "category": "nope", "rule": "x", "status": "seed", "preferred_pt_br": "Wachenro\u0308der"},
            ],
        }
        codes = {i.code for i in validate_glossary(bad)[0]}
        self.assertIn("glossary.id", codes)
        self.assertIn("glossary.category", codes)
        self.assertIn("glossary.rule", codes)
        self.assertIn("glossary.preferred_pt_br.nfc", codes)
        self.assertIn("glossary.preferred_pt_br.combining", codes)

    def test_wrap_algorithm(self) -> None:
        width = lambda ch: 1  # noqa: E731
        lines = wrap_line_metric("the quick brown fox jumps", 10, width)
        self.assertEqual([l for l, _ in lines], ["the quick", "brown fox", "jumps"])
        self.assertFalse(any(o for _, o in lines))
        lines = wrap_line_metric("well-known thing", 10, width)
        self.assertEqual([l for l, _ in lines], ["well-known", "thing"])
        lines = wrap_line_metric("supercalifragilistic", 10, width)
        self.assertTrue(any(o for _, o in lines))
        self.assertTrue(all(len(l) <= 10 for l, _ in lines))
        self.assertEqual("".join(l for l, _ in lines), "supercalifragilistic")
        lines = wrap_line_metric("あいうえおかきくけこ", 6, lambda ch: 2)  # CJK, width 6 = 3 chars
        self.assertEqual([l for l, _ in lines], ["あいう", "えおか", "きくけ", "こ"])
        self.assertFalse(any(o for _, o in lines))
        wrapped, overflows = wrap_text_metric("one two three four\nfive six", 9, width)
        self.assertEqual(overflows, 0)
        self.assertEqual([l for l, _ in wrapped], ["one two", "three", "four", "five six"])
        # columns metric: wide chars count 2
        metric = WidthMetric("columns")
        self.assertEqual(metric.text_width("ab漢字"), 6)

    def test_pixel_metrics(self) -> None:
        table = self._one(target_pt_br="abc", max_width=24)
        metric = WidthMetric("pixels", {"a": 8, "b": 8, "c": 8})
        issues, _ = validate_string_table(table, [], width_metric=metric)
        self.assertEqual([i for i in issues if i.severity == "error"], [])
        metric2 = WidthMetric("pixels", {"a": 8, "b": 8})
        issues2, _ = validate_string_table(table, [], width_metric=metric2)
        self.assertTrue(any(i.code == "metrics.missing" for i in issues2))

    def test_stats_and_hints(self) -> None:
        stats = compute_stats(self.demo["entries"])
        self.assertEqual(stats["by_context"]["demo"]["total"], 6)
        self.assertEqual(stats["translation_pct"], 100.0)
        self.assertEqual(stats["completion_pct"], 33.3)
        hints = dict(diacritic_hints("O prologo nao tem traducao."))
        self.assertEqual(hints.get("prologo"), "prólogo")
        self.assertEqual(hints.get("nao"), "não")
        self.assertEqual(hints.get("traducao"), "tradução")


# ---------------------------------------------------------------------------
# Recomp tooling
# ---------------------------------------------------------------------------
class Sh2DisasmTests(unittest.TestCase):
    def test_common_instructions(self) -> None:
        pc = 0x06004000
        cases = {
            0xD408: ("MOV.L @(0x06004024),R4", "normal", None, False),
            0xE005: ("MOV #5,R0", "normal", None, False),
            0x6313: ("MOV R1,R3", "normal", None, False),
            0x0009: ("NOP", "normal", None, False),
            0x000B: ("RTS", "return", None, True),
            0x4F22: ("STS.L PR,@-R15", "system", None, False),
            0x4F26: ("LDS.L @R15+,PR", "system", None, False),
            0x2F06: ("MOV.L R0,@-R15", "normal", None, False),
            0x7F04: ("ADD #4,R15", "normal", None, False),
        }
        for word, (text, control, target, delayed) in cases.items():
            insn = sh2_disasm.decode(word, pc)
            self.assertEqual(insn.text, text, f"word {word:04X}")
            self.assertEqual(insn.control, control, f"word {word:04X}")
            self.assertEqual(insn.target, target, f"word {word:04X}")
            self.assertEqual(insn.delayed, delayed, f"word {word:04X}")
            self.assertTrue(insn.known)

    def test_branch_targets(self) -> None:
        pc = 0x06004000
        bra = sh2_disasm.decode(0xA010, pc)  # disp = 16 * 2 = 32
        self.assertEqual(bra.target, pc + 4 + 32)
        self.assertTrue(bra.delayed)
        bf = sh2_disasm.decode(0x8B02, pc)  # disp = 2*2 = 4
        self.assertEqual(bf.target, pc + 8)
        self.assertFalse(bf.delayed)
        bts = sh2_disasm.decode(0x8D02, pc)
        self.assertTrue(bts.delayed)
        back = sh2_disasm.decode(0xAFFF, pc)  # disp = -1 * 2
        self.assertEqual(back.target, pc + 2)
        bsr = sh2_disasm.decode(0xB100, pc)
        self.assertEqual(bsr.control, "call")
        self.assertEqual(bsr.target, pc + 4 + 0x100 * 2)
        mova = sh2_disasm.decode(0xC702, pc)  # ((pc & ~3) + 4) + 2*4
        self.assertIn(f"0x{pc + 12:08X}", mova.text)
        lit = sh2_disasm.decode(0x9104, pc)  # pc + 4 + 4*2
        self.assertIn(f"0x{pc + 12:08X}", lit.text)

    def test_register_field_instructions(self) -> None:
        pc = 0x06004000
        self.assertEqual(sh2_disasm.decode(0x4500, pc).text, "SHLL R5")
        self.assertEqual(sh2_disasm.decode(0x4510, pc).text, "DT R5")
        self.assertEqual(sh2_disasm.decode(0x4511, pc).text, "CMP/PZ R5")
        self.assertEqual(sh2_disasm.decode(0x4520, pc).text, "SHAL R5")
        self.assertEqual(sh2_disasm.decode(0x4508, pc).text, "SHLL2 R5")
        self.assertEqual(sh2_disasm.decode(0x0303, pc).text, "BSRF R3")
        self.assertEqual(sh2_disasm.decode(0x0323, pc).text, "BRAF R3")
        self.assertEqual(sh2_disasm.decode(0x430B, pc).text, "JSR @R3")
        self.assertEqual(sh2_disasm.decode(0x432B, pc).text, "JMP @R3")
        self.assertEqual(sh2_disasm.decode(0x4023, pc).control, "system")
        self.assertEqual(sh2_disasm.decode(0x4023, pc).text, "STC.L VBR,@-R15")
        self.assertEqual(sh2_disasm.decode(0x301C, pc).text, "ADD R1,R0")
        self.assertEqual(sh2_disasm.decode(0x3018, pc).text, "SUB R1,R0")
        self.assertEqual(sh2_disasm.decode(0x3210, pc).text, "CMP/EQ R1,R2")
        self.assertEqual(sh2_disasm.decode(0x612C, pc).text, "EXTU.B R2,R1")
        self.assertEqual(sh2_disasm.decode(0x7801, pc).text, "ADD #1,R8")
        self.assertEqual(sh2_disasm.decode(0x8900, pc).text, "BT 0x06004004")
        # Undefined / FPU encodings stay unknown
        self.assertFalse(sh2_disasm.decode(0xFFFF, pc).known)
        self.assertFalse(sh2_disasm.decode(0x400C, pc).known)
        self.assertFalse(sh2_disasm.decode(0x8A00, pc).known)

    def test_delay_slot_annotation(self) -> None:
        # RTS ; MOV #1,R0 ; NOP
        data = bytes.fromhex("000B E001 0009")
        insns = sh2_disasm.disassemble(data, 0x06004000)
        listing = sh2_disasm.format_listing(insns)
        lines = listing.splitlines()
        self.assertIn("RTS", lines[0])
        self.assertIn("delayed", lines[0])
        self.assertIn("delay slot", lines[1])
        self.assertIn("MOV #1,R0", lines[1])
        self.assertNotIn("delay slot", lines[2])

    def test_invalid_hex(self) -> None:
        with self.assertRaises(ValueError):
            sh2_disasm.disassemble(b"\x00\x09", 0x1000, start=0x1001)


class BlockDbTests(unittest.TestCase):
    def test_init_import_stats_list_status(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            db_path = root / "blocks.sqlite"
            log1 = root / "fallback.jsonl"
            records1 = [
                {"cpu": "master", "pc": "0x06004000", "hits": 10, "size": 16, "module": "0;1", "first_frame": 1, "last_frame": 58,
                 "edges": [{"to": "0x06004010", "kind": "fallthrough", "hits": 8}, {"to": "0x06004100", "kind": "call", "hits": 2}]},
                {"cpu": "sh2-master", "pc": 0x06004010, "hits": 8, "size": 8,
                 "edges": [{"to": "0x06004100", "kind": "branch", "hits": 8}]},
                {"cpu": "slave", "pc": "0x06008000", "hits": 3},
                {"cpu": "m68k", "pc": "0x00000400", "hits": 1},
            ]
            log1.write_text("\n".join(json.dumps(r) for r in records1) + "\n", encoding="utf-8")
            log2 = root / "fallback2.jsonl"
            log2.write_text(json.dumps({"cpu": "master", "pc": "0x06004000", "hits": 5, "first_frame": 0, "last_frame": 120}) + "\n", encoding="utf-8")

            self.assertEqual(blockdb.main(["--db", str(db_path), "init"]), 0)
            self.assertEqual(blockdb.main(["--db", str(db_path), "import-fallback", str(log1), "--quiet"]), 0)
            self.assertEqual(blockdb.main(["--db", str(db_path), "import-fallback", str(log2), "--quiet"]), 0)
            conn = blockdb.connect(db_path, create=False)
            try:
                stats = blockdb.collect_stats(conn)
                self.assertEqual(stats["total_blocks"], 4)
                self.assertEqual(stats["total_hits"], 27)
                self.assertEqual(stats["by_cpu"]["master"]["blocks"], 2)
                self.assertEqual(stats["by_cpu"]["master"]["hits"], 23)
                self.assertEqual(stats["by_cpu"]["slave"]["hits"], 3)
                self.assertEqual(stats["total_edges"], 3)
                self.assertEqual(stats["by_lift_status"]["pending"], 4)
                self.assertEqual(stats["edge_targets_without_block"], 1)  # 0x06004100
                self.assertEqual(len(stats["imports"]), 2)
                row = conn.execute("SELECT * FROM blocks WHERE cpu='master' AND pc=?", (0x06004000,)).fetchone()
                self.assertEqual(row["hits"], 15)
                self.assertEqual(row["first_frame"], 0)
                self.assertEqual(row["last_frame"], 120)
                self.assertEqual(row["module"], "0;1")
                self.assertEqual(row["size"], 16)
            finally:
                conn.close()

            self.assertEqual(blockdb.main(["--db", str(db_path), "set-status", "--cpu", "master", "--pc", "0x06004000", "--lift", "lifted", "--verify", "passed"]), 0)
            self.assertEqual(blockdb.main(["--db", str(db_path), "set-status", "--cpu", "master", "--pc", "0x06009999", "--size", "4"]), 0)
            conn = blockdb.connect(db_path, create=False)
            try:
                stats = blockdb.collect_stats(conn)
                self.assertEqual(stats["by_lift_status"]["lifted"], 1)
                self.assertEqual(stats["by_verify_status"]["passed"], 1)
                self.assertEqual(stats["verified_hits"], 15)
                self.assertAlmostEqual(stats["hit_coverage_verified_pct"], round(100 * 15 / 27, 2))
                self.assertEqual(stats["total_blocks"], 5)
            finally:
                conn.close()
            conn = blockdb.connect(db_path, create=False)
            try:
                markdown = blockdb.render_markdown(blockdb.collect_stats(conn))
                self.assertIn("# Recompilation block coverage", markdown)
            finally:
                conn.close()

    def test_bad_records_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            db_path = root / "b.sqlite"
            bad = root / "bad.jsonl"
            blockdb.main(["--db", str(db_path), "init"])
            for payload in (
                {"cpu": "master"},
                {"cpu": "master", "pc": "zzz"},
                {"cpu": "master", "pc": 1, "hits": -1},
                {"cpu": "master", "pc": 1, "edges": [{"to": 2, "kind": "weird"}]},
            ):
                bad.write_text(json.dumps(payload) + "\n", encoding="utf-8")
                conn = blockdb.connect(db_path, create=False)
                try:
                    with self.assertRaises(ValueError):
                        blockdb.import_fallback(conn, bad)
                finally:
                    conn.close()
            with self.assertRaises(blockdb.BlockDbError):
                blockdb.connect(root / "missing.sqlite", create=False)

    def test_parse_pc(self) -> None:
        self.assertEqual(blockdb.parse_pc("0x06004000"), 0x06004000)
        self.assertEqual(blockdb.parse_pc(96), 96)
        self.assertEqual(blockdb.parse_pc("0x18004000"), 0x18004000)  # cache-through bits preserved
        with self.assertRaises(ValueError):
            blockdb.parse_pc(-1)
        with self.assertRaises(ValueError):
            blockdb.parse_pc(True)


class VerifyTraceTests(unittest.TestCase):
    def _write(self, path: Path, records: list[dict]) -> None:
        path.write_text("\n".join(json.dumps(r) for r in records) + "\n", encoding="utf-8")

    def test_match_and_mismatch(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            rt = root / "rt.jsonl"
            orc = root / "oracle.jsonl"
            self._write(rt, [
                {"frame": 0, "hashes": {"master": "AB", "wram_h": 123}},
                {"frame": 1, "hashes": {"master": "cd", "wram_h": 124}},
            ])
            self._write(orc, [
                {"frame": 0, "hashes": {"master": "ab", "wram_h": "0x7b"}},
                {"frame": 1, "hashes": {"master": "cd", "wram_h": 124}},
            ])
            report = verify_trace.compare_checkpoints(verify_trace.load_checkpoints(rt), verify_trace.load_checkpoints(orc))
            self.assertTrue(report["ok"])
            self.assertEqual(report["frames_compared"], 2)
            self.assertEqual(report["fields_compared"], 4)
            self.assertEqual(verify_trace.main(["--runtime", str(rt), "--oracle", str(orc)]), 0)

            self._write(orc, [
                {"frame": 0, "hashes": {"master": "ab", "wram_h": 123}},
                {"frame": 1, "hashes": {"master": "ff", "wram_h": 124}},
                {"frame": 2, "hashes": {"master": "00", "wram_h": 0}},
            ])
            self.assertEqual(verify_trace.main(["--runtime", str(rt), "--oracle", str(orc)]), 1)
            report = verify_trace.compare_checkpoints(verify_trace.load_checkpoints(rt), verify_trace.load_checkpoints(orc))
            self.assertEqual(report["first_mismatch_frame"], 1)
            self.assertEqual(report["missing_in_runtime"], [2])
            self.assertEqual(verify_trace.main(["--runtime", str(rt), "--oracle", str(orc), "--field", "wram_h", "--allow-missing"]), 0)

    def test_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bad = root / "bad.jsonl"
            bad.write_text('{"frame": -1, "hashes": {}}\n', encoding="utf-8")
            with self.assertRaises(verify_trace.TraceError):
                verify_trace.load_checkpoints(bad)
            empty = root / "empty.jsonl"
            empty.write_text("\n", encoding="utf-8")
            with self.assertRaises(verify_trace.TraceError):
                verify_trace.load_checkpoints(empty)
            self.assertEqual(verify_trace.main(["--runtime", str(bad), "--oracle", str(bad)]), 2)


class CrossrefTests(unittest.TestCase):
    def test_matching(self) -> None:
        table = {
            "schema": "wach.stringtable/1",
            "locale": "pt-BR",
            "entries": [
                {"id": "evttk01.0000", "context": "evttk/EVTTK01", "ref_en": None},
                {"id": "evttk01.0001", "context": "evttk/EVTTK01", "ref_en": None},
                {"id": "mm01.0005", "context": "mm/MM01", "ref_en": "existing"},
                {"id": "ui.title", "context": "ui/title", "source_ref": {"file": "TITLE.PAC;1", "offset": 32}, "ref_en": None},
                {"id": "unmatched.9", "context": "misc/x", "ref_en": None},
            ],
        }
        corpus = [
            {"id": "evttk01.0000", "text": "By id"},
            {"context": "evttk/EVTTK01", "index": 1, "text": "By context index"},
            {"context": "mm/MM01", "index": 5, "text": "Existing ref"},
            {"file": "TITLE.PAC;1", "offset": 32, "text": "By source ref"},
            {"id": "extra.1", "text": "Unused"},
        ]
        result = crossref.match_corpus(table["entries"], corpus)
        self.assertEqual(result["matched"], 4)
        self.assertEqual(result["unmatched_entries"], 1)
        by_id = {m["id"]: m for m in result["matches"]}
        self.assertEqual(by_id["evttk01.0000"]["how"], "id")
        self.assertEqual(by_id["evttk01.0001"]["how"], "context+index")
        self.assertEqual(by_id["mm01.0005"]["how"], "context+index")
        self.assertTrue(by_id["mm01.0005"]["has_existing_ref_en"])
        self.assertEqual(by_id["ui.title"]["how"], "source_ref")
        self.assertEqual(result["unmatched_corpus_ids"], ["extra.1"])

    def test_cli_apply(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            table_path = root / "t.json"
            table_path.write_text(json.dumps({
                "schema": "wach.stringtable/1", "locale": "pt-BR",
                "entries": [{"id": "a.1", "context": "c/x", "ref_en": None}],
            }), encoding="utf-8")
            corpus = root / "c.jsonl"
            corpus.write_text(json.dumps({"id": "a.1", "text": "Hello"}) + "\n", encoding="utf-8")
            out = root / "t.withref.json"
            rc = crossref.main(["--table", str(table_path), "--fan-corpus", str(corpus), "--apply", "--apply-out", str(out), "--quiet"])
            self.assertEqual(rc, 0)
            updated = load_json(out)
            self.assertEqual(updated["entries"][0]["ref_en"], "Hello")
            self.assertIsNone(load_json(table_path)["entries"][0]["ref_en"])
            # refusing in-place overwrite
            rc = crossref.main(["--table", str(table_path), "--fan-corpus", str(corpus), "--apply", "--apply-out", str(table_path), "--quiet"])
            self.assertEqual(rc, 2)


if __name__ == "__main__":
    unittest.main()
