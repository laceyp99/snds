from __future__ import annotations

import hashlib
import json
import os
import subprocess
import time
from collections.abc import Callable
from importlib import metadata
from pathlib import Path

import pytest

from snds_worker import model, readiness
from snds_worker.paths import DataPaths

REAL_CUDA_PROBE = readiness.CudaProbe

TOP_LEVEL_KEYS = {
    "protocol",
    "type",
    "ready",
    "worker",
    "packages",
    "compute",
    "model",
    "bpm_model",
    "paths",
    "problems",
    "elapsed_ms",
}


def codes(report: dict) -> list[str]:
    return [entry["code"] for entry in report["problems"]]


@pytest.fixture(autouse=True)
def no_cuda_probe(monkeypatch: pytest.MonkeyPatch) -> None:
    """The CUDA health check starts a child process; tests opt in explicitly."""
    fake_probe_result(monkeypatch, {"ok": False, "ms": 0, "error": "skipped"})


def fake_probe_result(monkeypatch: pytest.MonkeyPatch, result: dict) -> None:
    class FakeProbe(REAL_CUDA_PROBE):
        def start(self) -> None:
            pass

        def result(self) -> dict:
            return result

    monkeypatch.setattr(readiness, "CudaProbe", FakeProbe)


def fake_gpu(monkeypatch: pytest.MonkeyPatch, *, available: bool = True) -> None:
    """Makes the imported torch look like a CUDA build, whichever build is installed."""
    import torch

    monkeypatch.setattr(torch.cuda, "is_available", lambda: available)
    monkeypatch.setattr(torch.cuda, "get_device_name", lambda _index: "Fake GPU")
    monkeypatch.setattr(torch.version, "cuda", "12.1")


def fake_torch_version(monkeypatch: pytest.MonkeyPatch, version: str | None) -> None:
    real_version = metadata.version

    def fake_version(name: str) -> str:
        if name != "torch":
            return real_version(name)
        if version is None:
            raise metadata.PackageNotFoundError(name)
        return version

    monkeypatch.setattr(readiness.metadata, "version", fake_version)


@pytest.fixture
def probe_processes(monkeypatch: pytest.MonkeyPatch) -> list[subprocess.Popen]:
    """Uses the real CudaProbe with a fake GPU and CUDA build, and collects its processes. Tests
    replace the CUDA kernel with a script that needs no GPU."""
    processes: list[subprocess.Popen] = []
    real_popen = subprocess.Popen

    def recording_popen(*args, **kwargs) -> subprocess.Popen:
        processes.append(real_popen(*args, **kwargs))
        return processes[-1]

    fake_gpu(monkeypatch)
    fake_torch_version(monkeypatch, "2.1.2+cu121")
    monkeypatch.setattr(readiness, "CudaProbe", REAL_CUDA_PROBE)
    monkeypatch.setattr(readiness.subprocess, "Popen", recording_popen)
    return processes


def during_imports(monkeypatch: pytest.MonkeyPatch, action: Callable[[], None]) -> None:
    """Runs the action where check() would import the packages."""
    monkeypatch.setattr(readiness, "_IMPORTS", {"torch": "torch"})
    monkeypatch.setattr(readiness.importlib, "import_module", lambda _name: action())


def wait_for(path: Path) -> None:
    deadline = time.monotonic() + 60
    while not path.exists():
        assert time.monotonic() < deadline, f"{path.name} never appeared"
        time.sleep(0.01)


def probe_script(started: Path, then: str) -> str:
    return f"import pathlib, time\npathlib.Path({str(started)!r}).touch()\n{then}\n"


def assert_reaped(process: subprocess.Popen) -> None:
    assert process.poll() is not None
    # The pipe closes only at end of file: the interpreter behind the venv launcher is gone too.
    assert process.stdout is not None
    assert process.stdout.closed


@pytest.fixture
def fake_checkpoints(monkeypatch: pytest.MonkeyPatch) -> dict[str, bytes]:
    """Replaces the pinned size and hash of both checkpoints with those of small fake content."""
    contents = {"MODEL": b"fake htdemucs\n" * 100, "BEAT_MODEL": b"fake beat_this\n" * 100}
    for prefix, content in contents.items():
        monkeypatch.setattr(model, f"{prefix}_SIZE", len(content))
        monkeypatch.setattr(model, f"{prefix}_SHA256", hashlib.sha256(content).hexdigest())
    return contents


