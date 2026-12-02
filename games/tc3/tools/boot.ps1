# Runs the game for a few seconds and keeps its output: logs\<name>.out.log and logs\<name>.err.log.
#   powershell -NoProfile -File tools\boot.ps1 -Seconds 30 -Name boot2
# The disc's files are read from build\disc (extracted from the ISO); the window closes when the time is up.
param([int]$Seconds = 30, [string]$Name = "boot")
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "out\game\ps2xRuntime\ps2EntryRunner.exe"
$disc = Join-Path $root "build\disc"
$out = Join-Path $root "logs\$Name.out.log"
$err = Join-Path $root "logs\$Name.err.log"
$built = (Get-Item $exe).LastWriteTime
"exe built $built"
$p = Start-Process -FilePath $exe -ArgumentList (Join-Path $disc "SLUS_206.45") -WorkingDirectory $disc `
    -RedirectStandardOutput $out -RedirectStandardError $err -PassThru
if ($p.WaitForExit($Seconds * 1000)) { "exited by itself after under $Seconds s, code $($p.ExitCode)" }
else {
    # Close the window normally first: the runtime's log is buffered stdout and is only flushed on a normal exit.
    $null = $p.CloseMainWindow()
    if ($p.WaitForExit(10000)) { "closed after $Seconds s" }
    else { Stop-Process -Id $p.Id -Force; "force-stopped after $Seconds s (window close ignored; buffered log lost)" }
}
"out: $((Get-Item $out).Length) bytes, err: $((Get-Item $err).Length) bytes"
