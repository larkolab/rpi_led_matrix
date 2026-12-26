#!/usr/bin/env python3
"""Small web page to choose the LED matrix app started at boot and set its options.

Runs as root (it drives systemctl) from matrix-web.service, on port 8080.
Standard library only. Options are applied through a systemd drop-in per app:
  /etc/systemd/system/<unit>.service.d/matrix-web.conf
so the original unit files are never modified; "Reset" deletes the drop-in.

  matrix-web.py                  run the server
  matrix-web.py --set-password   read a new password on stdin and store it
"""
import base64
import hashlib
import hmac
import html
import json
import os
import re
import secrets
import shlex
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HOME = os.environ.get("MATRIX_HOME", os.path.expanduser("~"))
PORT = int(os.environ.get("MATRIX_WEB_PORT", "8080"))
CONF_DIR = "/etc/matrix-web"
AUTH_FILE = os.path.join(CONF_DIR, "auth")
CONFIG_FILE = os.path.join(CONF_DIR, "config.json")
UNIT_DIR = "/etc/systemd/system"
DROPIN_NAME = "matrix-web.conf"
FONT_DIR = os.path.join(HOME, "rpi-rgb-led-matrix", "fonts")
CLOCK_DIR = os.path.join(HOME, "rainbow-clock")
WATERFALL_DIR = os.path.join(HOME, "matrix-waterfall")
WATERFALL_CONF = os.path.join(WATERFALL_DIR, "waterfall.conf")

LED_FLAGS = [
    "--led-rows=32", "--led-cols=64", "--led-gpio-mapping=adafruit-hat",
    "--led-slowdown-gpio=4", "--led-pixel-mapper=Rotate:180", "--led-rgb-sequence=RBG",
]
THEMES = ["hourly", "fire", "blue", "green", "pink", "white", "rainbow"]


def opt(flag, label, kind, default, implicit=None, **kw):
    """One app option. `default` is what the page proposes (what the unit runs today);
    `implicit` is the program's own default: the flag is left out when equal to it."""
    d = dict(flag=flag, label=label, kind=kind, default=default,
             implicit=default if implicit is None else implicit)
    d.update(kw)
    return d


