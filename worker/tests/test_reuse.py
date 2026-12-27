"""Reusing finished stems for a file with the same audio, and every reason not to."""

from __future__ import annotations

import errno
import json
import shutil
from pathlib import Path
from types import SimpleNamespace

import numpy as np
import pytest
import soundfile as sf
import torch

from helpers import make_request, run_job, write_mp3, write_wav
from snds_worker import bpm, finalize, reuse, schema, separation
from snds_worker.cancel import CancelToken
from snds_worker.fake_separator import FakeSeparator
from snds_worker.jobs_protocol import ArtworkInfo

TEMPO = bpm.BpmOutcome(value=87.0, confidence=0.9, beats=20, alternatives=[43.5, 174.0])


class CountingSeparator(FakeSeparator):
    calls = 0

    def separate(self, *args):
        self.calls += 1
        return super().separate(*args)


def prepare(tmp_path: Path, source: Path, **kwargs):
    """Runs one job to publication; `run.separated` says whether the stems were separated."""
    separator = CountingSeparator()
    kwargs.setdefault("analyze_bpm", lambda *_args: TEMPO)
    run = run_job(tmp_path, source, separator=separator, finalize="default", **kwargs)
    run.separated = separator.calls > 0
    return run


def entry(run) -> Path:
    return Path(run.request.cache_dir)


def song(run) -> dict:
    return json.loads((entry(run) / "song.json").read_text("utf-8"))


def edit_song(run, change) -> None:
    data = song(run)
    change(data)
    (entry(run) / "song.json").write_text(json.dumps(data), encoding="utf-8")


def contents(directory: Path) -> dict[str, bytes]:
    return {file.name: file.read_bytes() for file in directory.iterdir()}


def retag(source: Path, name: str, title: str = "New title") -> Path:
    """The same audio data with another title: an ID3v2 tag before an MP3, a LIST chunk in a WAV."""
    data = source.read_bytes()
    text = title.encode("latin1")
    if source.suffix == ".mp3":
        frame = b"TIT2" + (len(text) + 1).to_bytes(4, "big") + b"\0\0\0" + text
        size = bytes(len(frame) >> shift & 0x7F for shift in (21, 14, 7, 0))
        changed = b"ID3\3\0\0" + size + frame + data
    else:
        text += b"\0" * (2 - len(text) % 2)
        info = b"INFOINAM" + len(text).to_bytes(4, "little") + text
        body = data[8:] + b"LIST" + len(info).to_bytes(4, "little") + info
        changed = b"RIFF" + len(body).to_bytes(4, "little") + body
    target = source.with_name(name)
    target.write_bytes(changed)
    return target


@pytest.fixture
def original(tmp_path: Path) -> Path:
    return write_wav(tmp_path / "song.wav", seconds=3.0)


@pytest.fixture
def first(tmp_path: Path, original: Path):
    run = prepare(tmp_path, original)
    assert run.exit_code == 0 and run.separated
    return run


@pytest.mark.parametrize("write", [write_wav, write_mp3])
def test_a_retagged_file_reuses_the_stems(tmp_path: Path, write) -> None:
    source = write(tmp_path / ("a.mp3" if write is write_mp3 else "a.wav"), seconds=3.0)
    old = prepare(tmp_path, source)
    before = contents(entry(old))

    changed = retag(source, "b" + source.suffix)
    new = prepare(tmp_path, changed)

    assert new.exit_code == 0, new.terminal
    assert not new.separated
    assert new.stages == ["decoding"]  # no stage is reported that did not run
    assert new.terminal["summary"]["reused"] is True
    assert "reused" not in old.terminal["summary"]
    assert entry(new) != entry(old)
    assert finalize.verify_package(entry(new), entry(new).name)[0] == schema.COMPLETE
    assert contents(entry(old)) == before
    for name in schema.STEM_NAMES:
        assert (entry(new) / f"{name}.wav").read_bytes() == before[f"{name}.wav"]
    facts, expected = song(new), song(old)
    assert facts["source"] == {
        **expected["source"],
        "fileName": changed.name,
        "path": str(changed),
        "sizeBytes": changed.stat().st_size,
        "sha256": new.request.source.sha256,
    }
    for section in ("stems", "model", "bpm", "worker"):
        assert facts[section] == expected[section]


def test_another_sample_format_with_equal_samples_reuses_the_stems(
    tmp_path: Path, original: Path, first
) -> None:
    audio, rate = sf.read(str(original), dtype="float32")
    wider = tmp_path / "wider.wav"
    sf.write(str(wider), audio, rate, subtype="PCM_24")

    assert not prepare(tmp_path, wider).separated


