#!/usr/bin/env python3
"""AMP32 control interface: JSON over HTTP in front of amp32d. See API.md.
Only the Python standard library. Runs as its own user, not as root."""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse, copy, hashlib, hmac, json, math, os, re, secrets, socket, subprocess, sys, tempfile, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, unquote, urlsplit

VERSION = "0.4"
CARDS = ["tpa3255", "as2", "tas6884"]
DRIVERS = ["full", "woofer", "sub", "mid", "tweeter"]
XOVER = {"lr": [2, 4, 6, 8], "bw": [1, 2, 3, 4, 5, 6, 7, 8], "be": [2, 4, 6, 8]}
EQ = ["peak", "lowshelf", "highshelf", "notch", "allpass"]
LIM = {"players": 16, "sources": 8, "sections": 24, "delay_ms": [0, 100], "gain_db": [-80, 24], "source_gain_db": [-80, 12],
       "limit_db": [-60, 0], "trim_db": [-60, 0], "freq_hz": [10, 43200], "q": [0.1, 20], "eq_gain_db": [-30, 30], "name_bytes": 31, "auto_off_min": [5, 1440]}
OUT_ID = re.compile(r"[1-8]\.[1-4]")
MAX_BODY = 256 * 1024
TOKEN_TIME = 300


class ApiError(Exception):
    def __init__(self, status, code, message):
        super().__init__(message)
        self.status, self.code, self.message = status, code, message


def bad(message):
    return ApiError(400, "bad_request", message)


# ---------------------------------------------------------------- configuration file
def words(line):
    out, i = [], 0
    while i < len(line):
        if line[i] in " \t\r\n":
            i += 1
        elif line[i] == "#":
            break
        elif line[i] == '"':
            j = line.find('"', i + 1)
            j = len(line) if j < 0 else j
            out.append(line[i + 1:j]); i = j + 1
        else:
            j = i
            while j < len(line) and line[j] not in " \t\r\n":
                j += 1
            out.append(line[i:j]); i = j
    return out


def new_output(oid, name):
    return {"id": oid, "name": name, "room": None, "speaker": None, "speaker_test": True, "driver": None, "protect": None, "sources": [],
            "highpass": None, "lowpass": None, "eq": [], "gain": 0.0, "invert": False, "delay": 0.0, "limit": 0.0}


def parse_conf(text):
    """Reads a file that amp32d has accepted. Returns the configuration and the quick controls."""
    c = {"server": None, "auto_on": True, "auto_off": 20.0, "cards": {}, "players": [], "outputs": []}
    quick, o, ids = {"mute": False, "outputs": {}}, None, {}
    for line in text.splitlines():
        w = words(line)
        if not w:
            continue
        k, a = w[0], w[1:]
        if k == "player":
            c["players"].append({"id": a[-1], "name": a[0]}); ids[a[0]] = a[-1]
        elif k == "server": c["server"] = a[0]
        elif k == "auto_on": c["auto_on"] = a[0] == "yes"
        elif k == "auto_off": c["auto_off"] = None if a[0] == "never" else float(a[0])
        elif k == "mute_all": quick["mute"] = True
        elif k == "card": c["cards"][str(int(float(a[0])))] = a[1]
        elif k == "output":
            o = new_output(a[0], a[1]); c["outputs"].append(o); quick["outputs"][a[0]] = {"mute": False, "trim": 0.0}
        elif k == "from": o["sources"].append({"player": ids[a[0]], "side": a[1], "gain": float(a[2]) if len(a) > 2 else 0.0})
        elif k in ("highpass", "lowpass"): o[k] = {"type": a[0][:2], "order": int(a[0][2]), "freq": float(a[1])}
        elif k == "eq": o["eq"].append({"type": a[0], "freq": float(a[1]), "q": float(a[2]), "gain": float(a[3]) if len(a) > 3 else 0.0})
        elif k in ("gain", "delay", "limit"): o[k] = float(a[0])
        elif k == "invert": o["invert"] = True
        elif k in ("driver", "room", "speaker"): o[k] = a[0]
        elif k == "speaker_test": o["speaker_test"] = a[0] == "on"
        elif k == "protect": o["protect"] = {"min_hz": float(a[0]), "min_slope": float(a[1]), "max_limit": float(a[2])}
        elif k == "mute": quick["outputs"][o["id"]]["mute"] = True
        elif k == "trim": quick["outputs"][o["id"]]["trim"] = float(a[0])
        else: raise ValueError("unknown word " + k)
    c["outputs"].sort(key=lambda x: x["id"])
    return c, quick


def num(v):
    return "%.10g" % v


