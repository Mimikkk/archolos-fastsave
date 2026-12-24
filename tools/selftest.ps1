# Run a self-test script inside the real game and collect the results. Nothing of yours is changed: saves and
# Gothic.ini are snapshotted first and restored afterwards, even if the game crashes or hangs.
#   tools\selftest.ps1 -Commands 'opts 1','load 1','wait 60','quit'
#   tools\selftest.ps1 -Script tests\ab.txt [-TimeoutSec 120] [-ExpectCrash]
# Results go to results\<name>: log.txt, metrics.csv, crash\, and the saves the test wrote.
param([string[]]$Commands, [string]$Script, [string]$Name, [int]$TimeoutSec = 100, [switch]$ExpectCrash, [switch]$NoInstall)
. "$PSScriptRoot\common.ps1"
Assert-GameClosed
if ($Script) { $Commands = Get-Content $Script; if (-not $Name) { $Name = [IO.Path]::GetFileNameWithoutExtension($Script) } }
if (-not $Commands) { throw "give -Commands or -Script" }
$out = Join-Path $Root ("results\" + $(if ($Name) { $Name } else { Get-Date -Format 'yyyyMMdd_HHmmss' }))
if (Test-Path $out) { Remove-Item $out -Recurse -Force }
$snap = New-Item -ItemType Directory -Force (Join-Path $out "snapshot")
$savesDirs = Get-ChildItem $Archolos -Directory -Filter 'saves*'
foreach ($d in $savesDirs) { Copy-Item $d.FullName $snap -Recurse }
Copy-Item "$System\Gothic.ini", "$System\SystemPack.ini" $snap
# The Legacy Alternative Renderer opens a window at every start and waits for a click on "Launch": skip it during the test
$rendererIni = Join-Path $System "legacyaltrenderer.ini"
if (Test-Path $rendererIni) {
  Copy-Item $rendererIni $snap
  (Get-Content $rendererIni) -replace '^(\s*SkipLauncher\s*=\s*).*', '${1}True' | Set-Content $rendererIni
}
$hadPlugin = Test-Path $PluginDll
if (-not $NoInstall) { Copy-Item $BuildDll $PluginDll -Force }

$file = Join-Path $out "script.txt"; Set-Content $file $Commands
$logFile = Join-Path $Logs "zFastSaveLoad.log"; $csv = Join-Path $Logs "metrics.csv"
$logStart = if (Test-Path $logFile) { (Get-Item $logFile).Length } else { 0 }
$t0 = Get-Date
$timedOut = $false
try {
  $env:ZFSL_SELFTEST = $file
  $p = Start-Process "$System\Gothic2.exe" -WorkingDirectory $System -PassThru
  $env:ZFSL_SELFTEST = $null
  $end = $t0.AddSeconds($TimeoutSec); $reported = $false
  while (-not $p.WaitForExit(1000)) {
    # After a crash the game shows an error window and waits for a click. The report is complete by then, so close the game.
    if ($ExpectCrash -and -not $reported) {
      $reported = [bool](Get-ChildItem (Join-Path $Logs "crash") -Filter '*.txt' -File -ErrorAction SilentlyContinue | Where-Object LastWriteTime -ge $t0)
      if ($reported) { $p.WaitForExit(5000) | Out-Null; if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; $p.WaitForExit(5000) | Out-Null }; break }
    }
    if ((Get-Date) -gt $end) { $timedOut = $true; Stop-Process -Id $p.Id -Force; $p.WaitForExit(5000) | Out-Null; break }
  }
  if ($ExpectCrash) { Get-Process WerFault -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue }
}
finally {
  $env:ZFSL_SELFTEST = $null
  $seconds = [int]((Get-Date) - $t0).TotalSeconds
  # keep what the test produced
  if (Test-Path $logFile) {
    $fs = [IO.File]::Open($logFile, 'Open', 'Read', 'ReadWrite')
    if ($fs.Length -lt $logStart) { $logStart = 0 }
    $fs.Position = $logStart; $sr = New-Object IO.StreamReader($fs); $text = $sr.ReadToEnd(); $sr.Close()
    Set-Content (Join-Path $out "log.txt") $text
  }
  if (Test-Path $csv) {
    Get-Content $csv | Where-Object { $_ -like 'time,*' -or ($_.Substring(0, 19) -as [datetime]) -ge $t0.AddSeconds(-1) } | Set-Content (Join-Path $out "metrics.csv")
  }
  Get-ChildItem (Join-Path $Logs "crash") -File -ErrorAction SilentlyContinue | Where-Object LastWriteTime -ge $t0 |
    ForEach-Object { New-Item -ItemType Directory -Force (Join-Path $out "crash") | Out-Null; Move-Item $_.FullName (Join-Path $out "crash") }
  $saved = New-Item -ItemType Directory -Force (Join-Path $out "saves")
  foreach ($d in (Get-ChildItem $Archolos -Directory -Filter 'saves*')) {
    $orig = Join-Path $snap $d.Name
    foreach ($s in (Get-ChildItem $d.FullName -Directory)) {
      if (-not (Test-Path (Join-Path $orig $s.Name))) { Move-Item $s.FullName $saved -Force }    # slot created by this test
      else {                                                                                       # existing slot: put the snapshot back
        Get-ChildItem $s.FullName -File | Remove-Item -Force
        Copy-Item (Join-Path $orig "$($s.Name)\*") $s.FullName -Force
      }
    }
  }
  Copy-Item "$snap\Gothic.ini", "$snap\SystemPack.ini" $System -Force
  if (Test-Path "$snap\legacyaltrenderer.ini") { Copy-Item "$snap\legacyaltrenderer.ini" $System -Force }
  if (-not $hadPlugin -and (Test-Path $PluginDll)) { Remove-Item $PluginDll -Force }
}
Write-Host "finished in $seconds s$(if ($timedOut) { ' - TIMED OUT, the game was killed' }), results: $out"
if ($timedOut) { exit 2 }
