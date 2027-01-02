# User guide

This page follows one song from import to playback. Button names are the ones in the app.

```mermaid
flowchart LR
    A[Import song...] --> B[Confirm artwork]
    B --> C[Preparing: separation takes a while]
    C --> D[Play]
    D --> E[Remix, A/B, Fullscreen]
    D -.-> F[Song cache...]
```

## The window

The window is a white room with two views. The **top bar** shows the open song's name, and
the **menu** button (three lines, top right) holds **Songs and import**, **Import song...**,
**Song cache...**, **Audio settings...**, **Export diagnostics...**, **Reset mix...** and
**Fullscreen visuals**.

**Songs view.** Shown when no song is open, while a song is imported, and when you choose **Songs
and import** from the menu (**Back to the player** returns):

- **Worker status:** one line such as "Worker ready: CUDA on <GPU name>" or "Worker ready: CPU
  (no usable NVIDIA GPU)", with **Show details** and **Re-check**.
- **Import area:** **Import song...**, a **Use the CPU only** checkbox, the progress and status
  text, and a **Recent songs** list with **Open**, **Locate...** and **Remove** buttons.

**Player.** Shown as soon as a song opens:

- In the middle, a **speaker** stands on the floor. The song's artwork is the woofer's round dust
  cap, and the cone moves with the drums and bass. Under it, one row: the **VISUALS** key (effects
  on or off), **Intensity**, and the fullscreen icon. Only when the original is unavailable, a line
  under that says why, with **Locate Original...**.
- The **(i)** beside the song's name in the top bar opens the **song card**: length, rate, mono or
  stereo and format, the tempo and where it came from, the device the stems were prepared on, the
  original's path (with **Show in folder**, or **Locate Original...** when it is missing), and how
  the visuals are drawn. Click anywhere else or press **Esc** to close it.
- Either side of the speaker, two **plates** hold the stem faders: Drums and Bass on the left,
  Other and Vocals on the right.
