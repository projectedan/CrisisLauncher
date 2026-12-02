# [cz-recomp] 2026-11-26 (build from disc): stages the player kit: everything needed to build the game's code from the
# player's own disc image and play it, with no game data in it (no disc files, no recompiled code, no objects). The
# same script in all three ports (Crisis Zone, Time Crisis II, Time Crisis 3). The kit keeps the development tree's
# layout for the scripts it runs (tools\, config\, third_party\, src\game\; build\ and generated\ are made on the
# player's PC), plus:
#   game\     the runtime: ps2EntryRunner.exe (the split build, no game code) and its DLLs; game_code.dll lands here
#   bridge\   PCSX2's GS and SPU2 cores (the bridge DLLs and their resources)
#   bin\      ps2_recomp.exe (the recompiler)
#   llvm\     clang-cl.exe, lld-link.exe, clang's own headers (lib\clang\<version>\include) and LLVM's licence
#   python\   the embedded Python
#   ps2xRuntime\guest, ps2xRuntime\include   the game code DLL's headers and build scripts
# Then, in the kit folder: install.bat with the disc image dropped on it (python\python.exe -I tools\install_from_disc.py).
#   powershell -NoProfile -File tools\make_kit.ps1 [-Out <folder>] [-Llvm <LLVM folder with bin\ and lib\clang\>]
# LLVM: the official LLVM 22.1.3 release (E:\Download\Porting\tools\downloads\llvm-22.1.3\LLVM, from the installer
# LLVM-22.1.3-win64.exe, SHA-256 checked; the same source commit as Visual Studio's clang 22.1.3).
param([string]$Out = '', [string]$Llvm = 'E:\Download\Porting\tools\downloads\llvm-22.1.3\LLVM')
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$name = (Split-Path $root -Leaf) -replace '-Recomp$', ''
if (-not $Out) { $Out = Join-Path $root "out\kit\$name" }
$rt = Join-Path $root 'third_party\PS2Recomp\ps2xRuntime'
$split = Join-Path $root 'out\game_split\ps2xRuntime'
$python = 'E:\Download\Porting\tools\downloads\python-embed-3.15.2\python'
$gsBridge = 'E:\Download\Porting\tools\downloads\fukami\build-pcsx2-gs-bridge\pcsx2-gs-bridge'
$spuBridge = 'E:\Download\Porting\tools\downloads\fukami\build-tc3-pcsx2-spu2'
$toml = Get-ChildItem "$root\config" -Filter '*.toml' | Where-Object Name -ne 'overrides.toml' | Select-Object -First 1
$vu0 = Test-Path "$root\config\vu0_programs.json"
foreach ($need in "$split\ps2EntryRunner.exe", "$root\out\tools\ps2xRecomp\ps2_recomp.exe", "$Llvm\bin\clang-cl.exe",
                  "$Llvm\bin\lld-link.exe", "$Llvm\LICENSE.TXT", "$python\python.exe", "$gsBridge\rrv-pcsx2-gs-bridge.dll",
                  "$root\config\functions.csv", $toml.FullName) {
    if (-not (Test-Path -LiteralPath $need)) { throw "missing: $need" }
}
if (Test-Path -LiteralPath $Out) { Remove-Item -LiteralPath $Out -Recurse -Force }
New-Item -ItemType Directory -Force $Out | Out-Null
function Copy-Into([string]$from, [string]$to) {
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    Copy-Item -LiteralPath $from -Destination $to -Recurse -Force
}

# the runtime: the exe and the DLLs CMake staged beside it (not the game code, import libraries or maps)
New-Item -ItemType Directory -Force "$Out\game" | Out-Null
Get-ChildItem $split -File | Where-Object { $_.Extension -in '.exe', '.dll' -and $_.Name -ne 'game_code.dll' } |
    ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination "$Out\game" }
