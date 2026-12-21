# Installs the Union plugins used with Archolos and merges their settings into System\Gothic.ini.
# Union itself ships with Archolos (UNION 1.0m, identical to the Steam Workshop build) - nothing to install there.
#
#   Hedin_Union_Vob_Locator.vdf  item locator   [=] on/off, [-] switch mode, [;] max distance
#   ItemMapPlugin.vdf            map locator    open the map (or Shift+] without a map item)
#   zUtilities.vdf               [Z] cycles game speed 1.0x / 2.5x (+ QoL; F10/F12 quick save/load in slots 15-20)
#
# The VDFs come from the Gothic II Steam Workshop downloads (multi-engine builds, already on disk).
# Settings mirror the ones used in Gothic II. Existing sections in Gothic.ini are never overwritten,
# so changes made in the game's Union menu survive re-running this script.
#
#   tools\install-plugins.ps1           install
#   tools\install-plugins.ps1 -Remove   remove the VDFs (the ini sections stay; they do nothing without the plugins)
param([switch]$Remove)
$ErrorActionPreference = 'Stop'

$Steam    = "C:\Program Files (x86)\Steam\steamapps"
$Archolos = Join-Path $Steam "common\TheChroniclesOfMyrtana"
$Data     = Join-Path $Archolos "Data"
$Ini      = Join-Path $Archolos "System\Gothic.ini"
$Workshop = Join-Path $Steam "workshop\content\39510"
$Plugins  = [ordered]@{
  "Hedin_Union_Vob_Locator.vdf" = "2787219540\Data\Hedin_Union_Vob_Locator.vdf"
  "ItemMapPlugin.vdf"           = "3197550548\Data\Plugins\ItemMapPlugin.vdf"
  "zUtilities.vdf"              = "2792434617\data\plugins\zUtilities.vdf"
}

# Gothic rewrites Gothic.ini on exit, so edits made while it runs would be lost.
if (Get-Process Gothic2 -ErrorAction SilentlyContinue) { throw "Archolos (Gothic2.exe) is running - close the game first" }

if ($Remove) {
  foreach ($name in $Plugins.Keys) {
    $dst = Join-Path $Data $name
    if (Test-Path $dst) { Remove-Item $dst -Force; Write-Host "removed $dst" }
  }
  return
}

# Data\ root, not Data\Plugins\: Archolos' vdfs.cfg only mounts Data\*.VDF and Data\*.MOD.
foreach ($name in $Plugins.Keys) {
  $src = Join-Path $Workshop $Plugins[$name]
  if (-not (Test-Path $src)) { throw "missing $src - subscribe to the Workshop item in Gothic II and let Steam download it" }
  Copy-Item $src (Join-Path $Data $name) -Force
  Write-Host "installed Data\$name"
}

$sections = [ordered]@{
  ZUTILITIES = @'
UseTimeMultiplier=1
KeyTimeMultiplier=KEY_Z
TimeMultipliers=1.0|2.5
TrampleMeatbugs=1
CenterInvItems=0
RememberLockCombination=0
ActivateUsedMunition=1
AlternativeDialogueBoxes=0
SelectedDialogueColor=
LogBookColoring=1
ShowSystemTime=0
ShowGameTime=0
ShowMunitionAmount=0
ShowPickpocketIcon=1
ShowHumanNpcXpRewardIcon=0
SaveReminder=5
ShowTargetProtection=1
ShowProtOnlyInFight=1
ShowProtAllDamageTypes=0
RecoveryVisualization=1
StatusBarValueMode=1
ShowEnemyBarAboveHim=1
StatusBarNames=
HealthBarPos=
ManaBarPos=
SwimBarPos=
QuickSaveMode=1
PrintQuickSaveLoadInfo=1
QuickLoadAfterGameStart=0
KeyQuickSave=KEY_F10
KeyQuickLoad=KEY_F12
MinSaveSlot=15
MaxSaveSlot=20
SaveName=QuickSave
ColorNpcs=1
ColorLockables=1
ColorItems=1
ColorInter=1
LabelItems=1
LabelScale=1.25
LabelMissionItems=0
PutLabelBehind=0
DamagePopupMode=1
DamagePopupScale=1.10000002
DamagePopupShowIcons=1
DamagePopupColorDmgTypes=1
DamagePopupColorOnlyIcon=0
RemoveEmptyBodies=0
NoGrass=0
'@
  UNION_VOB_LOCATOR = @'
keyLocatorMain=KEY_EQUALS
keyLocatorSwitchMode=KEY_MINUS
maxDistKey=KEY_SEMICOLON
maxDistValue=-1
locatorTextOn=Locator ON
locatorTextOff=Locator OFF
locatorIconSize=120
allowWorkInWeaponMode=0
directDistanceMax=2000
distanceAllSeeDangerous=10000
distanceAllSeeIdx=3
distanceAllSeeAlt=-1
needShowDangerous=1
needShowPeaceNpc=1
needUseHideMode=0
needShowTotalAmountInHideMode=1
needShowAheadOnlyInHideMode=1
needShowOnlyDirectViewItems=0
CAT_CHESTS=1
CAT_LOOT=1
CAT_WEAPON=1
CAT_BOWS=1
CAT_ARMOR=1
CAT_TROPHY=1
CAT_DOC=1
CAT_MAPS=1
CAT_KEYS=1
CAT_BOXES=1
CAT_POTIONS=1
CAT_FOOD=1
CAT_RUNE=1
CAT_MAGIC=1
CAT_OTHER=1
CAT_MINER=1
CAT_MAGIC_RUNES=1
CAT_QUESTS=0
CAT_1H_WEAPONS=1
CAT_CUSTOM_1=1
CAT_CUSTOM_2=1
CAT_FAVORITE_CAT=1
CAT_SWITCH=1
CAT_UNKNOWN=1
'@
  ITEMMAP = @'
ShowSearchBar=1
ShowMarkers=1
ShowList=1
ShowHelp=0
IconSize=10
ListWidth=25
TransparentPanels=1
ShowTradersNoCond=0
RememberSearchInput=1
ShowFilteredStaticColor=0
SearchStringSeparator=|
NoMapHotkey=KEY_RBRACKET
'@
}

$text = [IO.File]::ReadAllText($Ini)
$missing = @($sections.Keys | Where-Object { $text -notmatch "(?m)^\[$_\]" })
if ($missing.Count -eq 0) { Write-Host "Gothic.ini already has all plugin sections - left unchanged"; return }

$backup = "$Ini.bak-$(Get-Date -Format 'yyyyMMdd-HHmmss')"
Copy-Item $Ini $backup
$add = ""
if (-not $text.EndsWith("`r`n")) { $add += "`r`n" }
foreach ($name in $missing) {
  $body = ($sections[$name] -split "`r?`n" | Where-Object { $_ -ne "" }) -join "`r`n"
  $add += "`r`n[$name]`r`n$body`r`n"
  Write-Host "Gothic.ini: added [$name]"
}
[IO.File]::AppendAllText($Ini, $add, [Text.Encoding]::ASCII)   # append only: the rest of the file is untouched
Write-Host "backup: $backup"
