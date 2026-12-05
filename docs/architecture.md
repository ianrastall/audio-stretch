# AudioStretch architecture

| Target | Links | Responsibility |
| --- | --- | --- |
| `core` | Standard library, FFmpeg, Rubber Band, nlohmann/json | Model, plans and maps, decoding and encoding, rendering, jobs and receipts |
| `core_c` | `core` | Versioned C ABI (`audiostretch_c.dll`) for consumers outside this repository |
| `cli` | `core` | `audio-stretch-cli`: probe, plan, render and replay jobs |
| `services` | `core`, Qt Core, miniaudio | `Player`: WASAPI playback fed by the core's decoder |
| `viewmodels` | `core`, `services`, Qt Core and Gui | `MainViewModel` and `MapsViewModel` |
| `app` | `viewmodels`, `titania::ui`, `titania::ui_docking`, Qt Widgets | `AudioStretch.exe` |

The AppUserModelID is `Jupiter.AudioStretch` and the setup AppId is `EA049E32-11ED-4EFA-B053-242223FC0D3E`, both kept from the Jupiter releases. Settings live under `HKCU\Software\Titania\AudioStretch`. On first start the app copies selected values from `%LOCALAPPDATA%\Jupiter\AudioStretch\settings.json` and then never reads that file again.

## Core

- `transform`: converts the time and pitch settings to a time ratio and a frequency ratio, and binds, validates, imports and exports maps. Ported from the Jupiter Rust core, with its tests.
- `media`: `AudioReader` decodes the first audio stream with FFmpeg and converts it to interleaved float. `AudioWriter` writes WAV (RF64 when needed) or FLAC, with triangular dither for integer output. `probe` decodes the whole file to count frames and hashes it with SHA-256 on a second thread.
- `render`: reproduces `rubberband-r3`'s processing from Rubber Band 4.0.0's `main/main.cpp`:
  - 1024-frame blocks with a study pass in offline mode.
  - Start padding and delay compensation in real-time mode.
  - Key-frame maps and pitch scale changes at block boundaries.
  - Clipping recovery, which restarts at a reduced gain with a floor of 0.75.
  - The same option flags.

  The render writes to a `.audiostretch-XXXXXXXX` folder beside the output. It validates the output duration and checks that the source and destination are unchanged. It then publishes with `MoveFileExW`, replacing an existing file only when the request allows it. The result is a receipt (schema 2) holding the request, the plan, the source identity and the library versions.
- `job`: the Jupiter job and receipt JSON schema (snake_case keys, enums as numbers), PowerShell-quoted CLI commands, and replay scripts. Opening a job never enables overwrite.

## View models and app

`MainViewModel` keeps each field's typed text and recomputes the plan through the core after every change. Probing, rendering and file writes run on `std::jthread`s and report back through queued calls. Render progress and log lines are coalesced into one queued update. The window has three panes:

- **Transform** (centre): source, time, pitch, maps, processing and output.
- **Plan**: summary, warnings and the equivalent CLI command.
- **Log**: Rubber Band messages and render results.

Plan and Log can be closed and reopened from View.

## Tests

| Test | Covers |
| --- | --- |
| `core.version` | The Qt-free core |
| `core.transform` | Conversions, map validation and import, job round-trips and legacy jobs |
| `core.audio` | Constant and mapped renders, formant envelope, clipping, debug level 3 consent, receipt replay, formats, Unicode paths, overwrite and alias protection, cancellation |
| `c_abi.session` | Probe, plan, render, cancel and overwrite through the C ABI from a C caller |
| `cli.version` | The CLI reports the project version |
| `viewmodels.main` | Field errors, conversions, maps, render, jobs and receipts, Jupiter settings import, the reference text |
| `app.smoke` | The window, panes, menus, maps editor, reference and Settings, offscreen |
| `style.check` | `app`, `viewmodels` and `services` follow the Titania style rules |
