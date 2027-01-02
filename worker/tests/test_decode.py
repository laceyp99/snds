from __future__ import annotations

from io import BytesIO
from pathlib import Path
from types import SimpleNamespace

import numpy as np
import pytest
import soundfile as sf

from helpers import sha256_of, write_mp3, write_wav
from snds_worker import decode
from snds_worker.cancel import CancelToken
from snds_worker.errors import JobCancelled, JobFailure


def noop(_fraction: float) -> None:
    pass


@pytest.mark.parametrize("extra_frames", [0, 1])
def test_duration_limit_is_inclusive(monkeypatch: pytest.MonkeyPatch, extra_frames: int) -> None:
    info = SimpleNamespace(
        format="RF64",
        subtype="PCM_16",
        channels=2,
        samplerate=8000,
        frames=8000 * 30 * 60 + extra_frames,
    )
    monkeypatch.setattr(sf, "info", lambda _: info)
    if extra_frames:
        with pytest.raises(JobFailure, match="30 minutes"):
            decode.inspect_source(BytesIO())
    else:
        assert decode.inspect_source(BytesIO())[0] == "wav"


@pytest.mark.parametrize("subtype", ["PCM_U8", "PCM_16", "PCM_24", "PCM_32", "FLOAT", "DOUBLE"])
def test_supported_wav_sample_formats(tmp_path: Path, subtype: str) -> None:
    path = write_wav(tmp_path / "a.wav", 48_000, 1.0, 2, subtype)

    decoded = decode.decode_source(BytesIO(path.read_bytes()), CancelToken(), noop)

    assert decoded.container == "wav"
    assert (decoded.sample_rate, decoded.channels, decoded.frames) == (48_000, 2, 48_000)
    assert decoded.audio.dtype == np.float32
    assert decoded.audio.shape == (48_000, 2)


@pytest.mark.parametrize("rate", [8_000, 192_000])
def test_rate_limits_are_inclusive(tmp_path: Path, rate: int) -> None:
    path = write_wav(tmp_path / "a.wav", rate, 0.5, 1)

    assert decode.decode_source(BytesIO(path.read_bytes()), CancelToken(), noop).sample_rate == rate


