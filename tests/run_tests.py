#!/usr/bin/env python3
"""End-to-end sync tests: real server (server/app.py), real macOS client (macos/savedata-sync)
and the real PSP client code built for the Mac (build/psp-host, see build.sh).

Every scenario gets a fresh server and fresh devices in a temp folder.
Usage: .venv/bin/python run_tests.py [name-filter]
"""
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import traceback
import urllib.request
import json
import threading
import http.server

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.environ.get("REPO", os.path.join(HERE, ".."))
PSP_HOST = os.environ.get("PSP_HOST", os.path.join(HERE, "build", "psp-host"))
MAC_BIN = os.path.join(REPO, "macos", "savedata-sync")
SERVER = os.path.join(REPO, "server", "app.py")
API_KEY = "testkey"

ANSI = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")

results = []
servers = []


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def write(path, data, mtime=None):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data if isinstance(data, bytes) else data.encode())
    if mtime is not None:
        os.utime(path, (mtime, mtime))


def read(path):
    with open(path, "rb") as f:
        return f.read()


def ts(s):
    """Local time 'YYYY-MM-DD HH:MM' -> unix time"""
    return time.mktime(time.strptime(s, "%Y-%m-%d %H:%M"))


class Server:
    def __init__(self, root):
        self.dir = os.path.join(root, "server-data")
        self.port = free_port()
        env = dict(os.environ, SYNC_SAVES_DIR=self.dir, SYNC_PORT=str(self.port), SYNC_API_KEY=API_KEY)
        self.log = open(os.path.join(root, "server.log"), "w")
        self.proc = subprocess.Popen([sys.executable, SERVER], cwd=os.path.dirname(SERVER),
                                     env=env, stdout=self.log, stderr=subprocess.STDOUT)
        for _ in range(100):
            try:
                urllib.request.urlopen(f"http://127.0.0.1:{self.port}/health", timeout=1)
                return
            except Exception:
                time.sleep(0.1)
        raise RuntimeError("server did not start")

    def __new__(cls, *a, **k):
        obj = super().__new__(cls)
        servers.append(obj)
        return obj

    def get(self, path):
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}{path}", headers={"X-API-Key": API_KEY})
        with urllib.request.urlopen(req) as r:
            return r.read()

    def listing(self, kind):
        return {e["game_id"]: e for e in json.loads(self.get("/" + kind))["saves"]}

    def stop(self):
        self.proc.terminate()
        self.proc.wait()
        self.log.close()


