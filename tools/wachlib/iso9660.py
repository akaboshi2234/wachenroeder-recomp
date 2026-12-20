"""Minimal ISO9660 reader (Joliet-agnostic, primary volume descriptor only).

Works on top of a sector callback ``read_sector(lba) -> 2048 bytes`` so the same code
serves CUE/BIN, CHD and raw ISO sources.
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Callable

SECTOR_SIZE = 2048
_FLAG_DIR = 0x02
_FLAG_MULTI_EXTENT = 0x80


class IsoError(ValueError):
    """Raised for malformed or non-ISO9660 images."""


def _u32le(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset : offset + 4], "little")


def _decode_ascii(raw: bytes) -> str:
    return raw.decode("ascii", errors="replace").strip()


def _decode_date(raw: bytes) -> str:
    """Decode ISO9660 7-byte recording date to ISO-8601-ish text."""
    if len(raw) < 7:
        return ""
    year = raw[0] + 1900
    month, day, hour, minute, second = raw[1:6]
    offset = int.from_bytes(raw[6:7], "big", signed=True)  # 15-min intervals from GMT
    return f"{year:04d}-{month:02d}-{day:02d}T{hour:02d}:{minute:02d}:{second:02d} (UTC{offset * 15:+d}m)"


@dataclass
class IsoRecord:
    name: str                 # raw identifier, e.g. "EVTTK01.PAC;1"
    display_name: str         # identifier without ";1"
    lba: int
    size: int
    flags: int
    recording_date: bytes
    is_dir: bool = False

    def to_dict(self) -> dict:
        return {
            "name": self.name,
            "display_name": self.display_name,
            "lba": self.lba,
            "size": self.size,
            "flags": self.flags,
            "is_dir": self.is_dir,
            "recording_date": _decode_date(self.recording_date),
        }


def _parse_record(rec: bytes) -> IsoRecord:
    name_len = rec[32]
    raw_name = rec[33 : 33 + name_len]
    name = raw_name.decode("ascii", errors="replace")
    flags = rec[25]
    display = name
    if ";" in display:
        display = display.split(";", 1)[0]
    if display.endswith("."):
        display = display[:-1]
    return IsoRecord(
        name=name,
        display_name=display,
        lba=_u32le(rec, 2),
        size=_u32le(rec, 10),
        flags=flags,
        recording_date=bytes(rec[18:25]),
        is_dir=bool(flags & _FLAG_DIR),
    )


@dataclass
class VolumeDescriptor:
    descriptor_type: int
    system_id: str
    volume_id: str
    volume_space_size: int
    logical_block_size: int
    root_record: IsoRecord
    publisher: str
    creation_date: str
    modification_date: str
    raw: bytes

    def to_dict(self) -> dict:
        return {
            "system_id": self.system_id,
            "volume_id": self.volume_id,
            "volume_space_size": self.volume_space_size,
            "logical_block_size": self.logical_block_size,
            "root_record": self.root_record.to_dict(),
            "publisher": self.publisher,
            "creation_date": self.creation_date,
            "modification_date": self.modification_date,
        }


def _parse_pvd(sector: bytes) -> VolumeDescriptor:
    if len(sector) < SECTOR_SIZE:
        raise IsoError("PVD sector too short")
    if sector[0] != 1 or sector[1:6] != b"CD001":
        raise IsoError("sector 16 is not a primary volume descriptor (CD001)")
    if sector[6] != 1:
        raise IsoError(f"unsupported ISO9660 version {sector[6]}")
    root = _parse_record(sector[156:156 + 34])
    return VolumeDescriptor(
        descriptor_type=sector[0],
        system_id=_decode_ascii(sector[8:40]),
        volume_id=_decode_ascii(sector[40:72]),
        volume_space_size=_u32le(sector, 80),
        logical_block_size=int.from_bytes(sector[128:130], "little"),
        root_record=root,
        publisher=_decode_ascii(sector[318:446]),
        creation_date=sector[813:830].decode("ascii", errors="replace").rstrip("\x00 "),
        modification_date=sector[830:847].decode("ascii", errors="replace").rstrip("\x00 "),
        raw=bytes(sector),
    )


class Iso9660:
    """ISO9660 reader bound to a 2048-byte user-sector callback."""

    def __init__(self, read_sector: Callable[[int], bytes]):
        self._read_sector = read_sector
        pvd_sector = read_sector(16)
        self.volume = _parse_pvd(pvd_sector)
        if self.volume.logical_block_size != SECTOR_SIZE:
            raise IsoError(f"unsupported logical block size {self.volume.logical_block_size}")

    def _read_extent(self, lba: int, size: int) -> bytes:
        if size < 0:
            raise IsoError("negative extent size")
        parts: list[bytes] = []
        remaining = size
        sector = lba
        while remaining > 0:
            chunk = self._read_sector(sector)
            if len(chunk) != SECTOR_SIZE:
                raise IsoError(f"short sector read at LBA {sector}")
            take = min(SECTOR_SIZE, remaining)
            parts.append(chunk[:take])
            remaining -= take
            sector += 1
        return b"".join(parts)

    def _iter_directory(self, lba: int, size: int):
        data = self._read_extent(lba, size)
        pos = 0
        while pos < len(data):
            rec_len = data[pos]
            if rec_len == 0:
                # Advance to the next logical sector boundary.
                pos = ((pos // SECTOR_SIZE) + 1) * SECTOR_SIZE
                continue
            if pos + rec_len > len(data):
                break
            rec = data[pos : pos + rec_len]
            pos += rec_len
            if rec_len < 34:
                continue
            name_len = rec[32]
            raw_name = rec[33 : 33 + name_len]
            if raw_name in (b"\x00", b"\x01"):
                continue
            yield _parse_record(rec)

    def list_root(self) -> list[IsoRecord]:
        root = self.volume.root_record
        return list(self._iter_directory(root.lba, root.size))

    def list_files(self) -> list[IsoRecord]:
        return [r for r in self.list_root() if not r.is_dir]

    def find(self, name: str) -> IsoRecord:
        """Find a file by display name ('EVTTK01.PAC'), raw name ('EVTTK01.PAC;1') or case-insensitive."""
        wanted_raw = name
        wanted_display = name.split(";", 1)[0]
        for rec in self.list_root():
            if rec.name == wanted_raw or rec.display_name == wanted_display:
                return rec
        lowered = name.lower()
        for rec in self.list_root():
            if rec.name.lower() == lowered or rec.display_name.lower() == lowered:
                return rec
        raise IsoError(f"file not found: {name}")

    def read_file(self, rec: IsoRecord | str) -> bytes:
        if isinstance(rec, str):
            rec = self.find(rec)
        if rec.is_dir:
            raise IsoError(f"{rec.name} is a directory")
        return self._read_extent(rec.lba, rec.size)
