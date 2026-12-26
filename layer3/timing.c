/* H2Classic: the vertical blank (60 times a second, on its own thread, as the console delivers it between the game's
   instructions), presenting, and the test build's time limit */
#include "h2n.h"
#ifndef H2N_VA                           /* (s10r) one program for both game versions: the address is picked at run time */
extern int h2n_v15;                     /* main.c: 0 = game version 1.0 (the disc's default.xbe), 1 = 1.5 (the title update's) */
#define H2N_VA(v10, v15) (h2n_v15 ? (v15) : (v10))
#define H2N_VA2(v10, v15) { (v10), (v15) }   /* in a table: both, picked with [h2n_v15] */
#endif
#include <math.h>
#include <dwmapi.h>
#include "apu.h"
void h2n_pad_rumble_stop(void);

int h2n_env_int(const char *name, int otherwise);
struct vblank_data { DWORD vblank, swap, flags; };
static void (__cdecl *volatile g_callback)(struct vblank_data *);
static volatile LONG g_vblanks, g_swaps_asked, g_swaps_shown;
static HANDLE g_tick;
static LARGE_INTEGER g_frequency, g_started;
static unsigned g_frames, g_run_seconds = 180, g_last_report;
static int g_window_open;
unsigned __cdecl h2n_frames(void) { return g_frames; }
void gx_report(void);
void h2n_log(const char *format, ...);
void __cdecl h2n_window_open(void)
{
	g_window_open = 1;
	if (!getenv("H2N_SECONDS")) { g_run_seconds = 0; h2n_log("       a window is open: the run lasts until the window is closed\n"); }
}
static volatile LONG g_last_activity_ms, g_reporting;
#define QUIET_AFTER 30.0       /* a run may end early once this many seconds have passed ... */
#define QUIET_FOR   20.0       /* ... and nothing new has happened for this long */
static unsigned g_totals[32];
static HANDLE g_main_thread;
static DWORD g_main_stack_top;      /* (s10p) the main thread's esp when the watchdog started: how deep its stack goes */
static volatile LONG g_last_frame_ms;
/* (record / replay) the main thread inside the frame's swap, or waiting for the render thread: Present can be held for
   seconds there (a UAC prompt or the lock screen takes the display to another desktop) with the main thread idle, and the
   clock's after-5-s blank then made the next frame run two level ticks - a reading passed over, the replay out of step */
static volatile LONG g_main_swapping;
void __cdecl h2n_swap_enter(void) { InterlockedIncrement(&g_main_swapping); }
void __cdecl h2n_swap_leave(void) { InterlockedDecrement(&g_main_swapping); }
void h2n_report_thread(HANDLE thread, const char *why);
double h2n_seconds(void);
void h2n_files_report(void);
HANDLE h2n_start_thread(LPTHREAD_START_ROUTINE start, void *parameter);
extern const char *const h2n_d3d_counter_names;

/* ---- H2N_UNLOCK=1: frames as soon as they are ready, up to the refresh rate; the game's ticks stay 30 a second ----
 * The game's frame pacing (retail 0x12b0e0) waits a number of refreshes for each frame: the display setting's 1, raised to 2
 * while a game is in progress ("if N <= 2, N = 2") - 30 frames a second. The byte that raise is tested on (the game
 * options' +0x1120, read at retail 0x12b172) is read from h2n_pace_clamp instead when this is on (main.c re-aims that one
 * instruction in our copy of the function): 1 is the game's own pacing exactly, 0 skips the raise. The game's own time
 * update turns each frame's seconds into ticks and carries the rest, so at 60 frames there is a tick every other frame.
 * This is the Spooky Ghost mod's "Unlock FPS", byte for byte, with its conditions: only in a game (the game options'
 * +8 is 3 at the main menu) and not while a cutscene plays (the cinematic globals' +5). The mod's other half - drawing
 * the frames between two ticks with everything blended between them, and its fix for particle systems on frames
 * without a tick - is not here: without it the world still moves 30 times a second and only what the game does per
 * frame (turning the view) gains. */
unsigned char h2n_pace_clamp = 1;
/* H2N_VSYNC=off (s9v): H2N_UNLOCK's frames, with the vertical blank at 1000 a second (unless H2N_HZ says otherwise), so a frame is
   drawn as soon as the last is done; the game's ticks stay 30 a second */
static int g_vsync_off = -1, g_unlock_on = -1;    /* (s10u: outside the functions - both can change while the game runs, h2n_pacing_live) */
static int vsync_off(void) { if (g_vsync_off < 0) { const char *v = getenv("H2N_VSYNC"); g_vsync_off = v && (!_stricmp(v, "off") || !strcmp(v, "0")); } return g_vsync_off; }
int h2n_unlock_wanted(void) { if (g_unlock_on < 0) g_unlock_on = h2n_env_int("H2N_UNLOCK", 0) || vsync_off() ? 1 : 0; return g_unlock_on; }
static int game_pointer(DWORD p) { return p >= 0x80000000u && p < 0x88000000u && !(p & 3); }
/* ---- H2N_UNLOCK: the vertical blank at the PC display's own refresh rate (s9o) ----
 * The console's picture refreshes 59.94 times a second and the game keeps time in refreshes: a frame's seconds are the
 * vblanks it took / the refresh rate it holds at 0x485ac0 (60, a figure it never measures). Unlocked, a frame is shown at
 * each vblank, so nothing could pass 60 frames a second. Now, with H2N_UNLOCK, the vblank follows the display the window
 * is on: its refresh rate (Windows' figure for that display, made exact by the desktop compositor's where the two
 * agree; H2N_HZ=<rate> sets one), each vblank placed just after the display's own where the compositor reports them.
 * The game is given the rate the way Spooky Ghost gives it on the xemu Halo 2 build's "Game refresh rate" (v2.0.8,
 * v2.0.9, v2.0.27), byte for byte: its own figure is never written (it also sets the tick rate when a game starts -
 * figure / 2 = 30 - the network's frame rate and Direct3D's), only the one read that turns vblanks into a frame's
 * seconds (retail 0x12b1f6) reads h2n_refresh, and its 30 Hz hold ("if N <= 2, N = 2", retail 0x12b191) the vblanks of a
 * 30 Hz frame at this rate, h2n_pace_min: the rate / 30 rounded, 2 at least - 2 at 60, 4 at 120, 5 at 144 (28.8 a
 * second), 6 at 165, 8 at 240. main.c re-aims those two instructions with the clamp's; this runs only if all three were
 * found. Without H2N_UNLOCK, everything is the console's 59.94. */
