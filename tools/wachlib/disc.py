"""Unified read-only disc image access (CUE/BIN, CHD v5, raw ISO).

The data track is exposed as 2,048-byte user sectors starting at LBA 0, which is what
ISO9660 and the IP.BIN parser expect. Audio tracks are listed as metadata only here;
CD-DA handling belongs to the C++ runtime.
"""
from __future__ import annotations

import os
from dataclasses import dataclass
from pathlib import Path
from typing import Iterator

from .chd import Chd, ChdCodecUnavailable, ChdError
from .cue import CueError, CueSheet, Track
from .ipbin import IpBin, parse_ip_bin
from .iso9660 import Iso9660, IsoError, IsoRecord


class DiscError(RuntimeError):
    """Cannot open or read a disc image."""


@dataclass
class TrackInfo:
    number: int
    kind: str                 # "data" | "audio"
    mode: str                 # e.g. "MODE1/2352", "AUDIO", "MODE1_RAW"
    frames: int               # stored frames of this track (including any INDEX 00 pregap)
    pregap: int = 0           # INDEX 00 -> INDEX 01 gap in frames (0 if none)
    index01: int | None = None
    file: str | None = None

    def to_dict(self) -> dict:
        d: dict = {"number": self.number, "kind": self.kind, "mode": self.mode, "frames": self.frames, "pregap": self.pregap}
        if self.index01 is not None:
            d["index01"] = self.index01
        if self.file is not None:
            d["file"] = self.file
        return d


class DiscSource:
    """Base class for read-only disc sources."""

    kind = "generic"

    def __init__(self, path: str | os.PathLike[str]):
        self.path = Path(path)
        self._iso: Iso9660 | None = None
        self._ip: IpBin | None = None

    # -- lifecycle -----------------------------------------------------------------
    def close(self) -> None:  # pragma: no cover - overridden where needed
        pass

    def __enter__(self) -> "DiscSource":
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    # -- interface -----------------------------------------------------------------
    def tracks(self) -> list[TrackInfo]:  # pragma: no cover - abstract
        raise NotImplementedError

    def read_user_sector(self, lba: int) -> bytes:  # pragma: no cover - abstract
        raise NotImplementedError

    def data_sector_count(self) -> int:  # pragma: no cover - abstract
        """Number of addressable 2,048-byte user-data sectors in the data track."""
        raise NotImplementedError

    def is_audio_area_record(self, rec: IsoRecord) -> bool:
        """True for ISO9660 records that point past the data track (CDDA placeholders).

        Saturn discs sometimes carry dummy root entries such as ``CDDA1;1`` whose
        "extent" is an absolute disc LBA inside an audio track. They hold CD-DA
        audio, not ISO user data, so they must not be hashed or extracted as files.
        """
        if rec.is_dir or rec.size <= 0:
            return False
        return rec.lba >= self.data_sector_count()

    def track_files(self) -> list[Path]:
        """Files that make up the image on disk (for manifest hashing)."""
        return [self.path]

    def iter_file_chunks(self, lba: int, size: int, chunk_sectors: int = 64) -> Iterator[bytes]:
        """Yield the bytes of an extent in chunks. Default uses 2,048-byte sector reads."""
        remaining = size
        sector = lba
        buf = bytearray()
        flush_at = max(1, chunk_sectors) * 2048
        while remaining > 0:
            take = min(2048, remaining)
            data = self.read_user_sector(sector)
            if len(data) < take:
                raise DiscError(f"short read at LBA {sector}")
            buf += data[:take]
            remaining -= take
            sector += 1
            if len(buf) >= flush_at:
                yield bytes(buf)
                buf.clear()
        if buf:
            yield bytes(buf)

    # -- convenience ---------------------------------------------------------------
    @property
    def iso(self) -> Iso9660:
        if self._iso is None:
            try:
                self._iso = Iso9660(self.read_user_sector)
            except IsoError as exc:
                raise DiscError(str(exc)) from exc
        return self._iso

    @property
    def ip_bin(self) -> IpBin:
        if self._ip is None:
            try:
                self._ip = parse_ip_bin(self.read_user_sector(0))
            except ValueError as exc:
                raise DiscError(str(exc)) from exc
        return self._ip

    def list_files(self) -> list[IsoRecord]:
        return self.iso.list_files()

    def find(self, name: str) -> IsoRecord:
        return self.iso.find(name)

    def read_file(self, rec_or_name: IsoRecord | str) -> bytes:
        rec = self.iso.find(rec_or_name) if isinstance(rec_or_name, str) else rec_or_name
        return b"".join(self.iter_file_chunks(rec.lba, rec.size))

    def describe(self) -> dict:
        return {
            "kind": self.kind,
            "path": str(self.path),
            "tracks": [t.to_dict() for t in self.tracks()],
        }


