"""Readiness report: can this environment run separation?

Checks that the pinned packages are installed and import, that CPU inference works, which
PyTorch build is present and whether CUDA passes a health check (a small kernel in a bounded
child process), and that both checkpoints (htdemucs and the beat_this BPM model) exist with the
pinned size and SHA-256. It is read-only: it creates no directories and writes no files.
"""

from __future__ import annotations

import contextlib
import importlib
import json
import platform
import subprocess
import sys
import time
import traceback
from collections.abc import Mapping
from importlib import metadata
from pathlib import Path
from typing import Any

from snds_worker import __version__, model
from snds_worker.paths import DataPaths, HomeUnavailableError, data_paths
from snds_worker.protocol import message, problem

SETUP_HINT = r"Run scripts\bootstrap.ps1."

# Distribution name -> module that separation will import.
_IMPORTS = {
    "numpy": "numpy",
    "soundfile": "soundfile",
    "torch": "torch",
    "torchaudio": "torchaudio",
    "demucs": "demucs.pretrained",
    "beat-this": "beat_this.inference",
}

_CUDA_PROBE = """
import json, time
started = time.perf_counter()
import torch
x = torch.randn(256, 256, device="cuda")
y = (x @ x).sum()
torch.cuda.synchronize()
print(json.dumps({"ok": bool(torch.isfinite(y).item())}))
"""
CUDA_PROBE_TIMEOUT_SECONDS = 45.0
CUDA_PROBE_KILL_WAIT_SECONDS = 5.0


def _package_versions(problems: list[dict[str, str]]) -> dict[str, str | None]:
    versions: dict[str, str | None] = {}
    for name in _IMPORTS:
        try:
            versions[name] = metadata.version(name)
        except metadata.PackageNotFoundError:
            versions[name] = None
            problems.append(
                problem(
                    "package_missing",
                    f"{name} is not installed in the worker environment. {SETUP_HINT}",
                )
            )
    return versions


def _import_packages(versions: Mapping[str, str | None], problems: list[dict[str, str]]) -> None:
    for name, module in _IMPORTS.items():
        if versions[name] is None:
            continue
        try:
            importlib.import_module(module)
        except Exception as error:
            reason = f"{type(error).__name__}: {error}"
            problems.append(
                problem(
                    "import_failed",
                    f"{module} is installed but failed to import ({reason}).",
                    traceback.format_exc(),
                )
            )


def _is_cuda_build(torch_version: str | None) -> bool:
    """Whether an installed version such as "2.1.2+cu121" names a CUDA build of torch. CPU builds
    are "2.1.2+cpu" or, from PyPI on Windows, a plain "2.1.2"."""
    return "+cu" in (torch_version or "")


