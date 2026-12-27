"""Reuse of finished stems when only a file's tags, artwork or container changed.

The cache key covers the whole source file, so a retagged song is a new entry. Its audio is not
new: a finished entry with the same decoded samples (`source.audioSha256`) that was made with this
build's model, settings and tempo analyzer has the stems a new separation would make. They are
copied, never linked, so deleting or damaging one entry cannot affect the other.

The result is only a package folder like the one the separator writes. Whatever is missing,
different, damaged or disappearing on the way there means "separate as usual".
"""

from __future__ import annotations

import errno
import hashlib
import logging
import os
import shutil
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from snds_worker import bpm, schema, validate
from snds_worker.cancel import CancelToken
from snds_worker.decode import DecodedSource
from snds_worker.errors import JobFailure
from snds_worker.finalize import verify_package
from snds_worker.validate import ValidationReport

log = logging.getLogger(__name__)

_COPY_BLOCK = 4 * 1024 * 1024
_STEM_FRAME_BYTES = 2 * 4  # stereo float32
_MAX_WAV_HEADER = 4096


@dataclass(frozen=True)
class ReusedPackage:
    metadata: dict[str, Any]  # song.json of the entry the stems came from
    validation: ValidationReport


def _is_reusable(metadata: dict[str, Any], audio_sha256: str) -> bool:
    """Whether a complete entry holds what this build would make from the same audio."""
    tempo = metadata["bpm"]
    return (
        metadata["source"].get("audioSha256") == audio_sha256
        and metadata["model"] == schema.model_entry()
        # A missing tempo may be a problem that is fixed by now, so it is analyzed again.
        and tempo["value"] is not None
        and tempo["analyzer"] == bpm.analyzer_entry()
        and all("sha256" in stem for stem in metadata["stems"].values())
    )


def _find(
    cache_root: Path, frames: int, audio_sha256: str, token: CancelToken
) -> list[tuple[Path, dict[str, Any]]]:
    """Reusable entries, the most recently prepared first.

    The size of a stem gives the length of its song without opening a file. Reading thousands of
    song.json files instead can take many seconds when a virus scanner checks each one.
    """
    needle = audio_sha256.encode("ascii")
    found = []
    try:
        names = os.listdir(cache_root)
    except OSError:
        return []  # no cache yet
    for name in names:
        token.raise_if_cancelled()
        directory = cache_root / name
        try:
            size = os.stat(directory / schema.stem_file_name(schema.STEM_NAMES[0])).st_size
            if not 0 < size - frames * _STEM_FRAME_BYTES < _MAX_WAV_HEADER:
                continue
            if needle not in (directory / schema.SONG_FILE).read_bytes():
                continue
        except OSError:
            continue
        status, _reason, metadata = verify_package(directory, name)
        if status == schema.COMPLETE and metadata and _is_reusable(metadata, audio_sha256):
            found.append((directory, metadata))
    return sorted(found, key=lambda entry: entry[1]["preparedAt"], reverse=True)


def _copy_stem(source: Path, destination: Path, sha256: str, token: CancelToken) -> None:
    digest = hashlib.sha256()
    with source.open("rb") as reader, destination.open("wb") as writer:
        while block := reader.read(_COPY_BLOCK):
            token.raise_if_cancelled()
            digest.update(block)
            writer.write(block)
    if digest.hexdigest() != sha256:
        raise JobFailure("validation_failed", f"{source} does not match its checksum.")


def reuse_stems(
    cache_root: Path, source: DecodedSource, audio_sha256: str, package: Path, token: CancelToken
) -> ReusedPackage | None:
    """Fills `package` with the validated stems of an entry with the same audio, or returns None.

    After None the folder may hold leftovers; the separating stage starts by removing it. A full
    disk is raised, because separating needs the same space.
    """
    for directory, metadata in _find(cache_root, source.frames, audio_sha256, token):
        try:
            shutil.rmtree(package, ignore_errors=True)
            package.mkdir(parents=True)
            for stem in metadata["stems"].values():
                _copy_stem(directory / stem["file"], package / stem["file"], stem["sha256"], token)
            validation = validate.validate_stems(package, source, token, lambda _fraction: None)
        except (OSError, RuntimeError, JobFailure) as error:  # soundfile raises RuntimeError
            if isinstance(error, OSError) and error.errno == errno.ENOSPC:
                raise
            log.warning("Not reusing the stems of %s: %s", directory.name, error)
            continue
        log.info("Reusing the stems of %s, which has the same audio", directory.name)
        return ReusedPackage(metadata, validation)
    return None