class Psp:
    """The PSP client: memory stick in <root>/ms0, app in ms0:/PSP/GAME/SaveDataSync"""

    def __init__(self, root, port, files_conf=None, env=None):
        self.ms0 = os.path.join(root, "ms0")
        self.app = os.path.join(self.ms0, "PSP", "GAME", "SaveDataSync")
        self.savedata = os.path.join(self.ms0, "PSP", "SAVEDATA")
        os.makedirs(self.app, exist_ok=True)
        os.makedirs(self.savedata, exist_ok=True)
        write(os.path.join(self.app, "savedata-sync.conf"), f"host=127.0.0.1\nport={port}\napi_key={API_KEY}\n")
        if files_conf:
            write(os.path.join(self.app, "savedata-sync-files.conf"), files_conf)
        self.env = env or {}

    def sync(self, kind="saves", list_buttons=None, conflict="X"):
        """Runs Sync Saves / Sync Files through the menu. list_buttons are pressed on the sync
        list (then X), conflict answers the WARNING screen. Returns a dict with the screens."""
        env = dict(os.environ, MS0_ROOT=self.ms0, **self.env)
        env.pop("PSP_BUTTONS", None)
        proc = subprocess.Popen([PSP_HOST], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, env=env, text=True, bufsize=1)
        want = 0 if kind == "saves" else 1
        queue = list(list_buttons or [])
        out = {"lists": [], "warnings": 0, "results": [], "log": []}
        synced = False
        screen = []
        in_screen = False
        while True:
            line = proc.stdout.readline()
            if not line:
                break
            out["log"].append(line)
            if line.startswith("=== SCREEN"):
                screen, in_screen = [], True
                continue
            if in_screen and line.startswith("|"):
                screen.append(line[1:].rstrip("\n"))
                continue
            if line.startswith("=== END"):
                in_screen = False
                text = "\n".join(screen)
                if "Sync Saves" in text and "Sync Files" in text and "Settings" in text:
                    opts = ("Sync Saves", "Sync Files", "Settings", "Exit")
                    sel = next(i for i, o in enumerate(opts)
                               for l in screen if l.strip() == "> " + o)
                    target = 3 if synced else want
                    btn = "DOWN" if sel != target else "X"
                    if btn == "X" and not synced:
                        synced = True
                elif "On  Action" in text:
                    out["lists"].append(parse_psp_list(screen))
                    btn = queue.pop(0) if queue else "X"
                elif screen and screen[0].startswith("WARNING"):
                    out["warnings"] += 1
                    out["warning_text"] = text
                    btn = conflict
                else:
                    out["results"].append(text)
                    btn = "X"
                proc.stdin.write(btn + "\n")
                proc.stdin.flush()
        proc.wait(timeout=30)
        out["rc"] = proc.returncode
        out["text"] = "".join(out["log"])
        if proc.returncode != 0:
            raise AssertionError("PSP client exited with %d:\n%s" % (proc.returncode, out["text"][-3000:]))
        out["rows"] = out["lists"][0] if out["lists"] else []
        return out


def parse_psp_list(screen):
    rows = []
    for l in screen:
        if len(l) < 16 or l[6:14].strip() not in ("UPLOAD", "DOWNLOAD", "SKIP"):
            continue
        rows.append({"on": l[2:5] == "[x]", "action": l[6:14].strip(), "flipped": l[14:15] == "*",
                     "conflict": l[15:16] == "!", "id": l[16:30].strip()})
    return rows


class Mac:
    def __init__(self, root, port, files_conf=None):
        self.dir = os.path.join(root, "mac")
        self.savedata = os.path.join(self.dir, "SAVEDATA")
        os.makedirs(self.savedata, exist_ok=True)
        self.bin = os.path.join(self.dir, "savedata-sync")
        shutil.copy(MAC_BIN, self.bin)
        write(os.path.join(self.dir, "savedata-sync.conf"),
              f"host=127.0.0.1\nport={port}\napi_key={API_KEY}\nsavedata_path={self.savedata}\n")
        if files_conf:
            write(os.path.join(self.dir, "savedata-sync-files.conf"), files_conf)

    def sync(self, answers=None, dry=False):
        """-y unless answers (stdin lines) are given"""
        args = [self.bin]
        if dry:
            args.append("-n")
        elif answers is None:
            args.append("-y")
        p = subprocess.run(args, input="".join(a + "\n" for a in (answers or [])), capture_output=True,
                           text=True, timeout=60)
        text = ANSI.sub("", p.stdout + p.stderr).replace("\r", "\n")
        rows = []
        for l in text.splitlines():
            m = re.match(r"^  (UPLOAD!?|DOWNLOAD!?|SKIP)\s+(\S+)", l)
            if m:
                rows.append({"action": m.group(1).rstrip("!"), "conflict": m.group(1).endswith("!"),
                             "id": m.group(2)})
        if p.returncode not in (0, 1):
            raise AssertionError("mac client rc %d\n%s" % (p.returncode, text))
        return {"rows": rows, "text": text, "rc": p.returncode}


# ---------------------------------------------------------------------------
# Helpers for assertions
# ---------------------------------------------------------------------------

def actions(res):
    return {r["id"]: (r["action"] + ("!" if r.get("conflict") else "")) for r in res["rows"]
            if r["action"] != "SKIP"}


