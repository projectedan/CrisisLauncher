# Builds / settings of the game timed alternately on the test bench (a busy PC drifts by more than a small change
# is worth, so timing one after the other says little). Usage:
#   powershell -NoProfile -File tools\ab_bench.ps1 -A logs\ab\old.exe -B logs\ab\new.exe [-Rounds 6]
#   ... -Variants "name=exe|SET1=x,SET2=y;name2=exe2|;..."   (any number; an empty exe = the one in place)
# Each round runs every variant on both sets; prints each one's least and middle total a set. The last variant's
# exe is left in place.
param([string]$A='', [string]$B='', [string]$Variants='', [int]$Rounds=6, [string]$Folders='demo,play')
$root=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$exe=Join-Path $root 'out\game\ps2xRuntime\ps2EntryRunner.exe'
$list=@()
if($Variants) {
    foreach($v in $Variants.Split(';')) {
        $name,$rest=$v.Split('=',2); $file,$set=$rest.Split('|',2)
        $list+=,@($name,$file,$set)
    }
} else { $list=@(@('A',$A,''),@('B',$B,'')) }
$times=@{}
for($round=0;$round -lt $Rounds;$round++) {
    foreach($build in $list) {
        if($build[1]) { Copy-Item (Join-Path $root $build[1]) $exe -Force }
        $arguments=@('-NoProfile','-File',(Join-Path $PSScriptRoot 'bench.ps1'),'-Runs','1','-Folders',$Folders)
        if($build[2]) { $arguments+='-Set'; $arguments+=$build[2] }
        $out=& powershell @arguments
        foreach($line in $out) {
            if($line -match '^(\w+)\s+\d+ frames: total ([\d,\.]+) ms .*worst frame ([\d\.]+)') {
                $key="$($Matches[1]) $($build[0])"
                if(-not $times.ContainsKey($key)){$times[$key]=@(); $times["$key worst"]=@()}
                $times[$key]+=[double]($Matches[2] -replace ',','')
                $times["$key worst"]+=[double]$Matches[3]
            } elseif($line -notmatch ' 0 differ; packets against the reference: 0 differ, 0 not in it; not the same twice: 0') {
                "$($build[0]): $line"
            }
        }
    }
}
foreach($key in ($times.Keys | Where-Object {$_ -notmatch ' worst$'} | Sort-Object)) {
    $sorted=$times[$key] | Sort-Object; $worst=$times["$key worst"] | Sort-Object
    '{0,-16} least {1:N1} ms, middle {2:N1} ms; worst frame {3:N2} ms ({4})' -f $key,$sorted[0],$sorted[[int](($sorted.Count-1)/2)],$worst[0],(($sorted | ForEach-Object {'{0:N0}' -f $_}) -join ' ')
}