def install(path: Path, content: bytes) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(content)
    return path


def install_all(home: Path, contents: dict[str, bytes]) -> tuple[Path, Path]:
    paths = DataPaths(home)
    return (
        install(model.model_path(paths), contents["MODEL"]),
        install(model.beat_model_path(paths), contents["BEAT_MODEL"]),
    )


def test_report_schema_when_checkpoints_are_missing(snds_home: Path) -> None:
    report = readiness.check()

    assert set(report) == TOP_LEVEL_KEYS
    assert report["protocol"] == 1
    assert report["type"] == "readiness"
    assert report["ready"] is False
    assert codes(report) == ["model_missing", "bpm_model_missing"]
    assert all(entry["message"] for entry in report["problems"])
    assert all("bootstrap.ps1" in entry["message"] for entry in report["problems"])

    assert report["worker"]["python"].startswith("3.11.")
    assert report["packages"]["torch"].startswith("2.1.2")
    assert report["packages"]["demucs"] == "4.0.1"
    assert report["packages"]["beat-this"] == "1.1.0"
    assert report["compute"]["cpu_available"] is True
    assert report["compute"]["torch_build"] in {"cpu", "cuda"}
    assert report["compute"]["device"] in {"cpu", "cuda"}
    assert report["model"]["present"] is False
    assert report["model"]["expected_size_bytes"] == model.MODEL_SIZE
    assert report["bpm_model"]["present"] is False
    assert report["bpm_model"]["expected_sha256"] == model.BEAT_MODEL_SHA256
    assert report["paths"]["home"] == str(snds_home)

    json.dumps(report)


def test_readiness_is_read_only(snds_home: Path) -> None:
    readiness.check()
    assert not snds_home.exists()


def test_verified_checkpoints_are_ready(
    snds_home: Path, fake_checkpoints: dict[str, bytes]
) -> None:
    model_file, beat_file = install_all(snds_home, fake_checkpoints)

    report = readiness.check()

    assert report["problems"] == []
    assert report["ready"] is True
    assert report["model"]["present"] is True
    assert report["model"]["path"] == str(model_file)
    assert report["model"]["size_bytes"] == model.MODEL_SIZE
    assert report["model"]["sha256_checked"] is True
    assert report["model"]["verified"] is True
    assert report["bpm_model"]["path"] == str(beat_file)
    assert report["bpm_model"]["verified"] is True


def test_truncated_model_is_reported(snds_home: Path, fake_checkpoints: dict[str, bytes]) -> None:
    model_file, _ = install_all(snds_home, fake_checkpoints)
    model_file.write_bytes(b"x" * 1234)

    report = readiness.check()

    assert codes(report) == ["model_size_mismatch"]
    assert report["ready"] is False
    assert report["model"]["present"] is True
    assert report["model"]["size_bytes"] == 1234
    assert report["model"]["verified"] is False


def test_same_size_but_wrong_content_fails_the_hash_check(
    snds_home: Path, fake_checkpoints: dict[str, bytes]
) -> None:
    model_file, beat_file = install_all(snds_home, fake_checkpoints)
    model_file.write_bytes(b"y" * model.MODEL_SIZE)
    beat_file.write_bytes(b"z" * model.BEAT_MODEL_SIZE)

    report = readiness.check()

    assert codes(report) == ["model_hash_mismatch", "bpm_model_hash_mismatch"]
    assert report["model"]["sha256"] == hashlib.sha256(b"y" * model.MODEL_SIZE).hexdigest()
    assert report["model"]["verified"] is False


def test_missing_bpm_model_is_reported_alone(
    snds_home: Path, fake_checkpoints: dict[str, bytes]
) -> None:
    _, beat_file = install_all(snds_home, fake_checkpoints)
    beat_file.unlink()

    report = readiness.check()

    assert codes(report) == ["bpm_model_missing"]
    assert report["model"]["verified"] is True
    assert report["bpm_model"]["present"] is False


