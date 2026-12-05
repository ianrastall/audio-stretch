# Installer identity. AppId and AppUserModelId date from the Jupiter releases (0.2.0 to 0.3.0) and must
# never change: they connect upgrades, the uninstaller, the Start shortcut and taskbar pins.
$App = @{
    AppName        = 'AudioStretch'
    AppExe         = 'AudioStretch.exe'
    AppId          = 'EA049E32-11ED-4EFA-B053-242223FC0D3E'
    AppUserModelId = 'Jupiter.AudioStretch'
}

# The titania-ui checkout this build used: a FETCHCONTENT_SOURCE_DIR override or the pinned copy.
function Get-TitaniaUiRoot([string] $BuildDir) {
    $cache = Join-Path $BuildDir 'CMakeCache.txt'
    if (!(Test-Path -LiteralPath $cache)) { throw "Configure and build $BuildDir first." }
    $override = Select-String -LiteralPath $cache -Pattern '^FETCHCONTENT_SOURCE_DIR_TITANIA_UI:\w+=(.+)$' | Select-Object -First 1
    if ($override) { return $override.Matches[0].Groups[1].Value }
    return Join-Path $BuildDir '_deps\titania_ui-src'
}

# What the Jupiter releases (WinUI 3 and .NET, 0.2.0 to 0.3.0) installed in the same folder. Setup
# deletes it before installing, so an upgrade leaves no .NET runtime, WinUI resources or bundled
# rubberband-r3.exe and ffmpeg.exe behind. The uninstaller (unins000.*) is kept.
$JupiterFiles = @(
    '*.dll', '*.pdb', '*.pri', '*.winmd', '*.xbf', '*.json', '*.xml', '*.md',
    'AudioStretch.UpdateHost.exe', 'createdump.exe', 'RestartAgent.exe'
)
$JupiterFolders = @(
    'Assets', 'docs', 'tools', 'Microsoft.UI.Xaml',
    # Satellite resource folders named by culture, such as en-us, sr-Cyrl-RS and quz-PE.
    '??-*', '???-*'
)