def write_conf(c, quick):
    """Returns the text, and for each line the output and field it came from."""
    lines, where = [], []

    def put(text, output=None, field=None):
        lines.append(text); where.append((output, field))

    put("# Written by amp32_api.py. Changes by hand are kept, but comments are lost at the next change in the app.")
    put("# The words are explained in example.conf.")
    if c["server"]: put("server " + c["server"], None, "server")
    put("auto_on " + ("yes" if c["auto_on"] else "no"), None, "auto_on")
    put("auto_off " + (num(c["auto_off"]) if c["auto_off"] else "never"), None, "auto_off")
    if quick["mute"]: put("mute_all")
    for k in sorted(c["cards"]): put("card %s %s" % (k, c["cards"][k]), None, "cards")
    name = {}
    for p in c["players"]:
        name[p["id"]] = p["name"]
        put('player "%s" "%s"' % (p["name"], p["id"]), None, "players")
    for o in c["outputs"]:
        i = o["id"]; q = quick["outputs"].get(i, {"mute": True, "trim": 0.0})      # a new output starts muted
        put('output %s "%s"' % (i, o["name"]), i, "name")
        if o["room"] is not None: put('  room "%s"' % o["room"], i, "room")
        if o["speaker"] is not None: put('  speaker "%s"' % o["speaker"], i, "speaker")
        if not o["speaker_test"]: put("  speaker_test off", i, "speaker_test")
        if o["driver"]: put("  driver " + o["driver"], i, "driver")
        if o["protect"]: put("  protect %s %s %s" % tuple(num(o["protect"][x]) for x in ("min_hz", "min_slope", "max_limit")), i, "protect")
        for s in o["sources"]: put('  from "%s" %s %s' % (name[s["player"]], s["side"], num(s["gain"])), i, "sources")
        for k in ("highpass", "lowpass"):
            if o[k]: put("  %s %s%d %s" % (k, o[k]["type"], o[k]["order"], num(o[k]["freq"])), i, k)
        for e in o["eq"]: put("  eq %s %s %s %s" % (e["type"], num(e["freq"]), num(e["q"]), num(e["gain"])), i, "eq")
        if o["gain"]: put("  gain " + num(o["gain"]), i, "gain")
        if o["invert"]: put("  invert", i, "invert")
        if o["delay"]: put("  delay " + num(o["delay"]), i, "delay")
        if o["limit"]: put("  limit " + num(o["limit"]), i, "limit")
        if q["mute"]: put("  mute", i, "mute")
        if q["trim"]: put("  trim " + num(q["trim"]), i, "trim")
    return "\n".join(lines) + "\n", where


def revision(c):
    return hashlib.sha256(json.dumps(c, sort_keys=True).encode()).hexdigest()[:12]


# ---------------------------------------------------------------- checks of a proposal
def fields(d, names, what):
    if not isinstance(d, dict): raise bad(what + " must be an object")
    for k in d:
        if k not in names: raise bad("%s: unknown field \"%s\"" % (what, k))
    for k, need in names.items():
        if need and k not in d: raise bad("%s: \"%s\" is missing" % (what, k))


def number(v, what):
    if isinstance(v, bool) or not isinstance(v, (int, float)) or not math.isfinite(v): raise bad(what + " must be a number")
    return float(v)


def boolean(v, what):
    if not isinstance(v, bool): raise bad(what + " must be true or false")
    return v


def text(v, what):
    if not isinstance(v, str): raise bad(what + " must be a text")
    return v


def items(v, what):
    if not isinstance(v, list) or len(v) > 64: raise bad(what + " must be a list")
    return v


def name_problem(s, dash=False):
    if not s or len(s.encode("utf-8", "replace")) > LIM["name_bytes"]: return "must have 1 to 31 bytes"
    if '"' in s or not s.isprintable() or s != s.strip(): return "must not have quotes, control characters, or spaces at the ends"
    if dash and s[0] == "-": return "must not start with a dash"
    return None


