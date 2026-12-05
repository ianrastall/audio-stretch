# Handoff

## 5 December 2026 · 0.4.0

AudioStretch 0.4.0 is the Titania port of Jupiter AudioStretch 0.3.0, redesigned against `style.md` and continuing the `ianrastall/audio-stretch` history.

- Rubber Band 4.0.0 and FFmpeg 9.0.2 (LGPL build) are linked in-process through vcpkg. `rubberband-r3.exe`, `ffmpeg.exe`, the tool download catalog and the self-updater are gone.
- The license is now GPL-3.0-or-later.
- Feature parity with 0.3.0:
  - All five time modes, three pitch modes and formants.
  - The R3 processing options.
  - WAV float/24/16 and FLAC 24/16 output.
  - Playback.
  - Time, pitch and frequency maps.
  - Render jobs, receipts and replay scripts.
  - The Rubber Band reference and the CLI.
- Jobs and receipts written by 0.3.0 open unchanged.
- Playback uses miniaudio (WASAPI), because the toolchain's Qt kit has no Qt Multimedia.
- The installer keeps the Jupiter AppId and AppUserModelID. It deletes the Jupiter payload from the install folder before installing (titania-ui 0.3.0 `-DeleteFiles` and `-DeleteFolders`), so an upgrade leaves no .NET files behind.
- Tests pass in Debug and Release: core, core audio, C ABI, CLI, view models, offscreen app smoke and style check. `installer\test.ps1` passes.

### Open points

- The GitHub repository's default branch is still `master`; local `main` has not been pushed.
- titania-ui v0.3.0 is tagged locally. A clean build without `CMakeUserPresets.json` needs that tag on GitHub.
- Setup is not code-signed.

## Performance

Release build, Intel Core i7-10700 (8 cores, 16 threads), 5 December 2026. Corpus: a generated 180 s, 44.1 kHz, 16-bit stereo WAV (a four-note chord with vibrato, a 120 BPM click track and low-level noise; 31.8 MB), written by `tools/make-test-corpus.py`, audio SHA-256 `19cf0f4e8cce3d02dd5a1a86259dd77472c006a9f177b8100d918326e9ce2d8e`. Each render runs on one thread; the probe hashes on a second thread. Wall time of `audio-stretch-cli`, one run each after a warm-up:

| Command | Jupiter 0.3.0 (rubberband-r3.exe and ffmpeg.exe) | 0.4.0 (linked) |
| --- | --- | --- |
| `--probe` (decode, frame count, SHA-256) | — | 0.18 s |
| `--tempo-change 5`, WAV float | 24.13 s | 13.82 s (13.75 s repeated) |
| `--tempo-change 5 --pitch 2 --formant --encoding 24`, FLAC | 32.06 s | 19.76 s |
| `--pitch 3 --realtime`, WAV float | 30.44 s | 16.03 s |
| `--tempo-change 5 --draft` (short window) | — | 5.47 s |

- Peak working set of the `--tempo-change 5` render: 18 MB. Audio streams through in blocks and is never held whole.
- `AudioStretch.exe --smoke-test` offscreen (builds the window, opens Settings, the reference and the map editor, then exits): 248 ms cold, about 107 ms warm.
- The GUI thread never decodes, hashes, renders or writes files. Render progress and log output reach it as at most one queued update at a time.
