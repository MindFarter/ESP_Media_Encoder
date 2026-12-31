#!/usr/bin/env python3
"""Checks the Library and what a home network can reach. Starts its own copy of the encoder in an empty folder.
Usage: tests/library.py [a video with sound, 30 seconds or longer]. Without one, it makes its own."""
import http.server, json, os, shutil, socket, subprocess, sys, tempfile, threading, time, urllib.error, urllib.request
from pathlib import Path

app = Path(__file__).resolve().parent.parent / "target/release/esp32-media-encoder"
home = Path(tempfile.mkdtemp()); ff = lambda *a: subprocess.run(["ffmpeg", "-v", "error", "-y", *map(str, a)], check=True)
if len(sys.argv) > 1: video = Path(sys.argv[1]).resolve()
else: # its index is at the end, and the web server below cannot skip: the hardest kind of link
    video = home / "own/clip.mp4"; video.parent.mkdir()
    ff("-f", "lavfi", "-i", "testsrc2=s=640x480:r=25:d=40", "-f", "lavfi", "-i", "sine=440:d=40", "-c:v", "libx264", "-preset", "ultrafast", "-c:a", "aac", video)
watched = home / "films"; watched.mkdir()
# What the app was called before v0.0.4 kept its things under its old name
(home / "esp_video_encoder/library").mkdir(parents=True); (home / "esp_video_encoder/library/library.json").write_text('{"code":"00112233445566ff"}')
start = lambda: subprocess.Popen([app, "serve", "--no-open", "--port", "8765", "--boards-port", "8766"], env={**os.environ, "XDG_DATA_HOME": str(home)}, stdout=subprocess.DEVNULL)

def get(url, data=None, **head):
    try:
        r = urllib.request.urlopen(urllib.request.Request(url, data, head), timeout=20); return r.status, r.read()
    except urllib.error.HTTPError as e: return e.code, e.read()
def api(what="", **body):
    code, d = get("http://localhost:8765/api/library" + what, json.dumps(body).encode() if body else None); return code, json.loads(d)
def until(what, test, seconds=90):
    for _ in range(seconds * 5):
        if test(): return print("ok ", what)
        time.sleep(0.2)
    sys.exit(f"FAILED: {what}: {api()}")
def check(what, good): print("ok ", what) if good else sys.exit("FAILED: " + what)
films = lambda: {f["name"]: f for f in api()[1]["films"]}
def closed():
    try: socket.create_connection(("127.0.0.1", 8766), 1).close(); return False
    except OSError: return True