# kind: text, int, float, color, bool, select, font
APPS = [
    dict(id="snow-clock", name="Snow clock", kind="clock", binary="snow-clock",
         brightness=40, fixed=["--led-pwm-bits=9"],
         help="Christmas clock: snow, fireplace, tree, snowman and Santa's sleigh.",
         options=[
             opt("t", "Time format (strftime)", "text", "%H:%M"),
             opt("F", "Font", "font", "9x18B.bdf"),
             opt("C", "Clock colour (r,g,b)", "color", "190,220,255"),
             opt("y", "Clock top row", "int", 1, min=0, max=31),
             opt("n", "Snow density", "float", 1.0, min=0.2, max=3),
             opt("w", "Wind strength", "float", 1.0, min=0, max=2),
             opt("f", "Frames per second", "int", 30, min=5, max=120),
             opt("S", "Snowman build time (s)", "int", 600, min=20, max=86400),
             opt("K", "Sleigh crash chance", "float", 0.25, min=0, max=1),
             opt("M", "Camera: react to hand gestures", "bool", True, implicit=False),
            opt("R", "Camera mounted upside down", "select", "1", choices=["1", "0"],
                labels={"1": "yes", "0": "no"}),
             opt("T", "Camera: moving fraction for a wave", "float", 0.02, min=0.01, max=0.8),
             opt("v", "Verbose log (motion levels)", "bool", False),
         ]),
    dict(id="fire-clock", name="Fire clock", kind="clock", binary="fire",
         brightness=40, fixed=[],
         help="Flames with a burning clock that explodes every minute.",
         options=[
             opt("t", "Time format (empty: no clock)", "text", "%H:%M", implicit="", empty=True),
             opt("P", "Colour theme", "select", "hourly", choices=THEMES),
             opt("C", "Clock colour r,g,b (empty: theme)", "color", "", empty=True),
             opt("F", "Font", "font", "9x18B.bdf"),
             opt("y", "Clock top row (-1: centred)", "int", 3, min=-1, max=31),
             opt("x", "Explode at each minute", "select", "1", choices=["1", "0"],
                 labels={"1": "yes", "0": "no"}),
             opt("c", "Cooling (higher: shorter flames)", "float", 0.075, min=0.01, max=0.5),
             opt("i", "Ember intensity", "float", 1.0, min=0.5, max=1.2),
             opt("w", "Wind", "float", 0.0, min=-1, max=1),
             opt("s", "Sparks", "float", 0.35, min=0, max=1),
             opt("k", "Heat from the digits", "float", 0.45, min=0, max=1),
             opt("f", "Frames per second", "int", 30, min=5, max=120),
         ]),
    dict(id="rainbow-clock", name="Rainbow clock", kind="clock", binary="rainbow-clock",
         brightness=30, fixed=[],
         help="Time and date with a moving rainbow.",
         options=[
             opt("t", "Time format", "text", "%H:%M:%S"),
             opt("d", "Date format (empty: no date)", "text", "%d/%m/%y", empty=True),
             opt("f", "Font", "font", "7x13B.bdf"),
             opt("p", "Rainbow speed", "float", 0.15, min=0, max=5),
             opt("w", "Rainbow width (pixels)", "float", 64.0, min=1, max=1000),
         ]),
    dict(id="evil-eyes", name="Evil eyes", kind="clock", binary="evil-eyes",
         brightness=40, fixed=["--led-pwm-bits=9"],
         help="Glowing demon eyes that wake up and follow faces seen by the camera.",
         options=[
             opt("P", "Eye colour", "select", "red", choices=["red", "amber", "green", "violet"]),
             opt("S", "Search time before closing (s)", "int", 20, min=2, max=600),
             opt("R", "Camera mounted upside down", "select", "1", choices=["1", "0"],
                 labels={"1": "yes", "0": "no"}),
             opt("X", "Swap left/right (eyes look away from you)", "bool", False),
             opt("m", "Smallest face (pixels, of 640)", "int", 24, min=12, max=200),
             opt("r", "Camera fps (lower: sees better in the dark)", "int", 15, min=2, max=30),
             opt("f", "Panel fps", "int", 40, min=10, max=120),
             opt("v", "Verbose log (what the camera sees)", "bool", False),
         ]),
    dict(id="hand-mirror", name="Hand mirror", kind="clock", binary="hand-mirror",
         brightness=40, fixed=["--led-pwm-bits=9"],
         help="Draws the skeleton of the hands seen by the camera (up to two), and reacts to thumbs and waves.",
         options=[
             opt("R", "Camera mounted upside down", "select", "1", choices=["1", "0"],
                 labels={"1": "yes", "0": "no"}),
             opt("f", "Panel fps", "int", 40, min=10, max=120),
             opt("v", "Verbose log (what the camera sees)", "bool", False),
         ]),
    dict(id="rps", name="Rock paper scissors", kind="clock", binary="rps",
         brightness=40, fixed=["--led-pwm-bits=9"],
         help="Play rock, paper, scissors against a skeleton, with your hand in front of the camera. Between matches it is a clock made of bones.",
         options=[
             opt("w", "Points to win a match", "int", 5, min=1, max=9),
             opt("R", "Camera mounted upside down", "select", "1", choices=["1", "0"],
                 labels={"1": "yes", "0": "no"}),
             opt("f", "Panel fps", "int", 40, min=10, max=120),
             opt("v", "Verbose log (moves and what the camera sees)", "bool", False),
         ]),
    dict(id="matrix-waterfall-clock", name="Waterfall + clock", kind="waterfall",
         brightness=40, clock=True,
         help="863-870 MHz spectrum waterfall with the time.",
         options=[opt("C", "Time format", "text", "%H:%M")]),
    dict(id="matrix-waterfall", name="Waterfall", kind="waterfall",
         brightness=40, clock=False,
         help="863-870 MHz spectrum waterfall.",
         options=[]),
]
APP_BY_ID = {a["id"]: a for a in APPS}

