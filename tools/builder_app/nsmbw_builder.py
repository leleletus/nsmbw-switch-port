#!/usr/bin/env python3
"""NSMBW Builder: makes the Switch 1 / Switch 2 program and the SD card folder from your own copy of the game.

A small window (or --cli) around Docker or Podman: every compiler runs inside a container, so nothing else has to be
installed. The program contains nothing from the game. Packaged as .exe and .AppImage by .github/workflows/builder-app.yml.
"""
import argparse
import locale
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(getattr(sys, "_MEIPASS", Path(__file__).resolve().parent))
if not getattr(sys, "frozen", False):
    sys.path.insert(0, str(HERE.parent / "preparar_sd"))
import preparar_sd  # noqa: E402  (disc header check; the only module shared with the build itself)

WINDOWS = os.name == "nt"
IMAGE, VOLUME, CONTAINER = "nsmbw-builder", "nsmbw-builder-work", "nsmbw-builder-run"
IMAGE_TYPES = (".iso", ".wbfs", ".ciso", ".wia")
STAGES = ["image", "juego", "herramientas", "recompilar", "pasadas", "uamlib", "vista", "compilar", "switch2"]


def spanish():
    for v in ("LC_ALL", "LC_MESSAGES", "LANG"):
        if os.environ.get(v):
            return os.environ[v].lower().startswith("es")
    try:
        if WINDOWS:
            import ctypes
            return ctypes.windll.kernel32.GetUserDefaultUILanguage() & 0x3FF == 0x0A
        return (locale.getlocale()[0] or "").lower().startswith("es")
    except (AttributeError, ValueError, OSError):
        return False


ES = spanish()


def T(en, es):
    return es if ES else en


class Problem(Exception):
    pass


def clean_env():
    """Environment for external programs: without the library paths of the packaged Python."""
    e = dict(os.environ)
    for v in ("LD_LIBRARY_PATH", "TCL_LIBRARY", "TK_LIBRARY", "PYTHONHOME", "PYTHONPATH"):
        old = e.pop(v + "_ORIG", None)
        if getattr(sys, "frozen", False):
            e.pop(v, None)
        if old:
            e[v] = old
    return e


POPEN = dict(env=clean_env(), stdin=subprocess.DEVNULL, **({"creationflags": 0x08000000} if WINDOWS else {}))