static short g_refresh_base = 60; static int g_slowmo;   /* (H2N_SLOWMO: testing only) */
extern short h2n_refresh;
void h2n_set_slowmo(int n)                               /* (testing only: the key file's "slowmo N" line) */
{
	g_slowmo = n > 1 && n <= 64 ? n : 0;
	if (!g_slowmo) h2n_refresh = g_refresh_base;
	h2n_log("       slow motion %d (from the key file, testing only)\n", g_slowmo);
}
short h2n_refresh = 60;                       /* read by the game's frame pacing: vblanks a second (H2N_UNLOCK) */
unsigned short h2n_pace_min = 2;              /* read by the game's frame pacing: the vblanks of a 30 Hz frame (H2N_UNLOCK) */
int h2n_follow_display;                       /* main.c: the pacing's instructions were re-aimed - the vblank may follow the display */
static volatile LONGLONG g_vb_period;         /* the vertical blank's period (performance-counter counts) */
static double g_vb_hz = 59.94;
static HRESULT (WINAPI *g_dwm_timing)(HWND, DWM_TIMING_INFO *);
static volatile LONG g_vb_lock;               /* the vblanks follow the compositor's (its rate agrees with ours) */
static int g_vb_lock_n = 1;                   /* (H2N_HZ a whole part of the display's rate: one vblank every n of the display's) */
static unsigned g_lock_moves;
static int dwm_timing(DWM_TIMING_INFO *t)
{
	if (!g_dwm_timing) return 0;
	memset(t, 0, sizeof(*t));
	t->cbSize = sizeof(*t);
	return g_dwm_timing(NULL, t) == S_OK && t->qpcRefreshPeriod > 0 && t->rateRefresh.uiDenominator && t->rateRefresh.uiNumerator;
}
void h2n_display_rate(HWND window)
{
	const char *forced = getenv("H2N_HZ");
	double hz = 0.0, dwm_hz = 0.0;
	int monitor_hz = 0;
	HMODULE dwm;
	DWM_TIMING_INFO t;
	char from[160] = "";
	if (!h2n_unlock_wanted() || !h2n_follow_display) return;
	dwm = LoadLibraryA("dwmapi.dll");
	g_dwm_timing = dwm ? (HRESULT (WINAPI *)(HWND, DWM_TIMING_INFO *))GetProcAddress(dwm, "DwmGetCompositionTimingInfo") : NULL;
	{
		HMONITOR monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY) : NULL;
		MONITORINFOEXA info;
		DEVMODEA mode;
		memset(&info, 0, sizeof(info)); info.cbSize = sizeof(info);
		memset(&mode, 0, sizeof(mode)); mode.dmSize = sizeof(mode);
		if (monitor && GetMonitorInfoA(monitor, (MONITORINFO *)&info) && EnumDisplaySettingsA(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
			monitor_hz = (int)mode.dmDisplayFrequency;
	}
	if (dwm_timing(&t)) dwm_hz = (double)t.rateRefresh.uiNumerator / (double)t.rateRefresh.uiDenominator;
	if (forced && atof(forced) >= 24.0 && atof(forced) <= 1000.0) { hz = atof(forced); snprintf(from, sizeof(from), "H2N_HZ"); }
	else if (vsync_off()) { hz = 1000.0; snprintf(from, sizeof(from), "H2N_VSYNC=off (frames as fast as they are made)"); }
	else if (dwm_hz >= 24.0 && monitor_hz && fabs(dwm_hz - monitor_hz) < 1.5) { hz = dwm_hz; snprintf(from, sizeof(from), "the display (%d Hz; the compositor's %.3f)", monitor_hz, dwm_hz); }
	else if (monitor_hz >= 24) { hz = monitor_hz == 59 || monitor_hz == 119 || monitor_hz == 143 || monitor_hz == 239 ? (monitor_hz + 1) * 1000.0 / 1001.0 : monitor_hz; snprintf(from, sizeof(from), "the display (%d Hz)", monitor_hz); }
	if (!(hz >= 24.0 && hz <= 1000.0)) { h2n_log("       refresh: the display's refresh rate is not known; the vertical blank stays the console's 59.94 a second\n"); return; }
	g_vb_lock_n = 1;
	if (forced && dwm_hz > 0.0)                       /* H2N_HZ a whole part of the display's (120 of 240): every Nth of its refreshes */
	{
		double ratio = dwm_hz / hz;
		int n = (int)(ratio + 0.5);
		if (n >= 1 && n <= 8 && fabs(ratio - n) < 0.01 * n) { hz = dwm_hz / n; g_vb_lock_n = n; }
	}
	g_vb_hz = hz;
	h2n_refresh = (short)(hz + 0.5);
	{
		int slow = h2n_env_int("H2N_SLOWMO", 1);      /* (for testing on a slow machine only: the game counts each refresh as 1/n of
		                                                  itself, so it runs at 1/n speed and frames fall between its ticks) */
		g_refresh_base = h2n_refresh;
		if (slow > 1 && slow <= 16) { g_slowmo = slow; h2n_log("       H2N_SLOWMO=%d: in a game (not the menus) the game runs at 1/%d speed (testing only)\n", slow, slow); }
	}
	h2n_pace_min = (unsigned short)((h2n_refresh + 15) / 30 < 2 ? 2 : (h2n_refresh + 15) / 30);
	g_vb_period = (LONGLONG)((double)g_frequency.QuadPart / hz + 0.5);
	g_vb_lock = dwm_hz > 0.0 && fabs(dwm_hz / g_vb_lock_n - hz) < hz * 0.005;
	h2n_log("       refresh: the vertical blank follows %s: %.3f a second%s; a frame's seconds are vblanks / %d, a 30 Hz frame %u vblanks (%.1f a second)\n",
		from, hz, !g_vb_lock ? "" : g_vb_lock_n > 1 ? ", each just after every so many of the display's own" : ", each just after the display's own", (int)h2n_refresh, (unsigned)h2n_pace_min, hz / h2n_pace_min);
}
/* (s10u) Unlock Performance or VSync changed in H2Classic Settings while the game runs (main.c h2n_live_poll, after
 * H2N_UNLOCK and H2N_VSYNC were set again). What a start with the new settings would have done is done now:
 *   - unlocked or not: the frame pacing's three instructions re-aimed, or put back as the game has them (main.c
 *     h2n_pacing_patch); Increased LODs, Draw Distance and the rocket launcher's animation fix on or off (interp.c
 *     h2n_unlock_changed); the in-between frames follow h2n_unlock_wanted() by themselves;
 *   - the vertical blank: the display's rate, 1000 a second with VSync off, or the console's 59.94 when not unlocked. */
void h2n_pacing_patch(int on);
void __cdecl h2n_unlock_changed(void);
void *gx_window_handle(void);
void __cdecl h2n_pacing_live(void)
{
	int was = h2n_unlock_wanted(), now;
	g_vsync_off = -1; g_unlock_on = -1;
	now = h2n_unlock_wanted();
	if (now != was) { h2n_pacing_patch(now); h2n_unlock_changed(); }
	if (now && h2n_follow_display) h2n_display_rate((HWND)gx_window_handle());
	else
	{
		g_vb_hz = 59.94; g_vb_lock = 0; g_vb_lock_n = 1;
		h2n_refresh = 60; g_refresh_base = 60; h2n_pace_min = 2;
		g_vb_period = g_frequency.QuadPart * 1001 / 60000;     /* the console's 59.94 Hz */
		if (!now) h2n_pace_clamp = 1;
		h2n_log("       refresh: the vertical blank is the console's 59.94 a second%s\n", now ? " (the frame pacing could not be re-aimed)" : "; the game's own frame pacing");
	}
}
/* the next vblank moved a quarter of the way to just after the display's own (the compositor's last vblank and period) */
static LONGLONG vb_lock(LONGLONG next, LONGLONG period)
{
	DWM_TIMING_INFO t;
	LONGLONG p, e, lead;
	if (!dwm_timing(&t)) return next;
	p = (LONGLONG)t.qpcRefreshPeriod * g_vb_lock_n;
	if (p < period - period / 200 || p > period + period / 200) return next;     /* (another rate now: left alone) */
	lead = g_frequency.QuadPart / 2000;                                           /* half a millisecond after it */
	e = (next - ((LONGLONG)t.qpcVBlank + lead)) % p;
	if (e < 0) e += p;
	if (e > p / 2) e -= p;
	if (e > p / 64 || e < -p / 64) g_lock_moves++;
	return next - e / 4;
}
/* s9o: the clamp is off everywhere once a game's options exist - in cutscenes (as Spooky Ghost's console build since
 * v2.0.26: its render-only nodes, v2.0.25, and its scripted camera between ticks, v2.0.31, are in interp.c now) and on
 * the main menu (your request; the mod keeps the menu's own pacing, which holds its first screens - the main menu and
 * "press start" - to 30 and runs the others at every refresh: now all of them at every refresh, with the in-between
 * frames there too) */
static void h2n_pace_update(void)
{
	DWORD opt;
	if (!h2n_unlock_wanted()) return;
	opt = *(volatile DWORD *)H2N_VA(0x4E6948, 0x4f3218);
	h2n_pace_clamp = game_pointer(opt) ? 0 : 1;
	if (g_slowmo > 1)                                 /* (H2N_SLOWMO, testing only: slowed in a game, not on the main menu) */
		h2n_refresh = (short)(game_pointer(opt) && *(volatile DWORD *)(opt + 8) != 3 ? g_refresh_base * g_slowmo : g_refresh_base);
}

/* ---- H2N_WATCH=<ticks>: every so many game ticks, one log line per AI actor with where its unit is and how far it
 * went since the last line (0.00 = standing), and the player's own place. For telling what the AI does without a video.
 * Read from the game's own tables: actors *0x4F55F0 (0x888 bytes each, unit at +0x18, team at +0x24), objects
 * *0x4E0300 (12-byte headers, the object at +8, its place at +0x64), game time *0x510C54 (+8 the tick). ---- */
static void h2n_watch(void)
{
	static int every = -1;
	static DWORD last_tick;
	static float was[256][3];
	static DWORD was_unit[256];
	DWORD time, pool, objects, data, object_data, count, tick, moving = 0, standing = 0, players, local;
	if (every < 0) every = h2n_env_int("H2N_WATCH", 0);
	if (!every) return;
	time = *(volatile DWORD *)H2N_VA(0x510C54, 0x51df54); pool = *(volatile DWORD *)H2N_VA(0x4F55F0, 0x5020c8); objects = *(volatile DWORD *)H2N_VA(0x4E0300, 0x4ecbd0);
	if (!game_pointer(time) || !game_pointer(pool) || !game_pointer(objects)) return;
	tick = *(volatile DWORD *)(time + 8);
	if (tick / every == last_tick / every) return;
	last_tick = tick;
	{
		/* the game's options once per map: what kind of game it is and the campaign's difficulty (0 easy .. 3 legendary) */
		static DWORD told_options;
		DWORD options = *(volatile DWORD *)H2N_VA(0x4E6948, 0x4f3218);
		if (game_pointer(options) && tick < told_options) told_options = 0;
		if (game_pointer(options) && !told_options)
			h2n_log("watch %6lu game options: kind %ld, difficulty %d, map %.60s\n", tick, *(long *)(options + 8), (int)*(short *)(options + 0x132), (const char *)(options + 0x24));
		told_options = tick + 1;
	}
	data = *(DWORD *)(pool + 0x44); count = *(DWORD *)(pool + 0x20); object_data = *(DWORD *)(objects + 0x44);
	if (!game_pointer(data) || !game_pointer(object_data) || count > 256) return;
	local = *(volatile DWORD *)H2N_VA(0x4E8C20, 0x4f54f0); players = *(volatile DWORD *)H2N_VA(0x4E8C24, 0x4f54f4);
	if (game_pointer(local) && game_pointer(players))
	{
		DWORD pd = *(DWORD *)(local + 0xC), pdata = *(DWORD *)(players + 0x44);
		if (pd != 0xffffffffu && game_pointer(pdata))
		{
			DWORD ud = *(DWORD *)(pdata + (pd & 0xffff) * *(DWORD *)(players + 0x24) + 0x2C);
			if (ud != 0xffffffffu && (ud & 0xffff) < *(DWORD *)(objects + 0x20))
			{
				DWORD o = *(DWORD *)(object_data + (ud & 0xffff) * 12 + 8);
				if (game_pointer(o))
				{
					/* and the controller as the game counts it (gamepad 0: frames each button has been down, *0x4E61B8 + 0x24 +
					 * 0x18; 6 = left stick click, 7 = right) and the player-control record's zoom request (*0x4ED284 + 0x14:
					 * +0x2E the zoom level asked for, +0x89 held, +0x8C count) */
					DWORD control = *(volatile DWORD *)H2N_VA(0x4ED284, 0x4f9b54);
					const BYTE *pad = (const BYTE *)H2N_VA(0x4E61B8, 0x4f2a88) + 0x24 + 0x18;
					h2n_log("watch %6lu player at %8.2f %8.2f %10.4f  speed %7.4f %7.4f %8.4f  pad %u %u %u %u %u %u %u %u  zoom %d %u %u\n", tick,
						*(float *)(o + 0x64), *(float *)(o + 0x68), *(float *)(o + 0x6C), *(float *)(o + 0x88), *(float *)(o + 0x8C), *(float *)(o + 0x90),
						pad[0], pad[1], pad[2], pad[3], pad[4], pad[5], pad[6], pad[7],
						game_pointer(control) ? (int)*(short *)(control + 0x14 + 0x2E) : -9, game_pointer(control) ? *(BYTE *)(control + 0x14 + 0x89) : 0,
						game_pointer(control) ? *(BYTE *)(control + 0x14 + 0x8C) : 0);
				}
			}
		}
	}
	if (h2n_env_int("H2N_WATCHLIGHT", 0))      /* a test: every light that is on (pool *0x4E030C, 0x110 bytes each): what it hangs on and where it is */
	{
		DWORD lights = *(volatile DWORD *)H2N_VA(0x4E030C, 0x4ecbdc), n;
		if (game_pointer(lights) && game_pointer(*(DWORD *)(lights + 0x44)))
			for (n = 0; n < *(DWORD *)(lights + 0x20) && n < 512; n++)
			{
				BYTE *l = (BYTE *)(ULONG_PTR)(*(DWORD *)(lights + 0x44) + n * 0x110);
				if (*(short *)l && (*(WORD *)(l + 2) & 2) && (*(DWORD *)(l + 0x4c) != 0xffffffff))
					h2n_log("watch %6u light %u flags %04x tag %08x object %08x marker %d at %9.3f %9.3f %9.3f forward %6.3f %6.3f %6.3f\n", tick, n, *(WORD *)(l + 2), *(DWORD *)(l + 4),
						*(DWORD *)(l + 0x4c), (int)*(short *)(l + 0x54), *(float *)(l + 0x84), *(float *)(l + 0x88), *(float *)(l + 0x8c), *(float *)(l + 0xac), *(float *)(l + 0xb0), *(float *)(l + 0xb4));
			}
	}
	if (h2n_env_int("H2N_WATCHOBJ", 0))
	{
		/* H2N_WATCHOBJ=1: every object whose height changed since the last line (at most 8 a line): for watching things fall */
		static float was_z[2048];
		DWORD total = *(DWORD *)(objects + 0x20), shown = 0;
		for (DWORD k = 0; k < total && k < 2048; k++)
		{
			DWORD h = object_data + k * 12, o2;
			if (!(*(DWORD *)h & 0xffff)) { was_z[k] = 0; continue; }
			o2 = *(DWORD *)(h + 8);
			if (!game_pointer(o2)) continue;
			if (*(float *)(o2 + 0x6C) != was_z[k] && was_z[k] != 0 && shown < 8 && fabsf(*(float *)(o2 + 0x64)) > 20.f)
			{
				h2n_log("watch %6lu object %4lu kind %u tag %04lx z %10.4f vz %8.4f\n", tick, k, *(BYTE *)(h + 3), *(DWORD *)o2 & 0xffff, *(float *)(o2 + 0x6C), *(float *)(o2 + 0x90));
				shown++;
			}
			was_z[k] = *(float *)(o2 + 0x6C);
		}
	}
	for (DWORD i = 0; i < count; i++)
	{
		DWORD a = data + i * *(DWORD *)(pool + 0x24), unit, o;
		float *at, d;
		if (!(*(DWORD *)a & 0xffff)) continue;
		unit = *(DWORD *)(a + 0x18);
		if (unit == 0xffffffffu || (unit & 0xffff) >= *(DWORD *)(objects + 0x20)) continue;
		o = *(DWORD *)(object_data + (unit & 0xffff) * 12 + 8);
		if (!game_pointer(o)) continue;
		at = (float *)(o + 0x64);
		d = was_unit[i] == unit ? sqrtf((at[0] - was[i][0]) * (at[0] - was[i][0]) + (at[1] - was[i][1]) * (at[1] - was[i][1]) + (at[2] - was[i][2]) * (at[2] - was[i][2])) : -1.f;
		h2n_log("watch %6lu actor %3lu team %2ld unit %08lx at %8.2f %8.2f %8.2f went %6.2f\n", tick, i, (long)*(short *)(a + 0x24), unit, at[0], at[1], at[2], d);
		if (was_unit[i] != unit)
		{
			/* once per actor: the tags its record names, each with its class, for telling which character it is. A value is a tag's
			 * handle when the tag table (*0x547F00: +8 the entries of 16 bytes - class, handle, address, size - and +0x18 their
			 * count) holds that very value at the index in its low word. */
			char text[600]; int n = 0;
			DWORD table = *(volatile DWORD *)H2N_VA(0x547F00, 0x556d90), entries = game_pointer(table) ? *(DWORD *)(table + 8) : 0, tags = entries ? *(DWORD *)(table + 0x18) : 0;
			for (DWORD k = 0; game_pointer(entries) && k + 4 <= *(DWORD *)(pool + 0x24) && n < 560; k += 4)
			{
				DWORD v = *(DWORD *)(a + k), index = v & 0xffff;
				if (v != 0xffffffffu && index < tags && *(DWORD *)(entries + index * 16 + 4) == v)
				{
					const char *c = (const char *)(entries + index * 16);
					n += sprintf(text + n, " +%lx:%c%c%c%c:%04lx", k, c[3], c[2], c[1], c[0], index);
				}
			}
			text[n] = 0;
			h2n_log("watch %6lu actor %3lu is unit %08lx, object tag %04lx, tags in the actor:%s\n", tick, i, unit, *(DWORD *)o & 0xffff, text);
		}
		if (d > 0.02f) moving++; else if (d >= 0.f) standing++;
		was_unit[i] = unit; was[i][0] = at[0]; was[i][1] = at[1]; was[i][2] = at[2];
	}
	h2n_log("watch %6lu: %lu moving, %lu standing\n", tick, moving, standing);
}

/* (autotest) H2N_FIXEDSTEP=1: the vertical blanks come from the frames, not the clock - h2n_present makes exactly the ones a
 * frame waits for, at once - so each frame is exactly as much game time (1/60 s with H2N_HZ=60 and H2N_UNLOCK), however
 * long it really took: two runs of one script see the same game on the same frame, and their pictures can be compared. */
BOOL __stdcall h2n_SwitchToThread(void) __asm__("_SwitchToThread@0");
static int g_fixed_step = -1;
static int fixed_step(void) { if (g_fixed_step < 0) g_fixed_step = h2n_env_int("H2N_FIXEDSTEP", 0) ? 1 : 0; return g_fixed_step; }
/* (theatre, replay) how much game time each vertical blank of this frame is, in quarters of a blank: 4 normally, 0 while
   the replay is paused, 1 or 2 in slow motion, more when fast (see the theatre's section, before h2n_present). The game's
   clocks - its milliseconds (clock_read) and the sound's mix - go by these quarters, not by the blanks, so they keep with
   the game's own time whatever the speed: g_th_adjust sums each blank's quarters less 4 (0 at normal speed, so the clocks
   are then exactly as before). */
static volatile LONG g_th_q = 4, g_th_adjust;
static int g_th_on;                                     /* (the theatre runs: a replay under the fixed step) */
static void vblank_fire(void)
{
	struct vblank_data data;
	LONG q = g_th_q;
	if (q != 4) InterlockedExchangeAdd(&g_th_adjust, q - 4);   /* (before the game's count: a clock read that sees it moved sees this too) */
	data.vblank = (DWORD)InterlockedIncrement(&g_vblanks);
	data.flags = 0;
	if (g_swaps_shown != g_swaps_asked) { g_swaps_shown = g_swaps_asked; data.flags = 1; }   /* D3DVBLANK_SWAPDONE */
	data.swap = (DWORD)g_swaps_shown;
	if (g_callback) g_callback(&data);
	{ void __cdecl apu_game_vblank(double seconds); double s = 1.0 / (h2n_refresh > 0 ? h2n_refresh : 60); apu_game_vblank(q == 4 ? s : s * q * 0.25); }   /* (record / replay: the sound on the game's clock, apu.c; none while paused) */
}
/* (fixed step) a frame late by more than 250 ms gets a vertical blank from the clock only while the game's main thread is
 * waiting for one (in main_time_wait_for_vblank's spin): a frame that is only busy (loading part of the level) gets none.
 * Before, each 250 ms of a load added a vertical blank - 1/60 s of game time - so how long a load took on this PC changed
 * the game from there on, and a recording (H2N_RECORD) played back out of step after the first load. After 3 seconds one
 * is given whatever the thread does (it may be waiting some other way). */
extern void __fastcall h2n_wait_vblank_fn(void) __asm__("?main_time_wait_for_vblank@@YIXXZ");
extern int __fastcall h2n_wait_vblank_next(void) __asm__("?main_time_is_synced_to_vblank@@YI_NXZ");     /* (the function after it) */
static int main_busy_not_waiting(LONG late_ms)
{
	CONTEXT c;
	BOOL ok;
	static unsigned told;
	if (!g_main_thread || late_ms > 3000) return 0;
	memset(&c, 0, sizeof(c));
	c.ContextFlags = CONTEXT_CONTROL;
	if (SuspendThread(g_main_thread) == (DWORD)-1) return 0;
	ok = GetThreadContext(g_main_thread, &c);
	ResumeThread(g_main_thread);
	if (!ok || (c.Eip >= (DWORD)(ULONG_PTR)h2n_wait_vblank_fn && c.Eip < (DWORD)(ULONG_PTR)h2n_wait_vblank_next)) return 0;
	if (told++ < 8) h2n_log("       fixed step: no frame for %ld ms, but the game is busy (at %08lx), not waiting for a vertical blank: none given\n", late_ms, (unsigned long)c.Eip);
	return 1;
}

/* ---- (record / replay) the game's own loader thread in step with the frames ----
 * The game loads through a worker thread of its own (async.cpp: a work list, a semaphore that wakes the worker); the
 * main thread asks for work and looks for it done later, or waits for it (function_120d50: SwitchToThread until done),
 * or sits in a loading loop (draw, main_time_wait_for_vblank, look again) until it is. How far the worker got by the time
 * the main thread looks depends on the disk, so two runs of one recording came apart at the first load in a level.
 * With H2N_FIXEDSTEP and a recording or replay (H2N_RECORD / H2N_REPLAY; H2N_ASYNCSTEP=1/0 forces it on/off), the
 * worker is woken only at fixed points - each frame's end, a wait of the main thread for its work, a vertical blank a
 * loading loop waits for - and runs until its work list is empty before the game goes on. A loading loop is given
 * exactly the vertical blanks its wait asks for, not one each 250 ms. 1.0 only (the addresses below). */
#define ASYNC_THREAD    (*(HANDLE volatile *)0x4E0354u)              /* async_globals.thread */
#define ASYNC_SEMAPHORE (*(HANDLE volatile *)0x4E0360u)              /* async_globals.work_semaphore */
#define ASYNC_WORK_LIST (*(void *volatile *)0x4E28ECu)               /* async_globals.work_list (after 150 nodes of 0x40 bytes) */
#define GAME_VBLANKS    (*(volatile __int64 *)0x485AB0u)             /* main_time's VBLANK_COUNT */
#define GAME_LAST_FRAME (*(volatile __int64 *)0x4E6398u)             /* main_time's LAST_FRAME_VBLANK_COUNT */
static int g_async_step = -1;
static volatile LONG g_async_pending, g_async_flushes, g_async_timeouts;
static DWORD g_async_worker_tid, g_main_tid;
static BOOL (WINAPI *g_real_release)(HANDLE, LONG, LONG *);
static BOOL (WINAPI *g_real_switch)(void);
extern int h2n_v15;
/* (record/replay) the controllers' clock. function_124950 (the game's controller update, once a frame) times each held
   button with GetTickCount - the milliseconds a button has been down (its "held" counts, which the game reads to tell a
   tap from a hold) - so a replay saw a press held longer or shorter by the computer's speed. Its call is pointed here:
   the milliseconds of the vertical blanks the game has had, the same each time. */
extern char g_controller_update[] __asm__("?input_update_all@@YIXXZ");
extern char g_get_tick_count_thunk[] __asm__("_GetTickCount@0");
static __int64 g_tc_vblanks = -1;
static LONG g_tc_adjust;                                /* (theatre: g_th_adjust as the clock last read it) */
static DWORD g_tc_now = 0x10000000, g_tc_start = 0x10000000;
static volatile DWORD g_tc_extra;                       /* (milliseconds given to waits: see game_tick_count) */
static DWORD g_tc_spin, g_clock_tid;
#define CLOCK_SPIN 4000                                 /* (calls in one vertical blank before the clock moves by itself) */
static void clock_note_other_thread(void *from);
static DWORD clock_read(void *from, int waits);
static DWORD __stdcall game_tick_count(void) { return clock_read(__builtin_return_address(0), 1); }
static DWORD __stdcall pump_tick_count(void) { return clock_read(__builtin_return_address(0), 0); }   /* (the sound's pump, run again and again while a load is waited for - as often as the disk's speed makes: never a wait on the clock) */
/* (testing, H2N_CLOCKLOG=from,to) the game's clock reads of those ticks: where from and what they got, logged at the end */
static struct { int tick; void *from; DWORD v; } g_cl[4096]; static volatile LONG g_cl_n; static int g_cl_from = -2, g_cl_to;
int h2n_autotest_tick(void);
void h2n_clock_log_report(void);
static void clock_log(void *from, DWORD v)
{
	int t; LONG i;
	if (g_cl_from == -2) { const char *e = getenv("H2N_CLOCKLOG"); g_cl_from = -1; if (e && *e && sscanf(e, "%d,%d", &g_cl_from, &g_cl_to) != 2) g_cl_from = -1; }
	if (g_cl_from < 0) return;
	t = h2n_autotest_tick();
	if (t > g_cl_to) { static LONG done; if (!InterlockedExchange(&done, 1)) h2n_clock_log_report(); return; }
	if (t < g_cl_from) return;
	i = InterlockedIncrement(&g_cl_n) - 1;
	if (i < 4096) { g_cl[i].tick = t; g_cl[i].from = from; g_cl[i].v = v; }
}
void h2n_clock_log_report(void)
{
	LONG i, n = g_cl_n < 4096 ? g_cl_n : 4096;
	for (i = 0; i < n; i++) h2n_log("clocklog %d %08lx %08lx\n", g_cl[i].tick, (unsigned long)(ULONG_PTR)g_cl[i].from, (unsigned long)g_cl[i].v);
}
static DWORD clock_read_(void *from, int waits);
static DWORD clock_read(void *from, int waits) { DWORD v = clock_read_(from, waits); clock_log(from, v); return v; }
static DWORD g_live_off;                                /* (theatre in the menu) the clock while the game plays live: the computer's + this */
static DWORD clock_read_(void *from, int waits)
{
	int hz = h2n_refresh > 0 ? h2n_refresh : 60;
	__int64 v;
	if (g_async_step <= 0) return GetTickCount() + g_live_off;   /* (installed, but the game is not playing a film: the computer's clock, where the film's left it) */
	if (g_clock_tid && GetCurrentThreadId() != g_clock_tid)
	{	/* (another thread: the main thread's clock as it stands, never moved from here - what it reads depends on its timing) */
		clock_note_other_thread(from);
		return g_tc_now + g_tc_extra;
	}
	v = GAME_VBLANKS;
	{
	static void *last_from;
	if (!waits) from = NULL;
	if (from != last_from) { last_from = from; g_tc_spin = 0; }   /* (a wait on the clock reads it from one place, again and again: the main loop run many times in a blank while a map loads - as many as the disk's speed makes - reads it from many, and is no wait) */
	LONG adjust = g_th_adjust, da = adjust - g_tc_adjust;
	if (g_tc_vblanks >= 0 && (v > g_tc_vblanks || da))
	{	/* (at 60 a blank is 16 ms, as recordings made at 60 were; at another rate (H2N_HZ=120: 8.33) the fraction is carried, so
		   the game's milliseconds keep up with its blanks. (theatre) The blanks of a paused, slowed or hurried frame are worth
		   less or more of the game's time: da, in quarters of a blank - none while paused, so nothing the game times moves) */
		static unsigned __int64 frac;
		__int64 quarters = (v > g_tc_vblanks ? (v - g_tc_vblanks) * 4 : 0) + da;
		if (!da) { if (hz == 60) g_tc_now += (DWORD)((v - g_tc_vblanks) * 16); else { frac += (unsigned __int64)(v - g_tc_vblanks) * 1000u; g_tc_now += (DWORD)(frac / (unsigned)hz); frac %= (unsigned)hz; } }
		else if (quarters > 0)
		{
			if (hz == 60) g_tc_now += (DWORD)(quarters * 4);
			else { frac += (unsigned __int64)quarters * 250u; g_tc_now += (DWORD)(frac / (unsigned)hz); frac %= (unsigned)hz; }
		}
		g_tc_adjust = adjust;
		g_tc_spin = 0;
	}
	else if (waits && ++g_tc_spin > CLOCK_SPIN)
	{	/* (a loop that waits on the clock within one blank: a millisecond a call, so it ends, after the same calls each time) */
		static void *said[16]; static int n_said;
		int k;
		g_tc_extra++;
		for (k = 0; k < n_said && said[k] != from; k++) {}
		if (k == n_said && n_said < 16) { said[n_said++] = from; h2n_log("       fixed step: a loop waits on the game's clock within one blank, at %08lx (vblank %lu): it moves a millisecond a call\n", (unsigned long)(ULONG_PTR)from, (unsigned long)v); }
	}
	}
	g_tc_vblanks = v;
	return g_tc_now + g_tc_extra;
}
/* (record/replay) the sound system's clock too: sound_system_update_time (once a frame) moves the sound's time - what the
   fades, a looping sound's end and so the freeing of its slot run on - by GetTickCount, so a fast replay heard a sound
   end a tick sooner than the recording had, and the cosmetic random stream that the next sounds and particles draw from
   came apart. Its calls (and those of the functions that set the clock's base: the sound's start, unpause) are pointed
   at the same vertical-blank clock as the controllers'. */
extern char g_sound_update_time[] __asm__("?sound_system_update_time@@YIXXZ");
extern char g_sound_start[] __asm__("?sound_system_reset_for_map@@YIXXZ");
extern char g_sound_set_pause[] __asm__("?sound_system_pause_or_resume@@YIXJ@Z");
extern char g_sound_unpause[] __asm__("?sound_system_update@@YIXXZ");
extern char g_sound_reset[] __asm__("?sounds_after_load@@YGXK@Z");          /* (a map or zone load's reset: base = the clock, time = 0) */
extern char g_sound_pump[] __asm__("?sound_system_update_while_waiting@@YIXXZ");            /* (the sound's work while the game waits) */
extern char g_sound_stop[] __asm__("?sound_system_fade_out_and_stop_all@@YIXXZ");            /* (the sound stopped: 300 ms of the clock waited for the fades) */
extern char g_player_zone_timer[] __asm__("?player_predict_spawn_resources@@YIXJ@Z");    /* (a player's starting place's cluster asked for every 250 ms) */
static DWORD g_tc_wait;
static DWORD __stdcall wait_tick_count(void)           /* (a wait on the clock: a millisecond a call, so it ends the same each time) */
{
	return game_tick_count() + ++g_tc_wait;
}
static int tick_calls_to(char *code, unsigned size, void *to);
static int tick_calls_install(char *code, unsigned size) { return tick_calls_to(code, size, (void *)game_tick_count); }
static int tick_calls_to(char *code, unsigned size, void *to)   /* the GetTickCount calls in [code, code + size): how many were pointed */
{
	unsigned i;
	int n = 0;
	for (i = 0; i + 5 <= size; i++)
	{
		unsigned char *call = (unsigned char *)code + i;
		DWORD was;
		if (call[0] != 0xe8 || call + 5 + *(long *)(call + 1) != (unsigned char *)g_get_tick_count_thunk) continue;
		if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &was)) break;
		*(long *)(call + 1) = (long)((unsigned char *)to - (call + 5));
		VirtualProtect(call + 1, 4, was, &was);
		FlushInstructionCache(GetCurrentProcess(), call, 5);
		n++; i += 4;
	}
	return n;
}
/* (record / replay) every clock the game's own code reads, on the game's time. The calls above were the ones found
   to matter one at a time; the rest of the game (the caches' least-recently-used times, the streaming budgets, the
   loading screen, the menus' timers, the network's, the stats' and the cache partition's file times, time() for seeds)
   read the computer's clocks too, and any of them can make a replay part from its recording. So every call in the
   game's code (0x596000 up to the layer's own: main.o's first function) to GetTickCount, _time32,
   GetSystemTimeAsFileTime or GetLocalTime is pointed at the vertical-blank clock: the wall clock is a fixed day
   (2026-01-01 00:00 UTC) plus the game's milliseconds. H2N_REPLAYCLOCK=0: only the calls above.
   (Not here: the XBE's own code's KeTickCount - the sound library's - and the performance counter, read once to
   measure the processor's speed.) */
