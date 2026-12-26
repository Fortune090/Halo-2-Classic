"""A/B autotest for H2Classic: the same scripted, fixed-step run twice (A, then B with other settings), then the
pictures compared frame by frame and the frame times compared over the same frames.

    python scripts/autotest.py --name vcache --b H2N_VCACHE=0
    python scripts/autotest.py --name same                      (A against itself: how repeatable a run is)
    python scripts/autotest.py --name x --exe H2C_new.exe --b-exe H2C_old.exe

The route: skip the intros, sign in (Start, A on the profile, A on "Don't Sign In"), start 03b Metropolis on Easy
(H2N_AUTOSTART), watch the opening cutscene (it cannot be skipped), then walk down the bridge from level tick 2350 (the cutscene is ticks 0-2020).
Everything in the level is keyed to its own ticks (H2N_SHOT_TICKS, name@tN, H2N_STOPTICK), so loading times do not matter.
Results go to launcher/autotest/<name>/: A/ and B/ (screenshots, log, frame times), diffs/ (where they differ),
sheet.png (A over B for the frames that differ most) and report.txt.

Never runs while a game process is up; h2classic/settings.ini is backed up first and put back afterwards.
"""
import argparse
import csv
import glob
import os
import shutil
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import autotest_img as img  # noqa: E402
import recenv  # noqa: E402

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
LAUNCHER = os.path.join(ROOT, "launcher")
ROUTE = "start@f900,a@f1300,a@f1700,forward@t2350*1900"   # menus by frame; the level by its own ticks (30 a second; gameplay from tick 2021)
MENU_KEYS = "start@f900,a@f1300,a@f1700"                  # signing in at the main menu (what a replay needs before its level)
CUTSCENE_END = 2021           # level ticks before this are the opening cutscene (the game restarts its tick there)
GAMEPLAY_FROM = 2350          # the walk starts here; between the two the player stands at the tank

BASE_ENV = {
    "H2N_DISPLAY": "windowed", "H2N_WINDOW_SIZE": "1280x720",
    "H2N_FIXEDSTEP": "1", "H2N_HZ": "60", "H2N_VSYNC": "on", "H2N_UNLOCK": "1", "H2N_FPSLIMIT": "0", "H2N_FPS": "0",
    "H2N_SKIPINTRO": "1", "H2N_SKIPATTRACT": "1",
    "H2N_AUTOSTART": "03b_newmombasa", "H2N_AUTODIFF": "0", "H2N_AUTOSEED": "1",
    "H2N_SECONDS": "900", "H2N_TEXSTREAM": "1", "H2N_TEXTHREAD": "0",
}


def recording_minutes(path, hz):
    """a recording's length: its end entry's level tick (30 a second), or (cut short) a guess from its size"""
    size = os.path.getsize(path)
    with open(path, "rb") as f:
        if size > 5:
            f.seek(size - 5)
            tail = f.read(5)
            if tail[:1] == b"E":
                return int.from_bytes(tail[1:], "little") / 1800.0
    return size / 39.0 / hz / 60.0                                               # (version 1: ~39 bytes a frame)