class KnownIssue(Exception):
    pass


def expect(cond, msg):
    if not cond:
        raise AssertionError(msg)


def expect_actions(res, want, who):
    got = actions(res)
    expect(got == want, f"{who}: expected {want}, got {got}\n--- output ---\n{res['text'][-2500:]}")


def stable(psp, mac, kinds=("saves", "files")):
    """Everything in sync: no device wants to do anything (no ping-pong)"""
    for kind in kinds:
        if psp:
            r = psp.sync(kind)
            expect_actions(r, {}, f"PSP {kind} (stability)")
    if mac:
        r = mac.sync()
        expect_actions(r, {}, "Mac (stability)")


# ---------------------------------------------------------------------------
# Scenarios
# ---------------------------------------------------------------------------

TESTS = []


def test(fn):
    TESTS.append(fn)
    return fn


def setup(root, files=False, psp_env=None):
    srv = Server(root)
    pconf = mconf = None
    if files:
        pconf = "cfg=ms0:/PSP/SAVEDATA/CFG.BIN\ndir=ms0:/PSP/MYDIR/\n"
        mconf = f"cfg={root}/mac/SAVEDATA/CFG.BIN\ndir={root}/mac/MYDIR/\n"
    psp = Psp(os.path.join(root, "psp"), srv.port, pconf, psp_env)
    mac = Mac(root, srv.port, mconf)
    return srv, psp, mac


def psp_save(psp, name, data, mtime=None):
    write(os.path.join(psp.savedata, "GAME00001", name), data, mtime)


def mac_save(mac, name, data, mtime=None):
    write(os.path.join(mac.savedata, "GAME00001", name), data, mtime)


def base_saves(root, psp_env=None):
    """PSP uploads v1, Mac downloads it: all three have the same save + sync history"""
    srv, psp, mac = setup(root, psp_env=psp_env)
    psp_save(psp, "DATA.BIN", "v1", ts("2026-06-01 10:00"))
    expect_actions(psp.sync(), {"GAME00001": "UPLOAD"}, "PSP first upload")
    expect_actions(mac.sync(), {"GAME00001": "DOWNLOAD"}, "Mac first download")
    return srv, psp, mac


@test
def saves_first_sync_is_stable(root):
    srv, psp, mac = base_saves(root)
    stable(psp, mac, ("saves",))
    expect(read(os.path.join(mac.savedata, "GAME00001", "DATA.BIN")) == b"v1", "Mac content")


@test
def saves_psp_change_with_old_psp_clock(root):
    # PSP clock is a year behind: its change has an OLDER timestamp than the server copy
    srv, psp, mac = base_saves(root, {"PSP_CLOCK_OFFSET": str(-365 * 86400)})
    psp_save(psp, "DATA.BIN", "v2-psp", ts("2026-06-01 11:00"))
    expect_actions(psp.sync(), {"GAME00001": "UPLOAD"}, "PSP")
    expect_actions(mac.sync(), {"GAME00001": "DOWNLOAD"}, "Mac")
    expect(read(os.path.join(mac.savedata, "GAME00001", "DATA.BIN")) == b"v2-psp", "Mac got PSP change")
    stable(psp, mac, ("saves",))


@test
def saves_mac_change_with_old_mtime(root):
    # Mac change whose file time is older than everything the PSP has
    srv, psp, mac = base_saves(root)
    mac_save(mac, "DATA.BIN", "v2-mac", ts("2020-01-01 10:00"))
    r = mac.sync()
    expect_actions(r, {"GAME00001": "UPLOAD"}, "Mac")
    expect_actions(psp.sync(), {"GAME00001": "DOWNLOAD"}, "PSP")
    expect(read(os.path.join(psp.savedata, "GAME00001", "DATA.BIN")) == b"v2-mac", "PSP got Mac change")
    stable(psp, mac, ("saves",))


