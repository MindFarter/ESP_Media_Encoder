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

OLDER = ("d3ce58d6a064", "f0c43e77974f", "e88a4cd37d18")  # the same test film as earlier versions made it

def add_film(film, here):
    """Adds the test film once. If you delete it, it stays deleted."""
    done = folder() / "test_film.txt"
    if done.is_file() and done.read_text() == film["id"]:
        return
    d = read()
    films = [f for f in d.get("films", []) if f.get("id") not in OLDER]
    if not any(f.get("id") == film["id"] for f in films):
        folder().mkdir(parents=True, exist_ok=True)
        for kind in ("lvv", "jpg"):
            shutil.copyfile(here / f"film.{kind}", folder() / f"{film['id']}.{kind}")
        films.append(film)
    code()
    write({**read(), "films": films})
    done.write_text(film["id"])
    for old in OLDER:
        for kind in ("lvv", "jpg"):
            (folder() / f"{old}.{kind}").unlink(missing_ok=True)
