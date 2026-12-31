#!/usr/bin/env python3
"""Tests of the app NSMBWnx on a PC:  python3 tests/run_tests.py <your SMNE01 folder: sys/ and files/> <NSMBWnx.game you built> [pictures folder]
A local server plays the part of GitHub. The game folder is only read (the broken copies are made of links)."""
import hashlib, http.server, json, os, shutil, subprocess, sys, tempfile, threading, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
EXE = HERE.parent / "build_pc/setup_pc"
FONT = os.environ.get("FONT") or subprocess.check_output(["fc-match", "-f", "%{file}", "Noto Sans:style=Regular"], text=True)
game, nro = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
pics = Path(sys.argv[3]).resolve() if len(sys.argv) > 3 else None
tmp = Path(tempfile.mkdtemp(prefix="nsmbw_setup_"))
NEW = os.urandom(3_000_000)
mode = {}
NOTES = "## What's new\r\n\r\n- **First** change with `code` \u2014 and \u00f1\n- Second change\n\n### Known issues\n" + "\n".join("- Long line number %d about something that changed in this version of the port, long enough to wrap when it is drawn" % i for i in range(30))


class Server(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a): pass

    def do_GET(self):
        base = "http://127.0.0.1:%d" % self.server.server_port
        if self.path.endswith("/releases/latest"):
            if mode.get("hang"): time.sleep(12); return
            if mode.get("api"):
                self.send_response(mode["api"]); self.end_headers(); return
            sha = hashlib.sha256(NEW).hexdigest() if not mode.get("bad_sha") else "0" * 64
            a = {"name": "NSMBWnx-Switch1.nro", "uploader": {"login": "x", "id": 1}, "size": len(NEW), "browser_download_url": base + "/file"}
            if not mode.get("no_digest"): a["digest"] = "sha256:" + sha
            other = {"name": "NSMBWnx-Switch2.nro", "size": 5, "digest": "sha256:" + "1" * 64, "browser_download_url": base + "/wrong"}
            assets = [other, a]
            if mode.get("sidecar"): assets.append({"name": "NSMBWnx-Switch1.nro.sha256", "size": 80, "browser_download_url": base + "/sha"})
            if mode.get("no_asset"): assets = []
            b = json.dumps({"url": "u", "author": {"login": "l"}, "tag_name": mode.get("tag", "v1.0.8"), "name": "n", "assets": assets, "body": NOTES}).encode()
        elif self.path == "/sha": b = (hashlib.sha256(NEW).hexdigest() + "  NSMBWnx-Switch1.nro\n").encode()
        elif self.path == "/file":
            if mode.get("gone"): self.send_response(404); self.end_headers(); return
            b = NEW + b"x" if mode.get("bigger") else NEW
        else: self.send_response(500); self.end_headers(); return
        self.send_response(200); self.send_header("Content-Length", str(len(b))); self.end_headers()
        try:
            if self.path == "/file" and mode.get("cut_once"): mode.pop("cut_once"); self.wfile.write(b[:1_000_000]); return
            for i in range(0, len(b), 100_000):
                self.wfile.write(b[i:i + 100_000])
                if self.path == "/file" and mode.get("slow"): time.sleep(0.1)
        except OSError: pass


srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Server)
threading.Thread(target=srv.serve_forever, daemon=True).start()
API = "http://127.0.0.1:%d" % srv.server_port
good = tmp / "good"; good.mkdir()
(good / "NSMBWnx.game").symlink_to(nro); (good / "data").symlink_to(game)
me = tmp / "NSMBWnx-Switch1.nro"; cfg = tmp / "app.cfg"
import struct
_b = nro.read_bytes(); _n = struct.unpack_from("<I", _b, 0x18)[0]; HAVE = _b[_n + struct.unpack_from("<Q", _b, _n + 0x18)[0] + 0x3060:][:16].rstrip(b"\0").decode()  # version inside the game file given
count = failed = 0