@test
def saves_issue1_stale_psp_after_download(root):
    # Review issue #1: PSP downloads (files get the download time), then the Mac uploads
    # progress made earlier. The PSP must download it, not upload its stale copy.
    srv, psp, mac = base_saves(root)
    mac_save(mac, "DATA.BIN", "progress-mac", time.time() - 3600)  # played an hour ago
    expect_actions(mac.sync(), {"GAME00001": "UPLOAD"}, "Mac upload")
    r = psp.sync()
    expect_actions(r, {"GAME00001": "DOWNLOAD"}, "PSP must download")
    expect(read(os.path.join(psp.savedata, "GAME00001", "DATA.BIN")) == b"progress-mac", "PSP content")
    stable(psp, mac, ("saves",))


@test
def saves_both_changed_psp_warns(root):
    srv, psp, mac = base_saves(root)
    mac_save(mac, "DATA.BIN", "mac-v2")
    mac.sync()
    psp_save(psp, "DATA.BIN", "psp-v2")
    # Back to the list at the warning, then cancel the list: nothing synced
    r = psp.sync(list_buttons=["X", "O"], conflict="O")
    expect(r["warnings"] == 1, "PSP warning shown once")
    expect(all(x["conflict"] for x in r["rows"]), f"PSP rows marked !: {r['rows']}")
    expect(read(os.path.join(psp.savedata, "GAME00001", "DATA.BIN")) == b"psp-v2", "PSP untouched after O")
    # Still a conflict next time; now confirm
    r = psp.sync(conflict="X")
    expect(r["warnings"] == 1, "warning again")
    stable(psp, None, ("saves",))


@test
def saves_both_changed_mac_asks(root):
    srv, psp, mac = base_saves(root)
    psp_save(psp, "DATA.BIN", "psp-v2")
    psp.sync()
    mac_save(mac, "DATA.BIN", "mac-v2")
    r = mac.sync()  # -y skips conflicts
    expect(actions(r) in ({"GAME00001": "DOWNLOAD!"}, {"GAME00001": "UPLOAD!"}), f"Mac marks conflict: {actions(r)}")
    expect(read(os.path.join(mac.savedata, "GAME00001", "DATA.BIN")) == b"mac-v2", "-y must not overwrite")
    r = mac.sync(answers=["n"])
    expect(read(os.path.join(mac.savedata, "GAME00001", "DATA.BIN")) == b"mac-v2", "'n' must not overwrite")
    r = mac.sync(answers=["y", "y"])
    expect("succeeded" in r["text"], "synced after y")
    stable(None, mac)


@test
def saves_flip_to_download_restores_server_copy(root):
    srv, psp, mac = base_saves(root)
    psp_save(psp, "DATA.BIN", "testing-garbage")
    r = psp.sync(list_buttons=["RIGHT"])
    expect(r["lists"][1][0]["action"] == "DOWNLOAD" and r["lists"][1][0]["flipped"], f"flipped: {r['lists']}")
    expect(read(os.path.join(psp.savedata, "GAME00001", "DATA.BIN")) == b"v1", "restored")
    stable(psp, mac, ("saves",))


@test
def saves_switch_off_row(root):
    srv, psp, mac = base_saves(root)
    psp_save(psp, "DATA.BIN", "v2")
    write(os.path.join(psp.savedata, "GAME00002", "DATA.BIN"), "other")
    r = psp.sync(list_buttons=["SQUARE"])  # switches off the first row
    first = r["rows"][0]["id"]
    second = r["rows"][1]["id"]
    listing = srv.listing("saves")
    expect(first not in listing or listing[first]["hash"] != "", "")
    r2 = psp.sync(list_buttons=["O"])
    expect([x["id"] for x in r2["rows"]] == [first], f"only switched-off row pending: {r2['rows']}")
    expect(second not in actions(r2), "second synced")


