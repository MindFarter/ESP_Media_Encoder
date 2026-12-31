#!/usr/bin/env python3
"""Runs the firmware in QEMU against a real server, and drives it like the Library page does.
Usage: test.py <qemu> <flash image> [scenario ...]"""
import json, os, random, re, socket, subprocess, sys, threading, time, urllib.request
from pathlib import Path

def saved(id): return urllib.request.urlopen("http://localhost:8565/api/library/save/" + id).read()
if sys.argv[1] == "--films":
    to = Path(sys.argv[2]); films = sorted(json.load(urllib.request.urlopen("http://localhost:8565/api/library"))["films"], key=lambda f: (f["name"] != "sync", not f["stats"]["sound"], -f["stats"]["seconds"]))
    (to / "A long film.lvv").write_bytes(saved(films[0]["id"])); (to / "Bother.lvv").write_bytes(d := saved(films[1]["id"]))
    (to / "Cut short.lvv").write_bytes(d[:len(d) // 2]); (to / "Not a film.lvv").write_bytes(b"hello" * 99); (to / "Bad inside.lvv").write_bytes(d[:20000] + bytes(random.Random(1).randbytes(9000)) + d[29000:])
    sys.exit()

def card_id(file):
    n = 2166136261
    for c in file.lower().encode(): n = (n ^ c) * 16777619 & 0xffffffff
    return f"sd{n:08x}"

qemu, image = sys.argv[1:3]
out = Path(image).parent
state = {"shots": 0, "board": {}, "bad": [], "worst": 0, "sync": []}

def api(what="", **body):
    r = urllib.request.Request("http://localhost:8565/api/library" + what, json.dumps(body).encode() if body else None)
    return json.load(urllib.request.urlopen(r, timeout=10))

def board():
    b = api()["boards"]
    return b[0] if b else {}

def tap(x, y): socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(f"{x} {y}".encode(), ("10.0.2.15", 9556))
def say(text): socket.socket(socket.AF_INET, socket.SOCK_DGRAM).sendto(text.encode(), ("10.0.2.15", 9556))
def screen(name):
    n = state["shots"]
    while state["shots"] < n + 2: time.sleep(0.1)
    (out / f"{name}.raw").write_bytes((out / "screen.raw").read_bytes())
def order(o): api("/order", id=board()["id"], order=o)

def wait(what, test, seconds=60):
    end = time.time() + seconds
    while time.time() < end:
        b = board()
        if test(b): return b
        if state["bad"]: break
        time.sleep(0.2)
    raise SystemExit(f"FAILED: {what}. Last seen: {board()} {state}")

def until(what, test, seconds=40):
    for _ in range(seconds * 5):
        if test(): return
        time.sleep(0.2)
    raise SystemExit(f"FAILED: {what}. {board()} {state}")

def pictures():
    s = socket.create_server(("10.0.2.2", 9555))
    while True:
        c, _ = s.accept()
        d = b""
        while (k := c.recv(65536)): d += k
        if len(d) == 153600:
            (out / "screen.raw").write_bytes(d); state["shots"] += 1

def lines():
    # QEMU holds back a piped serial port, so it writes to a file and this follows it
    with open(out / "serial.txt", errors="replace") as f:
        part = ""
        while True:
            part += (new := f.readline())
            if part.endswith("\n"): yield part; part = ""
            elif not new: time.sleep(0.05)

def listen():
    for line in lines():
        if m := re.match(r"BOARD heard=(\d+) loud=(\d+) open=(\d+) gaps=(\d+) pixels=(\d+) inside=(\d+) psram=(\d+)", line):
            state["board"] = dict(zip("heard loud open gaps pixels inside psram".split(), map(int, m.groups())))
        if m := re.match(r"BOARD lock=(\d+) leftopen=(\d+) clashes=(\d+) stack=(\d+)", line): state["card"] = dict(zip("lock leftopen clashes stack".split(), map(int, m.groups())))
        if m := re.match(r"BOARD sync (-?\d+)", line): state["sync"].append(int(m[1]))
        if m := re.match(r"BOARD longest user_loop (\d+)", line): state["worst"] = max(state["worst"], int(m[1]))
        if re.search(r"Guru|abort\(\)|panic|assert|Backtrace|CORRUPT|overflow|rst:0x[^1]", line): state["bad"].append(line.strip())

# Between the board and the server: normal, slow (bytes a second), cut, or damaged
net = {"rate": 0, "cut": False, "damage": 0, "streams": 0}

def shouts():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(("", 8567))
    up = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); up.settimeout(1)
    while True:
        d, who = s.recvfrom(99)
        if net["cut"]: continue
        up.sendto(d, ("127.0.0.1", 8566)); s.sendto(up.recvfrom(99)[0], who)

def passing(c):
    ask = c.recv(4096)
    if net["cut"] or not ask: return c.close()
    up = socket.create_connection(("127.0.0.1", 8566)); up.sendall(ask)
    film = ask.startswith(b"GET /stream"); net["streams"] += film; seen = 0
    try:
        while d := up.recv(4096):
            if film and net["cut"]: break
            if film and net["damage"] and seen > 20000 and random.random() < net["damage"]:
                d = bytearray(d); d[random.randrange(len(d))] ^= 1 << random.randrange(8)
            c.sendall(d); seen += len(d)
            if film and net["rate"]: time.sleep(len(d) / net["rate"])
    except OSError: pass
    c.close(); up.close()

def middle():
    s = socket.create_server(("10.0.2.2", 8567))
    while True: threading.Thread(target=passing, args=(s.accept()[0],), daemon=True).start()

def boot():
    (out / "serial.txt").write_text("")
    p = subprocess.Popen([qemu, "-M", "esp32s3", "-m", os.environ.get("PSRAM", "2M"), "-display", "none", "-monitor", "none", "-serial", f"file:{out}/serial.txt", "-drive", f"file={image},if=mtd,format=raw",
                          "-nic", "tap,ifname=esp0,script=no,downscript=no,model=open_eth"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL)
    threading.Thread(target=listen, daemon=True).start()
    return p

threading.Thread(target=pictures, daemon=True).start()
for f in (shouts, middle): threading.Thread(target=f, daemon=True).start()
p = boot()
try:
    # The first picture is drawn along with the whole screen, so it may be a little later than the rest.
    # A film named "sync" that flashes in the middle and beeps, together, every 2 seconds. Other films skip that check.
    film = max(api()["films"], key=lambda f: (f["name"] == "sync", f["stats"]["seconds"]))
    ms = int(film["stats"]["seconds"] * 1000)
    wait("the board finds the computer by itself", lambda b: b.get("state") == "ready")
    print("ok  the board found the computer and asked for its orders"); time.sleep(3)
    free = state["board"]
    screen("list")

    # ---- the SD card ----
    good, other = card_id("A long film.lvv"), card_id("Bother.lvv")
    begun = state["board"]["heard"]; state["sync"].clear()
    order(f"play {good} 0"); wait("a film on the card starts", lambda b: b.get("film") == good and b["state"] == "playing" and b["ms"] > 1000)
    time.sleep(14); y = state["sync"]; b = board()
    assert film["name"] != "sync" or len(y) > 4 and max(map(abs, y[1:])) < 120 and y[0] < 300, f"picture and sound are apart: {y}"
    print(f"ok  a film plays from the card, {b['ahead_ms'] / 1000:.1f} s ahead, {b['late']} late pictures, picture and sound {y} ms apart")
    order("seek 60000"); b = wait("skipping on the card", lambda b: b["state"] == "playing" and abs(b["ms"] - 60000) < 6500)
    order("stop"); wait("it stops", lambda b: b["state"] == "ready"); left = b["ms"]; time.sleep(3)
    net["cut"] = True; time.sleep(6); screen("list_offline"); h = state["board"]["heard"]
    tap(120, 28) ; until("without a network, a tap plays a film from the card", lambda: state["board"]["heard"] > h + 90000); screen("offline")
    print("ok  with no computer or network: the card's films are listed and play")
    net["cut"] = False; b = wait("the computer sees it again", lambda b: b.get("state") in ("playing", "paused", "loading"))
    order("stop"); wait("it stops", lambda b: b["state"] == "ready"); time.sleep(1)
    order(f"play {other} 0"); wait("the other film", lambda b: b.get("film") == other and b["state"] == "playing")
    say("music"); wait("music started during a film makes the film stop", lambda b: b["state"] == "ready"); time.sleep(1)
    order(f"play {good} 0"); wait("a film started during music", lambda b: b["state"] == "playing" and b["ms"] > 1000)
    assert state["card"]["clashes"] == 0, "the film took the sound chip while music still had it"
    print("ok  music and films hand the sound chip to each other")
    say("pull"); wait("the card is pulled out during a film", lambda b: b["state"] == "ready", 20); screen("pulled"); time.sleep(5); screen("list_no_card")
    say("push"); time.sleep(4); order(f"play {good} 0"); wait("the card is put back", lambda b: b["state"] == "playing" and b["ms"] > 500)
    order("pause"); wait("pause", lambda b: b["state"] == "paused"); time.sleep(1); say("pull"); wait("pulled out while paused", lambda b: b["state"] == "ready", 20); say("push"); time.sleep(4)
    for f in ("Cut short.lvv", "Bad inside.lvv", "Not a film.lvv"):
        order(f"play {card_id(f)} 0"); time.sleep(1); wait(f, lambda b: b["state"] == "ready", 40)
    order(f"play {good} 0"); wait("a good film after the bad ones", lambda b: b["state"] == "playing" and b["ms"] > 500); order("stop"); wait("stop", lambda b: b["state"] == "ready"); time.sleep(3)
    c = state["card"]; now = state["board"]
    assert c["lock"] == 0 and c["leftopen"] == 0, f"the card was touched without its lock, or a file was left open: {c}"
    assert c["stack"] > 1000 and free["psram"] - now["psram"] < 8192 and now["open"] == 0, f"{c} {free} {now}"
    print(f"ok  card pulled out and put back, damaged films refused, the card never touched without the shared lock. {c}")

    order(f"play {film['id']} 0"); wait("start", lambda b: b.get("state") == "playing"); order("stop"); wait("stop", lambda b: b["state"] == "ready"); time.sleep(6)
    free = state["board"]; tap(120, 28)
    wait("a tap in the list plays that film", lambda b: b.get("state") == "playing")
    # The buttons are shown when a film starts. They hide by themselves, and a tap brings them back.
    time.sleep(1); screen("buttons"); time.sleep(6); screen("fit")
    tap(160, 150); time.sleep(0.5); tap(294, 214); time.sleep(7); screen("full")
    # What fills the panel has no black bars: compare the top rows of the two.
    top = lambda name: sum((out / f"{name}.raw").read_bytes()[320 * 2 * 8:320 * 2 * 20])
    assert top("fit") == 0 and top("full") > 0, f"full screen: {top('fit')} {top('full')}"
    tap(160, 150); time.sleep(0.5); tap(160, 106); wait("the Pause button", lambda b: b["state"] == "paused"); screen("paused")
    tap(294, 214); time.sleep(3); screen("paused_fit"); assert board()["state"] == "paused" and top("paused_fit") > 0
    tap(240, 174); wait("the line", lambda b: abs(b["ms"] - ms * 226 // 292) < 6500, 20)
    tap(26, 26); wait("the way back to the films", lambda b: b["state"] == "ready")
    print("ok  the film list and the buttons on the board"); time.sleep(4)

    state["sync"].clear()
    order(f"play {film['id']} 0")
    wait("the film starts", lambda b: b.get("state") == "playing" and b["ms"] > 500)
    a = board(); t = time.time(); time.sleep(4); b = board(); pace = (b["ms"] - a["ms"]) / (time.time() - t) / 1000
    print(f"ok  the film plays, at {pace:.2f} of real time, {b['ahead_ms'] / 1000:.1f} s ahead, {b['late']} late pictures. {state['board']}")
    if film["name"] == "sync":
        time.sleep(15); y = state["sync"]
        assert len(y) > 5 and max(map(abs, y[1:])) < 120 and y[0] < 300, f"picture and sound are apart: {y}"
        print(f"ok  picture and sound together: {y} ms apart")
    order("pause"); wait("it pauses", lambda b: b["state"] == "paused"); time.sleep(1.5); a = board(); h = state["board"]["heard"]; time.sleep(3)
    assert board()["ms"] == a["ms"] and state["board"]["heard"] - h < 9000, "it kept going while paused"
    order("resume"); wait("it carries on", lambda b: b["state"] == "playing" and b["ms"] > a["ms"])
    print("ok  pause and resume")
    order(f"seek {ms * 2 // 3}"); wait("it skips", lambda b: b["state"] == "playing" and abs(b["ms"] - ms * 2 // 3) < 6500)
    print("ok  skip"); order("volume 30"); wait("volume", lambda b: b["volume"] == 30)
    order(f"seek {ms - 8000}"); wait("it plays to the end and goes back to the list", lambda b: b["state"] == "ready", 45)
    time.sleep(3); now = state["board"]
    assert now["open"] == 0, "the sound chip was not handed back"
    assert free["psram"] - now["psram"] < 4096 and free["inside"] - now["inside"] < 4096, f"memory was not given back: {free} {now}"
    print(f"ok  the end: sound chip handed back, memory given back. {now}")
    for i in range(12): order(f"play {film['id']} {ms * i // 14}"); time.sleep(0.7)
    order("stop"); wait("it stops", lambda b: b["state"] == "ready"); time.sleep(3); now = state["board"]
    assert free["psram"] - now["psram"] < 4096 and free["inside"] - now["inside"] < 4096, f"memory was not given back: {free} {now}"
    print("ok  twelve quick changes of film, no memory lost")

    order(f"play {film['id']} 0"); wait("start", lambda b: b.get("state") == "playing" and b["ms"] > 1000)
    net["cut"] = True; time.sleep(3); net["cut"] = False
    b = wait("it carries on after the Wi-Fi drops", lambda b: b.get("state") == "playing" and b["ms"] > 6000); late = b["late"]
    print(f"ok  the Wi-Fi dropped for 3 seconds: carried on, {late} late pictures, asked for the film {net['streams']} times")
    net["rate"] = 50000; order(f"play {film['id']} 0"); time.sleep(25); b = board(); net["rate"] = 0
    assert b["state"] in ("playing", "loading") and b["ms"] > 3000, b
    print(f"ok  a network too slow for the film: it waits and goes on, {b}")
    net["damage"] = 0.05
    for i in range(3): order(f"play {film['id']} 0"); time.sleep(8); assert board(), "the board went quiet"
    net["damage"] = 0; order(f"play {film['id']} 0"); wait("it recovers from damaged data", lambda b: b.get("state") == "playing" and b["ms"] > 3000)
    print("ok  damaged data: no crash, and it plays again")
    order("stop"); time.sleep(1)
    if state["bad"]: raise SystemExit(f"FAILED: {state['bad']}")
    print(f"ok  no crash. LVGL was never held up for more than {state['worst'] / 1000:.1f} ms")
finally:
    p.kill()
