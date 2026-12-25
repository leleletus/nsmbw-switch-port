# New Super Mario Bros. Wii: native port for Nintendo Switch (homebrew)

Test version. NSMBW (USA, **SMNE01**) recompiled to native Switch code
(NWiiRecomp + libnx, OpenGL with Mesa, SDL2). It is not an emulator: the
game code runs directly on the Switch CPU.

**It does not include the game.** You need your own USA NSMBW disc and have to
extract it (step 2).

## Current status (read before trying it): NRO R6 of 28 October 2026

This NRO carries the same code as the PC version `NSMBW_r6` (round 6):
"cpu4" CPU + R4 graphics + R5 performance (Peach's party) + **R6**:
**2 to 4 player multiplayer** with Joy-Con / Pro Controller, the fix for the
distorted black graphic that appeared full screen for an instant, and
faster memory accesses (the game code runs 15-30 % faster on a
slow CPU).

**It has not been tested on a real Switch or on citron yet.** The PC version
with the same code has (tests of 27 and 28 October, no stutters or hangs): 5 min without a controller
(wrist strap screen, title, party) at 58.8 fps average; 6 min in 1-1 at 59.2; **Coin Battle with
4 players** at 59.5; **story mode with 2 players** (Mario + Luigi in 1-2) at 59.6.

| Works (on PC; same code on Switch) | Missing / untested |
|---|---|
| Boots, reads the disc, automatic language (Spanish) | Speed on a real Switch not measured (the previous NRO ran at 1-3 fps on the title screen in citron) |
| Title, party, World 1 map, levels | Motion tilt and shake, controller applet and HD rumble: reviewed in the code, not tested on the console |
| Multiplayer 2-4 (story, Coin Battle) | The first time, a few seconds of black screen at startup (the saved shaders are compiled) |
| Save files (`sdmc:/nsmbw/nand`) | |

If you try it, tell us the fps (`NWII_LOG=1`, see section 8).

## 1. Requirements

- A Switch with **Atmosphère** (CFW) and the Homebrew Menu (hbmenu).
- A microSD card with about **500 MB free** (≈340 MB for the game + ≈115 MB for the NRO + save files).
- Your **USA New Super Mario Bros. Wii disc (SMNE01), revision 1**
  (the port's code was generated from that exact `main.dol`; the NRO checks it
  at startup with its SHA-256 and warns if it does not match).
  - In Dolphin: right-click the game → Properties → Info → "Revision: 1".

## 2. Extract your game (on the PC)

You need the `sys/` and `files/` folders of the data partition.

**With Dolphin** (Windows, Linux, macOS):
1. Right-click *New Super Mario Bros. Wii* → **Properties** → **Filesystem** tab.
2. Right-click **Data Partition** → **Extract Entire Partition...**
3. Choose an empty folder called `SMNE01`. It will contain `sys/` and `files/`.

**With Wiimms ISO Tools** (`wit`):
```
wit extract "New Super Mario Bros. Wii.wbfs" SMNE01 --psel data
```

Check that `SMNE01/sys/main.dol` and `SMNE01/files/` exist.

## 3. Copy to the microSD card

```
microSD:/
├── switch/
│   └── nsmbw.nro                ← from this package
└── nsmbw/                       ← from this package
    ├── nsmbw.toml               (configuration)
    ├── env.txt                  (advanced options, optional)
    ├── README_ES.md             (this file, in Spanish)
    └── SMNE01/                  ← YOUR extracted game
        ├── sys/   (main.dol, boot.bin, bi2.bin, fst.bin, apploader.img)
        └── files/ (Effect, Env, HomeButton2, Layout, Stage, Sound, ...)
```

Created automatically while playing: `nsmbw/nand/` (save files), `nsmbw/shadercache.bin` (shader cache), `nsmbw/nwii_err.log`
(errors). If you delete `nsmbw.toml`, the NRO creates it again.

## 4. Opening it: use "title takeover" (memory)

Open the Homebrew Menu **by holding R while you open any installed
game** (not from the Album) and choose **NSMBW Recomp**.

Why? Memory:

| How it is opened | Memory for homebrew | Enough? |
|---|---|---|
| Title takeover (R + game) | ~3.2 GB | Yes, plenty |
| Applet mode (from the Album) | ~400-440 MB depending on firmware | No: the port needs more than 430 MB |

Measured in the citron emulator: **431 MB on the title screen** (110 MB of
recompiled code + 321 MB of dynamic memory: the emulated Wii memory,
88 MB; the dispatch table, 24 MB; the CPU thread stack, 32 MB; textures and
the OpenGL driver), and the levels will need somewhat more. If you open it in applet
mode, the NRO shows a warning (A = try anyway, + = exit).

## 5. Controls and multiplayer (1-4 players)

**Playing with several people, in short:**
1. Open the game with player 1's controller (or in handheld mode).
2. Connect the other controllers with the **Switch controller applet**: open it
   **by holding L3 + R3** (both sticks pressed) for half a second. It also opens
   by itself on the player screen when you press **+ ("Añadir control", Add controller)**.
3. In the applet, each player presses **SL + SR** with their single Joy-Con held sideways
   (or **L + R** with a Joy-Con pair / Pro Controller) and confirms in the applet.
4. Choose the save file → the game asks for the number of players → each player presses
   **2** (A or B) to join and then **Comenzar** (Start) is pressed.

It plays like the Wii Remote held **sideways**. The game sees **four Wii Remotes**:
player 1 = handheld mode or controller no. 1; player N = controller no. N. One
**single Joy-Con held sideways** per player, a Pro Controller or a Joy-Con pair all work.

| Wii (sideways) | Pro / handheld / Joy-Con pair | Single Joy-Con held sideways |
|---|---|---|
| D-pad | D-pad or left stick | Stick |
| 2 (jump / accept) | A or B | The two bottom/right buttons |
| 1 (run, fireball / back) | X or Y | The two top/left buttons |
| A | L | SL |
| B | ZL | — |
| + (pause) | + | + or − |
| − | − | Press the stick |
| Wii HOME | R3 (press the right stick; the Switch HOME belongs to the system) | — |
| Shake (spin, lift) | R or ZR, or shake the controller | SR, or shake the Joy-Con |
| Tilt | Right stick or turn the controller like a steering wheel | Turn the Joy-Con like a steering wheel |

**HD rumble** on each player's controller.

### Several players

- **Switch controller applet** (choose who plays with what and pair Joy-Con):
  it opens by itself when the game shows its **"Añadir control"** (Add controller) screen and when a
  player loses their controller. Manually: hold **L3 + R3** for half a second (with a single
  Joy-Con: **SL + SR + press the stick**). In the applet, each player presses **SL + SR**
  to use a Joy-Con sideways, or **L + R** for a pair / Pro Controller.
  To stop it opening by itself: `nx_controller_applet = false` in `[input]` of `nsmbw.toml`.
- **Story mode:** with 2 or more controllers, when you choose the save file the game asks for the
  number of players; each player presses **2** to join (Luigi, Yellow Toad,
  Blue Toad) and then **Comenzar** (Start) is pressed.
- **Coin Battle** and **Free Mode**: from the save file selection screen, the same way.
- **"Añadir control"** (Add controller, **+** button on the player screen): the applet opens,
  connect the new controller and press **+ (Accept)** to go back.

### Settings (`env.txt`), only if needed

- `NWII_NX_TILT_INVERT=1`: motion tilt reversed with respect to the default direction (since m6r the
  default direction is already the corrected one; with this variable the previous one comes back).
- `NWII_NX_SYSCLK_OFF=1`: (m6r) do not request CPU from sys-clk.
- `NWII_NX_NO_MOTION=1`: without the motion sensor (ZR/R still shake).
- `NWII_NX_SIX_ROTATE=0`: if the tilt of a single Joy-Con goes on the wrong axis.
- `NWII_NX_JOYCON=single` (each Joy-Con is one player) or `pair` (L+R together). By default:
  player 1 with a pair, players 2-4 with single Joy-Con.

## 6. Language and save files

- **Automatic language**: the console's language if the USA disc has it
  (Spanish, French, English); any other → English. To force it, in
  `nsmbw.toml`: `language = "es"` (or `"en"`, `"fr"`).
- **Save files**: `sdmc:/nsmbw/nand/` (it is the NAND of the emulated Wii; copy it to
  make a backup).
- Screen: 1280×720 in handheld mode and on TV (the console scales it to 1080p),
  full screen 16:9 image.

## 7. Performance

This NRO has not been measured yet. On the PC, with 2 slow cores limited to 150 %
(the closest thing to a Switch that can be tested), version R6 is 15-30 % faster
than the previous one. In 1-1 it reaches 57 fps average with the PC in
"performance" mode (55.7 for the previous version), but in power saving mode it drops to ~32 fps
and does not yet reach 60 fps on the map or at Peach's party (the drawing thread has
too much work to do; it is the next thing to improve).