lock = threading.Lock()
CSRF = secrets.token_urlsafe(24)
_auth_cache = {}


# --- helpers ------------------------------------------------------------------

def run(*cmd, timeout=30):
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    return p.returncode, (p.stdout + p.stderr).strip()


def systemctl(*args):
    return run("systemctl", *args)


def read_json(path, default):
    try:
        with open(path) as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def write_file(path, text, mode=0o644):
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        f.write(text)
    os.chmod(tmp, mode)
    os.replace(tmp, path)


def unit(app):
    return app["id"] + ".service"


def installed_apps():
    names = [unit(a) for a in APPS]
    _, out = systemctl("show", "-p", "Id,LoadState,ActiveState,UnitFileState", *names)
    state = {}
    for block in out.split("\n\n"):
        kv = dict(line.split("=", 1) for line in block.splitlines() if "=" in line)
        if kv.get("Id"):
            state[kv["Id"]] = kv
    res = []
    for a in APPS:
        s = state.get(unit(a), {})
        if s.get("LoadState") == "loaded":
            res.append((a, s.get("ActiveState", "?"), s.get("UnitFileState", "?")))
    return res


def fonts():
    try:
        return sorted(f for f in os.listdir(FONT_DIR) if f.endswith(".bdf"))
    except OSError:
        return []


def fmt_num(v):
    return ("%g" % v) if isinstance(v, float) else str(v)


# --- passwords ------------------------------------------------------------------

def hash_password(pw, salt=None, iters=200_000):
    salt = salt or secrets.token_bytes(16)
    h = hashlib.pbkdf2_hmac("sha256", pw.encode(), salt, iters)
    return dict(salt=salt.hex(), hash=h.hex(), iterations=iters)


def set_password(pw):
    os.makedirs(CONF_DIR, mode=0o700, exist_ok=True)
    os.chmod(CONF_DIR, 0o700)
    write_file(AUTH_FILE, json.dumps(hash_password(pw)) + "\n", 0o600)
    _auth_cache.clear()


def check_password(pw):
    a = read_json(AUTH_FILE, None)
    if not a:
        return False
    h = hash_password(pw, bytes.fromhex(a["salt"]), a["iterations"])
    return hmac.compare_digest(h["hash"], a["hash"])


def check_auth_header(header):
    if not header or not header.startswith("Basic "):
        return False
    key = hashlib.sha256(header.encode()).hexdigest()
    if key in _auth_cache:
        return True
    try:
        _, pw = base64.b64decode(header[6:]).decode().split(":", 1)
    except Exception:
        return False
    if check_password(pw):
        _auth_cache[key] = True
        return True
    return False


# --- options -> command line ------------------------------------------------------

def app_config(app):
    """Saved options of an app, filled with the defaults."""
    saved = read_json(CONFIG_FILE, {}).get(app["id"], {})
    cfg = {"brightness": saved.get("brightness", app["brightness"]),
           "extra": saved.get("extra", ""), "custom": app["id"] in read_json(CONFIG_FILE, {})}
    for o in app["options"]:
        cfg[o["flag"]] = saved.get(o["flag"], o["default"])
    return cfg


