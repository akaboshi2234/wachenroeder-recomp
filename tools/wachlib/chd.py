"""Pure-Python CHD v5 reader for CD images (MODE1_RAW / AUDIO tracks).

Implements the parts of the CHD v5 format needed by the disc tools:

* header, metadata chain (CHT2 track records);
* compressed hunk map (canonical Huffman with RLE) and hunk lookup;
* CD codecs ``cdlz`` (LZMA), ``cdzl`` (raw deflate) and ``cdfl`` (FLAC, decoded through an
  optional external ``ffmpeg`` binary).

Scope and limitations (documented, intentional):

* Only user data is exposed for the data track: each 2,448-byte logical frame is
  2,352 bytes of MODE1 sector data + 96 bytes of subcode. ``read_user_sector(lba)`` returns
  bytes 16..2064 of the 2,352-byte sector.
* ECC bytes and the 96-byte subcode channels are NOT regenerated (the frame slots for
  subcode are zero-filled by the ``cd*`` codecs here).
* Parent CHDs (delta files) are not supported.
* CHD is a compressed container for a disc the user already owns; this module never
  bundles disc data.

References: MAME ``chd.cpp`` / ``chdcodec.cpp`` / ``huffman.cpp`` (BSD-3-Clause) and libchdr.
"""
from __future__ import annotations

import lzma
import os
import struct
import subprocess
import tempfile
import zlib
from collections import OrderedDict
from pathlib import Path

from .util import find_ffmpeg

CD_FRAME_SIZE = 2448
CD_SECTOR_DATA = 2352
CD_SUBCODE_SIZE = 96
CD_MAX_HUNK_FRAMES = 8

_HUNK_TYPE_COMPRESSED = (0, 1, 2, 3)
_HUNK_TYPE_NONE = 4
_HUNK_TYPE_SELF = 5
_HUNK_TYPE_PARENT = 6
_HUNK_TYPE_SELF0 = 9
_HUNK_TYPE_SELF1 = 10
_HUNK_TYPE_PARENT_SELF = 11
_HUNK_TYPE_PARENT0 = 12
_HUNK_TYPE_PARENT1 = 13


class ChdError(ValueError):
    """Malformed or unsupported CHD file."""


class ChdCodecUnavailable(ChdError):
    """A codec required for a hunk is not available in this environment."""


class _BitReader:
    """MSB-first bit reader matching MAME's bitstream_in."""

    __slots__ = ("data", "bitpos", "overflow")

    def __init__(self, data: bytes):
        self.data = data
        self.bitpos = 0
        self.overflow = False

    def read(self, count: int) -> int:
        value = 0
        data = self.data
        n = len(data)
        for _ in range(count):
            byte_index = self.bitpos >> 3
            if byte_index >= n:
                self.overflow = True
                bit = 0
            else:
                bit = (data[byte_index] >> (7 - (self.bitpos & 7))) & 1
            value = (value << 1) | bit
            self.bitpos += 1
        return value

    def peek_bit(self, ahead: int) -> int:
        pos = self.bitpos + ahead
        byte_index = pos >> 3
        if byte_index >= len(self.data):
            return 0
        return (self.data[byte_index] >> (7 - (pos & 7))) & 1


