# Builds build\installer\AudioStretchSetup.exe from the Release preset.
# Run inside D:\titania\toolchain\Enter-Toolchain.ps1 after building windows-msvc-release.
param([string] $Preset = 'windows-msvc-release')

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'app.ps1')
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root "build\$Preset"
$bin = Join-Path $build 'bin'

# The executables and the DLLs vcpkg and titania-ui place beside them. The C ABI DLL is for
# consumers outside this repository and is not part of the app.
$libraries = @(Get-ChildItem -LiteralPath $bin -File -Filter '*.dll' | Where-Object Name -ne 'audiostretch_c.dll' |
    Select-Object -ExpandProperty Name)
foreach ($required in 'rubberband-3.dll', 'avcodec-*.dll', 'avformat-*.dll', 'avutil-*.dll', 'swresample-*.dll',
    'samplerate.dll', 'sleef.dll', 'qtadvanceddocking-qt6.dll') {
    if (!($libraries -like $required)) { throw "$required is missing from $bin; build $Preset first." }
}

# Each shipped vcpkg port's copyright file, renamed so they do not collide in the licenses folder.
$ports = Join-Path $build 'vcpkg_installed\x64-windows\share'
$notices = New-Item -ItemType Directory -Force -Path (Join-Path $root 'build\installer-notices')
foreach ($port in 'rubberband', 'ffmpeg', 'libsamplerate', 'sleef', 'miniaudio', 'nlohmann-json') {
    Copy-Item -LiteralPath (Join-Path $ports "$port\copyright") -Destination (Join-Path $notices.FullName "$port-copyright.txt")
}

& (Join-Path (Get-TitaniaUiRoot $build) 'tools\Build-TitaniaInstaller.ps1') @App `
    -BuildDir $build `
    -Files (@('AudioStretch.exe', 'audio-stretch-cli.exe') + $libraries) `
    -SetupIcon (Join-Path $root 'app\resources\app.ico') `
    -OutputDir (Join-Path $root 'build\installer') `
    -Notices (@((Join-Path $root 'LICENSE'), (Join-Path $root 'THIRD_PARTY.md')) +
        @(Get-ChildItem -LiteralPath $notices.FullName -File | Select-Object -ExpandProperty FullName)) `
    -DeleteFiles $JupiterFiles `
    -DeleteFolders $JupiterFolders