def normalize(p, cur):
    """Checks the form of a proposed configuration (400 if it is wrong) and returns a clean copy."""
    fields(p, {"server": False, "auto_on": True, "auto_off": True, "cards": True, "players": True, "outputs": True}, "config")
    if "server" in p and p["server"] != cur["server"]: raise bad("server is read-only")
    c = {"server": cur["server"], "auto_on": boolean(p["auto_on"], "auto_on"), "auto_off": None if p["auto_off"] is None else number(p["auto_off"], "auto_off"), "cards": {}, "players": [], "outputs": []}
    if not isinstance(p["cards"], dict): raise bad("cards must be an object")
    for k, v in p["cards"].items():
        if not re.fullmatch("[1-8]", k) or v not in CARDS: raise bad("cards: a slot 1 to 8 with one of " + ", ".join(CARDS))
        c["cards"][k] = v
    for i, x in enumerate(items(p["players"], "players")):
        fields(x, {"id": False, "name": True}, "player %d" % (i + 1))
        c["players"].append({"id": None if x.get("id") is None else text(x["id"], "id"), "name": text(x["name"], "name")})
    for x in items(p["outputs"], "outputs"):
        if not isinstance(x, dict) or not OUT_ID.fullmatch(str(x.get("id"))): raise bad("every output needs an id such as \"1.2\"")
        w = "output " + x["id"]
        fields(x, {"id": True, "name": True, "room": False, "speaker": False, "speaker_test": False, "driver": True, "protect": True, "sources": True, "highpass": True,
                   "lowpass": True, "eq": True, "gain": True, "invert": True, "delay": True, "limit": True}, w)
        o = new_output(x["id"], text(x["name"], w + " name"))
        for k in ("room", "speaker"):
            if x.get(k) is not None: o[k] = text(x[k], w + " " + k)
        o["speaker_test"] = boolean(x.get("speaker_test", True), w + " speaker_test")
        if x["driver"] is not None and x["driver"] not in DRIVERS: raise bad(w + ": driver must be one of " + ", ".join(DRIVERS))
        o["driver"] = x["driver"]; o["invert"] = boolean(x["invert"], w + " invert")
        for k in ("gain", "delay", "limit"): o[k] = number(x[k], w + " " + k)
        if x["protect"] is not None:
            names = ("min_hz", "min_slope", "max_limit")
            fields(x["protect"], dict.fromkeys(names, True), w + " protect")
            o["protect"] = {k: number(x["protect"][k], w + " " + k) for k in names}
        for s in items(x["sources"], w + " sources"):
            fields(s, {"player": True, "side": True, "gain": False}, w + " source")
            if s["side"] not in ("left", "right", "mono"): raise bad(w + ": side must be left, right or mono")
            o["sources"].append({"player": text(s["player"], w + " player"), "side": s["side"], "gain": number(s.get("gain", 0), w + " source gain")})
        for k in ("highpass", "lowpass"):
            if x[k] is None: continue
            fields(x[k], {"type": True, "order": True, "freq": True}, w + " " + k)
            if x[k]["type"] not in XOVER or number(x[k]["order"], w + " order") not in XOVER[x[k]["type"]]: raise bad("%s: this %s type and order do not exist" % (w, k))
            o[k] = {"type": x[k]["type"], "order": int(x[k]["order"]), "freq": number(x[k]["freq"], w + " " + k)}
        for e in items(x["eq"], w + " eq"):
            fields(e, {"type": True, "freq": True, "q": True, "gain": False}, w + " eq")
            if e["type"] not in EQ: raise bad(w + ": eq type must be one of " + ", ".join(EQ))
            o["eq"].append({"type": e["type"], "freq": number(e["freq"], w + " eq"), "q": number(e["q"], w + " eq"), "gain": number(e.get("gain", 0), w + " eq")})
        c["outputs"].append(o)
    c["outputs"].sort(key=lambda o: o["id"])
    return c


def problems(c, cur):
    """Gives new players their id, and returns the errors with the output and field."""
    err, seen = [], set()

    def no(output, field, message):
        if (output, field) not in seen: seen.add((output, field)); err.append({"output": output, "field": field, "message": message})

    def rng(output, field, v, lim, what):
        if not lim[0] <= v <= lim[1]: no(output, field, "%s must be between %s and %s." % (what, num(lim[0]), num(lim[1])))

    known = {p["id"] for p in cur["players"]}
    used, names, alias = {p["id"] for p in c["players"] if p["id"]}, set(), {}
    if c["auto_off"] is not None: rng(None, "auto_off", c["auto_off"], LIM["auto_off_min"], "The time until switch-off, in minutes,")
    if len(c["players"]) > LIM["players"]: no(None, "players", "There can be at most %d players." % LIM["players"])
    for p in c["players"]:
        why = name_problem(p["name"], True)
        if why: no(None, "players", "A player name " + why + ".")
        if p["name"] in names: no(None, "players", "Two players have the name \"%s\"." % p["name"])
        names.add(p["name"])
        if p["id"] is None:
            i, n = p["name"], 2
            while i in used:
                tail = " " + str(n); i = p["name"].encode()[:31 - len(tail)].decode("utf-8", "ignore") + tail; n += 1
            p["id"] = i; used.add(i); alias[p["name"]] = i
        elif p["id"] not in known: no(None, "players", "There is no player with the id \"%s\". Leave the id out for a new player." % p["id"])
    ids = [p["id"] for p in c["players"]]
    if len(set(ids)) != len(ids): no(None, "players", "Two players have the same id.")
    outs = [o["id"] for o in c["outputs"]]
    for i in set(outs):
        if outs.count(i) > 1: no(i, "id", "This output is there twice.")
    for o in c["outputs"]:
        i = o["id"]
        for k in ("name", "room", "speaker"):
            why = name_problem(o[k]) if o[k] is not None else None
            if why: no(i, k, "The %s %s." % (k, why))
        if not o["speaker_test"] and c["cards"].get(i[0]) != "tas6884": no(i, "speaker_test", "Only a tas6884 card has a speaker test that can be switched off.")
        if o["driver"] is None: no(i, "driver", "Choose what kind of speaker is connected.")
        if o["driver"] == "tweeter" and not o["protect"]: no(i, "protect", "A tweeter needs protection values.")
        for s in o["sources"]:
            if s["player"] not in ids: s["player"] = alias.get(s["player"], s["player"])
            if s["player"] not in ids: no(i, "sources", "There is no player \"%s\"." % s["player"])
            rng(i, "sources", s["gain"], LIM["source_gain_db"], "The source gain")
        if sum(2 if s["side"] == "mono" else 1 for s in o["sources"]) > LIM["sources"]: no(i, "sources", "Too many sources. Mono counts as two.")
        for k in ("highpass", "lowpass"):
            if o[k]: rng(i, k, o[k]["freq"], LIM["freq_hz"], "The frequency")
        for e in o["eq"]:
            rng(i, "eq", e["freq"], LIM["freq_hz"], "The EQ frequency"); rng(i, "eq", e["q"], LIM["q"], "The EQ Q"); rng(i, "eq", e["gain"], LIM["eq_gain_db"], "The EQ gain")
        if len(o["eq"]) + sum(sections(o[k]) for k in ("highpass", "lowpass")) > LIM["sections"]: no(i, "eq", "Too many filters on this output.")
        rng(i, "gain", o["gain"], LIM["gain_db"], "The gain"); rng(i, "limit", o["limit"], LIM["limit_db"], "The limit"); rng(i, "delay", o["delay"], LIM["delay_ms"], "The delay")
        p, h = o["protect"], o["highpass"]
        if p:
            rng(i, "protect", p["min_hz"], [20, 20000], "The lowest high-pass frequency"); rng(i, "protect", p["min_slope"], [12, 48], "The lowest slope")
            rng(i, "protect", p["max_limit"], LIM["limit_db"], "The highest limit")
            if not h: no(i, "highpass", "This speaker is protected and needs a high-pass.")
            elif h["freq"] < p["min_hz"]: no(i, "highpass", "The high-pass must be at %s Hz or higher." % num(p["min_hz"]))
            elif h["order"] * 6 < p["min_slope"]: no(i, "highpass", "The high-pass must have at least %s dB per octave." % num(p["min_slope"]))
            if o["limit"] > p["max_limit"]: no(i, "limit", "The limit must be at %s dB or lower." % num(p["max_limit"]))
    return err