class _Huffman:
    """Canonical Huffman decoder with MAME's import_tree_rle bitstream format."""

    def __init__(self, numcodes: int, maxbits: int):
        self.numcodes = numcodes
        self.maxbits = maxbits
        self.numbits = [0] * numcodes
        self.bits = [0] * numcodes
        self.lookup: list[tuple[int, int]] = [(0, 0)] * (1 << maxbits)

    def import_tree_rle(self, br: _BitReader) -> None:
        numbits = 5 if self.maxbits >= 16 else (4 if self.maxbits >= 8 else 3)
        cur = 0
        while cur < self.numcodes:
            nodebits = br.read(numbits)
            if nodebits != 1:
                self.numbits[cur] = nodebits
                cur += 1
                continue
            nodebits = br.read(numbits)
            if nodebits == 1:
                self.numbits[cur] = nodebits
                cur += 1
            else:
                rep = br.read(numbits) + 3
                for _ in range(rep):
                    if cur >= self.numcodes:
                        break
                    self.numbits[cur] = nodebits
                    cur += 1
        if br.overflow:
            raise ChdError("truncated CHD hunk map (Huffman tree)")
        self._assign_canonical()
        self._build_lookup()

    def _assign_canonical(self) -> None:
        bithisto = [0] * 33
        for n in self.numbits:
            if n > 0:
                if n > 32:
                    raise ChdError("invalid Huffman code length in CHD map")
                bithisto[n] += 1
        curstart = 0
        for codelen in range(32, 0, -1):
            nextstart = (curstart + bithisto[codelen]) >> 1
            if codelen != 1 and nextstart * 2 != (curstart + bithisto[codelen]):
                raise ChdError("inconsistent Huffman code lengths in CHD map")
            bithisto[codelen] = curstart
            curstart = nextstart
        for i in range(self.numcodes):
            n = self.numbits[i]
            if n > 0:
                self.bits[i] = bithisto[n]
                bithisto[n] += 1

    def _build_lookup(self) -> None:
        for code in range(self.numcodes):
            n = self.numbits[code]
            if n <= 0:
                continue
            shift = self.maxbits - n
            start = self.bits[code] << shift
            end = ((self.bits[code] + 1) << shift) - 1
            for idx in range(start, min(end, len(self.lookup) - 1) + 1):
                self.lookup[idx] = (code, n)

    def decode(self, br: _BitReader) -> int:
        peek = 0
        for i in range(self.maxbits):
            peek = (peek << 1) | br.peek_bit(i)
        code, nbits = self.lookup[peek]
        if nbits == 0:
            raise ChdError("invalid Huffman code in CHD hunk map")
        br.read(nbits)
        return code


def _u48be(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset : offset + 6], "big")


def make_flac_stream(flac_frames: bytes, total_samples: int, *, blocksize: int = 2352,
                     rate: int = 44100, channels: int = 2, bps: int = 16) -> bytes:
    """Wrap a raw sequence of FLAC frames in a minimal native-FLAC stream header."""
    streaminfo = bytearray()
    streaminfo += struct.pack(">HH", blocksize, blocksize)
    streaminfo += b"\x00\x00\x00" + b"\x00\x00\x00"  # min/max frame size: unknown
    bits = (rate << 44) | ((channels - 1) << 41) | ((bps - 1) << 36) | total_samples
    streaminfo += bits.to_bytes(8, "big")
    streaminfo += b"\x00" * 16  # MD5 unknown
    return b"fLaC" + bytes([0x80]) + len(streaminfo).to_bytes(3, "big") + bytes(streaminfo) + flac_frames


def _decode_flac_with_ffmpeg(ffmpeg: str, flac_frames: bytes, total_samples: int) -> bytes:
    stream = make_flac_stream(flac_frames, total_samples)
    with tempfile.TemporaryDirectory(prefix="wachflac_") as tmp:
        in_path = os.path.join(tmp, "h.flac")
        out_path = os.path.join(tmp, "h.raw")
        with open(in_path, "wb") as fh:
            fh.write(stream)
        proc = subprocess.run(
            [ffmpeg, "-v", "error", "-y", "-i", in_path, "-f", "s16le", "-ac", "2", "-ar", "44100", out_path],
            capture_output=True,
        )
        if proc.returncode != 0:
            message = proc.stderr.decode("utf-8", errors="replace").strip()
            raise ChdError(f"ffmpeg failed to decode cdfl hunk: {message or 'unknown error'}")
        with open(out_path, "rb") as fh:
            return fh.read()


