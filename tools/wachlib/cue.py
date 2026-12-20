"""CUE sheet parser (CDRWin format, enough for Saturn data + audio discs).

Reads FILE/TRACK/INDEX/PREGAP/POSTGAP and computes track frame counts.
Sector reading lives in wachlib.disc.BinCueDisc.
"""
from __future__ import annotations

import re
from dataclasses import dataclass, field
from pathlib import Path


class CueError(ValueError):
    """Raised for malformed or unsupported CUE sheets."""


_MSF_RE = re.compile(r"^(\d+):(\d{1,2}):(\d{1,2})$")


def msf_to_frames(text: str) -> int:
    m = _MSF_RE.match(text.strip())
    if not m:
        raise CueError(f"invalid MSF timestamp: {text!r}")
    mm, ss, ff = (int(g) for g in m.groups())
    if ss >= 60 or ff >= 75:
        raise CueError(f"MSF out of range: {text!r}")
    return (mm * 60 + ss) * 75 + ff


def frames_to_msf(frames: int) -> str:
    mm, rem = divmod(frames, 60 * 75)
    ss, ff = divmod(rem, 75)
    return f"{mm:02d}:{ss:02d}:{ff:02d}"


@dataclass
class Track:
    number: int
    mode: str
    file: str
    file_path: Path
    index00: int | None = None
    index01: int = 0
    pregap: int = 0          # explicit PREGAP command, if any
    postgap: int = 0
    title: str | None = None
    performer: str | None = None
    has_index01: bool = False

    @property
    def is_audio(self) -> bool:
        return self.mode.upper().startswith("AUDIO")

    @property
    def sector_size(self) -> int:
        m = re.match(r"^(?:MODE\d/)?(\d+)$", self.mode.upper())
        if m:
            return int(m.group(1))
        if self.mode.upper() == "AUDIO":
            return 2352
        raise CueError(f"unsupported track mode: {self.mode}")

    @property
    def data_start(self) -> int:
        """Frame offset inside the file where the track's INDEX 01 begins."""
        return self.index01

    @property
    def track_start(self) -> int:
        """First frame that belongs to this track (INDEX 00 if present, else INDEX 01)."""
        return self.index00 if self.index00 is not None else self.index01

    @property
    def effective_pregap(self) -> int:
        if self.index00 is not None and self.index01 >= self.index00:
            return self.index01 - self.index00
        return self.pregap

    def to_dict(self, *, include_file: bool = True) -> dict:
        d: dict = {"number": self.number, "mode": self.mode, "kind": "audio" if self.is_audio else "data"}
        if include_file:
            d["file"] = self.file
        d["index01"] = self.index01
        if self.index00 is not None:
            d["index00"] = self.index00
        if self.pregap:
            d["pregap_command"] = self.pregap
        if self.postgap:
            d["postgap"] = self.postgap
        return d