extern char g_layer_code_start[] __asm__("_h2n_scrub_stack");
extern char g_time32_thunk[] __asm__("__time32");
extern char g_time32_imp[] __asm__("__imp___time32");
extern char g_filetime_thunk[] __asm__("_GetSystemTimeAsFileTime@4");
extern char g_filetime_imp[] __asm__("__imp__GetSystemTimeAsFileTime@4");
extern char g_localtime_thunk[] __asm__("_GetLocalTime@4");
extern char g_localtime_imp[] __asm__("__imp__GetLocalTime@4");
extern char g_tick_count_imp[] __asm__("__imp__GetTickCount@0");
#define WALL_EPOCH_UNIX 1767225600u                     /* (2026-01-01 00:00:00 UTC) */
static ULONGLONG game_wall_filetime(void)
{
	DWORD ms = clock_read(NULL, 0) - g_tc_start;
	return ((ULONGLONG)WALL_EPOCH_UNIX + 11644473600ull) * 10000000ull + (ULONGLONG)ms * 10000ull;
}
static long __cdecl game_time32(long *out)
{
	if (g_async_step <= 0) return ((long (__cdecl *)(long *))*(void **)g_time32_imp)(out);
	long t = (long)(WALL_EPOCH_UNIX + (clock_read(NULL, 0) - g_tc_start) / 1000u);
	if (out) *out = t;
	return t;
}
static void __stdcall game_filetime(FILETIME *f)
{
	if (g_async_step <= 0) { ((void (__stdcall *)(FILETIME *))*(void **)g_filetime_imp)(f); return; }
	ULONGLONG t = game_wall_filetime();
	f->dwLowDateTime = (DWORD)t; f->dwHighDateTime = (DWORD)(t >> 32);
}
static void __stdcall game_localtime(SYSTEMTIME *st)
{
	FILETIME f;
	if (g_async_step <= 0) { ((void (__stdcall *)(SYSTEMTIME *))*(void **)g_localtime_imp)(st); return; }
	game_filetime(&f);
	if (!FileTimeToSystemTime(&f, st)) memset(st, 0, sizeof(*st));
}
static struct { void *from; LONG calls; } g_other_clock[16];
static volatile LONG g_other_clock_n;
static void clock_note_other_thread(void *from)       /* (the first 16 places other threads read the game's clock from: logged once each) */
{
	LONG i, n = g_other_clock_n;
	for (i = 0; i < n && i < 16; i++) if (g_other_clock[i].from == from) { InterlockedIncrement(&g_other_clock[i].calls); return; }
	if (n >= 16) return;
	i = InterlockedIncrement(&g_other_clock_n) - 1;
	if (i >= 16) return;
	g_other_clock[i].from = from; g_other_clock[i].calls = 1;
	h2n_log("       fixed step: the game's clock read by thread %lu from %08lx (another thread than the game's: it gets the game's time as it stands)\n", GetCurrentThreadId(), (unsigned long)(ULONG_PTR)from);
}
static int clock_calls_to(char *code, unsigned size, char *thunk, char *imp, void *to)   /* calls to thunk (E8) or through imp (FF 15) in [code, code + size), pointed at to */
{
	/* (each call made writable on its own: one protect over the whole code put the first page's protection back on all of
	   it, and took away the writes of another thread patching code at the same time - main.c at start) */
	unsigned char *at = (unsigned char *)code, *end = at + size;
	int n = 0;
	DWORD was;
	for (; at + 6 <= end; at++)
	{
		if (at[0] == 0xe8 && at + 5 + *(long *)(at + 1) == (unsigned char *)thunk)
		{
			if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &was)) continue;
			*(long *)(at + 1) = (long)((unsigned char *)to - (at + 5)); n++;
			VirtualProtect(at, 5, was, &was); FlushInstructionCache(GetCurrentProcess(), at, 5); at += 4;
		}
		else if (imp && at[0] == 0xff && at[1] == 0x15 && *(DWORD *)(at + 2) == (DWORD)(ULONG_PTR)imp)
		{
			if (!VirtualProtect(at, 6, PAGE_EXECUTE_READWRITE, &was)) continue;
			at[0] = 0xe8; *(long *)(at + 1) = (long)((unsigned char *)to - (at + 5)); at[5] = 0x90; n++;
			VirtualProtect(at, 6, was, &was); FlushInstructionCache(GetCurrentProcess(), at, 6); at += 5;
		}
	}
	return n;
}
static void game_clocks_install(void)
{
	const char *v = getenv("H2N_REPLAYCLOCK");
	char *from = (char *)0x596000u, *to = g_layer_code_start;
	unsigned size;
	int ticks, times, files, locals;
	if (v && *v && !atoi(v)) { h2n_log("       fixed step: H2N_REPLAYCLOCK=0: the rest of the game's clocks stay the computer's\n"); return; }
	if (to <= from || to - from > 0x800000 || (char *)g_sound_update_time < from || (char *)g_sound_update_time >= to || (char *)game_tick_count < to)
	{ h2n_log("       fixed step: the game's code was not where it was looked for (%p..%p): its other clocks stay the computer's\n", from, to); return; }
	size = (unsigned)(to - from);
	ticks = clock_calls_to(from, size, g_get_tick_count_thunk, g_tick_count_imp, (void *)game_tick_count);
	times = clock_calls_to(from, size, g_time32_thunk, g_time32_imp, (void *)game_time32);
	files = clock_calls_to(from, size, g_filetime_thunk, g_filetime_imp, (void *)game_filetime);
	locals = clock_calls_to(from, size, g_localtime_thunk, g_localtime_imp, (void *)game_localtime);
	h2n_log("       fixed step: every clock of the game's code on the game's time: %d GetTickCount, %d time(), %d file-time, %d local-time calls (the day: 2026-01-01 + the game's time)\n", ticks, times, files, locals);
}
extern volatile LONG h2n_last_read_ms;
static int io_stall_rule(void)          /* (H2N_IOSTALL=0: the watchdog's old rule, blanks given while the game waits on the disk) */
{
	static int on = -1;
	if (on < 0) { const char *v = getenv("H2N_IOSTALL"); on = !(v && *v && !atoi(v)); }
	return on;
}
/* (fixed step) geometry_cache_block_on_freed spins on async_count_pending_tasks until the loader's read of the block is
 * done: in the fixed step the loader works only at fixed points, and that loop is none (a map unloaded with a read under
 * way - a seek back - waited for the watchdog's 60 s). Its call made one: the loader's work done there first */