def find_engine():
    """docker or podman, the first one that answers."""
    installed = [e for e in ("podman", "docker") if shutil.which(e)]
    for e in installed:
        try:
            r = subprocess.run([shutil.which(e), "info"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60, **POPEN)
            if r.returncode == 0:
                return shutil.which(e)
        except (OSError, subprocess.TimeoutExpired):
            pass
    if "docker" in installed:
        raise Problem(T("Docker is installed but not running.\nOpen Docker Desktop (on Linux, start the docker service), wait until it "
                        "says it is running and press Build again.",
                        "Docker está instalado pero no está en marcha.\nAbre Docker Desktop (en Linux, arranca el servicio docker), espera a "
                        "que diga que funciona y pulsa Construir otra vez."))
    if installed:
        raise Problem(T("Podman is installed but its machine is not running.\nOpen Podman Desktop and start it, or run:\n"
                        "    podman machine init\n    podman machine start",
                        "Podman está instalado pero su máquina no está en marcha.\nAbre Podman Desktop y arráncala, o ejecuta:\n"
                        "    podman machine init\n    podman machine start"))
    raise Problem(T("Docker or Podman is needed; it provides the compilers.\n\n", "Hace falta Docker o Podman; ahí van los compiladores.\n\n") + (
        T("Install Docker Desktop from https://www.docker.com/products/docker-desktop/ (keep the WSL 2 option on), restart the PC, "
          "open Docker Desktop once and press Build again.",
          "Instala Docker Desktop desde https://www.docker.com/products/docker-desktop/ (deja activada la opción WSL 2), reinicia el PC, "
          "abre Docker Desktop una vez y pulsa Construir otra vez.") if WINDOWS else
        T("Install podman with your package manager, for example:\n    sudo apt install podman\n    sudo dnf install podman\n    sudo pacman -S podman",
          "Instala podman con tu gestor de paquetes, por ejemplo:\n    sudo apt install podman\n    sudo dnf install podman\n    sudo pacman -S podman")))


def check_game(path):
    """Rejects a wrong disc before anything is downloaded. The build checks main.dol by SHA-256 later."""
    p = Path(path)
    if not path or not p.exists():
        raise Problem(T("Choose your copy of the game first (.iso or .wbfs).", "Elige antes tu copia del juego (.iso o .wbfs)."))
    if p.is_dir():
        if not preparar_sd.buscar_juego(p):
            raise Problem(T("That folder has no sys/main.dol and files/.", "Esa carpeta no tiene sys/main.dol y files/."))
        return
    if p.suffix.lower() not in IMAGE_TYPES:
        raise Problem(T("Use an .iso or .wbfs file. For other formats (.rvz, .gcz), convert it to ISO with Dolphin: right click on the game, Convert File.",
                        "Usa un archivo .iso o .wbfs. Si está en otro formato (.rvz, .gcz), conviértelo a ISO con Dolphin: clic derecho en el juego, Convertir archivo."))
    if p.suffix.lower() in (".ciso", ".wia"):
        return
    ident = preparar_sd.id_de_imagen(p)
    if ident is None:
        raise Problem(T("This file does not look like a Wii disc image.", "Este archivo no parece una imagen de disco de Wii."))
    if ident != (preparar_sd.ID_JUEGO, preparar_sd.REVISION):
        raise Problem(T("Only New Super Mario Bros. Wii from the USA, SMNE01 revision 1, works.\nThis file is %s revision %d.",
                        "Solo sirve New Super Mario Bros. Wii de EE. UU., SMNE01 revisión 1.\nEste archivo es %s revisión %d.") % ident)


def bind(src, dst, read_only=False):
    if WINDOWS:
        return ["-v", "%s:%s%s" % (src, dst, ":ro" if read_only else "")]
    return ["--mount", '"type=bind","source=%s","target=%s"%s' % (str(src).replace('"', '""'), dst, ',"readonly"' if read_only else "")]


class Builder:
    def __init__(self, say):
        self.say, self.proc, self.engine, self.cancelled = say, None, None, False

    def stream(self, cmd):
        self.say("$ " + " ".join(map(str, cmd)))
        self.proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                                     errors="replace", **POPEN)
        for line in self.proc.stdout:
            self.say(line.rstrip("\r\n"))
        return self.proc.wait()

    def build(self, game, targets, output, jobs=None):
        check_game(game)
        if not targets:
            raise Problem(T("Choose at least one console.", "Elige al menos una consola."))
        out = Path(output).resolve()
        try:
            out.mkdir(parents=True, exist_ok=True)
        except OSError as e:
            raise Problem(T("Cannot write to %s: %s", "No se puede escribir en %s: %s") % (out, e))
        if shutil.disk_usage(out).free < 2 * 2 ** 30:
            raise Problem(T("Less than 2 GB free in %s.", "Quedan menos de 2 GB libres en %s.") % out)
        payload = HERE / "payload.tar.gz"
        if not payload.exists():
            raise Problem("payload.tar.gz is missing next to nsmbw_builder.py: git archive --format=tar.gz -o %s HEAD" % payload)
        self.engine = find_engine()
        self.say("[%s] stage image" % time.strftime("%H:%M"))
        if self.stream([self.engine, "build", "-t", IMAGE, "-f", str(HERE / "Containerfile"), str(HERE)]):
            raise Problem(T("The image could not be prepared. Check the internet connection and the free disk space; details are in the log.",
                            "No se pudo preparar la imagen. Comprueba la conexión a internet y el espacio en disco; el detalle está en el registro."))
        if self.cancelled:
            raise Problem(T("Cancelled.", "Cancelado."))
        subprocess.run([self.engine, "rm", "-f", CONTAINER], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, **POPEN)
        g = Path(game).resolve()
        folder, name = (g, "") if g.is_dir() else (g.parent, g.name)
        cmd = [self.engine, "run", "--rm", "--init", "--name", CONTAINER, "--security-opt", "label=disable",
               *bind(folder, "/game", True), *bind(out, "/output"), "-v", VOLUME + ":/work",
               "-e", "GAME=" + name, "-e", "TARGETS=" + " ".join(targets), "-e", "UI_LANG=" + ("es" if ES else "en")]
        if jobs:
            cmd += ["-e", "JOBS=%d" % jobs]
        if self.stream(cmd + [IMAGE]):
            raise Problem(T("Cancelled.", "Cancelado.") if self.cancelled else
                          T("The build stopped; the reason is at the end of the log. Press Build to continue from the last finished step.",
                            "La construcción se detuvo; el motivo está al final del registro. Pulsa Construir para seguir desde el último paso terminado."))
        return out

    def cancel(self):
        self.cancelled = True
        if self.engine:
            subprocess.run([self.engine, "rm", "-f", CONTAINER], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, **POPEN)
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()

    def free_space(self):
        e = find_engine()
        self.stream([e, "volume", "rm", "-f", VOLUME])
        self.stream([e, "rmi", "-f", IMAGE])


