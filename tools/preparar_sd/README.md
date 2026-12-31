# preparar_sd: prepares the SD card for NSMBWnx

NSMBWnx is a native port of **New Super Mario Bros. Wii** for Nintendo Switch
(homebrew). The `NSMBWnx.nro` app **contains nothing from the game**. The translated program (`NSMBWnx.game`) is built by
`construir_nro` on your PC;
graphics, sounds and levels are read from the SD card, and they come from **your own copy**
of the disc.

`preparar_sd.py` takes your copy (an `.iso` / `.wbfs` image or an already extracted folder),
checks that it is the right version and leaves on the SD card the folder the port needs.

> **You need your own legal copy of the game**, made from your disc. This tool
> downloads nothing, includes no game files or Nintendo keys and does not
> connect to the internet.

The tool prints its messages in English. For Spanish, add `--lang es` (it is also chosen automatically when the
system locale, `LC_ALL` / `LC_MESSAGES` / `LANG`, starts with `es`; `--lang en` forces English).

## Which game works

Only **New Super Mario Bros. Wii from the USA**, ID **SMNE01**, **revision 1**.
The port's code was generated from that exact `main.dol`, so the tool
(and the NRO itself at startup) check its SHA-256. With the European version (SMNP01),
the Japanese one (SMNJ01) or another revision the game would fail, and the tool tells you.

To see the revision in Dolphin: right-click the game → Properties → Info.

## Requirements

- **Python 3.7 or newer** (Windows, Linux or macOS). Nothing needs to be installed with pip.
  - Windows: install it from python.org or the Microsoft Store and tick "Add python.exe to PATH".
- Your game in one of these formats:
  - **Folder extracted** with Dolphin or wit: always works, with nothing else.
  - **`.iso` or `.wbfs` image** (and other formats the tools understand, such as
    `.rvz`): needs **wit** (Wiimms ISO Tools) or **DolphinTool** (comes with Dolphin)
    to read the disc. The tool looks for them by itself in the PATH and in the usual
    installation folders.
- A Switch with **Atmosphère** and the **Homebrew Menu**, and about **550 MB free** on the SD card
  (352 MB for the game + about 150 MB for the NRO + save files and cache).

### Getting wit or DolphinTool (only for images)

- **wit**: https://wit.wiimm.de → download the version for your system (on Windows there is an
  installer; on Linux it is usually in the package manager as `wit`; on macOS, in the
  package from the website).