def parse_form(app, form):
    """Validate the submitted options; returns the config dict or raises ValueError."""
    cfg = {}
    for o in app["options"]:
        name, label = "o_" + o["flag"], o["label"]
        raw = form.get(name, "").strip()
        k = o["kind"]
        if k == "bool":
            cfg[o["flag"]] = name in form
            continue
        if raw == "" and not o.get("empty"):
            raise ValueError(f"{label}: a value is needed")
        if k in ("int", "float"):
            try:
                v = int(raw) if k == "int" else float(raw)
            except ValueError:
                raise ValueError(f"{label}: '{raw}' is not a number")
            if not o["min"] <= v <= o["max"]:
                raise ValueError(f"{label}: must be between {o['min']} and {o['max']}")
        elif k == "select":
            if raw not in o["choices"]:
                raise ValueError(f"{label}: unknown choice")
            v = raw
        elif k == "font":
            if raw not in fonts():
                raise ValueError(f"{label}: unknown font")
            v = raw
        elif k == "color":
            if raw and not re.fullmatch(r"\d{1,3},\d{1,3},\d{1,3}", raw.replace(" ", "")):
                raise ValueError(f"{label}: expected r,g,b like 255,180,40")
            v = raw.replace(" ", "")
            if v and max(int(x) for x in v.split(",")) > 255:
                raise ValueError(f"{label}: each value must be 0..255")
        else:
            if len(raw) > 60 or any(c in raw for c in "\r\n\0"):
                raise ValueError(f"{label}: too long or invalid")
            v = raw
        cfg[o["flag"]] = v
    try:
        b = int(form.get("brightness", ""))
    except ValueError:
        raise ValueError("Brightness: not a number")
    if not 1 <= b <= 100:
        raise ValueError("Brightness: must be 1..100")
    cfg["brightness"] = b
    extra = form.get("extra", "").strip()
    try:
        shlex.split(extra)
    except ValueError as e:
        raise ValueError(f"Extra arguments: {e}")
    if any(c in extra for c in "\r\n\0"):
        raise ValueError("Extra arguments: one line only")
    cfg["extra"] = extra
    if app["kind"] == "waterfall":
        src = form.get("source", "")
        if src not in ("hackrf", "corecell"):
            raise ValueError("Source: unknown")
        args = form.get("source_args", "").strip()
        if re.search(r'["\\$`\r\n\0]', args):
            raise ValueError('Source options: no quotes, backslashes, $ or backticks')
        cfg["source"], cfg["source_args"] = src, args
    return cfg


def command_line(app, cfg):
    if app["kind"] == "waterfall":
        args = [os.path.join(WATERFALL_DIR, "run.sh")]
        if app.get("clock"):
            args += ["-C", cfg["C"]]
        args += shlex.split(cfg["extra"]) + [f"--led-brightness={cfg['brightness']}"]
        return args
    args = [os.path.join(CLOCK_DIR, app["binary"])]
    for o in app["options"]:
        v, f = cfg[o["flag"]], "-" + o["flag"]
        if o["kind"] == "bool":
            if v:
                args.append(f)
        elif v != o["implicit"]:
            if o["kind"] == "font":
                v = "../rpi-rgb-led-matrix/fonts/" + v
            args += [f, fmt_num(v)]
    args += LED_FLAGS + [f"--led-brightness={cfg['brightness']}"] + app["fixed"]
    return args + shlex.split(cfg["extra"])


def systemd_quote(arg):
    """Quote one argument for an ExecStart= line."""
    a = arg.replace("%", "%%").replace("$", "$$")
    if re.fullmatch(r"[A-Za-z0-9_./=:,+@%-]+", a):
        return a
    return '"' + a.replace("\\", "\\\\").replace('"', '\\"') + '"'


def dropin_path(app):
    return os.path.join(UNIT_DIR, unit(app) + ".d", DROPIN_NAME)


def write_dropin(app, cfg):
    path = dropin_path(app)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    line = " ".join(systemd_quote(a) for a in command_line(app, cfg))
    write_file(path, "# Written by matrix-web (options page). Delete this file to get the\n"
                     "# unit's own command line back.\n[Service]\nExecStart=\n"
                     f"ExecStart={line}\n")


def read_waterfall_conf():
    src, args = "corecell", ""
    try:
        for line in open(WATERFALL_CONF):
            m = re.match(r'\s*WATERFALL_SOURCE=(\S*)', line)
            if m:
                src = m.group(1).strip('"\'')
            m = re.match(r'\s*WATERFALL_ARGS=(.*)', line)
            if m:
                args = m.group(1).strip().strip('"\'')
    except OSError:
        pass
    return src, args


