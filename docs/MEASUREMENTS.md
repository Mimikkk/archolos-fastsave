# Results

All numbers are from Archolos. Measured on 2026-12-21 with one mid-game mainland save. The PC was busy with other programs, so single loads can take
twice as long:

| | Options off | Options on |
|---|---|---|
| Reload the same save (F12, or after dying) | 3.8 - 5.3 s | 1.2 - 1.6 s |
| Load from the main menu | 6.7 - 10.0 s | 2.4 - 3.5 s |
| Level change to the mainland | 6.0 / 6.7 s | 3.0 / 3.6 s |
| Level change to the sewers | 1.9 / 2.1 s | 1.1 / 1.1 s |
| Save | 0.45 - 0.49 s | 0.41 - 0.42 s (with `FastFileWrite` on as well) |

Version 1.2, measured on 2026-12-24 on a laptop (i5-12500H) with an early mainland save:

| | Version 1.1 | Version 1.2 |
|---|---|---|
| Save: how long the game stands still | 0.72 - 1.04 s | 0.05 - 0.14 s, the rest is written in the background in 0.5 - 1.5 s |
| Reload the same save, new load options off / on | 2.23 s | 2.08 s (median of 8 each) |
| CPU time of the main thread while playing | 28.4 s | 27.2 s (the same tour through five places) |

Version 1.3 against 1.2 on the same laptop, both run alternately three times (median):

| | Version 1.2 | Version 1.3 |
|---|---|---|
| Load from the main menu | 3.6 s | 2.0 s |
| Reload the same save (F12) | 1.60 s | 1.49 s |
| Level change to the mainland | 4.6 s | 2.2 s |
| Level change to the sewers | 0.86 s | 0.80 s |

Version 1.4: time from the start of the load until the first picture of the world. "Without" is the same build
with `FastFirstPicture`, `FastKeepObjects` and `FastConcat` switched off. Run alternately three times (median):

| | Without | With |
|---|---|---|
| Reload the same save (F12) | 1.91 s | 1.28 s |
| Level change to the mainland | 2.86 s | 2.43 s |
| Level change to the sewers | 1.12 s | 0.66 s |

Version 1.5 against 1.4, measured in the same way:

| | 1.4 | 1.5 |
|---|---|---|
| Reload the same save (F12) | 1.26 s | 1.11 s |
| Level change to the mainland | 2.37 s | 2.23 s |
| Level change to the sewers, load from the main menu | 0.68 s, 2.04 s | no difference |

There is no loading screen any more, but the game still stands still during that time: the last picture stays, with a turning
ring and "Loading..." in the corner.

The first load of a world after installing takes about 1 s longer: it fills the file of `WorldCacheFile`.

Dying and reloading 40 times in a row: 1.25 s per load at the start, 1.37 s at the end. Memory grows by 1 - 2 MB per load,
also with all options off. In most runs it also jumps once by 70 - 110 MB, seen only with the options on; it does not add up.

Not tested: the worlds Island, Ulryk and Endgame.

**The renderer matters:** one player measured 14 s per reload with the GD3D11 version `X17.8-dev3` (2021) and 3.7 s with
`X17.8-rev'SK9` (2025), see [issue #1](https://github.com/Mimikkk/gothic-union-fastsave/issues/1). If your loads are much slower
than the table, look at the `renderer:` lines in the log and try a newer GD3D11 or another renderer.

**Known problem:** in 2 of about 80 test runs the game got stuck while closing (once for 22 s, once until it was killed after
75 s). The cause is unknown and the last 30 runs closed normally. The next start logs what the stuck run did last.
