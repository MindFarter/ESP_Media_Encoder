#!/usr/bin/env python3
"""Plays films to the VideoTestUI board over your Wi-Fi. Run it, and leave the window open:

    python3 start_streaming.py

It puts one test film in your film Library, then opens ESP32_Media_Encoder. Add your own films on its Films tab."""
import os, socket, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "stream"))
import library

def in_use(port):
    with socket.socket() as s:
        s.settimeout(1)
        return s.connect_ex(("127.0.0.1", port)) == 0

have = any(f.get("id") == library.FILM["id"] for f in library.read().get("films", []))
if in_use(8565):
    if have:
        print("ESP32_Media_Encoder is already open, and the test film is in it. You are ready.\nNow tap Stream on the board.")
    else:
        print("ESP32_Media_Encoder is already open. Close it, then run this again, so the test film can be added.")
    sys.exit()
library.code()
if not have:
    library.add_film(HERE / "stream")
    print("The test film is in your Library.")
program = HERE / "stream" / "esp32-media-encoder"
program.chmod(0o755)
print("Leave this window open. Now tap Stream on the board.\n")
os.execv(program, [str(program), "serve"])