class Chd:
    """Read-only CHD v5 CD image reader."""

    def __init__(self, path: str | os.PathLike[str]):
        self.path = Path(path)
        try:
            self._fh = open(self.path, "rb")
        except OSError as exc:
            raise ChdError(f"cannot open CHD {self.path}: {exc}") from exc
        self._cache: "OrderedDict[int, bytes]" = OrderedDict()
        self._cache_limit = 12
        self._metadata: list[dict] = []
        try:
            self._parse_header()
            self._parse_metadata()
            self._entries = self._load_map()
        except Exception:
            self._fh.close()
            raise

    # -- context manager / cleanup ------------------------------------------------
    def close(self) -> None:
        self._cache.clear()
        try:
            self._fh.close()
        except Exception:
            pass

    def __enter__(self) -> "Chd":
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    # -- header / metadata / map ---------------------------------------------------
    def _parse_header(self) -> None:
        self._fh.seek(0)
        header = self._fh.read(124)
        if len(header) < 124 or header[:8] != b"MComprHD":
            raise ChdError(f"{self.path.name} is not a CHD file (bad magic)")
        self.header_length, self.version = struct.unpack(">II", header[8:16])
        if self.version != 5:
            raise ChdError(f"unsupported CHD version {self.version} (only v5 is supported)")
        self.compression: list[bytes] = [header[16 + 4 * i : 20 + 4 * i] for i in range(4)]
        self.logical_bytes, self.map_offset, self.meta_offset = struct.unpack(">QQQ", header[32:56])
        self.hunk_bytes, self.unit_bytes = struct.unpack(">II", header[56:64])
        self.raw_sha1 = header[64:84].hex()
        self.sha1 = header[84:104].hex()
        self.parent_sha1 = header[104:124].hex()
        if self.hunk_bytes == 0 or self.unit_bytes == 0:
            raise ChdError("invalid CHD header: zero hunk/unit size")
        self.hunk_count = (self.logical_bytes + self.hunk_bytes - 1) // self.hunk_bytes

    def _parse_metadata(self) -> None:
        offset = self.meta_offset
        seen: set[int] = set()
        while offset and len(self._metadata) < 256:
            if offset in seen:
                raise ChdError("metadata chain loop in CHD")
            seen.add(offset)
            self._fh.seek(offset)
            head = self._fh.read(16)
            if len(head) < 16:
                raise ChdError("truncated CHD metadata entry")
            tag = head[:4]
            flags = head[4]
            length = int.from_bytes(head[5:8], "big")
            next_offset = struct.unpack(">Q", head[8:16])[0]
            data = self._fh.read(length)
            if len(data) < length:
                raise ChdError("truncated CHD metadata payload")
            self._metadata.append({"tag": tag, "flags": flags, "data": data})
            offset = next_offset

    def _load_map(self) -> list[tuple[int, int, int, int]]:
        fh = self._fh
        fh.seek(self.map_offset)
        raw = fh.read(16)
        if len(raw) < 16:
            raise ChdError("truncated CHD hunk map header")
        map_bytes = struct.unpack(">I", raw[0:4])[0]
        first_offset = _u48be(raw, 4)
        length_bits, self_bits, parent_bits = raw[12], raw[13], raw[14]
        compressed = fh.read(map_bytes)
        if len(compressed) < map_bytes:
            raise ChdError("truncated CHD hunk map")
        br = _BitReader(compressed)
        huff = _Huffman(16, 8)
        huff.import_tree_rle(br)
        comps: list[int] = []
        lastcomp = 0
        repeat = 0
        for _ in range(self.hunk_count):
            if repeat > 0:
                comps.append(lastcomp)
                repeat -= 1
                continue
            value = huff.decode(br)
            if value == 7:  # RLE_SMALL
                comps.append(lastcomp)
                repeat = 2 + huff.decode(br)
            elif value == 8:  # RLE_LARGE
                comps.append(lastcomp)
                repeat = 2 + 16 + (huff.decode(br) << 4) + huff.decode(br)
            else:
                comps.append(value)
                lastcomp = value
        if br.overflow:
            raise ChdError("truncated CHD hunk map (hunk types)")

        entries: list[tuple[int, int, int, int]] = []
        cur_offset = first_offset
        last_self = 0
        last_parent = 0
        hb = self.hunk_bytes
        ub = self.unit_bytes
        for h in range(self.hunk_count):
            kind = comps[h]
            offset = cur_offset
            length = 0
            crc = 0
            if kind in _HUNK_TYPE_COMPRESSED:
                length = br.read(length_bits)
                cur_offset += length
                crc = br.read(16)
            elif kind == _HUNK_TYPE_NONE:
                length = hb
                cur_offset += length
                crc = br.read(16)
            elif kind == _HUNK_TYPE_SELF:
                last_self = offset = br.read(self_bits)
            elif kind == _HUNK_TYPE_PARENT:
                if not self.parent_sha1.strip("0"):
                    raise ChdError("CHD requires a parent image (unsupported)")
                offset = br.read(parent_bits)
                last_parent = offset
            elif kind == _HUNK_TYPE_SELF0:
                offset = last_self
                kind = _HUNK_TYPE_SELF
            elif kind == _HUNK_TYPE_SELF1:
                last_self += 1
                offset = last_self
                kind = _HUNK_TYPE_SELF
            elif kind == _HUNK_TYPE_PARENT_SELF:
                offset = last_parent = (h * hb) // ub
                kind = _HUNK_TYPE_PARENT
            elif kind == _HUNK_TYPE_PARENT0:
                offset = last_parent
                kind = _HUNK_TYPE_PARENT
            elif kind == _HUNK_TYPE_PARENT1:
                last_parent += hb // ub
                offset = last_parent
                kind = _HUNK_TYPE_PARENT
            else:
                raise ChdError(f"unknown CHD hunk type {kind} at hunk {h}")
            entries.append((kind, length, offset, crc))
        if br.overflow:
            raise ChdError("truncated CHD hunk map (hunk entries)")
        return entries

    # -- public info -----------------------------------------------------------------
    def metadata(self) -> list[dict]:
        return [
            {
                "tag": m["tag"].decode("ascii", errors="replace"),
                "flags": m["flags"],
                "length": len(m["data"]),
                "text": m["data"].rstrip(b"\x00").decode("utf-8", errors="replace")
                if m["tag"] == b"CHT2" or m["tag"] == b"CHTR" else "",
            }
            for m in self._metadata
        ]

    def tracks(self) -> list[dict]:
        """Parse CHT2 track records into dicts with lower-case keys."""
        result: list[dict] = []
        numeric = {"track", "frames", "pregap", "postgap", "subframes"}
        for meta in self._metadata:
            if meta["tag"] != b"CHT2":
                continue
            text = meta["data"].rstrip(b"\x00").decode("ascii", errors="replace")
            record: dict = {}
            for token in text.split():
                if ":" not in token:
                    continue
                key, value = token.split(":", 1)
                key = key.lower()
                if key in numeric:
                    try:
                        record[key] = int(value)
                    except ValueError:
                        record[key] = value
                else:
                    record[key] = value
            result.append(record)
        return result

    def info(self) -> dict:
        return {
            "format": "CHD v5",
            "version": self.version,
            "compression": [c.decode("ascii", errors="replace") if c.strip(b"\x00") else "" for c in self.compression],
            "logical_bytes": self.logical_bytes,
            "hunk_bytes": self.hunk_bytes,
            "unit_bytes": self.unit_bytes,
            "hunk_count": self.hunk_count,
            "raw_sha1": self.raw_sha1,
            "sha1": self.sha1,
            "parent_sha1": self.parent_sha1,
            "metadata": self.metadata(),
            "tracks": self.tracks(),
        }

    # -- hunk decoding ---------------------------------------------------------------
    def _get_hunk_entry(self, index: int, depth: int = 0) -> bytes:
        if index < 0 or index >= self.hunk_count:
            raise ChdError(f"hunk index {index} out of range")
        if index in self._cache:
            self._cache.move_to_end(index)
            return self._cache[index]
        kind, length, offset, crc = self._entries[index]
        if kind == _HUNK_TYPE_SELF:
            # SELF offsets are hunk indices (matching libchdr/MAME) and must point backwards.
            if offset >= index:
                raise ChdError(f"CHD hunk {index} has an invalid self-reference to hunk {offset}")
            if depth > 8:
                raise ChdError("CHD self-reference loop")
            data = self._get_hunk_entry(offset, depth + 1)
        elif kind == _HUNK_TYPE_PARENT:
            raise ChdError("CHD parent hunks are not supported")
        elif kind == _HUNK_TYPE_NONE:
            self._fh.seek(offset)
            raw = self._fh.read(length)
            if len(raw) != length:
                raise ChdError(f"truncated raw hunk {index}")
            if length < self.hunk_bytes:
                raw = raw + bytes(self.hunk_bytes - length)
            data = raw[: self.hunk_bytes]
        else:
            codec = self.compression[kind]
            self._fh.seek(offset)
            raw = self._fh.read(length)
            if len(raw) != length:
                raise ChdError(f"truncated compressed hunk {index}")
            if codec == b"cdlz":
                data = self._decode_cdlz(raw, self.hunk_bytes)
            elif codec == b"cdzl":
                data = self._decode_cdzl(raw, self.hunk_bytes)
            elif codec == b"cdfl":
                data = self._decode_cdfl(raw, self.hunk_bytes)
            else:
                name = codec.decode("ascii", errors="replace").strip("\x00") or "none"
                raise ChdCodecUnavailable(f"unsupported CHD codec {name!r} (hunk {index})")
        self._cache[index] = data
        if len(self._cache) > self._cache_limit:
            self._cache.popitem(last=False)
        return data

    # -- CD codecs -------------------------------------------------------------------
    @staticmethod
    def _lzma_raw_decode(src: bytes, destlen: int) -> bytes:
        props = [{"id": lzma.FILTER_LZMA1, "lc": 3, "lp": 0, "pb": 2, "dict_size": 32768}]
        dec = lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=props)
        try:
            out = dec.decompress(src, destlen)
        except lzma.LZMAError as exc:
            raise ChdError(f"LZMA decode failed in CHD hunk: {exc}") from exc
        if len(out) != destlen:
            raise ChdError(f"LZMA decode produced {len(out)} bytes, expected {destlen}")
        return out

    @staticmethod
    def _assemble_frames(base: bytes, subcode: bytes | None, frames: int) -> bytes:
        buf = bytearray(frames * CD_FRAME_SIZE)
        need_sub = frames * CD_SUBCODE_SIZE
        sub = subcode if subcode and len(subcode) >= need_sub else bytes(need_sub)
        for i in range(frames):
            buf[i * CD_FRAME_SIZE : i * CD_FRAME_SIZE + CD_SECTOR_DATA] = base[
                i * CD_SECTOR_DATA : (i + 1) * CD_SECTOR_DATA
            ]
            buf[i * CD_FRAME_SIZE + CD_SECTOR_DATA : (i + 1) * CD_FRAME_SIZE] = sub[
                i * CD_SUBCODE_SIZE : (i + 1) * CD_SUBCODE_SIZE
            ]
        return bytes(buf)

    def _decode_cdlz(self, src: bytes, destlen: int) -> bytes:
        if destlen % CD_FRAME_SIZE != 0:
            raise ChdError(f"cdlz hunk size {destlen} is not a multiple of {CD_FRAME_SIZE}")
        frames = destlen // CD_FRAME_SIZE
        if frames > CD_MAX_HUNK_FRAMES:
            raise ChdError(f"cdlz hunk has too many frames ({frames})")
        complen_bytes = 2 if destlen < 65536 else 3
        ecc_bytes = (frames + 7) // 8
        header_len = ecc_bytes + complen_bytes
        if len(src) < header_len:
            raise ChdError("truncated cdlz hunk header")
        base_len = int.from_bytes(src[ecc_bytes : ecc_bytes + complen_bytes], "big")
        if header_len + base_len > len(src):
            raise ChdError("truncated cdlz hunk payload")
        base = self._lzma_raw_decode(src[header_len : header_len + base_len], frames * CD_SECTOR_DATA)
        try:
            sub = zlib.decompress(src[header_len + base_len :], -15)
        except zlib.error:
            sub = None
        return self._assemble_frames(base, sub, frames)

    def _decode_cdzl(self, src: bytes, destlen: int) -> bytes:
        if destlen % CD_FRAME_SIZE != 0:
            raise ChdError(f"cdzl hunk size {destlen} is not a multiple of {CD_FRAME_SIZE}")
        frames = destlen // CD_FRAME_SIZE
        if frames > CD_MAX_HUNK_FRAMES:
            raise ChdError(f"cdzl hunk has too many frames ({frames})")
        complen_bytes = 2
        ecc_bytes = (frames + 7) // 8
        header_len = ecc_bytes + complen_bytes
        if len(src) < header_len:
            raise ChdError("truncated cdzl hunk header")
        base_len = int.from_bytes(src[ecc_bytes : ecc_bytes + complen_bytes], "big")
        if header_len + base_len > len(src):
            raise ChdError("truncated cdzl hunk payload")
        try:
            base = zlib.decompress(src[header_len : header_len + base_len], -15)
        except zlib.error as exc:
            raise ChdError(f"zlib base decode failed in CHD hunk: {exc}") from exc
        if len(base) != frames * CD_SECTOR_DATA:
            raise ChdError(f"zlib base decode produced {len(base)} bytes, expected {frames * CD_SECTOR_DATA}")
        try:
            sub = zlib.decompress(src[header_len + base_len :], -15)
        except zlib.error:
            sub = None
        return self._assemble_frames(base, sub, frames)

    def _decode_cdfl(self, src: bytes, destlen: int) -> bytes:
        if destlen % CD_FRAME_SIZE != 0:
            raise ChdError(f"cdfl hunk size {destlen} is not a multiple of {CD_FRAME_SIZE}")
        frames = destlen // CD_FRAME_SIZE
        ffmpeg = find_ffmpeg()
        if not ffmpeg:
            raise ChdCodecUnavailable(
                "CHD uses a FLAC-compressed (cdfl) hunk and no ffmpeg binary was found. "
                "Install ffmpeg, set WACH_FFMPEG=/path/to/ffmpeg, or `pip install imageio-ffmpeg`."
            )
        total_samples = frames * CD_SECTOR_DATA // 4
        raw = _decode_flac_with_ffmpeg(ffmpeg, src, total_samples)
        if len(raw) != frames * CD_SECTOR_DATA:
            raise ChdError(f"ffmpeg decoded {len(raw)} bytes from cdfl hunk, expected {frames * CD_SECTOR_DATA}")
        # FLAC stores the 16-bit CD words byte-swapped relative to the big-endian CD frame data.
        base = bytearray(raw)
        base[0::2], base[1::2] = raw[1::2], raw[0::2]
        return self._assemble_frames(bytes(base), None, frames)

    # -- public logical access -------------------------------------------------------
    def read_hunk(self, index: int) -> bytes:
        return self._get_hunk_entry(index)

    def read_frame(self, frame_index: int) -> bytes:
        """Return one 2,448-byte logical CD frame (2,352 sector bytes + 96 subcode bytes)."""
        if frame_index < 0:
            raise ChdError("negative frame index")
        hunk = frame_index // CD_MAX_HUNK_FRAMES
        slot = frame_index % CD_MAX_HUNK_FRAMES
        if hunk >= self.hunk_count:
            raise ChdError(f"frame {frame_index} is past the end of the CHD")
        data = self._get_hunk_entry(hunk)
        start = slot * CD_FRAME_SIZE
        return data[start : start + CD_FRAME_SIZE]

    def read_user_sector(self, lba: int) -> bytes:
        """Return the 2,048-byte user data of MODE1 data-track sector *lba*."""
        frame = self.read_frame(lba)
        return frame[16 : 16 + 2048]

    def read_bytes(self, offset: int, length: int) -> bytes:
        """Read from the logical (unframed) byte space. Rarely needed; CD tools use read_frame."""
        if offset < 0 or length < 0:
            raise ChdError("negative read range")
        out = bytearray()
        while length > 0:
            hunk = offset // self.hunk_bytes
            within = offset % self.hunk_bytes
            take = min(length, self.hunk_bytes - within)
            data = self._get_hunk_entry(hunk)
            out += data[within : within + take]
            offset += take
            length -= take
        return bytes(out)
