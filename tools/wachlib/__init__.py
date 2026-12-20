"""wachlib - shared Python library for the Wachenroder Recomp tooling.

Standard library only (plus an optional external ffmpeg binary for CHD FLAC hunks).
Nothing in this package modifies user dumps; all readers are read-only.
"""

__version__ = "0.1.0"

from .util import (  # noqa: F401
    dump_json,
    find_ffmpeg,
    human_size,
    load_json,
    setup_stdout,
    sha256_file,
)
