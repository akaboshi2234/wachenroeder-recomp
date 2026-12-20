"""Sega Saturn IP.BIN (boot sector header) parser.

Layout follows the Saturn IP.BIN specification (see docs/credits.md; SaturnRecomp hardware notes):
0x00 hardware ID (16), 0x10 maker ID (16), 0x20 product number (10), 0x2A version (6),
0x30 release date (8), 0x38 device info (8), 0x40 area symbols (10), 0x50 peripherals (16),
0x60 game title (112), 0xE0 IP size (4), 0xE8 master stack (4), 0xEC slave stack (4),
0xF0 first-read address (4), 0xF4 first-read size (4).
"""
from __future__ import annotations

import hashlib
from dataclasses import dataclass, field
from pathlib import Path


def _text(raw: bytes, offset: int, length: int) -> str:
    chunk = raw[offset : offset + length]
    return chunk.split(b"\x00", 1)[0].decode("ascii", errors="replace").rstrip(" \t")


def _u32be(raw: bytes, offset: int) -> int:
    return int.from_bytes(raw[offset : offset + 4], "big")


@dataclass
class IpBin:
    raw: bytes
    hardware_id: str
    maker_id: str
    product_number: str
    version: str
    release_date: str
    device_info: str
    area_symbols: str
    peripherals: str
    title: str
    ip_size: int
    master_stack: int
    slave_stack: int
    first_read_address: int
    first_read_size: int
    sha256: str = field(default="")

    def __post_init__(self) -> None:
        if not self.sha256:
            self.sha256 = hashlib.sha256(self.raw).hexdigest()

    @property
    def looks_like_saturn(self) -> bool:
        return self.hardware_id.startswith("SEGA SEGASATURN")

    @property
    def first_read_size_effective(self) -> int | None:
        """IP.BIN 0xF4 == 0 means 'load the whole file' (size unknown from the header)."""
        return self.first_read_size if self.first_read_size != 0 else None

    def to_dict(self) -> dict:
        return {
            "hardware_id": self.hardware_id,
            "maker_id": self.maker_id,
            "product_number": self.product_number,
            "version": self.version,
            "release_date": self.release_date,
            "device_info": self.device_info,
            "area_symbols": self.area_symbols,
            "peripherals": self.peripherals,
            "title": self.title,
            "ip_size": self.ip_size,
            "master_stack": self.master_stack,
            "slave_stack": self.slave_stack,
            "first_read_address": self.first_read_address,
            "first_read_size": self.first_read_size,
            "first_read_size_note": "0 means the whole first-read file" if self.first_read_size == 0 else "",
            "sha256": self.sha256,
        }


def parse_ip_bin(sector0: bytes) -> IpBin:
    """Parse the 2048-byte user data of sector 0. Raises ValueError if truncated."""
    if len(sector0) < 0x100:
        raise ValueError("IP.BIN sector too short (need at least 256 bytes)")
    raw = bytes(sector0[:0x100])
    return IpBin(
        raw=raw,
        hardware_id=_text(raw, 0x00, 16),
        maker_id=_text(raw, 0x10, 16),
        product_number=_text(raw, 0x20, 10),
        version=_text(raw, 0x2A, 6),
        release_date=_text(raw, 0x30, 8),
        device_info=_text(raw, 0x38, 8),
        area_symbols=_text(raw, 0x40, 10),
        peripherals=_text(raw, 0x50, 16),
        title=_text(raw, 0x60, 112),
        ip_size=_u32be(raw, 0xE0),
        master_stack=_u32be(raw, 0xE8),
        slave_stack=_u32be(raw, 0xEC),
        first_read_address=_u32be(raw, 0xF0),
        first_read_size=_u32be(raw, 0xF4),
    )


def read_ip_bin(path: str | Path) -> IpBin:
    """Convenience: read a raw 2048-byte sector-0 file (or the first 256 bytes of one)."""
    data = Path(path).read_bytes()
    return parse_ip_bin(data)
