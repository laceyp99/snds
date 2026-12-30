# Setup

To use a release instead of building, see [Download](https://github.com/laceyp99/snds#download) in the README. This page
covers building SNDS from source on Windows 11 x64. The setup is three scripts: `bootstrap.ps1` (Python
worker and models), `build.ps1` (the app), `run.ps1` (launch). You do not activate a Python
environment or call Demucs yourself.

## Prerequisites

| Need | Notes |
|---|---|
| Windows 11 x64 | The only supported platform. |
| Windows PowerShell 5.1 | Installed with Windows. The scripts target it. |
| Git | To clone the repository. |
| [uv](https://docs.astral.sh/uv/getting-started/installation/) | Installs the pinned Python 3.11 and the worker packages. Open a new terminal after installing so it is on `PATH`. |
| CMake 3.22 or newer | On `PATH`, or the copy that comes with Visual Studio (the "C++ CMake tools for Windows" component). |
| Visual Studio 2022 or Build Tools 2022 | With the "Desktop development with C++" workload (MSVC, Windows SDK). |
| Internet during setup | The first configure downloads JUCE 8.0.15; bootstrap downloads PyTorch, the `htdemucs` checkpoint and the beat tracking checkpoint. Afterwards SNDS runs offline. |

If PowerShell refuses to run a script, run it as
`powershell -NoProfile -ExecutionPolicy Bypass -File scripts\<name>.ps1`.

### Hardware and storage

- **CPU path:** any 64-bit CPU. The target baseline is six cores and 16 GB of RAM; the times in
  [measured baselines](testing.md#measured-baselines) come from a faster machine.
- **GPU path (optional):** an NVIDIA GPU with a Windows driver 527.41 or newer. SNDS installs the
  CUDA 12.1 build of PyTorch, which brings its own CUDA runtime; you do not install the CUDA toolkit.
  Only NVIDIA GPUs accelerate separation. AMD and Intel GPUs use the CPU.
- **Graphics:** the artwork effects use OpenGL 3.2 or newer. Without it SNDS falls back to a CPU
  renderer, then to static artwork (see [Known limitations](known-limitations.md)).
- **Disk:**

| What | Size |
|---|---|
| Worker environment, CPU build (`worker\.venv`) | about 1.4 GB |
| Worker environment, CUDA build | about 4.4 GB |
| `htdemucs` checkpoint | 84 MB |
| beat tracking checkpoint | about 8 MB |
| JUCE source and the build tree (`build\`) | about 3.3 GB with both Debug and Release built |
| Each prepared song | about 5 GB per hour of audio: four float32 stereo stems, 1.4 MB per second (2:35 is about 220 MB, a 10 s clip about 14 MB) |

The cache is never trimmed automatically; see [the song cache](user-guide.md#the-song-cache).

## 1. Get the code and the worker environment

```powershell
git clone <repository URL> snds
cd snds
.\scripts\bootstrap.ps1
```

`bootstrap.ps1` defaults to `-Compute auto`. It selects **CUDA** when `nvidia-smi` reports
Windows driver 527.41 or newer and compute capability 5.x through 9.x for every NVIDIA adapter.
These architectures match the pinned PyTorch 2.1.2 CUDA 12.1 wheel. A failed query, an unknown
architecture, or a mixed supported/unsupported configuration selects **CPU**. Auto also selects
the CPU build if this shell has `CUDA_VISIBLE_DEVICES=-1`. To switch builds later, rerun
bootstrap with `-Compute cuda`. Clear the variable before running SNDS to use the GPU.
It then syncs `worker\.venv` from the committed `worker\uv.lock` with a uv-managed Python 3.11,
downloads both checkpoints into the data folder (checking their SHA-256), and runs a worker
readiness check. It is safe to re-run; a verified checkpoint is not downloaded again.

### CPU setup

```powershell
.\scripts\bootstrap.ps1 -Compute cpu
```

This forces the CPU build of PyTorch, even on a machine with an NVIDIA GPU. It is the reference
path and the fallback for everything else. Expect roughly 90 seconds on a fast connection (the
automatic CUDA setup took 77 seconds on the same connection: 25 s to install the packages and the
rest to download the two checkpoints).

### CUDA setup

```powershell
.\scripts\bootstrap.ps1 -Compute cuda
```

The CUDA build was validated on an RTX 4050 laptop GPU (driver 560.94, CUDA 12.1). Things to know:

- At the start of the app and before each job, the worker runs a small GPU computation in a
  throwaway process. **Only a GPU that passes is used**; otherwise SNDS uses the CPU and tells you.
- A GPU error in the middle of a job (`cuda_failed`, `out_of_memory`) stops that job and offers
  **Retry on CPU**.
- **Use the CPU only** (a checkbox next to Import) forces the CPU for new jobs.
- Switching builds later means running `bootstrap.ps1` again with the other `-Compute` value. It
  re-syncs the same `worker\.venv`; the models are kept.
- `-SkipModel` sets up the environment without downloading the checkpoints (the CI uses it).

### If bootstrap fails

| Symptom | Likely cause and fix |
|---|---|
| `uv` not found | Install uv, then open a new terminal. |
| Download errors | Re-run; a partial checkpoint is discarded and fetched again. Check the proxy or firewall. |
| `Model download failed` with a size or SHA-256 mismatch | The download was not the pinned checkpoint (often a proxy or captive portal page). The bad file is discarded; re-run on a clean connection. |
| CUDA reported unavailable or unhealthy in the app | Update the NVIDIA driver to 527.41 or newer, then use **Re-check**. The CPU still works. |

When asking for help, attach the output of `.\scripts\diagnostics.ps1` (see
[Diagnostics](diagnostics.md)).

## 2. Build

```powershell
.\scripts\build.ps1 -Config Release
```

The first run configures `build\` (Visual Studio 2022, x64). Add `-AppOnly` to skip the C++ tests.

The first build on a computer also downloads and compiles JUCE, which adds about 2 minutes. The result is kept in
`%LOCALAPPDATA%\snds-build` (about 180 MB for Release, plus 275 MB if you also build Debug), and every later
clone or worktree reuses it. JUCE is compiled once for each configuration, so the first Debug build after a Release
one adds about a minute. After that, a fresh Debug build takes about 20 seconds and a fresh Release build about 45.

A new JUCE version or a Visual Studio compiler update adds a new copy. Once a day, a build deletes copies that nothing
has used for 14 days. You can also delete the folder yourself at any time; the next build creates it again.

To keep JUCE inside `build\` instead, run CMake yourself with the command below (note the empty value at the end);
the scripts then reuse that setting.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DSNDS_JUCE_CACHE_DIR=
```

`Release` is recommended for playing; Debug (the default) is for development and runs slower. Debug and
Release are separate builds, so `scripts\test.ps1` (which uses Debug) compiles the app a second time.

Clone into an ordinary folder such as `C:\src\snds`. Under `%TEMP%`, MSBuild prints warning
`MSB8029` ("The Intermediate directory or Output directory cannot reside under the Temp directory");
the build still succeeds, but MSBuild warns because incremental builds are unreliable there.

## 3. Run

```powershell
.\scripts\run.ps1 -Config Release
```

The script waits until you close the window and then prints the exit code. Anything after the
script's own options goes to the app, for example `.\scripts\run.ps1 -Config Release --no-audio`
(never opens an audio device; handy on a machine without sound or for a first look).

Under the header buttons the window shows a worker status line. It reads "Checking the worker
environment..." and then "Worker ready: CPU (no usable NVIDIA GPU)" or "Worker ready: CUDA on
<GPU name>". If it says "The worker environment is not set up." or "...is incomplete.", or that a
model is not installed or is damaged, run `scripts\bootstrap.ps1` and press **Re-check**.
**Show details** has the full readiness report.

## Where SNDS keeps files

Everything lives under `%LOCALAPPDATA%\snds`. Set `SNDS_HOME` to use another folder.

Earlier builds used `SNDS_DATA_DIR`. Rename that environment variable to `SNDS_HOME` to keep
using the same folder. This version ignores `SNDS_DATA_DIR`; with only the old variable set,
it uses the default `%LOCALAPPDATA%\snds` folder.

Only one app instance can use a data folder at a time. A second launch shows a message and
leaves the running instance's preparation, cache and settings alone. Separate `SNDS_HOME`
folders can run independently. Automation exits with code 14 if ownership cannot be acquired;
check for another running instance or an unwritable folder. The empty `.snds.lock` file stays
in the folder after exit; its presence does not mean the app is still running.

| Folder or file | Contents |
|---|---|
| `models\` | The checkpoints (never in the repository). |
| `cache\` | One folder per prepared song: four stem WAVs, `artwork.*` and `song.json`. See [the song cache](user-guide.md#the-song-cache). |
| `jobs\` | Temporary working folders of running jobs; abandoned ones are cleaned at startup. |
| `logs\` | `app.log` (the app) and `worker.log` (the worker, when a command writes one). |
| `settings.json` | CPU-only choice, the audio output device, and up to 20 recent songs. No mix state is stored. |

Your original files are never copied or modified; SNDS refers to them by path and checks them by
size and SHA-256 content hash.

## Updating

Pull the new commit, then run `bootstrap.ps1` (it re-syncs the lockfile) and `build.ps1`. A song
prepared by an older, incompatible version shows as incompatible in **Song cache...** and can be
prepared again.

## Making a release

1. Set the new version in `project(SNDS VERSION ...)` in `CMakeLists.txt` and merge that to `main`.
2. Tag the merge commit `v<version>`, for example `v0.1.0`, and push the tag.
3. The `release` workflow runs Windows CI on the tagged commit, checks that the tag matches the
   project version, then builds the ZIP with `scripts\package.ps1`. It tests CPU setup from the
   extracted ZIP without downloading models before attaching the ZIP and its SHA-256 checksum
   to a draft release.
4. Download both files from the draft. [Verify the checksum](testing.md#release-zip), then try
   the app with the models installed before publishing the draft by hand.

`scripts\package.ps1` builds the same zip locally into `build\`. It holds `SNDS.exe`, the Visual C++
runtime DLLs, the worker project, `bootstrap.ps1` and the license notices.
