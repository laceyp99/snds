"""Free disk space, checked before the slow part of a job.

The check only refuses a song that certainly cannot fit: anything unknown lets the job carry on,
and a disk that fills up later is still reported when the write fails.
"""

from __future__ import annotations

import logging
import os
import stat
import sys
from pathlib import Path

from snds_worker.errors import JobFailure
from snds_worker.separation import STEMS

log = logging.getLogger(__name__)

STEM_FRAME_BYTES = 2 * 4  # stems are always stereo float32, also for a mono source


def available_bytes(folder: Path) -> int | None:
    """Bytes this user may still write in an existing folder, or None if that is unknown.

    Windows resolves junctions and mount points to the volume that holds the folder. Python's
    shutil.disk_usage is not used because it ignores the user's disk quota.
    """
    if sys.platform != "win32":
        return None
    try:
        import ctypes

        available = ctypes.c_ulonglong()
        get_free_space = ctypes.WinDLL("kernel32").GetDiskFreeSpaceExW
        get_free_space.argtypes = (ctypes.c_wchar_p,) + (ctypes.POINTER(ctypes.c_ulonglong),) * 3
        # Network paths need the trailing separator.
        if not get_free_space(os.path.join(folder, ""), ctypes.byref(available), None, None):
            return None
        return available.value
    except (OSError, AttributeError):
        return None


def _is_compressed(folder: Path) -> bool:
    """Whether new files in the folder are NTFS-compressed (they can need less than their size)."""
    try:
        return bool(folder.stat().st_file_attributes & stat.FILE_ATTRIBUTE_COMPRESSED)
    except (OSError, AttributeError):
        return False


def require_room_for_stems(job_dir: Path, frames: int) -> None:
    """Raises JobFailure disk_full if the stems of a song with `frames` frames cannot fit.

    The stems are written once and the finished package is renamed into the cache, so their
    samples are a lower bound of the peak. WAV headers and song.json (a few kilobytes) are left
    out, and the artwork is already in job_dir.
    """
    needed = len(STEMS) * frames * STEM_FRAME_BYTES
    available = available_bytes(job_dir)
    if available is None:
        log.warning("The free disk space of %s is unknown; carrying on", job_dir)
        return
    if available >= needed or _is_compressed(job_dir):
        return
    raise JobFailure(
        "disk_full",
        "There is not enough free disk space to prepare this song.",
        details=f"The stems need {needed / 1e6:.0f} MB; {available / 1e6:.0f} MB are free "
        f"for {job_dir}",
        retryable=True,
        suggested_action="free_disk_space",
    )
