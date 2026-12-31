# NSMBWnx: New Super Mario Bros. Wii native on Nintendo Switch

Test version **R6 (29 October 2026)**. It is the game recompiled to Switch code, not an emulator.
It has the same as the PC version `NSMBW_r6`:
- 2 to 4 player multiplayer with Joy-Con or Pro Controller;
- the fix for the black graphic that appeared full screen with the first coin or the first Goomba;
- faster code.

> **It has not been tested on a real Switch yet.** On PC it runs without stutters at ~59 fps.
> If you try it, note the fps and whether rumble, tilt and the controller applet work.

> **Development version R8 (31 October 2026, `nsmbw_r8_20261029.nro`)**: shaders precompiled at startup (no
> 2 s stutters per shader), stable host memory (~0.5 GB instead of growing up to ~3 GB) and faster
> generated code. In the citron emulator it runs at 7-22 fps (7 on the World 1 map): **it does not reach 60 yet**, so
> it is not the version to try on the console yet.

## 1. How the microSD card must look

Everything in **a single folder**, next to the NRO. You only copy this, the rest is created automatically:

```
SD:/switch/NSMBWnx/
├── NSMBWnx.nro     ← the app you open
├── NSMBWnx.game    ← the game, built on your PC
├── cache/shadercache.bin  ← (since R8) the already prepared graphics that come with the port: copy it too
├── data/           ← YOUR extracted NSMBW USA disc
│   ├── sys/   (main.dol, boot.bin, bi2.bin, fst.bin, apploader.img)
│   └── files/ (Effect, Env, Layout, Stage, Sound, ...)
│
│   (created when you open it)
├── config.toml     ← configuration, commented in Spanish
├── save/           ← save files (copy it to have a backup)
├── cache/          ← already prepared graphics (can be deleted; see above)
└── logs/           ← only if there are errors (nwii_err.log)
```

If the folder has a different name or the homebrew does not receive its path, the NRO looks for `sdmc:/switch/NSMBWnx/` and then the old installation `sdmc:/nsmbw/`.
The old names (`SMNE01/`, `nsmbw.toml`, `nand/`, `env.txt`) still work.

**Required game:** New Super Mario Bros. Wii **USA (SMNE01), revision 1**. The NRO checks `main.dol` at startup.
To extract it on Linux:
```
wit extract --psel DATA "TU_JUEGO.wbfs" SMNE01
```
(`TU_JUEGO.wbfs` stands for your game image.) Then copy `SMNE01/sys` and `SMNE01/files` into `data/`.

## 2. Opening it (important: memory)

**Hold R while you open any installed game.** The Homebrew Menu opens with all the memory (~3.2 GB).
There choose **NSMBWnx**.
From the Album (applet mode) there are only ~400 MB and it is not enough. The NRO warns you if that is the case.

At startup there are a few seconds of black screen while the graphics in `cache/shadercache.bin` are prepared
(in the emulator, ~7-10 s; it happens on every start). In exchange, the game does not stop in the middle of a session to
prepare them. If `cache/` is deleted, the game works the same, but with small stutters the first time
each effect appears.

## 3. Controls (the game sees a sideways Wii Remote)

| Wii (sideways) | Pro / handheld / Joy-Con pair | Single Joy-Con held sideways |
|---|---|---|
| Move | D-pad or left stick | Stick |
| 2 (jump / accept) | A or B | The two bottom/right buttons |
| 1 (run, fireball / back) | X or Y | The two top/left buttons |
| A | L | SL |
| B | ZL | — |
| + (pause) | + | + or − |
| − | − | Press the stick |
| Wii HOME | R3 (press the right stick) | — |
| Shake (spin, lift objects) | R or ZR, or shake the controller | SR, or shake |
| Tilt | Right stick or turn the controller like a steering wheel | Turn the Joy-Con |

Since 1.0.8 the texts of the game show the button of the Switch: **A** where the Wii said 2, **X** where it said 1, **L** instead of A
and **ZL** instead of B. The controls have not changed: B and Y still do the same as A and X. They are the buttons of a Pro Controller,
handheld mode or a pair of Joy-Con; with a single one, see the table. Pictures of the whole Wii Remote are still the original ones.

Each controller has its own HD rumble.

## 4. Multiplayer (2 to 4)

1. Open the game with player 1's controller (or in handheld mode).
2. Open the **Switch controller applet**: hold **L3 + R3** (both sticks pressed) for half a second.
   It also opens by itself on the game's "Añadir control" (Add controller) screen (+ button).
3. In the applet, each player presses **SL + SR** with their Joy-Con held sideways (or **L + R** with a pair or a Pro Controller).
4. Choose the save file. The game asks how many are playing: each player presses **2** to join and then **Comenzar** (Start).

This applies to story mode, Coin Battle and Free Mode.

If player 1 plays in **handheld mode**, when adding players the applet may ask you to detach the Joy-Con from the console.

## 5. Configuration (`config.toml`)

It is created automatically the first time and every option is explained. You do not need to change anything to play.

| Option | Purpose |
|---|---|
| `[system] language = "es"` | force the language (`"en"`, `"fr"`); by default, the console's |
| `[input] joycon_mode = "single"` / `"pair"` | each Joy-Con is one player / L+R together |
| `[input] players = 2` | maximum number of players |
| `[switch] motion = false` | without the motion sensor (R/ZR still shake) |
| `[switch] tilt_invert = true` | reversed tilt (since m6r the default value, `false`, is already the correct direction; before, `true` was needed) |
| `[switch] cpu_mhz = 1224` | since m6r: CPU clock the game requests from sys-clk if installed (1020, 1122, 1224, 1326, 1428, 1581, 1683, 1785); `0` = request nothing |
| `[graphics] internal_resolution = "auto"` | internal resolution: `"auto"` = 1x (the Wii's, 640x528) in handheld mode and 2x (1280x1056) docked (1080p output); `1` = the Wii's (lightest); `2`, `3`, `4` = sharper and more GPU work. A number here applies to both modes |
| `[graphics] internal_resolution_handheld = 2` | handheld mode only (it comes commented out with `#`): for example `2` to try more sharpness in handheld mode (more GPU work). It changes on the fly when you dock or undock |

A `config.toml` created by an earlier version does not have these lines: `"auto"` applies. You can add them in the
`[graphics]` section or delete the file so that it is created again.

For developers: `debug.toml` (fps log, etc.) is described in [DEPURAR.md](DEPURAR.md) (Spanish).

## 6. If something fails

- If game files are missing or the `main.dol` is not the right one, the NRO says so on screen.
- Send me `logs/nwii_err.log` (it only exists if there was an error), and `logs/nwii.log` if you used `debug.toml`.
- If it hangs: HOME button → close. If an Atmosphère error appears, the report is left in `SD:/atmosphere/crash_reports/`.

---

[Leer en español](JUGAR_SWITCH.md)
