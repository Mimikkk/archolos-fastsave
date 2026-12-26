# Union plugins

Union ships with Archolos (UNION 1.0m in `System\Shw32.dll` and `Data\Union.vdf`, identical to the Workshop build),
so it needs no installation. The script copies three plugin VDFs from your Gothic II Workshop downloads into
`Archolos\Data\`. It then adds their settings to `System\Gothic.ini`, mirroring your Gothic II configuration.

| Plugin | File | Keys |
|---|---|---|
| Item locator (Hedin's Union Vob Locator) | `Hedin_Union_Vob_Locator.vdf` | `=` on/off, `-` switch mode, `;` max distance |
| Map locator (ItemMap, Sefaris) | `ItemMapPlugin.vdf` | open any map; `Shift+]` opens it without a map item |
| zUtilities (Franisz) | `zUtilities.vdf` | **`Z` cycles game speed 1.0× / 2.5×**; `F10` quick save, `F12` quick load (slots 15–20) |

All three ship a Union options menu (normally Options → Union). It is untested whether it shows up in Archolos' customized menus.
If it doesn't, edit the `[ZUTILITIES]`, `[UNION_VOB_LOCATOR]` and `[ITEMMAP]` sections while the game is closed.

```powershell
tools\install-plugins.ps1           # install (game must be closed; Gothic.ini is backed up first)
tools\install-plugins.ps1 -Remove   # remove the VDFs again
```

Existing sections in `Gothic.ini` are never overwritten, so re-running the script keeps your in-game changes.

Not installed on purpose:
- **zMiscUtils:** its `PostLoadDelay=750` would undo Archolos' own 500 ms post-load setting.
- **Union_FpsImprover (`GothicEngineImprover.dll`):** likely the same family as the `GothicEngineImproveLoadSpeed.dll`
  Archolos already bundles. Two copies hooking the same engine functions is not worth the risk.