class CudaProbe:
    """Runs a small CUDA kernel in a throwaway process, so that a wedged driver is killed when
    the timeout expires instead of hanging the readiness check.

    start() does not wait, so the process can run while this one imports the packages. Leaving the
    context kills the process if it is still running.
    """

    def __init__(self) -> None:
        self._process: subprocess.Popen[str] | None = None
        self._start_error: str | None = None
        self._started = 0.0

    def __enter__(self) -> CudaProbe:
        return self

    def __exit__(self, *_exc: object) -> None:
        if self._process is None:
            return
        if self._process.poll() is None:
            self._process.kill()
        # Reaps the process and closes its pipes. Bounded, because a process stuck inside the
        # driver may not die at once.
        with contextlib.suppress(subprocess.TimeoutExpired):
            self._process.communicate(timeout=CUDA_PROBE_KILL_WAIT_SECONDS)

    def start(self) -> None:
        self._started = time.monotonic()
        try:
            self._process = subprocess.Popen(
                [sys.executable, "-I", "-c", _CUDA_PROBE],
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                errors="replace",
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
            )
        except OSError as error:
            self._start_error = f"{type(error).__name__}: {error}"

    def _elapsed_ms(self) -> int:
        return round((time.monotonic() - self._started) * 1000)

    def result(self) -> dict[str, Any]:
        """Waits for the kernel, starting it first if start() was not called.

        The timeout counts from this call, so time spent importing packages after start() does not
        use it up. Returns {"ok": bool, "ms": int} plus "error" when not ok; "ms" is the time from
        the start of the process until its result was read.
        """
        if self._process is None and self._start_error is None:
            self.start()
        if self._process is None:
            return {"ok": False, "ms": 0, "error": self._start_error}

        timeout = CUDA_PROBE_TIMEOUT_SECONDS
        try:
            stdout, stderr = self._process.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            return {
                "ok": False,
                "ms": self._elapsed_ms(),
                "error": f"timed out after {timeout:g} s",
            }

        elapsed = self._elapsed_ms()
        if self._process.returncode == 0:
            try:
                if json.loads(stdout.strip().splitlines()[-1]).get("ok") is True:
                    return {"ok": True, "ms": elapsed}
            except (ValueError, IndexError):
                pass
            return {"ok": False, "ms": elapsed, "error": "the CUDA kernel produced a wrong result"}

        lines = [line for line in stderr.strip().splitlines() if line.strip()]
        error = lines[-1] if lines else f"exit {self._process.returncode}"
        return {"ok": False, "ms": elapsed, "error": error}


def _compute(cuda_probe: CudaProbe | None) -> dict[str, Any]:
    info: dict[str, Any] = {
        "torch_build": None,
        "torch_cuda_version": None,
        "cpu_available": False,
        "cuda_available": False,
        "cuda_healthy": False,
        "cuda_device": None,
        "device": None,
    }

    torch = sys.modules.get("torch")
    if torch is None:
        return info

    try:
        info["cpu_available"] = bool(torch.ones(4).sum().item() == 4)
    except Exception as error:
        info["cpu_error"] = f"{type(error).__name__}: {error}"

    cuda_version = getattr(torch.version, "cuda", None)
    info["torch_build"] = "cuda" if cuda_version else "cpu"
    info["torch_cuda_version"] = cuda_version

    if cuda_version:
        try:
            if torch.cuda.is_available():
                info["cuda_available"] = True
                info["cuda_device"] = torch.cuda.get_device_name(0)
        except Exception as error:  # a broken driver means CPU fallback, not "not ready"
            info["cuda_error"] = f"{type(error).__name__}: {error}"

    if info["cuda_available"] and cuda_probe is not None:
        probe = cuda_probe.result()
        info["cuda_healthy"] = probe["ok"]
        info["cuda_check_ms"] = probe["ms"]
        if not probe["ok"]:
            info["cuda_error"] = probe.get("error", "the CUDA health check failed")

    # "auto" compute uses CUDA only after the health check passed.
    info["device"] = "cuda" if info["cuda_healthy"] else "cpu"
    return info