def test_rates_outside_the_supported_range_are_rejected(tmp_path: Path) -> None:
    for rate in (4_000, 384_000):
        path = tmp_path / f"{rate}.wav"
        sf.write(str(path), np.zeros((rate // 10, 1), dtype=np.float32), rate)

        with pytest.raises(JobFailure) as error:
            decode.decode_source(BytesIO(path.read_bytes()), CancelToken(), noop)

        assert error.value.code == "source_unsupported"
        assert "Hz" in error.value.message


def test_mono_mp3(tmp_path: Path) -> None:
    path = write_mp3(tmp_path / "a.mp3", 44_100, 5.0, channels=1)

    decoded = decode.decode_source(BytesIO(path.read_bytes()), CancelToken(), noop)

    assert (decoded.container, decoded.channels) == ("mp3", 1)
    assert abs(decoded.frames - 5 * 44_100) < 3 * 1152


def test_truncated_mp3_decode_is_rejected(tmp_path: Path) -> None:
    path = write_mp3(tmp_path / "a.mp3", 44_100, 5.0)

    decode.check_mp3_complete(
        path.read_bytes(),
        decode.decode_source(BytesIO(path.read_bytes()), CancelToken(), noop).frames,
    )
    with pytest.raises(JobFailure) as error:
        decode.check_mp3_complete(
            path.read_bytes(), 44_100
        )  # as if the decoder stopped after one second

    assert error.value.code == "decode_failed"


@pytest.mark.parametrize(("seconds", "accepted"), [(8.0, True), (11.0, False)])
def test_mp3_length_limit_ignores_large_tags(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch, seconds: float, accepted: bool
) -> None:
    monkeypatch.setattr(decode, "MAX_DURATION_SECONDS", 10)
    path = tmp_path / "a.mp3"
    silent_frame = b"\xff\xfb\x90\x00" + bytes(413)  # 1152 samples at 44.1 kHz and 128 kbps
    tag_size = 1 << 20
    tag = b"ID3\x04\x00\x00" + bytes(tag_size >> shift & 0x7F for shift in (21, 14, 7, 0))
    path.write_bytes(tag + bytes(tag_size) + silent_frame * round(seconds * 44_100 / 1152))
    assert sf.info(str(path)).duration > 10  # libsndfile counts the tag as audio

    if accepted:
        decoded = decode.decode_source(path, CancelToken(), noop)
        assert abs(decoded.frames - seconds * 44_100) < 3 * 1152
    else:
        with pytest.raises(JobFailure, match="30 minutes"):
            decode.decode_source(path, CancelToken(), noop)


def test_verify_source_reports_progress_and_polls_cancellation(tmp_path: Path) -> None:
    path = write_wav(tmp_path / "a.wav", 44_100, 3.0)
    seen: list[float] = []

    with decode.verified_source(
        path, path.stat().st_size, sha256_of(path), CancelToken(), seen.append
    ) as stream:
        assert stream.read(4) == b"RIFF"

    assert seen[-1] == 1.0

    token = CancelToken()
    token.trigger("requested")
    with (
        pytest.raises(JobCancelled),
        decode.verified_source(path, path.stat().st_size, sha256_of(path), token, noop),
    ):
        pytest.fail("A cancelled source was accepted")
    with pytest.raises(JobCancelled):
        decode.decode_source(BytesIO(path.read_bytes()), token, noop)


def test_verify_source_failures(tmp_path: Path) -> None:
    path = write_wav(tmp_path / "a.wav", 44_100, 1.0)
    size, digest = path.stat().st_size, sha256_of(path)

    for args, code in (
        ((path, size + 1, digest), "source_changed"),
        ((path, size, "0" * 64), "source_changed"),
        ((tmp_path / "gone.wav", size, digest), "source_unreadable"),
    ):
        with pytest.raises(JobFailure) as error, decode.verified_source(*args, CancelToken(), noop):
            pytest.fail("Invalid source was accepted")
        assert error.value.code == code


def test_the_source_is_never_modified(tmp_path: Path) -> None:
    path = write_wav(tmp_path / "a.wav", 44_100, 1.0)
    before = (path.stat().st_mtime_ns, sha256_of(path))

    with decode.verified_source(
        path, path.stat().st_size, before[1], CancelToken(), noop
    ) as stream:
        decode.decode_source(stream, CancelToken(), noop)

    assert (path.stat().st_mtime_ns, sha256_of(path)) == before


@pytest.mark.parametrize("container", ["WAV", "WAVEX", "RF64"])
def test_truncated_wav_is_rejected_even_when_decoder_clamps_length(container: str) -> None:
    stream = BytesIO()
    sf.write(stream, np.zeros((8000, 2)), 8000, format=container, subtype="PCM_16")
    stream.truncate(len(stream.getvalue()) - 400)
    stream.seek(0)
    assert sf.info(stream).frames == 7900
    stream.seek(0)
    with pytest.raises(JobFailure) as error:
        decode.decode_source(stream, CancelToken(), noop)
    assert error.value.code == "decode_failed"


@pytest.mark.parametrize("streamed", [False, True])
def test_complete_wav_with_imprecise_header(tmp_path: Path, streamed: bool) -> None:
    data = bytearray(write_wav(tmp_path / "a.wav", seconds=1).read_bytes())
    if streamed:
        start = data.index(b"data") + 4
        data[4:8] = data[start : start + 4] = b"\xff" * 4
    else:
        data[4:8] = len(data).to_bytes(4, "little")
    assert decode.decode_source(BytesIO(data), CancelToken(), noop).frames == 44_100


def test_wav_data_past_end_of_file(tmp_path: Path) -> None:
    data = bytearray(write_wav(tmp_path / "a.wav", seconds=1).read_bytes())
    start = data.index(b"data") + 4
    data[start : start + 4] = (len(data) + 400).to_bytes(4, "little")
    with pytest.raises(JobFailure) as error:
        decode.decode_source(BytesIO(data), CancelToken(), noop)
    assert error.value.code == "decode_failed"