extern long __attribute__((fastcall)) game_async_count_pending(void) __asm__("?async_count_pending_tasks@@YIJXZ");
extern unsigned char game_geometry_block_on_freed[] __asm__("?geometry_cache_block_on_freed@@YGXJ@Z");
static void async_flush(void);
static long __attribute__((fastcall)) geometry_wait_pending(void)
{
	if (g_async_step > 0 && GetCurrentThreadId() == g_main_tid) async_flush();
	return game_async_count_pending();
}
static void geometry_wait_install(void)
{
	static int done;
	unsigned i;
	if (done) return;
	done = 1;
	for (i = 0; i + 5 <= 0xc0; i++)
	{
		unsigned char *call = game_geometry_block_on_freed + i;
		DWORD was;
		if (call[0] != 0xe8 || call + 5 + *(long *)(call + 1) != (unsigned char *)(void *)game_async_count_pending) continue;
		if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &was)) break;
		*(long *)(call + 1) = (long)((unsigned char *)(void *)geometry_wait_pending - (call + 5));
		VirtualProtect(call + 1, 4, was, &was);
		FlushInstructionCache(GetCurrentProcess(), call, 5);
		h2n_log("       fixed step: the geometry cache's wait for a freed block's read runs the loader's work (its call at %08lx)\n", (unsigned long)(ULONG_PTR)call);
		return;
	}
	h2n_log("       fixed step: WARNING: geometry_cache_block_on_freed's call of async_count_pending_tasks not found: a map unloaded during a read may wait 60 s\n");
}
static void controller_clock_install(void)
{
	int n;
	geometry_wait_install();
	g_tc_vblanks = GAME_VBLANKS; g_tc_adjust = g_th_adjust;
	if (tick_calls_install(g_controller_update, 0x30))
	{
		*(volatile DWORD *)0x4E61BCu = g_tc_now;    /* (its last update's time, on the same clock) */
		h2n_log("       fixed step: the controllers' held times count by the vertical blanks\n");
	}
	else h2n_log("       fixed step: the controllers' clock call was not found; held times stay on the computer's clock\n");
	n = tick_calls_install(g_sound_update_time, 0x200) + tick_calls_install(g_sound_start, 0x1a0) +
		tick_calls_install(g_sound_set_pause, 0xc0) + tick_calls_install(g_sound_unpause, 0x220) +
		tick_calls_install(g_sound_reset, 0x1c0) + tick_calls_to(g_sound_pump, 0x90, (void *)pump_tick_count) + tick_calls_to(g_sound_stop, 0x1a0, (void *)wait_tick_count) +
		tick_calls_install(g_player_zone_timer, 0xa0);
	{
		DWORD sound = *(volatile DWORD *)0x4E6380u;   /* (the sound system: its clock's last reading, +0x80, on the same clock) */
		if (sound >= 0x10000u) *(volatile DWORD *)(sound + 0x80) = g_tc_now;
	}
	h2n_log("       fixed step: the sound's clock counts by the vertical blanks (%d calls)\n", n);
	g_tc_start = g_tc_now;
	game_clocks_install();
}
/* (record/replay) the game's second seed (g_4e7408 +4: seeded from the time, drawn by the camera's shake, the draw's filters,
   the wind) set again at each frame's end from the game's own seed, its tick and the frame in that tick: what draws from
   it in the next frame draws the same numbers in a replay */
/* (record/replay) the game state's modules (g_46e320, called around a load) come to name the XBE's own copy of the sound reset
   (0x1264c0: its clock's base = the computer's GetTickCount, so a zone's load put the sound's time out by the computer's
   uptime): the compiled one (its clock call pointed at the blanks, controller_clock_install) instead - looked at each frame */
static void sound_reset_module_fix(void)
{
	volatile DWORD *mod = (volatile DWORD *)0x46E320u;
	int k;
	for (k = 0; k < 30; k++)
		if (mod[k] == 0x1264C0u)
		{
			DWORD was;
			if (VirtualProtect((void *)&mod[k], 4, PAGE_READWRITE, &was)) { mod[k] = (DWORD)g_sound_reset; VirtualProtect((void *)&mod[k], 4, was, &was); }
			h2n_log("       fixed step: the game state's module %d named the XBE's sound reset; the compiled one now\n", k);
		}
}
static void copy_trace(void)       /* (record / replay, H2N_COPYTRACE=1) the map copy into the cache partition: its steps, by frame */
{
	static int on = -1;
	static LONG last_state = -1, last_buffer = -1, last_mb = -1;
	static char last_map[64], last_queued[64];
	const unsigned char *g = (const unsigned char *)0x55B4F0u;
	LONG state, buffer, done, mb;
	const char *map, *queued;
	if (on < 0) { const char *v = getenv("H2N_COPYTRACE"); on = v && atoi(v); }
	if (!on) return;
	state = *(volatile LONG *)(g + 0x814); done = g[0x81c]; buffer = *(volatile LONG *)(g + 0x828) != 0;
	mb = *(volatile LONG *)(g + 0x808) >> 24;      /* (each 16 MB copied) */
	map = (const char *)g + 0x934; queued = (const char *)g + 0xa38;
	if ((state != last_state && !(state >= 11 && state <= 15 && last_state >= 11 && last_state <= 15)) || buffer != last_buffer || mb != last_mb ||
		strncmp(map, last_map, 63) || strncmp(queued, last_queued, 63))
	{
		h2n_log("       copy: frame %u vblank %lu state %ld done %ld buffer %ld copied %ld of %lu map '%.60s' queued '%.60s'\n", h2n_frames(), (unsigned long)GAME_VBLANKS,
			state, done, buffer, *(volatile LONG *)(g + 0x808), (unsigned long)*(volatile DWORD *)(g + 0x80c), map, queued);
		last_state = state; last_buffer = buffer; last_mb = mb;
		strncpy(last_map, map, 63); strncpy(last_queued, queued, 63);
	}
}
static void local_seed_reset(void)
{
	copy_trace();
	sound_reset_module_fix();
	static DWORD last_tick = 0xffffffffu, frame;
	DWORD g = *(volatile DWORD *)0x4E7408u, t = *(volatile DWORD *)0x510C54u, tick, h;
	if (g < 0x10000u || t < 0x10000u) return;
	tick = *(volatile DWORD *)(t + 8);
	if (tick != last_tick) { last_tick = tick; frame = 0; }
	h = (*(volatile DWORD *)g ^ 0x9E3779B9u) * 0x85EBCA6Bu;
	h = (h ^ tick) * 0xC2B2AE35u;
	h = (h ^ (frame++ << 20)) * 0x27D4EB2Fu;
	*(volatile DWORD *)(g + 4) = h ^ (h >> 15);
}
/* (record / replay, before each tick: interp.c h2n_ip_tick_before) the local seed as a 60 Hz run's tick finds it - the
 * second frame's end reseeding (frame 1 of the tick) - whatever the frame rate: the tick draws on it too (a dialogue
 * line's permutation, 0x20f2d0 -> sound_choose_permutation), and at 120 Hz the frame before a tick is the tick's fourth.
 * Off by default (H2N_SEED_TICK=1: on): per-frame code sometimes draws on the seed between a frame's end and the tick,
 * so it changes a 60 Hz run (Outskirts from tick 2987); a per-tick recording keeps the tick's own seed instead (input.c). */
static int async_step(void);
void __cdecl h2n_local_seed_tick(void)
{
	static int on = -1;
	DWORD g = *(volatile DWORD *)0x4E7408u, t = *(volatile DWORD *)0x510C54u, h;
	if (on < 0) on = h2n_env_int("H2N_SEED_TICK", 0) ? 1 : 0;
	if (!on || !async_step() || g < 0x10000u || t < 0x10000u) return;
	h = (*(volatile DWORD *)g ^ 0x9E3779B9u) * 0x85EBCA6Bu;
	h = (h ^ *(volatile DWORD *)(t + 8)) * 0xC2B2AE35u;
	h = (h ^ (1u << 20)) * 0x27D4EB2Fu;
	*(volatile DWORD *)(g + 4) = h ^ (h >> 15);
}
/* (main.c, just before the game's entry) the fixed step's first look, and its patching of the game's code, on the main
 * thread once main.c's own patching is done: the first ReleaseSemaphore / SwitchToThread of a layer thread (these are this
 * program's for all its code) used to start it while main.c still patched code, and a write of one faulted (rarely) */