def test_one_changed_sample_or_a_trim_or_another_rate_separates(
    tmp_path: Path, original: Path, first
) -> None:
    audio, rate = sf.read(str(original), dtype="int16")
    changed = audio.copy()
    changed[1000, 1] ^= 1
    for name, samples, new_rate in (
        ("sample.wav", changed, rate),
        ("trimmed.wav", audio[:-1], rate),
        ("rate.wav", audio, 48_000),
        ("mono.wav", audio.reshape(-1), rate),
    ):
        sf.write(str(tmp_path / name), samples, new_rate, subtype="PCM_16")
        run = prepare(tmp_path, tmp_path / name)
        assert run.separated, name
        assert run.exit_code == 0, name


def test_only_songs_of_the_same_length_are_read(
    tmp_path: Path, original: Path, first, monkeypatch
) -> None:
    """A large cache must not cost one file read per song."""
    other = prepare(tmp_path, write_wav(tmp_path / "other.wav", seconds=3.5))
    source = retag(original, "b.wav")
    request = make_request(tmp_path, source)
    read = []
    real = Path.read_bytes
    monkeypatch.setattr(Path, "read_bytes", lambda self: read.append(self) or real(self))

    run = prepare(tmp_path, source, request=request)

    assert not run.separated
    assert entry(first) / "song.json" in read
    assert entry(other) / "song.json" not in read


def test_entries_are_independent(tmp_path: Path, original: Path, first) -> None:
    second = prepare(tmp_path, retag(original, "b.wav"))
    kept = contents(entry(second))
    for name in schema.STEM_NAMES:
        assert (entry(second) / f"{name}.wav").stat().st_nlink == 1
        (entry(first) / f"{name}.wav").write_bytes(b"damaged")
    assert contents(entry(second)) == kept

    shutil.rmtree(entry(first))
    third = prepare(tmp_path, retag(original, "c.wav", "Third"))

    assert finalize.verify_package(entry(second), entry(second).name)[0] == schema.COMPLETE
    assert not third.separated  # a reused entry is itself a full entry


def test_the_tempo_correction_moves_along_and_the_artwork_does_not(
    tmp_path: Path, original: Path, first
) -> None:
    correction = {"value": 174.0, "mode": "double"}
    (entry(first) / "artwork.png").write_bytes(b"old cover")

    def change(data):
        data["bpm"]["userOverride"] = correction
        data["artwork"] = {"file": "artwork.png", "origin": "embedded"}

    edit_song(first, change)
    source = retag(original, "b.wav")
    request = make_request(tmp_path, source)
    cover = Path(request.job_dir) / "artwork.jpg"
    cover.write_bytes(b"new cover")
    object.__setattr__(request, "artwork", ArtworkInfo(str(cover), "file"))

    run = prepare(tmp_path, source, request=request)

    assert not run.separated
    assert song(run)["bpm"] == {**TEMPO.to_json(), "userOverride": correction}
    assert song(run)["artwork"] == {"file": "artwork.jpg", "origin": "file"}
    assert not (entry(run) / "artwork.png").exists()
    assert (entry(run) / "artwork.jpg").read_bytes() == b"new cover"


@pytest.mark.parametrize(
    "change",
    [
        pytest.param(lambda d: d["source"].pop("audioSha256"), id="older entry"),
        pytest.param(lambda d: d.update(note=d["source"].pop("audioSha256")), id="hash elsewhere"),
        pytest.param(lambda d: d["model"].update(sha256="0" * 64), id="other checkpoint"),
        pytest.param(lambda d: d["model"].update(signature="other"), id="other model"),
        pytest.param(lambda d: d["model"]["settings"].update(overlap=0.5), id="other settings"),
        pytest.param(lambda d: d["model"].pop("settings"), id="unknown settings"),
        pytest.param(lambda d: d["bpm"]["analyzer"].update(version="0"), id="other analyzer"),
        pytest.param(lambda d: d["worker"].update(protocol=2), id="other protocol"),
        pytest.param(lambda d: d.update(status="partial"), id="incomplete"),
        pytest.param(
            lambda d: d["bpm"].update(value=None, error="the BPM model is missing"), id="no tempo"
        ),
        pytest.param(
            lambda d: [d["stems"]["bass"].pop(k) for k in ("sha256", "sizeBytes")], id="no checksum"
        ),
        pytest.param(lambda d: d["source"].update(sizeBytes=1), id="other folder"),
    ],
)
def test_an_entry_that_may_differ_is_not_reused(
    tmp_path: Path, original: Path, first, change
) -> None:
    edit_song(first, change)
    before = contents(entry(first))

    run = prepare(tmp_path, retag(original, "b.wav"))

    assert run.exit_code == 0
    assert run.separated
    assert contents(entry(first)) == before


