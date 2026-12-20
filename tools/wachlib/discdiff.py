"""Streaming file-level comparison of two disc images (e.g. original vs. fan translation)."""
from __future__ import annotations

import hashlib
from typing import Callable

from .disc import DiscSource
from .iso9660 import IsoRecord

ProgressFn = Callable[[int, int, str], None]

CLASSIFICATIONS = (
    "identical",
    "relocated_identical",
    "modified_in_place",
    "relocated_content_changed",
    "resized_and_relocated",
    "added",
    "removed",
    # ISO9660 entries such as CDDA1;1 whose extent is an audio-track LBA (not data).
    "audio_area_reference",
)

AUDIO_AREA_CLASS = "audio_area_reference"


def _ext_key(display_name: str) -> str:
    if "." in display_name:
        return "." + display_name.rsplit(".", 1)[1].upper()
    return "(none)"


def hash_record(source: DiscSource, rec: IsoRecord) -> str:
    digest = hashlib.sha256()
    for chunk in source.iter_file_chunks(rec.lba, rec.size):
        digest.update(chunk)
    return digest.hexdigest()


def _classify(same_location: bool, same_content: bool, orig_size: int, trans_size: int) -> str:
    if same_content:
        return "identical" if same_location else "relocated_identical"
    if same_location:
        return "modified_in_place"
    if orig_size != trans_size:
        return "resized_and_relocated"
    return "relocated_content_changed"


def diff_discs(original: DiscSource, translated: DiscSource, progress: ProgressFn | None = None) -> dict:
    """Hash every ISO9660 root file on both discs and classify the differences.

    Files are hashed in on-disc LBA order per disc, which keeps CHD hunk decoding sequential.
    """
    orig_files = {r.name: r for r in original.list_files()}
    trans_files = {r.name: r for r in translated.list_files()}
    all_names = sorted(set(orig_files) | set(trans_files))
    total_steps = len(orig_files) + len(trans_files) + len(all_names)
    step = 0

    def report(name: str) -> None:
        nonlocal step
        step += 1
        if progress:
            progress(step, total_steps, name)

    # CDDA1;1-style placeholders point into the audio tracks; they have no ISO user data to hash.
    orig_audio = {name for name, rec in orig_files.items() if original.is_audio_area_record(rec)}
    trans_audio = {name for name, rec in trans_files.items() if translated.is_audio_area_record(rec)}

    orig_hashes: dict[str, tuple[str, int]] = {}
    for rec in sorted(orig_files.values(), key=lambda r: (r.lba, r.name)):
        report(f"original {rec.display_name}")
        if rec.name in orig_audio:
            continue
        try:
            orig_hashes[rec.name] = (hash_record(original, rec), rec.size)
        except Exception as exc:
            raise type(exc)(f"failed reading original {rec.name}: {exc}") from exc
    trans_hashes: dict[str, tuple[str, int]] = {}
    for rec in sorted(trans_files.values(), key=lambda r: (r.lba, r.name)):
        report(f"translated {rec.display_name}")
        if rec.name in trans_audio:
            continue
        try:
            trans_hashes[rec.name] = (hash_record(translated, rec), rec.size)
        except Exception as exc:
            raise type(exc)(f"failed reading translated {rec.name}: {exc}") from exc

    files: list[dict] = []
    counts = {c: 0 for c in CLASSIFICATIONS}
    orig_changed_bytes = 0
    trans_changed_bytes = 0
    changed_by_ext: dict[str, int] = {}
    identical_by_ext: dict[str, int] = {}
    changed_files: list[str] = []
    for name in all_names:
        report(f"compare {name}")
        o = orig_files.get(name)
        t = trans_files.get(name)
        entry: dict = {
            "name": name,
            "display_name": (o or t).display_name,  # type: ignore[union-attr]
            "classification": "",
            "same_content": False,
            "same_location": False,
            "size_delta": 0,
        }
        orig_audio_ref = o is not None and name in orig_audio
        trans_audio_ref = t is not None and name in trans_audio
        if orig_audio_ref or trans_audio_ref:
            entry["same_content"] = None
            entry["original"] = {"lba": o.lba, "size": o.size} if o is not None else None
            entry["translated"] = {"lba": t.lba, "size": t.size} if t is not None else None
            if o is not None and t is not None:
                entry["classification"] = AUDIO_AREA_CLASS
                entry["same_location"] = o.lba == t.lba and o.size == t.size
                entry["size_delta"] = t.size - o.size
                entry["note"] = "extent lies in the audio-track area (CDDA placeholder); content not hashed"
            elif o is None:
                entry["classification"] = "added"
                entry["size_delta"] = t.size  # type: ignore[union-attr]
                entry["note"] = "audio-area record; content not hashed"
            else:
                entry["classification"] = "removed"
                entry["size_delta"] = -o.size
                entry["note"] = "audio-area record; content not hashed"
        else:
            if o is not None:
                entry["original"] = {"lba": o.lba, "size": o.size, "sha256": orig_hashes[name][0]}
            if t is not None:
                entry["translated"] = {"lba": t.lba, "size": t.size, "sha256": trans_hashes[name][0]}
            if o is None:
                entry["classification"] = "added"
                entry["size_delta"] = t.size  # type: ignore[union-attr]
            elif t is None:
                entry["classification"] = "removed"
                entry["size_delta"] = -o.size
            else:
                same_loc = o.lba == t.lba and o.size == t.size
                same_content = orig_hashes[name][0] == trans_hashes[name][0]
                entry["same_location"] = same_loc
                entry["same_content"] = same_content
                entry["size_delta"] = t.size - o.size
                entry["classification"] = _classify(same_loc, same_content, o.size, t.size)
        cls = entry["classification"]
        counts[cls] = counts.get(cls, 0) + 1
        ext = _ext_key(entry["display_name"])
        if cls in ("identical", "relocated_identical"):
            identical_by_ext[ext] = identical_by_ext.get(ext, 0) + 1
        elif cls == AUDIO_AREA_CLASS:
            pass  # neither identical data nor changed data
        else:
            changed_by_ext[ext] = changed_by_ext.get(ext, 0) + 1
            changed_files.append(name)
            if o is not None:
                orig_changed_bytes += o.size
            if t is not None:
                trans_changed_bytes += t.size
        files.append(entry)

    changed_count = sum(
        counts[c] for c in CLASSIFICATIONS if c not in ("identical", "relocated_identical", AUDIO_AREA_CLASS)
    )
    identical_count = counts["identical"] + counts["relocated_identical"]
    summary = {
        "files_considered": len(files),
        "identical_content": identical_count,
        "changed_content": changed_count,
        "audio_area_references": counts[AUDIO_AREA_CLASS],
        "counts": counts,
        "orig_total_bytes": sum(r.size for r in orig_files.values()),
        "trans_total_bytes": sum(r.size for r in trans_files.values()),
        "changed_orig_bytes": orig_changed_bytes,
        "changed_trans_bytes": trans_changed_bytes,
        "changed_bytes_delta": trans_changed_bytes - orig_changed_bytes,
        "changed_by_ext": dict(sorted(changed_by_ext.items())),
        "identical_by_ext": dict(sorted(identical_by_ext.items())),
        "changed_names": changed_files,
    }
    return {
        "schema": "wach.discdiff/1",
        "original": original.describe(),
        "translated": translated.describe(),
        "summary": summary,
        "files": files,
    }