class BinCueDisc(DiscSource):
    """CUE/BIN disc image. The data track is read directly from its track file."""

    kind = "cue/bin"

    def __init__(self, cue_path: str | os.PathLike[str]):
        super().__init__(cue_path)
        try:
            self.cue = CueSheet.parse(self.path)
        except CueError as exc:
            raise DiscError(str(exc)) from exc
        self.data_track: Track = self.cue.data_track()
        if not self.data_track.file_path.is_file():
            raise DiscError(f"track file not found: {self.data_track.file_path}")
        mode = self.data_track.mode.upper()
        if mode not in ("MODE1/2352", "MODE1/2048", "MODE2/2352"):
            raise DiscError(f"unsupported data track mode {mode}; expected MODE1/2352, MODE1/2048 or MODE2/2352")
        self._mode = mode
        try:
            self._fh = open(self.data_track.file_path, "rb")
        except OSError as exc:
            raise DiscError(f"cannot open {self.data_track.file_path}: {exc}") from exc

    def close(self) -> None:
        try:
            self._fh.close()
        except Exception:
            pass

    def tracks(self) -> list[TrackInfo]:
        infos: list[TrackInfo] = []
        for t in self.cue.tracks:
            infos.append(
                TrackInfo(
                    number=t.number,
                    kind="audio" if t.is_audio else "data",
                    mode=t.mode,
                    frames=self.cue.frames_in_track(t),
                    pregap=t.effective_pregap,
                    index01=t.index01,
                    file=t.file,
                )
            )
        return infos

    def track_files(self) -> list[Path]:
        seen: list[Path] = []
        for t in self.cue.tracks:
            if t.file_path not in seen:
                seen.append(t.file_path)
        return seen

    def data_sector_count(self) -> int:
        return self.cue.frames_in_track(self.data_track)

    def _read_at_frame(self, frame: int, byte_count: int) -> bytes:
        offset = (self.data_track.index01 + frame) * self.data_track.sector_size
        self._fh.seek(offset)
        return self._fh.read(byte_count)

    def read_user_sector(self, lba: int) -> bytes:
        if lba < 0:
            raise DiscError("negative LBA")
        if lba >= self.data_sector_count():
            raise DiscError(
                f"LBA {lba} is outside the data track (0..{self.data_sector_count() - 1}); "
                "audio-area records such as CDDA1;1 are not user data"
            )
        if self._mode == "MODE1/2048":
            data = self._read_at_frame(lba, 2048)
            if len(data) != 2048:
                raise DiscError(f"short read at LBA {lba}")
            return data
        raw = self._read_at_frame(lba, 2352)
        if len(raw) != 2352:
            raise DiscError(f"short read at LBA {lba}")
        if self._mode == "MODE1/2352":
            return raw[16:2064]
        # MODE2/2352: Form 1 user data starts at offset 24 (8-byte subheader), Form 2 at 24 as well
        return raw[24:24 + 2048]

    def iter_file_chunks(self, lba: int, size: int, chunk_sectors: int = 64) -> Iterator[bytes]:
        if size <= 0:
            return
        data_sectors = self.data_sector_count()
        if lba < 0 or lba >= data_sectors:
            raise DiscError(
                f"extent LBA {lba} is outside the data track (0..{data_sectors - 1}); "
                "audio-area records such as CDDA1;1 are not user data"
            )
        if self._mode == "MODE1/2048":
            remaining = size
            sector = lba
            while remaining > 0:
                n = min(max(1, chunk_sectors), (remaining + 2047) // 2048)
                take = min(remaining, n * 2048)
                data = self._read_at_frame(sector, n * 2048)
                if len(data) != n * 2048:
                    raise DiscError(f"short read at LBA {sector}")
                yield data[:take]
                remaining -= take
                sector += n
            return
        if self._mode == "MODE2/2352":
            yield from super().iter_file_chunks(lba, size, chunk_sectors)
            return
        # MODE1/2352: batch raw reads for speed, then strip headers.
        remaining = size
        sector = lba
        while remaining > 0:
            n = min(max(1, chunk_sectors), (remaining + 2047) // 2048)
            if sector + n > data_sectors:
                raise DiscError(f"extent at LBA {sector} runs past the end of the data track")
            raw = self._read_at_frame(sector, n * 2352)
            if len(raw) != n * 2352:
                raise DiscError(f"short read at LBA {sector}")
            take = min(remaining, n * 2048)
            out = bytearray(n * 2048)
            for i in range(n):
                out[i * 2048 : (i + 1) * 2048] = raw[i * 2352 + 16 : i * 2352 + 2064]
            yield bytes(out[:take])
            remaining -= take
            sector += n

    def describe(self) -> dict:
        d = super().describe()
        d["cue"] = {
            "file": self.path.name,
            "title": self.cue.title,
            "performer": self.cue.performer,
            "data_track": self.data_track.number,
            "data_mode": self.data_track.mode,
        }
        return d


class ChdDisc(DiscSource):
    """CHD v5 CD image. Exposes the MODE1 data track (Track 1) as user sectors."""

    kind = "chd"

    def __init__(self, chd_path: str | os.PathLike[str]):
        super().__init__(chd_path)
        try:
            self.chd = Chd(self.path)
        except (ChdError, OSError) as exc:
            raise DiscError(str(exc)) from exc
        self._chd_tracks = self.chd.tracks()
        if not self._chd_tracks:
            raise DiscError("CHD contains no CD track metadata (CHT2); is this a CD image?")
        first = self._chd_tracks[0]
        if first.get("track") != 1 or "MODE1" not in str(first.get("type", "")).upper():
            raise DiscError(
                "CHD Track 1 is not a MODE1 data track; only Saturn CD images with a data track 1 are supported"
            )
        if self.chd.unit_bytes != 2448 or self.chd.hunk_bytes % 2448 != 0:
            raise DiscError(
                f"unsupported CHD geometry (unit {self.chd.unit_bytes}, hunk {self.chd.hunk_bytes}); expected 2448-byte CD frames"
            )
        self._frames_per_hunk = self.chd.hunk_bytes // 2448
        if self._frames_per_hunk != 8:
            raise DiscError("only 8-frame CD hunks are supported by the fast path")
        self._data_frames = int(first.get("frames", 0))
        if self._data_frames <= 0:
            raise DiscError("CHD Track 1 metadata has no frame count")

    def close(self) -> None:
        self.chd.close()

    def data_sector_count(self) -> int:
        return self._data_frames

    def tracks(self) -> list[TrackInfo]:
        infos: list[TrackInfo] = []
        for t in self._chd_tracks:
            ttype = str(t.get("type", ""))
            infos.append(
                TrackInfo(
                    number=int(t.get("track", len(infos) + 1)),
                    kind="audio" if ttype.upper().startswith("AUDIO") else "data",
                    mode=ttype,
                    frames=int(t.get("frames", 0)),
                    pregap=int(t.get("pregap", 0)),
                )
            )
        return infos

    def read_user_sector(self, lba: int) -> bytes:
        if lba < 0 or lba >= self._data_frames:
            raise DiscError(
                f"LBA {lba} is outside the data track (0..{self._data_frames - 1}); "
                "audio-area records such as CDDA1;1 are not user data"
            )
        try:
            return self.chd.read_user_sector(lba)
        except ChdCodecUnavailable as exc:
            raise DiscError(str(exc)) from exc
        except ChdError as exc:
            raise DiscError(str(exc)) from exc

    def describe(self) -> dict:
        d = super().describe()
        d["chd"] = self.chd.info()
        return d


class RawIsoDisc(DiscSource):
    """Plain 2,048-byte-per-sector ISO image (no audio tracks, no subcode)."""

    kind = "raw-iso"

    def __init__(self, iso_path: str | os.PathLike[str]):
        super().__init__(iso_path)
        try:
            self._fh = open(self.path, "rb")
        except OSError as exc:
            raise DiscError(f"cannot open {self.path}: {exc}") from exc
        self._sectors = self.path.stat().st_size // 2048

    def close(self) -> None:
        try:
            self._fh.close()
        except Exception:
            pass

    def tracks(self) -> list[TrackInfo]:
        return [TrackInfo(number=1, kind="data", mode="MODE1/2048", frames=self._sectors, pregap=0)]

    def data_sector_count(self) -> int:
        return self._sectors

    def read_user_sector(self, lba: int) -> bytes:
        if lba < 0 or lba >= self._sectors:
            raise DiscError(f"LBA {lba} out of range (0..{self._sectors - 1})")
        self._fh.seek(lba * 2048)
        data = self._fh.read(2048)
        if len(data) != 2048:
            raise DiscError(f"short read at LBA {lba}")
        return data

    def iter_file_chunks(self, lba: int, size: int, chunk_sectors: int = 64) -> Iterator[bytes]:
        remaining = size
        sector = lba
        while remaining > 0:
            n = min(max(1, chunk_sectors), (remaining + 2047) // 2048)
            take = min(remaining, n * 2048)
            self._fh.seek(sector * 2048)
            data = self._fh.read(n * 2048)
            if len(data) < take:
                raise DiscError(f"short read at LBA {sector}")
            yield data[:take]
            remaining -= take
            sector += n


def open_disc(path: str | os.PathLike[str]) -> DiscSource:
    """Open a disc image by extension. A directory containing exactly one .cue is accepted."""
    p = Path(path)
    if not p.exists():
        raise DiscError(f"disc image not found: {p}")
    if p.is_dir():
        cues = sorted(p.glob("*.cue"))
        if len(cues) == 1:
            p = cues[0]
        else:
            raise DiscError(f"directory {p} contains {len(cues)} .cue files; pass the .cue file explicitly")
    suffix = p.suffix.lower()
    try:
        if suffix == ".cue":
            return BinCueDisc(p)
        if suffix == ".chd":
            return ChdDisc(p)
        if suffix == ".iso":
            return RawIsoDisc(p)
        if suffix == ".bin":
            raise DiscError("a raw .bin needs its .cue sheet for track layout; pass the .cue file instead")
        raise DiscError(f"unsupported disc image type {suffix!r}; supported: .cue (with .bin tracks), .chd, .iso")
    except DiscError:
        raise
    except (CueError, ChdError, OSError) as exc:
        raise DiscError(str(exc)) from exc