static volatile LONG g_async_allowed;
static int async_step(void);
void h2n_async_step_start(void) { g_async_allowed = 1; async_step(); }
static int async_step(void)
{
	static volatile LONG once;   /* (first asked for by whichever thread gets here first: the others wait for the answer) */
	if (g_async_step < 0 && !g_async_allowed) return 0;
	if (g_async_step < 0 && InterlockedCompareExchange(&once, 1, 0) != 0) { while (g_async_step < 0) Sleep(0); }
	if (g_async_step < 0)
	{
		const char *force = getenv("H2N_ASYNCSTEP");
		HMODULE k = GetModuleHandleA("kernel32.dll");
		g_real_release = (void *)GetProcAddress(k, "ReleaseSemaphore");
		g_real_switch = (void *)GetProcAddress(k, "SwitchToThread");
		g_async_step = force && *force ? atoi(force) != 0 : fixed_step() && (getenv("H2N_RECORD") || getenv("H2N_REPLAY"));
		if (h2n_v15 || !g_real_release || !g_real_switch) g_async_step = 0;
		if (g_async_step) h2n_log("       fixed step: the game's loader thread works only at fixed points (each frame's end, the game's waits for it)\n");
		if (g_async_step) controller_clock_install();
	}
	return g_async_step;
}
int h2n_async_step(void) { return async_step(); }
/* (input.c, interp.c) the fixes that keep the frame rate and the smoothing out of the game's ticks - the view shake's own
 * seed, the stack cleared before each tick, every object's render-only parts: on in a replay (the fixed step) and in any
 * recording, a film made in normal play too - a recording made without them is not what its replay does */
