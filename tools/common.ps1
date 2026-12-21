# Shared settings for the build / install / self-test scripts.
$Root      = Split-Path $PSScriptRoot -Parent
$Archolos  = "C:\Program Files (x86)\Steam\steamapps\common\TheChroniclesOfMyrtana"
$System    = Join-Path $Archolos "System"
$Autorun   = Join-Path $System "Autorun"
$PluginDll = Join-Path $Autorun "zFastSaveLoad.dll"
$Logs      = Join-Path $System "zFastSaveLoad"
$BuildDll  = Join-Path $Root "build\zFastSaveLoad.dll"
$VsVars    = "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat"
$env:PATH += ";C:\Program Files (x86)\Microsoft Visual Studio\Installer"

function Invoke-Build {
  if (-not (Test-Path (Join-Path $Root "build\build.ninja"))) {
    $out = cmd /c "`"$VsVars`" x86 >nul && cmake -S `"$Root`" -B `"$Root\build`" -G Ninja -DCMAKE_BUILD_TYPE=Release 2>&1"
    if ($LASTEXITCODE -ne 0) { $out | Select-Object -Last 30; throw "cmake configure failed" }
  }
  $out = cmd /c "`"$VsVars`" x86 >nul && cmake --build `"$Root\build`" 2>&1"
  if ($LASTEXITCODE -ne 0) { $out | Select-String 'error|FAILED' | Select-Object -First 30; throw "build failed" }
  Write-Host "build ok: $BuildDll"
}
function Assert-GameClosed {
  if (Get-Process Gothic2 -ErrorAction SilentlyContinue) { throw "Archolos is running - close the game first" }
}