def run(name, script, want, port=good, api_url=API, lang="en", version="1.0.7", self_nro=None, keep_cfg=False, files=None, panel=True, game_version=None, starts=None, **m):
    """files: expected state of this program's file: 'old', 'new'. starts: what it must start next"""
    global count, failed
    mode.clear(); mode.update(m)
    for c in (cfg, Path(str(cfg) + ".game"), Path(str(cfg) + ".files")):
        if not keep_cfg: c.unlink(missing_ok=True)
    me.write_bytes(b"old program")
    r = subprocess.run([EXE, port, me if self_nro is None else self_nro, cfg, version, game_version or HAVE, api_url, lang, FONT, script], cwd=tmp, env=dict({k: v for k, v in os.environ.items() if k != "PANEL"}, **({"PANEL": "1"} if panel else {})), capture_output=True, text=True, timeout=120)
    out = r.stdout.strip()
    ok = r.returncode == 0 and out.startswith("result %d" % want) and not r.stderr
    if want == LAUNCH: ok &= out == "result 2 %s" % (starts or port / "NSMBWnx.game")
    if files:
        ok &= me.read_bytes() == (NEW if files == "new" else b"old program") and not Path(str(me) + ".new").exists()
        ok &= Path(str(me) + ".old").exists() == (files == "new")
    Path(str(me) + ".old").unlink(missing_ok=True)
    count += 1; failed += not ok
    print("%-4s %-34s %s" % ("ok" if ok else "BAD", name, "" if ok else "rc=%d out=%r err=%s" % (r.returncode, out, r.stderr[:1500])), flush=True)


RUN, EXIT, LAUNCH = 0, 1, 2
run("ready, same version, plays", "w,m50,sready_en,A", LAUNCH, tag="v1.0.0")
run("ready, Spanish", "w,m50,sready_es,Y,spc_es,B,A", LAUNCH, lang="es", tag="v1.0.0")
run("PC steps, English", "w,m50,Y,spc_en,+", EXIT, tag="v1.0.0")
run("offline still plays", "w,m50,soffline_es,A", LAUNCH, api_url="-offline", lang="es")
run("GitHub answers 403", "w,m50,sapi403_en,A", LAUNCH, api=403)
empty = tmp / "empty"; empty.mkdir()
run("nothing installed: A does nothing", "w,m50,A,snothing_es,+", EXIT, port=empty, lang="es", tag="v1.0.0")
run("nothing installed, English", "w,m50,A,snothing_en,+", EXIT, port=empty, tag="v1.0.0")
run("first picture while checking", "schecking_en,w,+", EXIT, tag="v1.0.0")

wrong = tmp / "wrong"; (wrong / "data/sys").mkdir(parents=True); (wrong / "data/files").mkdir()
(wrong / "data/sys/main.dol").write_bytes(b"another game"); (wrong / "NSMBWnx.game").write_bytes(nro.read_bytes()[:5_000_000])
run("wrong disc and cut .nro", "w,m50,A,swrong_es,+", EXIT, port=wrong, lang="es", tag="v1.0.0")

part = tmp / "part"; (part / "data").mkdir(parents=True); (part / "NSMBWnx.game").symlink_to(nro); (part / "data/sys").symlink_to(game / "sys")
shutil.copytree(game / "files", part / "data/files", copy_function=lambda s, d: os.symlink(os.path.realpath(s), d))
links = sorted(p for p in (part / "data/files").rglob("*") if p.is_symlink())
links[3].unlink(); links[10].unlink(); links[10].write_bytes(b"cut")
run("one file missing, one cut: told", "w,m50,spart_es,+", EXIT, port=part, lang="es", tag="v1.0.0")
badfst = tmp / "badfst"; (badfst / "data/sys").mkdir(parents=True); (badfst / "data/files").symlink_to(game / "files"); (badfst / "NSMBWnx.game").symlink_to(nro)
for n in ("main.dol", "boot.bin"): (badfst / "data/sys" / n).symlink_to(game / "sys" / n)
f = bytearray((game / "sys/fst.bin").read_bytes())
for name, change in (("fst: huge count", lambda b: b.__setitem__(slice(8, 12), b"\xff" * 4)), ("fst: bad names", lambda b: b.__setitem__(slice(12, 600), b"\x01" + b"\xff" * 587)), ("fst: cut", lambda b: b.__delitem__(slice(500, None)))):
    b = bytearray(f); change(b); (badfst / "data/sys/fst.bin").write_bytes(b)
    run(name, "w,m50,A,+", EXIT, port=badfst, tag="v1.0.0")

