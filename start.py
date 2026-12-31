#!/usr/bin/env python3
"""Opens ESP32_Media_Encoder in your browser, and lets your boards play films from it.

    python3 start.py

Leave the window open. To stop, press Ctrl+C in it."""
import json, os, platform, shutil, socket, subprocess, sys, webbrowser
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "VideoTestUI"))
sys.dont_write_bytecode = True
import library

PAGE = "http://localhost:8565"
with socket.socket() as s:
    s.settimeout(1)
    already = s.connect_ex(("127.0.0.1", 8565)) == 0
if already:
    print(f"It is already running. Its page is {PAGE}")
    webbrowser.open(PAGE)
    sys.exit()

# The one-minute test film goes in the Library the first time.
film = json.loads((HERE / "server/film.json").read_text())
library.add_film(film, HERE / "server")

ready = HERE / "server/esp32-media-encoder"
built = HERE / "target/release" / ("esp32-media-encoder.exe" if os.name == "nt" else "esp32-media-encoder")
if built.is_file():
    program = built
elif platform.system() == "Linux" and platform.machine() == "x86_64":
    program = ready
    ready.chmod(0o755)
elif shutil.which("cargo"):
    print("Building it for this computer. The first time takes a few minutes.")
    subprocess.run(["cargo", "build", "--release"], cwd=HERE, check=True)
    program = built
else:
    sys.exit("On this computer it has to be built first. Install Rust from https://rustup.rs, then run this again.")
print("Leave this window open. To stop, press Ctrl+C.\n")
try:
    sys.exit(subprocess.call([str(program), "serve"]))
except KeyboardInterrupt:
    print("\nStopped.")
