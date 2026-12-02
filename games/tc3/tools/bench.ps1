# The drawing test bench on both sets of recorded frames (logs\corpus\demo, logs\corpus\play), a few times each, and
# one line a set: the total of every frame's least time (the figure to compare builds by), the worst frames, and the
# checks. Usage: powershell -NoProfile -File tools\bench.ps1 [-Runs 3] [-Set "NAME=value","..."] [-Folders demo,play]
# (From Time Crisis II, 2026-11-18.) Time Crisis 3's play settings that change the drawing (play_current.bat: the
# native program 31 and the rebuilt draw path) are on unless -Set says otherwise; a missing folder is skipped.
param([int]$Runs=3, [string[]]$Set=@(), [string[]]$Folders=@('demo','play'))
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$play='TC3_VU1_P31_NATIVE=1,TC3_DL=1,TC3_DL_LIT=1,TC3_VIF1_THREADS=1'   # one thread: this game draws on one (2026-11-18)
foreach($folder in ($Folders | ForEach-Object {$_.Split(',')})) {
    if(-not (Test-Path (Join-Path $root "logs\corpus\$folder"))){ "{0,-5} (no frames recorded)" -f $folder; continue }
    $totals=@(); $worst=@(); $checks=''
    for($run=0;$run -lt $Runs;$run++) {
        $arguments=@('-NoProfile','-File',(Join-Path $PSScriptRoot 'run_pcsx2_gs.ps1'),'-Name','bench','-Fast','-VifBench',"logs\corpus\$folder")
        $arguments+='-Set';$arguments+=((@($play)+$Set) -join ',')
        $out=& powershell @arguments
        $least=$out | Where-Object {$_ -match '\.tc2frame'} | ForEach-Object {[double](($_ -split '\s+')[4])}
        $totals+=($least | Measure-Object -Sum).Sum
        $worst+=($least | Measure-Object -Maximum).Maximum
        $checks=($out | Select-Object -Last 1)
    }
    $totals=$totals | Sort-Object; $worst=$worst | Sort-Object
    '{0,-5} {1} frames: total {2:N1} ms (runs: {3}); worst frame {4:N2} ms' -f $folder,$least.Count,$totals[0],(($totals | ForEach-Object {'{0:N1}' -f $_}) -join ' '),$worst[0]
    "      $checks"
}
