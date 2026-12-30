"""Runs amp32d, amp32_api.py and the stand-in for the amplifier together, and uses them over HTTP.
   test_api.py <build folder>           all tests
   test_api.py <build folder> serve <folder> [port]   keeps them running for work on a client. Commands for fake_amp on stdin"""
# SPDX-License-Identifier: GPL-3.0-or-later
import copy, http.client, json, os, signal, subprocess, sys, tempfile, threading, time

here = os.path.dirname(os.path.abspath(__file__)); build = sys.argv[1]
serve = len(sys.argv) > 2 and sys.argv[2] == "serve"
work = sys.argv[3] if serve else tempfile.mkdtemp(prefix="amp32api"); port = int(sys.argv[4]) if serve and len(sys.argv) > 4 else 18032
os.makedirs(work, exist_ok=True)
P = lambda n: os.path.join(work, n)
bad = 0

# A stand-in for Squeezelite: silence, or a tone while <folder>/play exists. It writes the same messages.
FAKE = '''#!/usr/bin/env python3
import sys, os, time, struct, math
on = False; k = 0; f = %r
tone = b"".join(struct.pack("<ii", v, v) for v in (int(2**29 * math.sin(2 * math.pi * i / 96)) for i in range(960)))
while True:
    want = os.path.exists(f) and sys.argv[2] in open(f).read()
    if want != on:
        on = want
        for c in ("fqsu" if on else "p"): sys.stderr.write("[12:00:00.0] process_strm:281 strm command %%s\\n" %% c)
        sys.stderr.flush()
    os.write(1, tone if on else bytes(7680))
'''


def check(c, what):
    global bad
    if not c: bad += 1; print("FAIL", what)


def call(method, path, body=None, token=None, raw=None):
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=30)
    h = {"Authorization": "Bearer " + (token if token is not None else open(P("api.token")).read().strip())}
    c.request(method, "/api/v1/" + path, raw if raw is not None else None if body is None else json.dumps(body), h)
    r = c.getresponse(); return r.status, json.loads(r.read())


def wait(f, secs, what):
    end = time.time() + secs
    while time.time() < end:
        s = call("GET", "state")[1]
        if f(s): return s
        time.sleep(0.2)
    check(False, "%s: %s %s" % (what, s.get("power"), s.get("faults"))); return s


procs = {}
def start_amp32d():
    procs["amp32d"] = subprocess.Popen([build + "/pi-pc/amp32d", "-c", P("amp32.conf"), "-o", P("blocks"), "-r", "-t", P("status"), "-S", P("ctl.sock"), "-s", os.environ.get("SQUEEZELITE", P("fakelite"))], stderr=open(P("amp32d.log"), "a"))


def keep_running():                                      # what systemd does
    while "stop" not in procs:
        if procs["amp32d"].poll() is not None and "down" not in procs: time.sleep(1); start_amp32d()
        time.sleep(0.2)


def start():
    if not os.path.exists(P("amp32.conf")): open(P("amp32.conf"), "w").write(open(os.path.join(here, "../pi/example.conf")).read())
    open(P("fakelite"), "w").write(FAKE % P("play")); os.chmod(P("fakelite"), 0o755)
    if not os.path.exists(P("blocks")): os.mkfifo(P("blocks"))
    procs["amp"] = subprocess.Popen([build + "/fake_amp", P("blocks"), P("status")], stdin=None if serve else subprocess.PIPE, stdout=None if serve else open(P("amp.log"), "w"), text=True)
    time.sleep(0.3); start_amp32d()
    procs["api"] = subprocess.Popen([sys.executable, os.path.join(here, "../pi/amp32_api.py"), "--config", P("amp32.conf"), "--socket", P("ctl.sock"), "--token", P("api.token"), "--amp32d", build + "/pi-pc/amp32d", "--port", str(port)])
    threading.Thread(target=keep_running, daemon=True).start()
    for _ in range(50):
        try:
            if call("GET", "info")[0] == 200: break
        except (OSError, http.client.HTTPException): time.sleep(0.2)


def amp(cmd): procs["amp"].stdin.write(cmd + "\n"); procs["amp"].stdin.flush()
def change(edit, confirmed=True, base=None):
    r = call("GET", "config")[1]; c = r["config"]; edit(c)
    s, k = call("POST", "config/check", {"base_revision": base or r["revision"], "config": c})
    if s != 200 or not k["ok"]: return s, k, None
    return (s, k) + (call("POST", "config/apply", {"token": k["token"], "confirmed": confirmed}),)


