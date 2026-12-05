# Rubber Band R3 capability matrix

Generated from `docs/rubberband-r3-help.xml`, product version 4.0.0, and kept for AudioStretch 0.5.0, which links the Rubber Band 4.0.0 library from vcpkg instead of running `rubberband-r3.exe`. "Implemented" means AudioStretch reproduces the option's effect through the library with the same processing as the 4.0.0 command-line program (`main/main.cpp`): block size, study pass, start padding and delay, map application, clipping recovery and option flags.

| CLI option | Frontend status | Meaning |
| --- | --- | --- |
| `--time` | Implemented | Stretch to RATIO times the original duration. |
| `--tempo` | Implemented | Change tempo by MULTIPLIER, or from X to Y. |
| `--duration` | Implemented | Make the output approximately SECONDS long. |
| `--pitch` | Implemented | Raise pitch by SEMITONES; negative values lower it. |
| `--frequency` | Implemented | Multiply frequencies by RATIO. |
| `--timemap` | Implemented | Read a source-frame to target-frame key map from FILE. In the app, made automatically by **Even out tempo drift** (`--steady-tempo` in the CLI) or brought by a render job. |
| `--pitchmap` | Implemented | Read input-frame and semitone-offset pairs from FILE. CLI and render jobs; the app has no editor. |
| `--freqmap` | Implemented | Read input-frame and frequency-multiplier pairs from FILE. CLI and render jobs; the app has no editor. |
| `--fast` | Reference only: R2 outside this frontend | Use the lower-CPU R2 (Faster) engine. |
| `--fine` | Implemented | Use the higher-quality, higher-CPU R3 (Finer) engine. |
| `--formant` | Implemented | Preserve the formant envelope during pitch shifting. |
| `--centre-focus` | Implemented | Process two-channel audio together to preserve stereo center focus. |
| `--crisp` | Reference only: R2 outside this frontend | Select an R2 crispness preset. |
| `--realtime` | Implemented | Select the stretcher's real-time processing mode. |
| `--no-threads` | Reference only: R2 outside this frontend | Never use extra processing threads. |
| `--threads` | Reference only: R2 outside this frontend | Assume multiple CPUs and always allow extra threads. |
| `--no-transients` | Reference only: R2 outside this frontend | Use smooth transient handling instead of crisp phase resynchronization. |
| `--bl-transients` | Reference only: R2 outside this frontend | Band-limit transient phase resynchronization to extreme frequencies. |
| `--no-lamination` | Reference only: R2 outside this frontend | Disable phase lamination and use independent phase handling. |
| `--smoothing` | Reference only: R2 outside this frontend | Apply window presum and time-domain smoothing. |
| `--detector-perc` | Reference only: R2 outside this frontend | Use the percussive transient detector. |
| `--detector-soft` | Reference only: R2 outside this frontend | Use the soft transient detector. |
| `--window-long` | Reference only: R2 outside this frontend | Use a longer processing window. |
| `--window-short` | Implemented | Use a shorter processing window. |
| `--pitch-hq` | Implemented | In real-time mode, use slower high-quality pitch shifting. |
| `--ignore-clipping` | Implemented | Clamp clipped output samples instead of restarting at reduced gain. |
| `--loose` | Reference only: accepted no-op | Compatibility option; accepted and ignored. |
| `--precise` | Reference only: accepted no-op | Compatibility option; accepted and ignored. |
| `--debug` | Implemented | Select the library debug level. |
| `--quiet` | Implemented | Suppress progress and most informational output. |
| `--version` | Tool information/help | The Help > Rubber Band reference header and each render receipt name the linked library versions. |
| `--help` | Tool information/help | Help > Rubber Band reference shows the manual. |
| `--full-help` | Tool information/help | Help > Rubber Band reference shows the manual. |

“Full R3 frontend” means all meaningful R3 processing capabilities, including dynamic maps. It does not mean presenting R2-only options as effective R3 controls. Administration switches become help/tool information, while ignored compatibility switches stay documented rather than becoming enabled controls.
