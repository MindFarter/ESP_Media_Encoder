# Puts your film Library's code in the firmware, so your computer lets the board stream from it.
# If there is no Library yet, one is started, so it does not matter which you do first.
import sys
Import("env")
sys.path.insert(0, env.subst("$PROJECT_DIR/stream"))
import library
try:
    code = library.code()
    print("VideoTestUI: this board will be let in to the film Library on this computer.")
except (OSError, ValueError) as e:
    code = ""
    print("VideoTestUI: the film Library could not be read, so streaming will not work:", e)
env.Append(CPPDEFINES=[("LIBRARY_CODE", env.StringifyMacro(code)), ("VIDEOTESTUI", 1)])
