# Handoff

## 6 December 2026 · 0.7.0

Ian asked for output names made from the song title and the tempo change, and for a more compact Transform pane.

- **Output names.**
  - The suggested output is the title tag in lowercase words joined by hyphens, without a leading "The", "A" or "An", then the tempo change in percent, in the source's folder: "The Unforgettable Fire" at +7 % is `unforgettable-fire-7.wav`.
  - Slower is negative (`--12.5`). Two decimals at most. Accents on Latin letters are dropped and apostrophes join words. Other scripts are kept. The name stops at 80 characters, at a word boundary.
  - Without a title tag, the file name is used without a leading track number (`05 - `, `1-07. `).
  - The tempo change comes from the plan, so speed, BPM, time ratio and duration modes name the file the same way.
  - The name follows every change to the time settings. Choosing the same name in another folder keeps it following there. Any other name, including a cleared field, is kept as entered until a source is opened again.
  - `probe` reads the title from the container or the audio stream (`AudioInfo::title`, `title` in jobs and receipts). Tags that are not valid UTF-8 are ignored.
- **Two columns.** The Transform groups are laid out in pairs: Source and Preview, Time and Pitch, Processing and Output (`PairedColumns`, two columns from 760 px, one below that). The Preview slider has its own row. Processing lists its options without the form's label column. At the default size with the Plan pane open, everything fits without scrolling.
- Tests pass in Debug and Release. New cases cover the name rules (articles, apostrophes, accents, CJK and Hangul, track numbers, length, rounding), a tagged WAV followed through tempo, mode, folder and format changes, a name of one's own, and the job round trip of the title. The smoke test checks the one- and two-column arrangements.
- 0.7.0 is installed on Ian's machine and was checked by eye with "Smells Like Teen Spirit" open (`smells-like-teen-spirit-14.wav`).
- Running `AudioStretch.exe` from `build\windows-msvc-release\bin` fails with Qt's missing platform plugin error: the plugins are only staged by `installer\build.ps1`. Check the window from the installed app.

## 6 December 2026 · 0.6.0

Ian reported that 0.5.0 often had to be force-closed, that scrolling the page changed the dropdowns, that the maps were not useful, and that the clipping restart should be avoided. He also asked for fixed 16-bit 44.1 kHz and 24-bit 96 kHz output and for R3 Finer.

- **The "crashes" were hangs.** Windows logged eight `AppHangB1` events for 0.5.0 on 5 December, and no faults. Causes found and removed:
  - The mouse wheel changed the Rubber Band debug level spin box (and the dropdowns and the position slider) while scrolling the Transform pane. The level was saved. At levels 1 and 2 Rubber Band logs every block, and the window replaced its whole 64 KB log text for each queued update, which kept the GUI thread busy for the whole render.
  - The window now adds only the new log text (`logAppended`, 5,000-line limit). The debug level is no longer remembered and starts at 0.
  - `guardWheel`: dropdowns, spin boxes and sliders in the Transform pane take the wheel only after a click or Tab has focused them; otherwise the page scrolls.
  - `Player` closed sessions on the GUI thread, joining the producer, which could be in a seek, a decode from the start, or the 500 ms flush wait. Sessions now close on a reaper thread, and sessions are told apart by id, not by address.
  - The view model joined its previous source and beat threads when a new source or job opened. Replaced workers are now asked to stop and kept until they have.
- **Maps removed from the app.** Beat detection, **Even out tempo drift**, the job-maps text and Clear job maps… are gone. Opening a render job with maps is refused with a pointer to `audio-stretch-cli --job`. The CLI keeps `--timemap`, `--pitchmap`, `--freqmap`, `--steady-tempo` and `--detect-tempo`.
- **Clipping restart avoided.**
  - `probe` now measures integrated loudness (BS.1770-4 with EBU R128 gating, new `LoudnessMeter`) and sample peak. Both appear in the source summary, `AudioInfo`, jobs and receipts.
  - **Bring the source to −16 LUFS before stretching** (`transform.normalize`, CLI `--normalize`) applies that gain to the source before Rubber Band. A gain above 0 dB stops where the source peak would pass −1 dBFS. The plan summary shows the measured loudness and the gain.
  - **Ignore clipping (--ignore-clipping)** is the old clamp option with a clearer name. In the app, both start on (new settings keys `processing/normalize` and `processing/ignoreClipping`). The core and CLI defaults are unchanged.
- **Output presets.** **Always save as 16-bit, 44.1 kHz** and **Always save as 24-bit, 96 kHz** are remembered (`output/preset`). They exclude each other and fix the Samples list while on. They set `RenderRequest::output_rate` (CLI `--rate`). A lower rate is converted before the stretch, so Rubber Band runs at the kept rate. A higher rate is converted after it. Both use libswresample with a 64-tap filter.
- **R3 Finer** was already used for every render and preview (`OptionEngineFiner`). Rubber Band 4.0.0's command-line flag for it is `--fine`; there is no `--finer`.
- Tests pass in Debug and Release. New cases:
  - BS.1770 calibration at 44.1, 48 and 96 kHz (−3.01 and −20 LUFS references, silence, short input).
  - The normalization gain and its peak cap.
  - A normalized render that previously clipped, with no restart.
  - Conversion down (96 to 44.1 kHz) and up (44.1 to 96 kHz), checked by pitch and duration.
  - Player calls returning within 20 ms during rapid play, seek, restart and stop.
  - Presets, normalization and the refusal of jobs with maps in the view model, and the presets and the wheel guard in the smoke test.
- 0.6.0 is installed on Ian's machine and was launched from its Start shortcut. `installer	est.ps1` skips machines where AudioStretch is installed, so it was not rerun.

### Performance (0.6.0)

Release, the same i7-10700. Source: "Smells Like Teen Spirit" (`D:ll - Smells Like Teen Spirit.flac`, 285.4 s, 24-bit 96 kHz stereo FLAC, −13.0 LUFS, peak −1.6 dBFS), `--tempo-change 5 --normalize`, one run each:

| Command | Wall time | Result |
| --- | --- | --- |
| `--probe` (decode, frame count, SHA-256, loudness) | 2.05 s | |
| `--encoding 16 --rate 44100`, FLAC | 27.8 s | −2.96 dB source gain, no clipping restart, −16.4 LUFS, 271.776 s |
| `--encoding 24 --rate 96000`, FLAC (the source rate) | 92.5 s | −2.96 dB source gain, no clipping restart, −16.4 LUFS, 271.776 s |

Converting to 44.1 kHz before stretching makes the 16-bit preset 3.3 times faster than rendering at the source rate.

### Open points

- Octave ambiguity in the CLI's `--detect-tempo` remains.
- Setup is not code-signed.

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