def tests():
    out = lambda c, i: next(o for o in c["outputs"] if o["id"] == i)
    # Who may use it
    check(call("GET", "state", token="wrong")[0] == 401 and call("POST", "power", {"on": True}, token="")[0] == 401, "token")
    s, i = call("GET", "info"); check(s == 200 and i["api"] == 1 and len(i["id"]) == 12, "info")
    s = wait(lambda s: s["power"] == "off", 10, "standby"); check(s["link"]["ok"] and not s["faults"] and s["cards"][0]["present"] is None, "standby state")
    for path, body in (("power", {}), ("power", {"on": 1}), ("mute", {"mute": "yes"}), ("outputs/1.2", {}), ("outputs/1.2", {"trim": 3}), ("outputs/1.2", {"gain": 3}), ("config/check", []), ("config/apply", {"token": 5})):
        check(call("POST", path, body)[0] == 400, "%s %s" % (path, body))
    for raw in ('{"on": NaN}', "{", "[" * 100000): check(call("POST", "power", raw=raw)[0] == 400, "raw " + raw[:9])
    check(call("GET", "nothing")[0] == 404 and call("POST", "outputs/4.4", {"mute": True})[0] == 404 and call("GET", "config/previous")[0] == 404, "not found")
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=5); h = {"Authorization": "Bearer " + open(P("api.token")).read().strip()}
    for _ in range(2): c.request("GET", "/api/v1/info", "{}", h); r = c.getresponse(); check(r.status == 200 and json.loads(r.read())["api"] == 1, "GET with a body")
    # Refused
    r = call("GET", "config")[1]; c0 = r["config"]; tw = "1.2"
    check(out(c0, tw)["protect"] == {"min_hz": 1800, "min_slope": 24, "max_limit": -10} and out(c0, "1.3")["sources"][0]["side"] == "mono" and out(c0, tw)["delay"] == 0.1, "read the example")
    def drv(c): [o.update(driver=o["driver"] or "full") for o in c["outputs"]]
    def E(field, **kw):
        def f(c): drv(c); out(c, tw).update(kw)
        s, k, a = change(f); check(s == 200 and not k["ok"] and [(e["output"], e["field"]) for e in k["errors"]] == [(tw, field)] and "token" not in k and a is None, "refuse %s: %s" % (kw, k))
    E("protect", protect=None); E("highpass", highpass=None); E("highpass", highpass={"type": "lr", "order": 4, "freq": 500}); E("highpass", highpass={"type": "bw", "order": 2, "freq": 2000})
    E("limit", limit=-3); E("eq", eq=[{"type": "peak", "freq": 900, "q": 1, "gain": 20}]); E("driver", driver=None); E("name", name='a"b'); E("name", name="x" * 32); E("sources", sources=[{"player": "nobody", "side": "left", "gain": 0}])
    E("gain", gain=30); E("delay", delay=101); E("room", room="a\nb")
    s, k, a = change(lambda c: out(c, tw).update(bogus=1)); check(s == 400, "unknown field"); s, k, a = change(lambda c: c.update(server="evil")); check(s == 400, "server")
    s, k, a = change(drv, base="000000000000"); check(s == 409 and k["error"]["code"] == "stale_revision", "stale")
    # Confirmation
    def louder(c): drv(c); out(c, tw).update(gain=-2, limit=-10, room="Living room", speaker="Left")
    s, k, a = change(louder, confirmed=False); check(k["ok"] and {(x["output"], x["field"]) for x in k["confirm"] if x["field"] != "driver"} == {(tw, "gain"), (tw, "limit")} and a[0] == 409 and a[1]["error"]["code"] == "not_confirmed", "confirm: %s" % k)
    s, k, a = change(louder); check(a[0] == 200, "apply: %s" % (a,)); check(call("POST", "config/apply", {"token": k["token"], "confirmed": True})[0] == 409, "token used twice")
    r1 = call("GET", "config")[1]; check(r1["revision"] == a[1]["revision"] != r["revision"] and out(r1["config"], tw)["gain"] == -2 and out(r1["config"], tw)["speaker"] == "Left", "applied")
    check(call("GET", "config/previous")[1]["config"] == c0, "previous")
    # Quick controls, and a new output that starts muted
    check(call("POST", "outputs/1.2", {"mute": True, "trim": -20})[0] == 200 and call("GET", "config")[1]["revision"] == r1["revision"], "quick control keeps the revision")
    def new(c): c["outputs"].append(dict(copy.deepcopy(out(c, "2.1")), id="2.3", name="New")); out(c, "2.1")["gain"] = -6
    s, k, a = change(new); check([(x["output"], x["field"]) for x in k["confirm"]] == [("2.3", "new")] and a[0] == 200, "new output: %s %s" % (k, a))
    q = {o["id"]: (o["mute"], o["trim"]) for o in call("GET", "state")[1]["outputs"]}; check(q["1.2"] == (True, -20) and q["2.3"] == (True, 0) and q["2.1"] == (False, 0), "mutes: %s" % q)
    # Players: rename keeps the id, a new one gets one, and the audio program starts again
    def ren(c): c["players"][0]["name"] = "Lounge"; c["players"].append({"name": "Patio"}); out(c, "2.3")["sources"] = [{"player": "Patio", "side": "mono", "gain": -3}]
    s, k, a = change(ren); check(k.get("restart") and a and a[0] == 200, "rename: %s %s" % (k, a)); c = call("GET", "config")[1]["config"]
    check(c["players"][0] == {"id": "Living room", "name": "Lounge"} and c["players"][3] == {"id": "Patio", "name": "Patio"} and out(c, "2.3")["sources"][0]["player"] == "Patio", "player ids")
    s, k, a = change(lambda c: c["players"].pop(1)); check(not k["ok"] and k["errors"][0]["field"] == "sources", "player still in use")
    # Power, faults, levels
    wait(lambda s: s["power"] == "off" and s["players"][0]["running"], 10, "back"); check(call("POST", "power", {"on": True})[0] == 200, "power on")
    s = wait(lambda s: s["power"] == "on" and s["cards"][1]["on"] and s["outputs"][-1]["speaker"], 10, "on"); check([c["type"] for c in s["cards"][:3]] == ["tpa3255", "tas6884", None] and not s["faults"], "cards: %s" % s["cards"][:3])
    amp("open 1"); wait(lambda s: any(f["code"] == "no_speaker" and f["output"] == "2.1" for f in s["faults"]), 5, "no speaker"); amp("open 0")
    # The speaker test: only on a card that has one, only with a yes, and the card restarts
    E2 = change(lambda c: out(c, tw).update(speaker_test=False)); check(not E2[1]["ok"] and [(e["output"], e["field"]) for e in E2[1]["errors"]] == [(tw, "speaker_test")], "speaker test on another card: %s" % (E2,))
    check(change(lambda c: out(c, "2.1").update(speaker_test="no"))[0] == 400, "speaker test not a boolean")
    amp("open 1"); wait(lambda s: any(f["code"] == "no_speaker" for f in s["faults"]), 5, "no speaker again")
    toff = lambda c: out(c, "2.1").update(speaker_test=False)
    s, k, a = change(toff, confirmed=False); check([(x["output"], x["field"]) for x in k["confirm"]] == [("2.1", "speaker_test")] and a[1]["error"]["code"] == "not_confirmed" and out(call("GET", "config")[1]["config"], "2.1")["speaker_test"], "speaker test needs a yes: %s" % k)
    s, k, a = change(toff); check(a[0] == 200 and not k["restart"] and not out(call("GET", "config")[1]["config"], "2.1")["speaker_test"], "speaker test off")
    sp = lambda s, i: next(o["speaker"] for o in s["outputs"] if o["id"] == i)
    s = wait(lambda s: s["cards"][1]["on"] and not s["faults"] and sp(s, "2.2") is True, 6, "plays without a speaker"); check(sp(s, "2.1") is None, "speaker is null: %s" % s["outputs"])
    time.sleep(1.5); log = [l.split("cards on ")[1][:2] for l in open(P("amp.log")) if "cards on" in l]; check(log[-3:] == ["03", "01", "03"], "the card restarts, the other plays on: %s" % log)
    amp("short 1"); s = wait(lambda s: any(f["code"] == "speaker_short" and f["output"] == "2.1" for f in s["faults"]), 5, "short circuit"); check(sp(s, "2.1") is False, "short: speaker"); amp("short 0")
    s, k, a = change(lambda c: out(c, "2.1").pop("speaker_test")); check(a[0] == 200 and not k["confirm"], "speaker test on needs no yes"); wait(lambda s: any(f["code"] == "no_speaker" and f["output"] == "2.1" for f in s["faults"]), 6, "test on again"); amp("open 0")
    wait(lambda s: not s["faults"], 5, "no faults left")
    amp("fault 1"); wait(lambda s: s["cards"][0]["fault"] == "latched", 15, "card fault"); amp("fault 0"); call("POST", "faults/clear", {}); wait(lambda s: s["cards"][0]["on"] and not s["faults"], 5, "cleared")
    s, k, a = change(lambda c: c["cards"].update({"2": "tpa3255"})); check(a[0] == 200, "card type"); wait(lambda s: s["cards"][1]["fault"] == "wrong_type" and not s["cards"][1]["on"], 5, "wrong card type"); change(lambda c: c["cards"].update({"2": "tas6884"})); wait(lambda s: s["cards"][1]["on"], 5, "right card type")
    # Events
    got = []
    def listen():
        try:
            for l in iter(resp.readline, b""): got.append(l)
        except OSError: pass
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5); conn.request("GET", "/api/v1/events", headers={"Authorization": "Bearer " + open(P("api.token")).read().strip()}); resp = conn.getresponse()
    th = threading.Thread(target=listen, daemon=True); th.start(); time.sleep(1.5); n0 = len(got); time.sleep(2); check(n0 >= 2 and len(got) == n0, "no events without a change")
    call("POST", "mute", {"mute": True}); time.sleep(1.2); check(any(b'"mute": true, "uptime"' in l for l in got[n0:]), "event for mute"); change(lambda c: out(c, "2.1").update(gain=-7)); time.sleep(1.2); check(any(l.startswith(b"event: config") for l in got), "event for the configuration"); call("POST", "mute", {"mute": False})
    # The panel button, and Music Assistant
    amp("press"); wait(lambda s: s["power"] == "off", 5, "button off"); up = call("GET", "state")[1]["uptime"]
    time.sleep(max(0, 32 - up)); open(P("play"), "w").write("Kitchen"); t = time.time(); wait(lambda s: s["power"] == "on", 8, "play switches on")
    s = wait(lambda s: (s["outputs"][-1]["peak"] or -99) > -40 or any((o["peak"] or -99) > -40 for o in s["outputs"]), 8, "sound"); print("play command to sound: %.1f s (with the modelled supply)" % (time.time() - t))
    amp("press"); wait(lambda s: s["power"] == "off", 5, "off while playing"); time.sleep(4); check(call("GET", "state")[1]["power"] == "off", "stays off while the music goes on")
    os.unlink(P("play")); time.sleep(2); open(P("play"), "w").write("Kitchen"); wait(lambda s: s["power"] == "on", 8, "pause and play")
    amp("trip"); wait(lambda s: any(f["code"] == "auto_on_blocked" for f in s["faults"]), 8, "protection"); os.unlink(P("play")); time.sleep(2); open(P("play"), "w").write("Kitchen"); time.sleep(4); check(call("GET", "state")[1]["power"] == "off", "blocked")
    call("POST", "power", {"on": True}); wait(lambda s: any(f["code"] == "start_failed" for f in s["faults"]), 12, "start fails"); amp("hold"); time.sleep(4.2); call("POST", "power", {"on": True}); wait(lambda s: s["power"] == "on", 8, "on after the button was held")
    # The Pico goes silent, the audio program dies, and a file that is broken by hand
    amp("silent 1"); wait(lambda s: s["power"] == "unknown", 8, "silent Pico"); check(call("POST", "power", {"on": True})[0] == 503, "no Pico"); amp("silent 0"); wait(lambda s: s["power"] == "on", 8, "Pico back")
    good = open(P("amp32.conf")).read(); open(P("amp32.conf"), "w").write(good + "wobble 3\n"); check(call("GET", "config")[1]["error"]["code"] == "config_invalid" and call("POST", "mute", {"mute": True})[0] == 503, "broken file"); open(P("amp32.conf"), "w").write(good)
    procs["down"] = True; procs["amp32d"].send_signal(signal.SIGTERM); check(procs["amp32d"].wait(10) == 0, "clean stop"); s, k, a = change(lambda c: out(c, "2.1").update(gain=-9)); check(a[0] == 503 and out(call("GET", "config")[1]["config"], "2.1")["gain"] == -7, "old file is back: %s" % (a,)); del procs["down"]
    s = wait(lambda s: not any(f["code"] == "amp32d_offline" for f in s["faults"]), 8, "audio program back"); check(open(P("amp32.conf")).read() == good, "file unchanged")


try:
    start()
    if serve: print("API on port %d, token in %s, play file %s (write a player name into it)" % (port, P("api.token"), P("play")), flush=True); procs["amp"].wait()
    else: tests(); print("API TESTS FAIL" if bad else "API TESTS PASS")
except KeyboardInterrupt: pass
finally:
    procs["stop"] = True
    for k in ("api", "amp32d", "amp"):
        if k in procs: procs[k].terminate()
    if bad and not serve: print(open(P("amp32d.log")).read()[-1500:]); print(open(P("amp.log")).read()[-1500:])
sys.exit(bad != 0)
