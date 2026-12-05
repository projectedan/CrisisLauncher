# Import save, unattended: hands the launcher saves with --offer (as a drop would) against made-up game folders, and
# compares what it wrote with what E:\Download\Porting\tools\max_to_card.py unpacks from the same file.
#   powershell -NoProfile -File tools\test_import_save.ps1 [-Exe <CrisisLauncher.exe>] [-Saves <folder with the .max files>]
# The launcher's window opens for a moment each time (a picture of each result: out\test_import_save\*.png).
param([string]$Exe = "$PSScriptRoot\..\out\build-save\CrisisLauncher.exe", [string]$Saves = 'E:\Download')
$ErrorActionPreference = 'Stop'
if (Get-Process ps2EntryRunner, CrisisLauncher -ErrorAction SilentlyContinue) { 'GAME OR LAUNCHER RUNNING: not started'; exit 1 }
$exe = (Resolve-Path $Exe).Path; $base = Split-Path $exe
$work = Join-Path (Resolve-Path "$PSScriptRoot\..").Path 'out\test_import_save'
if (Test-Path $work) { Remove-Item $work -Recurse -Force }
New-Item -ItemType Directory -Force $work | Out-Null
$ini = Join-Path $base 'launcher.ini'; $iniBefore = if (Test-Path $ini) { [IO.File]::ReadAllBytes($ini) } else { $null }
$files = @{ tc2 = 'time-crisis-ii.6766.max'; tc3 = 'time-crisis-3.27804.max'; cz = 'time-crisis-crisis-zone.23108.max' }
[IO.File]::WriteAllText($ini, (($files.Keys | ForEach-Object { "$_=$work\games\$_" }) -join "`n") + "`n")
$fail = 0
function Launch([string]$id, [string]$file, [string]$shot, [string]$answer = '') {
    $a = @('--select', $id, '--state', 'tc2=ready,tc3=ready,cz=ready', '--offer', "`"$file`"", '--shot', "`"$work\$shot.png`"")
    if ($answer) { $a += @('--answer', $answer) }
    Start-Process -FilePath $exe -ArgumentList $a -Wait
}
function Same([string]$a, [string]$b) {      # two folders hold the same files with the same bytes
    $fa = @(Get-ChildItem $a -File | Sort-Object Name); $fb = @(Get-ChildItem $b -File | Sort-Object Name)
    if ($fa.Count -ne $fb.Count -or $fa.Count -eq 0) { return $false }
    for ($i = 0; $i -lt $fa.Count; $i++) {
        if ($fa[$i].Name -cne $fb[$i].Name) { return $false }
        if ((Get-FileHash $fa[$i].FullName).Hash -ne (Get-FileHash $fb[$i].FullName).Hash) { return $false }
    }
    return $true
}
function Check([string]$what, [bool]$ok) { if ($ok) { "  ok    $what" } else { "  FAIL  $what"; $script:fail++ } }
try {
    foreach ($id in 'tc2', 'tc3', 'cz') {
        $max = Join-Path $Saves $files[$id]
        "== $id  $($files[$id])"
        python -I E:\Download\Porting\tools\max_to_card.py $max "$work\reference\$id" | Out-Null
        $folder = (Get-ChildItem "$work\reference\$id" -Directory | Select-Object -First 1).Name
        # 1: an empty card
        Launch $id $max "${id}_1_imported"
        Check "empty card: the files match the Python unpacker's ($folder)" (Same "$work\games\$id\saves\mc0\$folder" "$work\reference\$id\$folder")
        # 2: a save there, KEEP MINE: nothing changes
        Set-Content "$work\games\$id\saves\mc0\$folder\mine.txt" 'mine'
        Launch $id $max "${id}_2_kept" 'no'
        Check 'keep mine: the save there is untouched, no backup made' ((Test-Path "$work\games\$id\saves\mc0\$folder\mine.txt") -and -not (Get-ChildItem "$work\games\$id\saves" -Directory -Filter 'backup*'))
        # 3: REPLACE: the old save whole in the backup, the new one written
        Launch $id $max "${id}_3_replaced" 'yes'
        $backup = Get-ChildItem "$work\games\$id\saves" -Directory -Filter 'backup*' | Select-Object -First 1
        Check 'replace: the old save is in the backup with its extra file' ($backup -and (Test-Path "$($backup.FullName)\$folder\mine.txt"))
        Check 'replace: the new files match the Python unpacker''s' (Same "$work\games\$id\saves\mc0\$folder" "$work\reference\$id\$folder")
        # 4: the same save as a .psu made here from the reference files (a stand-in: no .psu from elsewhere was to hand)
        python -I "$PSScriptRoot\make_psu.py" "$work\reference\$id\$folder" "$work\$id.psu" | Out-Null
        Remove-Item "$work\games\$id\saves" -Recurse -Force
        Launch $id "$work\$id.psu" "${id}_4_psu"
        Check '.psu (made here): the files match' (Same "$work\games\$id\saves\mc0\$folder" "$work\reference\$id\$folder")
        Remove-Item "$work\games\$id\saves" -Recurse -Force
    }
    '== refusals (nothing may be written)'
    Launch 'cz' (Join-Path $Saves $files['tc3']) 'refused_1_other_game'
    $raw = [IO.File]::ReadAllBytes((Join-Path $Saves $files['tc3']))
    [IO.File]::WriteAllBytes("$work\cut.max", $raw[0..($raw.Length / 2)]); Launch 'tc3' "$work\cut.max" 'refused_2_cut_short'
    $bad = [byte[]]$raw.Clone(); for ($i = 200; $i -lt 260; $i++) { $bad[$i] = $bad[$i] -bxor 0x5A }
    [IO.File]::WriteAllBytes("$work\damaged.max", $bad); Launch 'tc3' "$work\damaged.max" 'refused_3_damaged'
    $r = New-Object Random 7; $noise = New-Object byte[] 40000; $r.NextBytes($noise)
    [IO.File]::WriteAllBytes("$work\noise.max", $noise); Launch 'tc3' "$work\noise.max" 'refused_4_not_a_save'
    $eu = [byte[]]$raw.Clone(); $name = [Text.Encoding]::ASCII.GetBytes('BESCES-51844'); [Array]::Copy($name, 0, $eu, 16, 12)
    [IO.File]::WriteAllBytes("$work\europe.max", $eu); Launch 'tc3' "$work\europe.max" 'refused_5_other_region'
    Check 'no refusal wrote anything' (-not (Get-ChildItem "$work\games" -Recurse -File -ErrorAction SilentlyContinue))
} finally {
    if ($iniBefore) { [IO.File]::WriteAllBytes($ini, $iniBefore) } else { Remove-Item $ini -ErrorAction SilentlyContinue }
}
"pictures: $work"
if ($fail) { "$fail CHECK(S) FAILED"; exit 1 } else { 'all checks passed' }
