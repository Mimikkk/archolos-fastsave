# Build the plugin and install it into Archolos (System\Autorun\zFastSaveLoad.dll).
#   tools\dev.ps1            build + install
#   tools\dev.ps1 -NoBuild   install the existing build
#   tools\dev.ps1 -Remove    uninstall
param([switch]$Remove, [switch]$NoBuild)
. "$PSScriptRoot\common.ps1"
Assert-GameClosed
if ($Remove) {
  if (Test-Path $PluginDll) { Remove-Item $PluginDll -Force; Write-Host "removed $PluginDll" } else { Write-Host "not installed" }
  return
}
if (-not $NoBuild) { Invoke-Build }
New-Item -ItemType Directory -Force $Autorun | Out-Null   # a fresh Archolos install has no Autorun folder
Copy-Item $BuildDll $PluginDll -Force
Write-Host "installed $PluginDll"
