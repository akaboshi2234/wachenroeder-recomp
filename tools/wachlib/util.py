"""Small shared helpers (paths, JSON, hashing, console encoding)."""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import sys
from pathlib import Path
from typing import Any


def setup_stdout() -> None:
    """Force UTF-8 console output so diacritics and CJK survive Windows code pages."""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")  # type: ignore[attr-defined]
        except (AttributeError, ValueError):
            pass


def human_size(n: int) -> str:
    """Format a byte count with binary units."""
    value = float(n)
    for unit in ("B", "KiB", "MiB", "GiB", "TiB"):
        if value < 1024.0 or unit == "TiB":
            if unit == "B":
                return f"{int(value)} B"
            return f"{value:.2f} {unit}"
        value /= 1024.0
    return f"{n} B"


def load_json(path: str | os.PathLike[str]) -> Any:
    with open(path, "r", encoding="utf-8-sig") as fh:
        return json.load(fh)


def dump_json(obj: Any, path: str | os.PathLike[str] | None = None, *, indent: int = 2) -> None:
    """Serialize JSON with UTF-8 text preserved. Writes to *path* or stdout."""
    text = json.dumps(obj, ensure_ascii=False, indent=indent) + "\n"
    if path is None:
        sys.stdout.write(text)
        return
    out = Path(path)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(text, encoding="utf-8", newline="\n")


def sha256_file(path: str | os.PathLike[str], chunk_size: int = 1 << 20) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as fh:
        while True:
            chunk = fh.read(chunk_size)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def find_ffmpeg() -> str | None:
    """Locate an ffmpeg executable for CHD cdfl (FLAC) hunks.

    Order: WACH_FFMPEG env var -> ffmpeg on PATH -> optional imageio-ffmpeg wheel.
    """
    env = os.environ.get("WACH_FFMPEG")
    if env:
        candidate = Path(env)
        if candidate.is_file():
            return str(candidate)
        resolved = shutil.which(env)
        if resolved:
            return resolved
    on_path = shutil.which("ffmpeg")
    if on_path:
        return on_path
    try:  # optional convenience dependency; not required for CUE/BIN or most CHD hunks
        import imageio_ffmpeg  # type: ignore

        exe = imageio_ffmpeg.get_ffmpeg_exe()
        if exe and Path(exe).is_file():
            return str(exe)
    except Exception:
        pass
    return None


def repo_root() -> Path:
    """Return the repository root (parent of tools/)."""
    return Path(__file__).resolve().parents[2]