int h2n_rec_leakfix(void) { int __cdecl h2n_rec_live(void); return async_step() || h2n_rec_live(); }
static void async_flush(void)
{
	LONG n = InterlockedExchange(&g_async_pending, 0);
	DWORD start = GetTickCount();
	HANDLE semaphore = ASYNC_SEMAPHORE;
	if (n && semaphore) g_real_release(semaphore, n, NULL);
	if (!ASYNC_WORK_LIST) return;
	InterlockedIncrement(&g_async_flushes);
	while (ASYNC_WORK_LIST)
	{
		if (GetTickCount() - start > 3000)
		{
			if (InterlockedIncrement(&g_async_timeouts) <= 5) h2n_log("       fixed step: the game's loader still had work after 3 s; going on (the run may not repeat exactly)\n");
			return;
		}
		g_real_switch();
	}
}
BOOL __stdcall h2n_ReleaseSemaphore(HANDLE h, LONG count, LONG *previous) __asm__("_ReleaseSemaphore@12");
BOOL __stdcall h2n_ReleaseSemaphore(HANDLE h, LONG count, LONG *previous)
{
	if (async_step() && h && h == ASYNC_SEMAPHORE)
	{
		if (!g_async_worker_tid && ASYNC_THREAD) g_async_worker_tid = GetThreadId(ASYNC_THREAD);
		if (GetCurrentThreadId() != g_async_worker_tid)                        /* (the worker putting work back: at once) */
		{
			if (previous) *previous = 0;
			InterlockedExchangeAdd(&g_async_pending, count);
			return TRUE;
		}
	}
	if (!g_real_release) g_real_release = (void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "ReleaseSemaphore");
	return g_real_release(h, count, previous);
}
BOOL __stdcall h2n_SwitchToThread(void) __asm__("_SwitchToThread@0");
BOOL __stdcall h2n_SwitchToThread(void)
{
	if (g_async_step < 0) async_step();
	if (g_async_step > 0 && g_async_pending && GetCurrentThreadId() == g_main_tid) async_flush();   /* (the main thread waits for its work: function_120d50) */
	if (!g_real_switch) g_real_switch = (void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SwitchToThread");
	return g_real_switch();
}
static int main_in_vblank_wait(void)
{
	CONTEXT c;
	BOOL ok;
	if (!g_main_thread) return 0;
	memset(&c, 0, sizeof(c));
	c.ContextFlags = CONTEXT_CONTROL;
	if (SuspendThread(g_main_thread) == (DWORD)-1) return 0;
	ok = GetThreadContext(g_main_thread, &c);
	ResumeThread(g_main_thread);
	return ok && c.Eip >= (DWORD)(ULONG_PTR)h2n_wait_vblank_fn && c.Eip < (DWORD)(ULONG_PTR)h2n_wait_vblank_next;
}
static DWORD main_eip(void)
{
	CONTEXT c;
	BOOL ok;
	if (!g_main_thread) return 0;
	memset(&c, 0, sizeof(c));
	c.ContextFlags = CONTEXT_CONTROL;
	if (SuspendThread(g_main_thread) == (DWORD)-1) return 0;
	ok = GetThreadContext(g_main_thread, &c);
	ResumeThread(g_main_thread);
	return ok ? c.Eip : 0;
}
/* (record / replay) the cache copy's wait for its buffer: it spins until the loader thread has finished with it, and the
   loader works only at fixed points - this spin is one (its work done at once, no vertical blank given) */
extern char g_cache_copy_reclaim[] __asm__("?cache_copy_buffer_reclaim@@YGXJJ@Z");
static int main_in_loader_spin(DWORD eip)
{
	return eip >= (DWORD)(ULONG_PTR)g_cache_copy_reclaim && eip < (DWORD)(ULONG_PTR)g_cache_copy_reclaim + 0x40;
}
static unsigned __int64 main_cpu(void)                 /* (100 ns units the game's main thread has run) */
{
	FILETIME c, e, k, u;
	if (!g_main_thread || !GetThreadTimes(g_main_thread, &c, &e, &k, &u)) return 0;
	return (((unsigned __int64)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((unsigned __int64)u.dwHighDateTime << 32) | u.dwLowDateTime);
}
static DWORD WINAPI vblank_thread(void *unused)
{
	LARGE_INTEGER now;
	LONGLONG period, next;
	(void)unused;
	QueryPerformanceCounter(&now);
	period = g_vb_period;                                  /* 59.94 Hz, or (H2N_UNLOCK) the display's */
	next = now.QuadPart + period;
	for (;;)
	{
		struct vblank_data data;
		if (g_vb_period != period) { next += g_vb_period - period; period = g_vb_period; }
		for (;;)
		{
			QueryPerformanceCounter(&now);
			if (now.QuadPart >= next) break;
			if ((next - now.QuadPart) * 1000 / g_frequency.QuadPart > 2) Sleep(1); else h2n_SwitchToThread();
		}
		next += period;
		if (now.QuadPart - next > period * 4) next = now.QuadPart + period;      /* fell far behind (a debugger, a stall): start over */
		if (fixed_step())                                   /* (the frames make the vertical blanks: h2n_present) */
		{
			static DWORD ticks, fired;
			data.vblank = ++ticks;                          /* (only paces the watchdog below) */
			if (async_step())
			{
				/* (record / replay) a loading loop waiting for a vertical blank: its loader's work done, then exactly the blanks it waits for */
				LONG late = (LONG)GetTickCount() - g_last_frame_ms;
				/* After 5 s without a frame a blank is given whatever the game waits in - but only while its main thread is
				   idle (it ran less than half of the last second): a long busy stretch (the level's load copying the map
				   into the cache partition, cache_copy_buffer_reclaim) took one blank each 5 s, as many as this PC's speed
				   made, and the level then started on another frame than in the recording. After 60 s, one regardless. */
				static unsigned __int64 cpu_mark;
				static DWORD mark_at;
				static int stalled;
				if (late <= 30 || !mark_at) { cpu_mark = main_cpu(); mark_at = GetTickCount(); stalled = 0; }
				if (late > 30 && (g_async_pending || ASYNC_WORK_LIST) && main_in_loader_spin(main_eip()))
				{
					static unsigned spins;
					if (spins++ < 4) h2n_log("       fixed step: the game waits for the loader's cache copy: its work done (no blank given)\n");
					if (spins <= 8 && getenv("H2N_SPINSTACK") && atoi(getenv("H2N_SPINSTACK")))
					{	/* (who asked for the copy's buffer back: the main thread's calls, and where the copy and the frames stood) */
						char why[160];
						snprintf(why, sizeof(why), "loader spin %u at vertical blank %lu (game %lu, last frame %lu); the main thread is here", spins,
							(unsigned long)g_vblanks, (unsigned long)GAME_VBLANKS, (unsigned long)GAME_LAST_FRAME);
						h2n_report_thread(g_main_thread, why);
					}
					async_flush();
				}
				else if (late > 5000 && GetTickCount() - mark_at >= 1000)
				{
					unsigned __int64 cpu = main_cpu();
					DWORD span = GetTickCount() - mark_at;
					stalled = cpu - cpu_mark < (unsigned __int64)span * 10000 / 2 || late > 60000;
					if (stalled && late <= 60000 && io_stall_rule() && (LONG)GetTickCount() - h2n_last_read_ms < 5000)
					{	/* (idle, but reading the disk: a load from a slow or cold disk, not a wait for a blank - the blanks it
						   was given made the level start on a later blank, by the disk's speed) */
						static unsigned said;
						if (said++ < 4) h2n_log("       fixed step: %ld ms without a frame, the game waiting on the disk: no blank given\n", late);
						stalled = 0;
					}
					if (!stalled && fired < 40 && (late / 1000) % 5 == 0) h2n_log("       fixed step: %ld ms without a frame, the game busy (at %08lx): no blank given\n", late, (unsigned long)main_eip());
					cpu_mark = cpu; mark_at = GetTickCount();
				}
				static int guard = -1;
				if (guard < 0) guard = h2n_env_int("H2N_SWAPGUARD", 1);   /* (H2N_SWAPGUARD=0: the old rule, to show the fault) */
				if (guard && g_main_swapping && late > 30)
				{
					static unsigned said; static LONG told_at;
					if (late > 1000 && told_at != g_last_frame_ms && said++ < 20) { told_at = g_last_frame_ms; h2n_log("       fixed step: over a second without a frame, its present held (another desktop?): no blank given while it is\n"); }
				}
				else if (g_last_frame_ms && late > 30 && (GAME_VBLANKS < GAME_LAST_FRAME - 1 || (late > 5000 && stalled)) && (main_in_vblank_wait() || (late > 5000 && stalled)))
				{
					async_flush();
					{ int __cdecl h2n_autotest_tick(void); int lt = h2n_autotest_tick(); if (fired++ < 8 || (fired % 500) == 0 || lt >= 0) h2n_log("       fixed step: a loading wait; vertical blank %lu given (%lu so far, level tick %d, frame %u, %ld ms late, the game's blanks %ld, its last frame's %ld)%s\n", (unsigned long)g_vblanks + 1, (unsigned long)fired, lt, g_frames, late, (long)GAME_VBLANKS, (long)GAME_LAST_FRAME, late > 5000 ? " - after 5 s without a frame, the game idle" : ""); }
					vblank_fire();
					SetEvent(g_tick);
				}
				goto watchdog;
			}
			if (g_last_frame_ms && (LONG)GetTickCount() - g_last_frame_ms > 250 && (ticks % 15) == 0 && !main_busy_not_waiting((LONG)GetTickCount() - g_last_frame_ms))
			{
				/* a frame that waits for a vertical blank without presenting one would wait for ever: give it one */
				if (fired++ < 8 || (fired % 100) == 0) h2n_log("       fixed step: no frame for %ld ms; vertical blank %lu given by the clock (%lu so far)\n", (LONG)GetTickCount() - g_last_frame_ms, (unsigned long)g_vblanks + 1, (unsigned long)fired);
				vblank_fire();
				SetEvent(g_tick);
			}
			goto watchdog;
		}
		data.vblank = (DWORD)InterlockedIncrement(&g_vblanks);
		if (g_vb_lock && (data.vblank % 30) == 0) next = vb_lock(next, period);
		data.flags = 0;
		if (g_swaps_shown != g_swaps_asked) { g_swaps_shown = g_swaps_asked; data.flags = 1; }   /* D3DVBLANK_SWAPDONE */
		data.swap = (DWORD)g_swaps_shown;
		h2n_scrub_stack(0x4000);
		if (g_callback) g_callback(&data);
		SetEvent(g_tick);
	watchdog:
		if (g_main_thread && g_main_stack_top && (data.vblank % 3) == 0)
		{
			/* (s10p) a runaway recursion fills the main thread's 16 MB stack in well under a second and dies where nothing
			   can report it: look ten times a second, and stop with the stop file while 4 MB are still free */
			CONTEXT c;
			memset(&c, 0, sizeof(c));
			c.ContextFlags = CONTEXT_CONTROL;
			if (SuspendThread(g_main_thread) != (DWORD)-1)
			{
				BOOL ok = GetThreadContext(g_main_thread, &c);
				ResumeThread(g_main_thread);
				if (ok && g_main_stack_top > c.Esp && g_main_stack_top - c.Esp > (12u << 20))
				{
					h2n_report_thread(g_main_thread, "the main thread has used 12 MB of its stack (a call that never returns?); it is here");
					h2n_write_stop_file(NULL, "the main thread's stack is nearly used up");
					h2n_log("\n*** stopped: the main thread's stack is nearly used up (eip %08lx, esp %08lx)\n", c.Eip, c.Esp);
					ExitProcess(3);
				}
			}
		}
		if (g_main_thread && (data.vblank % 60) == 0)
		{
			/* the watchdog: if the game stops presenting frames, say where its main thread is */
			static unsigned reported;
			LONG idle = (LONG)GetTickCount() - g_last_frame_ms;
			if (g_last_frame_ms && idle > 5000 && idle / 5000 != (LONG)reported)
			{
				InterlockedIncrement(&g_reporting);
				char why[120];
				reported = (unsigned)(idle / 5000);
				snprintf(why, sizeof(why), "no frame presented for %ld s; the main thread is here", idle / 1000);
				h2n_report_thread(g_main_thread, why);
				h2n_files_report();
				InterlockedDecrement(&g_reporting);
			}
			if (g_window_open && g_last_frame_ms && idle > 90000)
			{
				h2n_report_thread(g_main_thread, "no frame presented for 90 seconds; the main thread is here");
				h2n_write_stop_file(NULL, "no frame presented");
				h2n_log("\n=== stopping: the game has not presented a frame for 90 seconds; %u frames presented in all ===\n", g_frames);
				h2n_pad_rumble_stop();
				ExitProcess(0);
			}
			if (g_run_seconds && h2n_seconds() > g_run_seconds + 30.0)
			{
				h2n_report_thread(g_main_thread, "the time limit passed with no frame being presented; the main thread is here");
				h2n_write_stop_file(NULL, "no frame presented");
				h2n_log("\n=== test build: stopping, %u frames presented in all ===\n", g_frames);
				h2n_pad_rumble_stop();
				ExitProcess(0);
			}
		}
	}
	return 0;
}
static void __cdecl timing_init(void)
{
	HMODULE winmm = LoadLibraryA("winmm.dll");
	FARPROC begin = winmm ? GetProcAddress(winmm, "timeBeginPeriod") : NULL;
	const char *seconds = getenv("H2N_SECONDS");
	if (begin) ((UINT (WINAPI *)(UINT))begin)(1);
	if (seconds) g_run_seconds = (unsigned)atoi(seconds);
	QueryPerformanceFrequency(&g_frequency);
	QueryPerformanceCounter(&g_started);
	g_vb_period = g_frequency.QuadPart * 1001 / 60000;     /* the console's 59.94 Hz */
	g_tick = CreateEventA(NULL, FALSE, FALSE, NULL);
	CloseHandle(h2n_start_thread(vblank_thread, NULL));
}
__attribute__((section(".CRT$XCD"), used)) static void (__cdecl *const timing_init_entry)(void) = timing_init;

void __cdecl h2n_vblank_set_callback(void *callback)
{
	g_callback = (void (__cdecl *)(struct vblank_data *))callback;
	h2n_log("[%4u] the game registered its vertical-blank callback\n", h2n_next_sequence());
}
unsigned h2n_run_seconds(void)
{
	return g_run_seconds;
}
void h2n_watch_main_thread(void)
{
	DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
	{ volatile DWORD here = 0; g_main_stack_top = (DWORD)(ULONG_PTR)&here; }
	g_last_frame_ms = (LONG)GetTickCount();
}
/* something new happened (a line was logged, a file was read or written): a quiet run can end early, a busy one
   runs on to the limit */
void h2n_note_activity(void)
{
	if (!g_reporting) InterlockedExchange(&g_last_activity_ms, (LONG)GetTickCount());
}

double h2n_seconds(void)
{
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	return (double)(now.QuadPart - g_started.QuadPart) / (double)g_frequency.QuadPart;
}
static void print_counters(const char *label, const unsigned *counters, unsigned count, unsigned divide)
{
	char names[400], *name, *context = NULL;
	unsigned i = 0;
	snprintf(names, sizeof(names), "%s", h2n_d3d_counter_names);
	h2n_log("%s", label);
	for (name = strtok_r(names, ",", &context); name && i < count; name = strtok_r(NULL, ",", &context), i++)
		if (counters[i]) h2n_log(" %s %u", name, divide ? counters[i] / divide : counters[i]);
	h2n_log("\n");
}
/* ---- s9q: where a frame's time goes (every 5 s in the log: "frame time ..."). Points the game's main loop passes, in
 * order (h2n_perf, from the source's and the layer's own hooks); a segment is counted when both its ends were passed in
 * the frame. Performance counter reads only - nothing is waited for or changed. ---- */
enum { PF_START, PF_UPDATE, PF_TICKS_END, PF_CAMERAS, PF_DRAW, PF_WAIT0, PF_WAIT1, PF_SWAP, PF_PRESENT0, PF_PRESENT1, PF_VBLANK, PF_END, PF_POINTS };
static LONGLONG g_pf_at[PF_POINTS];
static unsigned g_pf_seen;
static double g_pf_sum[PF_POINTS], g_pf_max[PF_POINTS], g_pf_frame_sum, g_pf_frame_max;
static unsigned g_pf_frames, g_pf_ticks, g_pf_refresh[5];
static LONG g_pf_last_vblanks;
void __cdecl h2n_perf(int point)
{
	LARGE_INTEGER now;
	if (point < 0 || point >= PF_POINTS) return;
	QueryPerformanceCounter(&now);
	g_pf_at[point] = now.QuadPart; g_pf_seen |= 1u << point;
}
void __cdecl h2n_perf_tick(void) { g_pf_ticks++; }
double h2n_ip_cost_ms(int reset);
static FILE *g_frametimes;
int __cdecl h2n_autotest_tick(void);
static void perf_frame_end(void)
{
	static const int seg[][2] = { { PF_START, PF_UPDATE }, { PF_UPDATE, PF_TICKS_END }, { PF_TICKS_END, PF_CAMERAS }, { PF_CAMERAS, PF_DRAW },
		{ PF_DRAW, PF_WAIT0 }, { PF_WAIT0, PF_WAIT1 }, { PF_WAIT1, PF_SWAP }, { PF_SWAP, PF_PRESENT0 }, { PF_PRESENT0, PF_PRESENT1 },
		{ PF_PRESENT1, PF_VBLANK }, { PF_VBLANK, PF_END } };
	LONG vb = g_vblanks, d = vb - g_pf_last_vblanks;
	unsigned i;
	double f = 1000.0 / (double)g_frequency.QuadPart, total;
	h2n_perf(PF_END);
	g_pf_last_vblanks = vb;
	if (g_pf_seen & 1u)
	{
		for (i = 0; i < sizeof(seg) / sizeof(seg[0]); i++)
			if ((g_pf_seen >> seg[i][0] & 1u) && (g_pf_seen >> seg[i][1] & 1u) && g_pf_at[seg[i][1]] >= g_pf_at[seg[i][0]])
			{
				double ms = (double)(g_pf_at[seg[i][1]] - g_pf_at[seg[i][0]]) * f;
				g_pf_sum[i] += ms; if (ms > g_pf_max[i]) g_pf_max[i] = ms;
			}
		total = (double)(g_pf_at[PF_END] - g_pf_at[PF_START]) * f;
		{
			/* (autotest) H2N_FRAMETIMES=file: every frame's time, by frame number, for comparing two runs frame by frame */
			static int open_tried;
			if (!open_tried++)
			{
				const char *path = getenv("H2N_FRAMETIMES");
				if (path && *path && (g_frametimes = h2n_real_fopen(path, "w")) != NULL)
				{
					setvbuf(g_frametimes, NULL, _IOFBF, 1 << 16);
					fprintf(g_frametimes, "frame,tick,total_ms,draw_ms\n");
				}
			}
			if (g_frametimes)
			{
				double draw = (g_pf_seen >> PF_DRAW & 1u) && (g_pf_seen >> PF_WAIT0 & 1u) && g_pf_at[PF_WAIT0] >= g_pf_at[PF_DRAW]
					? (double)(g_pf_at[PF_WAIT0] - g_pf_at[PF_DRAW]) * f : 0.0;
				fprintf(g_frametimes, "%u,%d,%.3f,%.3f\n", g_frames + 1, h2n_autotest_tick(), total, draw);
			}
		}
		g_pf_frame_sum += total; if (total > g_pf_frame_max) g_pf_frame_max = total;
		{
			/* (hitch) this frame's parts, for gfx9.c's line about a long frame (H2N_HITCH) */
			extern void __cdecl h2n_gfx_hitch(double total, const char *parts);
			static const char *names[] = { "before update", "ticks", "frame update", "cameras", "draw", "game's wait", "after it",
				"our copy + limiter", "Present", "to refresh", "refresh wait" };
			char parts[400];
			int n = 0;
			parts[0] = 0;
			if (total >= 15.0)
				for (i = 0; i < sizeof(seg) / sizeof(seg[0]) && n < (int)sizeof(parts) - 40; i++)
					if ((g_pf_seen >> seg[i][0] & 1u) && (g_pf_seen >> seg[i][1] & 1u) && g_pf_at[seg[i][1]] >= g_pf_at[seg[i][0]])
					{
						double ms = (double)(g_pf_at[seg[i][1]] - g_pf_at[seg[i][0]]) * f;
						if (ms >= 0.5) n += snprintf(parts + n, sizeof(parts) - n, "%s%s %.1f", n ? ", " : "", names[i], ms);
					}
			h2n_gfx_hitch(total, total >= 15.0 ? parts : NULL);
		}
		g_pf_frames++;
		if (d >= 1) g_pf_refresh[d >= 5 ? 4 : d - 1]++;
	}
	g_pf_seen = 0;
	g_pf_at[PF_START] = g_pf_at[PF_END]; g_pf_seen = 1u;                      /* the next frame starts here */
}
static void perf_report(void)
{
	unsigned n = g_pf_frames ? g_pf_frames : 1, i;
	if (!g_pf_frames) return;
	h2n_log("       frame time (ms, average / slowest of %u frames): all %.2f / %.2f = before the game's update %.2f / %.2f, ticks %.2f / %.2f (%u ticks), "
		"frame update %.2f / %.2f, cameras %.2f / %.2f, draw %.2f / %.2f, the game's own wait %.2f / %.2f, after it %.2f / %.2f, our picture's copy %.2f / %.2f, "
		"Direct3D 9's Present %.2f / %.2f, to the refresh %.2f / %.2f, the refresh wait %.2f / %.2f; in-between frames %.2f a frame; "
		"frames lasting 1 refresh %u, 2 %u, 3 %u, 4 %u, more %u\n",
		g_pf_frames, g_pf_frame_sum / n, g_pf_frame_max, g_pf_sum[0] / n, g_pf_max[0], g_pf_sum[1] / n, g_pf_max[1], g_pf_ticks,
		g_pf_sum[2] / n, g_pf_max[2], g_pf_sum[3] / n, g_pf_max[3], g_pf_sum[4] / n, g_pf_max[4], g_pf_sum[5] / n, g_pf_max[5],
		g_pf_sum[6] / n, g_pf_max[6], g_pf_sum[7] / n, g_pf_max[7], g_pf_sum[8] / n, g_pf_max[8], g_pf_sum[9] / n, g_pf_max[9],
		g_pf_sum[10] / n, g_pf_max[10], h2n_ip_cost_ms(1) / n, g_pf_refresh[0], g_pf_refresh[1], g_pf_refresh[2], g_pf_refresh[3], g_pf_refresh[4]);
	{
		extern void __cdecl h2n_gfx_perf_report(unsigned frames, double draw_ms);
		h2n_gfx_perf_report(g_pf_frames, g_pf_sum[4] / n);      /* (s9r: the draw's own parts, gfx9.c) */
	}
	for (i = 0; i < PF_POINTS; i++) { g_pf_sum[i] = 0; g_pf_max[i] = 0; }
	g_pf_frame_sum = g_pf_frame_max = 0; g_pf_frames = 0; g_pf_ticks = 0;
	for (i = 0; i < 5; i++) g_pf_refresh[i] = 0;
}

/* called for every frame the game presents; waits for the vertical blank the way the console's swap does */
/* H2N_POKE=<address>:<byte>@<frame>[,...] (hex address and byte, decimal frame): when that frame has been presented,
   the byte is stored at the address. For experiments: setting one of the game's own request flags (they live in the
   retail data, at retail's addresses) to see a path the run would not otherwise take. */
static struct poke { DWORD address; BYTE value; unsigned frame; } g_pokes[8];
static int g_poke_count = -1;
static void pokes_apply(unsigned frame)
{
	if (g_poke_count < 0)
	{
		const char *list = getenv("H2N_POKE");
		g_poke_count = 0;
		while (list && *list && g_poke_count < 8)
		{
			char *end;
			struct poke *p = &g_pokes[g_poke_count];
			p->address = strtoul(list, &end, 16);
			if (*end != ':') break;
			p->value = (BYTE)strtoul(end + 1, &end, 16);
			p->frame = *end == '@' ? strtoul(end + 1, &end, 10) : 1;
			g_poke_count++;
			list = *end ? end + 1 : end;
		}
	}
	for (int i = 0; i < g_poke_count; i++)
		if (g_pokes[i].frame == frame && !IsBadWritePtr((void *)(ULONG_PTR)g_pokes[i].address, 1))
		{
			h2n_log("H2N_POKE: frame %u, storing %02x at %08lx (it held %02x)\n", frame, g_pokes[i].value, g_pokes[i].address, *(BYTE *)(ULONG_PTR)g_pokes[i].address);
			*(volatile BYTE *)(ULONG_PTR)g_pokes[i].address = g_pokes[i].value;
		}
}

static unsigned g_counter_count;
/* s9s: the movies. The game's movie player keeps its state at 0x4e9188 (s_bink_globals, unknown_01e930.cpp; +0xc the
   movie, +8 the flags it was started with, +0x10/+0x12 its size) and the movie is retail's Bink library's (s_bink_movie: +8
   frames, +0xc the frame it is on, +0x14/+0x18 the frame rate). Read only, on the main thread (the game opens and closes
   movies there too): a line when one starts, every 5 s while it plays, and when it is closed. */
static double g_movie_seconds;
static void movie_watch(void)
{
	static const unsigned *shown;
	static unsigned started, frames, frame, rate, divisor, flags;
	const unsigned char *m = (const unsigned char *)H2N_VA(0x4e9188, 0x4f5a58);
	const unsigned *movie = *(const unsigned *const *)(m + 0xc);
	if (movie != shown)
	{
		if (shown) h2n_log("[%4u] movie: closed at %.2f s on its frame %u of %u, after %u frames presented (%.1f s)\n", h2n_next_sequence(), h2n_seconds(),
			frame, frames, g_frames - started, h2n_seconds() - g_movie_seconds);
		shown = movie;
		started = g_frames;
		g_movie_seconds = h2n_seconds();
		if (movie)
		{
			flags = *(const unsigned *)(m + 8); frames = movie[2]; frame = movie[3]; rate = movie[5]; divisor = movie[6];
			h2n_log("[%4u] movie: playing at %.2f s, %ux%u, %u frames at %.2f a second (%.1f s), the player's flags %03x%s\n", h2n_next_sequence(), g_movie_seconds,
				movie[0], movie[1], frames, divisor ? (double)rate / divisor : 0.0, rate ? (double)frames * divisor / rate : 0.0, flags,
				/* function_155f80: a button ends it when its flags have 2 and either lack 0x100 or the player's +3 is set */
				(flags & 2) && (!(flags & 0x100) || m[3]) ? " (a button ends it)" : " (no button ends it)");
		}
		return;
	}
	if (!movie) return;
	frame = movie[3]; frames = movie[2];
	if ((g_frames - started) % 300 == 299) h2n_log("       movie: on its frame %u of %u after %u frames presented\n", frame, frames, g_frames - started + 1);
}
/* (replay, input.c) where the frames stand, for a line about a reading passed over */
void __cdecl h2n_frame_status(char *text, unsigned size)
{
	snprintf(text, size, "frame %u, vertical blanks %ld (the game's %ld, its last frame's %ld), %ld ms since the last frame", g_frames, (long)g_vblanks,
		(long)GAME_VBLANKS, (long)GAME_LAST_FRAME, (long)((LONG)GetTickCount() - g_last_frame_ms));
}
/* ---- (theatre) a replay's playback controls: pause, slow motion, fast ----
 * During a replay under the fixed step (H2N_REPLAY, H2N_FIXEDSTEP=1) the frames go on being drawn at any speed - the
 * smoothing, the camera and what is drawn keep working - while the game is told that each frame is less or more of its
 * time. A frame's seconds are the vertical blanks it took / the rate (main_time_advance_frame); its call in the main
 * loop is pointed at th_advance_frame, which scales them: 0 while paused (no tick runs: the game's time update turns no
 * seconds into no ticks and keeps its leftover, so the in-between frames hold still), 1/4 or 1/2 in slow motion (as a
 * replay at 240 or 120 frames a second sees them: a tick every 8 or 4 frames, smooth), 2x and more when fast. The blanks
 * themselves are fired as always (the game's frame pacing waits for them), and the game's other clocks - its
 * milliseconds, the controllers' held times, the sound's time and mix - go by the same quarters (g_th_q, vblank_fire,
 * clock_read): paused, nothing the game times moves and no sound is mixed (silence).
 * What a replay lays over the game is matched by level tick (block_take, rec_pad), so frames without a tick only hold the
 * last reading. Fast is kept to at most one tick a frame (the controller is read once a frame: a second tick in one frame
 * would pass a reading over - a cutscene's skip, a menu's press); beyond that it asks the Frame Limit (H2N_FPSLIMIT, the
 * replay's real speed) for more frames a second, and "as fast as it goes" lifts the limit.
 * Keys (the keyboard, read directly - the controller and mouse are the recording's): Space pauses and resumes, [ and ]
 * go slower and faster (1/4, 1/2, normal, 2x, 4x, as fast as it goes; from a pause they resume), Backspace is normal
 * speed. The state is logged ("theatre: ...") and, when not normal, shown in the window's top right corner (gfx9.c).
 * Tests: H2N_THEATRE_SCRIPT=pause@1500:300,slow2@2500,normal@3000,fast4@4000,max@5000,normal@6000 - at those level
 * ticks: pause (for that many frames, 300 if not given: no tick passes while paused), resume, slow2, slow4, normal,
 * fast2, fast4, max. H2N_THEATRE=0 turns the controls off. */
#define TH_NORMAL 2
static const struct { LONG q; const char *name, *label; } g_th_speeds[] = {
	{ 1, "1/4 speed", "1/4" }, { 2, "1/2 speed", "1/2" }, { 4, "normal speed", NULL }, { 8, "2x speed", "2x" }, { 16, "4x speed", "4x" }, { 0, "as fast as it goes", ">>" } };
#define TH_SPEEDS ((int)(sizeof(g_th_speeds) / sizeof(g_th_speeds[0])))
static int g_th_speed = TH_NORMAL, g_th_paused;
/* (the controller and the timeline) a step of one tick while paused (the tick it steps from; -1 none); the timeline on or off
   (Start / H), when it was last asked for (a control used), and whether the last control was the keyboard's (its hints) */
static int g_th_step = -1, g_th_bar_on = 1, g_th_kbd = -1;   /* (g_th_bar_on: the timeline on (1) or off) */
static DWORD g_th_shown_at, g_th_mode_at;
int __cdecl h2n_timeline_setting(void);                   /* pcopts.c: theatre_timeline, at each film's start */
static void th_mode_next(void) { g_th_bar_on = !g_th_bar_on; g_th_mode_at = GetTickCount(); h2n_log("theatre: the timeline %s\n", g_th_bar_on ? "on" : "off"); }
int __cdecl h2n_thpad(unsigned *held, unsigned *pressed, float *sticks, float *triggers);   /* input.c */
static volatile LONG g_th_rate_x4 = 4;                  /* (the Frame Limit's multiple, in quarters; 0: no limit) */
static unsigned g_th_pause_left, g_th_since_frame;
static int g_th_since_tick;
typedef struct { int tick; int speed; unsigned frames; } th_step;        /* (speed: -1 pause, -2 resume) */
static th_step g_th_script[64];
static int g_th_script_n, g_th_script_at;
extern char g_main_loop_frame[] __asm__("?main_loop_run_frame@@YIXXZ");
extern char g_advance_frame[] __asm__("?main_time_advance_frame@@YIMXZ");
void *gx_window_handle(void);
static float __attribute__((fastcall)) th_advance_frame(void)
{
	float dt = ((float (__attribute__((fastcall)) *)(void))(void *)g_advance_frame)();
	LONG q = g_th_q;
	if (q == 4) return dt;
	dt *= (float)q * 0.25f;
	if (q > 4 && dt > 1.0f / 30.0f) dt = 1.0f / 30.0f;  /* (fast: never two ticks in one frame - a loading wait's blanks are in this frame's too) */
	return dt;
}
static void th_install(void)
{
	BYTE *at, *from = (BYTE *)g_main_loop_frame;
	DWORD was;
	const char *script = getenv("H2N_THEATRE_SCRIPT");
	VirtualProtect(from, 0x400, PAGE_EXECUTE_READWRITE, &was);
	for (at = from; at < from + 0x400; at++)
		if (at[0] == 0xE8 && at + 5 + *(long *)(at + 1) == (BYTE *)g_advance_frame)
		{
			*(long *)(at + 1) = (long)((BYTE *)(void *)th_advance_frame - (at + 5));
			break;
		}
	VirtualProtect(from, 0x400, was, &was);
	FlushInstructionCache(GetCurrentProcess(), from, 0x400);
	if (at >= from + 0x400) { h2n_log("theatre: WARNING: main_time_advance_frame's call not found in main_loop_run_frame: no playback controls\n"); g_th_on = 0; return; }
	h2n_log("theatre: playback controls on (Space pause, [ ] slower / faster, Backspace normal speed; the frame's seconds scaled at %p)\n", (void *)at);
	while (script && *script && g_th_script_n < 64)
	{
		static const char *const names[] = { "slow4", "slow2", "normal", "fast2", "fast4", "max" };
		th_step *s = &g_th_script[g_th_script_n];
		char word[16]; int n = 0, k;
		while (*script && *script != '@' && *script != ',' && n < 15) word[n++] = *script++;
		word[n] = 0;
		if (*script != '@') break;
		s->tick = (int)strtol(script + 1, (char **)&script, 10);
		s->frames = 300;
		if (*script == ':') s->frames = (unsigned)strtoul(script + 1, (char **)&script, 10);
		s->speed = !strcmp(word, "pause") ? -1 : !strcmp(word, "resume") ? -2 : -3;
		for (k = 0; k < TH_SPEEDS && s->speed == -3; k++) if (!strcmp(word, names[k])) s->speed = k;
		if (s->speed == -3) h2n_log("theatre: H2N_THEATRE_SCRIPT: '%s' is not a control (pause, resume, slow4, slow2, normal, fast2, fast4, max)\n", word);
		else g_th_script_n++;
		while (*script && *script != ',') script++;
		if (*script == ',') script++;
	}
	if (g_th_script_n) h2n_log("theatre: %d scripted controls (H2N_THEATRE_SCRIPT)\n", g_th_script_n);
}
static void th_set(int paused, int speed, int tick, const char *why)
{
	if (paused == g_th_paused && speed == g_th_speed) return;
	h2n_log("theatre: %s at level tick %d, frame %u (%s; %u frames and %d ticks since the last change)\n", paused ? "paused" : g_th_speeds[speed].name, tick, g_frames, why,
		g_frames - g_th_since_frame, tick - g_th_since_tick);
	g_th_paused = paused; g_th_speed = speed; g_th_since_frame = g_frames; g_th_since_tick = tick;
}
static int th_key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
/* (h2n_present, each frame of the fixed step, before its blanks are fired) the controls read, the frame's speed set */
int __cdecl h2n_seek_ticks(void);
static int g_th_looked, g_th_installed;
static void th_frame(unsigned waits)
{
#define looked g_th_looked
	int tick, hz = h2n_refresh > 0 ? h2n_refresh : 60;
	LONG q, q_max;
	if (!looked) { looked = 1; g_th_on = getenv("H2N_REPLAY") && *getenv("H2N_REPLAY") && h2n_env_int("H2N_THEATRE", 1) && !h2n_v15; if (g_th_on && !g_th_installed) { g_th_installed = 1; th_install(); } }
#undef looked
	if (!g_th_on) return;
	tick = h2n_autotest_tick();
	{	/* the keys, on their press, while the window has the focus */
		static int was[11];
		static const int vk[11] = { VK_SPACE, VK_OEM_4, VK_OEM_6, VK_BACK, 'H', VK_OEM_PERIOD, VK_LEFT, VK_RIGHT, VK_HOME, 'F', VK_ESCAPE };   /* (from 6: others' keys, only showing the timeline) */
		void *window = gx_window_handle();
		int focused = !window || GetForegroundWindow() == (HWND)window, k;
		unsigned pressed = 0;
		for (k = 0; k < 11; k++)
		{
			int down = focused && th_key(vk[k]);
			if (down && !was[k])
			{
				if (k == 0) th_set(!g_th_paused, g_th_speed, tick, "Space");
				else if (k == 1) th_set(0, g_th_paused ? g_th_speed : g_th_speed > 0 ? g_th_speed - 1 : 0, tick, "[");
				else if (k == 2) th_set(0, g_th_paused ? g_th_speed : g_th_speed < TH_SPEEDS - 1 ? g_th_speed + 1 : TH_SPEEDS - 1, tick, "]");
				else if (k == 3) th_set(0, TH_NORMAL, tick, "Backspace");
				else if (k == 4) th_mode_next();
				else if (k == 5 && g_th_paused && tick >= 0) g_th_step = tick;
				if (k < 4 && g_th_paused) g_th_pause_left = 0;
				g_th_kbd = 1; g_th_shown_at = GetTickCount();
			}
			was[k] = down;
		}
		/* the controller: A pause / play, D-pad up / down faster / slower, X normal speed, D-pad right one tick on (paused),
		   Start the timeline on or off (LB / RB seek: input.c; Y the free camera: interp.c; Back leaves: input.c) */
		h2n_thpad(NULL, &pressed, NULL, NULL);
		if (pressed & 1) th_set(!g_th_paused, g_th_speed, tick, "A");
		if (pressed & 0x200) th_set(0, g_th_paused ? g_th_speed : g_th_speed > 0 ? g_th_speed - 1 : 0, tick, "D-pad down");
		if (pressed & 0x100) th_set(0, g_th_paused ? g_th_speed : g_th_speed < TH_SPEEDS - 1 ? g_th_speed + 1 : TH_SPEEDS - 1, tick, "D-pad up");
		if (pressed & 4) th_set(0, TH_NORMAL, tick, "X");
		if ((pressed & 0x800) && g_th_paused && tick >= 0) g_th_step = tick;
		if (pressed & 0x1000) th_mode_next();
		if (pressed & 0x1305) g_th_pause_left = g_th_paused ? 0 : g_th_pause_left;
		if (pressed) { g_th_kbd = 0; g_th_shown_at = GetTickCount(); }
	}
	while (tick >= 0 && g_th_script_at < g_th_script_n && tick >= g_th_script[g_th_script_at].tick)
	{
		const th_step *s = &g_th_script[g_th_script_at++];
		if (s->speed == -1) { th_set(1, g_th_speed, tick, "H2N_THEATRE_SCRIPT"); g_th_pause_left = (s->frames ? s->frames : 1) + 1; }   /* (+1: counted down on this frame too) */
		else th_set(0, s->speed == -2 ? g_th_speed : s->speed, tick, "H2N_THEATRE_SCRIPT");
	}
	if (g_th_paused && g_th_pause_left && !--g_th_pause_left) th_set(0, g_th_speed, tick, "the script's pause over");
	/* the frame's game time: none while paused; fast, at most a tick (30 a second) a frame */
	q_max = (LONG)(4 * hz / (30 * (waits ? waits : 1)));
	if (q_max < 4) q_max = 4;
	if (h2n_seek_ticks() > 0) { q = 4; g_th_rate_x4 = 0; }   /* (seeking, input.c: a tick a frame at the game's own speed, unlimited; a pause or speed holds for after) */
	else if (tick < 0) { q = 4; g_th_rate_x4 = 4; }           /* (not in a level: menus, loads - at normal speed, whatever was asked) */
	else if (g_th_paused && g_th_step >= 0 && tick <= g_th_step) { q = q_max; g_th_rate_x4 = 4; }   /* (one tick on: frames at a tick a frame's speed until it has run) */
	else if (g_th_paused) { q = 0; g_th_rate_x4 = 4; if (g_th_step >= 0) { h2n_log("theatre: one tick on, to level tick %d\n", tick); g_th_step = -1; } }
	else if (!g_th_speeds[g_th_speed].q) { q = q_max; g_th_rate_x4 = 0; }
	else { q = g_th_speeds[g_th_speed].q < q_max ? g_th_speeds[g_th_speed].q : q_max; g_th_rate_x4 = q < 4 ? 4 : 4 * g_th_speeds[g_th_speed].q / q; }
	g_th_q = q;
}
/* (gfx9.c, the Frame Limit) the frames a second to hold the replay to at the theatre's speed: limit as set, 0 = none */
double __cdecl h2n_theatre_pace(double limit)
{
	LONG r = g_th_rate_x4;
	return r == 4 ? limit : limit * r * 0.25;
}
/* (theatre in the menu, input.c) a film played in this session: the fixed step, the loader at fixed points, the game's
 * clocks and the sound's mix on the vertical blanks, the playback controls, and the frames held to the display's rate (a
 * frame is one blank of game time) - on before the film's level is loaded, off once the main menu is back. The clocks
 * keep on from where they were each way, so nothing the game times jumps. */
void __cdecl apu_gameclock_set(int on);
void __cdecl gx_fpslimit_force(int fps);
static int g_playback_clocks;                           /* (the clock calls pointed at the blanks, once) */
/* (theatre) the fixed step's rate while a film plays: with VSync off the vertical blank is 1000 a second, more frames than
   most computers draw - each frame 1/1000 s of the film, so it played slowed. The display's refresh then (at most 240; a
   film plays the same at any rate), the game's own put back after */
static struct { int saved; short refresh, base; unsigned short pace_min; LONGLONG period; LONG lock; double hz; } g_pb_rate;
static void playback_rate(int on)
{
	if (on && !g_pb_rate.saved && h2n_refresh > 240)
	{
		int hz = 60;
		HWND window = (HWND)gx_window_handle();
		HMONITOR monitor = window ? MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY) : NULL;
		MONITORINFOEXA info;
		DEVMODEA mode;
		memset(&info, 0, sizeof(info)); info.cbSize = sizeof(info);
		memset(&mode, 0, sizeof(mode)); mode.dmSize = sizeof(mode);
		if (monitor && GetMonitorInfoA(monitor, (MONITORINFO *)&info) && EnumDisplaySettingsA(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
			hz = (int)mode.dmDisplayFrequency;
		if (hz < 30) hz = 60;
		if (hz > 240) hz = 240;
		hz = h2n_env_int("H2N_THEATRE_HZ", hz);
		if (hz < 30 || hz > 1000) hz = 60;
		g_pb_rate.saved = 1; g_pb_rate.refresh = h2n_refresh; g_pb_rate.base = g_refresh_base; g_pb_rate.pace_min = h2n_pace_min;
		g_pb_rate.period = g_vb_period; g_pb_rate.lock = g_vb_lock; g_pb_rate.hz = g_vb_hz;
		g_vb_lock = 0; g_vb_hz = hz;
		h2n_refresh = g_refresh_base = (short)hz;
		h2n_pace_min = (unsigned short)((hz + 15) / 30 < 2 ? 2 : (hz + 15) / 30);
		g_vb_period = g_frequency.QuadPart / hz;
		h2n_log("theatre: the fixed step at the display's %d Hz while the film plays (the vertical blank was %d a second: VSync off)\n", hz, (int)g_pb_rate.refresh);
	}
	else if (!on && g_pb_rate.saved)
	{
		g_pb_rate.saved = 0;
		h2n_refresh = g_pb_rate.refresh; g_refresh_base = g_pb_rate.base; h2n_pace_min = g_pb_rate.pace_min;
		g_vb_period = g_pb_rate.period; g_vb_hz = g_pb_rate.hz; g_vb_lock = g_pb_rate.lock;
	}
}
void __cdecl h2n_playback_timing(int on)
{
	(void)async_step();
	if (on)
	{
		g_main_tid = g_clock_tid = GetCurrentThreadId();
		playback_rate(1);
		g_tc_now = GetTickCount() + g_live_off; g_tc_extra = 0; g_tc_vblanks = GAME_VBLANKS; g_tc_adjust = g_th_adjust; g_tc_start = g_tc_now;
		g_fixed_step = 1;
		g_async_step = 1;
		if (!g_playback_clocks) { g_playback_clocks = 1; controller_clock_install(); }
		async_flush();
		g_th_looked = 1; g_th_on = h2n_env_int("H2N_THEATRE", 1) && !h2n_v15;
		if (g_th_on && !g_th_installed) { g_th_installed = 1; th_install(); }
		g_th_speed = TH_NORMAL; g_th_paused = 0; g_th_q = 4; g_th_rate_x4 = 4;
		g_th_bar_on = h2n_timeline_setting(); g_th_mode_at = 0;
		apu_gameclock_set(1);
		gx_fpslimit_force(h2n_refresh > 0 ? h2n_refresh : 60);
		h2n_log("theatre: playback timing on (the fixed step at %d frames a second; the loader, clocks and sound on the game's time)\n", h2n_refresh > 0 ? h2n_refresh : 60);
	}
	else
	{
		if (g_async_step > 0) async_flush();
		g_live_off = g_tc_now + g_tc_extra - GetTickCount();
		g_async_step = 0;
		g_fixed_step = 0;
		g_th_on = 0; g_th_speed = TH_NORMAL; g_th_paused = 0; g_th_q = 4; g_th_rate_x4 = 4;
		apu_gameclock_set(0);
		gx_fpslimit_force(0);
		playback_rate(0);
		h2n_log("theatre: playback timing off (the game's own again)\n");
	}
}
/* (gfx9.c) the theatre's timeline: 0 when none is shown, 2 only its on / off notice (1.5 s after Start / H changed it) (no film, H2N_THEATRE_BAR=0, outside a level); else the level tick,
   paused, the speed's name, and whether the hints are the keyboard's. While it is on: shown while paused, seeking,
   or for 4 s after a control was used */
int __cdecl h2n_seek_ticks(void);
int __cdecl h2n_theatre_bar(int *tick, int *paused, const char **speed, int *keyboard, const char **notice)
{
	static int on = -1;
	int t, shown;
	if (on < 0) on = h2n_env_int("H2N_THEATRE_BAR", 1);
	if (!on || !g_th_on || (t = h2n_autotest_tick()) < 0) return 0;
	*notice = g_th_mode_at && GetTickCount() - g_th_mode_at < 1500 ? (g_th_bar_on ? "Timeline: On" : "Timeline: Off") : NULL;
	shown = g_th_bar_on && (g_th_paused || h2n_seek_ticks() > 0 || (g_th_shown_at && GetTickCount() - g_th_shown_at < 4000));
	if (!shown && !*notice) return 0;
	if (g_th_kbd < 0) { unsigned held; g_th_kbd = !h2n_thpad(&held, NULL, NULL, NULL); }
	*tick = t; *paused = g_th_paused; *speed = g_th_speeds[g_th_speed].name; *keyboard = g_th_kbd;
	return shown ? 1 : 2;
}
/* (gfx9.c) what the window's corner shows: NULL at normal speed */
const char *__cdecl h2n_theatre_label(void)
{
	if (!g_th_on || !g_th_bar_on || h2n_autotest_tick() < 0) return NULL;   /* (the timeline off: the corner too) */
	return g_th_paused ? "||" : g_th_speeds[g_th_speed].label;
}
unsigned __cdecl h2n_present(unsigned interval, const unsigned *counters, unsigned count)
{
	unsigned waits = interval & 0x7fffffffu;
	double now;
	if (waits > 4) waits = 1;
	h2n_perf(PF_VBLANK);
	InterlockedIncrement(&g_swaps_asked);
	if (fixed_step())
	{
		static int told;
		if (!told++) h2n_log("       fixed step (H2N_FIXEDSTEP): every frame is %u vertical blank(s) of game time, whatever it took\n", waits ? waits : 1);
		if (async_step()) { if (!g_main_tid) g_main_tid = g_clock_tid = GetCurrentThreadId(); async_flush(); local_seed_reset(); }   /* (record / replay) the frame's end: the loader's work done */
		unsigned blanks = waits ? waits : 1u;
		th_frame(waits);                            /* (theatre) the frame's speed: how much game time its blanks are (normal while seeking) */
		{	/* (replay, input.c) seeking forward: the frame is as many ticks of game time as the seek runs a frame */
			int k = h2n_seek_ticks();
			unsigned want = k > 0 ? (unsigned)(k * (h2n_refresh > 0 ? h2n_refresh : 60) + 29) / 30u : 0;
			if (want > blanks) blanks = want;
		}
		for (unsigned i = 0; i < blanks; i++) vblank_fire();
	}
	else
	{
	while (waits && g_swaps_shown != g_swaps_asked) WaitForSingleObject(g_tick, 100);
	for (unsigned i = 1; i < waits; i++) WaitForSingleObject(g_tick, 100);
	}
	perf_frame_end();
	g_frames++;
	{ void __cdecl h2n_autostart_poll(void); h2n_autostart_poll(); }      /* (autotest: H2N_AUTOSTART) */
	h2n_pace_update();
	h2n_watch();
	movie_watch();
	g_last_frame_ms = (LONG)GetTickCount();
	pokes_apply(g_frames);
	for (unsigned i = 0; i < count && i < 32; i++) g_totals[i] += counters[i];
	now = h2n_seconds();
	if (g_frames <= 3 || g_frames == 10 || g_frames == 30 || (unsigned)now / 5 != g_last_report)
	{
		InterlockedIncrement(&g_reporting);         /* the periodic lines are not news */
		char label[80];
		snprintf(label, sizeof(label), "frame %u at %.2f s (%ld vertical blanks):", g_frames, now, (long)g_vblanks);
		print_counters(label, counters, count, 0);
		g_last_report = (unsigned)now / 5;
		perf_report();
		h2n_files_report();
		if (g_last_report && g_last_report % 6 == 0) apu_report();   /* every 30 s (the sound session's s9i) */
		InterlockedDecrement(&g_reporting);
	}
	{
		double quiet = ((LONG)GetTickCount() - g_last_activity_ms) / 1000.0;
		static int stop_frame = -1;     /* (autotest) H2N_STOPFRAME=n: stop after frame n - the same point of a fixed-step run every time */
		int limit = g_run_seconds && now >= g_run_seconds, at_frame;
		if (stop_frame < 0) stop_frame = h2n_env_int("H2N_STOPFRAME", 0);
		at_frame = stop_frame > 0 && g_frames >= (unsigned)stop_frame;
		{
			static int stop_tick = -1;  /* (autotest) H2N_STOPTICK=n: stop at the autostarted level's tick n */
			if (stop_tick < 0) stop_tick = h2n_env_int("H2N_STOPTICK", 0);
			if (stop_tick > 0 && h2n_autotest_tick() >= stop_tick) { at_frame = 1; if (!stop_frame) stop_frame = (int)g_frames; }
		}
		{
			int __cdecl h2n_record_frame(void);     /* (autotest) a replay played to its end (H2N_REPLAY, input.c) */
			if (h2n_record_frame()) { at_frame = 1; if (!stop_frame) stop_frame = (int)g_frames; }
		}
		if (limit || at_frame || (g_run_seconds && !stop_frame && now >= QUIET_AFTER && quiet >= QUIET_FOR))
		{
			InterlockedIncrement(&g_reporting);
			if (at_frame) h2n_log("\n=== test build: stopping at frame %u (H2N_STOPFRAME) ===\n", g_frames);
			else if (limit) h2n_log("\n=== test build: stopping at the %u-second limit ===\n", g_run_seconds);
			else h2n_log("\n=== test build: stopping after %.0f seconds: nothing new has happened for %.0f seconds ===\n", now, quiet);
			h2n_log("frames presented: %u (%.1f a second), vertical blanks: %ld\n", g_frames, g_frames / now, (long)g_vblanks);
			print_counters("average per frame:", g_totals, count, g_frames ? g_frames : 1);
			h2n_files_report();
			gx_report();
			apu_report();
			h2n_log("the game's main loop was still running when the test stopped it\n");
			if (g_frametimes) fflush(g_frametimes);
			h2n_pad_rumble_stop();
			ExitProcess(0);
		}
	}
	g_counter_count = count;
	h2n_scrub_stack(0x40000);       /* the frame is over: nothing of the game's is below this call */
	return g_frames;
}

void __cdecl h2n_window_closed(void)
{
	double now = h2n_seconds();
	InterlockedIncrement(&g_reporting);
	h2n_log("\n=== the window was closed after %.0f seconds ===\n", now);
	h2n_log("frames presented: %u (%.1f a second), vertical blanks: %ld\n", g_frames, now > 0 ? g_frames / now : 0.0, (long)g_vblanks);
	print_counters("average per frame:", g_totals, g_counter_count, g_frames ? g_frames : 1);
	h2n_files_report();
	gx_report();
	apu_report();
	h2n_log("the game's main loop was still running when the window was closed\n");
	h2n_pad_rumble_stop();
	ExitProcess(0);
}