def program_folder():
    """Folder of the .exe / .AppImage, where the game image is looked for."""
    p = os.environ.get("APPIMAGE") or (sys.executable if getattr(sys, "frozen", False) else None)
    return Path(p).resolve().parent if p else Path.cwd()


def guess_game():
    d = program_folder()
    try:
        found = sorted(p for p in d.iterdir() if p.suffix.lower() in (".iso", ".wbfs"))
    except OSError:
        return ""
    good = [p for p in found if preparar_sd.id_de_imagen(p) == (preparar_sd.ID_JUEGO, preparar_sd.REVISION)]
    return str(good[0]) if good else ""


class Window:
    def __init__(self):
        import tkinter as tk
        from tkinter import filedialog, messagebox, scrolledtext, ttk
        self.fd, self.mb = filedialog, messagebox
        r = self.root = tk.Tk()
        r.title("NSMBW Builder")
        r.minsize(720, 520)
        if not WINDOWS and "clam" in ttk.Style().theme_names():
            ttk.Style().theme_use("clam")
        self.game, self.out = tk.StringVar(value=guess_game()), tk.StringVar(value=str(program_folder() / "NSMBW_SD"))
        self.s1, self.s2, self.status = tk.BooleanVar(value=True), tk.BooleanVar(value=False), tk.StringVar()
        f = ttk.Frame(r, padding=12)
        f.pack(fill="both", expand=True)
        f.columnconfigure(1, weight=1)
        f.rowconfigure(6, weight=1)
        ttk.Label(f, wraplength=680, text=T(
            "Choose your own copy of New Super Mario Bros. Wii (USA, .iso or .wbfs). The builder makes the program for your console and a "
            "folder ready to copy to the SD card. Nothing is uploaded.",
            "Elige tu propia copia de New Super Mario Bros. Wii (EE. UU., .iso o .wbfs). El programa crea la versión para tu consola y una "
            "carpeta lista para copiar a la SD. No se sube nada.")).grid(row=0, column=0, columnspan=3, sticky="w", pady=(0, 10))
        for row, label, var, action in ((1, T("Game", "Juego"), self.game, self.pick_game), (2, T("Result folder", "Carpeta del resultado"), self.out, self.pick_out)):
            ttk.Label(f, text=label).grid(row=row, column=0, sticky="w")
            ttk.Entry(f, textvariable=var).grid(row=row, column=1, sticky="ew", padx=6, pady=3)
            ttk.Button(f, text=T("Browse…", "Buscar…"), command=action).grid(row=row, column=2)
        c = ttk.Frame(f)
        c.grid(row=3, column=0, columnspan=3, sticky="w", pady=8)
        ttk.Label(c, text=T("Console:", "Consola:")).pack(side="left", padx=(0, 8))
        ttk.Checkbutton(c, text="Switch 1", variable=self.s1).pack(side="left", padx=4)
        ttk.Checkbutton(c, text="Switch 2 (experimental)", variable=self.s2).pack(side="left", padx=4)
        b = ttk.Frame(f)
        b.grid(row=4, column=0, columnspan=3, sticky="ew")
        self.go = ttk.Button(b, text=T("Build", "Construir"), command=self.start)
        self.stop = ttk.Button(b, text=T("Cancel", "Cancelar"), command=self.cancel, state="disabled")
        self.free = ttk.Button(b, text=T("Free disk space", "Liberar espacio"), command=self.free_space)
        self.go.pack(side="left"), self.stop.pack(side="left", padx=6), self.free.pack(side="right")
        self.bar = ttk.Progressbar(f, maximum=len(STAGES))
        self.bar.grid(row=5, column=0, columnspan=3, sticky="ew", pady=8)
        self.log = scrolledtext.ScrolledText(f, height=14, wrap="word", state="disabled")
        self.log.grid(row=6, column=0, columnspan=3, sticky="nsew")
        ttk.Label(f, textvariable=self.status).grid(row=7, column=0, columnspan=3, sticky="w", pady=(8, 0))
        self.status.set(T("Ready. The first build downloads about 2 GB.", "Listo. La primera vez descarga unos 2 GB."))
        self.q, self.builder, self.t0, self.no_pgo = queue.Queue(), None, 0, False
        r.protocol("WM_DELETE_WINDOW", self.close)
        r.after(100, self.poll)

    def pick_game(self):
        p = self.fd.askopenfilename(title=T("Your copy of the game", "Tu copia del juego"),
                                    filetypes=[(T("Wii disc image", "Imagen de disco de Wii"), "*.iso *.ISO *.wbfs *.WBFS *.ciso *.wia"), ("*", "*")])
        if p:
            self.game.set(p)

    def pick_out(self):
        p = self.fd.askdirectory(title=T("Result folder", "Carpeta del resultado"))
        if p:
            self.out.set(p)

    def run(self, work):
        self.go["state"] = self.free["state"] = "disabled"
        self.stop["state"] = "normal"
        self.t0, self.no_pgo = time.time(), False
        self.builder = Builder(lambda s: self.q.put(("line", s)))

        def body():
            try:
                self.q.put(("ok", work(self.builder)))
            except Problem as e:
                self.q.put(("bad", str(e)))
            except Exception as e:  # shown to the user instead of a silent dead window
                self.q.put(("bad", "%s: %s" % (type(e).__name__, e)))
        threading.Thread(target=body, daemon=True).start()

    def start(self):
        game, out = self.game.get(), self.out.get()
        targets = [n for n, v in (("1", self.s1), ("2", self.s2)) if v.get()]
        self.run(lambda b: b.build(game, targets, out))

    def free_space(self):
        if self.mb.askokcancel("NSMBW Builder", T("Delete the compilers and intermediate files of the builder? Your results stay. The next build downloads them again.",
                                                  "¿Borrar los compiladores y archivos intermedios de este programa? Tus resultados se quedan. La próxima vez se descargarán otra vez.")):
            self.run(lambda b: b.free_space())

    def cancel(self):
        self.stop["state"] = "disabled"
        threading.Thread(target=self.builder.cancel, daemon=True).start()

    def close(self):
        if self.go["state"].__str__() == "disabled":
            if not self.mb.askokcancel("NSMBW Builder", T("Stop the build and close?", "¿Parar la construcción y cerrar?")):
                return
            self.builder.cancel()
        self.root.destroy()

    def poll(self):
        lines = []
        try:
            while True:
                kind, v = self.q.get_nowait()
                if kind == "line":
                    m = re.match(r"\[\d\d:\d\d(?::\d\d)?\] (?:stage|etapa) (\w+)", v)
                    if m and m[1] in STAGES:
                        self.bar["value"] = STAGES.index(m[1])
                        self.status.set(T("Step: %s", "Paso: %s") % m[1])
                    self.no_pgo |= v == "@@NOPGO"
                    if not v.startswith("@@"):
                        lines.append(v)
                else:
                    self.go["state"] = self.free["state"] = "normal"
                    self.stop["state"] = "disabled"
                    self.finish(kind, v)
        except queue.Empty:
            pass
        if lines:
            self.log["state"] = "normal"
            self.log.insert("end", "\n".join(lines) + "\n")
            self.log.see("end")
            self.log["state"] = "disabled"
        self.root.after(100, self.poll)

    def finish(self, kind, v):
        if kind == "bad":
            self.status.set(T("Stopped.", "Detenido."))
            self.mb.showerror("NSMBW Builder", v)
        elif v:
            self.bar["value"] = len(STAGES)
            self.status.set(T("Done in %d min: %s", "Terminado en %d min: %s") % ((time.time() - self.t0) / 60, v))
            self.mb.showinfo("NSMBW Builder", done_text(v, self.no_pgo))
        else:
            self.status.set(T("Disk space freed.", "Espacio liberado."))


