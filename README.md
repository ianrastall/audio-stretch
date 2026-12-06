# AudioStretch

Part of Titania. Changes the tempo, duration and pitch of an audio file with the Rubber Band R3 (Finer) engine and exports WAV or FLAC.

- Time by tempo change, speed multiplier, source and target BPM, time ratio or output duration.
- Pitch by semitones, cents or frequency ratio, with optional formant preservation.
- A live preview of the stretched sound before export. Changes to the settings are heard while it plays, and it switches to the original at the same point for comparison.
- The source's loudness (EBU R128) is measured when it opens. **Bring the source to −16 LUFS before stretching** leaves headroom, so a render rarely clips; **Ignore clipping** clamps what is left instead of starting the render again at a lower gain.
- **Always save as 16-bit, 44.1 kHz** or **Always save as 24-bit, 96 kHz** fixes the output format for every export. A lower rate is reached before the stretch, so it also renders faster.
- Playback of the last export.
- The CLI also renders time, pitch and frequency maps (`--timemap`, `--pitchmap`, `--freqmap`) and evens out tempo drift (`--steady-tempo`). The app no longer edits maps and refuses render jobs that carry them.
- Render jobs, render receipts and PowerShell replay scripts, which `audio-stretch-cli` can run again.
- Every export is checked against the expected duration and published only after a successful render. An existing file is replaced only after you approve it.

## Install

Run `AudioStretchSetup.exe` on 64-bit Windows 10 (1809 or later) or Windows 11. Setup installs for the current user without administrator rights and adds **AudioStretch** to Start. To keep it on the taskbar, right-click the running icon and choose **Pin to taskbar**.

Setup upgrades AudioStretch 0.2 and 0.3 (the Jupiter releases) in place. It removes their .NET and WinUI files, along with the bundled `rubberband-r3.exe` and `ffmpeg.exe`, which are no longer needed. On first start, AudioStretch copies the earlier time, pitch, output and folder preferences.

The CLI is installed beside the app:

```powershell
& "$env:LOCALAPPDATA\Programs\AudioStretch\audio-stretch-cli.exe" --help
```

## Build

```powershell
. D:\titania\toolchain\Enter-Toolchain.ps1
cmake --preset windows-msvc-release
cmake --build --preset windows-msvc-release
ctest --preset windows-msvc-release
.\installer\build.ps1
.\installer\test.ps1
```

The first configure builds FFmpeg, Rubber Band and their dependencies through vcpkg, which takes about 25 minutes. `build\windows-msvc-release\bin` holds the app, the CLI, the C ABI DLL, the library DLLs and the tests. Setup is written to `build\installer\AudioStretchSetup.exe`. See [architecture](docs/architecture.md), [handoff](HANDOFF.md) and [third-party dependencies](THIRD_PARTY.md).

AudioStretch is licensed under the GNU General Public License, version 3 or later ([LICENSE](LICENSE)), because it links Rubber Band (GPL-2.0-or-later).