@dataclass
class CueSheet:
    path: Path
    tracks: list[Track] = field(default_factory=list)
    title: str | None = None
    performer: str | None = None

    @classmethod
    def parse(cls, cue_path: str | Path) -> "CueSheet":
        path = Path(cue_path)
        try:
            raw = path.read_bytes()
        except OSError as exc:
            raise CueError(f"cannot read CUE sheet {path}: {exc}") from exc
        text = _decode_cue(raw)
        base = path.parent
        sheet = cls(path=path)
        current_file: Path | None = None
        current_track: Track | None = None
        seen_index: set[int] = set()
        pending_pregap = 0
        pending_postgap = 0
        pending_title: str | None = None
        pending_performer: str | None = None

        for raw_line in text.splitlines():
            line = raw_line.strip()
            if not line:
                continue
            upper = line.upper()
            if upper.startswith("REM"):
                continue
            if upper.startswith("FILE"):
                m = re.match(r'^FILE\s+(?:"([^"]+)"|(\S+))\s+(\S+)\s*$', line, re.IGNORECASE)
                if not m:
                    raise CueError(f"malformed FILE line: {line!r}")
                name = m.group(1) or m.group(2)
                bin_type = m.group(3).upper()
                if bin_type not in ("BINARY", "MOTOROLA", "WAVE", "MP3", "AIFF"):
                    raise CueError(f"unsupported FILE type {bin_type!r} in {path.name}")
                current_file = (base / name) if not Path(name).is_absolute() else Path(name)
                current_track = None
                continue
            if upper.startswith("TRACK"):
                m = re.match(r"^TRACK\s+(\d{1,2})\s+(\S+)\s*$", line, re.IGNORECASE)
                if not m:
                    raise CueError(f"malformed TRACK line: {line!r}")
                if current_file is None:
                    raise CueError(f"TRACK before FILE in {path.name}")
                number = int(m.group(1))
                mode = m.group(2).upper()
                current_track = Track(
                    number=number,
                    mode=mode,
                    file=current_file.name,
                    file_path=current_file,
                    pregap=pending_pregap,
                    postgap=pending_postgap,
                    title=pending_title,
                    performer=pending_performer,
                )
                pending_pregap = 0
                pending_postgap = 0
                pending_title = None
                pending_performer = None
                sheet.tracks.append(current_track)
                seen_index = set()
                continue
            if upper.startswith("INDEX"):
                m = re.match(r"^INDEX\s+(\d{1,2})\s+(\d+:\d{1,2}:\d{1,2})\s*$", line, re.IGNORECASE)
                if not m:
                    raise CueError(f"malformed INDEX line: {line!r}")
                if current_track is None:
                    raise CueError(f"INDEX before TRACK in {path.name}")
                index_no = int(m.group(1))
                frames = msf_to_frames(m.group(2))
                if index_no in seen_index:
                    raise CueError(f"duplicate INDEX {index_no:02d} in track {current_track.number}")
                seen_index.add(index_no)
                if index_no == 0:
                    current_track.index00 = frames
                elif index_no == 1:
                    current_track.index01 = frames
                    current_track.has_index01 = True
                continue
            if upper.startswith("PREGAP"):
                parts = line.split()
                if len(parts) != 2:
                    raise CueError(f"malformed PREGAP line: {line!r}")
                frames = msf_to_frames(parts[1])
                if current_track is not None and not seen_index:
                    current_track.pregap = frames
                else:
                    pending_pregap = frames
                continue
            if upper.startswith("POSTGAP"):
                parts = line.split()
                if len(parts) != 2:
                    raise CueError(f"malformed POSTGAP line: {line!r}")
                frames = msf_to_frames(parts[1])
                if current_track is not None:
                    current_track.postgap = frames
                else:
                    pending_postgap = frames
                continue
            if upper.startswith("TITLE"):
                m = re.match(r'^TITLE\s+(?:"([^"]*)"|(\S+))\s*$', line, re.IGNORECASE)
                if m:
                    value = m.group(1) if m.group(1) is not None else m.group(2)
                    if current_track is not None:
                        current_track.title = value
                    else:
                        sheet.title = value
                continue
            if upper.startswith("PERFORMER"):
                m = re.match(r'^PERFORMER\s+(?:"([^"]*)"|(\S+))\s*$', line, re.IGNORECASE)
                if m:
                    value = m.group(1) if m.group(1) is not None else m.group(2)
                    if current_track is not None:
                        current_track.performer = value
                    else:
                        sheet.performer = value
                continue
            # CATALOG, FLAGS, ISRC, CDText commands (SONGWRITER, ARRANGER, ...) are ignored.

        if not sheet.tracks:
            raise CueError(f"no TRACK entries in {path.name}")
        numbers = [t.number for t in sheet.tracks]
        if len(set(numbers)) != len(numbers):
            raise CueError(f"duplicate track numbers in {path.name}")
        for track in sheet.tracks:
            if not track.has_index01:
                # INDEX 01 is required to locate where the track starts.
                raise CueError(f"track {track.number} has no INDEX 01 in {path.name}")
        return sheet

    def track(self, number: int) -> Track:
        for t in self.tracks:
            if t.number == number:
                return t
        raise CueError(f"track {number} not found in {self.path.name}")

    def data_track(self) -> Track:
        for t in self.tracks:
            if not t.is_audio:
                return t
        raise CueError(f"no data track in {self.path.name}")

    def audio_tracks(self) -> list[Track]:
        return [t for t in self.tracks if t.is_audio]

    def frames_in_track(self, track: Track) -> int:
        """Number of stored frames belonging to *track* inside its file."""
        try:
            file_bytes = track.file_path.stat().st_size
        except OSError as exc:
            raise CueError(f"missing track file {track.file_path}: {exc}") from exc
        sector = track.sector_size
        file_frames = file_bytes // sector
        start = track.track_start
        end: int | None = None
        for other in self.tracks:
            if other is track:
                continue
            if other.file_path == track.file_path and other.track_start > start:
                end = other.track_start if end is None else min(end, other.track_start)
        if end is None:
            end = file_frames
        return max(0, end - start)


def _decode_cue(raw: bytes) -> str:
    for encoding in ("utf-8-sig", "shift_jis", "cp1252"):
        try:
            return raw.decode(encoding)
        except UnicodeDecodeError:
            continue
    return raw.decode("latin-1", errors="replace")
