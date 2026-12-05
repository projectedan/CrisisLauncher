# Makes the release folder and its zip: the launcher, the three games' kits and one shared compiler and Python.
# Nothing of any game's disc is in it (each kit's own script checks that as it is made, and this one checks again).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\package.ps1 [-Version 1.0.0] [-NoZip] [-Draft]
# -Draft: a test package. Without it the script refuses while THIRD_PARTY.md still says a licence text is missing
# or the source's address is not filled in: such a package must not be published.
# Needs: the launcher built (tools\build.bat), and each game's shipping runtime built (its tools\build_game_split.bat).
# Layout:
#   CrisisLauncher.exe, SDL3.dll, assets\            the launcher
#   LICENSE, README.md, THIRD_PARTY.md, licenses\  what the package carries and every licence text
#   games\tc2, games\tc3, games\cz                   each game's kit, less the compiler and Python
#   shared\llvm, shared\python                       one copy for all three (the install script and the launcher look here)
#   shared\openxr                                    OpenXR's loader, for PLAY IN VR
param([string]$Version = '', [switch]$NoZip, [switch]$Draft)
# the version is the launcher's own (the file VERSION, built into it), unless one is given
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
if (-not $Version) { $Version = (Get-Content -LiteralPath (Join-Path $root 'VERSION') -TotalCount 1).Trim() }
$out = Join-Path $root "out\release\CrisisLauncher"
$games = [ordered]@{ tc2 = 'E:\Download\TimeCrisis2-Recomp'; tc3 = 'E:\Download\TimeCrisis3-Recomp'; cz = 'E:\Download\CrisisZone-Recomp' }
foreach ($need in "$root\out\build\CrisisLauncher.exe", "$root\out\build\SDL3.dll", "$root\LICENSE", "$root\README.md", "$root\THIRD_PARTY.md") {
    if (-not (Test-Path -LiteralPath $need)) { throw "missing: $need" }
}
$gaps = @(Select-String -LiteralPath "$root\THIRD_PARTY.md", "$root\README.md" -Pattern 'not in the package yet|\[SOURCE URL\]')
if ($gaps -and -not $Draft) { $gaps | Select-Object -First 5 | ForEach-Object { "NOT READY: $($_.Filename):$($_.LineNumber): $($_.Line.Trim())" }; throw "the notices are not complete ($($gaps.Count) places): finish them, or pass -Draft for a test package" }
if ($gaps) { "DRAFT: the notices still have $($gaps.Count) open places; this package is for testing, not for publishing" }
if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Recurse -Force }
New-Item -ItemType Directory -Force $out, "$out\games", "$out\shared" | Out-Null
Copy-Item "$root\out\build\CrisisLauncher.exe", "$root\out\build\SDL3.dll", "$root\LICENSE", "$root\README.md", "$root\THIRD_PARTY.md" $out
# the README's banner is a picture in the source repository (docs\images); the package has no such file, so its README
# goes without that line
$readme = [IO.File]::ReadAllText("$out\README.md")
$plain = [regex]::Replace($readme, '\A!\[[^\r\n]*\]\(docs/images/banner\.png\)\r?\n\r?\n', '')
if ($plain -eq $readme -or $plain -match 'docs/images/') { throw 'the README''s banner line was not found at its top, or another picture is named: see tools\package.ps1' }
[IO.File]::WriteAllText("$out\README.md", $plain, (New-Object Text.UTF8Encoding $false))
Copy-Item "$root\assets" "$out\assets" -Recurse
Copy-Item "$root\licenses" "$out\licenses" -Recurse
Remove-Item "$out\assets\launcher.rc", "$out\assets\launcher.ico" -ErrorAction SilentlyContinue      # built into the exe
# OpenXR's loader, for PLAY IN VR: one copy the launcher names to the games (TC3_OPENXR_DIR), with its licence
$openxr = 'E:\Download\Porting\tools\downloads\openxr\sdk'
foreach ($need in "$openxr\x64\bin\openxr_loader.dll", "$openxr\share\doc\openxr\LICENSE") { if (-not (Test-Path -LiteralPath $need)) { throw "missing: $need" } }
New-Item -ItemType Directory -Force "$out\shared\openxr" | Out-Null
Copy-Item "$openxr\x64\bin\openxr_loader.dll", "$openxr\share\doc\openxr\LICENSE" "$out\shared\openxr"
foreach ($id in $games.Keys) {
    $game = $games[$id]
    "kit: $id from $game"
    & powershell -NoProfile -ExecutionPolicy Bypass -File "$game\tools\make_kit.ps1" -Out "$out\games\$id" | Select-Object -Last 2 | ForEach-Object { "  $_" }
    if (-not (Test-Path "$out\games\$id\config\launch.txt")) { throw "${id}: the kit has no launch recipe" }
    # one compiler and one Python for all three: the first game's copy becomes the shared one, the others' go
    foreach ($tool in 'llvm', 'python') {
        if (-not (Test-Path "$out\shared\$tool")) { Move-Item "$out\games\$id\$tool" "$out\shared\$tool" }
        else {
            $a = (Get-ChildItem "$out\games\$id\$tool" -Recurse -File | Measure-Object Length -Sum).Sum
            $b = (Get-ChildItem "$out\shared\$tool" -Recurse -File | Measure-Object Length -Sum).Sum
            if ($a -ne $b) { throw "${id}: its $tool differs from the shared one ($a against $b bytes)" }
            Remove-Item "$out\games\$id\$tool" -Recurse -Force
        }
    }
    Remove-Item "$out\games\$id\install.bat" -ErrorAction SilentlyContinue    # the kit's own way in: the launcher is the way in here
}
$files = Get-ChildItem $out -Recurse -File
# nothing from a disc or derived from one, and nothing that names this PC's folders
$bad = $files | Where-Object { $_.Name -match '^(SLUS_|.*\.(irx|img|elf|iso|cue)$|FGI\.BIN|CZ\.BIN|game_code\.dll)' -or $_.FullName -match '\\(generated|build|cache|logs|saves)\\' -or $_.Name -in 'tc3_settings.ini', 'launcher.ini' }
if ($bad) { $bad | ForEach-Object { 'MUST NOT SHIP: ' + $_.FullName }; throw 'the release holds files it must not' }
$named = $files | Where-Object { $_.Extension -in '.txt', '.ini', '.toml', '.py', '.bat', '.md', '.json', '.csv' -and $_.FullName -notmatch '\\shared\\' } |
    Where-Object { Select-String -LiteralPath $_.FullName -Pattern 'E:\\Download|E:/Download|\\Users\\' -Quiet }
if ($named) { $named | ForEach-Object { 'NAMES THIS PC: ' + $_.FullName }; throw 'a file in the release names a folder of the build machine' }
"release: {0} files, {1:N0} MB in {2}" -f $files.Count, (($files | Measure-Object Length -Sum).Sum / 1MB), $out
if (-not $NoZip) {
    $seven = @("$env:ProgramFiles\7-Zip\7z.exe", "${env:ProgramFiles(x86)}\7-Zip\7z.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $seven) { throw '7-Zip was not found' }
    $zip = Join-Path $root "out\release\CrisisLauncher-$Version$(if ($Draft) { '-draft' })-windows-x64.zip"
    Remove-Item $zip -ErrorAction SilentlyContinue
    & $seven a -tzip -mx=7 $zip "$out" | Select-Object -Last 3 | Out-Null
    "zip: {0:N0} MB, {1}" -f ((Get-Item $zip).Length / 1MB), $zip
}