def done_text(out, no_pgo):
    t = T("Done.\n\nOpen the folder of your console inside\n%s\nand copy the \"switch\" folder to the root of the SD card.",
          "Terminado.\n\nAbre la carpeta de tu consola dentro de\n%s\ny copia la carpeta «switch» a la raíz de la SD.") % out
    if no_pgo:
        t += T("\n\nThe exact compiler version was not available, so the game was built without its optimization profile and will be slower.",
               "\n\nNo estaba disponible la versión exacta del compilador: el juego se hizo sin su perfil de optimización e irá más lento.")
    return t


def self_test(report):
    """Used by the packaging workflow: the window opens and the bundled files are there."""
    lines = []
    try:
        w = Window()
        w.root.update()
        lines.append("window ok, tk %s" % w.root.tk.call("info", "patchlevel"))
        w.root.destroy()
        for f in ("Containerfile", "payload.tar.gz"):
            lines.append("%s %d bytes" % (f, (HERE / f).stat().st_size))
        try:
            check_game(__file__ if Path(__file__).exists() else sys.executable)
            lines.append("FAILED: accepted a wrong file")
        except Problem:
            lines.append("wrong file rejected")
        try:
            lines.append("engine: " + find_engine())
        except Problem as e:
            lines.append("engine: none (%s)" % str(e).splitlines()[0])
        lines.append("OK")
    except Exception as e:
        lines.append("FAILED: %r" % e)
    Path(report).write_text("\n".join(lines) + "\n", encoding="utf-8")
    return 0 if lines[-1] == "OK" and not any(x.startswith("FAILED") for x in lines) else 1


