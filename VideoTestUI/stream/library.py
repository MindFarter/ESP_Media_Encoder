"""The film Library on this computer: its code, which lets your board in, and the test film."""
import json, os, re, secrets, shutil
from pathlib import Path

def folder():
    home = Path(os.environ.get("XDG_DATA_HOME") or os.environ.get("APPDATA") or Path.home() / ".local/share")
    new, old = home / "esp32_media_encoder", home / "esp_video_encoder"
    # The encoder moves the folder of its earlier name by itself. Until it has, that is the one in use.
    return (old if old.is_dir() and not new.is_dir() else new) / "library"

def read():
    try:
        d = json.loads((folder() / "library.json").read_text())
        return d if isinstance(d, dict) else {}
    except FileNotFoundError:
        return {}

def write(d):
    folder().mkdir(parents=True, exist_ok=True)
    new = folder() / "library.json.new"
    new.write_text(json.dumps(d, indent=2))
    new.chmod(0o600)
    new.replace(folder() / "library.json")

def code():
    d = read()
    if not re.fullmatch(r"[0-9a-f]{16}", str(d.get("code", ""))):
        d["code"] = secrets.token_hex(8)
        write(d)
    return d["code"]

FILM = json.loads((Path(__file__).parent / "film.json").read_text())

def add_film(here):
    d = read()
    folder().mkdir(parents=True, exist_ok=True)
    for kind in ("lvv", "jpg"):
        shutil.copyfile(here / f"film.{kind}", folder() / f"{FILM['id']}.{kind}")
    d["films"] = [f for f in d.get("films", []) if f.get("id") != FILM["id"]] + [FILM]
    write(d)