- The **bottom bar**: **Play**/**Pause**, **Stop** and **Loop** (round icons), the time, the seek
  slider, the **A | B** switch and the **FX** key. Keys that are on (Loop, FX, the side of A | B that
  plays) are filled with ink. **VISUALS** stays white: a dark eye when on, a grey eye with a line
  through it when off. Controls that cannot act yet (no song, no audio device) are
  greyed out. A short line under the slider appears only when something needs attention: a
  problem and its fix, a fallback output device, dropouts, or why the Original is unavailable.
- **Floating panels** open just above the bottom bar and lie over the plates and the speaker (nothing
  shrinks): the shared effects (opened by **FX**) or one stem's controls (opened by that stem's
  **More**). One is open at a time. Close it with the **x** in its corner, the same key again, or
  **Esc**. While a panel covers the artwork, the artwork holds still.

## Import a song

1. Press **Import song...** and choose a WAV or MP3. The file must be mono or stereo, 8 to
   192 kHz, and at most 30 minutes long. WAV must be 16, 24 or 32-bit PCM or 32-bit float.
   Anything else is refused with a sentence saying why and what to do.
2. **Artwork.** SNDS looks for a cover picture inside the file (an MP3's ID3 tag, or an ID3 chunk
   in a WAV).
   - Found: "Artwork found in ...". Press **Use this**, **Choose image...** (PNG, JPEG or GIF), or
     **Use default artwork**.
   - Not found: "No artwork found in ...". Choose an image or press **Use default artwork**, a
     generated cover with a colour picked from the song.
3. Preparation starts. A song that is already prepared skips steps 2 and 3 and opens straight away.

SNDS never changes or copies your file. It refers to it by path and remembers its size and
content hash.

## While it prepares

The status line names the stage. First "Checking <file>" and "Reading the file", then the artwork
question ("Confirm the artwork for <file>"), then "Preparing <file>" with "Starting the worker"
and six numbered steps: "Reading the audio (1 of 6)", "Separating stems", "Aligning stems",
"Detecting the tempo", "Checking the result" and "Saving the song". Separation is the long one.
The estimate reads "about X left in this step" and shows the time spent so far, with "GPU" or
"CPU". It is per step on purpose, because the total is not predictable. [Measured times](testing.md#measured-baselines) give a feel for it.

- **Listen** plays your file, as it is, while you wait. It never starts by itself, and it does not make the
  stems ready any sooner. Press **Stop listening** to end it. If another song is open it pauses, keeping its place
  and its mix; playing it ends listening. When the prepared song opens while you listen, it carries on from
  about the same time. Cancelling, a failed step and a lost audio device also stop it.
- **Cancel** stops the worker right away, removes the unfinished files, and leaves nothing
  playable behind. Your original is untouched.
- Only one song is prepared at a time. Import is disabled until it finishes.
- The CUDA GPU is used automatically when the worker confirms it works. **Use the CPU only** forces
  the CPU. If the GPU fails in the middle of a job, press **Retry on CPU**.
- When it finishes, **Play** appears and the taskbar button flashes if SNDS is in the background.

If a step fails, a banner shows one sentence, the next step, and buttons such as **Try again**,
**Choose another file**, **Open logs folder**, or **Export diagnostics...**. **Show details**
has the technical text.

## Play and compare

- **Play/Pause**, **Stop**, and the seek slider move every stem and the original together.
  **Loop** (the arrows beside Stop) repeats the song; it is filled while it does.
- The **A | B** switch chooses **A**, Stem Mix (the four stems through your mix), or **B**, the
  Original (your source file at the same position); the side that plays is filled. Switching is
  click-free and does not change your mix settings. While B plays, or there is no working audio
  output, the stem plates and the controls in the FX and stem panels fade: they still work, and
  apply when the mix is heard again. The FX panel's note says why.
  Both modes share final output protection at -0.3 dBFS, so peaks above that ceiling are reduced.
- Before enabling Original, SNDS checks the source file's size and SHA-256 in the background,
  then checks alignment. You can play the song meanwhile. A changed or unreadable original
  disables A/B while its prepared stems remain playable.
- If the original moved or changed, Stem Mix still plays. The **A | B** switch is greyed out, and
  the player says "Original unavailable." with the reason. Press
  **Locate Original...** and pick the file. SNDS checks its size and hash, so a different file
  is refused.
- **Audio settings...** (in the menu) opens a window to pick the output device, sample rate and buffer size. If
  the device disappears, playback stops and keeps its position; **Reconnect** (in that window, and
  on the error banner) brings it back.

The audio always plays at the song's speed. Changing the tempo (below) never retimes the music.

## Remix

New songs always start with the default mix: stems at 0 dB, the master at -3 dB (four stems summed
at unity can be louder than the original, so this keeps the limiter out of the way), centered, no
cuts, no effect sends, nothing
muted or soloed. **The mix is not saved.** Closing the song or the app loses it.

Each **stem** has, top to bottom:

- A **gain** fader, -infinity to +6 dB, drawn as a column of lights: tan up to the fader's
  setting, lit solidly up to the stem's peak, and a thin dark bar for the setting. The lit part is a
  meter: green, then yellow from -12 dBFS, then red from -6 dBFS.
  The value is under it.
- **M** (mute) and **S** (solo). While any stem is soloed, only soloed stems play.
- **More** opens that stem's panel with five knobs: **Pan** (the arc grows left or right from the
  middle), **Low cut** (20 Hz to 1 kHz, off at the left end), **High cut** (500 Hz to 20 kHz, off at
  the right end), **Reverb send** and **Delay send**. The stem names along its top switch to another
  stem. **More** stays lit for the stem that is open.

The **FX** key opens the **shared effects** panel:

- **Reverb return**: how much of the shared reverb comes back into the mix.
- **Division**: a five-position selector for the delay time (1/4, 1/8, 1/8D for dotted 1/8, 1/8T
  or 1/16). The positions are printed around it.
- **Feedback**: 0 to 100 %, how much of each echo is fed back for the next. 100 % is the longest
  tail that stays safe: the echoes still fade, they never build into a howl.
- **Delay return**: how much of the shared delay comes back into the mix.

The **Reverb send** and **Delay send** in a stem's panel are different controls: they set how much
of that one stem goes into the shared reverb or delay. The returns above set how loud the shared
effect is in the mix, for every stem at once.
- **Tempo**: 20 to 400 BPM in the display. Type a value and press Enter, use **×½** or **×2** for
  half or double time, or **Detected** to go back to the detected tempo (it is greyed out while the
  tempo is already the detected one). A note under it says where the tempo came from ("Detected from
  the song", "Set by you (detected: 120)", or "Not detected: using 120 BPM until you set one"). The
  tempo you set is saved with the prepared song. The tempo changes only the delay timing and the
  visuals.
- **Master**: the master gain knob, the output meter, and a limiter indicator ("Limiter idle", or
  "Limiter -3.0 dB" while it works). While the limiter works, the **FX** key shows a red dot, even
  with the panel closed. The indicator describes limiting inside Stem Mix.
  A final safety limiter after sample-rate conversion keeps both Stem Mix and Original at or below
  -0.3 dBFS. Its additional gain reduction is not shown by this indicator.
- **Reset mix** (also in the menu) puts every control back to its default.

Knobs turn with a vertical or horizontal drag.

### Keyboard

Every control can be used without a mouse. On a focused slider:

| Key | Does |
|---|---|
| Left/Right or Up/Down | Fine step |
| Shift+arrow, Page Up/Page Down | Coarse step |
| Home / End | Minimum / maximum |
| Enter | Type an exact value, for example `-6`, `35%`, `L30`, `1/8T`, `128 bpm` |
| Delete or Backspace | Back to the default |

Space presses a focused button or switch.

## Artwork and fullscreen

The artwork reacts to the post-fader audio of each stem: **drums** give rhythmic pulses, **bass**
scale and depth, **vocals** glow, **other** texture, and **pan** shifts the picture slightly and
brightens the panned side. The **VISUALS** key turns this off (the artwork becomes still, audio
is not affected), **Intensity** sets how strongly it reacts, and **Original** mode always shows
the still artwork.

The song card's **Visuals** line says what is drawing the artwork: "GPU" (with the GPU name and
frame rate), "CPU (no GPU effects)" or "still artwork", and why if it fell back. If
OpenGL is missing or breaks, SNDS falls back automatically (GPU, then CPU renderer, then static
artwork) and shows a notice once. Audio keeps playing.

**Fullscreen** fills the screen with the visuals, a top bar (the song name, the "Visuals:" status
and the **Exit fullscreen (Esc)** button) and a bottom bar (**Play**/**Pause**, a seek slider, the
time, **Effects** and **Intensity**). To leave, press **Esc** or the exit button. In fullscreen,
**Space** plays or pauses, **Left/Right** seek 5 seconds, and **Home** returns to the start.