# PCSX2's cores: their DLLs and resources, no debug files, no build folders
foreach ($pair in @(@($gsBridge, 'gs'), @($spuBridge, 'spu2'))) {
    $from, $sub = $pair
    if (-not (Test-Path -LiteralPath $from)) { continue }
    New-Item -ItemType Directory -Force "$Out\bridge\$sub" | Out-Null
    Get-ChildItem $from -File | Where-Object { $_.Extension -in '.dll', '.exe' -and $_.Name -ne 'pcsx2-gsrunner.exe' } | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination "$Out\bridge\$sub" }
    if (Test-Path -LiteralPath "$from\resources") { Copy-Item -LiteralPath "$from\resources" -Destination "$Out\bridge\$sub\resources" -Recurse }
}
# the build: recompiler, its configuration, the generators, the disc reader and the install script
Copy-Into "$root\out\tools\ps2xRecomp\ps2_recomp.exe" "$Out\bin\ps2_recomp.exe"
foreach ($f in $toml.Name, 'functions.csv', 'pcsx2_pipelines.bin') { Copy-Into "$root\config\$f" "$Out\config\$f" }
foreach ($f in 'extract_disc.py', 'generate_vu1.py', 'install_from_disc.py') { Copy-Into "$root\tools\$f" "$Out\tools\$f" }
Copy-Into "$root\tools\kit_install.bat" "$Out\install.bat"
# the launch recipe (2026-11-30): what play_current.bat sets, written by the run script itself, for the launcher
$play = @(python -I E:\Download\Porting\tools\play_settings.py $root --args)
& powershell -NoProfile -ExecutionPolicy Bypass -File "$root\tools\run_pcsx2_gs.ps1" -Name play @play -Recipe "$Out\config\launch.txt"
if (-not (Test-Path -LiteralPath "$Out\config\launch.txt")) { throw 'the launch recipe was not written' }
foreach ($f in 'vu1_recomp.py', 'COPYING', 'UPSTREAM.md') { Copy-Into "$root\third_party\vu1_codegen\$f" "$Out\third_party\vu1_codegen\$f" }
if ($vu0) {
    # the VU0 programs (Time Crisis II and 3): their places in the executable, the generator and the file they go in
    Copy-Into "$root\config\vu0_programs.json" "$Out\config\vu0_programs.json"
    Copy-Into "$root\tools\vu0_from_disc.py" "$Out\tools\vu0_from_disc.py"
    foreach ($f in 'vu0native.py', 'COPYING', 'UPSTREAM.md') { Copy-Into "$root\third_party\vu0_codegen\$f" "$Out\third_party\vu0_codegen\$f" }
    Copy-Into "$root\src\game\tc3_vu0_native.cpp" "$Out\src\game\tc3_vu0_native.cpp"
}
# the Quick Menu's fonts and sound, with their licences (OFL, CC0): the game finds them from the extracted disc's
# folder (the working directory) as ..\..\third_party\quickmenu_assets, as in the development tree
if (Test-Path "$root\third_party\quickmenu_assets") { Copy-Item -LiteralPath "$root\third_party\quickmenu_assets" -Destination "$Out\third_party\quickmenu_assets" -Recurse }
# the game code DLL's headers and scripts, and the runtime headers it shares (build_game_code.py's list)
Copy-Item -LiteralPath "$rt\guest" -Destination "$Out\ps2xRuntime\guest" -Recurse
Get-ChildItem "$Out\ps2xRuntime\guest" -Recurse -Directory -Filter '__pycache__' | Remove-Item -Recurse -Force
foreach ($h in 'ps2_guest_shared.h', 'ps2_host_api.h', 'ps2_runtime_macros.h', 'ps2_call_list.h', 'ps2_game_code_abi.h',
               'runtime\ps2_address.h', 'runtime\ps2_vu1.h', 'runtime\ps2_vu1_compiled.h') {
    Copy-Into "$rt\include\$h" "$Out\ps2xRuntime\include\$h"
}
# the compiler: clang-cl and lld-link with clang's own headers, where clang-cl looks for them (..\lib\clang\<n>)
foreach ($f in 'clang-cl.exe', 'lld-link.exe') { Copy-Into "$Llvm\bin\$f" "$Out\llvm\bin\$f" }
Copy-Into "$Llvm\LICENSE.TXT" "$Out\llvm\LICENSE.TXT"
$res = Get-ChildItem "$Llvm\lib\clang" -Directory | Select-Object -First 1
Copy-Item -LiteralPath "$($res.FullName)\include" -Destination "$Out\llvm\lib\clang\$($res.Name)\include" -Recurse
# Python
Copy-Item -LiteralPath $python -Destination "$Out\python" -Recurse

$files = Get-ChildItem $Out -Recurse -File
"kit: {0} files, {1:N0} MB in {2}" -f $files.Count, (($files | Measure-Object Length -Sum).Sum / 1MB), $Out
# nothing from the disc or derived from it may be in the kit
$bad = $files | Where-Object { $_.Name -match '^(SLUS_|.*\.(irx|img|elf)$|FGI\.BIN|CZ\.BIN)' -or $_.FullName -match '\\(generated|build)\\' }
if ($bad) { $bad | ForEach-Object { 'GAME DATA? ' + $_.FullName }; throw 'the kit holds files it must not' }
'no disc files, no recompiled code'