def test_unreadable_checkpoint_is_reported(
    snds_home: Path, fake_checkpoints: dict[str, bytes], monkeypatch: pytest.MonkeyPatch
) -> None:
    install_all(snds_home, fake_checkpoints)

    def locked(_path: Path) -> str:
        raise PermissionError("locked")

    monkeypatch.setattr(model, "sha256_file", locked)

    report = readiness.check()

    assert codes(report) == ["model_unreadable", "bpm_model_unreadable"]


@pytest.mark.parametrize(
    ("probe", "healthy", "device"),
    [
        ({"ok": True, "ms": 5}, True, "cuda"),
        ({"ok": False, "ms": 5, "error": "boom"}, False, "cpu"),
    ],
)
def test_cuda_health_decides_the_auto_device(
    snds_home: Path, monkeypatch: pytest.MonkeyPatch, probe: dict, healthy: bool, device: str
) -> None:
    fake_gpu(monkeypatch)
    fake_probe_result(monkeypatch, probe)

    compute = readiness.check()["compute"]

    assert compute["cuda_available"] is True
    assert compute["cuda_healthy"] is healthy
    assert compute["device"] == device
    assert compute["cuda_device"] == "Fake GPU"
    assert compute.get("cuda_error") == probe.get("error")


def test_check_cuda_false_skips_the_probe(
    snds_home: Path, probe_processes: list[subprocess.Popen]
) -> None:
    compute = readiness.check(check_cuda=False)["compute"]

    assert probe_processes == []
    assert compute["cuda_available"] is True
    assert compute["cuda_healthy"] is False
    assert compute["device"] == "cpu"


@pytest.mark.parametrize("version", ["2.1.2+cpu", "2.1.2", None])
def test_no_probe_starts_without_a_cuda_build(
    snds_home: Path,
    monkeypatch: pytest.MonkeyPatch,
    probe_processes: list[subprocess.Popen],
    version: str | None,
) -> None:
    fake_torch_version(monkeypatch, version)
    fake_gpu(monkeypatch, available=False)

    compute = readiness.check()["compute"]

    assert probe_processes == []
    assert compute["device"] == "cpu"
    assert "cuda_check_ms" not in compute


def test_probe_runs_while_the_packages_import(
    snds_home: Path,
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    probe_processes: list[subprocess.Popen],
) -> None:
    """Each side waits for the other, so this passes only if they overlap. The imports also outlast
    the timeout, which must not count against the probe."""
    started, imported = tmp_path / "started", tmp_path / "imported"
    monkeypatch.setattr(readiness, "CUDA_PROBE_TIMEOUT_SECONDS", 2.0)
    monkeypatch.setattr(
        readiness,
        "_CUDA_PROBE",
        probe_script(
            started,
            f"while not pathlib.Path({str(imported)!r}).exists(): time.sleep(0.01)\n"
            "print('{\"ok\": true}')",
        ),
    )

    def slow_import() -> None:
        wait_for(started)
        time.sleep(2.1)
        imported.touch()

    during_imports(monkeypatch, slow_import)

    compute = readiness.check()["compute"]

    assert len(probe_processes) == 1
    assert compute["cuda_healthy"] is True
    assert compute["device"] == "cuda"
    assert "cuda_error" not in compute


def test_probe_still_runs_when_the_version_does_not_name_a_cuda_build(
    snds_home: Path, monkeypatch: pytest.MonkeyPatch, probe_processes: list[subprocess.Popen]
) -> None:
    fake_torch_version(monkeypatch, "2.1.2")
    monkeypatch.setattr(readiness, "_CUDA_PROBE", "print('{\"ok\": true}')")

    assert readiness.check()["compute"]["cuda_healthy"] is True
    assert len(probe_processes) == 1


@pytest.mark.parametrize(
    ("script", "error"),
    [
        ("raise RuntimeError('CUDA error')", "RuntimeError: CUDA error"),
        ("import os; os._exit(7)", "exit 7"),
        ("print('{\"ok\": false}')", "the CUDA kernel produced a wrong result"),
        ("pass", "the CUDA kernel produced a wrong result"),
    ],
)
def test_failed_probe_falls_back_to_the_cpu(
    snds_home: Path,
    fake_checkpoints: dict[str, bytes],
    monkeypatch: pytest.MonkeyPatch,
    probe_processes: list[subprocess.Popen],
    script: str,
    error: str,
) -> None:
    install_all(snds_home, fake_checkpoints)
    monkeypatch.setattr(readiness, "_CUDA_PROBE", script)

    report = readiness.check()

    assert report["ready"] is True
    assert report["compute"]["cuda_available"] is True
    assert report["compute"]["cuda_healthy"] is False
    assert report["compute"]["device"] == "cpu"
    assert report["compute"]["cuda_error"] == error