def sections(x):
    return 0 if not x else 2 * ((x["order"] // 2 + 1) // 2) if x["type"] == "lr" else (x["order"] + 1) // 2


def show(x):
    return "none" if not x else "%s%d at %s Hz" % (x["type"].upper(), x["order"], num(x["freq"]))


def dangers(old, new):
    """Changes that need a yes from a person."""
    out = []

    def ask(output, field, message): out.append({"output": output, "field": field, "message": message})

    for k in sorted(set(old["cards"]) | set(new["cards"])):
        a, b = old["cards"].get(k, "tpa3255"), new["cards"].get(k, "tpa3255")
        if a != b: ask(None, "cards", "Card %s changes from %s to %s." % (k, a, b))
    was = {o["id"]: o for o in old["outputs"]}
    for n in new["outputs"]:
        i, o = n["id"], was.get(n["id"])
        if not n["speaker_test"] and (not o or o["speaker_test"]):
            ask(i, "speaker_test", "The speaker test goes off. The amplifier no longer notices a missing or badly connected speaker on this output. It still checks for short circuits.")
        if not o: ask(i, "new", "New output \"%s\". It starts muted." % n["name"]); continue
        if o["driver"] != n["driver"]: ask(i, "driver", "The speaker type changes from %s to %s." % (o["driver"] or "not set", n["driver"]))
        if o["protect"] != n["protect"]:
            t = lambda p: "none" if not p else "%s Hz, %s dB per octave, limit %s dB" % (num(p["min_hz"]), num(p["min_slope"]), num(p["max_limit"]))
            ask(i, "protect", "The protection changes from %s to %s." % (t(o["protect"]), t(n["protect"])))
        guarded = bool(o["protect"] or n["protect"])
        a, b = o["highpass"], n["highpass"]
        if a != b and (guarded or (a and (not b or b["freq"] < a["freq"] or b["order"] < a["order"]))): ask(i, "highpass", "The high-pass changes from %s to %s." % (show(a), show(b)))
        if n["gain"] > o["gain"]: ask(i, "gain", "The gain goes up from %s dB to %s dB." % (num(o["gain"]), num(n["gain"])))
        if n["limit"] > o["limit"]: ask(i, "limit", "The limiter goes up from %s dB to %s dB." % (num(o["limit"]), num(n["limit"])))
        up = lambda x: sum(max(0.0, e["gain"]) for e in x["eq"] if e["type"] in ("peak", "lowshelf", "highshelf"))
        if o["eq"] != n["eq"] and (up(n) > up(o) or guarded): ask(i, "eq", "The equaliser changes, with up to %s dB of boost." % num(up(n)))
        sa, sb = ({(s["player"], s["side"]): s["gain"] for s in x["sources"]} for x in (o, n))
        if any(k in sa and sb[k] > sa[k] for k in sb): ask(i, "sources", "A source gets louder.")
        elif guarded and set(sb) - set(sa): ask(i, "sources", "A protected speaker gets another source.")
    return out


def cautions(c):
    out = []
    for o in c["outputs"]:
        if o["driver"] == "mid" and not o["protect"]: out.append({"output": o["id"], "field": "protect", "message": "This midrange speaker has no protection values."})
        if not o["sources"]: out.append({"output": o["id"], "field": "sources", "message": "This output has no source and stays silent."})
        if o["driver"] in ("sub", "woofer") and not o["lowpass"]: out.append({"output": o["id"], "field": "lowpass", "message": "This speaker gets the high notes too, because it has no low-pass."})
    return out


# ---------------------------------------------------------------- the amplifier
class Amp:
    def __init__(self, a):
        self.conf, self.sock, self.amp32d, self.name = a.config, a.socket, a.amp32d, a.name
        self.write = threading.RLock()                   # one change at a time
        self.tokens = {}
        self.cond = threading.Condition()
        self.version, self.now_state, self.quiet_state = 0, None, None
        self.phase, self.phase_at, self.cache = None, 0.0, (None, None)
        try:
            with open("/etc/machine-id") as f: mid = f.read().strip()
        except OSError: mid = socket.gethostname()
        self.id = hashlib.sha256(("amp32 " + mid).encode()).hexdigest()[:12]

    def ask(self, line, timeout=6):
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(timeout); s.connect(self.sock); s.sendall(line.encode() + b"\n")
            data = b""
            while not data.endswith(b"\n"):
                d = s.recv(65536)
                if not d: break
                data += d
        if not data.endswith(b"\n"): raise OSError("short answer")
        return data.decode("ascii", "replace").strip()

    def tell(self, line):
        try: r = self.ask(line)
        except OSError: raise ApiError(503, "amp32d_offline", "The audio program does not answer.")
        if r != "ok": raise ApiError(503, "apply_failed", r)

    # ---- configuration
    def test(self, body):
        """amp32d reads the text and gives its opinion: None, or the message."""
        with tempfile.NamedTemporaryFile("w", suffix=".conf", encoding="utf-8") as f:
            f.write(body); f.flush()
            try: r = subprocess.run([self.amp32d, "-n", "-c", f.name], capture_output=True, text=True, timeout=10, errors="replace")
            except (OSError, subprocess.TimeoutExpired) as e: raise ApiError(503, "amp32d_offline", "The check program does not run: %s" % e)
            return None if r.returncode == 0 else r.stderr.strip().replace(f.name + ": ", "") or "not valid"

    def load(self, path=None):
        path = path or self.conf
        try:
            with open(path, encoding="utf-8") as f: body = f.read()
        except (OSError, UnicodeDecodeError) as e: raise ApiError(503, "config_invalid", "Cannot read the configuration: %s" % e)
        if self.cache[0] == body: return copy.deepcopy(self.cache[1])
        why = self.test(body)
        if why: raise ApiError(503, "config_invalid", "The configuration file has an error: " + why)
        r = parse_conf(body); self.cache = (body, r)
        return copy.deepcopy(r)

    def save(self, body, keep):
        """Writes the file, lets amp32d take it over, and puts the old one back if that fails."""
        with open(self.conf, encoding="utf-8") as f: old = f.read()
        self.put(self.conf, body)
        try:
            try: r = self.ask("reload")
            except OSError: raise ApiError(503, "amp32d_offline", "The audio program does not answer. Nothing was changed.")
            if r == "restart": self.wait_restart()
            elif r != "ok": raise ApiError(503, "apply_failed", "The old configuration was put back: " + r)
        except ApiError:
            self.put(self.conf, old)
            raise
        if keep: self.put(self.conf + ".previous", old)

    def wait_restart(self):
        end = time.monotonic() + 20; gone = False
        while time.monotonic() < end:
            time.sleep(0.3)
            try:
                up = json.loads(self.ask("state", 2))["uptime"]
                if gone and up >= 1: return
            except (OSError, ValueError, KeyError): gone = True
        raise ApiError(503, "apply_failed", "The audio program did not start again. The old configuration was put back.")

    @staticmethod
    def put(path, body):
        fd, tmp = tempfile.mkstemp(dir=os.path.dirname(path) or ".", prefix=".amp32-")
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as f: f.write(body); f.flush(); os.fchmod(f.fileno(), 0o644); os.fsync(f.fileno())
            os.replace(tmp, path)
        except OSError as e:
            if os.path.exists(tmp): os.unlink(tmp)
            raise ApiError(503, "apply_failed", "Cannot write the configuration: %s" % e)

    def check(self, req):
        fields(req, {"base_revision": True, "config": True}, "request")
        with self.write:
            cur, quick = self.load()
            if req["base_revision"] != revision(cur): raise ApiError(409, "stale_revision", "The configuration has changed. Read it again.")
            new = normalize(req["config"], cur)
            err = problems(new, cur)
            if not err:
                body, where = write_conf(new, quick)
                why = self.test(body)
                if why:
                    m = re.match(r"line (\d+): (.*)", why, re.S); o, f = where[int(m[1]) - 1] if m and 0 < int(m[1]) <= len(where) else (None, None)
                    if "equaliser" in why: f = "eq"
                    err = [{"output": o, "field": f, "message": m[2] if m else why}]
            r = {"ok": not err, "errors": err, "warnings": [] if err else cautions(new), "confirm": [] if err else dangers(cur, new), "restart": cur["players"] != new["players"]}
            if not err:
                now = time.monotonic()
                self.tokens = {k: v for k, v in self.tokens.items() if v[3] > now}
                while len(self.tokens) >= 20: del self.tokens[next(iter(self.tokens))]
                t = secrets.token_urlsafe(24)
                self.tokens[t] = (req["base_revision"], new, bool(r["confirm"]), now + TOKEN_TIME)
                r.update(token=t, expires_in=TOKEN_TIME)
            return r

    def apply(self, req):
        fields(req, {"token": True, "confirmed": False}, "request")
        ok = boolean(req.get("confirmed", False), "confirmed")
        with self.write:
            e = self.tokens.get(text(req["token"], "token"))
            if not e or e[3] < time.monotonic(): raise ApiError(409, "token_expired", "Check the configuration again.")
            if e[2] and not ok: raise ApiError(409, "not_confirmed", "These changes need a confirmation.")
            del self.tokens[req["token"]]
            cur, quick = self.load()
            if revision(cur) != e[0]: raise ApiError(409, "stale_revision", "The configuration has changed. Read it again.")
            if e[1] != cur:
                body, _ = write_conf(e[1], quick)
                why = self.test(body)
                if why: raise ApiError(422, "refused", why)
                self.save(body, True)
            rev = revision(self.load()[0])
        self.poll()
        return {"revision": rev}

    def quick(self, change):
        with self.write:
            cur, q = self.load()
            change(q)
            self.save(write_conf(cur, q)[0], False)
        self.poll()
        return {"ok": True}

    def set_output(self, oid, req):
        fields(req, {"mute": False, "trim": False}, "request")
        if not req: raise bad("mute or trim is missing")
        if "mute" in req: boolean(req["mute"], "mute")
        if "trim" in req and not LIM["trim_db"][0] <= number(req["trim"], "trim") <= LIM["trim_db"][1]: raise bad("trim must be between -60 and 0")

        def change(q):
            if oid not in q["outputs"]: raise ApiError(404, "not_found", "There is no output " + oid)
            q["outputs"][oid].update({k: float(v) if k == "trim" else v for k, v in req.items()})
        return self.quick(change)

    def set_mute(self, req):
        fields(req, {"mute": True}, "request"); boolean(req["mute"], "mute")
        return self.quick(lambda q: q.update(mute=req["mute"]))

    def power(self, req):
        fields(req, {"on": True}, "request"); boolean(req["on"], "on")
        s = self.poll()
        if any(f["code"] == "amp32d_offline" for f in s["faults"]): raise ApiError(503, "amp32d_offline", "The audio program does not answer.")
        if s["power"] == "unknown": raise ApiError(503, "pico_offline", "The Pico does not answer.")
        self.tell("power on" if req["on"] else "power off")
        return {"ok": True}

    def clear(self, req):
        fields(req, {}, "request"); self.tell("clear")
        return {"ok": True}

    # ---- state
    def poll(self):
        """Reads the state. Wakes the event streams when something has changed."""
        try: raw = json.loads(self.ask("state", 3))
        except (OSError, ValueError): raw = None
        try: conf, quick = self.load()
        except ApiError as e: conf, quick, problem = {"cards": {}, "players": [], "outputs": []}, {"mute": False, "outputs": {}}, e.message
        else: problem = None
        with self.cond:
            s = self.build(raw, conf, quick, problem)
            quiet = copy.deepcopy(s); quiet.pop("uptime")
            for o in quiet["outputs"]: o.pop("peak"); o.pop("limiting")
            self.now_state = s
            if quiet != self.quiet_state: self.quiet_state = quiet; self.version += 1
            self.cond.notify_all()
        return s

    def build(self, raw, conf, quick, problem):
        faults = []

        def fault(code, message, card=None, output=None): faults.append({"code": code, "card": card, "output": output, "message": message})

        if problem: fault("config_invalid", problem)
        if raw is None: fault("amp32d_offline", "The audio program does not answer.")
        pico = raw["pico"] if raw else {"age": None, "status": "", "tas": []}
        st = dict(x.split("=", 1) for x in pico["status"].split() if "=" in x)
        alive = pico["age"] is not None and pico["age"] < 3 and "rail" in st
        if raw and not alive: fault("pico_offline", "The Pico does not answer.")
        mask = lambda k: int(st.get(k, "0"), 16) if alive else 0
        flag = lambda k: alive and st.get(k) == "1"
        phase = st.get("state") if alive else None
        if flag("rail"): power = {"run": "on", "wait-supply": "starting", "clock-settle": "starting"}.get(phase, "stopping")
        else: power = "unknown" if not alive else "starting" if st.get("wake") == "busy" else "off"
        key = (phase, flag("rail"))
        if key != self.phase: self.phase, self.phase_at = key, time.monotonic()
        stuck = time.monotonic() - self.phase_at > 5
        if alive and st.get("wake") == "failed": fault("start_failed", "The amplifier did not switch on. If its power supply has a fault, hold the front button for 4 seconds first.")
        if flag("rail"):
            if flag("crowbar"): fault("crowbar", "The overvoltage protection has tripped.")
            elif st.get("pvdd") == "0" and power == "starting" and stuck: fault("supply", "The 48 V supply is not ready.")
            if phase == "clock-settle" and stuck:
                if st.get("clocks") == "0": fault("clock", "The audio clock does not run.")
                elif st.get("i2c") == "0": fault("i2c", "The Pico cannot reach the cards.")
            if flag("talarm"): fault("temperature", "The temperature alarm is on.")
        if raw and raw["blocked"]: fault("auto_on_blocked", "The amplifier went off by itself or did not start. Music does not switch it on until somebody clears this.")
        up = power == "on"
        used = {int(o["id"][0]) for o in conf["outputs"]}
        tas = {}
        for t in pico["tas"]:
            v = dict(x.split("=", 1) for x in t.split() if "=" in x)
            if "slot" in v: tas[int(v["slot"])] = v
        cards = []
        for n in range(1, 9):
            b = 1 << (n - 1); here = bool(mask("present") & b)
            kind = "tas6884" if mask("tas") & b else "as2" if mask("as2") & b else "tpa3255"
            c = {"slot": n, "present": here if up else None, "type": kind if up and here else None, "wanted": n in used, "on": bool(mask("on") & b) if up else None, "fault": None}
            if up and n in used:
                if not here: c["fault"] = "missing"; fault("card_missing", "Card %d is not there." % n, n)
                elif (conf["cards"].get(str(n)) == "tas6884") != (kind == "tas6884"): c["fault"] = "wrong_type"; fault("card_type", "Card %d is a %s card, but the configuration says something else. It stays off." % (n, kind), n)
                elif mask("latched") & b: c["fault"] = "latched"; fault("card_fault", "Card %d switched off after three faults." % n, n)
                elif mask("fault") & b: c["fault"] = "retrying"; fault("card_retry", "Card %d has a fault and tries again." % n, n)
            cards.append(c)
        outputs = []
        for o in conf["outputs"]:
            card, ch = int(o["id"][0]), int(o["id"][2]); q = quick["outputs"][o["id"]]; k = (card - 1) * 4 + ch - 1; speaker = None
            if up and cards[card - 1]["on"] and cards[card - 1]["type"] == "tas6884" and tas.get(card, {}).get("state") == "run":
                ok, short, stuck = (bool(int(tas[card].get(x, "0"), 16) >> (ch - 1) & 1) for x in ("load_ok", "short", "stuck"))
                label = "Output %s \"%s\" " % (o["id"], o["name"]); speaker = ok if o["speaker_test"] else None
                if short and not ok: speaker = False; fault("speaker_short", label + "has a short circuit and stays off.", card, o["id"])
                elif speaker is False: fault("no_speaker", label + "finds no speaker.", card, o["id"])
                elif stuck and not o["speaker_test"]: speaker = False; fault("output_off", label + "does not start, although its speaker test is off.", card, o["id"])
            peak = raw["peak"][k] if raw else -140
            outputs.append({"id": o["id"], "mute": q["mute"], "trim": q["trim"], "peak": None if peak <= -139 else peak, "limiting": raw["limiting"][k] if raw else 0.0, "speaker": speaker})
        pl = raw["players"] if raw else []
        players = [{"id": p["id"], "running": i < len(pl) and pl[i]["running"], "playing": i < len(pl) and pl[i]["playing"], "underruns": pl[i]["underruns"] if i < len(pl) else 0} for i, p in enumerate(conf["players"])]
        count = lambda k: int(st.get(k, "0")) if alive else 0
        return {"power": power, "mute": quick["mute"], "uptime": raw["uptime"] if raw else 0, "revision": None if problem else revision(conf),
                "link": {"ok": alive, "crc_errors": count("crc"), "underruns": count("underruns")},
                "cards": cards, "outputs": outputs, "players": players, "faults": faults}

    def info(self):
        return {"api": 1, "id": self.id, "name": self.name, "version": VERSION, "channels": 32, "cards": 8, "rate": 96000,
                "limits": LIM, "card_types": CARDS, "drivers": DRIVERS, "crossovers": XOVER, "eq_types": EQ}

    def config(self, path=None):
        with self.write: c = self.load(path)[0]
        return {"revision": revision(c), "config": c}

    def previous(self):
        if not os.path.exists(self.conf + ".previous"): raise ApiError(404, "not_found", "There is no previous configuration.")
        return self.config(self.conf + ".previous")


# ---------------------------------------------------------------- HTTP
class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version, sys_version = "AMP32", ""
    timeout = 20
    amp = token = None
    streams = threading.Semaphore(8)

    def log_message(self, *a): pass

    def send(self, status, obj):
        body = json.dumps(obj).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json"); self.send_header("Content-Length", str(len(body))); self.send_header("Cache-Control", "no-store")
        if self.close_connection: self.send_header("Connection", "close")
        self.end_headers()
        if self.command != "HEAD": self.wfile.write(body)

    def body(self):
        try: n = int(self.headers.get("Content-Length", ""))
        except ValueError: n = -1
        if n < 0 or n > MAX_BODY or self.headers.get("Transfer-Encoding"): self.close_connection = True; raise bad("a body of at most 256 KB with Content-Length is needed")

        def reject(x): raise ValueError(x)
        try: return json.loads(self.rfile.read(n), parse_constant=reject)
        except (ValueError, RecursionError): raise bad("the body is not JSON")

    def handle_one(self):
        u = urlsplit(self.path); path = unquote(u.path); amp = self.amp
        given = self.headers.get("Authorization", "").encode("utf-8", "replace")
        if not hmac.compare_digest(given, b"Bearer " + self.token.encode()):
            time.sleep(0.5); self.close_connection = True
            raise ApiError(401, "unauthorized", "The access token is missing or wrong.")
        if not path.startswith("/api/v1/"): raise ApiError(404, "not_found", "Not found")
        path = path[8:]
        if self.command == "GET":
            if self.headers.get("Content-Length", "0") != "0" or self.headers.get("Transfer-Encoding"): self.close_connection = True      # a body that nobody reads
            if path == "events": return self.events("1" in parse_qs(u.query).get("meters", []))
            get = {"info": amp.info, "config": amp.config, "config/previous": amp.previous, "state": amp.poll}.get(path)
            if get: return self.send(200, get())
        else:
            req = self.body()
            m = re.fullmatch(r"outputs/([1-8]\.[1-4])", path)
            if m: return self.send(200, amp.set_output(m[1], req))
            post = {"config/check": amp.check, "config/apply": amp.apply, "power": amp.power, "mute": amp.set_mute, "faults/clear": amp.clear}.get(path)
            if post: return self.send(200, post(req))
        raise ApiError(404, "not_found", "Not found")

    def go(self):
        try: self.handle_one()
        except ApiError as e:
            if e.status == 400 or e.status == 404: self.close_connection = True       # the body may be unread
            self.send(e.status, {"error": {"code": e.code, "message": e.message}})
        except OSError: self.close_connection = True                                  # the client has gone
        except Exception as e:                                                        # a fault here must not end the service
            print("Error in %s: %r" % (self.path, e), file=sys.stderr, flush=True)
            self.close_connection = True; self.send(500, {"error": {"code": "internal", "message": "Internal error, see the log of amp32-api."}})

    do_GET = do_POST = go

    def events(self, meters):
        if not self.streams.acquire(blocking=False): raise ApiError(503, "too_many", "Too many open event streams.")
        try:
            self.close_connection = True
            self.send_response(200); self.send_header("Content-Type", "text/event-stream"); self.send_header("Cache-Control", "no-store"); self.send_header("Connection", "close"); self.end_headers()
            amp = self.amp; amp.poll(); seen = rev = None; last = time.monotonic()
            while True:
                with amp.cond:
                    s, v = amp.now_state, amp.version
                out = ""
                if v != seen or meters: out += "event: state\ndata: %s\n\n" % json.dumps(s)
                if rev is not None and s["revision"] != rev and s["revision"]: out += "event: config\ndata: %s\n\n" % json.dumps({"revision": s["revision"]})
                seen, rev = v, s["revision"] or rev
                if not out and time.monotonic() - last > 15: out = ": still here\n\n"
                if out: self.wfile.write(out.encode()); self.wfile.flush(); last = time.monotonic()
                time.sleep(0.5)
        finally: self.streams.release()


class Server(ThreadingHTTPServer):
    daemon_threads = True
    address_family = socket.AF_INET6
    slots = threading.BoundedSemaphore(40)

    def server_bind(self):
        self.socket.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        super().server_bind()

    def process_request(self, request, address):
        if not self.slots.acquire(blocking=False): self.shutdown_request(request); return
        try: super().process_request(request, address)
        except BaseException: self.slots.release(); raise

    def process_request_thread(self, request, address):
        try: super().process_request_thread(request, address)
        finally: self.slots.release()

    def handle_error(self, request, address): pass


AVAHI = """<?xml version="1.0" standalone='no'?>
<!DOCTYPE service-group SYSTEM "avahi-service.dtd">
<service-group>
  <name replace-wildcards="yes">AMP32 on %%h</name>
  <service><type>_amp32._tcp</type><port>%d</port><txt-record>id=%s</txt-record><txt-record>api=1</txt-record></service>
</service-group>
"""


def main():
    p = argparse.ArgumentParser(description="AMP32 control interface")
    p.add_argument("--config", default="/etc/amp32/amp32.conf"); p.add_argument("--socket", default="/run/amp32/ctl.sock")
    p.add_argument("--token", default="/etc/amp32/api.token", help="file with the access token, made at the first start")
    p.add_argument("--amp32d", default="/usr/local/bin/amp32d"); p.add_argument("--port", type=int, default=8032); p.add_argument("--name", default="AMP32")
    p.add_argument("--avahi", action="store_true", help="print the service file for avahi, and stop")
    a = p.parse_args()
    amp = Amp(a)
    if a.avahi: print(AVAHI % (a.port, amp.id), end=""); return
    if not os.path.exists(a.token):
        with os.fdopen(os.open(a.token, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as f: f.write(secrets.token_urlsafe(24) + "\n")
    with open(a.token) as f: Handler.token = f.read().strip()
    if len(Handler.token) < 16: sys.exit("The token in %s is too short." % a.token)
    Handler.amp = amp

    def poller():
        while True:
            try: amp.poll()
            except Exception as e: print("Error while reading the state: %r" % e, file=sys.stderr, flush=True)
            time.sleep(0.5)
    threading.Thread(target=poller, daemon=True).start()
    try: Server(("::", a.port), Handler).serve_forever()
    except KeyboardInterrupt: pass


if __name__ == "__main__":
    main()