Measured with the previous NRO (27 October 04:00) in citron (it emulates the Switch CPU on a PC), with `NWII_LOG=1`:
- Wrist strap and notice screens: 30-50 fps.
- Title screen (3D level behind): **1-3 fps**. The bottleneck is the
  game's CPU work (the sound thread and the logic), not drawing (≈15-30 ms per
  image on the emulated GPU).
- Memory: ≈520 MB on the title screen (110 MB of code + ≈400 MB dynamic).

On the real console it may be faster: it has not been measured yet. The game clock
is real time, so if it does not reach 60 fps the game runs slower.

**Shader cache** (`sdmc:/nsmbw/shadercache.bin`): it stores the code of each
shader the game uses. At startup all the ones already seen are compiled (in
citron ≈1 s per shader, some 20-60 shaders → black screen at the start), so
there are no stutters later. The Switch driver does not save binaries, which is why they are
recompiled on every start. If the wait bothers you: `NWII_SHADER_PREWARM=0` in
`env.txt`. If the file gets damaged (e.g. closing with HOME while it was being
written), the NRO repairs it by itself.

Optional and experimental: `NWII_NX_CPUBOOST=1` in `env.txt` raises the CPU to
1785 MHz (the GPU goes down meanwhile). An overclock with sys-clk also helps.

## 8. If something fails

- The NRO shows a message if the game files are missing or if the
  `main.dol` is not the right one.
- Errors: `sdmc:/nsmbw/nwii_err.log` (1 MB maximum).
- Full log: put `NWII_LOG=1` in `env.txt` → `sdmc:/nsmbw/nwii.log`
  (slower; includes fps and memory every 5 s). With `NWII_LOG=nxlink` it goes over
  the network to the PC (`nxlink -s nsmbw.nro`).
- If it hangs: HOME button → close the program. If the Switch shows an
  Atmosphère error screen, the report is left in
  `sdmc:/atmosphere/crash_reports/`.

## 9. Uninstalling

Delete `sdmc:/switch/nsmbw.nro` and the `sdmc:/nsmbw/` folder (copy
`nsmbw/nand/` first if you want to keep your save files).

---

[Leer en español](INSTALAR_README_ES.md)