@test
def saves_psp_first_run_without_history_records_in_sync(root):
    # Old PSP version (no state file) with equal content: cancel the list, history must exist anyway
    srv, psp, mac = base_saves(root)
    os.remove(os.path.join(psp.app, "savedata-sync-saves.state"))
    psp_save(psp, "DATA.BIN", "v1")  # same content, new time
    stable(psp, None, ("saves",))
    expect(os.path.exists(os.path.join(psp.app, "savedata-sync-saves.state")), "state written")
    mac_save(mac, "DATA.BIN", "mac-v2", ts("2020-01-01 10:00"))
    mac.sync()
    expect_actions(psp.sync(), {"GAME00001": "DOWNLOAD"}, "PSP uses recorded history")


@test
def saves_mac_old_marker_without_hash(root):
    # .sync_mtime of an older Mac version (timestamp only): must still work and get upgraded
    srv, psp, mac = base_saves(root)
    marker = os.path.join(mac.savedata, "GAME00001", ".sync_mtime")
    first = read(marker).split(b"\n")[0]
    write(marker, first + b"\n")
    os.utime(marker, None)
    stable(None, mac)
    expect(len(read(marker).split(b"\n")[1]) == 64, "hash recorded in marker")


@test
def files_and_folders_round_trip(root):
    srv, psp, mac = setup(root, files=True)
    write(os.path.join(psp.ms0, "PSP", "SAVEDATA", "CFG.BIN"), "cfg1")
    write(os.path.join(psp.ms0, "PSP", "MYDIR", "a.txt"), "a1")
    write(os.path.join(psp.ms0, "PSP", "MYDIR", "sub", "b.txt"), "b1")
    expect_actions(psp.sync("files"), {"cfg": "UPLOAD", "dir": "UPLOAD"}, "PSP files")
    expect_actions(mac.sync(), {"cfg": "DOWNLOAD", "dir": "DOWNLOAD"}, "Mac files")
    expect(read(os.path.join(mac.dir, "MYDIR", "sub", "b.txt")) == b"b1", "folder content on Mac")
    stable(psp, mac, ("files",))
    # Mac changes (old mtime), PSP must download
    write(os.path.join(mac.dir, "SAVEDATA", "CFG.BIN"), "cfg2-mac", ts("2020-01-01 10:00"))
    write(os.path.join(mac.dir, "MYDIR", "a.txt"), "a2-mac", ts("2020-01-01 10:00"))
    expect_actions(mac.sync(), {"cfg": "UPLOAD", "dir": "UPLOAD"}, "Mac upload")
    expect_actions(psp.sync("files"), {"cfg": "DOWNLOAD", "dir": "DOWNLOAD"}, "PSP download")
    expect(read(os.path.join(psp.ms0, "PSP", "MYDIR", "a.txt")) == b"a2-mac", "PSP folder content")
    stable(psp, mac, ("files",))
    # PSP changes with a clock far behind, Mac must download
    psp.env["PSP_CLOCK_OFFSET"] = str(-3 * 365 * 86400)
    write(os.path.join(psp.ms0, "PSP", "SAVEDATA", "CFG.BIN"), "cfg3-psp")
    expect_actions(psp.sync("files"), {"cfg": "UPLOAD"}, "PSP upload with old clock")
    expect_actions(mac.sync(), {"cfg": "DOWNLOAD"}, "Mac download")
    stable(psp, mac, ("files",))


