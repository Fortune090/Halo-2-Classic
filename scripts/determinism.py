"""Determinism check for the input recorder: each recording replayed several times under deliberately different
conditions, and every run's per-tick trace compared with the first's. A replay that is deterministic gives the same
trace whatever the speed or the load on the computer; the first tick and the first thing that differs name the bug.

    python scripts/determinism.py                                   (every recording in launcher\\recordings)
    python scripts/determinism.py 01b_spacestation_easy --exe H2C_rec30_test.exe
    python scripts/determinism.py bridge_det --conditions fast,fast,realtime,busy --stop 3000
    python scripts/determinism.py bridge_det --conditions "fast,slow:H2N_FPSLIMIT=30"
    python scripts/determinism.py bridge_det --save-reference       (keep run 1's trace as recordings\\bridge_det.trace)
    python scripts/determinism.py bridge_det --reference            (and compare every run with that kept trace too)
    python scripts/determinism.py bridge_det --dig                  (a difference: both runs again, the arrays that
                                                                     differ dumped word by word around its tick)

Conditions (comma separated; a name may repeat; name:K=V;K=V makes one):
    fast        as fast as the computer goes (the default autotest settings)
    realtime    the speed it was recorded at (H2N_FPSLIMIT = its rate: 60, or 120 for a 120 Hz recording)
    busy        as fast as it goes, with half the processor's cores kept busy by other processes
    window      a smaller window (960x540)
    nosound     no sound device (H2N_SOUND=off): the mixer still runs
    renderthread  the separate render thread (H2N_RENDERTHREAD=1)
The default is fast,fast,realtime,busy.

What is compared, each level tick: the game's seed, object count, places and facing, every game state data array's hash
(the "pools" line), the look the player's input gave, and the sound clock. Left out: the frame count (it follows the
menus' speed) and the camera's words of the look line (drawn, not game state).

Results go to launcher/autotest/determinism/<recording>/<n>_<condition>/ (log.txt, trace.txt) and report.txt.
Exit status 0 when every run of every recording matched, 1 when any differed.
Never runs while a game process is up; h2classic/settings.ini is backed up first and put back afterwards.
"""
import argparse
import os
import re
import shutil
import threading
import subprocess
import sys
import time
import types

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import autotest  # noqa: E402
import recenv  # noqa: E402

LAUNCHER = autotest.LAUNCHER
RECORDINGS = os.path.join(LAUNCHER, "recordings")
OUT = os.path.join(LAUNCHER, "autotest", "determinism")

CONDITIONS = {
    "fast": {},
    "realtime": {"H2N_FPSLIMIT": "60"},
    "busy": {},
    "window": {"H2N_WINDOW_SIZE": "960x540"},
    "nosound": {"H2N_SOUND": "off"},
    "renderthread": {"H2N_RENDERTHREAD": "1"},
}


def parse_conditions(text):
    out = []
    for part in re.split(r",(?=[A-Za-z_]\w*(?::|,|$))", text):    # (a comma inside a value, as in X=a,1,2, stays)
        part = part.strip()
        if not part:
            continue
        name, _, settings = part.partition(":")
        if settings:
            env = dict(kv.split("=", 1) for kv in settings.split(";") if "=" in kv)
        elif name in CONDITIONS:
            env = dict(CONDITIONS[name])
        else:
            sys.exit("unknown condition %r (known: %s; or name:K=V;K=V)" % (name, ", ".join(CONDITIONS)))
        out.append((name, env))
    return out


def recording(name):
    path = name if os.path.exists(name) else os.path.join(RECORDINGS, name if name.endswith(".rec") else name + ".rec")
    path = os.path.abspath(path)
    with open(path, "rb") as f:
        head = f.readline().decode("latin-1").split()
    if head[:1] != ["H2REC"] or head[1:2] not in (["1"], ["2"]):
        sys.exit("%s is not a recording" % path)
    fields = dict(x.split("=", 1) for x in head[2:] if "=" in x)
    env = {"H2N_REPLAY": path, "H2N_AUTOSTART": fields.get("map", "03b_newmombasa"), "H2N_AUTODIFF": fields.get("diff", "0"),
           "H2N_AUTOSEED": fields.get("seed", "1"), "H2N_INTERP": fields.get("interp", "1"),
           "H2N_HZ": fields.get("hz", "60") if fields.get("hz", "60").isdigit() else "60",   # (the rate it was recorded at: a frame is 1/hz s of game time)
           "H2N_SECONDS": "0", "H2N_STOPFRAME": "0"}
    minutes = autotest.recording_minutes(path, float(env["H2N_HZ"]))
    return path, fields, env, minutes


