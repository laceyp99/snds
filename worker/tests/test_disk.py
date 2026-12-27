from __future__ import annotations

import errno
import msvcrt
import shutil
import subprocess
from pathlib import Path

import numpy as np
import pytest
import soundfile as sf

from helpers import run_job, write_mp3, write_wav
from snds_worker import disk, normalize
from snds_worker.decode import DecodedSource


class NeverSeparates:
    def separate(self, *_args):
        raise AssertionError("separation started")


def set_available(monkeypatch, value: int | None) -> None:
    monkeypatch.setattr(disk, "available_bytes", lambda _folder: value)


@pytest.mark.parametrize(
    ("name", "rate", "channels"),
    [("a.wav", 44_100, 2), ("a.wav", 96_000, 1), ("a.mp3", 48_000, 2)],
)
def test_refuses_only_what_cannot_fit(tmp_path: Path, monkeypatch, name, rate, channels) -> None:
    write = write_mp3 if name.endswith("mp3") else write_wav
    source = write(tmp_path / name, rate, 3.0, channels)
    needed = sf.info(str(source)).frames * 2 * 4 * 4  # stereo float32, four stems

    set_available(monkeypatch, needed - 1)
    refused = run_job(tmp_path, source, separator=NeverSeparates())

    failure = refused.terminal
    assert failure["code"] == "disk_full"
    assert failure["retryable"] is True
    assert failure["suggestedAction"] == "free_disk_space"
    assert refused.stages == ["decoding"]
    assert list(Path(refused.request.job_dir).iterdir()) == []

    set_available(monkeypatch, needed)
    accepted = run_job(tmp_path, source)

    assert accepted.exit_code == 0, accepted.terminal
    written = sum(file.stat().st_size for file in accepted.package.iterdir())
    assert needed <= written < needed + 4096  # a lower bound, short only by the WAV headers


def test_unknown_free_space_carries_on(tmp_path: Path, monkeypatch) -> None:
    set_available(monkeypatch, None)

    assert run_job(tmp_path, write_wav(tmp_path / "a.wav", seconds=2)).exit_code == 0


def test_compressed_folder_carries_on(tmp_path: Path, monkeypatch) -> None:
    jobs = tmp_path / "jobs"
    jobs.mkdir()
    if subprocess.run(["compact", "/c", str(jobs)], capture_output=True).returncode != 0:
        pytest.skip("this volume cannot compress folders")
    set_available(monkeypatch, 1)

    assert run_job(tmp_path, write_wav(tmp_path / "a.wav", seconds=2)).exit_code == 0


def test_available_bytes_reads_the_volume_or_says_unknown(tmp_path: Path) -> None:
    available = disk.available_bytes(tmp_path)

    assert available is not None
    assert available == pytest.approx(shutil.disk_usage(tmp_path).free, abs=2**30)
    assert disk.available_bytes(tmp_path / "missing") is None


@pytest.mark.parametrize("available", [0, 2**40, None])
def test_failed_stem_write_is_disk_full_only_without_room(
    tmp_path: Path, monkeypatch, available
) -> None:
    """Windows refuses the write for real: another handle has locked that part of the file."""
    frames = 100_000
    decoded = DecodedSource(np.zeros((frames, 2), np.float32), 44_100, 2, frames, "wav", "FLOAT")
    stem = pytest.importorskip("torch").zeros(2, frames)
    set_available(monkeypatch, available)

    with (tmp_path / "drums.wav").open("wb") as holder:
        holder.seek(4096)
        msvcrt.locking(holder.fileno(), msvcrt.LK_NBLCK, 2**30)
        with pytest.raises((OSError, sf.LibsndfileError)) as caught:
            normalize.write_stem("drums", stem, decoded, tmp_path)

    assert (getattr(caught.value, "errno", None) == errno.ENOSPC) is (available == 0)
