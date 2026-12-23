"""A recording's environment: the files of the game's own that change what a replay does, kept with the recording.

Its settings (settings.ini: the field of view, the keyboard and mouse, the draw distance ...) are kept too: a value a
replay's run sets itself (the window, the frame pacing - autotest's) still wins over the file, as for any run.

The main menu copies into the cache partition the campaign map it guesses comes next - the one after the signed-in
profile's last level - so a replay made after the profile had changed (a replay saves it too) loaded its level on
another frame than the recording had. The profiles, the preferences and the saved games are therefore kept with a
recording (recordings\\<name>.env\\, made by record.cmd) and put back before each of its replays; the player's own are
kept aside and put back afterwards.

    python scripts/recenv.py --save cairo_station_easy        (keep the files as they are now with that recording)
    python scripts/recenv.py --restore-user                   (put the player's own files back after a run that broke off)
"""
import argparse
import os
import shutil
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
LAUNCHER = os.path.join(ROOT, "launcher")
GAME = os.path.join(LAUNCHER, "h2classic")
RECORDINGS = os.path.join(LAUNCHER, "recordings")
USER_KEPT = os.path.join(LAUNCHER, "autotest", "user_files.kept")

# (relative to h2classic) what a recording's environment is made of
PARTS = ("settings.ini", "U", os.path.join("Z", "preferences.dat"), os.path.join("N", "savegame0.bin"), os.path.join("N", "savegame1.bin"), os.path.join("N", "sgf"))


# (kept from before they were part of it: a recording's kept files without them leave the player's as they are)
KEEP_IF_ABSENT = ("settings.ini",)


def recording_path(name):
    if os.path.exists(name):
        return os.path.abspath(name)
    return os.path.join(RECORDINGS, name if name.endswith(".rec") else name + ".rec")


def env_dir(recording):
    """recordings\\<name>.env for a recording's name or path"""
    path = recording_path(recording)
    return os.path.splitext(path)[0] + ".env"


def _remove(path):
    if os.path.isdir(path):
        shutil.rmtree(path)
    elif os.path.exists(path):
        os.remove(path)


def _copy(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.isdir(src):
        shutil.copytree(src, dst)
    else:
        shutil.copy2(src, dst)


def save(dst):
    """the game's files now -> dst (made anew)"""
    _remove(dst)
    os.makedirs(dst)
    for part in PARTS:
        src = os.path.join(GAME, part)
        if os.path.exists(src):
            _copy(src, os.path.join(dst, part))


def put_back(src):
    """dst's files -> the game's (each part replaced whole; a part src has not is removed: it was not there)"""
    for part in PARTS:
        target = os.path.join(GAME, part)
        kept = os.path.join(src, part)
        if part in KEEP_IF_ABSENT and not os.path.exists(kept):
            continue
        _remove(target)
        if os.path.exists(kept):
            _copy(kept, target)


def restore_for(recording):
    """before a replay: the recording's environment put in place. Returns what was done, for the log."""
    env = env_dir(recording)
    if not os.path.isdir(env):
        if os.path.isdir(USER_KEPT):           # (each run from the same ones: those of when the runs began - a run saves the profile)
            put_back(USER_KEPT)
            return "no kept environment (%s): the profile and saved games of when these runs began" % os.path.basename(env)
        return "no kept environment (%s): the profile and saved games as they are now" % os.path.basename(env)
    put_back(env)
    return "environment put back from %s" % os.path.basename(env)


class UserFilesKept:
    """with UserFilesKept(): ...  the player's own files kept aside and put back however the block ends"""

    def __enter__(self):
        if os.path.exists(USER_KEPT):
            sys.exit("%s is still there from a run that broke off: put the player's files back first "
                     "(python scripts/recenv.py --restore-user)" % USER_KEPT)
        save(USER_KEPT)
        return self

    def __exit__(self, *exc):
        put_back(USER_KEPT)
        shutil.rmtree(USER_KEPT)
        return False


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--save", metavar="RECORDING", help="keep the game's files as they are now as that recording's environment")
    ap.add_argument("--restore-user", action="store_true", help="put back the player's own files kept by a run that broke off")
    args = ap.parse_args()
    if args.save:
        dst = env_dir(args.save)
        save(dst)
        print("kept in %s" % dst)
    elif args.restore_user:
        if not os.path.exists(USER_KEPT):
            sys.exit("nothing kept (%s)" % USER_KEPT)
        put_back(USER_KEPT)
        shutil.rmtree(USER_KEPT)
        print("the player's files are back")
    else:
        ap.print_help()


if __name__ == "__main__":
    main()