def _checkpoint(
    *,
    name: str,
    path: Path | None,
    expected_size: int,
    expected_sha256: str,
    code_prefix: str,
    label: str,
    problems: list[dict[str, str]],
    extra: Mapping[str, Any],
) -> dict[str, Any]:
    """Verifies one checkpoint by size and full SHA-256.

    Problem codes are `<code_prefix>` plus missing, size_mismatch, hash_mismatch, or unreadable.
    """
    info: dict[str, Any] = {
        "name": name,
        **extra,
        "path": None,
        "present": False,
        "size_bytes": None,
        "expected_size_bytes": expected_size,
        "expected_sha256": expected_sha256,
        "sha256_checked": False,
        "sha256": None,
        "verified": False,
    }
    if path is None:
        return info

    info["path"] = str(path)

    try:
        size = path.stat().st_size if path.is_file() else None
    except OSError as error:
        problems.append(problem(f"{code_prefix}unreadable", f"The {label} cannot be read: {error}"))
        return info

    if size is None:
        problems.append(
            problem(f"{code_prefix}missing", f"The {label} is not installed. {SETUP_HINT}")
        )
        return info

    info["present"] = True
    info["size_bytes"] = size

    if size != expected_size:
        problems.append(
            problem(
                f"{code_prefix}size_mismatch",
                f"The {label} has {size} bytes instead of {expected_size}; it is incomplete or "
                f"corrupt. {SETUP_HINT}",
            )
        )
        return info

    try:
        digest = model.sha256_file(path)
    except OSError as error:
        problems.append(problem(f"{code_prefix}unreadable", f"The {label} cannot be read: {error}"))
        return info

    info["sha256_checked"] = True
    info["sha256"] = digest
    if digest != expected_sha256:
        problems.append(
            problem(
                f"{code_prefix}hash_mismatch",
                f"The {label} has SHA-256 {digest} instead of {expected_sha256}; it is corrupt "
                f"or not the pinned file. {SETUP_HINT}",
            )
        )
        return info

    info["verified"] = True
    return info


def _model(paths: DataPaths | None, problems: list[dict[str, str]]) -> dict[str, Any]:
    return _checkpoint(
        name=model.MODEL_NAME,
        path=model.model_path(paths) if paths else None,
        expected_size=model.MODEL_SIZE,
        expected_sha256=model.MODEL_SHA256,
        code_prefix="model_",
        label=f"{model.MODEL_NAME} checkpoint",
        problems=problems,
        extra={"signature": model.MODEL_SIGNATURE},
    )


def _bpm_model(paths: DataPaths | None, problems: list[dict[str, str]]) -> dict[str, Any]:
    return _checkpoint(
        name=model.BEAT_MODEL_NAME,
        path=model.beat_model_path(paths) if paths else None,
        expected_size=model.BEAT_MODEL_SIZE,
        expected_sha256=model.BEAT_MODEL_SHA256,
        code_prefix="bpm_model_",
        label=f"{model.BEAT_MODEL_NAME} {model.BEAT_MODEL_CHECKPOINT} checkpoint (BPM analysis)",
        problems=problems,
        extra={"checkpoint": model.BEAT_MODEL_CHECKPOINT},
    )


def _paths(paths: DataPaths | None) -> dict[str, str] | None:
    if paths is None:
        return None
    return {
        "home": str(paths.home),
        "settings": str(paths.settings_file),
        "cache": str(paths.cache),
        "jobs": str(paths.jobs),
        "logs": str(paths.logs),
        "models": str(paths.models),
    }


def check(environ: Mapping[str, str] | None = None, *, check_cuda: bool = True) -> dict[str, Any]:
    started = time.monotonic()
    problems: list[dict[str, str]] = []

    paths: DataPaths | None
    try:
        paths = data_paths(environ)
    except HomeUnavailableError as error:
        paths = None
        problems.append(problem("home_unavailable", str(error)))

    versions = _package_versions(problems)
    with CudaProbe() as probe:
        # Importing torch takes seconds here and in the probe, so a CUDA build does both at once.
        if check_cuda and _is_cuda_build(versions["torch"]):
            probe.start()
        _import_packages(versions, problems)
        compute = _compute(probe if check_cuda else None)
    if not compute["cpu_available"] and "torch" in sys.modules:
        problems.append(problem("cpu_unavailable", "PyTorch cannot run a CPU computation."))
    model_info = _model(paths, problems)
    bpm_model_info = _bpm_model(paths, problems)

    return message(
        "readiness",
        ready=not problems,
        worker={
            "version": __version__,
            "python": platform.python_version(),
            "executable": sys.executable,
        },
        packages=versions,
        compute=compute,
        model=model_info,
        bpm_model=bpm_model_info,
        paths=_paths(paths),
        problems=problems,
        elapsed_ms=round((time.monotonic() - started) * 1000),
    )
