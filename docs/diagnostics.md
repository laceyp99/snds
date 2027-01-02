# Diagnostics

When something fails on your machine, a diagnostics report lets someone else see the same
environment you do. There are two ways to make one. Both are read-only, both redact your user
folder, and **neither sends anything anywhere**. You decide whether to share the result.

| Use | When |
|---|---|
| `scripts\diagnostics.ps1` | Setup, bootstrap, build, or "worker not ready" problems, and anything before the app starts. |
| **Export diagnostics...** in the app | Problems while using SNDS (import, preparation, playback, devices, graphics). |

The release zip does not include the script; use **Export diagnostics...** for every problem there.

**Review the report before sharing.** Device names, custom paths and error messages can identify you.

## The report script

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\diagnostics.ps1 > diagnostics.txt
```

Run it from the repository root. It always finishes: a section that fails reports its own error
instead of stopping the script.

The sections, in order:

| Section | What it shows |
|---|---|
| Source | The git commit and how many files are uncommitted. |
| System | Windows version, CPU, RAM, every graphics adapter with its Windows driver version (for an NVIDIA 560.94 driver that reads `32.0.15.6094`), and the `nvidia-smi` line if there is an NVIDIA GPU. |
| Toolchain | Versions of uv, CMake, Visual Studio and the MSVC toolset, and PowerShell. |
| Data directories | The SNDS data folder and whether `SNDS_HOME` is set. |
| Model | Whether the `htdemucs` checkpoint is present and verified. |
| Worker environment | The worker's readiness check: Python, torch build, CUDA state, protocol version. |
| Settings | **Use the CPU only**, whether an output device was chosen, and the number of recent songs. |
| Cache | The number of cached songs, their sizes and statuses, and total disk use. |
| Logs | The log folder, number of files and total size. |
| App build | Whether the Debug and Release app and test executables are built. |

## Export diagnostics... in the app

Choose **Export diagnostics...** from the menu (top right). It is available while a song is open or after a
failure (the worker check, an import, or the audio device). The same button appears as an action on failures
that offer logs (a worker crash, a separation or validation error, an internal error, a song that
cannot be loaded). A "Save diagnostics" dialog suggests `snds-diagnostics-<date>-<time>.zip` in
your Documents folder. SNDS writes it in the background, shows it in Explorer, and a notice says
"Diagnostics saved to <path>."

The zip contains just `diagnostics.txt`. It covers System, Data directories, Model, Worker
environment, Settings, Cache and Logs, plus three sections that need the running app.

- **Application** shows SNDS and JUCE versions, the build and the worker folder.
- **Renderer** shows what the visuals are using (GPU or fallback) and why.
- **Audio device** shows the state, device names, sample rate and buffer size.

For automation, `SNDS.exe --export-diagnostics <file.zip>` writes the same zip after the first
readiness check and quits, without a dialog.

## What is redacted, and what is not

Both reports replace your user profile and local app data paths with `%USERPROFILE%` and
`%LOCALAPPDATA%`. They omit recent song titles and source paths, cache keys, song filenames,
detailed cache errors, artwork and audio. They include only known settings. Log filenames
and contents stay on disk because they can reveal which files you opened.

Check **SNDS home**, the app and worker locations, tool paths, device names and error messages.
For example, `D:\Pat\snds` still shows the name Pat. The report also lists your hardware
and software versions. Remove anything private from `diagnostics.txt` before you share it.
If you edit the extracted text, send that copy and keep the original zip private.

## How to send it

1. Run the script or export the zip. Open it and read it once.
2. Attach it to the bug report (an issue or a message to the person who gave you SNDS), together
   with what you did, what you expected, and what happened. Mention the song's format and length
   if the problem is about one file.
3. Do not post it publicly if you are not comfortable with the items above.

## Logs on disk

The logs are in `%LOCALAPPDATA%\snds\logs` (or `SNDS_HOME\logs`): `app.log` for the app and
`worker.log` for the worker. A viewer can block rotation by holding the active log or a
numbered archive open. When the active log fills up, a live tail can go quiet. Entries skipped
during a failed rotation are lost from the file. Close the viewer so rotation can resume.
If you see `app.log.rotating` or `worker.log.rotating`, it contains the previous active log
waiting to enter the numbered archives.

Failures also offer **Open logs folder**. If someone needs a log excerpt, check it for song
names and paths before sharing it. A job also writes the worker's error output to
`worker-stderr.log` in its folder under `jobs\`.
