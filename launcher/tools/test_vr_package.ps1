# PLAY IN VR, end to end, unattended: makes fresh kits and a test package, installs Crisis Zone from its disc image in
# a copy of that package, and starts it the way PLAY IN VR does (muted; stopped after half a minute).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test_vr_package.ps1 [-Disc <Crisis Zone's .iso>] [-SkipBuilds]
# The copy is out\release-test-vr\CrisisLauncher (made anew each time; the 1.0.0 test install in out\release-test is
# not touched). Takes a while: three split builds, the package, and a build of the game's code from the disc.
param([string]$Disc = 'E:\Download\Time Crisis - Crisis Zone (USA).iso', [switch]$SkipBuilds)
$ErrorActionPreference = 'Continue'    # (not Stop: the build scripts write harmless lines to stderr, which Stop takes for failures; exit codes are checked)
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if (Get-Process ps2EntryRunner, CrisisLauncher -ErrorAction SilentlyContinue) { 'GAME OR LAUNCHER RUNNING: not started'; exit 1 }
if (-not (Test-Path -LiteralPath $Disc)) { "no disc image at $Disc"; exit 1 }
if (-not $SkipBuilds) {
    foreach ($game in 'E:\Download\TimeCrisis2-Recomp', 'E:\Download\TimeCrisis3-Recomp', 'E:\Download\CrisisZone-Recomp') {
        Set-Location $game
        cmd /d /c tools\build_game_split.bat 2>&1 | Out-File -Encoding utf8 logs\build_split.log
        "split build: $game exit $LASTEXITCODE"
        if ($LASTEXITCODE -ne 0) { Select-String -Path logs\build_split.log -Pattern ' error |FAILED' | Select-Object -First 6 | ForEach-Object { '  ' + $_.Line.Substring(0, [Math]::Min(220, $_.Line.Length)) }; exit 1 }
    }
    Set-Location $root
    Remove-Item Env:LAUNCHER_BUILD_DIR -ErrorAction SilentlyContinue
    cmd /d /c tools\build.bat 2>&1 | Out-File -Encoding utf8 out\build_launcher.log
    "launcher build: exit $LASTEXITCODE"; if ($LASTEXITCODE -ne 0) { exit 1 }
}
Set-Location $root
& powershell -NoProfile -ExecutionPolicy Bypass -File tools\package.ps1 -Version 1.1.0 -Draft -NoZip 2>&1 | Select-Object -Last 6 | ForEach-Object { "package: $_" }
if (-not (Test-Path out\release\CrisisLauncher\shared\openxr\openxr_loader.dll)) { 'the package has no OpenXR loader'; exit 1 }
$test = Join-Path $root 'out\release-test-vr'
if (Test-Path $test) { Remove-Item $test -Recurse -Force }
New-Item -ItemType Directory -Force $test | Out-Null
Copy-Item out\release\CrisisLauncher "$test\CrisisLauncher" -Recurse
$exe = "$test\CrisisLauncher\CrisisLauncher.exe"
"mesh in the kit: $(Test-Path "$test\CrisisLauncher\games\cz\third_party\quickmenu_assets\vr\gun_arcade.mesh")"
'installing Crisis Zone from the disc image ...'
$started = Get-Date
Start-Process $exe -ArgumentList '--install', "`"cz=$Disc`"", '--quit-after', 'install' -Wait
"install: {0:N0} s, game code {1}" -f ((Get-Date) - $started).TotalSeconds, (Test-Path "$test\CrisisLauncher\games\cz\game\game_code.dll")
if (-not (Test-Path "$test\CrisisLauncher\games\cz\game\game_code.dll")) { Get-Content "$test\CrisisLauncher\games\cz\logs\install.log" -Tail 8; exit 1 }
# as PLAY IN VR starts it, with no launcher window; muted; closed the ordinary way after 35 s, so that its log is whole
& powershell -NoProfile -ExecutionPolicy Bypass -File "$root\out\vr_start_check.ps1" -Vr
"test install: $test\CrisisLauncher"