def menu_keys(hz=60):
    """the sign-in presses at the same game time whatever the rate (record.cmd scales them the same way)"""
    return ",".join("%s@f%d" % (k, f * hz // 60) for k, f in (("start", 900), ("a", 1300), ("a", 1700)))


def game_running():
    out = subprocess.run(["tasklist", "/fo", "csv", "/nh"], capture_output=True, text=True).stdout.lower()
    names = [line.split(",")[0].strip('"') for line in out.splitlines() if line]
    return [n for n in names if n.startswith(("h2c", "halo2", "h2classic"))]


def parse_env(pairs):
    env = {}
    for p in pairs or []:
        k, _, v = p.partition("=")
        env[k.strip()] = v
    return env


PREP_LOCK = threading.Lock()   # (determinism.py --parallel: one run at a time puts the recording's files in place)


def run_once(exe, out_dir, extra, args, home=None, prepare=None, restore=True):
    """one run of the game; home: the folder it runs in (its log, its h2classic drives - another for a run alongside
    this folder's, determinism.py --parallel); prepare(home): called once the recording's files are in place here;
    restore=False: they are already (--parallel puts them in place once: a run alongside holds them open)"""
    home = home or LAUNCHER
    with PREP_LOCK:
        for f in glob.glob(os.path.join(home, "h2classic_frame_*.bmp")) + glob.glob(os.path.join(home, "h2classic_tick_*.bmp")):
            os.remove(f)
        os.makedirs(out_dir, exist_ok=True)
        if args.replay and not args.keep_cache:   # the game's cache partition copies (rebuilt by the game): each run starts from none, the way a recording does
            for f in glob.glob(os.path.join(home, "h2classic", "N", "cache0*.map")):
                os.remove(f)
        if args.replay and restore:                # the profile and saved games as they were when it was recorded (recenv.py)
            print("  " + recenv.restore_for(args.replay))
        if prepare:
            prepare(home)
    env = dict(os.environ)
    env.update(BASE_ENV)
    env.update({"H2N_KEYS": args.keys, "H2N_STOPTICK": str(args.stop), "H2N_STOPFRAME": "40000", "H2N_SHOT_TICKS": str(args.shot_every),
                "H2N_FRAMETIMES": os.path.join(out_dir, "frametimes.csv")})
    env.update(extra)
    started = time.time()
    p = subprocess.Popen([os.path.join(LAUNCHER, exe)], cwd=home, env=env)
    try:
        p.wait(timeout=args.timeout)
    except subprocess.TimeoutExpired:
        p.kill()
        try:
            p.wait(timeout=60)      # (gone before the next run clears the cache partition: it holds those files open)
        except subprocess.TimeoutExpired:
            pass
        print("  timed out; stopped it")
    for f in glob.glob(os.path.join(home, "h2classic_tick_*.bmp")):
        shutil.move(f, os.path.join(out_dir, os.path.basename(f)))
    shutil.copy(os.path.join(home, "h2classic_log.txt"), os.path.join(out_dir, "log.txt"))
    return time.time() - started


def frame_times(path, skip):
    rows = {}
    if not os.path.exists(path):
        return rows
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            n = int(r["tick"])
            if n < 0 or n in skip:
                continue
            rows.setdefault(n, []).append((float(r["total_ms"]), float(r["draw_ms"])))
    return rows


def pct(values, q):
    if not values:
        return 0.0
    v = sorted(values)
    return v[min(len(v) - 1, int(q * (len(v) - 1) + 0.5))]


def time_summary(rows, lo, hi):
    t = [x[0] for n in rows if lo <= n < hi for x in rows[n]]
    d = [x[1] for n in rows if lo <= n < hi for x in rows[n]]
    if not t:
        return None
    return {"frames": len(t), "mean": sum(t) / len(t), "p50": pct(t, .5), "p95": pct(t, .95), "p99": pct(t, .99),
            "max": max(t), "draw": sum(d) / len(d), "over16": sum(1 for x in t if x > 16.7), "over33": sum(1 for x in t if x > 33.3)}


def log_facts(path):
    facts = []
    if not os.path.exists(path):
        return ["(no log)"]
    with open(path, errors="replace") as f:
        for line in f:
            if any(k in line for k in ("autotest: starting", "stopping", "replay:", "recording:", "level is running", "fixed step:", "*** ", "no frame presented", "error")):
                facts.append(line.strip()[:200])
    return facts


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", required=True)
    ap.add_argument("--exe", default="H2C_autotest.exe")
    ap.add_argument("--b-exe", default=None, help="B's exe (default: the same as A)")
    ap.add_argument("--a", nargs="*", default=[], help="A's settings, NAME=value")
    ap.add_argument("--b", nargs="*", default=[], help="B's settings, NAME=value")
    ap.add_argument("--keys", default=None, help="scripted presses (default: the bridge route; with --replay only the menu's)")
    ap.add_argument("--stop", type=int, default=None, help="the level tick to stop at (default 4250; with --replay the recording's end)")
    ap.add_argument("--shot-every", type=int, default=None, help="a picture every this many level ticks (default 150; with --replay 1800, a minute)")
    ap.add_argument("--keep-cache", action="store_true", help="with --replay: leave the cache partition's map copies (h2classic\\N\\cache0*.map) as they are; by default they are cleared before each run")
    ap.add_argument("--replay", default=None, help="a recording (record.cmd; a name in launcher\\recordings or a path): both runs play it back")
    ap.add_argument("--threshold", type=float, default=3.0, help="percent of pixels that may differ before a frame counts as different (A against itself: up to ~2.5%%, the gun's sway and particles)")
    ap.add_argument("--timeout", type=int, default=600)
    ap.add_argument("--compare-only", action="store_true", help="compare runs already in the folder")
    ap.add_argument("--only-a", action="store_true", help="run A alone (to look at a route)")
    args = ap.parse_args()
    replay_env = {}
    if args.replay:
        path = args.replay
        if not os.path.exists(path):
            path = os.path.join(LAUNCHER, "recordings", args.replay if args.replay.endswith(".rec") else args.replay + ".rec")
        path = os.path.abspath(path)
        with open(path, "rb") as f:
            head = f.readline().decode("latin-1").split()
        if head[:1] != ["H2REC"] or head[1:2] not in (["1"], ["2"]):
            sys.exit("%s is not a recording" % path)
        fields = dict(x.split("=", 1) for x in head[2:] if "=" in x)
        replay_env = {"H2N_REPLAY": path, "H2N_AUTOSTART": fields.get("map", "03b_newmombasa"), "H2N_AUTODIFF": fields.get("diff", "0"),
                      "H2N_AUTOSEED": fields.get("seed", "1"), "H2N_INTERP": fields.get("interp", "1"),          # (smoothing as it was recorded: it changes what the game does)
                      "H2N_HZ": fields.get("hz", "60") if fields.get("hz", "60").isdigit() else "60",   # (the rate it was recorded at: a frame is 1/hz s of game time)
                      "H2N_SECONDS": "0", "H2N_STOPFRAME": "0"}                    # (it stops itself at the recording's end)
        minutes = recording_minutes(path, 60.0)
        args.timeout = max(args.timeout, int(minutes * 60 * 1.3) + 600)
        print("replay: %s (%s, about %.1f minutes)" % (path, " ".join(head[2:]), minutes))
    if args.keys is None:
        args.keys = menu_keys(int(replay_env.get("H2N_HZ", "60"))) if args.replay else ROUTE
    if args.stop is None:
        args.stop = 0 if args.replay else 4250
    if args.shot_every is None:
        args.shot_every = 1800 if args.replay else 150

    out = os.path.join(LAUNCHER, "autotest", args.name)
    dirs = {"A": os.path.join(out, "A"), "B": os.path.join(out, "B")}
    if not args.compare_only:
        running = game_running()
        if running:
            sys.exit("a game process is already running (%s): not starting another" % ", ".join(running))
        settings = os.path.join(LAUNCHER, "h2classic", "settings.ini")
        backup = os.path.join(LAUNCHER, "autotest", "settings.ini.bak")
        os.makedirs(os.path.dirname(backup), exist_ok=True)
        shutil.copy(settings, backup)
        kept = recenv.UserFilesKept() if args.replay else None
        if kept:
            kept.__enter__()
        try:
            if os.path.exists(out):
                shutil.rmtree(out)
            for which, exe, extra in (("A", args.exe, dict(replay_env, **parse_env(args.a))), ("B", args.b_exe or args.exe, dict(replay_env, **parse_env(args.b))))[:1 if args.only_a else 2]:
                print("run %s: %s %s" % (which, exe, " ".join("%s=%s" % kv for kv in extra.items())))
                took = run_once(exe, dirs[which], extra, args)
                print("  %.0f s" % took)
        finally:
            shutil.copy(backup, settings)
            if kept:
                kept.__exit__(None, None, None)
        if args.only_a:
            return

    report = []
    say = lambda s="": (print(s), report.append(s))  # noqa: E731
    say("autotest %s: A %s %s | B %s %s" % (args.name, args.exe, " ".join(args.a), args.b_exe or args.exe, " ".join(args.b)))

    # pictures
    shots = sorted(set(os.path.basename(f) for f in glob.glob(os.path.join(dirs["A"], "*.bmp")))
                   & set(os.path.basename(f) for f in glob.glob(os.path.join(dirs["B"], "*.bmp"))))
    diffs_dir = os.path.join(out, "diffs")
    os.makedirs(diffs_dir, exist_ok=True)
    results = []
    for name in shots:
        a = img.read_bmp(os.path.join(dirs["A"], name))
        b = img.read_bmp(os.path.join(dirs["B"], name))
        r = img.compare(a, b)
        frame = int(name[-9:-4])
        results.append((frame, r))
        if r["differing_pct"] > args.threshold:
            w, h, d = r["diff"]
            img.write_png(os.path.join(diffs_dir, "diff_%05u.png" % frame), w, h, d)
    differing = [(f, r) for f, r in results if r["differing_pct"] > args.threshold]
    say("")
    say("pictures: %d frames compared, %d identical, %d differ by more than %.1f%% of pixels"
        % (len(results), sum(1 for _, r in results if r["identical"]), len(differing), args.threshold))
    for f, r in results:
        mark = "  <-- differs" if r["differing_pct"] > args.threshold else ""
        say("  tick %5u: %6.2f%% of pixels differ (largest %3d, mean %.2f)%s" % (f, r["differing_pct"], r["largest"], r["mean"], mark))
    worst = sorted(differing, key=lambda fr: -fr[1]["differing_pct"])[:5]
    if worst:
        paths = []
        for f, _ in sorted(worst):
            paths += [os.path.join(dirs["A"], "h2classic_tick_%05u.bmp" % f), os.path.join(dirs["B"], "h2classic_tick_%05u.bmp" % f)]
        img.contact_sheet(paths, os.path.join(out, "sheet.png"), k=4, cols=2)
        say("  sheet.png: A (left) and B (right) for frames %s" % ", ".join(str(f) for f, _ in sorted(worst)))

    # frame times
    skip = set()
    for f, _ in results:
        skip.add(f)
    say("")
    say("frame times (ms, by level tick; ticks with a screenshot left out):")
    groups = (("all", 0, 10 ** 9),) if args.replay else (("walking", GAMEPLAY_FROM, args.stop + 1), ("standing", CUTSCENE_END, GAMEPLAY_FROM), ("cutscene", 0, CUTSCENE_END), ("all", 0, args.stop + 1))
    for label, lo, hi in groups:
        line = "  %-9s" % label
        sums = {}
        for which in "AB":
            sums[which] = time_summary(frame_times(os.path.join(dirs[which], "frametimes.csv"), skip), lo, hi)
        for which in "AB":
            s = sums[which]
            line += (" %s: mean %.2f p50 %.2f p95 %.2f p99 %.2f max %.1f (draw %.2f) >16.7: %d >33.3: %d |"
                     % (which, s["mean"], s["p50"], s["p95"], s["p99"], s["max"], s["draw"], s["over16"], s["over33"])) if s else " %s: none |" % which
        if sums["A"] and sums["B"]:
            line += " B/A mean %.3f" % (sums["B"]["mean"] / sums["A"]["mean"])
        say(line)

    # logs
    for which in "AB":
        say("")
        say("log %s:" % which)
        for fact in log_facts(os.path.join(dirs[which], "log.txt")):
            say("  " + fact)

    with open(os.path.join(out, "report.txt"), "w") as f:
        f.write("\n".join(report) + "\n")


if __name__ == "__main__":
    main()