@test
def files_repeated_changes_no_loop(root):
    # Like MHFU_TRANSMOG.BIN: changed on one device, then the other, several rounds
    srv, psp, mac = setup(root, files=True, psp_env={"PSP_TZ_UTC": "1"})
    cfg_psp = os.path.join(psp.ms0, "PSP", "SAVEDATA", "CFG.BIN")
    cfg_mac = os.path.join(mac.dir, "SAVEDATA", "CFG.BIN")
    write(cfg_mac, "r0")
    mac.sync()
    psp.sync("files")
    for i in range(1, 4):
        write(cfg_psp, f"psp{i}")
        expect_actions(psp.sync("files"), {"cfg": "UPLOAD"}, f"round {i} PSP")
        expect_actions(mac.sync(), {"cfg": "DOWNLOAD"}, f"round {i} Mac")
        write(cfg_mac, f"mac{i}")
        expect_actions(mac.sync(), {"cfg": "UPLOAD"}, f"round {i} Mac up")
        expect_actions(psp.sync("files"), {"cfg": "DOWNLOAD"}, f"round {i} PSP down")
        stable(psp, mac, ("files",))


@test
def files_psp_folder_download_keeps_extra_file(root):
    srv, psp, mac = setup(root, files=True)
    write(os.path.join(mac.dir, "MYDIR", "a.txt"), "a1")
    mac.sync()
    write(os.path.join(psp.ms0, "PSP", "MYDIR", "local-only.txt"), "x")
    r = psp.sync("files")
    # No sync history and different content: timestamps decide, either is fine here
    r = psp.sync("files")
    acts = actions(r)
    expect(acts in ({}, {"dir": "UPLOAD"}), f"PSP after folder sync: {acts}")
    if acts:
        r = psp.sync("files")
        expect_actions(r, {}, "PSP converged")


@test
def files_unconfigured_remote_key_ignored_on_psp(root):
    srv, psp, mac = setup(root, files=True)
    write(os.path.join(mac.dir, "extra.bin"), "x")
    with open(os.path.join(mac.dir, "savedata-sync-files.conf"), "a") as f:
        f.write(f"extra={mac.dir}/extra.bin\n")
    mac.sync()
    r = psp.sync("files")
    expect("extra" not in actions(r), f"PSP ignores extra: {actions(r)}")


@test
def files_missing_on_psp_downloads(root):
    srv, psp, mac = setup(root, files=True)
    write(os.path.join(mac.dir, "SAVEDATA", "CFG.BIN"), "cfg")
    mac.sync()
    psp.sync("files")
    os.remove(os.path.join(psp.ms0, "PSP", "SAVEDATA", "CFG.BIN"))
    expect_actions(psp.sync("files"), {"cfg": "DOWNLOAD"}, "missing file downloads")
    stable(psp, None, ("files",))


class TruncatingHandler(http.server.BaseHTTPRequestHandler):
    mode = "short"

    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path == "/files":
            body = json.dumps({"saves": [{"game_id": "cfg", "title": "cfg", "hash": "ab" * 32,
                                          "modified": 4000000000, "size": 100}]}).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(200)
            if self.mode == "short":
                self.send_header("Content-Length", "100")
                self.end_headers()
                self.wfile.write(b"partial")
            else:  # no Content-Length
                self.end_headers()
                self.wfile.write(b"no-length-body")
            self.close_connection = True


@test
def psp_rejects_cut_off_and_unsized_downloads(root):
    for mode in ("short", "nolength"):
        TruncatingHandler.mode = mode
        httpd = http.server.HTTPServer(("127.0.0.1", 0), TruncatingHandler)
        t = threading.Thread(target=httpd.serve_forever, daemon=True)
        t.start()
        psp = Psp(os.path.join(root, mode), httpd.server_address[1], "cfg=ms0:/PSP/SAVEDATA/CFG.BIN\n")
        cfg = os.path.join(psp.ms0, "PSP", "SAVEDATA", "CFG.BIN")
        write(cfg, "original", ts("2020-01-01 10:00"))
        r = psp.sync("files")
        httpd.shutdown()
        expect(read(cfg) == b"original", f"{mode}: local file must be untouched, is {read(cfg)!r}")
        expect(any("errors" in x or "Failed" in x for x in r["results"]), f"{mode}: error shown: {r['results']}")


