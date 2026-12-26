"""Watch a recording in theatre mode, by hand.

    python scripts/theatre.py 03a_o5                      (60 frames a second, as recorded)
    python scripts/theatre.py 03a_o5 --hz 120 --smooth    (120 frames a second, motion smoothing on)
    python scripts/theatre.py 03a_live8 --exe H2C_theatre01_test.exe --window
    python scripts/theatre.py recent                      (the newest recent film; recent 2 the one before, ...)
    python scripts/theatre.py --list                      (the recent films, newest first)

The replay runs under the fixed step at real speed (the Frame Limit is the rate). The game signs in by itself
(Start, A, A) - leave the controller alone; the mission starts about 30 seconds in. Keys, with the game window in front:
    Space pause / resume     [ ]  slower / faster     Backspace  normal speed
    F  free camera (WASD fly, Q/E down/up, mouse look, Shift faster, Ctrl slower)
    Right / Left  30 s forward / back     Home  the start
The player's profile and saved games are kept aside while it runs and put back when the game closes.
"""
import argparse
import glob
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import autotest  # noqa: E402
import determinism  # noqa: E402
import recenv  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("recording", nargs="?", help="a name in launcher/recordings (03a_o5), a path, or recent [N]")
    ap.add_argument("which", nargs="?", type=int, default=1, help="(with recent) 1 the newest, 2 the one before ...")
    ap.add_argument("--list", action="store_true", help="list the recent films")
    ap.add_argument("--exe", default="H2C_films04_test.exe")
    ap.add_argument("--hz", type=int, default=60, help="frames a second (60 default; 120, 144 ...)")
    ap.add_argument("--smooth", action="store_true", help="motion smoothing on (the camera smoothed too)")
    ap.add_argument("--window", action="store_true", help="a 1280x720 window instead of the game's display setting")
    ap.add_argument("--set", action="append", default=[], metavar="K=V", help="another setting, e.g. H2N_SEEK_START=4000")
    args = ap.parse_args()
    recent = os.path.join(autotest.LAUNCHER, "recordings", "recent")
    films = sorted(glob.glob(os.path.join(recent, "*.rec")), reverse=True)     # (named by when they began)
    if args.list or not args.recording:
        print("recent films in %s:" % recent if films else "no recent films yet in %s" % recent)
        for k, f in enumerate(films):
            print("  %2d  %s  (%.1f MB)" % (k + 1, os.path.basename(f), os.path.getsize(f) / 1e6))
        return
    if args.recording == "recent":
        if not 1 <= args.which <= len(films):
            sys.exit("no recent film %d (there are %d: theatre.py --list)" % (args.which, len(films)))
        args.recording = films[args.which - 1]

    running = autotest.game_running()
    if running:
        sys.exit("the game is already running (%s): close it first" % ", ".join(running))
    path, fields, env, _ = determinism.recording(args.recording)
    if fields.get("ticks") != "1":
        print("note: %s is a version-1 recording (no per-tick states): seeking needs version 2" % os.path.basename(path))
    hz = args.hz
    env.update({
        "H2N_FIXEDSTEP": "1", "H2N_HZ": str(hz), "H2N_UNLOCK": "1", "H2N_FPSLIMIT": str(hz), "H2N_FPS": "0",
        "H2N_VSYNC": "on" if hz <= 60 else "off",
        "H2N_INTERP": "1" if args.smooth else "0", "H2N_IP_CAMERA": "1" if args.smooth else "0",
        "H2N_SKIPINTRO": "1", "H2N_SKIPATTRACT": "1", "H2N_TEXSTREAM": "1", "H2N_TEXTHREAD": "0",
        "H2N_SECONDS": "0", "H2N_STOPFRAME": "0",
        "H2N_KEYS": autotest.menu_keys(hz),
    })
    if args.window:
        env.update({"H2N_DISPLAY": "windowed", "H2N_WINDOW_SIZE": "1280x720"})
    for kv in args.set:
        k, _, v = kv.partition("=")
        env[k] = v
    for f in glob.glob(os.path.join(autotest.LAUNCHER, "h2classic", "N", "cache0*.map")):   # (each replay from no map copies, as recorded)
        os.remove(f)
    run_env = dict(os.environ)
    run_env.update(env)
    print("theatre: %s at %d frames a second%s, %s" % (os.path.basename(path), hz, ", smoothing on" if args.smooth else "", args.exe))
    print("  leave the controller alone until the mission starts (about 30 s): the game signs in by itself")
    with recenv.UserFilesKept():
        print("  " + recenv.restore_for(path))
        subprocess.run([os.path.join(autotest.LAUNCHER, args.exe)], cwd=autotest.LAUNCHER, env=run_env)
    print("theatre: done; your profile and saved games are back")


if __name__ == "__main__":
    main()