p = start()
try:
    time.sleep(1)
    check("the old app's Library is carried over", json.loads((home / "esp32_media_encoder/library/library.json").read_text())["code"] == "00112233445566ff" and not (home / "esp_video_encoder").exists())
    check("nothing is open to the network before there is a film", closed())
    api("/add", source=str(video), name="First", look={"w": 240, "h": 320}); until("a file on this computer", lambda: "First" in films())
    class Quiet(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *a): super().__init__(*a, directory=str(video.parent))
        def log_message(self, *a): pass
        def copyfile(self, *a):
            try: super().copyfile(*a)
            except OSError: pass  # it only wanted to look
    web = http.server.ThreadingHTTPServer(("127.0.0.1", 8767), Quiet); threading.Thread(target=web.serve_forever, daemon=True).start()
    check("a link is looked at first", api("/look", source=f"http://127.0.0.1:8767/{video.name}")[1].get("seconds", 0) > 0)
    api("/add", source=f"http://127.0.0.1:8767/{video.name}", name="Linked", look={"w": 172, "h": 320}); until("a direct link", lambda: "Linked" in films())
    check("a web page is refused", api("/look", source="http://127.0.0.1:8767/")[0] == 400)
    check("an upload", get("http://localhost:8765/api/library/upload?name=Sent.mp4&look=%7B%7D", video.read_bytes())[0] == 200); until("the upload is encoded", lambda: "Sent" in films())
    shutil.copy(Path(__file__).with_name("sample.vav"), home / "It's, a: film.vav")
    api("/add", source=str(home / "It's, a: film.vav"), name="Vav", look={"w": 320, "h": 240}); until("a .vav film", lambda: "Vav" in films())
    s = films()["Vav"]["stats"]; check("with all its pictures and its sound", (s["w"], s["h"], s["sound"]) == (320, 160, True) and abs(s["seconds"] - 6) < 0.2)
    bad = bytearray((home / "It's, a: film.vav").read_bytes()); bad[len(bad) // 2] ^= 1; (home / "bad.vav").write_bytes(bad)
    api("/add", source=str(home / "bad.vav"), name="Bad", look={}); until("a damaged .vav film is refused", lambda: any(w["name"] == "Bad" and "damaged" in w["problem"] for w in api()[1]["waiting"]))
    api("/remove", id=next(w["id"] for w in api()[1]["waiting"])); api("/remove", id=films()["Vav"]["id"])
    shutil.copy(video, watched / "Found.mp4"); os.utime(watched / "Found.mp4", (time.time() - 60,) * 2)
    api("/folder", source=str(watched), look={}); until("a watched folder", lambda: "Found" in films())
    api("/remove", id=films()["Found"]["id"]); time.sleep(12)
    check("a deleted film stays deleted, and its original is left alone", "Found" not in films() and (watched / "Found.mp4").exists())
    for n in range(3): shutil.copy(video, watched / f"Later{n}.mp4"); os.utime(watched / f"Later{n}.mp4", (time.time() - 60,) * 2)
    until("new films in the folder are queued", lambda: sum(w["name"].startswith("Later") for w in api()[1]["waiting"]) == 3, 15)
    p.terminate(); p.wait(); p = start(); time.sleep(1)
    until("films from the folder survive closing the app", lambda: {"Later0", "Later1", "Later2"} <= set(films())); time.sleep(11)
    check("and each is made once", len(api()[1]["films"]) == 6 and not api()[1]["waiting"])
    for n in range(3): api("/remove", id=films()[f"Later{n}"]["id"])
    check("bad settings are refused", api("/add", source=str(video), look={"w": 5})[0] == 400)

    # ---- music and SD cards ----
    album = home / "album"; album.mkdir()
    for n, more in ((1, ["-ar", "44100", "-c:a", "pcm_s16le"]), (2, ["-ar", "96000", "-c:a", "pcm_s24le"])):
        subprocess.run(["ffmpeg", "-v", "error", "-i", str(video), "-vn", "-t", "8", "-ac", "2", *more, "-metadata", f"title=Song: {n}", "-metadata", "artist=A/B", "-metadata", "album=C?", "-metadata", f"track={n}", str(album / f"{n}.wav")], check=True)
    subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=900x900", "-frames:v", "1", str(album / "cover.png")], check=True)
    songs = lambda: {s["folder"] + "/" + s["file"]: s for s in api()[1]["songs"]}
    api("/music", source=str(album), music={"kind": "lossless", "kbps": 256}); until("a folder of music", lambda: len(songs()) == 2)
    one, two = songs()["A B/C/01 Song 1.flac"], songs()["A B/C/02 Song 2.flac"]
    sound = lambda f: subprocess.run(["ffmpeg", "-v", "error", "-i", str(f), "-map", "0:a", "-c:a", "pcm_s16le", "-f", "md5", "-"], capture_output=True).stdout
    (home / "back.flac").write_bytes(get(f"http://localhost:8765/api/library/save/{one['id']}")[1])
    check("lossless music is the same, sample for sample", one["done"]["exact"] and not two["done"]["exact"] and sound(home / "back.flac") == sound(album / "1.wav"))
    looks = subprocess.run(["ffprobe", "-v", "error", "-show_entries", "stream=codec_name,width,sample_rate,sample_fmt", "-of", "csv=p=0", str(home / "back.flac")], capture_output=True, text=True).stdout
    check("its cover is there, made small", "mjpeg,240" in looks and "flac,s16,44100" in looks)
    api("/music", source=str(album / "1.wav"), music={"kind": "small", "kbps": 192}); api("/music", source=str(album / "1.wav"), music={"kind": "sound", "kbps": 256}); until("an MP3 and an interface sound", lambda: {s["done"]["kind"] for s in songs().values()} == {"flac", "mp3"} and len(songs()) == 4)
    api("/music", source=str(album / "2.wav"), music={"kind": "small", "kbps": 0}); until("a variable MP3", lambda: len(songs()) == 5)
    check("an interface sound fits LCD Wizard's limit", next(s for s in songs().values() if s["folder"] == "Interface sounds")["done"]["bytes"] <= 262144)
    check("a page is not music", api("/music", source="http://127.0.0.1:8767/")[0] == 400)
    odd = home / "odd"; odd.mkdir(); (odd / "cover.jpg").touch()
    ff("-f", "lavfi", "-i", "anullsrc=d=20", "-f", "lavfi", "-i", "anoisesrc=d=20:a=0.5", "-filter_complex", "[0][1]concat=n=2:v=0:a=1", "-c:a", "aac", odd / "No length.aac")
    ff("-f", "lavfi", "-i", "sine=440:d=8:r=48000", "-c:a", "libopus", "-metadata", "title=Tagged", "-metadata", "artist=Me", odd / "t.opus")
    api("/music", source=str(odd), music={"kind": "small", "kbps": 128}); until("a file without a length, and an empty cover beside it", lambda: {"music/No length.mp3", "Me/Tagged.mp3"} <= {("music/" if not s["folder"] else s["folder"] + "/") + s["file"] for s in songs().values()})
    check("its real length is found", abs(next(s for s in songs().values() if s["file"] == "No length.mp3")["done"]["seconds"] - 40) < 0.5)
    (home / "tag.mp3").write_bytes(get(f"http://localhost:8765/api/library/save/{songs()['Me/Tagged.mp3']['id']}")[1])
    tags = lambda f: json.loads(subprocess.run(["ffprobe", "-v", "error", "-show_entries", "format_tags", "-of", "json", str(f)], capture_output=True).stdout)["format"].get("tags", {})
    check("Opus titles and artists are kept", (tags(home / "tag.mp3").get("title"), tags(home / "tag.mp3").get("artist")) == ("Tagged", "Me"))
    ff("-i", video, "-vn", "-t", "8", "-c:a", "aac", video.parent / "linked_song.m4a") if len(sys.argv) < 2 else None
    if len(sys.argv) < 2: api("/music", source="http://127.0.0.1:8767/linked_song.m4a", music={"kind": "small", "kbps": 128}); until("a song from a link", lambda: "/linked song.mp3" in songs())

    # ---- the command line never ruins a file ----
    cli = lambda *a: subprocess.run([app, *map(str, a)], capture_output=True).returncode; mine = home / "mine"; mine.mkdir()
    shutil.copy(video, mine / "f.mp4"); shutil.copy(home / "tag.mp3", mine / "s.mp3"); (mine / "bad.mp4").write_bytes(b"no"); (mine / "old.lvv").write_bytes(b"old"); before = {f.name: f.read_bytes() for f in mine.iterdir()}
    check("an original is never written over", all(cli(*a) != 0 for a in (("audio", mine / "s.mp3", "-o", mine / "s.mp3", "--kbps", 128), ("film", mine / "f.mp4", "-o", mine / "f.mp4"), ("audio", mine / "s.mp3", "-o", mine / "s.flac"), ("film", mine / "bad.mp4", "-o", mine / "old.lvv"))) and {f.name: f.read_bytes() for f in mine.iterdir()} == before)
    check("and good runs are saved", cli("audio", album / "1.wav", "-o", mine / "new.mp3") == 0 and cli("film", mine / "f.mp4", "-o", mine / "old.lvv", "--size", "64x64") == 0 and (mine / "old.lvv").stat().st_size > 9999 and {f.name for f in mine.iterdir()} == {*before, "new.mp3"})
    disk = home / "card"; disk.mkdir(); api("/copy", ids=[one["id"], two["id"], films()["First"]["id"]], source=str(disk))
    until("films and music are copied to a card", lambda: (disk / "films/First.lvv").exists() and (disk / "music/A B/C/02 Song 2.flac").exists())
    check("the film on the card is whole, with its index", (disk / "films/First.lvv").read_bytes() == get(f"http://localhost:8765/api/library/save/{films()['First']['id']}")[1])
    check("a card that is not there is refused", api("/copy", ids=[one["id"]], source=str(home / "nowhere"))[0] == 400 and api("/copy", ids=[one["id"]], source="card")[0] == 400)
    api("/remove", ids=[s["id"] for s in songs().values()]); check("songs are deleted, their originals are not", not songs() and (album / "1.wav").exists())

    code = json.loads((home / "esp32_media_encoder/library/library.json").read_text())["code"]; lan = "http://127.0.0.1:8766"; one = films()["First"]["id"]
    until("boards can connect", lambda: not closed())
    check("a board needs its code", get(f"{lan}/films")[0] == 403 and get(f"{lan}/films?code=0000000000000000")[0] == 403)
    slow = [socket.create_connection(("127.0.0.1", 8766)) for _ in range(32)]
    for _ in range(4):
        for c in slow:
            try: c.send(b"a")
            except OSError: pass
        time.sleep(2)
    check("slow visitors cannot keep boards out", get(f"{lan}/films?code={code}&w=240&h=320")[0] == 200); [c.close() for c in slow]
    check("the list fits the panel", get(f"{lan}/films?code={code}&w=172&h=320")[1].count(b"\n") == 1)
    check("nothing else is on the network", all(get(f"{lan}{u}?code={code}")[0] == 404 for u in ("/", "/api/library", f"/api/library/save/{one}", f"/save/{one}", "/api/start", "/stream/..%2flibrary", "/stream/library.json")))
    check("other web pages cannot use the encoder", get("http://localhost:8765/api/library", Origin="http://evil.example")[0] == 400 and get("http://localhost:8765/api/library", Host="evil.example")[0] == 400)
    a, b = get(f"{lan}/stream/{one}?code={code}&ms=0")[1], get(f"{lan}/stream/{one}?code={code}&ms=7000")[1]
    check("skipping starts at a full picture, further on", a[:4] == b[:4] == b"LVV1" and 0 < len(b) < len(a))
    place = 12000  # needs a film of 30 seconds or more
    get(f"{lan}/board?code={code}&id=abc123&film={one}&state=paused&ms={place}"); p.terminate(); p.wait(); p = start(); time.sleep(1)
    check("the place in the film is remembered after a restart", films()["First"]["resume_ms"] == place)
    check("passwords and the code are private to you", os.stat(home / "esp32_media_encoder/library/library.json").st_mode & 0o077 == 0)
finally:
    p.terminate(); shutil.rmtree(home, ignore_errors=True)