def test_hung_probe_is_killed_at_the_timeout(
    snds_home: Path,
    fake_checkpoints: dict[str, bytes],
    monkeypatch: pytest.MonkeyPatch,
    probe_processes: list[subprocess.Popen],
) -> None:
    install_all(snds_home, fake_checkpoints)
    monkeypatch.setattr(readiness, "CUDA_PROBE_TIMEOUT_SECONDS", 0.5)
    monkeypatch.setattr(readiness, "_CUDA_PROBE", "import time; time.sleep(600)")

    report = readiness.check()

    assert report["ready"] is True
    assert report["compute"]["device"] == "cpu"
    assert report["compute"]["cuda_error"] == "timed out after 0.5 s"
    assert report["compute"]["cuda_check_ms"] >= 500
    assert_reaped(probe_processes[0])


def test_probe_that_cannot_start_falls_back_to_the_cpu(
    snds_home: Path, monkeypatch: pytest.MonkeyPatch, probe_processes: list[subprocess.Popen]
) -> None:
    def blocked(*_args, **_kwargs) -> None:
        raise PermissionError("blocked")

    monkeypatch.setattr(readiness.subprocess, "Popen", blocked)

    compute = readiness.check()["compute"]

    assert compute["cuda_healthy"] is False
    assert compute["device"] == "cpu"
    assert compute["cuda_error"] == "PermissionError: blocked"


def test_probe_is_discarded_when_no_gpu_is_visible(
    snds_home: Path, monkeypatch: pytest.MonkeyPatch, probe_processes: list[subprocess.Popen]
) -> None:
    fake_gpu(monkeypatch, available=False)
    monkeypatch.setattr(readiness, "_CUDA_PROBE", "import time; time.sleep(600)")

    compute = readiness.check()["compute"]

    assert compute["cuda_available"] is False
    assert compute["device"] == "cpu"
    assert "cuda_check_ms" not in compute
    assert "cuda_error" not in compute
    assert_reaped(probe_processes[0])


def test_probe_is_reaped_when_an_import_ends_the_check(
    snds_home: Path,
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    probe_processes: list[subprocess.Popen],
) -> None:
    started = tmp_path / "started"
    monkeypatch.setattr(readiness, "_CUDA_PROBE", probe_script(started, "time.sleep(600)"))

    def interrupted_import() -> None:
        wait_for(started)
        raise KeyboardInterrupt

    during_imports(monkeypatch, interrupted_import)

    with pytest.raises(KeyboardInterrupt):
        readiness.check()

    assert_reaped(probe_processes[0])


@pytest.mark.skipif(
    os.environ.get("SNDS_RUN_CUDA_TESTS") != "1", reason="set SNDS_RUN_CUDA_TESTS=1 for a real GPU"
)
def test_real_cuda_probe() -> None:
    with REAL_CUDA_PROBE() as probe:
        assert probe.result()["ok"] is True


def test_import_failure_is_reported_with_details(
    snds_home: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    monkeypatch.setitem(readiness._IMPORTS, "soundfile", "snds_worker_missing_module")

    report = readiness.check()

    failure = next(entry for entry in report["problems"] if entry["code"] == "import_failed")
    assert "snds_worker_missing_module" in failure["message"]
    assert "Traceback" in failure["details"]


def test_missing_package_is_reported(snds_home: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    real_version = metadata.version

    def fake_version(name: str) -> str:
        if name in {"demucs", "beat-this"}:
            raise metadata.PackageNotFoundError(name)
        return real_version(name)

    monkeypatch.setattr(readiness.metadata, "version", fake_version)

    report = readiness.check()

    assert codes(report).count("package_missing") == 2
    assert report["packages"]["demucs"] is None
    assert report["packages"]["beat-this"] is None


def test_unresolvable_home_is_reported() -> None:
    report = readiness.check({})

    assert codes(report) == ["home_unavailable"]
    assert report["paths"] is None
    assert report["model"]["path"] is None
    assert report["bpm_model"]["path"] is None