# ---- traces ----
FRAME = re.compile(r" frame \d+")


def load_trace(path, upto=None):
    """{tick: {"state": str, "pools": {name: hash}, "look": str, "sclock": str, "dumps": {name: (each, [words])}}}"""
    ticks, t = {}, None
    if not os.path.exists(path):
        return ticks
    with open(path, errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            m = re.match(r"(-?\d+) seed ", line)
            if m:
                t = int(m.group(1))
                if upto is not None and t > upto:
                    break
                ticks[t] = {"state": FRAME.sub("", line), "pools": {}, "look": "", "sclock": "", "dumps": {}}
                continue
            if t is None:
                continue
            rec = ticks[t]
            if line.startswith("  pools"):
                rec["pools"].update(kv.split("=", 1) for kv in line.split()[1:] if "=" in kv)
            elif line.startswith("  pool "):
                m = re.match(r"  pool (\S+) each (\d+): (.*)", line)
                if m:
                    rec["dumps"][m.group(1)] = (int(m.group(2)), m.group(3).split())
            elif line.startswith("   look"):
                rec["look"] = line.split(" camera")[0]
            elif line.startswith("  sclock"):
                rec["sclock"] = line
    return ticks


def first_difference(a, b):
    """(tick, [what differs]) of the first tick both traces have where they part; (None, why) when they do not"""
    common = sorted(set(a) & set(b))
    if not common:
        return None, "no ticks in common"
    for t in common:
        x, y = a[t], b[t]
        what = []
        if x["state"] != y["state"]:
            xs, ys = x["state"].split(), y["state"].split()
            what += ["%s %s/%s" % (xs[i - 1], xs[i], ys[i]) for i in range(1, min(len(xs), len(ys))) if xs[i] != ys[i]]
        what += ["pool %s" % k for k in x["pools"] if x["pools"].get(k) != y["pools"].get(k)]
        if x["look"] != y["look"]:
            what.append("look")
        if x["sclock"] != y["sclock"]:
            what.append("sound clock (%s | %s)" % (x["sclock"].strip(), y["sclock"].strip()))
        if what:
            return t, what
    return None, "identical over %d ticks (%d..%d)" % (len(common), common[0], common[-1])


def word_diff(name, a, b, say, rows=6):
    each, wa = a
    _, wb = b
    entries = {}
    for i, (x, y) in enumerate(zip(wa, wb)):
        if x != y:
            entries.setdefault(i * 4 // each, []).append((i * 4 % each, x, y))
    say("      %s (entries of %d bytes): %d entries differ" % (name, each, len(entries)))
    for e, words in list(entries.items())[:rows]:
        say("        entry %d: %s" % (e, " ".join("+%x:%s/%s" % w for w in words[:12])))


def log_result(path):
    """the replay's own verdict from the log, and anything alarming"""
    out = {"over": None, "first_off": None, "crash": False, "lines": []}
    if not os.path.exists(path):
        out["lines"].append("(no log)")
        return out
    with open(path, errors="replace") as f:
        for line in f:
            if "replay: over at" in line:
                out["over"] = line.strip()
            m = re.search(r"replay: (?:first out of step|OUT OF STEP) at level tick (\d+)", line)   # (the second: as it happens, for a run stopped early)
            if m and out["first_off"] is None:
                out["first_off"] = int(m.group(1))
            if "*** " in line or "exception" in line.lower():
                out["crash"] = True
                out["lines"].append(line.strip()[:200])
            if "every clock of the game's code" in line or "read by thread" in line:
                out["lines"].append(line.strip()[:200])
    return out


# ---- running ----
def burners(n):
    code = "import time\nwhile True:\n    sum(i * i for i in range(10000))\n"
    return [subprocess.Popen([sys.executable, "-c", code], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) for _ in range(n)]


def run(exe, out_dir, rec_env, cond_name, cond_env, args, minutes, extra=None, home=None, restore=True):
    os.makedirs(out_dir, exist_ok=True)
    trace = os.path.join(out_dir, "trace.txt")
    if os.path.exists(trace):
        os.remove(trace)
    env = dict(rec_env)
    env.update(cond_env)
    if cond_name == "realtime" and "H2N_FPSLIMIT" not in (extra or {}):
        env["H2N_FPSLIMIT"] = rec_env.get("H2N_HZ", "60")                   # (real speed: as many frames a second as it was recorded at)
    env.update(extra or {})
    env["H2N_REPLAY_TRACE"] = trace
    targs = types.SimpleNamespace(keys=autotest.menu_keys(int(env.get("H2N_HZ", "60"))), stop=args.stop, shot_every=10 ** 8, replay=rec_env["H2N_REPLAY"],
                                  keep_cache=False, timeout=max(args.timeout, int(minutes * 60 * 3) + 600))
    busy = burners(max(2, (os.cpu_count() or 4) // 2)) if cond_name == "busy" else []
    try:
        took = autotest.run_once(exe, out_dir, env, targs, home=home, prepare=mirror_sync if home else None, restore=restore)
    finally:
        for p in busy:
            p.kill()
    for f in os.listdir(out_dir):           # (the one picture run_once's tick-0 shot leaves: not needed)
        if f.endswith(".bmp"):
            os.remove(os.path.join(out_dir, f))
    return took


def mirror(i):
    """(--parallel) the folder run i (from 2) runs in: its own log and h2classic drives, the discs and the HUD art linked"""
    home = os.path.join(LAUNCHER, "autotest", "par%d" % i)
    game = os.path.join(home, "h2classic")
    os.makedirs(os.path.join(game, "N"), exist_ok=True)
    links = [(os.path.join(home, "Roms"), os.path.join(LAUNCHER, "Roms"))]
    links += [(os.path.join(game, d), os.path.join(recenv.GAME, d)) for d in ("hud_dump", "hud_hires") if os.path.isdir(os.path.join(recenv.GAME, d))]
    for link, target in links:
        if not os.path.exists(link):
            subprocess.run(["cmd", "/c", "mklink", "/J", link, target], capture_output=True, check=True)
    for d in ("Z", "G"):
        if not os.path.isdir(os.path.join(game, d)) and os.path.isdir(os.path.join(recenv.GAME, d)):
            shutil.copytree(os.path.join(recenv.GAME, d), os.path.join(game, d))
    for f in ("launcher.json", "shaders.bin"):
        if os.path.exists(os.path.join(recenv.GAME, f)):
            shutil.copy(os.path.join(recenv.GAME, f), os.path.join(game, f))
    return home


def mirror_sync(home):
    """(--parallel, before each run in a mirror) the recording's settings, profile and saved games, as just put in place"""
    game = os.path.join(home, "h2classic")
    for part in recenv.PARTS:
        src, dst = os.path.join(recenv.GAME, part), os.path.join(game, part)
        if os.path.isdir(dst):
            shutil.rmtree(dst)
        elif os.path.exists(dst):
            os.remove(dst)
        if os.path.isdir(src):
            shutil.copytree(src, dst)
        elif os.path.exists(src):
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy(src, dst)


def check_recording(name, conditions, args, say):
    path, fields, rec_env, minutes = recording(name)
    base = os.path.splitext(os.path.basename(path))[0]
    out = os.path.join(OUT, base)
    say("")
    say("== %s (%s, about %.1f minutes)" % (base, " ".join("%s=%s" % kv for kv in fields.items()), minutes))
    if not os.path.isdir(recenv.env_dir(path)):
        say("  (no kept profile and saved games: recorded before record.cmd kept them; each run gets the same ones, but not the recording's)")
    dirs = [os.path.join(out, "%d_%s" % (i + 1, c)) for i, (c, _) in enumerate(conditions)]
    if not args.compare_only:
        if os.path.exists(out):
            shutil.rmtree(out)
        if args.parallel:
            threads, took = [], {}
            say("  " + recenv.restore_for(path))             # (once, before any run holds the files open)
            for i, (d, (c, env)) in enumerate(zip(dirs, conditions)):
                home = mirror(i + 1) if i else None
                say("  run %s: %s %s%s" % (os.path.basename(d), args.exe, " ".join("%s=%s" % kv for kv in env.items()), " (in %s)" % home if home else ""))
                def one(d=d, c=c, env=env, home=home):
                    try:
                        took[d] = run(args.exe, d, rec_env, c, env, args, minutes, home=home, restore=False)
                    except Exception as e:      # (said, not lost with the thread)
                        say("  run %s FAILED: %r" % (os.path.basename(d), e))
                t = threading.Thread(target=one)
                t.start()
                threads.append(t)
                time.sleep(5)
            for t in threads:
                t.join()
            say("    %s (alongside each other)" % ", ".join("%s %.0f s" % (os.path.basename(d), took.get(d, 0)) for d in dirs))
        else:
            for d, (c, env) in zip(dirs, conditions):
                say("  run %s: %s %s" % (os.path.basename(d), args.exe, " ".join("%s=%s" % kv for kv in env.items())))
                took = run(args.exe, d, rec_env, c, env, args, minutes)
                say("    %.0f s" % took)

    upto = args.stop if args.stop else None
    traces = [load_trace(os.path.join(d, "trace.txt"), upto) for d in dirs]
    results = [log_result(os.path.join(d, "log.txt")) for d in dirs]
    ok = True
    say("")
    for d, r, t in zip(dirs, results, traces):
        verdict = r["over"] or ("stopped at --stop %d" % args.stop if args.stop and len(t) >= args.stop - 5
                                else "(no end of replay in the log: it stopped early or crashed)")
        if not r["over"] and r["first_off"] is None and args.stop:
            verdict += ", in step with the recording so far"
        elif not r["over"] and r["first_off"] is not None:
            verdict += ", OUT OF STEP with the recording from level tick %d" % r["first_off"]
        say("  %-16s %5d ticks  %s" % (os.path.basename(d), len(t), verdict.replace("replay: ", "")))
        m = re.search(r"readings: (\d+) passed over", r["over"] or "")
        passed = m and int(m.group(1)) and "ticks" not in fields                 # (version 2: the ticks' states drive it, readings passed over are no fault)
        if not args.compare_only and (r["first_off"] is not None or "OUT OF STEP" in (r["over"] or "") or passed):
            kept = os.path.join(OUT, "kept", "%s_%s_%s" % (base, time.strftime("%Y%m%d-%H%M%S"), os.path.basename(d)))
            shutil.copytree(d, kept)                                          # (the next run empties the folder: a glitch's evidence kept)
            say("                   kept in %s" % kept)
        for line in r["lines"]:
            say("                   " + line)
        if r["crash"]:
            ok = False
    ref = traces[0]
    parted = []
    say("")
    if not ref:
        say("  run 1 left no trace: nothing to compare")
        return False
    for i in range(1, len(dirs)):
        tick, what = first_difference(ref, traces[i])
        name_i = os.path.basename(dirs[i])
        if tick is None:
            say("  %s against %s: %s" % (name_i, os.path.basename(dirs[0]), what))
            if len(traces[i]) + 30 < len(ref):
                say("    (but it has %d ticks fewer: it ended early)" % (len(ref) - len(traces[i])))
                ok = False
        else:
            ok = False
            parted.append((i, tick, what))
            say("  %s against %s: PART at level tick %d: %s" % (name_i, os.path.basename(dirs[0]), tick, "; ".join(what[:8]) + (" ..." if len(what) > 8 else "")))
    offs = sorted(set(r["first_off"] for r in results if r["first_off"] is not None))
    if offs:
        say("  out of step with the recording itself at level tick%s %s (a recording made by an older build, or a bug)" % ("s" if len(offs) > 1 else "", ", ".join(map(str, offs))))

    kept = os.path.join(RECORDINGS, base + ".trace")
    if args.reference:
        if not os.path.exists(kept):
            say("  no kept trace (%s): --save-reference makes one" % kept)
        else:
            kept_t = load_trace(kept, upto)
            for i, t in enumerate(traces):
                tick, what = first_difference(kept_t, t)
                if tick is None:
                    say("  %s against the kept trace: %s" % (os.path.basename(dirs[i]), what))
                else:
                    ok = False
                    say("  %s against the kept trace: PART at level tick %d: %s" % (os.path.basename(dirs[i]), tick, "; ".join(what[:8])))
    if args.save_reference and not parted:
        shutil.copy(os.path.join(dirs[0], "trace.txt"), kept)
        say("  run 1's trace kept as %s" % kept)

    if args.dig and parted and not args.compare_only:
        i, tick, what = parted[0]
        pools = [w.split(" ", 1)[1] for w in what if w.startswith("pool ")] or ["object", "actor", "players"]
        dig_env = {"H2N_REPLAY_POOLDUMP": ",".join(pools[:4]).replace(" ", "_"),
                   "H2N_REPLAY_POOLDUMP_FROM": str(max(0, tick - 2)), "H2N_REPLAY_POOLDUMP_TO": str(tick + 2)}
        dig_args = types.SimpleNamespace(**vars(args))
        dig_args.stop = tick + 4
        say("")
        say("  dig: runs 1 and %d again to tick %d, %s dumped from tick %d" % (i + 1, tick + 4, ", ".join(pools[:4]), tick - 2))
        dd = [os.path.join(out, "dig_a"), os.path.join(out, "dig_b")]
        for d, k in zip(dd, (0, i)):
            run(args.exe, d, rec_env, conditions[k][0], conditions[k][1], dig_args, minutes, dig_env)
        da, db = (load_trace(os.path.join(d, "trace.txt")) for d in dd)
        dtick, dwhat = first_difference(da, db)
        if dtick is None:
            say("    they did not part this time (%s): the difference depends on timing; run --dig again" % dwhat)
        else:
            say("    parted at level tick %d (%s)" % (dtick, "the same tick" if dtick == tick else "before: %d" % tick))
            for t in range(max(0, dtick - 2), dtick + 3):
                if t not in da or t not in db:
                    continue
                for p in da[t]["dumps"]:
                    if p in db[t]["dumps"] and da[t]["dumps"][p] != db[t]["dumps"][p]:
                        say("    tick %d:" % t)
                        word_diff(p, da[t]["dumps"][p], db[t]["dumps"][p], say)
    say("  %s: %s" % (base, "DETERMINISTIC" if ok else "NOT DETERMINISTIC"))
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("recordings", nargs="*", help="names in launcher\\recordings or paths (default: all of them)")
    ap.add_argument("--exe", default="H2C_autotest.exe")
    ap.add_argument("--conditions", default="fast,fast,realtime,busy")
    ap.add_argument("--stop", type=int, default=0, help="the level tick to stop at (default: the recording's end)")
    ap.add_argument("--timeout", type=int, default=900)
    ap.add_argument("--reference", action="store_true", help="compare each run with the recording's kept trace (recordings\\<name>.trace) too")
    ap.add_argument("--save-reference", action="store_true", help="keep run 1's trace as recordings\\<name>.trace when every run matched")
    ap.add_argument("--dig", action="store_true", help="when runs part: run the pair again with the differing arrays dumped around the tick")
    ap.add_argument("--parallel", action="store_true", help="the runs alongside each other: run 2 on in folders of their own (autotest\\parN)")
    ap.add_argument("--compare-only", action="store_true", help="compare the runs already in launcher\\autotest\\determinism")
    args = ap.parse_args()
    conditions = parse_conditions(args.conditions)
    if len(conditions) < 2:
        sys.exit("at least two conditions are needed to compare")
    names = args.recordings or sorted(f[:-4] for f in os.listdir(RECORDINGS) if f.endswith(".rec"))
    if not os.path.exists(os.path.join(LAUNCHER, args.exe)):
        sys.exit("no %s in %s" % (args.exe, LAUNCHER))

    report = []
    say = lambda s="": (print(s, flush=True), report.append(s))  # noqa: E731
    say("determinism: %s, conditions %s%s" % (args.exe, ", ".join(c for c, _ in conditions), ", to tick %d" % args.stop if args.stop else ""))
    results = {}
    settings = os.path.join(LAUNCHER, "h2classic", "settings.ini")
    backup = os.path.join(LAUNCHER, "autotest", "settings.ini.bak")
    if not args.compare_only:
        running = autotest.game_running()
        if running:
            sys.exit("a game process is already running (%s): not starting another" % ", ".join(running))
        os.makedirs(os.path.dirname(backup), exist_ok=True)
        shutil.copy(settings, backup)
        kept = recenv.UserFilesKept()          # (the player's profiles and saved games: each replay puts its recording's in place)
        kept.__enter__()
    started = time.time()
    try:
        for n in names:
            results[n] = check_recording(n, conditions, args, say)
    finally:
        if not args.compare_only:
            shutil.copy(backup, settings)
            kept.__exit__(None, None, None)
    say("")
    say("summary (%.0f minutes):" % ((time.time() - started) / 60))
    for n, ok in results.items():
        say("  %-28s %s" % (n, "deterministic" if ok else "NOT DETERMINISTIC"))
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, "report.txt"), "w") as f:
        f.write("\n".join(report) + "\n")
    sys.exit(0 if all(results.values()) else 1)


if __name__ == "__main__":
    main()
