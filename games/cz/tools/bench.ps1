# The drawing test bench on both sets of recorded frames (logs\corpus\demo, logs\corpus\play), a few times each, and
# one line a set: the total of every frame's least time (the figure to compare builds by), the worst frames, and the
# checks. Usage: powershell -NoProfile -File tools\bench.ps1 [-Runs 3] [-Set "NAME=value","..."] [-Folders demo,play]
param([int]$Runs=3, [string[]]$Set=@(), [string[]]$Folders=@('demo','play'))
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
foreach($folder in ($Folders | ForEach-Object {$_.Split(',')})) {
    $totals=@(); $worst=@(); $checks=''
    for($run=0;$run -lt $Runs;$run++) {
        $arguments=@('-NoProfile','-File',(Join-Path $PSScriptRoot 'run_pcsx2_gs.ps1'),'-Name','bench','-Fast','-VifBench',"logs\corpus\$folder")
        if($Set.Count){$arguments+='-Set';$arguments+=($Set -join ',')}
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
