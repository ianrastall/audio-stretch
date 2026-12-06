# AudioStretch architecture

| Target | Links | Responsibility |
| --- | --- | --- |
| `core` | Standard library, FFmpeg, Rubber Band, nlohmann/json | Model, plans and maps, decoding and encoding, loudness, rendering, beat detection (CLI), the preview stream, jobs and receipts |
| `core_c` | `core` | Versioned C ABI (`audiostretch_c.dll`) for consumers outside this repository |
| `cli` | `core` | `audio-stretch-cli`: probe, detect the tempo, plan, render and replay jobs |
| `services` | `core`, Qt Core, miniaudio | `Player`: WASAPI playback of files and live previews, fed by the core's preview stream |
| `viewmodels` | `core`, `services`, Qt Core and Gui | `MainViewModel` and the reference text |
| `app` | `viewmodels`, `titania::ui`, `titania::ui_docking`, Qt Widgets | `AudioStretch.exe` |

The AppUserModelID is `Jupiter.AudioStretch` and the setup AppId is `EA049E32-11ED-4EFA-B053-242223FC0D3E`, both kept from the Jupiter releases. Settings live under `HKCU\Software\Titania\AudioStretch`. On first start the app copies selected values from `%LOCALAPPDATA%\Jupiter\AudioStretch\settings.json` and then never reads that file again.

## Core

- `transform`: converts the time and pitch settings to a time ratio and a frequency ratio, and binds, validates, imports and exports maps. Ported from the Jupiter Rust core, with its tests.
- `media`: `AudioReader` decodes the first audio stream with FFmpeg and converts it to interleaved float. `AudioWriter` writes WAV (RF64 when needed) or FLAC, with triangular dither for integer output. `probe` decodes the whole file to count frames and hashes it with SHA-256 on a second thread.
- `render`: reproduces `rubberband-r3`'s processing from Rubber Band 4.0.0's `main/main.cpp`:
  - 1024-frame blocks with a study pass in offline mode.
  - Start padding and delay compensation in real-time mode.
  - Key-frame maps and pitch scale changes at block boundaries.
  - Clipping recovery, which restarts at a reduced gain with a floor of 0.75, unless `--ignore-clipping` (`transform.clamp`) is set.
  - The same option flags.

  Two steps are added around it. With `transform.normalize`, the source is multiplied by the gain that brings its integrated loudness to −16 LUFS; a gain above 0 dB stops where the source's sample peak would pass −1 dBFS. With `output_rate` below the source rate, the source is converted with libswresample (64-tap filter) before the stretch, so the stretch runs at the kept rate; above it, the stretched audio is converted before encoding.
- `loudness`: `LoudnessMeter`, BS.1770-4 integrated loudness with EBU R128 gating (K-weighting designed per sample rate, 400 ms blocks every 100 ms, −70 LUFS absolute and −10 LU relative gates) and sample peak. `probe` measures both while it decodes, so they are in every `AudioInfo`, job and receipt.
  The render writes to a `.audiostretch-XXXXXXXX` folder beside the output. It validates the output duration and checks that the source and destination are unchanged. It then publishes with `MoveFileExW`, replacing an existing file only when the request allows it. The result is a receipt (schema 2) holding the request, the plan, the source identity and the library versions.
- `job`: the Jupiter job and receipt JSON schema (snake_case keys, enums as numbers), PowerShell-quoted CLI commands, and replay scripts. Opening a job never enables overwrite. `transform.steady_tempo` records that the time map was made from the beat.
- `tempo`: beat tracking after Ellis (2007):
  - An onset envelope from log-band spectral flux (40 bands, 30 Hz to 11 kHz, hops of about 5 ms).
  - A tempo from its autocorrelation, weighted towards 120 BPM.
  - Beats by dynamic programming, refined to sub-hop positions.

  The beats are smoothed over two bars by a local line fit. The result is reliable when at least 16 beats are regular, periodic and within a tempo range of 1.35. `steady_tempo_map` moves the smoothed beats onto an even grid at the average tempo, scaled by the plan's time ratio, with the first and last beat fixed. So the intro, the ending and the duration are unchanged.
- `stream`: `StretchStream` stretches a source as it is read, with the R3 real-time engine, for previews. It follows a list of segments (time and frequency ratio from a source frame on) made from the plan, so time and pitch maps are heard too. Ratios and formants change in place. Switching to the original, or changing the window, pitch quality or channel handling, restarts at the current position with a 10 ms fade-in. Sources above 48 kHz are converted to 44.1 or 48 kHz first, which keeps a 192 kHz preview about nine times faster than real time.

## View models and app

`MainViewModel` keeps each field's typed text and recomputes the plan through the core after every change. Probing, rendering and file writes run on `std::jthread`s and report back through queued calls. A worker that is replaced while it runs is asked to stop and kept until it has, so the GUI thread never joins a running worker. A playing preview receives the new plan's segments after each change. The log reaches the window as appended text (`logAppended`), never as the whole log, because Rubber Band's diagnostics can produce a line per block. The output presets set the request's encoding and `output_rate`; the debug level is not remembered between sessions.

`Player` runs a producer thread at above-normal priority that keeps 200 ms of audio in a ring buffer ahead of the device callback. It records which source position each buffered frame came from, so the position it reports is the one being heard. A seek or a restart asks the callback to fade the next 5 ms out and drop the rest of the buffer, and then continues from the heard position. Playback stays silent until 60 ms are buffered, and any later shortfall is counted as a dropout. Closing a session (joining its producer, which may be in a seek or a decode, and closing the device) happens on a reaper thread, never on the GUI thread. Tests use miniaudio's null device, which consumes audio at the same pace without sound. Render progress and log lines are coalesced into one queued update. The window has three panes:

- **Transform** (centre): source, preview, time, pitch, processing and output, in pairs side by side when the pane is at least 760 px wide and in one column otherwise (`PairedColumns`). The output file name follows the source's title tag and the tempo change (`outputStem`) until a name of one's own is entered. It scrolls with the mouse wheel over its dropdowns, spin boxes and sliders; they take the wheel only once a click or Tab has focused them (`guardWheel`).
- **Plan**: summary (with the loudness gain and output rate), warnings and the equivalent CLI command.
- **Log**: Rubber Band messages and render results.

Plan and Log can be closed and reopened from View.

## Tests

| Test | Covers |
| --- | --- |
| `core.version` | The Qt-free core |
| `core.transform` | Conversions, map validation and import, job round-trips and legacy jobs, preview segments |
| `core.audio` | Constant and mapped renders, formant envelope, clipping, debug level 3 consent, receipt replay, formats, Unicode paths, overwrite and alias protection, cancellation, beat detection on steady, drifting, noisy and silent signals, steady-tempo renders, reader seeking, the preview stream at 44.1 and 96 kHz, BS.1770 calibration at 44.1, 48 and 96 kHz, the normalization gain and its peak cap, a normalized render without a clipping restart, conversion to a lower and a higher output rate |
| `c_abi.session` | Probe, plan, render, cancel and overwrite through the C ABI from a C caller |
| `cli.version` | The CLI reports the project version |
| `services.player` | Playback to the end, seeking, switching between original and stretched at the heard position, live speed changes, dropouts and open failures, play, seek, settings and stop returning within 20 ms while sessions close elsewhere, on the null device |
| `app.smoke` | The window, panes, menus, preview controls, output presets, the wheel guard, reference and Settings, offscreen |
| `style.check` | `app`, `viewmodels` and `services` follow the Titania style rules |