def write_waterfall_conf(src, args):
    try:
        lines = open(WATERFALL_CONF).read().splitlines()
        st = os.stat(WATERFALL_CONF)
    except OSError:
        lines, st = [], None
    if st and not os.path.exists(WATERFALL_CONF + ".bak-orig"):
        write_file(WATERFALL_CONF + ".bak-orig", "\n".join(lines) + "\n")
        os.chown(WATERFALL_CONF + ".bak-orig", st.st_uid, st.st_gid)
    out, seen = [], set()
    for line in lines:
        if re.match(r'\s*WATERFALL_SOURCE=', line):
            line, _ = f"WATERFALL_SOURCE={src}", seen.add("s")
        elif re.match(r'\s*WATERFALL_ARGS=', line):
            line, _ = f'WATERFALL_ARGS="{args}"', seen.add("a")
        out.append(line)
    if "s" not in seen:
        out.append(f"WATERFALL_SOURCE={src}")
    if "a" not in seen:
        out.append(f'WATERFALL_ARGS="{args}"')
    write_file(WATERFALL_CONF, "\n".join(out) + "\n")
    if st:
        os.chown(WATERFALL_CONF, st.st_uid, st.st_gid)


# --- actions ------------------------------------------------------------------------

def other_units(app_id):
    return [unit(a) for a, _, _ in installed_apps() if a["id"] != app_id]


def do_action(form):
    action, app = form.get("action", ""), APP_BY_ID.get(form.get("app", ""))
    if action == "boot":
        choice = form.get("boot", "none")
        if choice != "none" and choice not in APP_BY_ID:
            return "Unknown app"
        units = [unit(a) for a, _, _ in installed_apps()]
        others = [u for u in units if u != choice + ".service"]
        if others:
            systemctl("disable", *others)
        msg = "No app at boot: the panel stays dark."
        if choice != "none":
            rc, out = systemctl("enable", choice + ".service")
            if rc:
                return "enable failed: " + out
            msg = f"{APP_BY_ID[choice]['name']} will start at boot."
        if "now" in form:
            if others:
                systemctl("stop", *others)
            if choice != "none":
                rc, out = systemctl("restart", choice + ".service")
                msg += " Started now." if rc == 0 else " Start failed: " + out
        return msg
    if action == "off":
        systemctl("stop", *[unit(a) for a, _, _ in installed_apps()])
        return "Panel off (boot setting unchanged)."
    if app is None:
        return "Unknown app"
    if action == "start":
        others = other_units(app["id"])
        if others:
            systemctl("stop", *others)
        rc, out = systemctl("restart", unit(app))
        return f"{app['name']} started." if rc == 0 else "Start failed: " + out
    if action == "stop":
        systemctl("stop", unit(app))
        return f"{app['name']} stopped."
    if action == "save":
        try:
            cfg = parse_form(app, form)
        except ValueError as e:
            return f"{app['name']}: not saved. {e}"
        allcfg = read_json(CONFIG_FILE, {})
        allcfg[app["id"]] = {k: v for k, v in cfg.items() if k not in ("source", "source_args")}
        os.makedirs(CONF_DIR, mode=0o700, exist_ok=True)
        write_file(CONFIG_FILE, json.dumps(allcfg, indent=2) + "\n", 0o600)
        if app["kind"] == "waterfall":
            write_waterfall_conf(cfg["source"], cfg["source_args"])
        write_dropin(app, cfg)
        return f"{app['name']}: options saved." + reload_restart(app)
    if action == "reset":
        allcfg = read_json(CONFIG_FILE, {})
        allcfg.pop(app["id"], None)
        write_file(CONFIG_FILE, json.dumps(allcfg, indent=2) + "\n", 0o600)
        try:
            os.remove(dropin_path(app))
            os.rmdir(os.path.dirname(dropin_path(app)))
        except OSError:
            pass
        return f"{app['name']}: back to the default options." + reload_restart(app)
    return "Unknown action"


def reload_restart(app):
    systemctl("daemon-reload")
    rc, _ = systemctl("is-active", "--quiet", unit(app))
    if rc == 0:
        rc, out = systemctl("restart", unit(app))
        return " Restarted." if rc == 0 else " Restart failed: " + out
    return ""


# --- page ----------------------------------------------------------------------------