- **DolphinTool**: it comes inside Dolphin (https://dolphin-emu.org). On Windows it is
  `DolphinTool.exe`, in the same folder as `Dolphin.exe`.
- If you have them in another folder: `--herramienta "RUTA\wit.exe"` or
  `--herramienta "RUTA\DolphinTool.exe"` (`RUTA` = path).

### Without wit or DolphinTool: extract with Dolphin

1. Open Dolphin and add the folder where your game is.
2. Right-click *New Super Mario Bros. Wii* → **Properties** → **Filesystem** tab.
3. Right-click the disc (first line) → **Extract Entire Disc…**
   (or on **Data Partition** → **Extract Entire Partition…**).
4. Choose an empty folder, for example `C:\NSMBW_extraido`.
5. Pass that folder to the tool (see below). It does not matter if `sys/` and `files/` ended up
   inside a subfolder such as `DATA`: the tool finds it.

## Usage on Windows (PowerShell)

Open PowerShell in the folder that contains `preparar_sd.py` (in Explorer:
File → Open Windows PowerShell, or Shift + right-click → "Open PowerShell window here").

Straight to the SD card (drive letter `E:`):

```powershell
python preparar_sd.py "C:\Juegos\New Super Mario Bros. Wii.wbfs" --sd E:
```

From a folder extracted with Dolphin:

```powershell
python preparar_sd.py "C:\NSMBW_extraido" --sd E:
```

Without the SD card at hand (leaves the result in a folder to copy later):

```powershell
python preparar_sd.py "C:\Juegos\NSMBW.iso" --salida "C:\NSMBW_para_SD"
```

If `python` is not recognized, try `py` instead (`py preparar_sd.py ...`).

## Usage on Linux and macOS

```bash
python3 preparar_sd.py ~/Juegos/NSMBW.wbfs --sd /run/media/$USER/SD     # Linux
python3 preparar_sd.py ~/Juegos/NSMBW.wbfs --sd /Volumes/SD              # macOS
python3 preparar_sd.py ~/NSMBW_extraido --salida ~/NSMBW_para_SD         # to a folder
```

## Options

| Option | What it does |
|---|---|
| `--sd LETRA_O_RUTA` | (drive letter or path) Copies directly to `<SD>/switch/NSMBWnx/`. |
| `--salida DIR` | Leaves the result in `DIR/switch/NSMBWnx/` (by default `NSMBWnx_SD` in the current folder). |
| `--nro RUTA` | Also copies `NSMBWnx.nro` and the `NSMBWnx.game` beside it (if it is next to `preparar_sd.py`, it copies them by itself). |
| `--herramienta RUTA` | Path to `wit(.exe)` or `DolphinTool(.exe)`. |
| `--comprobar` | Also compares by SHA-256 what was already copied (slower; useful if you suspect the SD card). |
| `--autotest` | Internal tests with tiny fake data (does not need the game). |
| `--lang en\|es` | Language of the messages and of the comments in a newly created `config.toml` (default: `en`, or `es` with a Spanish locale). |

## What is copied and how much space it takes

```
SD:/
└── switch/
    └── NSMBWnx/
        ├── NSMBWnx.nro      ← the app you open (you copy it, or use --nro)
        ├── NSMBWnx.game     ← the game built on your PC (same)
        ├── data/
        │   ├── sys/         main.dol, boot.bin, bi2.bin, fst.bin, apploader.img (3.8 MB)
        │   └── files/       the 1184 files of the disc (348 MB)
        ├── config.toml      settings (only if it did not exist)
        └── save/            save files (only if it did not exist)
```

Only the files listed by the disc itself (`fst.bin`) are copied; the rest of what the
extraction leaves (`disc/`, `ticket.bin`, `tmd.bin`, `cert.bin`, the update partition…)
is not needed. About **352 MB** in total. While playing, the NRO creates `cache/` (already
prepared graphics) and `logs/`.

The tool:

- checks the disc ID (SMNE01), the revision and the SHA-256 of `main.dol`, and that no
  file is missing or has a size different from what the disc says;
- copies showing progress and then **re-reads and compares every copied file** (SHA-256);
- can be run as many times as you like: what is already right is not copied again, and if
  it was interrupted, it continues where it left off;
- **never deletes anything of yours**: it does not touch `save/` (or `nand/` from old versions) or your
  `config.toml`; it only writes inside `switch/NSMBWnx/data/` and, if they did not exist,
  `config.toml` and `save/`. When reading an image it uses a temporary folder that it deletes when done.

## Copying the port and starting

1. If you did not use `--nro`, copy `NSMBWnx.nro` and `NSMBWnx.game` to `SD:/switch/NSMBWnx/`
   (in the same folder as `data/`).
2. If you used `--salida`, copy the **contents** of that folder (the `switch` folder) to the
   **root** of the SD card; it merges with the `switch/` you already have.
3. Put the SD card in the Switch and open the Homebrew Menu **by holding R while you open
   any installed game** ("title takeover"). From the Album (applet mode) there is not
   enough memory.
4. Choose **NSMBWnx**. The first time there may be a few seconds of black screen while
   the graphics are prepared.

## Common problems

- **"This disc is New Super Mario Bros. Wii from Europe (SMNP01)"** (or another region): the
  port only works with the USA disc. There is no way to convert it.
- **"main.dol is not the one of SMNE01 revision 1"**: it is another revision of the USA disc,
  or the extraction is damaged. Extract or dump the disc again.
- **"The game copy is incomplete or damaged"**: files are missing or have a different size;
  extract the whole disc again (not just some folders).
- **"I found no tool to read Wii disc images"**: install wit or Dolphin, or
  extract the disc with Dolphin and pass the folder (see above).
- **"Cannot find the SD card at …"**: check the drive letter in Explorer (for example
  `E:`) or the path where it is mounted on Linux/macOS.
- **"Not enough space"**: free up space on the SD card (about 352 MB are needed for the game).
- **"After copying, N files do not match"**: the SD card is full, write protected
  or damaged. Try `--comprobar` or another card.
- **I had a previous version in `SD:/nsmbw/`**: the tool warns you. If you want to
  keep your save files, copy the contents of `SD:/nsmbw/nand/` into
  `SD:/switch/NSMBWnx/save/`. You can delete the old folder yourself whenever you want.
- **The Switch shows «No se encontraron los archivos del juego»** ("Game files not found"):
  `SD:/switch/NSMBWnx/data/sys/main.dol` is missing, or the NRO is not in `SD:/switch/NSMBWnx/`.
- **Long paths on Windows**: the tool supports them; if you still see path errors,
  use a short output folder, such as `C:\NSMBW_para_SD`.

---

[Leer en español](LEEME.md)