@test
def first_sync_without_history_asks(root):
    # No sync history and different content: the timestamps can't be trusted (different clocks,
    # and the time formula puts Jan 31 23:00 after Feb 1 01:00), so both clients must ask.
    srv, psp, mac = setup(root)
    mac_save(mac, "DATA.BIN", "feb1-mac", ts("2027-02-01 01:00"))
    mac.sync()
    psp_save(psp, "DATA.BIN", "jan31-psp", ts("2027-01-31 23:00"))
    r = psp.sync(conflict="O", list_buttons=["X", "O"])
    expect(r["warnings"] == 1 and r["rows"][0]["conflict"], f"PSP asks: {r['rows']}")
    expect(read(os.path.join(psp.savedata, "GAME00001", "DATA.BIN")) == b"jan31-psp", "PSP untouched")
    # Flip to DOWNLOAD and confirm
    r = psp.sync(list_buttons=["RIGHT"] if r["rows"][0]["action"] == "UPLOAD" else [], conflict="X")
    expect(read(os.path.join(psp.savedata, "GAME00001", "DATA.BIN")) == b"feb1-mac", "PSP took Mac version")
    stable(psp, mac, ("saves",))
    # Mac without history: a second Mac with a different local save
    mac2 = Mac(os.path.join(root, "m2"), srv.port)
    write(os.path.join(mac2.savedata, "GAME00001", "DATA.BIN"), "mac2-local")
    r = mac2.sync()
    expect(actions(r) in ({"GAME00001": "UPLOAD!"}, {"GAME00001": "DOWNLOAD!"}), f"Mac asks: {actions(r)}")
    expect(read(os.path.join(mac2.savedata, "GAME00001", "DATA.BIN")) == b"mac2-local", "-y skipped it")


@test
def files_mac_old_state_line_without_hash(root):
    # savedata-sync-files.state line of an older Mac version (timestamp only)
    srv, psp, mac = setup(root, files=True)
    write(os.path.join(mac.dir, "SAVEDATA", "CFG.BIN"), "cfg1")
    mac.sync()
    state = os.path.join(mac.dir, "savedata-sync-files.state")
    lines = [l.split(" ")[0] for l in read(state).decode().splitlines()]
    write(state, "\n".join(lines) + "\n")
    stable(None, mac)
    expect(all(len(l.split(" ")) == 2 for l in read(state).decode().splitlines()), "hash recorded again")
    psp.sync("files")
    write(os.path.join(psp.ms0, "PSP", "SAVEDATA", "CFG.BIN"), "cfg2-psp")
    psp.env["PSP_CLOCK_OFFSET"] = str(-86400)
    psp.sync("files")
    expect_actions(mac.sync(), {"cfg": "DOWNLOAD"}, "Mac after state upgrade")


def main():
    flt = sys.argv[1] if len(sys.argv) > 1 else ""
    for fn in TESTS:
        if flt not in fn.__name__:
            continue
        root = tempfile.mkdtemp(prefix="pspsync-", dir=os.environ.get("TMPDIR"))
        srv = None
        try:
            t0 = time.time()
            fn(root)
            results.append((fn.__name__, True, ""))
            print(f"PASS  {fn.__name__} ({time.time() - t0:.1f}s)", flush=True)
        except KnownIssue as e:
            results.append((fn.__name__, True, "known"))
            print(f"KNOWN {fn.__name__}\n      {e}", flush=True)
        except Exception as e:
            msg = str(e) if isinstance(e, AssertionError) else traceback.format_exc()
            results.append((fn.__name__, False, msg))
            print(f"FAIL  {fn.__name__}\n      {msg[:3000]}", flush=True)
        finally:
            while servers:
                servers.pop().stop()
            shutil.rmtree(root, ignore_errors=True)
    failed = [r for r in results if not r[1]]
    known = [r for r in results if r[2] == "known"]
    print(f"\n{len(results) - len(failed) - len(known)} passed, {len(known)} known issues, {len(failed)} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