CSS = """
body{font-family:system-ui,sans-serif;background:#111418;color:#e6e6e6;margin:0;padding:1rem;max-width:56rem;margin:auto}
h1{font-size:1.4rem}h2{font-size:1.1rem;margin:0 0 .4rem}
section{background:#1b2027;border-radius:10px;padding:1rem;margin:0 0 1rem}
.badge{display:inline-block;padding:.1rem .5rem;border-radius:999px;font-size:.8rem;margin-left:.3rem;background:#333}
.on{background:#1f7a3a}.boot{background:#2d5aa0}.fail{background:#a03030}
.msg{background:#2a3b1f;border-left:4px solid #6c3;padding:.6rem;border-radius:6px;margin-bottom:1rem}
.err{background:#3b1f1f;border-left-color:#c33}
label{display:block;margin:.35rem 0}
.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(15rem,1fr));gap:.2rem 1rem}
input,select,button{font:inherit;padding:.3rem .45rem;border-radius:6px;border:1px solid #445;background:#0d1014;color:#e6e6e6}
input[type=text],input[type=number],select{width:100%;box-sizing:border-box}
input[type=color]{padding:0;width:2.2rem;height:1.9rem;vertical-align:middle}
.row{display:flex;gap:.4rem;align-items:center}
button{background:#2d5aa0;border:none;cursor:pointer;margin:.3rem .3rem 0 0}
button.grey{background:#444}button.red{background:#a03030}
pre{white-space:pre-wrap;font-size:.75rem;background:#0d1014;padding:.5rem;border-radius:6px;overflow-x:auto}
.help{color:#9aa;font-size:.9rem;margin:.2rem 0 .5rem}
code{color:#bcd}
"""

JS = """
function hex(c){var p=c.split(',');if(p.length!=3)return '#ffffff';
return '#'+p.map(function(x){x=Math.max(0,Math.min(255,parseInt(x)||0));return ('0'+x.toString(16)).slice(-2)}).join('')}
document.querySelectorAll('input[data-color]').forEach(function(t){
 var p=document.getElementById(t.dataset.color);p.value=hex(t.value);
 p.addEventListener('input',function(){var v=p.value;t.value=[1,3,5].map(function(i){return parseInt(v.substr(i,2),16)}).join(',')});
 t.addEventListener('input',function(){p.value=hex(t.value)});});
"""


def esc(s):
    return html.escape(str(s), quote=True)


def status_html():
    try:
        up = float(open("/proc/uptime").read().split()[0])
        uptime = f"{int(up // 86400)}d {int(up % 86400 // 3600)}h {int(up % 3600 // 60)}m"
    except OSError:
        uptime = "?"
    try:
        temp = f"{int(open('/sys/class/thermal/thermal_zone0/temp').read()) / 1000:.1f} °C"
    except (OSError, ValueError):
        temp = "?"
    try:
        rc, out = run("vcgencmd", "get_throttled", timeout=5)
        val = int(out.split("=")[1], 16) if rc == 0 else None
    except (OSError, ValueError, IndexError):
        val = None
    if val is None:
        thr = "?"
    elif val == 0:
        thr = "OK"
    else:
        bits = []
        if val & 0x1: bits.append("under-voltage now")
        if val & 0x4: bits.append("throttled now")
        if val & 0x10000: bits.append("under-voltage since boot")
        if val & 0x40000: bits.append("throttled since boot")
        thr = f"<span class='badge fail'>{esc(hex(val))}</span> " + esc(", ".join(bits))
    return (f"<section><h2>{esc(socket.gethostname())}</h2>Uptime {uptime} · CPU {temp} · "
            f"Power {thr}</section>")


