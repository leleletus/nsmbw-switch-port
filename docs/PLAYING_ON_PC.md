# Playing on PC (Linux)

This is a translation of the contents of `LEEME.txt` (in Spanish), which ships inside the `NSMBW-PC-rX.tar.zst` package.
To build it yourself, see [BUILDING_PC_LINUX.md](BUILDING_PC_LINUX.md).

```text
NEW SUPER MARIO BROS. Wii (PC port for Linux, test version r6)
=======================================================================

This is NOT an emulator: it is the game recompiled to run directly on Linux.
It is a TEST version: there may be bugs. If you see one, your reports help a lot.

WHAT YOU NEED
- Your own copy of New Super Mario Bros. Wii, USA version (code SMNE01),
  in .wbfs or .iso format. This package does NOT include the game.
- The "wit" program to extract the disc (only once):
      sudo pacman -S wit
- 64-bit Linux with OpenGL 4.x (tested on CachyOS with Intel Arc graphics / Mesa).

HOW TO PLAY
1. Unpack the folder wherever you want.
2. Double-click "Jugar" (Play).
   THE FIRST TIME it asks you to choose your .wbfs/.iso and extracts it (~1 minute) into the
   "juego" folder. The following times it opens the game directly.
   (Alternative: copy the .wbfs/.iso into "juego" before opening. You can
   also run ./jugar.sh from a terminal.)
3. With a new save, "Se han creado datos..." (data has been created) appears; press X (or A on the controller).

Your save is stored in the "nand" folder. To start from scratch, delete it.
The first time there may be small stutters while the graphics are prepared;
they are saved in shadercache.bin and from the second time on it no longer happens.

CONTROLS (the game thinks you are using a sideways Wii Remote)
  Keyboard (player 1):
    Arrows ......... move
    X .............. 2 (jump / accept)
    Z .............. 1 (run, fireball / back)
    A / S .......... Wii Remote A / B buttons
    Enter .......... + (pause)        Backspace .. -
    H .............. HOME
    C .............. shake (spin jump, lift objects)
    Q / E .......... tilt left / right

  Controller (Xbox, PlayStation, 8BitDo, Pro Controller...):
    D-pad or left stick ......... move
    A or B ...................... jump            X or Y ... run
    LB / L ...................... A               LT / ZL . B
    Start / Select .............. + / -          Center button ... HOME
    RB or RT .................... shake
    Right stick ................. tilt (or the gyroscope if the controller has one)

MULTIPLAYER (2 to 4 players)
  - Player 1 = keyboard + the first controller.
  - Each controller you connect is the next player (2, 3, 4), also with the
    game already open.
  - Joy-Con over Bluetooth: an L+R pair counts as one controller. So that each Joy-Con
    is one player, open nsmbw.toml and under [input] put:   joycon_mode = "single"
  - More options (2 players on one keyboard, button remapping) in nsmbw.toml.

IF YOU SEE A BUG
  - F12 = saves the last ~2 seconds of video (press it right after the bug).
  - F11 = saves a screenshot.
  They are saved in the "capturas" folder.
  - Then double-click "crear_reporte.sh" (or run it in a terminal):
    it creates reporte_nsmbw.tar.gz with the logs, the captures and data about your PC
    (CPU, graphics). It does NOT include the game or your save. Send that file.
  - Also tell me: what you were doing, in which level, and whether it was slow (the FPS
    are shown in the window title).

Files: NSMBW = the game · Jugar = launcher (it only runs jugar.sh) ·
nsmbw.toml = configuration · logs/ = logs of the last session.
```

## Internal resolution (`nsmbw.toml`)

Since r7, in the `[graphics]` section of `nsmbw.toml`:

```toml
[graphics]
internal_resolution = "auto"   # or 1, 2, 3, 4
```

| Value | Effect |
|---|---|
| `"auto"` (default, also if the line is missing) | follows the window size: 720p → 2x, 1080p and 1440p → 3x, 4K → 4x |
| `1` | the Wii resolution (640x528), the lightest |
| `2`, `3`, `4` | fixed: sharper and more work for the graphics card |

If the PC is struggling, set `1` or `2`. The game textures do not change; edges, text and
effects look cleaner. For tests, the `NWII_INTERNAL_RES=1..4` variable overrides the toml (see [DEPURAR.md](DEPURAR.md), Spanish).

---

[Leer en español](JUGAR_PC.md)
