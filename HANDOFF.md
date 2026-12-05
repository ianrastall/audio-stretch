# Handoff

## 5 December 2026 · 0.5.0

Ian asked for two things after the port. The first was a reliable preview of the stretch before exporting, with a comparison against the original. The second was automatic maps, because a person cannot be expected to know what they are.

- **Preview.**
  - The Transform pane has a Preview group: **Stretched**, **Original**, **Stop** and a position slider. The Audio menu has Preview stretched (Ctrl+P), Preview original (Ctrl+Shift+P), Switch between original and stretched (Ctrl+B), Play output and Stop playback (Ctrl+.).
  - The preview plays the source through the R3 real-time engine (`StretchStream`) and follows every settings change while it plays. Switching between original and stretched keeps the place in the source.
  - Dropouts are counted in the status bar.
- **Maps are automatic.**
  - The map editor, `MapsViewModel` and Edit maps (Ctrl+M) are gone.
  - The beat is found after a source opens (`analyze_tempo`). It is shown in the Time group, and a reliable beat fills in the source BPM.
  - **Even out tempo drift** builds a time map that moves each beat onto an even grid at the average tempo. The time setting still sets the speed and the length.
  - Maps from render jobs still render. They are listed in the Plan pane and removed with Clear job maps…. A steady-tempo job rebuilds its map from the beat, so it follows later changes to the settings.
  - The CLI keeps `--timemap`, `--pitchmap` and `--freqmap`, and adds `--detect-tempo <audio>` (JSON) and `--steady-tempo`.
- Calibration on 81 tracks (Nirvana albums, live sets and Cocteau Twins, mostly 24-bit/96–192 kHz) and on the generated corpus:
  - Plain spectral flux locked onto the corpus's 5 Hz pitch sweep at 150 BPM instead of its 120 BPM clicks. Vibrato suppression (SuperFlux) alone did not change that.
  - A beat is now reliable only when at least 55 % of the strongest onset energy falls on the beats or halfway between them. Chance is about 40 %, and correctly tracked songs score 0.71 to 0.96.
  - With that check, the corpus, "School" (live, tracked at 111 instead of about 160 BPM) and "Blind Dumb Deaf" are reported as having no steady beat.
  - Tracks with a steady drum machine read as steady: "The Hollow Men" is 108.2 BPM, drifting 0.013 s.
  - Rendering "Smells Like Teen Spirit" at +5 % with the tempo evened out took its measured tempo from a 110–120 BPM range to 122.2–123.9 BPM. The drift fell from 0.9 s to 0.012 s, and the length was unchanged.
- Tests pass in Debug and Release:
  - New `services.player`, on miniaudio's null device.
  - New beat, steady-tempo, stream and 96 kHz preview cases in `core.audio`.
  - New view-model cases for the beat, steady tempo and preview settings.

### Open points

- Octave ambiguity: some fast songs are reported at half tempo, such as "Love Buzz" (live) at 76.9 BPM. Evening out still works at that level, but the BPM field shows the half tempo. The preview makes a wrong BPM conversion audible before export.
- `main` is the GitHub default branch. `master`, `jupiter` and `legacy-wpf` keep the earlier code.
- Setup is not code-signed.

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

## Performance

Release build, Intel Core i7-10700 (8 cores, 16 threads), 5 December 2026. Corpus: a generated 180 s, 44.1 kHz, 16-bit stereo WAV (a four-note chord with vibrato, a 120 BPM click track and low-level noise; 31.8 MB), written by `tools/make-test-corpus.py`, audio SHA-256 `19cf0f4e8cce3d02dd5a1a86259dd77472c006a9f177b8100d918326e9ce2d8e`. Each render runs on one thread; the probe hashes on a second thread. Wall time of `audio-stretch-cli`, one run each after a warm-up:

| Command | Jupiter 0.3.0 (rubberband-r3.exe and ffmpeg.exe) | 0.4.0 (linked) | 0.5.0 |
| --- | --- | --- | --- |
| `--probe` (decode, frame count, SHA-256) | — | 0.18 s | — |
| `--tempo-change 5`, WAV float | 24.13 s | 13.82 s (13.75 s repeated) | 13.85 s |
| `--tempo-change 5 --pitch 2 --formant --encoding 24`, FLAC | 32.06 s | 19.76 s | — |
| `--pitch 3 --realtime`, WAV float | 30.44 s | 16.03 s | — |
| `--tempo-change 5 --draft` (short window) | — | 5.47 s | — |
| `--detect-tempo` | — | — | 0.46 s |

- Peak working set of the `--tempo-change 5` render: 18 MB. Audio streams through in blocks and is never held whole.
- `AudioStretch.exe --smoke-test` offscreen (builds the window, opens Settings and the reference, checks the idle preview controls, then exits): about 102 ms warm in 0.5.0 (107 ms in 0.4.0).
- 0.5.0 on real recordings: `--detect-tempo` of "Lithium" (257 s, 24-bit/192 kHz FLAC) takes 3.45 s, and the 13 Nevermind tracks take 1.9 to 5.3 s each. "Smells Like Teen Spirit" (300 s, 192 kHz) at `--tempo-change 5` renders in 185.3 s plain and 207.0 s with `--steady-tempo`, including 4.3 s of beat detection.
- Preview stream throughput, measured by the opt-in `core_tests "[.perf]"` with `AUDIOSTRETCH_PERF_SOURCE` set (multiple of real time for 60 s of output):

  | Mode | Corpus, 44.1 kHz | "Smells Like Teen Spirit", 192 kHz previewed at 48 kHz | Same at 192 kHz (before conversion) |
  | --- | --- | --- | --- |
  | Original | 3711× | 172× | 189× |
  | Tempo +5 % | 12.7× | 10.7× | 1.6× |
  | Tempo +5 %, pitch +2, formants | 10.3× | 9.0× | 1.3× |
  | Pitch +3, high quality | 9.7× | 8.6× | 1.3× |

  Stretching at 192 kHz left too little headroom, so previews of sources above 48 kHz are converted to 44.1 or 48 kHz first. Renders keep the source rate.
- The player keeps 200 ms ahead of the device. It starts or resumes after 60 ms are buffered, fades 5 ms out before a cut and 10 ms in after it. A ratio change is heard within about 200 ms. In Release `services.player` plays at half speed, switches, seeks and changes speed without a dropout in 20 of 20 runs. In Debug, unoptimized Rubber Band at double speed drops 2 or 3 blocks in some runs.
- The GUI thread never decodes, hashes, renders or writes files. Render progress and log output reach it as at most one queued update at a time.