def flip_one_bit(stem: Path) -> None:
    data = bytearray(stem.read_bytes())
    data[len(data) // 2] ^= 1
    stem.write_bytes(data)


@pytest.mark.parametrize(
    "damage",
    [
        flip_one_bit,
        lambda stem: stem.write_bytes(stem.read_bytes()[:-8]),
        lambda stem: stem.write_bytes(b""),
        Path.unlink,
    ],
    ids=["bit flip", "truncated", "empty", "missing"],
)
def test_a_damaged_entry_is_not_reused(tmp_path: Path, original: Path, first, damage) -> None:
    damage(entry(first) / "vocals.wav")

    run = prepare(tmp_path, retag(original, "b.wav"))

    assert run.exit_code == 0, run.terminal
    assert run.separated
    assert run.stages[:2] == ["decoding", "separating"]
    assert finalize.verify_package(entry(run), entry(run).name)[0] == schema.COMPLETE


def test_stems_that_fail_validation_are_not_reused(tmp_path: Path, original: Path, first) -> None:
    """Checksums that match are not enough: the stems must pass what a new separation passes."""
    stem = entry(first) / "drums.wav"
    audio, rate = sf.read(str(stem), dtype="float32")
    audio[100] = np.nan
    sf.write(str(stem), audio, rate, subtype="FLOAT")
    edit_song(
        first,
        lambda d: d["stems"]["drums"].update(
            sha256=reuse.hashlib.sha256(stem.read_bytes()).hexdigest()
        ),
    )

    assert prepare(tmp_path, retag(original, "b.wav")).separated


def test_an_intact_entry_is_used_when_another_one_is_damaged(
    tmp_path: Path, original: Path, first
) -> None:
    second = prepare(tmp_path, retag(original, "b.wav"))
    edit_song(second, lambda d: d.update(preparedAt="2099-01-01T00:00:00Z"))  # tried first
    flip_one_bit(entry(second) / "bass.wav")

    run = prepare(tmp_path, retag(original, "c.wav", "Third"))

    assert not run.separated
    assert finalize.verify_package(entry(run), entry(run).name)[0] == schema.COMPLETE


def test_a_stem_that_soundfile_cannot_read_back_is_not_fatal(
    tmp_path: Path, original: Path, first, monkeypatch
) -> None:
    def unreadable(*_args):
        raise sf.LibsndfileError(2)

    with monkeypatch.context() as patch:
        real = reuse.validate.validate_stems
        checks = iter([unreadable, real])
        patch.setattr(reuse.validate, "validate_stems", lambda *args: next(checks)(*args))
        run = prepare(tmp_path, retag(original, "b.wav"))

    assert run.exit_code == 0, run.terminal
    assert run.separated


def test_an_entry_deleted_while_it_is_copied(
    tmp_path: Path, original: Path, first, monkeypatch
) -> None:
    real = reuse._copy_stem

    def delete_first(source, *args):
        if source.name == "other.wav":
            shutil.rmtree(entry(first))
        real(source, *args)

    monkeypatch.setattr(reuse, "_copy_stem", delete_first)

    run = prepare(tmp_path, retag(original, "b.wav"))

    assert run.exit_code == 0
    assert run.separated


def test_a_full_disk_while_copying_ends_the_job(
    tmp_path: Path, original: Path, first, monkeypatch
) -> None:
    def full(_source, destination, *_args):
        destination.write_bytes(b"partial")
        raise OSError(errno.ENOSPC, "No space left on device")

    monkeypatch.setattr(reuse, "_copy_stem", full)

    run = prepare(tmp_path, retag(original, "b.wav"))

    assert run.terminal["code"] == "disk_full"
    assert run.terminal["suggestedAction"] == "free_disk_space"
    assert not run.separated
    assert not run.package.exists()
    assert not entry(run).exists()


@pytest.mark.parametrize("module", [reuse, finalize], ids=["copying", "publishing"])
def test_cancel_while_reusing(tmp_path: Path, original: Path, first, monkeypatch, module) -> None:
    token = CancelToken()
    if module is reuse:
        real = reuse._copy_stem

        def copy_then_cancel(*args):
            real(*args)
            token.trigger("requested")

        monkeypatch.setattr(reuse, "_copy_stem", copy_then_cancel)
    else:
        monkeypatch.setattr(finalize, "checkpoint", lambda _name: token.trigger("requested"))
    before = contents(entry(first))

    run = prepare(tmp_path, retag(original, "b.wav"), token=token)

    assert run.terminal["type"] == "cancelled"
    assert not run.package.exists()
    assert not entry(run).exists()
    assert contents(entry(first)) == before


def test_every_setting_of_the_model_call_is_recorded(monkeypatch) -> None:
    """A setting that is changed or added must stop the reuse of stems made without it."""
    from demucs import apply

    calls = []

    def capture(_model, mix, **kwargs):
        calls.append(kwargs)
        return mix[:, None].repeat(1, 4, 1, 1)

    monkeypatch.setattr(apply, "apply_model", capture)
    separator = separation.DemucsSeparator.__new__(separation.DemucsSeparator)
    separator._device = torch.device("cpu")
    separator._model = SimpleNamespace(samplerate=44_100, segment=7.8)

    separator.separate(torch.zeros(2, 1000), lambda _fraction: None, CancelToken())

    shapes_nothing = {"device", "progress", "pool"}
    (used,) = calls
    recorded = schema.model_entry()["settings"]
    assert {name: used[name] for name in used.keys() - shapes_nothing} == recorded
