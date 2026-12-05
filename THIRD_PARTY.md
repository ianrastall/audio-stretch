# Third-party dependencies

AudioStretch is released under the GNU General Public License, version 3 or later ([LICENSE](LICENSE)), because it links Rubber Band, which is GPL-2.0-or-later.

| Dependency | Use | License and upstream |
| --- | --- | --- |
| Rubber Band Library 4.0.0 | Time stretching and pitch shifting (R3 engine), linked as `rubberband-3.dll` | GPL-2.0-or-later. [Source](https://github.com/breakfastquay/rubberband) |
| FFmpeg 9.0.2 (libavcodec, libavformat, libavutil, libswresample) | Decoding, resampling and WAV/FLAC encoding, linked as separate DLLs | LGPL-2.1-or-later; built without GPL or nonfree parts. [Source](https://ffmpeg.org/releases/) |
| libsamplerate 0.2.2 | Resampler used by Rubber Band | BSD-2-Clause. [Source](https://github.com/libsndfile/libsamplerate) |
| SLEEF 3.9.0 | Vectorized math and FFT used by Rubber Band | BSL-1.0. [Source](https://github.com/shibatch/sleef) |
| miniaudio 0.11.25 | WASAPI playback | Public domain (Unlicense) or MIT-0. [Source](https://github.com/mackron/miniaudio) |
| nlohmann/json 3.12.0 | Render jobs and receipts | MIT. [Source](https://github.com/nlohmann/json) |
| Qt 6.12.x | Core, Gui, Widgets | LGPL-3.0. [Qt open-source licensing](https://www.qt.io/licensing/open-source-lgpl-obligations) |
| Qt Advanced Docking System 4.5.0 | Docked panes, through titania-ui | LGPL-2.1. [Source](https://github.com/githubuser0xFFFF/Qt-Advanced-Docking-System) |
| titania-ui v0.3.0 | Shared theme, settings, icons, build and installer tooling | The Unlicense |
| Catch2 v3 | Tests, through the vcpkg manifest | BSL-1.0. [Source](https://github.com/catchorg/Catch2) |
| vcpkg | Build-time dependency resolution | MIT. [Source](https://github.com/microsoft/vcpkg) |

The vcpkg manifest (`vcpkg.json`) and its pinned baseline give the exact port versions and build options. Setup ships every LGPL and GPL library as a separate DLL. Its `licenses` folder holds the GPL-3.0 and LGPL-3.0 texts, this file, and the copyright file of each shipped vcpkg port (`<port>-copyright.txt`). The versioned Qt sources are available from the [Qt release archive](https://download.qt.io/archive/qt/6.12/). Setup also includes the x64 Microsoft Visual C++ runtime from the toolset's redistributable folder.

`docs/rubberband-r3-help.xml`, shown by Help > Rubber Band reference, was written for this project from the Rubber Band 4.0.0 help output and source.