run("offer, later, plays", "w,m50,soffer_en,B,A", LAUNCH, files="old")
run("offer in Spanish", "w,m50,soffer_es,B,shome_offer_es,+", EXIT, lang="es", files="old")
run("update", "w,m50,A,w,m50,supdated_es,+", EXIT, lang="es", files="new")
run("update, then this app again", "w,m50,A,w,m50,A", LAUNCH, files="new", starts=me)
run("update with a .sha256 file", "w,m50,A,w,m50,+", EXIT, files="new", no_digest=1, sidecar=1)
run("no SHA-256: refused", "w,m50,A,w,m50,snosha_en,B,+", EXIT, files="old", no_digest=1)
run("wrong SHA-256: refused", "w,m50,A,w,m50,sbadsha_es,B,A", LAUNCH, lang="es", files="old", bad_sha=1)
run("file 404", "w,m50,A,w,m50,B,+", EXIT, files="old", gone=1)
run("connection cut once: retried", "w,m50,A,w,m50,+", EXIT, files="new", cut_once=1)
run("cancelled", "w,m50,A,m900,m1,sdownloading_es,B,w,m50,scancelled_es,B,A", LAUNCH, lang="es", files="old", slow=1)
run("closed during the download", "w,m50,A,m500", RUN, files="old", slow=1)
run("skip this version", "w,m50,X,A", LAUNCH, files="old")
assert cfg.read_text() == "skip=1.0.8\n"
run("skipped: not offered again", "w,m50,A", LAUNCH, files="old", keep_cfg=True)
cfg.write_text("skip=1.0.8\n")
run("a newer one is offered again", "w,m50,B,A", LAUNCH, files="old", keep_cfg=True, tag="v1.0.9")
run("release without this file", "w,m50,A", LAUNCH, files="old", no_asset=1)
run("own path unknown: no offer", "w,m50,A", LAUNCH, self_nro="")

# without L held: straight into the game unless there is something to say.
A = dict(panel=False)
run("auto: offline, complete", "a", LAUNCH, api_url="-offline", **A)
run("auto: online, up to date", "a", LAUNCH, tag="v" + HAVE, **A, version=HAVE)
run("auto: GitHub answers 403", "a", LAUNCH, api=403, **A)
run("auto: GitHub never answers", "a", LAUNCH, hang=1, **A)
run("auto: no route to GitHub", "a", LAUNCH, api_url="http://127.0.0.1:1", **A)
run("auto: files missing, offline: stays", "a,sauto_part_es,+", EXIT, port=part, api_url="-offline", lang="es", **A)
run("auto: nothing installed: stays", "a,+", EXIT, port=empty, tag="v1.0.0", **A)
run("auto: new version of this app: asks", "a,sauto_offer_es", RUN, lang="es", files="old", **A)
run("auto: later: into the game", "w,m50,B,a", LAUNCH, files="old", **A)
run("auto: update accepted", "w,m50,A,w,m50,+", EXIT, files="new", **A)
run("auto: update failed, go on: game", "w,m50,A,w,m50,B,a", LAUNCH, files="old", gone=1, **A)
run("auto: release without this file: game", "a", LAUNCH, no_asset=1, tag="v9.0.0", **A)
G = dict(game_version="9.0.0", tag="v1.0.7", **A)
run("auto: improvements to the game: tells", "a,sgame_new_es", RUN, lang="es", **G)
run("auto: the same in English, offline", "a,sgame_new_en", RUN, api_url="-offline", **G)
run("auto: improvements, play", "a,A", LAUNCH, **G)
run("auto: improvements, not again", "a,X,a", LAUNCH, **G)
assert Path(str(cfg) + ".game").read_text() == "skip=9.0.0\n" and not cfg.exists()
Path(str(cfg) + ".game").write_text("skip=9.0.0\n")
run("auto: told before: game", "a", LAUNCH, keep_cfg=True, **G)
run("auto: later improvements are told", "a", RUN, keep_cfg=True, **dict(G, game_version="9.0.1"))
P = dict(port=part, tag="v1.0.0", **A)
run("auto: files missing: tells", "a", RUN, **P)
run("auto: files missing, play anyway", "a,A", LAUNCH, **P)
run("auto: files missing, not again", "a,X,a", LAUNCH, **P)
links[20].unlink()
run("auto: one more is missing: tells", "a", RUN, keep_cfg=True, **P)
old = tmp / "old"; old.mkdir(); (old / "NSMBWnx.nro").symlink_to(nro); (old / "data").symlink_to(game)
run("auto: game under its old name", "a", LAUNCH, port=old, tag="v1.0.0", starts=old / "NSMBWnx.nro", **A)
onlyapp = tmp / "onlyapp"; onlyapp.mkdir(); (onlyapp / "NSMBWnx.nro").write_bytes(b"this app"); (onlyapp / "data").symlink_to(game)
run("auto: only this app: the game is missing", "a,A,sno_game_es,+", EXIT, port=onlyapp, tag="v1.0.0", lang="es", **A)
run("L held: stays in the panel", "a,+", EXIT, tag="v" + HAVE, version=HAVE)
run("L seen late, while it checks: stays in the panel", "m5,L,a,+", EXIT, tag="v" + HAVE, **A, version=HAVE)

if pics:
    pics.mkdir(parents=True, exist_ok=True)
    for p in tmp.glob("*.ppm"): subprocess.run(["ffmpeg", "-v", "error", "-y", "-i", p, pics / (p.stem + ".png")], check=True)
shutil.rmtree(tmp)
print("%d tests, %d failed" % (count, failed))
sys.exit(failed != 0)