def option_field(app, o, cfg):
    name, v, k = "o_" + o["flag"], cfg[o["flag"]], o["kind"]
    lab = f"{esc(o['label'])} <code>-{esc(o['flag'])}</code>"
    if k == "bool":
        chk = " checked" if v else ""
        return f"<label><input type=checkbox name={name}{chk}> {lab}</label>"
    if k in ("select", "font"):
        choices = o["choices"] if k == "select" else fonts()
        labels = o.get("labels", {})
        opts = "".join(f"<option value='{esc(c)}'{' selected' if c == v else ''}>"
                       f"{esc(labels.get(c, c))}</option>" for c in choices)
        return f"<label>{lab}<select name={name}>{opts}</select></label>"
    if k in ("int", "float"):
        step = "1" if k == "int" else "any"
        return (f"<label>{lab} ({fmt_num(o['min'])}..{fmt_num(o['max'])})<input type=number "
                f"name={name} step={step} min={o['min']} max={o['max']} value='{esc(fmt_num(v))}'></label>")
    if k == "color":
        pid = f"pick-{app['id']}-{o['flag']}"
        return (f"<label>{lab}<span class=row><input type=color id={pid}>"
                f"<input type=text name={name} data-color={pid} value='{esc(v)}' "
                f"placeholder='{'theme' if o.get('empty') else 'r,g,b'}'></span></label>")
    return f"<label>{lab}<input type=text name={name} value='{esc(v)}'></label>"


def app_html(app, active, enabled):
    cfg = app_config(app)
    badges = ""
    if active == "active":
        badges += "<span class='badge on'>running</span>"
    elif active == "failed":
        badges += "<span class='badge fail'>failed</span>"
    if enabled == "enabled":
        badges += "<span class='badge boot'>at boot</span>"
    if cfg["custom"]:
        badges += "<span class=badge>custom options</span>"
    tok, aid = esc(CSRF), esc(app["id"])
    hidden = f"<input type=hidden name=csrf value='{tok}'><input type=hidden name=app value='{aid}'>"
    fields = "".join(option_field(app, o, cfg) for o in app["options"])
    fields += (f"<label>Brightness (1..100)<input type=number name=brightness min=1 max=100 "
               f"value='{cfg['brightness']}'></label>")
    if app["kind"] == "waterfall":
        src, sargs = read_waterfall_conf()
        sel = "".join(f"<option{' selected' if s == src else ''}>{s}</option>" for s in ("hackrf", "corecell"))
        fields += (f"<label>Radio source (both waterfalls)<select name=source>{sel}</select></label>"
                   f"<label>Source options (both waterfalls)<input type=text name=source_args "
                   f"value='{esc(sargs)}'></label>")
    fields += (f"<label>Extra arguments<input type=text name=extra value='{esc(cfg['extra'])}' "
               f"placeholder='e.g. -D 30'></label>")
    cmd = " ".join(shlex.quote(a) for a in command_line(app, cfg))
    _, logs = run("journalctl", "-u", unit(app), "-n", "15", "--no-pager", "-o", "short", timeout=10)
    return f"""<section><h2>{esc(app['name'])}{badges}</h2>
<div class=help>{esc(app['help'])} Service <code>{esc(unit(app))}</code></div>
<form method=post action=/action>{hidden}
<button name=action value=start>Start now</button><button name=action value=stop class=grey>Stop</button>
</form>
<details><summary>Options</summary>
<form method=post action=/action>{hidden}<div class=grid>{fields}</div>
<button name=action value=save>Save options</button>
<button name=action value=reset class=grey onclick="return confirm('Back to the default options?')">Reset to defaults</button>
</form><div class=help>Command with the options shown: <code>{esc(cmd)}</code></div></details>
<details><summary>Log</summary><pre>{esc(logs)}</pre></details></section>"""