def main():
    ap = argparse.ArgumentParser(description="Builds the Switch program and SD card folder of NSMBW from your own copy of the game.")
    ap.add_argument("game", nargs="?", help=".iso / .wbfs, or folder extracted from the disc")
    ap.add_argument("--cli", action="store_true", help="no window")
    ap.add_argument("--console", choices=("1", "2", "both"), default="1", help="Switch 1 (default), Switch 2 or both")
    ap.add_argument("--output", default=str(program_folder() / "NSMBW_SD"), help="result folder")
    ap.add_argument("--jobs", type=int, help="parallel compilations (default: according to the free memory)")
    ap.add_argument("--self-test", metavar="REPORT", help=argparse.SUPPRESS)
    a = ap.parse_args()
    if a.self_test:
        return self_test(a.self_test)
    if not a.cli:
        w = Window()
        if a.game:
            w.game.set(a.game)
        w.root.mainloop()
        return 0
    seen = []
    b = Builder(lambda s: (seen.append(s) if s.startswith("@@") else print(s, flush=True)))
    try:
        out = b.build(a.game or guess_game(), ["1", "2"] if a.console == "both" else [a.console], a.output, a.jobs)
    except Problem as e:
        print("\nERROR: %s" % e, file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        b.cancel()
        return 130
    print("\n" + done_text(out, "@@NOPGO" in seen))
    return 0


if __name__ == "__main__":
    sys.exit(main())
