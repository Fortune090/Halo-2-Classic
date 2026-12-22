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
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import autotest_img as img  # noqa: E402

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
LAUNCHER = os.path.join(ROOT, "launcher")
ROUTE = "start@f900,a@f1300,a@f1700,forward@t2350*1900"   # menus by frame; the level by its own ticks (30 a second; gameplay from tick 2021)
CUTSCENE_END = 2021           # level ticks before this are the opening cutscene (the game restarts its tick there)
GAMEPLAY_FROM = 2350          # the walk starts here; between the two the player stands at the tank

BASE_ENV = {
    "H2N_DISPLAY": "windowed", "H2N_WINDOW_SIZE": "1280x720",
    "H2N_FIXEDSTEP": "1", "H2N_HZ": "60", "H2N_VSYNC": "on", "H2N_UNLOCK": "1", "H2N_FPSLIMIT": "0", "H2N_FPS": "0",
    "H2N_SKIPINTRO": "1", "H2N_SKIPATTRACT": "1",
    "H2N_AUTOSTART": "03b_newmombasa", "H2N_AUTODIFF": "0", "H2N_AUTOSEED": "1",
    "H2N_SECONDS": "900", "H2N_TEXSTREAM": "1", "H2N_TEXTHREAD": "0",
}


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


def run_once(exe, out_dir, extra, args):
    for f in glob.glob(os.path.join(LAUNCHER, "h2classic_frame_*.bmp")) + glob.glob(os.path.join(LAUNCHER, "h2classic_tick_*.bmp")):
        os.remove(f)
    os.makedirs(out_dir, exist_ok=True)
    env = dict(os.environ)
    env.update(BASE_ENV)
    env.update({"H2N_KEYS": args.keys, "H2N_STOPTICK": str(args.stop), "H2N_STOPFRAME": "40000", "H2N_SHOT_TICKS": str(args.shot_every),
                "H2N_FRAMETIMES": os.path.join(out_dir, "frametimes.csv")})
    env.update(extra)
    started = time.time()
    p = subprocess.Popen([os.path.join(LAUNCHER, exe)], cwd=LAUNCHER, env=env)
    try:
        p.wait(timeout=args.timeout)
    except subprocess.TimeoutExpired:
        p.kill()
        print("  timed out; stopped it")
    for f in glob.glob(os.path.join(LAUNCHER, "h2classic_tick_*.bmp")):
        shutil.move(f, os.path.join(out_dir, os.path.basename(f)))
    shutil.copy(os.path.join(LAUNCHER, "h2classic_log.txt"), os.path.join(out_dir, "log.txt"))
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
            if any(k in line for k in ("autotest: starting", "stopping", "level is running", "fixed step:", "*** ", "no frame presented", "error")):
                facts.append(line.strip()[:200])
    return facts


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", required=True)
    ap.add_argument("--exe", default="H2C_autotest.exe")
    ap.add_argument("--b-exe", default=None, help="B's exe (default: the same as A)")
    ap.add_argument("--a", nargs="*", default=[], help="A's settings, NAME=value")
    ap.add_argument("--b", nargs="*", default=[], help="B's settings, NAME=value")
    ap.add_argument("--keys", default=ROUTE)
    ap.add_argument("--stop", type=int, default=4250, help="the level tick to stop at")
    ap.add_argument("--shot-every", type=int, default=150, help="a picture every this many level ticks")
    ap.add_argument("--threshold", type=float, default=3.0, help="percent of pixels that may differ before a frame counts as different (A against itself: up to ~2.5%%, the gun's sway and particles)")
    ap.add_argument("--timeout", type=int, default=600)
    ap.add_argument("--compare-only", action="store_true", help="compare runs already in the folder")
    ap.add_argument("--only-a", action="store_true", help="run A alone (to look at a route)")
    args = ap.parse_args()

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
        try:
            if os.path.exists(out):
                shutil.rmtree(out)
            for which, exe, extra in (("A", args.exe, parse_env(args.a)), ("B", args.b_exe or args.exe, parse_env(args.b)))[:1 if args.only_a else 2]:
                print("run %s: %s %s" % (which, exe, " ".join("%s=%s" % kv for kv in extra.items())))
                took = run_once(exe, dirs[which], extra, args)
                print("  %.0f s" % took)
        finally:
            shutil.copy(backup, settings)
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
    for label, lo, hi in (("walking", GAMEPLAY_FROM, args.stop + 1), ("standing", CUTSCENE_END, GAMEPLAY_FROM), ("cutscene", 0, CUTSCENE_END), ("all", 0, args.stop + 1)):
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