def page(msg=""):
    apps = installed_apps()
    boot = [a["id"] for a, _, e in apps if e == "enabled"]
    radios = "".join(
        f"<label><input type=radio name=boot value='{esc(a['id'])}'"
        f"{' checked' if a['id'] in boot[:1] else ''}> {esc(a['name'])}</label>" for a, _, _ in apps)
    radios += f"<label><input type=radio name=boot value=none{'' if boot else ' checked'}> None (panel dark)</label>"
    warn = ("<div class='msg err'>Several apps are enabled at boot: save a choice to fix it.</div>"
            if len(boot) > 1 else "")
    note = ""
    if msg:
        bad = any(w in msg for w in ("failed", "not saved", "Unknown", "wrong", "differ", "short"))
        note = f"<div class='msg{' err' if bad else ''}'>{esc(msg)}</div>"
    tok = esc(CSRF)
    body = f"""<h1>LED matrix</h1>{note}{status_html()}
<section><h2>App at boot</h2>{warn}<form method=post action=/action>
<input type=hidden name=csrf value='{tok}'><input type=hidden name=action value=boot>{radios}
<label><input type=checkbox name=now checked> Also switch to it now</label>
<button>Save</button></form>
<form method=post action=/action><input type=hidden name=csrf value='{tok}'>
<button name=action value=off class=red>Turn the panel off now</button></form></section>
{''.join(app_html(a, s, e) for a, s, e in apps)}
<section><details><summary>Change the page password</summary>
<form method=post action=/password><input type=hidden name=csrf value='{tok}'>
<label>Current password<input type=password name=old autocomplete=current-password></label>
<label>New password (8+ characters)<input type=password name=new autocomplete=new-password></label>
<label>New password again<input type=password name=new2 autocomplete=new-password></label>
<button>Change</button></form></details></section>"""
    return (f"<!DOCTYPE html><html lang=en><head><meta charset=utf-8>"
            f"<meta name=viewport content='width=device-width,initial-scale=1'>"
            f"<title>LED matrix</title><style>{CSS}</style></head><body>{body}"
            f"<script>{JS}</script></body></html>")


# --- HTTP ------------------------------------------------------------------------------

class Handler(BaseHTTPRequestHandler):
    server_version = "matrix-web"

    def log_message(self, fmt, *args):
        sys.stderr.write("%s %s\n" % (self.address_string(), fmt % args))

    def authorized(self):
        if check_auth_header(self.headers.get("Authorization")):
            return True
        time.sleep(1)
        self.send_response(401)
        self.send_header("WWW-Authenticate", 'Basic realm="LED matrix", charset="UTF-8"')
        self.send_header("Content-Length", "0")
        self.end_headers()
        return False

    def send_html(self, text, code=200):
        data = text.encode()
        self.send_response(code)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Content-Security-Policy",
                         "default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
                         "form-action 'self'; frame-ancestors 'none'")
        self.end_headers()
        self.wfile.write(data)

    def redirect(self, msg):
        self.send_response(303)
        self.send_header("Location", "/?m=" + urllib.parse.quote(msg))
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_GET(self):
        if not self.authorized():
            return
        url = urllib.parse.urlsplit(self.path)
        if url.path != "/":
            self.send_html("<p>Not found</p>", 404)
            return
        msg = urllib.parse.parse_qs(url.query).get("m", [""])[0]
        with lock:
            self.send_html(page(msg))

    def do_POST(self):
        if not self.authorized():
            return
        n = int(self.headers.get("Content-Length") or 0)
        if n > 20000:
            self.send_html("<p>Too large</p>", 413)
            return
        form = {k: v[-1] for k, v in urllib.parse.parse_qs(
            self.rfile.read(n).decode(errors="replace"), keep_blank_values=True).items()}
        if not hmac.compare_digest(form.get("csrf", ""), CSRF):
            self.redirect("Form expired, try again.")
            return
        path = urllib.parse.urlsplit(self.path).path
        with lock:
            if path == "/action":
                msg = do_action(form)
            elif path == "/password":
                if not check_password(form.get("old", "")):
                    msg = "Password not changed: current password wrong."
                elif len(form.get("new", "")) < 8:
                    msg = "Password not changed: too short."
                elif form["new"] != form.get("new2"):
                    msg = "Password not changed: the two new passwords differ."
                else:
                    set_password(form["new"])
                    msg = "Password changed: the browser will ask for it again."
            else:
                msg = "Unknown action"
        self.redirect(msg)


def main():
    if sys.argv[1:] == ["--set-password"]:
        pw = sys.stdin.readline().rstrip("\n")
        if len(pw) < 8:
            sys.exit("password too short (8+ characters)")
        set_password(pw)
        print("password stored in", AUTH_FILE)
        return
    if not os.path.exists(AUTH_FILE):
        sys.exit(f"no password yet: run  sudo {sys.argv[0]} --set-password")
    srv = ThreadingHTTPServer(("", PORT), Handler)
    srv.daemon_threads = True
    print(f"matrix-web on port {PORT}, apps in {HOME}", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