## Recent songs

The Recent songs list holds up to 20 songs, newest first. Select a row, then press **Open** (or
Enter). A song whose stems are in the cache opens from it, even if the original moved; its row
adds "original not found". A song that is not in the cache says "Not prepared on this computer.
Opening prepares it.", or "Not prepared and the original is missing. Locate it or remove." when
the file is gone too. **Locate...** finds the original, and **Remove** forgets the row without
touching the cache.

## The song cache

Prepared songs reopen without running separation again. Source identity and alignment checks
run in the background; their time depends on the original's size and storage speed. Songs live in
`%LOCALAPPDATA%\snds\cache`. If you reimport a damaged or incompatible song, SNDS keeps
the old package until the replacement passes validation. Cancelling or failing preparation
leaves the previous package in place. After a successful swap, the new song uses the
artwork you just chose and the newly detected tempo. Previous BPM edits are lost.

If SNDS cannot move the previous song aside, close SNDS and check the cache folder in
File Explorer. A folder ending in `.previous` is a backup. If a folder with the same name
without that suffix also exists, move the backup somewhere safe outside the cache before
retrying the import. If only the backup exists, leave it in place and restart SNDS so it
can restore the song.

**Song cache...** lists every folder in the cache: playable songs (length, size, prepared date),
entries made by another SNDS version, and damaged ones, each with the reason. The summary shows
how many songs there are and how much disk space they use.

- **Open** opens a playable song from the cache.
- **Verify** scans the selected song's stem headers and audio samples in the background, and
  compares saved content hashes when present. Playback remains available and no files are changed.
  New preparations save hashes. Older songs can pass the audio checks but cannot be confirmed
  unchanged; delete and reimport one if you want saved checksums. A failed check identifies the
  stem and suggests re-preparation.
- **Delete** removes the selected entry, asking first for a playable song.
- **Clear cache...** removes every entry after asking.
- Deleting or clearing the song that is open closes it first.

A song uses about 5 GB per hour of audio (four float32 stereo stems); a 3-minute song is about 250 MB.

## When something goes wrong

Every failure shows what happened and what to do next. For environment problems, run
`scripts\diagnostics.ps1`; for anything else, use **Export diagnostics...**. See
[Diagnostics](diagnostics.md). Limits of the alpha are listed in
[Known limitations](known-limitations.md).
