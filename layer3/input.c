/* H2Classic: the controller. The game asks the console for the state of the gamepad in port 1; this file answers
 * from a real controller (through whichever XInput library Windows has) and from the keyboard, while the game's
 * window is the active one. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void h2n_log(const char *format, ...);
double h2n_seconds(void);
unsigned h2n_frames(void);
void *gx_window_handle(void);
int gx_pointer_over(void);

typedef struct h2n_pad { unsigned buttons; unsigned char analog[8]; short lx, ly, rx, ry; } h2n_pad;
enum { PAD_UP = 1, PAD_DOWN = 2, PAD_LEFT = 4, PAD_RIGHT = 8, PAD_START = 0x10, PAD_BACK = 0x20, PAD_LEFT_THUMB = 0x40, PAD_RIGHT_THUMB = 0x80 };
enum { AN_A, AN_B, AN_X, AN_Y, AN_BLACK, AN_WHITE, AN_LEFT_TRIGGER, AN_RIGHT_TRIGGER };

typedef struct pc_state { DWORD packet; WORD buttons; BYTE left_trigger, right_trigger; SHORT lx, ly, rx, ry; } pc_state;
typedef struct pc_vibration { WORD left, right; } pc_vibration;     /* XInput's XINPUT_VIBRATION */
static DWORD (WINAPI *g_pc_get_state)(DWORD, pc_state *);
static DWORD (WINAPI *g_pc_set_state)(DWORD, pc_vibration *);
static const char *g_pc_library;
static int g_pc_looked, g_pc_seen;

/* presses asked for on the command line of a test: H2N_KEYS=start@12,a@15.5 (a name, and the second it is pressed at) */
static struct { unsigned button; int analog; double at; unsigned frame, hold; int stick, ticks; } g_script[64];     /* at a second, or (name@f123) at a frame; (name@f123*60) held 60 frames */
static unsigned g_script_count, g_script_polls[64];
static int g_script_read;

static const struct { const char *name; unsigned button; int analog; } g_names[] = {
	{ "lthumb", PAD_LEFT_THUMB, -1 }, { "rthumb", PAD_RIGHT_THUMB, -1 }, { "start", PAD_START, -1 }, { "back", PAD_BACK, -1 }, { "up", PAD_UP, -1 }, { "down", PAD_DOWN, -1 }, { "left", PAD_LEFT, -1 }, { "right", PAD_RIGHT, -1 },
	{ "a", 0, AN_A }, { "b", 0, AN_B }, { "x", 0, AN_X }, { "y", 0, AN_Y }, { "black", 0, AN_BLACK }, { "white", 0, AN_WHITE }, { "lt", 0, AN_LEFT_TRIGGER }, { "rt", 0, AN_RIGHT_TRIGGER } };
/* (autotest) the sticks in a script: these names, after the buttons' (index - 16 = the stick way, as apply_press numbers them) */
static const char *const g_script_sticks[8] = { "forward", "backward", "strafeleft", "straferight", "lookup", "lookdown", "lookleft", "lookright" };

/* presses fed to a running test: H2N_KEYFILE names a text file, and every line added to it while the game runs is one press
 * (a button name, or forward/backward/left/right-of-stick names, optionally name*readings to hold it), "shot" to save the frame, or "trace" for what F11 does */
void gx_request_shot(void);
void h2n_write_stop_file(EXCEPTION_POINTERS *e, const char *reason);
void gx_request_trace(void);
static const char *g_keyfile;
static long g_keyfile_offset;
static int g_keyfile_looked, g_live_polls, g_live_hold, g_live_analog = -1, g_live_stick = -1, g_live_port;
static int g_live_shots;                    /* "name*N+shots": every frame of the hold saved too (for testing here) */   /* g_live_port: "2:a" presses port 2's A */
static unsigned g_live_button;
static volatile LONG g_mouse_tdx, g_mouse_tdy;  /* (tests) mouse counts from the key file: "mouse <dx> <dy>" */
static int g_km_last, g_mouse_used;
int __cdecl h2n_seek_ticks(void);
static int g_rec; static float g_rp_sens, g_rp_zoom; static int g_rp_invert; static unsigned char g_rp_flags_now(void);   /* (the recorder, at the end) */
static void rec_pad(h2n_pad *pad); static void rec_mouse(long *dx, long *dy);
static void apply_press(h2n_pad *pad, int *lx, int *ly, int *rx, int *ry)
{
	pad->buttons |= g_live_button;
	if (g_live_analog >= 0) pad->analog[g_live_analog] = 255;
	switch (g_live_stick)
	{
	case 0: *ly += 32767; break; case 1: *ly -= 32767; break; case 2: *lx -= 32767; break; case 3: *lx += 32767; break;
	case 4: *ry += 32767; break; case 5: *ry -= 32767; break; case 6: *rx -= 32767; break; case 7: *rx += 32767; break;
	}
}
static unsigned g_thp_test; static int g_thp_test_left;    /* (tests) "th:<button>" in the key file: the theatre's controller (h2n_thpad) */
static void live_presses(h2n_pad *pad, int *lx, int *ly, int *rx, int *ry, unsigned port)
{
	static const char *const sticks[8] = { "forward", "backward", "strafeleft", "straferight", "lookup", "lookdown", "lookleft", "lookright" };
	unsigned i;
	if (!g_keyfile_looked) { g_keyfile_looked = 1; g_keyfile = getenv("H2N_KEYFILE"); if (g_keyfile) h2n_log("       controller: presses are also read from %s as lines are added to it (H2N_KEYFILE)\n", g_keyfile); }
	if (!g_keyfile) return;
	if (port)                                               /* ports 2-4: the press now being held, if it is theirs */
	{
		if (g_live_polls > 2 && g_live_port == (int)port) apply_press(pad, lx, ly, rx, ry);
		return;
	}
	if (g_live_polls <= 0)
	{
		char line[64];
		DWORD n = 0;
		char *end, *star;
		/* Windows' own file calls, found by name: the ones this exe links to are the game's (logged, and with the console's drive letters) */
		static HANDLE (WINAPI *create)(const char *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
		static BOOL (WINAPI *read)(HANDLE, void *, DWORD, DWORD *, void *);
		static DWORD (WINAPI *seek)(HANDLE, LONG, LONG *, DWORD);
		HANDLE f;
		if (!create)
		{
			HMODULE k = GetModuleHandleA("kernel32.dll");
			create = (void *)GetProcAddress(k, "CreateFileA"); read = (void *)GetProcAddress(k, "ReadFile"); seek = (void *)GetProcAddress(k, "SetFilePointer");
		}
		if (!create || !read || !seek) return;
		f = create(g_keyfile, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);     /* opened for reading only */
		if (f == INVALID_HANDLE_VALUE) return;
		seek(f, g_keyfile_offset, NULL, FILE_BEGIN);
		if (!read(f, line, sizeof(line) - 1, &n, NULL)) n = 0;
		CloseHandle(f);
		line[n] = 0;
		end = strchr(line, '\n');
		if (!end) return;                                   /* a line counts once it is complete */
		g_keyfile_offset += (long)(end - line) + 1;
		*end = 0;
		if ((end = strchr(line, '\r')) != NULL) *end = 0;
		g_live_hold = 2;
		g_live_shots = 0;
		if ((star = strstr(line, "+shots")) != NULL) { *star = 0; g_live_shots = 1; }
		if ((star = strchr(line, '*')) != NULL) { *star = 0; g_live_hold = atoi(star + 1); if (g_live_hold < 1) g_live_hold = 1; }
		g_live_button = 0; g_live_analog = -1; g_live_stick = -1; g_live_port = 0;
		if (line[0] >= '1' && line[0] <= '4' && line[1] == ':') { g_live_port = line[0] - '1'; memmove(line, line + 2, strlen(line + 2) + 1); }
		if (!strcmp(line, "shot")) { gx_request_shot(); return; }
		if (!strncmp(line, "th:", 3))
		{	/* (tests) a press of the theatre's controller, three frames long */
			static const char *const names[16] = { "a", "b", "x", "y", "lb", "rb", "lt", "rt", "up", "down", "left", "right", "start", "back", "ls", "rs" };
			unsigned k;
			for (k = 0; k < 16 && strcmp(line + 3, names[k]); k++) {}
			if (k < 16) { g_thp_test = 1u << k; g_thp_test_left = 3; h2n_log("       theatre: \"%s\" from the key file at frame %u\n", line, h2n_frames()); }
			return;
		}
		if (!strcmp(line, "memory")) { h2n_write_stop_file(NULL, "asked for in the key file"); h2n_log("       h2classic_stop.bin written on request (the run goes on)\n"); return; }
		if (!strcmp(line, "trace")) { gx_request_trace(); return; }      /* as F11: the next two frames are described in the log */
		if (!strncmp(line, "slowmo ", 7)) { extern void h2n_set_slowmo(int n); h2n_set_slowmo(atoi(line + 7)); return; }   /* (testing only) */
		if (!strncmp(line, "mouse ", 6))                    /* (testing only) the mouse moved by so many counts, as if the window had it */
		{
			long dx = 0, dy = 0;
			if (sscanf(line + 6, "%ld %ld", &dx, &dy) >= 1) { InterlockedExchangeAdd(&g_mouse_tdx, dx); InterlockedExchangeAdd(&g_mouse_tdy, dy); g_km_last = 1; g_mouse_used = 1; }
			h2n_log("       controller: \"%s\" from the key file at frame %u\n", line, h2n_frames());
			return;
		}
		if (!strcmp(line, "sun")) { extern void __cdecl h2n_test_face_sun(void); h2n_test_face_sun(); h2n_log("       controller: \"sun\" from the key file at frame %u\n", h2n_frames()); return; }   /* (testing only) */
		if (!strcmp(line, "widefix0") || !strcmp(line, "widefix1")) { extern void __cdecl h2n_test_widefix(int on); h2n_test_widefix(line[7] == '1'); h2n_log("       controller: \"%s\" from the key file at frame %u\n", line, h2n_frames()); return; }   /* (testing only) */
		if (!strcmp(line, "tracewindow")) { extern void __cdecl h2n_trace_window_start(void); h2n_trace_window_start(); return; }   /* as F9 */
		for (i = 0; i < sizeof(g_names) / sizeof(g_names[0]); i++) if (!strcmp(line, g_names[i].name)) { g_live_button = g_names[i].button; g_live_analog = g_names[i].analog; }
		for (i = 0; i < 8; i++) if (!strcmp(line, sticks[i])) g_live_stick = (int)i;
		if (!g_live_button && g_live_analog < 0 && g_live_stick < 0) { h2n_log("       controller: \"%s\" in the key file is not a name this build knows\n", line); return; }
		h2n_log("       controller: \"%s\" from the key file at frame %u\n", line, h2n_frames());
		g_live_polls = g_live_hold + 2;                     /* held, then let go for two readings before the next line is taken */
	}
	if (g_live_polls > 2 && g_live_port == 0) apply_press(pad, lx, ly, rx, ry);
	if (g_live_polls > 2 && g_live_shots) gx_request_shot();
	g_live_polls--;
}

static void read_script(void)
{
	const char *list = getenv("H2N_KEYS");
	g_script_read = 1;
	while (list && *list && g_script_count < 64)
	{
		char name[16];
		unsigned n = 0, i;
		while (*list && *list != '@' && *list != ',' && n < 15) name[n++] = *list++;
		name[n] = 0;
		if (*list != '@') break;
		for (i = 0; i < sizeof(g_names) / sizeof(g_names[0]) + 8; i++)
		{
			int stick = i >= sizeof(g_names) / sizeof(g_names[0]) ? (int)(i - sizeof(g_names) / sizeof(g_names[0])) : -1;
			if (strcmp(name, stick >= 0 ? g_script_sticks[stick] : g_names[i].name)) continue;
			g_script[g_script_count].button = stick >= 0 ? 0 : g_names[i].button; g_script[g_script_count].analog = stick >= 0 ? -1 : g_names[i].analog;
			g_script[g_script_count].stick = stick; g_script[g_script_count].hold = 0; g_script[g_script_count].ticks = 0;
			if (list[1] == 't')               /* (autotest) name@t123*30: at the autostarted level's tick 123, held 30 ticks */
			{
				char *end;
				g_script[g_script_count].frame = (unsigned)strtoul(list + 2, &end, 10); g_script[g_script_count].at = -1.0;
				g_script[g_script_count].hold = *end == '*' ? (unsigned)strtoul(end + 1, NULL, 10) : 1;
				g_script[g_script_count].ticks = 1;
			}
			else if (list[1] == 'f')
			{
				char *end;
				g_script[g_script_count].frame = (unsigned)strtoul(list + 2, &end, 10); g_script[g_script_count].at = -1.0;
				if (*end == '*') g_script[g_script_count].hold = (unsigned)strtoul(end + 1, NULL, 10);
			}
			else { g_script[g_script_count].frame = 0; g_script[g_script_count].at = strtod(list + 1, NULL); }
			g_script_count++;
			break;
		}
		while (*list && *list != ',') list++;
		if (*list == ',') list++;
	}
	if (g_script_count) h2n_log("       controller: %u scripted presses (H2N_KEYS)\n", g_script_count);
}

static int key(int code) { return (GetAsyncKeyState(code) & 0x8000) != 0; }

/* ---- (s10v) the keyboard and the mouse as port 1's controller: every button's keys can be chosen ----
 * H2Classic Settings (Keyboard + Mouse Settings) saves two keys for each of the controller's buttons and for each way of
 * the two sticks, as key_<name>=<key>,<key> in settings.ini; main.c hands them on as H2N_KEY_<NAME>. A key is one of
 * Windows' virtual-key codes - the mouse's buttons are among them (1 left, 2 right, 4 middle, 5 and 6 the side ones) -
 * or 256 for the mouse wheel (either way: a notch holds the button for 80 ms, three readings at least); 0 is no key. With nothing saved
 * the keys are the ones the keyboard had before (s9), and on the mouse: left = the right trigger, right = the left
 * trigger, middle = the right stick's click, the wheel = Y.
 * The mouse's movement does not go through the sticks: it is added to the look where the game works it out (interp.c
 * h2n_look_end), as Halo 2 for Windows Vista does. Here are its counts (raw input, gfx9.c) and its three settings. */
enum { BIND_START, BIND_BACK, BIND_UP, BIND_DOWN, BIND_LEFT, BIND_RIGHT, BIND_A, BIND_B, BIND_X, BIND_Y, BIND_WHITE, BIND_BLACK, BIND_LT, BIND_RT,
	BIND_LTHUMB, BIND_RTHUMB, BIND_FORWARD, BIND_BACKWARD, BIND_STRAFELEFT, BIND_STRAFERIGHT, BIND_LOOKUP, BIND_LOOKDOWN, BIND_LOOKLEFT, BIND_LOOKRIGHT, BIND_COUNT };
#define KEY_WHEEL 256
static const struct { const char *name; int keys[2]; } g_bind_table[BIND_COUNT] = {
	{ "START", { VK_RETURN, 0 } }, { "BACK", { VK_BACK, VK_ESCAPE } }, { "UP", { VK_UP, 0 } }, { "DOWN", { VK_DOWN, 0 } }, { "LEFT", { VK_LEFT, 0 } }, { "RIGHT", { VK_RIGHT, 0 } },
	{ "A", { 'Z', VK_SPACE } }, { "B", { 'X', 0 } }, { "X", { 'C', 0 } }, { "Y", { 'V', KEY_WHEEL } }, { "WHITE", { '1', 0 } }, { "BLACK", { '2', 0 } },
	{ "LT", { 'Q', VK_RBUTTON } }, { "RT", { 'E', VK_LBUTTON } }, { "LTHUMB", { 'F', 0 } }, { "RTHUMB", { 'G', VK_MBUTTON } },
	{ "FORWARD", { 'W', 0 } }, { "BACKWARD", { 'S', 0 } }, { "STRAFELEFT", { 'A', 0 } }, { "STRAFERIGHT", { 'D', 0 } },
	{ "LOOKUP", { 'I', 0 } }, { "LOOKDOWN", { 'K', 0 } }, { "LOOKLEFT", { 'J', 0 } }, { "LOOKRIGHT", { 'L', 0 } } };
static int g_binds[BIND_COUNT][2], g_binds_read;
/* the wheel's "key": down for 80 ms after the wheel turned, and for three readings of the controller at least (a
   slow frame rate reads less often than that) */
static volatile DWORD g_wheel_tick; static volatile LONG g_wheel_turned, g_wheel_polls;
static int wheel_down(void) { return g_wheel_turned && (g_wheel_polls > 0 || GetTickCount() - g_wheel_tick < 80); }
static volatile LONG g_mouse_dx, g_mouse_dy, g_mouse_capture;
static int g_km_last, g_mouse_used;              /* the keyboard or mouse was used last (not the controller); the mouse has moved since */
static float g_mouse_sens = -1.0f, g_mouse_zoom = -1.0f;
static int g_mouse_invert = -1;
static void binds_read(void)
{
	unsigned i;
	g_binds_read = 1;
	for (i = 0; i < BIND_COUNT; i++)
	{
		char name[40];
		const char *v;
		int a = 0, b = 0;
		snprintf(name, sizeof(name), "H2N_KEY_%s", g_bind_table[i].name);
		v = getenv(name);
		if (v && sscanf(v, "%d,%d", &a, &b) >= 1 && a >= 0 && a <= KEY_WHEEL && b >= 0 && b <= KEY_WHEEL) { g_binds[i][0] = a; g_binds[i][1] = b; }
		else { g_binds[i][0] = g_bind_table[i].keys[0]; g_binds[i][1] = g_bind_table[i].keys[1]; }
	}
}
/* a mouse button counts while the pointer is over the game's picture (or held in it), and not the press that brought the
   window to the front: after the window becomes the active one, every mouse button has to have been up once */
static int g_mouse_buttons_ok, g_mouse_armed;
static int mouse_button(int code) { return code == VK_LBUTTON || code == VK_RBUTTON || code == VK_MBUTTON || code == VK_XBUTTON1 || code == VK_XBUTTON2; }
static int bind_down(int which)
{
	int k;
	for (k = 0; k < 2; k++)
	{
		int code = g_binds[which][k];
		if (mouse_button(code) && !g_mouse_buttons_ok) continue;
		if (code == KEY_WHEEL ? wheel_down() : code > 0 && key(code)) return 1;
	}
	return 0;
}
/* Enable Keyboard + Mouse (Keyboard + Mouse Settings; keyboard_mouse in settings.ini, H2N_KBM): off = the keyboard and the
   mouse are not port 1's controller - no key is read as a button, the mouse does not look and the pointer is left alone */
static int g_kbm = -1;
int __cdecl h2n_kbm_on(void) { if (g_kbm < 0) { const char *v = getenv("H2N_KBM"); g_kbm = !v || !*v || atoi(v) || !_stricmp(v, "on") ? 1 : 0; } return g_kbm; }
static float env_float(const char *name, float otherwise, float low, float high)
{
	const char *v = getenv(name);
	float f = v && *v ? (float)atof(v) : otherwise;
	return f < low ? low : f > high ? high : f;
}
/* the mouse's settings: degrees a count = 0.022 x Mouse Sensitivity (the scale many PC shooters use); Zoom Sensitivity
   multiplies that while zoomed, on top of the game's own rule there (1 = the game's rule alone); the mouse's own inversion */
float __cdecl h2n_mouse_sensitivity(void) { if (g_rec == 2) return g_rp_sens; if (g_mouse_sens < 0.0f) g_mouse_sens = env_float("H2N_MOUSE_SENS", 2.5f, 0.05f, 50.0f); return g_mouse_sens; }
float __cdecl h2n_mouse_zoom(void) { if (g_rec == 2) return g_rp_zoom; if (g_mouse_zoom < 0.0f) g_mouse_zoom = env_float("H2N_MOUSE_ZOOM", 1.0f, 0.05f, 10.0f); return g_mouse_zoom; }
int __cdecl h2n_mouse_invert(void) { if (g_rec == 2) return g_rp_invert; if (g_mouse_invert < 0) { const char *v = getenv("H2N_MOUSE_INVERT"); g_mouse_invert = v && atoi(v) ? 1 : 0; } return g_mouse_invert; }
/* (settings changed while the game runs - main.c h2n_live_poll: the keys and the mouse's settings are read again) */
void __cdecl h2n_input_live(void) { g_binds_read = 0; g_mouse_sens = g_mouse_zoom = -1.0f; g_mouse_invert = -1; g_kbm = -1; if (!h2n_kbm_on()) { g_km_last = 0; g_mouse_used = 0; } h2n_log("       controller: the keys and the mouse's settings were read again\n"); }
/* gfx9.c: the mouse moved (raw input counts) or its wheel turned, while the game's window has the pointer */
void __cdecl h2n_mouse_raw(long dx, long dy)
{
	{ void __cdecl h2n_fc_mouse(long dx, long dy); h2n_fc_mouse(dx, dy); }   /* (interp.c: the theatre's free camera reads them in a replay) */
	if (!g_mouse_capture || (!dx && !dy)) return;
	InterlockedExchangeAdd(&g_mouse_dx, dx); InterlockedExchangeAdd(&g_mouse_dy, dy);
	g_km_last = 1; g_mouse_used = 1;
}
void __cdecl h2n_mouse_wheel(void) { g_wheel_tick = GetTickCount(); g_wheel_polls = 3; g_wheel_turned = 1; }
void __cdecl h2n_mouse_captured(int on) { if (!on) { InterlockedExchange(&g_mouse_dx, 0); InterlockedExchange(&g_mouse_dy, 0); } InterlockedExchange(&g_mouse_capture, on); }
/* interp.c: the counts since the last time, taken */
void __cdecl h2n_mouse_take(long *dx, long *dy) { *dx = InterlockedExchange(&g_mouse_dx, 0) + InterlockedExchange(&g_mouse_tdx, 0); *dy = InterlockedExchange(&g_mouse_dy, 0) + InterlockedExchange(&g_mouse_tdy, 0); rec_mouse(dx, dy); }
/* the player on port 1 is playing with the mouse now: the keyboard or mouse was used after the controller, and the mouse has moved */
int __cdecl h2n_mouse_player(void) { if (g_rec == 2) return g_rp_flags_now() & 1; return g_km_last && g_mouse_used; }
/* gfx9.c: the keyboard or mouse is what port 1's player used last (a key, a mouse button, the wheel): the pointer may be
   held for the look. A player on a controller keeps a free pointer, as before this build. */
int __cdecl h2n_km_player(void) { return h2n_kbm_on() && g_km_last; }

void h2n_pad_read(h2n_pad *pad);
/* hidpad.c: a PlayStation controller read directly, in its port (added to the XInput controller's state) */
int h2n_hidpad_read(unsigned port, h2n_pad *pad, int *lx, int *ly, int *rx, int *ry);
void h2n_hidpad_rumble(unsigned port, unsigned left, unsigned right);
void h2n_hidpad_rumble_stop(void);
static int xinput_read(unsigned index, h2n_pad *pad, int *lx, int *ly, int *rx, int *ry);
/* one of the PC's controllers into a pad: the XInput controller of that user index (0..3) and the PlayStation controller
   read directly in that port, together; 1 if either is connected */
static int pc_read(unsigned index, h2n_pad *pad, int *lx, int *ly, int *rx, int *ry)
{
	int x = xinput_read(index, pad, lx, ly, rx, ry);
	return h2n_hidpad_read(index, pad, lx, ly, rx, ry) | x;
}
static int xinput_read(unsigned index, h2n_pad *pad, int *lx, int *ly, int *rx, int *ry)
{
	pc_state s;
	if (!g_pc_get_state) return 0;
	memset(&s, 0, sizeof(s));
	if (g_pc_get_state(index, &s) != ERROR_SUCCESS) return 0;
	pad->buttons |= s.buttons & 0xff;
	if (s.buttons & 0x1000) pad->analog[AN_A] = 255;
	if (s.buttons & 0x2000) pad->analog[AN_B] = 255;
	if (s.buttons & 0x4000) pad->analog[AN_X] = 255;
	if (s.buttons & 0x8000) pad->analog[AN_Y] = 255;
	if (s.buttons & 0x0100) pad->analog[AN_WHITE] = 255;
	if (s.buttons & 0x0200) pad->analog[AN_BLACK] = 255;
	pad->analog[AN_LEFT_TRIGGER] = s.left_trigger; pad->analog[AN_RIGHT_TRIGGER] = s.right_trigger;
	*lx = s.lx; *ly = s.ly; *rx = s.rx; *ry = s.ry;
	return 1;
}
/* ---- (theatre) the controller while a film plays: the game is given the recording's, so port 1's real controller (XInput
 * and a PlayStation controller read directly; not the keyboard's mapping) is the theatre's. Read once a frame, whoever asks
 * first: the buttons held, those pressed this frame, the sticks (-1..1, a dead zone taken off) and the triggers (0..1).
 * Bits: A 1, B 2, X 4, Y 8, LB 0x10, RB 0x20, LT 0x40, RT 0x80, D-pad up 0x100, down 0x200, left 0x400, right 0x800,
 * Start 0x1000, Back 0x2000, left stick click 0x4000, right 0x8000 (timing.c, interp.c, gfx9.c use the same) ---- */
static int pc_read(unsigned index, h2n_pad *pad, int *lx, int *ly, int *rx, int *ry);
static void pc_library(void);
static struct { unsigned frame, held, pressed; float st[4], tr[2]; int connected, looked; } g_thp;
static float thp_axis(int v) { float f = (float)v / 32767.0f, dz = 0.24f; if (f > 1.0f) f = 1.0f; if (f < -1.0f) f = -1.0f; return f > dz ? (f - dz) / (1.0f - dz) : f < -dz ? (f + dz) / (1.0f - dz) : 0.0f; }
int __cdecl h2n_thpad(unsigned *held, unsigned *pressed, float *sticks, float *triggers)
{
	unsigned frame = h2n_frames();
	if (!g_thp.looked || g_thp.frame != frame)
	{
		h2n_pad pad;
		int lx = 0, ly = 0, rx = 0, ry = 0, ok;
		void *window = gx_window_handle();
		unsigned b = 0;
		g_thp.looked = 1; g_thp.frame = frame;
		memset(&pad, 0, sizeof(pad));
		pc_library();
		ok = pc_read(0, &pad, &lx, &ly, &rx, &ry);
		g_thp.connected = ok;
		if (!ok || (window && GetForegroundWindow() != (HWND)window)) { memset(&pad, 0, sizeof(pad)); lx = ly = rx = ry = 0; }
		if (pad.analog[AN_A] > 0x60) b |= 1;
		if (pad.analog[AN_B] > 0x60) b |= 2;
		if (pad.analog[AN_X] > 0x60) b |= 4;
		if (pad.analog[AN_Y] > 0x60) b |= 8;
		if (pad.analog[AN_WHITE] > 0x60) b |= 0x10;
		if (pad.analog[AN_BLACK] > 0x60) b |= 0x20;
		if (pad.analog[AN_LEFT_TRIGGER] > 0x60) b |= 0x40;
		if (pad.analog[AN_RIGHT_TRIGGER] > 0x60) b |= 0x80;
		if (pad.buttons & PAD_UP) b |= 0x100;
		if (pad.buttons & PAD_DOWN) b |= 0x200;
		if (pad.buttons & PAD_LEFT) b |= 0x400;
		if (pad.buttons & PAD_RIGHT) b |= 0x800;
		if (pad.buttons & PAD_START) b |= 0x1000;
		if (pad.buttons & PAD_BACK) b |= 0x2000;
		if (pad.buttons & PAD_LEFT_THUMB) b |= 0x4000;
		if (pad.buttons & PAD_RIGHT_THUMB) b |= 0x8000;
		if (g_thp_test_left > 0) { b |= g_thp_test; g_thp_test_left--; }
		g_thp.pressed = b & ~g_thp.held; g_thp.held = b;
		g_thp.st[0] = thp_axis(lx); g_thp.st[1] = thp_axis(ly); g_thp.st[2] = thp_axis(rx); g_thp.st[3] = thp_axis(ry);
		g_thp.tr[0] = pad.analog[AN_LEFT_TRIGGER] / 255.0f; g_thp.tr[1] = pad.analog[AN_RIGHT_TRIGGER] / 255.0f;
	}
	if (held) *held = g_thp.held;
	if (pressed) *pressed = g_thp.pressed;
	if (sticks) memcpy(sticks, g_thp.st, sizeof(g_thp.st));
	if (triggers) memcpy(triggers, g_thp.tr, sizeof(g_thp.tr));
	return g_thp.connected;
}
static void pc_library(void)
{
	unsigned i;
	if (g_pc_looked) return;
	{
		static const char *const libraries[3] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
		g_pc_looked = 1;
		for (i = 0; i < 3 && !g_pc_get_state; i++)
		{
			HMODULE library = LoadLibraryA(libraries[i]);
			if (library) g_pc_get_state = (void *)GetProcAddress(library, "XInputGetState");
			if (g_pc_get_state)
			{
				g_pc_set_state = (void *)GetProcAddress(library, "XInputSetState");
				g_pc_library = libraries[i];
				h2n_log("       controller: real controllers are read through %s; the keyboard works as well (see README)\n", libraries[i]);
			}
		}
		if (!g_pc_get_state) h2n_log("       controller: no XInput library on this system; the keyboard is the controller (see README)\n");
	}
}
/* the console's ports 2-4: the PC's controllers 2-4 (XInput user indices 1-3), each in the port of its own number.
 * Port 1 is always there (the PC's first controller, the keyboard and the test presses). Asking XInput about a controller
 * that is not connected is slow on some systems, so an empty port is looked at again only every half second. */
static double g_port_looked[4];
static int g_port_there[4];
static int g_test_pads = -1;                      /* H2N_TESTPADS=n (tests): ports 2..n reported plugged in, pressed through the key file ("2:a") */
static int test_pad(unsigned port) { if (g_test_pads < 0) g_test_pads = getenv("H2N_TESTPADS") ? atoi(getenv("H2N_TESTPADS")) : 0; return (int)port < g_test_pads; }
int h2n_pad_connected(unsigned port)
{
	double now;
	h2n_pad pad;
	int lx, ly, rx, ry;
	if (port == 0) return 1;
	if (port > 3) return 0;
	if (test_pad(port)) return 1;
	pc_library();
	now = h2n_seconds();
	if (!g_port_there[port] && now - g_port_looked[port] < 0.5 && g_port_looked[port] > 0.0) return 0;
	g_port_looked[port] = now;
	memset(&pad, 0, sizeof(pad));
	g_port_there[port] = pc_read(port, &pad, &lx, &ly, &rx, &ry);
	return g_port_there[port];
}
/* s9w: a controller reads as untouched while another program has the focus (no window, as in tests: always read) */
static int window_focused(void) { void *window = gx_window_handle(); return !window || GetForegroundWindow() == (HWND)window; }
void h2n_pad_read_port(unsigned port, h2n_pad *pad)
{
	int lx = 0, ly = 0, rx = 0, ry = 0;
	memset(pad, 0, sizeof(*pad));
	if (port == 0) { h2n_pad_read(pad); return; }
	pc_library();
	if (port > 3) return;
	if (!pc_read(port, pad, &lx, &ly, &rx, &ry))
	{
		g_port_there[port] = 0;
		if (!test_pad(port)) return;
		memset(pad, 0, sizeof(*pad)); lx = ly = rx = ry = 0;
	}
	else if (!window_focused()) { memset(pad, 0, sizeof(*pad)); lx = ly = rx = ry = 0; }
	live_presses(pad, &lx, &ly, &rx, &ry, port);
	pad->lx = (short)(lx > 32767 ? 32767 : lx < -32768 ? -32768 : lx); pad->ly = (short)(ly > 32767 ? 32767 : ly < -32768 ? -32768 : ly);
	pad->rx = (short)(rx > 32767 ? 32767 : rx < -32768 ? -32768 : rx); pad->ry = (short)(ry > 32767 ? 32767 : ry < -32768 ? -32768 : ry);
}

void h2n_pad_read(h2n_pad *pad)
{
	double now = h2n_seconds();
	unsigned i;
	int lx = 0, ly = 0, rx = 0, ry = 0;
	void *window = gx_window_handle();
	memset(pad, 0, sizeof(*pad));
	if (!g_script_read) read_script();
	pc_library();
	g_port_there[0] = pc_read(0, pad, &lx, &ly, &rx, &ry);
	if (g_port_there[0])
	{
		if (!g_pc_seen) { g_pc_seen = 1; h2n_log("       controller: a controller is connected\n"); }
		if (!window_focused()) { memset(pad, 0, sizeof(*pad)); lx = ly = rx = ry = 0; }
		/* (s10v) the controller in use: the mouse is then not "the player's" until the keyboard or mouse is used again */
		else if (pad->buttons || pad->analog[AN_A] || pad->analog[AN_B] || pad->analog[AN_X] || pad->analog[AN_Y] || pad->analog[AN_BLACK] || pad->analog[AN_WHITE]
			|| pad->analog[AN_LEFT_TRIGGER] > 40 || pad->analog[AN_RIGHT_TRIGGER] > 40 || lx > 12000 || lx < -12000 || ly > 12000 || ly < -12000 || rx > 12000 || rx < -12000 || ry > 12000 || ry < -12000)
			{ g_km_last = 0; g_mouse_used = 0; }
	}
	if (!window || GetForegroundWindow() != (HWND)window) g_mouse_armed = 0;
	else if (h2n_kbm_on())
	{
		/* (s10v) the keys by the table (H2Classic Settings' Keyboard + Mouse Settings); the keys of before are its defaults */
		static const struct { int bind; unsigned button; int analog; } map[16] = {
			{ BIND_START, PAD_START, -1 }, { BIND_BACK, PAD_BACK, -1 }, { BIND_UP, PAD_UP, -1 }, { BIND_DOWN, PAD_DOWN, -1 }, { BIND_LEFT, PAD_LEFT, -1 }, { BIND_RIGHT, PAD_RIGHT, -1 },
			{ BIND_A, 0, AN_A }, { BIND_B, 0, AN_B }, { BIND_X, 0, AN_X }, { BIND_Y, 0, AN_Y }, { BIND_WHITE, 0, AN_WHITE }, { BIND_BLACK, 0, AN_BLACK },
			{ BIND_LT, 0, AN_LEFT_TRIGGER }, { BIND_RT, 0, AN_RIGHT_TRIGGER }, { BIND_LTHUMB, PAD_LEFT_THUMB, -1 }, { BIND_RTHUMB, PAD_RIGHT_THUMB, -1 } };
		int any = 0;
		if (!g_binds_read) binds_read();
		if (!key(VK_LBUTTON) && !key(VK_RBUTTON) && !key(VK_MBUTTON) && !key(VK_XBUTTON1) && !key(VK_XBUTTON2)) g_mouse_armed = 1;
		g_mouse_buttons_ok = g_mouse_armed && gx_pointer_over();
		for (i = 0; i < 16; i++)
			if (bind_down(map[i].bind)) { any = 1; pad->buttons |= map[i].button; if (map[i].analog >= 0) pad->analog[map[i].analog] = 255; }
		if (bind_down(BIND_STRAFELEFT)) { lx -= 32767; any = 1; }
		if (bind_down(BIND_STRAFERIGHT)) { lx += 32767; any = 1; }
		if (bind_down(BIND_FORWARD)) { ly += 32767; any = 1; }
		if (bind_down(BIND_BACKWARD)) { ly -= 32767; any = 1; }
		if (bind_down(BIND_LOOKLEFT)) { rx -= 32767; any = 1; }
		if (bind_down(BIND_LOOKRIGHT)) { rx += 32767; any = 1; }
		if (bind_down(BIND_LOOKUP)) { ry += 32767; any = 1; }
		if (bind_down(BIND_LOOKDOWN)) { ry -= 32767; any = 1; }
		if (any) g_km_last = 1;
		{	/* (tests: H2N_MOUSE_TEST) which of the table's entries are down, when that changes */
			static int test = -1, lines;
			static unsigned was;
			unsigned now_down = 0;
			if (test < 0) test = getenv("H2N_MOUSE_TEST") ? 1 : 0;
			if (test && lines < 60)
			{
				for (i = 0; i < BIND_COUNT; i++) if (bind_down((int)i)) now_down |= 1u << i;
				if (now_down != was) { was = now_down; lines++; h2n_log("       mouse test: keys down %06x (bit = the table's entry: 6 A, 9 Y, 12 LT, 13 RT, 15 RTHUMB, 16 FORWARD); mouse buttons count: %d\n", now_down, g_mouse_buttons_ok); }
			}
		}
	}
	if (g_wheel_polls > 0) InterlockedDecrement(&g_wheel_polls);
	live_presses(pad, &lx, &ly, &rx, &ry, 0);
	int __cdecl h2n_autotest_tick(void);
	int tick = g_script_count ? h2n_autotest_tick() : -1;
	for (i = 0; i < g_script_count; i++)
		if (g_script[i].ticks ? (tick >= 0 && (unsigned)tick >= g_script[i].frame && (unsigned)tick < g_script[i].frame + g_script[i].hold) : g_script[i].at < 0.0 ? (g_script[i].hold ? h2n_frames() >= g_script[i].frame && h2n_frames() < g_script[i].frame + g_script[i].hold
				: (h2n_frames() >= g_script[i].frame && g_script_polls[i] < 2 && ++g_script_polls[i])) : (now >= g_script[i].at && now < g_script[i].at + 0.12))     /* a frame-timed press lasts two readings (or its hold) */
		{
			pad->buttons |= g_script[i].button;
			if (g_script[i].analog >= 0) pad->analog[g_script[i].analog] = 255;
			switch (g_script[i].stick)
			{
			case 0: ly += 32767; break; case 1: ly -= 32767; break; case 2: lx -= 32767; break; case 3: lx += 32767; break;
			case 4: ry += 32767; break; case 5: ry -= 32767; break; case 6: rx -= 32767; break; case 7: rx += 32767; break;
			}
		}
	pad->lx = (short)(lx > 32767 ? 32767 : lx < -32768 ? -32768 : lx); pad->ly = (short)(ly > 32767 ? 32767 : ly < -32768 ? -32768 : ly);
	pad->rx = (short)(rx > 32767 ? 32767 : rx < -32768 ? -32768 : rx); pad->ry = (short)(ry > 32767 ? 32767 : ry < -32768 ? -32768 : ry);
	rec_pad(pad);                    /* (autotest) recorded, or replaced by the recording (H2N_RECORD / H2N_REPLAY) */
}

/* s10l: the vibration. The game's rumble code sets the two motor speeds of each gamepad (function_124a40, 0 when the
 * player's profile has vibration off) and sends them with the console's XInputSetState each time it reads the controllers
 * (function_124ee0: 0 outside a game and while it is paused). xpad.cpp hands them here, and they go to the PC's controller
 * in the same port through XInput's XInputSetState: XInput's left motor is the heavy, slow one and its right motor the
 * light, fast one, as the console's controller's, both 0-65535, so the speeds go across unchanged. A controller is given
 * a speed only when it changes (the console sends every reading; the motors keep the last one either way), only while it
 * is connected, and stop while another program has the focus (the controller reads as untouched then as well) and when
 * the program closes. H2N_RUMBLE=0 (tests): nothing is sent. */
static int g_rumble_on = -1;
static int g_rumble_known[4];                    /* the PC's controller in the port holds g_rumble_left / right */
static WORD g_rumble_left[4], g_rumble_right[4];
static unsigned g_rumble_sends[4], g_rumble_failures[4];
void h2n_pad_rumble(unsigned port, unsigned left, unsigned right)
{
	pc_vibration v;
	DWORD result;
	if (port > 3) return;
	if (g_rumble_on < 0)
	{
		const char *e = getenv("H2N_RUMBLE");
		g_rumble_on = !(e && *e == '0');
		if (!g_rumble_on) h2n_log("       controller: the game's vibration is not sent to the controllers (H2N_RUMBLE=0)\n");
	}
	if (!g_rumble_on) return;
	pc_library();
	if (!window_focused()) left = right = 0;
	h2n_hidpad_rumble(port, left, right);             /* a PlayStation controller read directly (sent only when it changes) */
	if (!g_pc_set_state || !g_port_there[port]) { g_rumble_known[port] = 0; return; }
	if (g_rumble_known[port] && g_rumble_left[port] == left && g_rumble_right[port] == right) return;
	v.left = (WORD)left; v.right = (WORD)right;
	result = g_pc_set_state(port, &v);
	if (result != ERROR_SUCCESS)
	{
		g_rumble_known[port] = 0;
		if (g_rumble_failures[port]++ < 3) h2n_log("       controller %u: the vibration (left motor %u, right motor %u) was not taken: XInputSetState gave %lu\n", port + 1, left, right, (unsigned long)result);
		return;
	}
	g_rumble_known[port] = 1; g_rumble_left[port] = (WORD)left; g_rumble_right[port] = (WORD)right;
	if ((left || right) && g_rumble_sends[port]++ < 3)
		h2n_log("       controller %u: vibration, left motor %u, right motor %u (through %s)\n", port + 1, left, right, g_pc_library);
}
/* the program is closing (window closed, EXIT, a test's end, a stop): the motors are stopped */
void h2n_pad_rumble_stop(void)
{
	unsigned port;
	h2n_hidpad_rumble_stop();
	for (port = 0; port < 4; port++)
		if (g_pc_set_state && g_rumble_known[port] && (g_rumble_left[port] || g_rumble_right[port]))
		{
			pc_vibration v = { 0, 0 };
			g_pc_set_state(port, &v);
			g_rumble_left[port] = g_rumble_right[port] = 0;
		}
}

/* ---- (autotest) recording a mission's input and playing it back ----
 * H2N_RECORD=<file>: port 1's controller as the game reads it - every reading, after the keyboard, the mouse's buttons and
 * the controller are put together - and the mouse's look counts each time the look takes them (interp.c), from the moment
 * the autostarted level runs (H2N_AUTOSTART; its ticks, h2n_autotest_tick, stamp each entry), until the level is over
 * (no level tick for 5 seconds: the next level loading, or the menus) or the program closes. Every second (30 ticks) the
 * player's position and facing go in too.
 * H2N_REPLAY=<file>: the same readings handed to the game instead of the real ones, entry by entry at the same ticks, the
 * mouse's settings as they were when it was recorded; the position and facing are compared with the recording's, and
 * the first tick they differ at is logged ("out of step"). The run stops when the recording is over.
 * Both want a fixed-step run (H2N_FIXEDSTEP=1, H2N_HZ=60) with the same seed: the game is the same from the same input
 * only when each of its ticks is the same number of frames.
 * The file: one line of text ("H2REC 2 map=... diff=... seed=... sens=... zoom=... invert=... ticks=1"), then entries of
 * 'P' tick flags pad (26 bytes), 'M' tick dx dy (13), 'C' tick x y z yaw pitch (25), 'E' tick (5), and (version 2) each
 * level tick's state 'T' tick length payload (9 + length): what the tick takes in - the simulation block game_loop_tick
 * hands on (0x4048 bytes: the players' actions, the units' controls, the game time and seed), local player 0's control
 * entry, its camera record and the local seed (see block_take). A replay of a version-2 file lays each tick's state over
 * the game's, so it keeps step at any rate and with smoothing, whatever the recording was made at; the controller's
 * readings still go in (the menus, a cutscene skipped) and the position checks still say whether it keeps step.
 * 'Q' (packed reading, 3+): varint ticks since the reading before, a byte of the fields that changed (1 flags, 2 buttons,
 * 4 the analog buttons, 8/16/32/64 the sticks lx ly rx ry), then those: flags 1 byte, buttons 4, analog 8, each stick
 * as a zigzag varint of its change - readings are written only when they change, against the one before ('P' or 'Q').
 * 'S' tick seed (9): a map started after the level's first (the next mission, game_map_begin), the random seed its
 * options gave the game - made at the level's end from the clocks and rand(), so another run's differs; a replay
 * hands the recorded ones to its map starts in turn.
 * The payload: a byte (1: a key tick, against zeros - one each 1800 ticks, to seek from; 0: against the tick before),
 * then runs of (bytes the same, varint; bytes changed, varint; those bytes).
 * H2N_REPLAY_CONVERT=<file> (with H2N_REPLAY): writes the recording again as version 2, its ticks' states taken from
 * the replay; H2N_REPLAY_TICKS=0: a version-2 file replayed from its readings alone. ---- */
int __cdecl h2n_autotest_tick(void);
int __cdecl h2n_player_check(float *v);                 /* interp.c: port 1's player's position and facing */
static int g_rec = -1;                                  /* -1 not looked, 0 off, 1 recording, 2 replaying */
static int g_film_on, g_film_armed;                     /* (recent films: on now; can be made in this run - see film_wanted) */
int __cdecl h2n_rec_live(void) { return g_rec == 1 && (!g_film_armed || g_film_on); }   /* (timing.c h2n_rec_leakfix; films armed but off: not recording) */
static FILE *g_rec_file;
static unsigned g_rec_entries, g_rec_idle_from, g_rec_seen, g_rec_last_check = ~0u, g_rec_last_tick;
static float g_rp_sens, g_rp_zoom; static int g_rp_invert;
typedef struct { int tick; unsigned char flags; h2n_pad pad; } rec_pad_entry;
typedef struct { int tick; long dx, dy; } rec_mouse_entry;
typedef struct { int tick; float v[5]; } rec_check_entry;
static rec_pad_entry *g_rp_pads; static rec_mouse_entry *g_rp_mice; static rec_check_entry *g_rp_checks;
static unsigned g_rp_pad_n, g_rp_mouse_n, g_rp_check_n, g_rp_pad_at, g_rp_mouse_at, g_rp_check_at, g_rp_end_tick;
static rec_pad_entry g_rp_cur;
static unsigned char g_rp_flags_now(void) { return g_rp_cur.flags; }
static unsigned g_rp_skipped, g_rp_reused, g_rp_checked, g_rp_off, g_rp_over, g_rp_off_tick;
static float g_rp_worst;
/* (version 2) each tick's state */
#define TS_BLOCK 0x4048
#define TS_EXTRA (0x94 + 0x358 + 4)
#define TS_SIZE (TS_BLOCK + TS_EXTRA)
#define TS_KEY_EVERY 1800
typedef struct { int tick; const unsigned char *payload; unsigned len; } rec_tick_entry;
int h2n_env_int(const char *name, int otherwise);
static rec_tick_entry *g_ts; static unsigned g_ts_n, g_ts_at, g_ts_used, g_ts_missed; static int g_ts_cur_tick = -1;
static unsigned char *g_rp_data;                        /* (the file, kept: the ticks' payloads point into it) */
static unsigned char g_ts_state[TS_SIZE], g_ts_prev[TS_SIZE], g_ts_play[TS_SIZE], g_ts_out[TS_SIZE + TS_SIZE / 8 + 64];
static int g_ts_last_key = -TS_KEY_EVERY; static unsigned g_ts_written, g_ts_bytes;
static FILE *g_conv_file; static unsigned char g_conv_end[5]; static int g_conv_has_end;
static int g_rp_fxseed, g_rp_sndseed, g_rp_nocam;                     /* (fxseed=1: effects_hook; cam=0: no camera record in the ticks' states) */
typedef struct { int tick; unsigned seed; } rec_seed_entry;
static rec_seed_entry *g_rp_seeds; static unsigned g_rp_seed_n, g_rp_seed_at;                                 /* (the recording's header says fxseed=1: effects_hook) */
static unsigned char *ts_varint(unsigned char *o, unsigned v) { while (v >= 0x80) { *o++ = (unsigned char)(v | 0x80); v >>= 7; } *o++ = (unsigned char)v; return o; }
static const unsigned char *ts_get_varint(const unsigned char *p, const unsigned char *end, unsigned *v)
{
	unsigned r = 0, shift = 0;
	while (p < end && shift < 32) { unsigned char b = *p++; r |= (unsigned)(b & 0x7f) << shift; if (!(b & 0x80)) { *v = r; return p; } shift += 7; }
	*v = 0; return NULL;
}
/* cur against prev (or zeros, key): the payload in g_ts_out, its length returned */
static unsigned ts_encode(const unsigned char *cur, const unsigned char *prev, int key)
{
	static const unsigned char zeros[TS_SIZE];
	unsigned char *o = g_ts_out;
	unsigned i = 0;
	if (key) prev = zeros;
	*o++ = (unsigned char)(key ? 1 : 0);
	while (i < TS_SIZE)
	{
		unsigned same = i, from, to, run = 0;
		while (i < TS_SIZE && cur[i] == prev[i]) i++;
		if (i >= TS_SIZE) break;                            /* (the rest the same: nothing more) */
		from = i;
		for (; i < TS_SIZE; i++)                            /* (changed bytes, until four the same in a row) */
		{
			if (cur[i] != prev[i]) run = 0;
			else if (++run == 4) break;
		}
		to = i < TS_SIZE ? i - 3 : TS_SIZE - run;
		o = ts_varint(o, from - same); o = ts_varint(o, to - from);
		memcpy(o, cur + from, to - from); o += to - from;
		i = to;
	}
	return (unsigned)(o - g_ts_out);
}
static int ts_decode(const unsigned char *p, unsigned len, unsigned char *state)
{
	const unsigned char *end = p + len;
	unsigned at = 0, same, changed;
	if (!len) return 0;
	if (*p++ & 1) memset(state, 0, TS_SIZE);
	while (p < end)
	{
		if (!(p = ts_get_varint(p, end, &same)) || !(p = ts_get_varint(p, end, &changed))) return 0;
		at += same;
		if (at + changed > TS_SIZE || p + changed > end) return 0;
		memcpy(state + at, p, changed); p += changed; at += changed;
	}
	return 1;
}
static void put32(unsigned char *b, unsigned v) { memcpy(b, &v, 4); }
static unsigned get32(const unsigned char *b) { unsigned v; memcpy(&v, b, 4); return v; }
/* the controller's readings packed ('Q'): a reading's 21 bytes are flags, buttons (4), analog (8), lx ly rx ry (2 each);
   the writer and each reader keep the reading before and its tick */
static unsigned char g_q_prev[21]; static int g_q_tick;
static unsigned char *q_varint(unsigned char *o, unsigned v) { while (v >= 0x80) { *o++ = (unsigned char)(v | 0x80); v >>= 7; } *o++ = (unsigned char)v; return o; }
static unsigned q_encode(int tick, const unsigned char *pay, unsigned char *out)   /* 0: unchanged, nothing to write */
{
	static const unsigned char at[7] = { 0, 1, 5, 13, 15, 17, 19 }, len[7] = { 1, 4, 8, 2, 2, 2, 2 };
	unsigned char *o = out, mask = 0;
	unsigned k;
	for (k = 0; k < 7; k++) if (memcmp(pay + at[k], g_q_prev + at[k], len[k])) mask |= (unsigned char)(1u << k);
	if (!mask) return 0;
	if (tick < g_q_tick) { out[0] = 'P'; put32(out + 1, (unsigned)tick); memcpy(out + 5, pay, 21); o = out + 26; }   /* (the ticks went back: in full) */
	else
	{
		*o++ = 'Q'; o = q_varint(o, (unsigned)(tick - g_q_tick)); *o++ = mask;
		for (k = 0; k < 3; k++) if (mask & (1u << k)) { memcpy(o, pay + at[k], len[k]); o += len[k]; }
		for (k = 3; k < 7; k++) if (mask & (1u << k))
		{
			short now, was; int d; memcpy(&now, pay + at[k], 2); memcpy(&was, g_q_prev + at[k], 2);
			d = (int)now - (int)was; o = q_varint(o, d >= 0 ? (unsigned)d << 1 : ((unsigned)(-d) << 1) - 1);
		}
	}
	memcpy(g_q_prev, pay, 21); g_q_tick = tick;
	return (unsigned)(o - out);
}
/* a 'P' or 'Q' at q into pay/tick (the reader's reading before); the entry's end, or NULL if it is cut short */
static unsigned char *q_read(unsigned char *q, const unsigned char *end, int *tick, unsigned char *pay)
{
	static const unsigned char at[7] = { 0, 1, 5, 13, 15, 17, 19 }, len[7] = { 1, 4, 8, 2, 2, 2, 2 };
	const unsigned char *r;
	unsigned v, k, mask;
	if (*q == 'P') { if (q + 26 > end) return NULL; *tick = (int)get32(q + 1); memcpy(pay, q + 5, 21); return q + 26; }
	if (!(r = ts_get_varint(q + 1, end, &v)) || r >= end) return NULL;
	*tick += (int)v; mask = *r++;
	for (k = 0; k < 3; k++) if (mask & (1u << k)) { if (r + len[k] > end) return NULL; memcpy(pay + at[k], r, len[k]); r += len[k]; }
	for (k = 3; k < 7; k++) if (mask & (1u << k))
	{
		short was; int d;
		if (!(r = ts_get_varint(r, end, &v))) return NULL;
		d = (v & 1) ? -(int)((v + 1) >> 1) : (int)(v >> 1);
		memcpy(&was, pay + at[k], 2); was = (short)(was + d); memcpy(pay + at[k], &was, 2);
	}
	return (unsigned char *)r;
}
static void rec_write(const unsigned char *b, unsigned n)
{
	if (!g_rec_file) return;
	fwrite(b, 1, n, g_rec_file);
	if (++g_rec_entries % 64 == 0) fflush(g_rec_file);      /* (about twice a second: a crash loses little) */
}
static void rec_end(int tick, const char *why)
{
	unsigned char b[5];
	if (!g_rec_file) return;
	b[0] = 'E'; put32(b + 1, (unsigned)tick); rec_write(b, 5);
	fclose(g_rec_file); g_rec_file = NULL;
	h2n_log("recording: over at level tick %d (%s): %u entries, %u ticks' states (%u bytes, %.1f a tick)\n", tick, why, g_rec_entries, g_ts_written, g_ts_bytes, g_ts_written ? (double)g_ts_bytes / g_ts_written : 0.0);
}
static void conv_end(void)
{
	if (!g_conv_file) return;
	if (!g_conv_has_end) { g_conv_end[0] = 'E'; put32(g_conv_end + 1, g_rec_last_tick); }   /* (a recording without its end: this run's last tick) */
	fwrite(g_conv_end, 1, 5, g_conv_file);
	fclose(g_conv_file); g_conv_file = NULL;
	h2n_log("replay: written again: %u ticks' states, %u bytes (%.1f a tick)\n", g_ts_written, g_ts_bytes, g_ts_written ? (double)g_ts_bytes / g_ts_written : 0.0);
}
static void __cdecl rec_at_exit(void) { if (g_rec == 1) rec_end((int)g_rec_last_tick, "the program closed"); conv_end(); }
static void film_hook(void); static int film_wanted(void); static int film_unpack(const unsigned char *z, unsigned zlen, unsigned raw);
static int g_th_diff; static int g_rp_film; static int film_on_now(void); static int g_th_session; static void theatre_end(const char *why); static void theatre_pad(const h2n_pad *real); static char g_rp_film_map[64]; static int call_redirect(BYTE *from, unsigned span, void *callee, void *to);
static int g_film_keep = 20; static char g_film_dir[MAX_PATH];                                      /* (recent films) */
typedef struct { int tick; unsigned char kind, flags; } rec_req_entry;   /* ('R') a revert (1) or a level restart (2), the main loop's */
static rec_req_entry *g_rp_reqs; static unsigned g_rp_req_n, g_rp_req_at;
FILE *h2n_real_fopen(const char *name, const char *mode);
static void replay_load(const char *name)
{
	FILE *f = h2n_real_fopen(name, "rb");
	long size;
	unsigned char *data, *p, *end;
	if (!f) { h2n_log("replay: %s cannot be opened; playing without it\n", name); return; }
	fseek(f, 0, SEEK_END); size = ftell(f); fseek(f, 0, SEEK_SET);
	data = (unsigned char *)malloc(size > 0 ? (size_t)size : 1);
	if (!data || fread(data, 1, (size_t)size, f) != (size_t)size) { fclose(f); free(data); h2n_log("replay: %s cannot be read\n", name); return; }
	fclose(f);
	end = data + size;
	for (p = data; p < end && *p != '\n'; p++) {}
	if (p >= end || size < 6 || (memcmp(data, "H2REC 1", 7) && memcmp(data, "H2REC 2", 7))) { free(data); h2n_log("replay: %s is not a recording of this build's kind\n", name); return; }
	*p = 0;
	{
		const char *s;
		g_rp_sens = (s = strstr((char *)data, " sens=")) ? (float)atof(s + 6) : 2.5f;
		g_rp_zoom = (s = strstr((char *)data, " zoom=")) ? (float)atof(s + 6) : 1.0f;
		g_rp_invert = (s = strstr((char *)data, " invert=")) ? atoi(s + 8) : 0;
		g_rp_fxseed = (s = strstr((char *)data, " fxseed=")) ? atoi(s + 8) : 0;
		g_rp_sndseed = (s = strstr((char *)data, " sndseed=")) ? atoi(s + 9) : 0;
		g_rp_nocam = strstr((char *)data, " cam=0") != NULL;
		g_rp_film = strstr((char *)data, " film=1") != NULL;
		if ((s = strstr((char *)data, " map=")) != NULL) { size_t k = strcspn(s + 5, " \r\n"); if (k >= sizeof(g_rp_film_map)) k = sizeof(g_rp_film_map) - 1; memcpy(g_rp_film_map, s + 5, k); g_rp_film_map[k] = 0; }
		if ((s = strstr((char *)data, " diff=")) != NULL) g_th_diff = atoi(s + 6);
		h2n_log("replay: %s (%s)\n", name, (char *)data);
		if ((s = getenv("H2N_REPLAY_CONVERT")) && *s)
		{	/* (written again as version 2: the header, the readings and checks now, the ticks' states as the replay runs) */
			g_conv_file = h2n_real_fopen(s, "wb");
			if (!g_conv_file) h2n_log("replay: %s cannot be written (H2N_REPLAY_CONVERT)\n", s);
			else
			{	/* (fxseed=1 when this run keeps the effects' seed: the recording's header, or H2N_FX_SEED=1) */
				int fx = h2n_env_int("H2N_FX_SEED", strstr((char *)data, " fxseed=1") ? 1 : 0);
				fprintf(g_conv_file, "H2REC 2%s%s%s%s\n", (char *)data + 7, strstr((char *)data, " ticks=") ? "" : " ticks=1", fx && !strstr((char *)data, " fxseed=1") ? " fxseed=1" : "", strstr((char *)data, " cam=0") ? "" : " cam=0");
				h2n_log("replay: written again with each tick's state to %s\n", s);
			}
		}
		if (!memcmp(data, "H2REC 1", 7) && (s = strstr((char *)data, " hz=")) && atoi(s + 4) > 0)     /* (made at another rate: each frame another share of a tick - it cannot keep step) */
		{
			const char *now = getenv("H2N_HZ");
			if (!now || atoi(now) != atoi(s + 4)) h2n_log("replay: WARNING: recorded at %d vertical blanks a second, replayed at %s (H2N_HZ): it will not keep step\n", atoi(s + 4), now ? now : "the default");
		}
	}
	p++;
	{
		/* counted first, then filled */
		unsigned pads = 0, mice = 0, checks = 0, ticks = 0, seeds = 0, reqs = 0, pass;
		for (pass = 0; pass < 2; pass++)
		{
			unsigned char *q = p;
			unsigned a = 0, b = 0, c = 0, d = 0, e = 0, f = 0;
			int q_tick = 0; unsigned char q_pay[21];
			memset(q_pay, 0, sizeof(q_pay));
			if (pass)
			{
				g_rp_reqs = (rec_req_entry *)calloc(reqs + 1, sizeof(rec_req_entry));
				g_rp_seeds = (rec_seed_entry *)calloc(seeds + 1, sizeof(rec_seed_entry));
				if (!g_rp_seeds) { free(data); h2n_log("replay: no memory for it\n"); return; }
				g_ts = (rec_tick_entry *)calloc(ticks + 1, sizeof(rec_tick_entry));
				if (!g_ts) { free(data); h2n_log("replay: no memory for it\n"); return; }
				g_rp_pads = (rec_pad_entry *)calloc(pads + 1, sizeof(rec_pad_entry));
				g_rp_mice = (rec_mouse_entry *)calloc(mice + 1, sizeof(rec_mouse_entry));
				g_rp_checks = (rec_check_entry *)calloc(checks + 1, sizeof(rec_check_entry));
				if (!g_rp_pads || !g_rp_mice || !g_rp_checks) { free(data); h2n_log("replay: no memory for it\n"); return; }
			}
			while (q < end)
			{
				int tick = q + 5 <= end ? (int)get32(q + 1) : 0;
				if (*q == 'P' || *q == 'Q')
				{
					unsigned char *next = q_read(q, end, &q_tick, q_pay);
					if (!next) break;
					if (pass)
					{
						rec_pad_entry *e = &g_rp_pads[a];
						e->tick = q_tick; e->flags = q_pay[0]; e->pad.buttons = get32(q_pay + 1); memcpy(e->pad.analog, q_pay + 5, 8);
						memcpy(&e->pad.lx, q_pay + 13, 2); memcpy(&e->pad.ly, q_pay + 15, 2); memcpy(&e->pad.rx, q_pay + 17, 2); memcpy(&e->pad.ry, q_pay + 19, 2);
					}
					a++; q = next; continue;
				}
				else if (*q == 'M' && q + 13 <= end) { if (pass) { g_rp_mice[b].tick = tick; g_rp_mice[b].dx = (long)get32(q + 5); g_rp_mice[b].dy = (long)get32(q + 9); } b++; q += 13; }
				else if (*q == 'C' && q + 25 <= end) { if (pass) { g_rp_checks[c].tick = tick; memcpy(g_rp_checks[c].v, q + 5, 20); } c++; q += 25; }
				else if (*q == 'E' && q + 5 <= end) { if (pass) { g_rp_end_tick = (unsigned)tick; memcpy(g_conv_end, q, 5); g_conv_has_end = 1; } q += 5; continue; }
				else if (*q == 'R' && q + 7 <= end) { if (pass && g_rp_reqs) { g_rp_reqs[f].tick = tick; g_rp_reqs[f].kind = q[5]; g_rp_reqs[f].flags = q[6]; } f++; q += 7; continue; }
				else if (*q == 'G' && q + 9 <= end && q + 9 + get32(q + 5) <= end)
				{	/* (a film) its start's game state */
					if (pass && !film_unpack(q + 9, get32(q + 5), get32(q + 1))) { h2n_log("replay: WARNING: the film's start (its game state) cannot be read: it will not keep step\n"); g_rp_film = 0; }
					else if (pass) h2n_log("replay: a film: its start's game state (%u KB) is loaded at its map's start\n", get32(q + 5) / 1024);
					q += 9 + get32(q + 5); continue;
				}
				else if (*q == 'S' && q + 9 <= end) { if (pass) { g_rp_seeds[e].tick = tick; g_rp_seeds[e].seed = get32(q + 5); } e++; q += 9; continue; }
				else if (*q == 'T' && q + 9 <= end && q + 9 + get32(q + 5) <= end)
				{
					unsigned len = get32(q + 5);
					if (pass) { g_ts[d].tick = tick; g_ts[d].payload = q + 9; g_ts[d].len = len; }
					d++; q += 9 + len; continue;
				}
				else break;                                   /* (cut short: what was written before is used) */
			}
			pads = a; mice = b; checks = c; ticks = d; seeds = e; reqs = f;
		}
		if (g_conv_file)
		{	/* (the readings copied as they are; the checks, the old ticks' states and the end left out - the checks are this run's, rec_check) */
			unsigned char *q = p;
			int q_tick = 0; unsigned char q_pay[21], out[64];
			memset(q_pay, 0, sizeof(q_pay));
			while (q < end)
			{
				unsigned n;
				if (*q == 'P' || *q == 'Q')
				{
					unsigned char *next = q_read(q, end, &q_tick, q_pay);
					if (!next) break;
					if ((n = q_encode(q_tick, q_pay, out))) fwrite(out, 1, n, g_conv_file);
					q = next; continue;
				}
				n = *q == 'M' ? 13 : *q == 'C' ? 25 : *q == 'E' ? 5 : *q == 'S' ? 9 : *q == 'R' ? 7 : (*q == 'T' || *q == 'G') && q + 9 <= end ? 9 + get32(q + 5) : 0;
				if (!n || q + n > end) break;
				if (*q == 'G' || *q == 'R') fwrite(q, 1, n, g_conv_file);
				if (*q == 'M' && (get32(q + 5) || get32(q + 9))) fwrite(q, 1, n, g_conv_file);
				q += n;
			}
			fflush(g_conv_file);
		}
		g_rp_pad_n = pads; g_rp_mouse_n = mice; g_rp_check_n = checks; g_ts_n = ticks; g_rp_seed_n = seeds; g_rp_req_n = reqs;
		if (reqs) h2n_log("replay: %u reverts or level restarts, carried out at their ticks (the replay's own left out)\n", reqs);
		if (seeds) h2n_log("replay: %u later map starts' seeds\n", seeds);
		if (ticks && !h2n_env_int("H2N_REPLAY_TICKS", 1)) { h2n_log("replay: its %u ticks' states not used (H2N_REPLAY_TICKS=0)\n", ticks); g_ts_n = 0; }
		else if (ticks) h2n_log("replay: %u ticks' states (version 2): each tick's input laid over the game's, at any rate\n", ticks);
		if (!g_rp_end_tick && pads) g_rp_end_tick = (unsigned)g_rp_pads[pads - 1].tick;
		h2n_log("replay: %u controller readings, %u mouse readings, %u position checks, up to level tick %u (%.1f minutes)\n", pads, mice, checks, g_rp_end_tick, g_rp_end_tick / 1800.0);
	}
	if (g_ts_n) g_rp_data = data; else free(data);
	g_rec = 2;
	if (g_conv_file) atexit(rec_at_exit);
}
static void rec_init(void)
{
	const char *record = getenv("H2N_RECORD"), *replay = getenv("H2N_REPLAY");
	g_rec = 0;
	if (replay && *replay) replay_load(replay);
	else if (record && *record)
	{
		const char *map = getenv("H2N_AUTOSTART"), *diff = getenv("H2N_AUTODIFF"), *seed = getenv("H2N_AUTOSEED"), *fixed = getenv("H2N_FIXEDSTEP");
		g_rec_file = h2n_real_fopen(record, "wb");
		if (!g_rec_file) { h2n_log("recording: %s cannot be written\n", record); return; }
		fprintf(g_rec_file, "H2REC 2 map=%s diff=%s seed=%s sens=%g zoom=%g invert=%d hz=%s fixedstep=%s interp=%d ticks=1 fxseed=1 sndseed=1 cam=0\n", map ? map : "-", diff ? diff : "0", seed ? seed : "1",
			h2n_mouse_sensitivity(), h2n_mouse_zoom(), h2n_mouse_invert(), getenv("H2N_HZ") ? getenv("H2N_HZ") : "-", fixed ? fixed : "0", getenv("H2N_INTERP") ? atoi(getenv("H2N_INTERP")) : 1);
		g_rec = 1;
		atexit(rec_at_exit);
		h2n_log("recording: port 1's input to %s from when %s runs%s\n", record, map ? map : "(no H2N_AUTOSTART: nothing will be recorded)",
			fixed && atoi(fixed) ? "" : " - live (no fixed step): each tick's state recorded, which a replay lays over the game");
	}
	else if (film_wanted())
	{	/* (recent films) recording, with no file until a campaign map starts (film_map_started) */
		g_rec = 1; g_film_armed = 1; g_film_on = film_on_now();
		atexit(rec_at_exit);
		h2n_log("film: each campaign mission is recorded to %s while Recent Films is on (now %s; the last %d kept): PC Options / settings.ini recent_films, looked at as each mission starts\n",
			g_film_dir, g_film_on ? "on" : "off", g_film_keep);
	}
	if (g_rec == 1 ? g_film_armed : g_rp_film) film_hook();
}
static void rec_check(int tick)
{
	float v[5];
	unsigned char b[25];
	unsigned i;
	if ((unsigned)tick / 30 == g_rec_last_check) return;
	g_rec_last_check = (unsigned)tick / 30;
	if (g_rec == 1) { if (!h2n_player_check(v)) return; b[0] = 'C'; put32(b + 1, (unsigned)tick); memcpy(b + 5, v, 20); rec_write(b, 25); return; }
	if (g_conv_file && h2n_player_check(v)) { b[0] = 'C'; put32(b + 1, (unsigned)tick); memcpy(b + 5, v, 20); fwrite(b, 1, 25, g_conv_file); }   /* (written again: this run's own checks) */
	while (g_rp_check_at < g_rp_check_n && g_rp_checks[g_rp_check_at].tick < tick) g_rp_check_at++;
	if (g_rp_check_at >= g_rp_check_n || g_rp_checks[g_rp_check_at].tick != tick) return;
	{
		const float *want = g_rp_checks[g_rp_check_at++].v;
		float worst = 0.0f;
		if (!h2n_player_check(v)) { g_rp_off++; if (g_rp_off == 1) { g_rp_off_tick = (unsigned)tick; h2n_log("replay: OUT OF STEP at level tick %d: no player now, where the recording has one at %.3f %.3f %.3f\n", tick, want[0], want[1], want[2]); } return; }
		g_rp_checked++;
		for (i = 0; i < 5; i++) { float d = v[i] - want[i]; if (d < 0) d = -d; if (d > worst) worst = d; }
		if (worst > g_rp_worst) g_rp_worst = worst;
		if (worst > 0.001f && g_rp_off++ == 0)
		{
			g_rp_off_tick = (unsigned)tick;
			h2n_log("replay: OUT OF STEP at level tick %d (%.1f minutes in): position %.3f %.3f %.3f facing %.4f %.4f, recorded %.3f %.3f %.3f facing %.4f %.4f\n", tick, tick / 1800.0,
				v[0], v[1], v[2], v[3], v[4], want[0], want[1], want[2], want[3], want[4]);
		}
		if (g_rp_checked % 60 == 0)
			h2n_log("replay: level tick %d: %u checks, %s (largest difference %.4f); readings: %u passed over, %u held over\n", tick, g_rp_checked,
				g_rp_off ? "out of step" : "in step", g_rp_worst, g_rp_skipped, g_rp_reused);
	}
}
/* (H2N_REPLAY_TRACE=file) each tick of a replay: the game's seed, objects and their places' hash; H2N_REPLAY_DUMP=tick
   also every object at that tick - two replays' files compared show the first tick they part */
int __cdecl h2n_state_hash(unsigned *out, FILE *dump);
static FILE *g_trace_file;
static int h2n_env_tick(const char *name, int otherwise) { const char *v = getenv(name); return v && *v ? atoi(v) : otherwise; }
/* (trace) a hash of each of the game state's data arrays (objects, effects, particles, ... - found by their signature
   0x64407440 at +0x2c of the header): two replays' lines compared name the first array that parts, and the tick */
static void trace_pools(FILE *out, int tick)
{
	const char *want = getenv("H2N_REPLAY_POOLDUMP");          /* (and these arrays' every word, ticks H2N_REPLAY_POOLDUMP_FROM..TO) */
	int from = h2n_env_tick("H2N_REPLAY_POOLDUMP_FROM", 0), to = h2n_env_tick("H2N_REPLAY_POOLDUMP_TO", 1 << 30);
	DWORD base = *(volatile DWORD *)(0x4e3b60u + 0x2520), size = *(volatile DWORD *)(0x4e3b60u + 0x2524), at;
	if (base < 0x10000u || !size || size > 0x4000000u) return;
	fprintf(out, "  pools");
	for (at = base + 0x2c; at + 4 <= base + size; at += 4)
	{
		const unsigned char *h;
		char name[33];
		DWORD max, each, data, bytes, k, hash = 2166136261u;
		if (*(const DWORD *)(ULONG_PTR)at != 0x64407440u) continue;
		h = (const unsigned char *)(ULONG_PTR)(at - 0x2c);
		memcpy(name, h, 32); name[32] = 0;
		max = *(const DWORD *)(h + 0x20); each = *(const DWORD *)(h + 0x24); data = *(const DWORD *)(h + 0x44);
		if (!name[0] || max > 65536 || !each || each > 0x10000 || data < base || data >= base + size) continue;
		bytes = max * each;
		if (data + bytes > base + size) bytes = base + size - data;
		{   /* (words never read whose bits are another system's leftovers: left out of the hash, not of the dump) the actor's path
		       location entries (+0x5b8, +0x5c0, +0x5c8: short type, short unknown02, long index - path.cpp only compares type and
		       index): unknown02 is the pathfinder's stack padding, which holds what the resource cache's allocator
		       (physical_memory_allocator_reserve, its least-recently-used candidates) left there, and that follows the frames drawn */
			int actor = each == 0x888 && !strcmp(name, "actor");
			/* the antennas (flexible_chain.cpp) are stepped by the frame update (game_loop_frame_update ->
			   antennas_chains_advance_all(frame seconds)) and caught up when drawn, and nothing but their own drawing reads
			   them: only the header is hashed (salt, fixed, tag, object), not the frame-counted idle_ticks (+6), the
			   origin (+0x10) or the nodes (+0x1c) */
			int antenna = !strcmp(name, "antenna");
			/* the object looping sounds: the ambience loops (type 0 with a source, sound_looping_paths.cpp) are faded by
			   each frame's seconds toward targets from the listener's place and freed when silent, so they start and end
			   on frames, and the loops made after them take other slots and salts; every loop's state and flags follow
			   the listener each frame (object_looping_sound_update), and a loop told to stop (flags bit 1) is freed when its
			   fade has played out. Only the sound reads them: the hash is of the live loops not stopping, but the ambience
			   ones, in any order - each one's type and tag, and the owner and named value of an
			   object's loop (1) or the end time of a timed one (4) */
			int loops = each == 0x18 && !strcmp(name, "object looping sounds");
			if (loops)
			{
				DWORD sum = 0, live = 0;
				for (k = 0; k + 0x18 <= bytes; k += 0x18)
				{
					const unsigned char *r = (const unsigned char *)(ULONG_PTR)(data + k);
					DWORD one = 2166136261u, type = r[3], v[4], n = 2, j;
					if (!*(const unsigned short *)r || (r[4] & 2) || (type == 0 && (signed char)r[0x14] != -1)) continue;
					v[0] = type; v[1] = *(const DWORD *)(r + 0xc);
					if (type == 1) { v[2] = *(const DWORD *)(r + 0x10); v[3] = *(const DWORD *)(r + 0x14); n = 4; }
					if (type == 4) { v[2] = *(const DWORD *)(r + 0x10); n = 3; }
					for (j = 0; j < n; j++) { one ^= v[j]; one *= 16777619u; }
					sum += one; live++;
				}
				hash = (hash ^ sum) * 16777619u; hash = (hash ^ live) * 16777619u;
			}
			for (k = 0; !loops && k + 4 <= bytes; k += 4)
			{
				DWORD w = *(const DWORD *)(ULONG_PTR)(data + k), o = k % each;
				if (antenna && o >= 0x10) continue;
				if (antenna && o == 4) w &= 0xffffu;
				if (actor && (o == 0x5b8 || o == 0x5c0 || o == 0x5c8)) w &= 0xffffu;
				hash ^= w; hash *= 16777619u;
			}
		}
		for (k = 0; name[k]; k++) if (name[k] == ' ') name[k] = '_';
		fprintf(out, " %s=%08lx", name, (unsigned long)hash);
		if (want && strstr(want, name) && tick >= from && tick <= to)
		{
			fprintf(out, "\n  pool %s each %lu:", name, (unsigned long)each);
			for (k = 0; k + 4 <= bytes; k += 4) fprintf(out, " %08lx", (unsigned long)*(const DWORD *)(ULONG_PTR)(data + k));
			fprintf(out, "\n  pools");
		}
	}
	fprintf(out, "\n");
}
/* (trace, H2N_REPLAY_SEEDWATCH=from,to) a hardware breakpoint on the second seed (g_4e7408 +4) over those ticks: each
   write's code address, the seed after it and the code addresses on the stack - two replays' lists compared name the
   code that drew a different number of times */
#define SW_MAX 20000
static struct { int tick; DWORD eip, value, stack[6], stime, vb, win, esp, found[3]; } g_sw[SW_MAX];
int __cdecl h2n_ip_own_window(void);   /* (interp.c) the local units' own fields are blended right now */
static volatile LONG g_sw_n;
static DWORD g_sw_addr, g_sw_main;
static int g_sw_tick;
static LONG CALLBACK sw_handler(EXCEPTION_POINTERS *e)
{
	CONTEXT *c = e->ContextRecord;
	if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(c->Dr6 & 1)) return EXCEPTION_CONTINUE_SEARCH;
	c->Dr6 = 0;
	{
		LONG n = g_sw_n;
		if (n < SW_MAX)
		{
			DWORD *sp = (DWORD *)c->Esp;
			int k = 0, i;
			g_sw[n].tick = g_sw_tick; g_sw[n].eip = (DWORD)e->ExceptionRecord->ExceptionAddress; g_sw[n].value = *(DWORD *)g_sw_addr;
			for (i = 0; i < 1024 && k < 6; i++) { DWORD v = sp[i]; if ((v >= 0x12000u && v < 0x379000u) || (v >= 0x596000u && v < 0xa1f000u)) g_sw[n].stack[k++] = v; }
			while (k < 6) g_sw[n].stack[k++] = 0;
			{ DWORD snd = *(volatile DWORD *)0x4E6380u; g_sw[n].stime = snd >= 0x10000u ? *(DWORD *)(snd + 0x84) : 0; }
			g_sw[n].vb = (DWORD)*(volatile __int64 *)0x485AB0u;
			g_sw[n].win = (DWORD)h2n_ip_own_window();
			g_sw[n].esp = getenv("H2N_SW_EDI") ? c->Edi : c->Esp;   /* (H2N_SW_EDI=1: the edi register in its place) */
			{   /* (testing, H2N_SW_SCAN=1) where else the new value is: the ai's scratch block and the stack below, first 3 places */
				static int scan = -1; DWORD v = g_sw[n].value, b = *(volatile DWORD *)0x510c44u, a; int f = 0;
				if (scan < 0) { const char *w = getenv("H2N_SW_SCAN"); scan = w && atoi(w); }
				g_sw[n].found[0] = g_sw[n].found[1] = g_sw[n].found[2] = 0;
				if (scan && b >= 0x10000u) for (a = b; a + 4 <= b + 0x452e8u && f < 3; a += 2) if (*(DWORD *)a == v) g_sw[n].found[f++] = a;
				if (scan) for (a = c->Esp - 0x8000u; a + 4 <= c->Esp + 0x4000u && f < 3; a += 2) if (*(DWORD *)a == v && a != g_sw_addr) g_sw[n].found[f++] = a;
			}
			g_sw_n = n + 1;
		}
	}
	return EXCEPTION_CONTINUE_EXECUTION;
}
static DWORD WINAPI sw_set(LPVOID on)
{
	HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, g_sw_main);
	CONTEXT c;
	if (!t) return 0;
	SuspendThread(t);
	memset(&c, 0, sizeof(c)); c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
	GetThreadContext(t, &c);
	if (on) { const char *rw = getenv("H2N_REPLAY_WATCHRW"); c.Dr0 = g_sw_addr; c.Dr7 = (c.Dr7 & ~0x000f0003u) | 1u | ((rw && atoi(rw) ? 3u : 1u) << 16) | (3u << 18); }   /* (local, on write - or read too - 4 bytes) */
	else { c.Dr0 = 0; c.Dr7 &= ~0x000f0003u; }
	SetThreadContext(t, &c);
	ResumeThread(t);
	CloseHandle(t);
	return 0;
}
typedef HANDLE (WINAPI *sw_create_t)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD);
static HANDLE sw_thread(LPVOID on)
{
	sw_create_t create = (sw_create_t)GetProcAddress(GetModuleHandleA("kernel32.dll"), "CreateThread");
	return create ? create(NULL, 0, sw_set, on, 0, NULL) : NULL;
}
/* (H2N_REPLAY_WATCHPOOL=array,element,offset - with H2N_REPLAY_SEEDWATCH=from,to for the ticks) the watch on one word of a
 * game state data array instead: the array found by its name as the pools line has it */
static DWORD pool_word(const char *spec)
{
	char want[40]; unsigned idx = 0, off = 0;
	DWORD base = *(volatile DWORD *)(0x4e3b60u + 0x2520), size = *(volatile DWORD *)(0x4e3b60u + 0x2524), at;
	if (sscanf(spec, "%39[^,],%u,%x", want, &idx, &off) != 3 || base < 0x10000u || !size || size > 0x4000000u) return 0;
	if (!strcmp(want, "addr")) return off;   /* (addr,0,0x<address>: a word anywhere) */
	if (!strcmp(want, "aiscratch")) { DWORD b = *(volatile DWORD *)0x510c44u; return b >= 0x10000u ? b + idx * 0x22974u + off : 0; }   /* (the ai's scratch buffer idx) */
	if (!strcmp(want, "player")) { DWORD __cdecl h2n_local_unit_object(int u); DWORD o = h2n_local_unit_object((int)idx); return o ? o + off : 0; }   /* (local player idx's unit) */
	for (at = base + 0x2c; at + 4 <= base + size; at += 4)
	{
		const unsigned char *h;
		char name[33];
		DWORD k;
		if (*(const DWORD *)(ULONG_PTR)at != 0x64407440u) continue;
		h = (const unsigned char *)(ULONG_PTR)(at - 0x2c);
		memcpy(name, h, 32); name[32] = 0;
		for (k = 0; name[k]; k++) if (name[k] == ' ') name[k] = '_';
		if (strcmp(name, want) || idx >= *(const DWORD *)(h + 0x20) || (strcmp(want, "object") && off + 4 > *(const DWORD *)(h + 0x24))) continue;
		if (!strcmp(want, "object"))                                       /* (an object: its own memory, by its index) */
		{ DWORD o = *(const DWORD *)(ULONG_PTR)(*(const DWORD *)(h + 0x44) + idx * *(const DWORD *)(h + 0x24) + 8); return o >= 0x10000u ? o + off : 0; }
		return *(const DWORD *)(h + 0x44) + idx * *(const DWORD *)(h + 0x24) + off;
	}
	return 0;
}
static void seed_watch(FILE *out, int tick)
{
	static int from = -2, to, armed;
	if (from == -2)
	{
		const char *v = getenv("H2N_REPLAY_SEEDWATCH");
		from = -1;
		if (v && *v && sscanf(v, "%d,%d", &from, &to) != 2) from = -1;
		if (from >= 0) AddVectoredExceptionHandler(1, sw_handler);
	}
	if (from < 0) return;
	{
		LONG i, n = g_sw_n;
		for (i = 0; i < n; i++) {
			fprintf(out, "  seedw %d t%lu v%lu w%lu %08lx -> %08lx  %08lx %08lx %08lx %08lx %08lx %08lx\n", g_sw[i].tick, (unsigned long)g_sw[i].stime, (unsigned long)g_sw[i].vb, (unsigned long)g_sw[i].win, (unsigned long)g_sw[i].eip, (unsigned long)g_sw[i].value,
				(unsigned long)g_sw[i].stack[0], (unsigned long)g_sw[i].stack[1], (unsigned long)g_sw[i].stack[2], (unsigned long)g_sw[i].stack[3], (unsigned long)g_sw[i].stack[4], (unsigned long)g_sw[i].stack[5]);
			fprintf(out, "  seedw+ esp %08lx found %08lx %08lx %08lx\n", (unsigned long)g_sw[i].esp, (unsigned long)g_sw[i].found[0], (unsigned long)g_sw[i].found[1], (unsigned long)g_sw[i].found[2]);
		}
		g_sw_n = 0;
	}
	g_sw_tick = tick;
	if (!armed && tick >= from && tick <= to)
	{
		DWORD g = *(volatile DWORD *)0x4E7408u;
		HANDLE h;
		if (g < 0x10000u) return;
		g_sw_addr = g + 4; g_sw_main = GetCurrentThreadId();
		{ const char *w = getenv("H2N_REPLAY_WATCHGAMESEED"); if (w && atoi(w)) g_sw_addr = g; }   /* (or the game seed, g_4e7408 +0) */
		{ const char *w = getenv("H2N_REPLAY_WATCHSOUND"); DWORD snd = *(volatile DWORD *)0x4E6380u; if (w && atoi(w) && snd >= 0x10000u) g_sw_addr = snd + 0x80; }   /* (or the sound clock's base) */
		{ const char *w = getenv("H2N_REPLAY_WATCHPOOL"); DWORD a; if (w && *w && (a = pool_word(w))) g_sw_addr = a; }   /* (or a word of a data array) */
		if ((h = sw_thread((LPVOID)1))) { WaitForSingleObject(h, INFINITE); CloseHandle(h); }
		armed = 1;
		fprintf(out, "  seedw armed at %08lx\n", (unsigned long)g_sw_addr);
	}
	else if (armed == 1 && tick > to)
	{
		HANDLE h;
		if ((h = sw_thread((LPVOID)0))) { WaitForSingleObject(h, INFINITE); CloseHandle(h); }
		armed = 2;
	}
}
static void rec_trace(int tick)
{
#define f g_trace_file
	static int ready, last = -1, dump_at = -1;
	unsigned v[5];
	if (!ready)
	{
		const char *name = getenv("H2N_REPLAY_TRACE"), *d = getenv("H2N_REPLAY_DUMP");
		ready = 1;
		if (name && *name) f = h2n_real_fopen(name, "w");
		if (d && *d) dump_at = atoi(d);
	}
	if (!f || tick == last) return;
	last = tick;
	if (!h2n_state_hash(v, NULL)) return;
	fprintf(f, "%d seed %08x objects %u places %08x facing %08x %08x frame %u\n", tick, v[0], v[1], v[2], v[3], v[4], h2n_frames());
	{ const char *pools = getenv("H2N_REPLAY_POOLS"); if (!pools || atoi(pools)) trace_pools(f, tick); }
	seed_watch(f, tick);
	{ unsigned short cw; unsigned int mx; __asm__ volatile ("fnstcw %0" : "=m"(cw)); __asm__ volatile ("stmxcsr %0" : "=m"(mx)); fprintf(f, "  fpu cw %04x mxcsr %08x\n", cw, mx); }   /* (s11b) the floating point modes the tick runs in */
	{ DWORD snd = *(volatile DWORD *)0x4E6380u; if (snd >= 0x10000u) fprintf(f, "  sclock vb %lu last %lu time %lu base %lu elapsed %08lx\n", (unsigned long)*(volatile __int64 *)0x485AB0u, (unsigned long)*(volatile __int64 *)0x4E6398u, (unsigned long)*(DWORD *)(snd + 0x84), (unsigned long)*(DWORD *)(snd + 0x80), (unsigned long)*(DWORD *)(snd + 0x84 + 4 * 0)); }
	if (tick == dump_at)
	{
		char name[300];
		FILE *m;
		unsigned at;
		h2n_state_hash(v, f);
		snprintf(name, sizeof(name), "%s.mem", getenv("H2N_REPLAY_TRACE"));
		if ((m = h2n_real_fopen(name, "wb")))                              /* (every writable page of the program's own image: two runs' globals compared) */
		{
			for (at = 0x11000; at < 0x1700000; at += 4096)
			{
				MEMORY_BASIC_INFORMATION mi;
				if (!VirtualQuery((void *)at, &mi, sizeof(mi)) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) continue;
				if (!(mi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) continue;
				fwrite(&at, 4, 1, m); fwrite((void *)at, 4096, 1, m);
			}
			{	/* (and the game state: objects, players, the game's own heaps - game_state_globals at 0x4e3b60: +0x2520 base, +0x2524 size) */
				DWORD base = *(volatile DWORD *)(0x4e3b60u + 0x2520), size = *(volatile DWORD *)(0x4e3b60u + 0x2524);
				if (base >= 0x10000u && size && size < 0x4000000u)
					for (at = base; at < base + size; at += 4096) { fwrite(&at, 4, 1, m); fwrite((void *)at, 4096, 1, m); }
			}
			fclose(m);
		}
	}
	if (dump_at >= 0 && tick >= dump_at - 1 && tick <= dump_at + 1)       /* (and the observer record of user 0 around it) */
	{
		const unsigned *o = (const unsigned *)0x4E9BD4u;
		unsigned k;
		fprintf(f, "  observer");
		for (k = 0; k < 0x358 / 4; k++) fprintf(f, " %03x:%08x", k * 4, o[k]);
		fprintf(f, "\n");
	}
	if (tick % 300 == 0) fflush(f);
#undef f
}
/* (interp.c h2n_ip_tick_before, inside the tick loop before each tick) what the tick is about to read of local player 0's
 * control: its player_control entry (*(0x4ED284) + 0x14, 0x94 bytes: the unit, the facing +0x10, the action, the aim) -
 * a per-tick recording's candidate, compared between replays at other frame rates */
/* H2N_REPLAY_PC=<trace>: (a per-tick replay's test) each tick's entry as that trace's "pc" lines have it, written over the
 * one the frames made, just before the tick reads it */
static DWORD (*g_pc_rows)[37]; static int g_pc_n = -1; static unsigned g_pc_set;
static void pc_load(void)
{
	const char *name = getenv("H2N_REPLAY_PC");
	FILE *in;
	char line[1024];
	g_pc_n = 0;
	if (!name || !*name || !(in = h2n_real_fopen(name, "r"))) return;
	g_pc_rows = calloc(40000, sizeof(*g_pc_rows));
	while (g_pc_rows && fgets(line, sizeof(line), in))
	{
		int t, k, at = 0, used;
		char *p = line;
		if (strncmp(p, "  pc ", 5) || sscanf(p + 5, "%d%n", &t, &used) != 1 || t < 0 || t >= 40000) continue;
		p += 5 + used;
		if (!strncmp(p, " again", 6)) continue;                      /* (the first of a tick's) */
		for (k = 0; k < 37 && sscanf(p, " %lx%n", &g_pc_rows[t][k], &at) == 1; k++) p += at;
		if (k == 37 && t + 1 > g_pc_n) g_pc_n = t + 1;
	}
	fclose(in);
	h2n_log("replay: player control of %d ticks from %s, written before each tick\n", g_pc_n, name);
}
/* (a per-tick recording's test) the tick's whole input, the simulation block game_loop_tick (0x137fe0) takes from the
 * simulation world (0x682e0) and hands to 0x683a0 and on through the tick (the player actions at +0xc, the units' controls,
 * the player updates): H2N_BLOCKREC=<file> writes it each level tick (tick, then 0x4048 bytes), H2N_BLOCKPLAY=<file> puts
 * that file's back over it before the tick uses it. game_loop_tick's call of 0x683a0 goes through block_take. */
extern char game_block_apply[] __asm__("?simulation_apply_tick_update@@YGXPAE@Z");
extern char game_loop_tick_fn[] __asm__("?game_loop_tick@@YIXXZ");
typedef void (__attribute__((stdcall)) *block_apply_fn)(BYTE *block);
static FILE *g_blk_rec, *g_blk_play; static unsigned g_blk_n, g_blk_set, g_blk_miss;
static int g_blk_play_tick = -1; static BYTE g_blk_buf[0x4048];
int h2n_env_int(const char *name, int otherwise);
#define BLK_EXTRA TS_EXTRA  /* (after the block: local player 0's control entry, *(0x4ED284) + 0x14, its camera record, 0x4E9BD4, the local seed *(0x4E7408) + 4) */
static BYTE g_blk_extra[BLK_EXTRA];
static void __attribute__((stdcall)) block_take(BYTE *block)
{
	int tick = h2n_autotest_tick();
	DWORD pc = *(volatile DWORD *)0x4ED284u;
	if (tick >= 0 && g_blk_rec && pc >= 0x10000u)
	{
		fwrite(&tick, 4, 1, g_blk_rec); fwrite(block, 0x4048, 1, g_blk_rec);
		fwrite((void *)(pc + 0x14), 0x94, 1, g_blk_rec); fwrite((void *)0x4E9BD4u, 0x358, 1, g_blk_rec); fwrite((void *)(*(volatile DWORD *)0x4E7408u + 4), 4, 1, g_blk_rec);
		g_blk_n++; if (!(g_blk_n % 300)) fflush(g_blk_rec);
	}
	if (tick >= 0 && pc >= 0x10000u && ((g_rec == 1 && g_rec_file) || g_conv_file))
	{	/* (version 2) the tick's state, against the one before */
		FILE *out = g_conv_file ? g_conv_file : g_rec_file;
		unsigned char head[9]; unsigned len; int key = tick - g_ts_last_key >= TS_KEY_EVERY || tick < g_ts_last_key;
		memcpy(g_ts_state, block, TS_BLOCK); memcpy(g_ts_state + TS_BLOCK, (void *)(pc + 0x14), 0x94);
		/* (the camera record left out, cam=0: a replay makes the same one - tested on a live recording at 60 and 120 Hz) */
		memcpy(g_ts_state + TS_BLOCK + 0x94 + 0x358, (void *)(*(volatile DWORD *)0x4E7408u + 4), 4);
		if (key) g_ts_last_key = tick;
		len = ts_encode(g_ts_state, g_ts_prev, key);
		head[0] = 'T'; put32(head + 1, (unsigned)tick); put32(head + 5, len);
		fwrite(head, 1, 9, out); fwrite(g_ts_out, 1, len, out);
		memcpy(g_ts_prev, g_ts_state, TS_SIZE);
		g_ts_written++; g_ts_bytes += 9 + len;
		if (!(g_ts_written % 300)) fflush(out);
	}
	if (tick >= 0 && pc >= 0x10000u && g_rec == 2 && g_ts_n)
	{	/* (version 2 replay) the recording's state for this tick laid over the game's */
		while (g_ts_at < g_ts_n && g_ts[g_ts_at].tick <= tick)
		{
			if (!ts_decode(g_ts[g_ts_at].payload, g_ts[g_ts_at].len, g_ts_play)) h2n_log("replay: tick %d's state is damaged\n", g_ts[g_ts_at].tick);
			g_ts_cur_tick = g_ts[g_ts_at++].tick;
		}
		if (g_ts_cur_tick == tick)
		{
			static int parts = -1;          /* (test) H2N_REPLAY_TICK_PARTS: 1 the player's control, 2 the camera record, 4 the local seed */
			if (parts < 0) { parts = h2n_env_int("H2N_REPLAY_TICK_PARTS", g_rp_nocam ? 5 : 7); if (parts != (g_rp_nocam ? 5 : 7)) h2n_log("replay: the ticks' states: only parts %d laid over (H2N_REPLAY_TICK_PARTS)\n", parts); }
			memcpy(block, g_ts_play, TS_BLOCK);
			if (parts & 1) memcpy((void *)(pc + 0x14), g_ts_play + TS_BLOCK, 0x94);
			if (parts & 2) memcpy((void *)0x4E9BD4u, g_ts_play + TS_BLOCK + 0x94, 0x358);
			if (parts & 4) memcpy((void *)(*(volatile DWORD *)0x4E7408u + 4), g_ts_play + TS_BLOCK + 0x94 + 0x358, 4);
			g_ts_used++;
		}
		else g_ts_missed++;
	}
	if (tick >= 0 && g_blk_play && pc >= 0x10000u)
	{
		while (g_blk_play_tick < tick && fread(&g_blk_play_tick, 4, 1, g_blk_play) == 1 && fread(g_blk_buf, 0x4048, 1, g_blk_play) == 1 && fread(g_blk_extra, BLK_EXTRA, 1, g_blk_play) == 1) {}
		if (g_blk_play_tick == tick)
		{
			memcpy(block, g_blk_buf, 0x4048);
			if (h2n_env_int("H2N_BLOCKPLAY_PC", 1)) memcpy((void *)(pc + 0x14), g_blk_extra, 0x94);
			if (h2n_env_int("H2N_BLOCKPLAY_CAM", 1)) memcpy((void *)0x4E9BD4u, g_blk_extra + 0x94, 0x358);
			if (h2n_env_int("H2N_BLOCKPLAY_SEED", 1)) memcpy((void *)(*(volatile DWORD *)0x4E7408u + 4), g_blk_extra + 0x94 + 0x358, 4);
			g_blk_set++;
		}
		else g_blk_miss++;
		if (g_trace_file && !((g_blk_set + g_blk_miss) % 1000)) fprintf(g_trace_file, "  blocks put back %u, missing %u\n", g_blk_set, g_blk_miss);
	}
	{   /* (interp.c h2n_ip_tick_before) the unused stack cleared again: the file written here, or read, leaves different
	       locals behind for the tick that follows (H2N_TICK_SCRUB=0: as before) */
		static int on = -1; int h2n_async_step(void); void h2n_scrub_stack(unsigned bytes);
		if (on < 0) on = h2n_env_int("H2N_TICK_SCRUB", 1) ? 1 : 0;
		if (on && h2n_async_step()) h2n_scrub_stack(0x40000);
	}
	((block_apply_fn)(void *)game_block_apply)(block);
}
/* (record / replay) the effects' own seed: effects_advance_tick creates particle systems whose emitters draw on the
 * local seed (*(0x4E7408) + 4) as many times as the particles' state asks - and the particles move each drawn frame,
 * so the count followed the frame rate and the smoothing. Later in the same tick sound_choose_permutation picks a
 * dialogue line from that seed: a replay at another rate, or with smoothing off, said another line (vocalization
 * records) and the actors parted from there. The local seed is put back after the effects' tick, so what they draw
 * changes nothing after them. On for new recordings (fxseed=1 in the header) and their replays; H2N_FX_SEED=0/1
 * overrides; older recordings were made without it. */
extern char game_effects_advance_tick[] __asm__("?effects_advance_tick@@YIXXZ");
static int g_fx_seed;
int h2n_rec_leakfix(void);
static void effects_tick(void)
{
	DWORD at = *(volatile DWORD *)0x4E7408u, keep = 0;
	if (!h2n_rec_leakfix() || (g_rec == 2 && !g_rp_fxseed)) { ((void (*)(void))(void *)game_effects_advance_tick)(); return; }   /* (recent films off now, or a replay made without it: the game's own) */
	if (at >= 0x10000u) keep = *(volatile DWORD *)(at + 4);
	((void (*)(void))(void *)game_effects_advance_tick)();
	if (at >= 0x10000u && at == *(volatile DWORD *)0x4E7408u) *(volatile DWORD *)(at + 4) = keep;
}
static void effects_hook(BYTE *from)
{
	BYTE *at;
	DWORD was;
	g_fx_seed = h2n_env_int("H2N_FX_SEED", g_rec == 1 || (g_rec == 2 && g_rp_fxseed) ? 1 : 0);
	if (!g_fx_seed || g_rec <= 0) return;
	VirtualProtect(from, 0x300, PAGE_EXECUTE_READWRITE, &was);
	for (at = from; at < from + 0x300; at++)
		if (at[0] == 0xE8 && at + 5 + *(long *)(at + 1) == (BYTE *)game_effects_advance_tick)
		{
			*(long *)(at + 1) = (long)((BYTE *)(void *)effects_tick - (at + 5));
			h2n_log("replay: the effects' tick keeps the local seed as it found it (fxseed, call at %p)\n", (void *)at);
			break;
		}
	VirtualProtect(from, 0x300, was, &was);
	FlushInstructionCache(GetCurrentProcess(), from, 0x300);
	if (at >= from + 0x300) h2n_log("replay: WARNING: effects_advance_tick's call not found in game_loop_tick\n");
}
/* (record / replay) the sounds' own seed: sound_playback_start draws on the local seed (*(0x4E7408) + 4) - whether the sound
 * can be heard, its random gain, and sound_choose_unused_permutation, which draws until it finds a permutation the sound
 * system's used mask (g_51ebd4's sets) has not had lately. That mask is written by every sound started, the ones a drawn
 * frame starts too (the looping sounds' details, game_looping_sounds_update on the frame's seconds), so a sound started in
 * a tick drew another number of times at another frame rate, and a dialogue line chosen later in the tick
 * (sound_choose_permutation, vocalization records) was another one: a 60 Hz replay of a film parted from it. Each sound
 * start, in a recording or replay, draws on a seed of its own (the game's seed, the tick, the call), and the local seed is
 * put back after it. On for new recordings (sndseed=1 in the header) and their replays; H2N_SOUND_SEED=0/1 overrides. */
extern char game_sound_playback_start[] __asm__("?sound_playback_start@@YIJJPAUs_looping_detail_request@@PAJ@Z");
extern char game_sound_play_with_effect[] __asm__("?sound_play_with_effect@@YIJPAUs_sound_play_state@@J@Z");
extern char game_looping_sounds_update[] __asm__("?looping_sounds_update@@YIX_N@Z");
typedef long (__attribute__((fastcall)) *sound_start_fn)(long tag, void *request, long *reason);
int h2n_rec_leakfix(void);
static unsigned g_snd_seeded;
static long __attribute__((fastcall)) sound_start(long tag, void *request, long *reason)
{
	static DWORD last_tick = 0xffffffffu, calls;
	DWORD g = *(volatile DWORD *)0x4E7408u, time = *(volatile DWORD *)0x510C54u, tick, kept, h;
	long r;
	if (!h2n_rec_leakfix() || (g_rec == 2 && !g_rp_sndseed) || g < 0x10000u || time < 0x10000u) return ((sound_start_fn)(void *)game_sound_playback_start)(tag, request, reason);
	tick = *(volatile DWORD *)(time + 8);
	if (tick != last_tick) { last_tick = tick; calls = 0; }
	h = (*(volatile DWORD *)g ^ 0x7F4A7C15u) * 0x85EBCA6Bu;
	h = (h ^ tick) * 0xC2B2AE35u;
	h = (h ^ (calls++ << 8) ^ (DWORD)tag) * 0x27D4EB2Fu;
	kept = *(volatile DWORD *)(g + 4);
	*(volatile DWORD *)(g + 4) = h ^ (h >> 15);
	r = ((sound_start_fn)(void *)game_sound_playback_start)(tag, request, reason);
	*(volatile DWORD *)(g + 4) = kept;
	g_snd_seeded++;
	return r;
}
static int call_redirect_all(BYTE *from, unsigned span, void *callee, void *to)
{
	BYTE *at;
	DWORD was;
	int found = 0;
	VirtualProtect(from, span, PAGE_EXECUTE_READWRITE, &was);
	for (at = from; at + 5 <= from + span; at++)
		if (at[0] == 0xE8 && at + 5 + *(long *)(at + 1) == (BYTE *)callee) { *(long *)(at + 1) = (long)((BYTE *)to - (at + 5)); found++; at += 4; }
	VirtualProtect(from, span, was, &was);
	FlushInstructionCache(GetCurrentProcess(), from, span);
	return found;
}
static void sound_seed_hook(void)
{
	int on = h2n_env_int("H2N_SOUND_SEED", g_rec == 1 || (g_rec == 2 && g_rp_sndseed) ? 1 : 0), a, b;
	if (!on || g_rec <= 0) return;
	a = call_redirect_all((BYTE *)game_sound_play_with_effect, 0x120, game_sound_playback_start, (void *)sound_start);
	b = call_redirect_all((BYTE *)game_looping_sounds_update, 0x760, game_sound_playback_start, (void *)sound_start);
	h2n_log("replay: the sounds started keep the local seed as they found it (sndseed: %d calls in sound_play_with_effect, %d in looping_sounds_update)%s\n", a, b,
		a == 2 && b == 1 ? "" : " - WARNING: 2 and 1 expected");
}
/* (record / replay) the seeds of the maps started after the level's first: game_map_begin's call of game_options_apply
 * goes through options_apply, which writes the seed down ('S') or puts the recording's back into the options */
extern char game_options_apply_fn[] __asm__("?game_options_apply@@YIXPBUs_game_options@@@Z");
extern char game_map_begin_fn[] __asm__("?game_map_begin@@YGXPBUs_game_options@@@Z");
static int g_seek_restart; static unsigned seek_level_seed(void); static void seek_level_started(void);
/* (a replay's seek back) the game state's memory as the level's first start found it: a data array's records are only
   marked free when a map ends (record_pool_release_all keeps their bytes), and the rest of the game state holds what the
   last map left, so a level started again over the memory it played in is the same game but not the same memory - and
   whatever reads a byte the start does not write would see another one. Its start gets the first start's memory back. */
#define SEEK_STATE_SIZE 0x3fe000
static unsigned char *g_seek_state; static DWORD g_seek_state_base;
static void __attribute__((fastcall)) options_apply(BYTE *options)
{
	DWORD base = *(volatile DWORD *)(0x4e3b60u + 0x2520);
	if (options && g_rec == 2 && !g_rec_seen && base >= 0x10000u)
	{	/* (each map's start before the level's first tick: the level's own is the last) */
		if (!g_seek_state) g_seek_state = (unsigned char *)malloc(SEEK_STATE_SIZE);
		if (g_seek_state) { memcpy(g_seek_state, (void *)(ULONG_PTR)base, SEEK_STATE_SIZE); g_seek_state_base = base; }
	}
	if (options && g_seek_restart)
	{	/* (a seek back) the level started again: its first start's memory and seed, not the next map's 'S' */
		unsigned seed = seek_level_seed();
		int put = g_seek_state && base == g_seek_state_base && h2n_env_int("H2N_SEEK_STATE", 1);
		if (put) memcpy((void *)(ULONG_PTR)base, g_seek_state, SEEK_STATE_SIZE);
		h2n_log("replay: seek: the level starts again with its seed %08x (its options had %08x)%s\n", seed, *(unsigned *)(options + 0x10),
			put ? ", over the game state's memory as its first start had it" : ", over the game state's memory as it is (H2N_SEEK_STATE=0, or none kept)");
		*(unsigned *)(options + 0x10) = seed;
		seek_level_started();
	}
	else if (options && g_rec_seen)
	{
		unsigned seed = *(unsigned *)(options + 0x10);
		if (g_rec == 2 && g_rp_seed_at < g_rp_seed_n)
		{
			seed = g_rp_seeds[g_rp_seed_at].seed;
			h2n_log("replay: a map starts after level tick %u: its seed %08x from the recording (it made %08x; recorded after tick %d)\n",
				g_rec_last_tick, seed, *(unsigned *)(options + 0x10), g_rp_seeds[g_rp_seed_at].tick);
			*(unsigned *)(options + 0x10) = seed;
			g_rp_seed_at++;
		}
		else h2n_log("%s: a map starts after level tick %u with seed %08x\n", g_rec == 1 ? "recording" : "replay", g_rec_last_tick, seed);
		if (((g_rec == 1 && g_rec_file) || g_conv_file) && !g_film_armed && !g_rp_film)
		{
			unsigned char b[9];
			b[0] = 'S'; put32(b + 1, g_rec_last_tick); put32(b + 5, seed);
			if (g_conv_file) fwrite(b, 1, 9, g_conv_file); else rec_write(b, 9);
		}
	}
	((void (__attribute__((fastcall)) *)(BYTE *))(void *)game_options_apply_fn)(options);
}
static void options_hook(void)
{
	BYTE *at, *from = (BYTE *)game_map_begin_fn;
	DWORD was;
	if (g_rec <= 0) return;
	VirtualProtect(from, 0x80, PAGE_EXECUTE_READWRITE, &was);
	for (at = from; at < from + 0x80; at++)
		if (at[0] == 0xE8 && at + 5 + *(long *)(at + 1) == (BYTE *)game_options_apply_fn)
		{
			*(long *)(at + 1) = (long)((BYTE *)(void *)options_apply - (at + 5));
			break;
		}
	VirtualProtect(from, 0x80, was, &was);
	FlushInstructionCache(GetCurrentProcess(), from, 0x80);
	if (at >= from + 0x80) h2n_log("replay: WARNING: game_options_apply's call not found in game_map_begin\n");
}
/* ---- recent films: each campaign mission played is recorded, as Halo 3's theatre keeps them ----
 * On by default in a normal run (no H2N_AUTOSTART, H2N_RECORD or H2N_REPLAY): settings.ini recent_films=0 turns it off,
 * recent_films_keep=20 is how many are kept (the oldest removed), H2N_FILMS=0/1 overrides both (1 also in a test's
 * autostarted run), H2N_FILMS_DIR the folder (recordings\recent by the program). A film is a live recording (version
 * 2: each level tick's state, so it plays back at any rate) of one map, from its start to the level's end (the menus,
 * or the next map: a new film), whatever the menus or the profile were.
 * Its start is the game state as the map's start left it: main_change_map's call of campaign_on_map_started (where the
 * campaign's Resume loads its saved game) goes through film_map_started, which then keeps the game state's memory
 * (0x3fe000 bytes) and loads it again over itself, through the game's own load (game_state_load_from_profile's: the BSP,
 * the modules' before and after the load, the checkpoint copy), and writes it into the film ('G' raw-length
 * compressed-length XPRESS-Huffman bytes). A replay starts the film's map (H2N_AUTOSTART from the header) and at the
 * same call loads the film's memory the same way - the recording and its replay both go on from the same load of the
 * same bytes, however each got to the map: the menus, a resumed save, another level before it. The level's ticks
 * count from 0 there (h2n_autotest_film_begin). ---- */
extern char game_main_change_map[] __asm__("?main_change_map@@YG_NPBUs_session_options@@@Z");
extern char game_campaign_started[] __asm__("?campaign_on_map_started@@YGXPBUs_campaign_start_options_view@@@Z");
extern char game_before_load[] __asm__("?game_state_modules_call_before_load@@YIXK@Z");
extern char game_after_load[] __asm__("?game_state_modules_call_after_load@@YIXK@Z");
extern char game_structure_change[] __asm__("?structure_change@@YG_NF_N@Z");
extern char game_write_next_copy[] __asm__("?game_state_write_next_copy@@YIXXZ");
void __cdecl h2n_autotest_film_begin(void); int __cdecl h2n_films_setting(int *keep); extern int h2n_v15;
#define FILM_STATE_SIZE 0x3fe000
static unsigned char *g_film_state;                     /* (recording: the start's memory; a replay: the film's) */
typedef ULONG (__stdcall *rtl_ws_fn)(USHORT, PULONG, PULONG);
typedef ULONG (__stdcall *rtl_compress_fn)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG, ULONG, PULONG, PVOID);
typedef ULONG (__stdcall *rtl_decompress_fn)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG, PULONG, PVOID);
#define FILM_FORMAT 4                                   /* COMPRESSION_FORMAT_XPRESS_HUFF */
static void *film_ntdll(const char *name) { return (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), name); }
static void *film_workspace(void)
{
	static void *ws;
	rtl_ws_fn get = (rtl_ws_fn)film_ntdll("RtlGetCompressionWorkSpaceSize");
	ULONG a = 0, b = 0;
	if (!ws && get && !get(FILM_FORMAT, &a, &b)) ws = malloc(a > b ? a : b);
	return ws;
}
/* the game state's memory loaded from buf, as the campaign's Resume loads a saved game (game_state_load_from_profile) */
static void film_load(const unsigned char *buf, DWORD base)
{
	short bsp = (short)*(const long *)(buf + 0x1248);
	DWORD t0 = GetTickCount();
	int ok = ((int (__attribute__((stdcall)) *)(short, int))(void *)game_structure_change)(bsp, 1) & 0xff;
	((void (__attribute__((fastcall)) *)(DWORD))(void *)game_before_load)(0xc);
	memcpy((void *)(ULONG_PTR)base, buf, FILM_STATE_SIZE);
	((void (__attribute__((fastcall)) *)(DWORD))(void *)game_after_load)(0xc);
	((void (__attribute__((fastcall)) *)(void))(void *)game_write_next_copy)();
	h2n_log("film: the game state loaded at the map's start (BSP %d%s), %lu ms\n", bsp, ok ? "" : " - WARNING: its BSP change failed", (unsigned long)(GetTickCount() - t0));
}
/* (the game's own Xbox layer has functions of these names: the system's, from kernel32) */
static FARPROC film_k32(const char *name) { return GetProcAddress(GetModuleHandleA("kernel32.dll"), name); }
#define FILM_CALL(type, name) ((type)(void *)film_k32(name))
typedef BOOL (WINAPI *k_mkdir_fn)(LPCSTR, LPSECURITY_ATTRIBUTES); typedef BOOL (WINAPI *k_del_fn)(LPCSTR);
typedef HANDLE (WINAPI *k_ff_fn)(LPCSTR, LPWIN32_FIND_DATAA); typedef BOOL (WINAPI *k_fn_fn)(HANDLE, LPWIN32_FIND_DATAA); typedef BOOL (WINAPI *k_fc_fn)(HANDLE);
static int film_name_cmp(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }
/* the oldest films removed, so that with the new one there are g_film_keep */
static void film_prune(void)
{
	static char names[512][MAX_PATH];
	char pattern[MAX_PATH], path[MAX_PATH];
	WIN32_FIND_DATAA fd;
	HANDLE h;
	int n = 0, k;
	snprintf(pattern, sizeof(pattern), "%s\\*.rec", g_film_dir);
	if ((h = FILM_CALL(k_ff_fn, "FindFirstFileA")(pattern, &fd)) == INVALID_HANDLE_VALUE) return;
	do { if (n < 512 && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) snprintf(names[n++], MAX_PATH, "%s", fd.cFileName); } while (FILM_CALL(k_fn_fn, "FindNextFileA")(h, &fd));
	FILM_CALL(k_fc_fn, "FindClose")(h);
	qsort(names, (size_t)n, MAX_PATH, film_name_cmp);        /* (named by the time they began: the oldest first) */
	for (k = 0; k < n - (g_film_keep - 1); k++)
	{
		snprintf(path, sizeof(path), "%s\\%s", g_film_dir, names[k]);
		if (FILM_CALL(k_del_fn, "DeleteFileA")(path)) h2n_log("film: %s removed (recent_films_keep=%d)\n", names[k], g_film_keep);
	}
}
/* a new film: its file, header and start's game state; the recorder's place put back to a file's start */
static void film_open(const BYTE *options, const unsigned char *state)
{
	static const char *const diffs[4] = { "easy", "normal", "heroic", "legendary" };
	const char *path = (const char *)options + 0x1c, *map = strrchr(path, '\\');
	int diff = *(const short *)(options + 0x12a);
	char name[MAX_PATH], file[MAX_PATH];
	SYSTEMTIME now;
	map = map ? map + 1 : path;
	GetLocalTime(&now);
	snprintf(name, sizeof(name), "%04d-%02d-%02d_%02d-%02d-%02d_%s_%s.rec", now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, map, diff >= 0 && diff < 4 ? diffs[diff] : "easy");
	FILM_CALL(k_mkdir_fn, "CreateDirectoryA")(g_film_dir, NULL);
	film_prune();
	snprintf(file, sizeof(file), "%s\\%s", g_film_dir, name);
	g_rec_file = h2n_real_fopen(file, "wb");
	if (!g_rec_file) { h2n_log("film: %s cannot be written\n", file); return; }
	fprintf(g_rec_file, "H2REC 2 map=%s diff=%d seed=%u sens=%g zoom=%g invert=%d hz=- fixedstep=0 interp=%d ticks=1 fxseed=1 sndseed=1 cam=0 film=1\n", map, diff, *(const unsigned *)(options + 0x10),
		h2n_mouse_sensitivity(), h2n_mouse_zoom(), h2n_mouse_invert(), getenv("H2N_INTERP") ? atoi(getenv("H2N_INTERP")) : 1);
	g_rec_entries = 0; g_rec_seen = 0; g_rec_idle_from = 0; g_rec_last_check = ~0u; g_rec_last_tick = 0;
	memset(g_q_prev, 0, sizeof(g_q_prev)); g_q_tick = 0;
	memset(g_ts_prev, 0, sizeof(g_ts_prev)); g_ts_last_key = -TS_KEY_EVERY; g_ts_written = g_ts_bytes = 0;
	{	/* the start's game state, compressed */
		rtl_compress_fn compress = (rtl_compress_fn)film_ntdll("RtlCompressBuffer");
		ULONG cap = FILM_STATE_SIZE + FILM_STATE_SIZE / 8 + 4096, got = 0;
		unsigned char *out = (unsigned char *)malloc(cap), head[9];
		void *ws = film_workspace();
		DWORD t0 = GetTickCount();
		if (!compress || !out || !ws || compress(FILM_FORMAT, (PUCHAR)state, FILM_STATE_SIZE, out, cap, 4096, &got, ws) || !got)
		{
			h2n_log("film: WARNING: its start's game state cannot be compressed: the film is not kept\n");
			fclose(g_rec_file); g_rec_file = NULL; FILM_CALL(k_del_fn, "DeleteFileA")(file); free(out); return;
		}
		head[0] = 'G'; put32(head + 1, FILM_STATE_SIZE); put32(head + 5, got);
		rec_write(head, 9); rec_write(out, got);
		fflush(g_rec_file);
		h2n_log("film: recording %s (%s, difficulty %d): its start's game state %lu KB (compressed in %lu ms)\n", file, map, diff, (unsigned long)(got / 1024), (unsigned long)(GetTickCount() - t0));
		free(out);
	}
}
static void __attribute__((stdcall)) film_map_started(const BYTE *options)
{
	DWORD base = *(volatile DWORD *)(0x4e3b60u + 0x2520);
	((void (__attribute__((stdcall)) *)(const BYTE *))(void *)game_campaign_started)(options);
	if (base < 0x10000u) return;
	if (g_rec == 1 && g_film_armed)
	{	/* (Recent Films looked at again: PC Options may have changed it since the last mission) */
		int was = g_film_on;
		if (g_rec_file) rec_end((int)g_rec_last_tick, "a new map started");
		g_film_on = film_on_now();
		if (was != g_film_on) h2n_log("film: Recent Films is %s now\n", g_film_on ? "on" : "off");
		if (!g_film_on) return;
		if (!g_film_state) g_film_state = (unsigned char *)malloc(FILM_STATE_SIZE);
		if (!g_film_state) return;
		memcpy(g_film_state, (void *)(ULONG_PTR)base, FILM_STATE_SIZE);
		film_load(g_film_state, base);                      /* (over itself: the replay loads the same bytes the same way) */
		film_open(options, g_film_state);
		h2n_autotest_film_begin();
	}
	else if (g_rec == 2 && g_rp_film && g_film_state)
	{	/* (the film's map only - its start, or a seek back's: the game goes on to the next level once a film is over, and
		   the film's state loaded over that level's would be another map's memory) */
		const char *path = (const char *)options + 0x1c, *map = strrchr(path, '\\');
		map = map ? map + 1 : path;
		if (_stricmp(map, g_rp_film_map)) { h2n_log("film: %s started, not the film's map (%s): its game state not loaded\n", map, g_rp_film_map); return; }
		film_load(g_film_state, base);
		h2n_autotest_film_begin();
	}
}
/* (a film) the main loop's reverts and level restarts: what the pause menu (or a death, a script) asked for, carried
 * out between frames (main_loop_run_frame: main_perform_revert, main_perform_level_restart). Recorded as they happen
 * ('R' tick kind flags: 1 a revert with main_perform_revert's flags 74/75, 2 a restart); a replay carries out the
 * recorded ones after the same level tick and leaves its own out - the pause menu's choices are not replayed through
 * its presses (a replay reads them a frame apart, faster than they were pressed, and the menu missed them). */
extern char game_main_loop_frame[] __asm__("?main_loop_run_frame@@YIXXZ");
extern char game_pending_map_change[] __asm__("?main_perform_pending_map_change@@YIXXZ");
extern char game_perform_revert[] __asm__("?main_perform_revert@@YIXXZ");
extern char game_level_restart[] __asm__("?main_perform_level_restart@@YIXXZ");
extern unsigned char g_main_globals[] __asm__("?main_globals@@3Us_main_globals@@A");
#define MG_RESET_MAP 0x46
#define MG_REVERT 0x47
#define MG_REVERT_74 0x4c
#define MG_REVERT_75 0x4d
static int g_film_allow;                                /* (a replay) the recorded request being carried out: 1 revert, 2 restart */
static void film_req_write(int kind, int flags)
{
	unsigned char b[7];
	int tick = h2n_autotest_tick();
	if (!g_rec_file || tick < 0) return;
	b[0] = 'R'; put32(b + 1, (unsigned)tick); b[5] = (unsigned char)kind; b[6] = (unsigned char)flags;
	rec_write(b, 7);
	h2n_log("film: %s after level tick %d\n", kind == 1 ? "a revert to the last checkpoint" : "the level restarted", tick);
}
static void __attribute__((fastcall)) film_requests(void)
{
	int tick;
	((void (__attribute__((fastcall)) *)(void))(void *)game_pending_map_change)();
	if (g_rec != 2 || !g_rp_film || g_rp_req_at >= g_rp_req_n || g_film_allow || (tick = h2n_autotest_tick()) < 0) return;
	if (g_rp_reqs[g_rp_req_at].tick > tick) return;
	{
		const rec_req_entry *r = &g_rp_reqs[g_rp_req_at++];
		g_film_allow = r->kind;
		if (r->kind == 1) { g_main_globals[MG_REVERT] = 1; g_main_globals[MG_REVERT_74] = r->flags & 1; g_main_globals[MG_REVERT_75] = (r->flags >> 1) & 1; }
		else g_main_globals[MG_RESET_MAP] = 1;
		h2n_log("replay: %s after level tick %d, as recorded (at %d)\n", r->kind == 1 ? "a revert to the last checkpoint" : "the level restarted", tick, r->tick);
	}
}
static void __attribute__((fastcall)) film_revert(void)
{
	if (g_rec == 2 && g_rp_film && g_film_allow != 1)
	{	/* (the replay's own: left out) */
		static unsigned said;
		if (said++ < 20) h2n_log("replay: a revert of its own left out at level tick %d (the film's are carried out at their ticks)\n", h2n_autotest_tick());
		g_main_globals[MG_REVERT] = g_main_globals[MG_REVERT_74] = g_main_globals[MG_REVERT_75] = 0;
		return;
	}
	if (g_rec == 1 && g_film_on) film_req_write(1, (g_main_globals[MG_REVERT_74] ? 1 : 0) | (g_main_globals[MG_REVERT_75] ? 2 : 0));
	((void (__attribute__((fastcall)) *)(void))(void *)game_perform_revert)();
	if (g_film_allow == 1) g_film_allow = 0;
}
static void __attribute__((fastcall)) film_level_restart(void)
{
	if (g_rec == 2 && g_rp_film && g_film_allow != 2)
	{
		static unsigned said;
		if (said++ < 20) h2n_log("replay: a level restart of its own left out at level tick %d\n", h2n_autotest_tick());
		g_main_globals[MG_RESET_MAP] = 0;
		return;
	}
	{
		int tick = h2n_autotest_tick();
		((void (__attribute__((fastcall)) *)(void))(void *)game_level_restart)();
		if (!g_main_globals[MG_RESET_MAP])
		{	/* (done: it waits while the game is paused) */
			if (g_rec == 1 && g_film_on && g_rec_file)
			{
				unsigned char b[7];
				b[0] = 'R'; put32(b + 1, (unsigned)tick); b[5] = 2; b[6] = 0; rec_write(b, 7);
				h2n_log("film: the level restarted after level tick %d\n", tick);
			}
			if (g_film_allow == 2) g_film_allow = 0;
		}
	}
}
static void film_hook(void)
{
	static int done;
	if (done) return;
	done = 1;
	if (!call_redirect((BYTE *)game_main_change_map, 0x200, game_campaign_started, (void *)film_map_started))
		h2n_log("film: WARNING: campaign_on_map_started's call not found in main_change_map: no films\n");
	if (!call_redirect((BYTE *)game_main_loop_frame, 0x100, game_pending_map_change, (void *)film_requests)
		|| !call_redirect((BYTE *)game_main_loop_frame, 0x100, game_perform_revert, (void *)film_revert)
		|| !call_redirect((BYTE *)game_main_loop_frame, 0x100, game_level_restart, (void *)film_level_restart))
		h2n_log("film: WARNING: the main loop's revert and restart calls not all found: a film's reverts may not replay\n");
}
/* (rec_init) films recorded in this run? */
/* (each mission's start) Recent Films now: H2N_FILMS=0/1 decides, else settings.ini recent_films (PC Options) */
static int film_on_now(void)
{
	const char *force = getenv("H2N_FILMS");
	int on = h2n_films_setting(&g_film_keep);
	return force && *force ? atoi(force) != 0 : on;
}
/* (rec_init) films can be made in this run: not 1.5, not H2N_FILMS=0, not an autostarted run (unless H2N_FILMS=1); whether
   a mission is recorded is film_on_now's, at its start */
static int film_wanted(void)
{
	const char *force = getenv("H2N_FILMS"), *dir = getenv("H2N_FILMS_DIR");
	if (h2n_v15) return 0;
	if (force && *force) { if (!atoi(force)) return 0; }
	else if ((getenv("H2N_AUTOSTART") && *getenv("H2N_AUTOSTART"))) return 0;
	if (dir && *dir) snprintf(g_film_dir, sizeof(g_film_dir), "%s", dir);
	else
	{
		char exe[MAX_PATH], *slash;
		GetModuleFileNameA(NULL, exe, sizeof(exe));
		if ((slash = strrchr(exe, '\\'))) *slash = 0;
		snprintf(g_film_dir, sizeof(g_film_dir), "%s\\recordings\\recent", exe);
	}
	return 1;
}
/* (replay_load) a film's start: its game state */
static int film_unpack(const unsigned char *z, unsigned zlen, unsigned raw)
{
	rtl_decompress_fn dec = (rtl_decompress_fn)film_ntdll("RtlDecompressBufferEx");
	ULONG got = 0;
	void *ws = film_workspace();
	if (raw != FILM_STATE_SIZE || !dec || !ws) return 0;
	if (!g_film_state) g_film_state = (unsigned char *)malloc(FILM_STATE_SIZE);
	if (!g_film_state || dec(FILM_FORMAT, g_film_state, FILM_STATE_SIZE, (PUCHAR)z, zlen, &got, ws) || got != FILM_STATE_SIZE) return 0;
	return 1;
}
/* ---- (replay, version 2) seeking: another point of the replay ----
 * Forward: the ticks run as the replay runs them, one a frame, with the draw of the game's views left out (but one frame
 * in H2N_SEEK_DRAW_EVERY=30, to show where it is) and the sound's effects image too (apu.c), until the target tick:
 * h2n_present gives each such frame the vertical blanks of a tick (h2n_seek_ticks). Every tick still has its state laid
 * over it from the recording in block_take, and the frame's other work (the readings, the cameras, the voices, the frame
 * update) is still done, so the game at the target is the replay's. (H2N_SEEK_TPF=2: two ticks a frame, the most the
 * game's clock runs in one - every other tick's reading, position check and trace line passed over, and not exact: an
 * object looping sound, faded by the frames, was freed a tick apart in a test.)
 * Back: the game has no rewind, so the level is loaded again with the options H2N_AUTOSTART started it with
 * (main_request_map_change), over the game state's memory as its first start had it (options_apply) and with the seed
 * it first started with (H2N_AUTOSEED), not the next map's 'S'; the replay's place in the recording is put back to its
 * start (each list from its first entry, the ticks' states from the key tick at 0), its level ticks count from 0 again
 * (pcopts.c), and then it goes forward to the target. (Not the game's own level restart, main_restart_current_map:
 * it keeps the players through players_prepare_for_map_reset, in the game state's memory, so that memory cannot be put
 * back, and without it the data arrays keep the bytes of the run before; its geometry cache, still full, also ran low
 * and was emptied, which under the replay's fixed step stalls a minute.)
 * Keys (the game's window in front): Right 30 s forward, Left 30 s back, Home the start. Tests: H2N_SEEK_SCRIPT=
 * fwd@1000:4000,back@5000:2000 (at level tick 1000 forward to tick 4000; at 5000 back to 2000; fwd@T and back@T 30 s,
 * home@T the start), each once; H2N_SEEK_START=<tick>: forward to that tick from the replay's start. ---- */
extern char game_draw_views[] __asm__("?render_draw_game_views@@YIXXZ");
extern char game_draw_and_present[] __asm__("?render_draw_and_present_frame@@YIXXZ");
void __cdecl h2n_autotest_level_begin(void); int __cdecl h2n_autostart_again(void);
#define SEEK_STEP 900                                   /* (30 s of ticks) */
static int g_seek_target = -1, g_seek_from, g_seek_tpf = 1, g_seek_draw_every = 30, g_seek_back;   /* (back: the level loaded again for it) */
static unsigned g_seek_frames, g_seek_drawn, g_seek_n;
static LARGE_INTEGER g_seek_t0;
typedef struct { char kind; int at, to, done; } seek_step;   /* (kind: f forward, b back, h home; to -1: 30 s) */
static seek_step g_seek_script[32]; static int g_seek_script_n;
static unsigned seek_level_seed(void) { return (unsigned)h2n_env_int("H2N_AUTOSEED", 1); }
static void seek_level_started(void) { g_seek_restart = 0; h2n_autotest_level_begin(); }
static double seek_seconds(void)
{
	LARGE_INTEGER now, f;
	QueryPerformanceCounter(&now); QueryPerformanceFrequency(&f);
	return (double)(now.QuadPart - g_seek_t0.QuadPart) / (double)f.QuadPart;
}
static void seek_init(void)
{
	static int done;
	const char *v;
	if (done) return;
	done = 1;
	g_seek_tpf = h2n_env_int("H2N_SEEK_TPF", 1) >= 2 ? 2 : 1;
	g_seek_draw_every = h2n_env_int("H2N_SEEK_DRAW_EVERY", 30);
	if ((v = getenv("H2N_SEEK_SCRIPT")) && *v)
	{
		while (*v && g_seek_script_n < 32)
		{
			seek_step *st = &g_seek_script[g_seek_script_n];
			char *end;
			st->kind = !strncmp(v, "fwd", 3) ? 'f' : !strncmp(v, "back", 4) ? 'b' : !strncmp(v, "home", 4) ? 'h' : 0;
			v = strchr(v, '@');
			if (!st->kind || !v) break;
			st->at = (int)strtol(v + 1, &end, 10); st->to = -1; st->done = 0;
			if (*end == ':') st->to = (int)strtol(end + 1, &end, 10);
			g_seek_script_n++;
			v = *end == ',' ? end + 1 : end;
		}
		h2n_log("replay: seek: %d scripted seeks (H2N_SEEK_SCRIPT)\n", g_seek_script_n);
	}
	if ((v = getenv("H2N_SEEK_START")) && atoi(v) > 0) { g_seek_target = atoi(v); g_seek_from = 0; g_seek_back = 0; g_seek_t0.QuadPart = 0; g_seek_n++; h2n_log("replay: seek: forward to level tick %d from the start (H2N_SEEK_START)\n", g_seek_target); }
	h2n_log("replay: seek: Right / Left 30 s forward / back, Home the start; %d tick(s) a frame while seeking\n", g_seek_tpf);
}
/* (timing.c h2n_present) the ticks this frame should run while seeking forward: 0 when not */
int __cdecl h2n_seek_ticks(void)
{
	int tick;
	if (g_seek_target < 0 || g_seek_restart) return 0;
	tick = h2n_autotest_tick();
	return tick >= 0 && tick < g_seek_target ? g_seek_tpf : 0;
}
/* render_draw_and_present_frame's call of render_draw_game_views: left out while seeking forward */
static void seek_draw_views(void)
{
	/* (but drawn while the game waits for textures or geometry - 0x4e6470, 0x4e64a0, frames the draw counts down, and
	   the ticks wait for: left out, no frame would ever be shown again) */
	int loading = *(volatile long *)0x4e6470u > 0 || *(volatile long *)0x4e64a0u > 0, seeking = h2n_seek_ticks() > 0;
	if (!loading && seeking && (g_seek_draw_every <= 0 || g_seek_frames % (unsigned)g_seek_draw_every)) return;
	/* (and a frame drawn while seeking, far from the last, may not find room for its geometry: the cache would be
	   emptied (geometry_cache_recover_from_failed_loads, from the draw, when 0x4e64b0 says a load failed), and the
	   emptying waits on the loader, which the replay's fixed step runs only at its own points - a minute's stall) */
	if (seeking) *(volatile unsigned char *)0x4e64b0u = 0;
	if (g_seek_target >= 0) g_seek_drawn++;
	((void (*)(void))(void *)game_draw_views)();
}
static int call_redirect(BYTE *from, unsigned span, void *callee, void *to)
{
	BYTE *at;
	DWORD was;
	int found = 0;
	VirtualProtect(from, span, PAGE_EXECUTE_READWRITE, &was);
	for (at = from; at + 5 <= from + span; at++)
		if (at[0] == 0xE8 && at + 5 + *(long *)(at + 1) == (BYTE *)callee) { *(long *)(at + 1) = (long)((BYTE *)to - (at + 5)); found = 1; break; }
	VirtualProtect(from, span, was, &was);
	FlushInstructionCache(GetCurrentProcess(), from, span);
	return found;
}
static void seek_hook(void)
{
	static int done;
	if (g_rec != 2 || !g_ts_n || done) return;
	done = 1;
	seek_init();
	if (!call_redirect((BYTE *)game_draw_and_present, 0x60, game_draw_views, (void *)seek_draw_views)) h2n_log("replay: seek: WARNING: render_draw_game_views's call not found in render_draw_and_present_frame: the views are drawn while seeking\n");
}
static void seek_forward(int tick, int to)
{
	if (g_th_session == 2) return;                        /* (the film leaving for the menu: no seeks) */
	if (to < 0) to = (g_seek_target > tick ? g_seek_target : tick) + SEEK_STEP;
	if (g_rp_end_tick && to > (int)g_rp_end_tick) to = (int)g_rp_end_tick;
	if (to <= tick) return;
	if (g_seek_target < 0) { g_seek_from = tick; g_seek_back = 0; QueryPerformanceCounter(&g_seek_t0); g_seek_frames = g_seek_drawn = 0; }
	g_seek_target = to; g_seek_n++;
	h2n_log("replay: seek: forward from level tick %d to %d\n", tick, to);
}
static void seek_back(int tick, int to)
{
	if (g_th_session == 2) return;                        /* (the film leaving for the menu: its level not started again over the menu's request) */
	if (to > tick) { seek_forward(tick, to); return; }
	if (to < 0) to = 0;
	if (!h2n_autostart_again()) { h2n_log("replay: seek: back to level tick %d: the level cannot be started again (not autostarted)\n", to); return; }
	/* the replay from its start */
	g_ts_at = 0; g_ts_cur_tick = -1;
	if (g_ts_n && g_ts[0].len && !(g_ts[0].payload[0] & 1)) h2n_log("replay: seek: WARNING: the first tick's state is not a key tick\n");
	g_rp_pad_at = g_rp_mouse_at = g_rp_check_at = g_rp_seed_at = g_rp_req_at = 0; g_film_allow = 0;
	memset(&g_rp_cur, 0, sizeof(g_rp_cur));
	g_rec_last_check = ~0u;
	g_seek_restart = 1; g_seek_back = 1; g_seek_from = tick; g_seek_target = to; g_seek_n++;
	QueryPerformanceCounter(&g_seek_t0); g_seek_frames = g_seek_drawn = 0;
	h2n_log("replay: seek: back from level tick %d to %d: the level loaded again from its start\n", tick, to);
}
/* (each frame of a replay, h2n_record_frame) the keys and the script; a seek forward that has got there */
static void seek_poll(int tick)
{
	static int held[3];
	static const int keys[3] = { VK_RIGHT, VK_LEFT, VK_HOME };
	int k, down;
	seek_init();
	if (tick < 0 || g_seek_restart) return;
	if (g_seek_target >= 0) g_seek_frames++;
	if (g_seek_target >= 0 && !g_seek_t0.QuadPart) QueryPerformanceCounter(&g_seek_t0);
	if (g_seek_target >= 0 && tick >= g_seek_target)
	{
		double took = seek_seconds();
		int ran = tick - (g_seek_back ? 0 : g_seek_from);
		h2n_log("replay: seek: at level tick %d (asked %d, from %d%s) after %.2f s: %u frames (%u drawn), %d ticks run, %.0f a second\n", tick, g_seek_target, g_seek_from,
			g_seek_back ? ", back by loading the level again" : "", took, g_seek_frames, g_seek_drawn, ran, took > 0 ? ran / took : 0.0);
		g_seek_target = -1;
		*(volatile unsigned char *)0x4e64b0u = 0;           /* (a geometry load failed while seeking: not the cache's emptying now - seek_draw_views) */
	}
	for (k = 0; k < g_seek_script_n; k++)
	{
		seek_step *st = &g_seek_script[k];
		if (st->done || tick < st->at) continue;
		st->done = 1;
		if (st->kind == 'f') seek_forward(tick, st->to);
		else if (st->kind == 'b') seek_back(tick, st->to >= 0 ? st->to : tick - SEEK_STEP);
		else seek_back(tick, 0);
		return;
	}
	{	/* the controller: RB 30 s forward, LB back */
		unsigned pressed = 0;
		h2n_thpad(NULL, &pressed, NULL, NULL);
		if (pressed & 0x30)
		{
			int at = g_seek_target >= 0 ? g_seek_target : tick;
			if (pressed & 0x20) seek_forward(tick, at + SEEK_STEP); else seek_back(tick, at - SEEK_STEP);
			return;
		}
	}
	if (!gx_window_handle() || !window_focused()) { held[0] = held[1] = held[2] = 0; return; }
	for (k = 0; k < 3; k++)
	{
		down = (GetAsyncKeyState(keys[k]) & 0x8000) != 0;
		if (down && !held[k])
		{
			int at = g_seek_target >= 0 ? g_seek_target : tick;    /* (pressed again while seeking: from where it is going) */
			if (k == 0) seek_forward(tick, at + SEEK_STEP);
			else if (k == 1) seek_back(tick, at - SEEK_STEP);
			else seek_back(tick, 0);
		}
		held[k] = down;
	}
}
static void block_hook(void)
{
	static int done;
	const char *rec = getenv("H2N_BLOCKREC"), *play = getenv("H2N_BLOCKPLAY");
	BYTE *at, *from = (BYTE *)game_loop_tick_fn;
	DWORD was;
	if (done) return;
	done = 1;
	if (g_rec < 0) rec_init();
	effects_hook((BYTE *)game_loop_tick_fn);
	sound_seed_hook();
	options_hook();
	seek_hook();
	if (rec && *rec) g_blk_rec = h2n_real_fopen(rec, "wb");
	if (play && *play) g_blk_play = h2n_real_fopen(play, "rb");
	if (!g_blk_rec && !g_blk_play && g_rec != 1 && !g_conv_file && !g_ts_n) return;
	VirtualProtect(from, 0x100, PAGE_EXECUTE_READWRITE, &was);
	for (at = from; at < from + 0x100; at++)
		if (at[0] == 0xE8 && at + 5 + *(long *)(at + 1) == (BYTE *)game_block_apply)
		{
			*(long *)(at + 1) = (long)((BYTE *)(void *)block_take - (at + 5));
			h2n_log("replay: the tick's simulation block %s (call at %p)\n", g_blk_play ? "put back from H2N_BLOCKPLAY" : g_blk_rec ? "written to H2N_BLOCKREC" : g_rec == 1 || g_conv_file ? "recorded each tick" : "laid over from the recording", (void *)at);
			break;
		}
	VirtualProtect(from, 0x100, was, &was);
	FlushInstructionCache(GetCurrentProcess(), from, 0x100);
}
void __cdecl h2n_rec_tick_control(void)
{
	block_hook();
	if (g_rec > 0)
	{	/* (record / replay) a frame that runs more than one level tick: the pad is read once a frame, so the second tick's
		   reading would be passed over - say where, with the frames' state */
		static unsigned last_frame = ~0u, said; static int last_tick = -1;
		unsigned __cdecl h2n_frames(void); void __cdecl h2n_frame_status(char *text, unsigned size);
		unsigned f = h2n_frames(); int t = h2n_autotest_tick();
		if (t >= 0 && f == last_frame && t != last_tick && h2n_seek_ticks() <= 0 && said++ < 40)
		{ char text[200]; h2n_frame_status(text, sizeof(text)); h2n_log("replay: level tick %d runs in the same frame as tick %d: %s\n", t, last_tick, text); }
		last_frame = f; last_tick = t;
	}
	static int last = -1;
	DWORD g = *(volatile DWORD *)0x4ED284u, k;
	int tick;
	if (g_pc_n < 0) pc_load();
	if (g_pc_n > 0 && g >= 0x10000u && (tick = h2n_autotest_tick()) >= 0 && tick < g_pc_n && tick != last && g_pc_rows[tick][0])
	{
		for (k = 0; k < 37; k++) *(volatile DWORD *)(g + 0x14 + k * 4) = g_pc_rows[tick][k];
		g_pc_set++;
	}
	if (!g_trace_file || g < 0x10000u || (tick = h2n_autotest_tick()) < 0) return;
	fprintf(g_trace_file, "  pc %d%s", tick, tick == last ? " again" : "");
	last = tick;
	for (k = 0; k < 0x94; k += 4) fprintf(g_trace_file, " %08lx", (unsigned long)*(volatile DWORD *)(g + 0x14 + k));
	fprintf(g_trace_file, "\n");
}
/* (interp.c h2n_look_end, each frame's look) the frame's seconds and the game's own look, before the mouse */
void __cdecl h2n_rec_trace_look(float dt, const float *out, const unsigned *sample, const float *extra)
{
	unsigned a, k;
	const unsigned *o = (const unsigned *)out;
	if (!g_trace_file) return;
	memcpy(&a, &dt, 4);
	fprintf(g_trace_file, "   look tick %d dt %08x out", h2n_autotest_tick(), a);
	for (k = 0; k < 24; k++) fprintf(g_trace_file, " %08x", o[k]);
	fprintf(g_trace_file, " sample");
	for (k = 0; k < 20; k++) fprintf(g_trace_file, " %08x", sample[k]);
	{ unsigned v[5]; if (h2n_state_hash(v, NULL)) fprintf(g_trace_file, " places %08x", v[2]); }
	fprintf(g_trace_file, " camera");
	for (k = 0; k < 8; k++) { unsigned w; memcpy(&w, extra + k, 4); fprintf(g_trace_file, " %08x", w); }
	fprintf(g_trace_file, "\n");
}
/* the end of h2n_pad_read: what the game is given */
static void rec_pad(h2n_pad *pad)
{
	int tick;
	if (g_rec < 0) rec_init();
	if (!g_rec) return;
	tick = h2n_autotest_tick();
	if (tick < 0) return;
	g_rec_seen = 1; g_rec_idle_from = 0; g_rec_last_tick = (unsigned)tick;
	if (g_rec == 1)
	{
		unsigned char b[26];
		if (!g_rec_file) return;
		b[0] = 'P'; put32(b + 1, (unsigned)tick); b[5] = (unsigned char)(g_km_last && g_mouse_used);
		put32(b + 6, pad->buttons); memcpy(b + 10, pad->analog, 8);
		memcpy(b + 18, &pad->lx, 2); memcpy(b + 20, &pad->ly, 2); memcpy(b + 22, &pad->rx, 2); memcpy(b + 24, &pad->ry, 2);
		rec_check(tick);
		{	/* (packed against the reading before; an unchanged one left out - a replay holds the last one) */
			unsigned char out[64]; unsigned n = q_encode(tick, b + 5, out);
			if (n) rec_write(out, n);
		}
		rec_trace(tick);                                    /* (H2N_REPLAY_TRACE while recording too: a recording's trace against its replay's) */
		return;
	}
	{	/* (a level tick gone by with no reading: its readings are passed over - say where, with the frames' state) */
		static int last_read = -1; static unsigned said;
		unsigned before = g_rp_skipped;
		while (g_rp_pad_at < g_rp_pad_n && g_rp_pads[g_rp_pad_at].tick < tick) { g_rp_pad_at++; g_rp_skipped++; }
		if (g_rp_skipped != before && h2n_seek_ticks() <= 0 && said++ < 40)   /* (seeking: a tick a frame passes over the rest, as it should) */
		{
			char text[200]; void __cdecl h2n_frame_status(char *text, unsigned size);
			h2n_frame_status(text, sizeof(text));
			h2n_log("replay: %u reading(s) passed over at level tick %d (the last reading at tick %d): %s\n", g_rp_skipped - before, tick, last_read, text);
		}
		last_read = tick;
	}
	if (g_rp_pad_at < g_rp_pad_n && g_rp_pads[g_rp_pad_at].tick == tick) g_rp_cur = g_rp_pads[g_rp_pad_at++];
	else g_rp_reused++;                                     /* (more readings in this tick than when it was recorded: the last one again) */
	theatre_pad(pad);                                       /* (theatre in the menu: Back leaves the film) */
	*pad = g_rp_cur.pad;
	{	/* (per-tick test) H2N_REPLAY_INPUT=0: an idle controller - only the per-tick file (H2N_BLOCKPLAY) drives the game,
		   while the recording's position checks still say whether it stays in step */
		static int input_on = -1;
		if (input_on < 0) { input_on = h2n_env_int("H2N_REPLAY_INPUT", g_rp_film ? 0 : 1) ? 1 : 0; if (!input_on) h2n_log("replay: the recording's controller readings not given to the game (H2N_REPLAY_INPUT=0%s): its ticks' states play it; no menu is opened\n", g_rp_film && !getenv("H2N_REPLAY_INPUT") ? ", a film's default" : ""); }
		if (!input_on) memset(pad, 0, sizeof(*pad));
	}
	rec_check(tick);
	rec_trace(tick);
}
/* (h2n_mouse_take) the look's counts: recorded, or the recording's instead of the real ones */
static void rec_mouse(long *dx, long *dy)
{
	int tick;
	if (g_rec < 0) rec_init();
	if (!g_rec || (tick = h2n_autotest_tick()) < 0) return;
	if (g_rec == 1)
	{
		unsigned char b[13];
		b[0] = 'M'; put32(b + 1, (unsigned)tick); put32(b + 5, (unsigned)*dx); put32(b + 9, (unsigned)*dy);
		if (*dx || *dy) rec_write(b, 13);                   /* (no movement, none written) */
		return;
	}
	*dx = *dy = 0;
	if (!h2n_env_int("H2N_REPLAY_INPUT", g_rp_film ? 0 : 1)) return;
	while (g_rp_mouse_at < g_rp_mouse_n && g_rp_mice[g_rp_mouse_at].tick < tick) g_rp_mouse_at++;
	if (g_rp_mouse_at < g_rp_mouse_n && g_rp_mice[g_rp_mouse_at].tick == tick) { *dx = g_rp_mice[g_rp_mouse_at].dx; *dy = g_rp_mice[g_rp_mouse_at].dy; g_rp_mouse_at++; }
}
/* (interp.c, the free camera) 1 a replay, 0 not, -1 not known yet */
int __cdecl h2n_replaying(void) { return g_rec < 0 ? -1 : g_rec == 2; }
/* (timing.c, every frame) the level over: the recording closed; a replay played to its end: 1 = stop the run */
static int theatre_frame(void);
int __cdecl h2n_record_frame(void)
{
	int tick;
	{ int t = theatre_frame(); if (t == 2) return 1; if (t) return 0; }   /* (theatre in the menu: a film ending or the menu coming back; 2 the tests' films all played) */
	if (g_rec <= 0 || g_rp_over) return g_rp_over;
	if (g_rec == 1 && g_film_on && g_rec_file)
	{	/* (a film) its campaign map gone - the menus, or a map of another kind: over, and no level ticks until the next */
		const unsigned char *view = *(unsigned char *const *)0x4e6948u;
		if (!view || *(const long *)(view + 8) != 1) { void __cdecl h2n_autotest_film_end(void); rec_end((int)g_rec_last_tick, "its campaign map is over"); g_rec_seen = 0; h2n_autotest_film_end(); return 0; }
	}
	tick = h2n_autotest_tick();
	if (g_rec == 2 && g_ts_n) seek_poll(tick);
	if (g_seek_restart) { g_rec_idle_from = 0; return 0; }   /* (a seek back: the level starting again) */
	if (tick >= 0) { if (g_rec == 2 && g_rp_pad_at >= g_rp_pad_n && (unsigned)tick > g_rp_end_tick + 30) goto over; return 0; }
	if (!g_rec_seen) return 0;
	if (!g_rec_idle_from) g_rec_idle_from = h2n_frames();
	{	/* (5 s: 300 frames of a fixed step's 60 Hz; recording live, at any rate, 5 s of real time) */
		static DWORD idle_ms;
		if (g_rec_idle_from == h2n_frames() || !idle_ms) idle_ms = GetTickCount();
		if (h2n_frames() - g_rec_idle_from < 300 || (g_rec == 1 && GetTickCount() - idle_ms < 5000)) return 0;
	}
	if (g_rec == 1) { rec_end((int)g_rec_last_tick, "no level tick for 5 seconds: the level is over"); if (!g_film_armed) g_rec = 0; g_rec_seen = 0; return 0; }
over:
	g_rp_over = 1;
	h2n_log("replay: over at level tick %u of %u: %u position checks, %s (largest difference %.4f%s); readings: %u passed over, %u held over\n",
		g_rec_last_tick, g_rp_end_tick, g_rp_checked, g_rp_off ? "OUT OF STEP" : "in step all the way", g_rp_worst, g_rp_off ? ", first at the tick above" : "", g_rp_skipped, g_rp_reused);
	if (g_rp_off) h2n_log("replay: first out of step at level tick %u\n", g_rp_off_tick);
	if (g_ts_n) h2n_log("replay: ticks' states laid over %u ticks, %u ticks without one\n", g_ts_used, g_ts_missed);
	conv_end();
	if (g_th_session == 1) { theatre_end("the film played to its end"); return 0; }   /* (theatre in the menu: back to it, not the run stopped) */
	return 1;
}
/* ================================================================ theatre in the menu ====
 * A film played in this session (Settings > Theatre): the recorder becomes a replay of it - its readings, ticks' states,
 * reverts and start's game state (replay_load) - the timing becomes a replay's (timing.c h2n_playback_timing: the fixed
 * step, the loader at fixed points, the game's clocks and the sound on the vertical blanks), and its level is started
 * from the main menu with its options (pcopts.c h2n_theatre_start_level). At its end, or Esc / the controller's Back, the
 * main menu is asked for (main_menu_request); once it is up the timing is the game's own again and the recorder makes
 * films again. (H2N_THEATRE_PLAY=film;film... plays them one after the other from the main menu, then stops the run: tests) */
extern void __attribute__((stdcall)) game_main_menu_request(long reason) __asm__("?main_menu_request@@YGXJ@Z");
void __cdecl h2n_playback_timing(int on);
int __cdecl h2n_theatre_start_level(const char *map, int diff, unsigned seed);
void __cdecl h2n_theatre_level_over(void);
int __cdecl h2n_theatre_ready(void);
void *__cdecl gx_window_handle(void);
static char g_th_path[MAX_PATH];
static int g_th_menu_frames;                             /* (frames the main menu has been up since the film ended) */
static int g_th_test_done;
static char g_th_pending[MAX_PATH];                     /* (a film chosen in the menu's Theatre, played at the next frame) */
static void replay_reset(void)
{
	free(g_rp_pads); free(g_rp_mice); free(g_rp_checks); free(g_rp_seeds); free(g_rp_reqs); free(g_ts); free(g_rp_data); free(g_seek_state);
	g_rp_pads = NULL; g_rp_mice = NULL; g_rp_checks = NULL; g_rp_seeds = NULL; g_rp_reqs = NULL; g_ts = NULL; g_rp_data = NULL; g_seek_state = NULL; g_seek_state_base = 0;
	g_rp_pad_n = g_rp_mouse_n = g_rp_check_n = g_rp_pad_at = g_rp_mouse_at = g_rp_check_at = g_rp_end_tick = 0;
	memset(&g_rp_cur, 0, sizeof(g_rp_cur));
	g_rp_skipped = g_rp_reused = g_rp_checked = g_rp_off = g_rp_over = g_rp_off_tick = 0; g_rp_worst = 0.0f;
	g_ts_n = g_ts_at = g_ts_used = g_ts_missed = 0; g_ts_cur_tick = -1;
	g_rp_fxseed = g_rp_sndseed = g_rp_nocam = g_rp_film = 0; g_rp_film_map[0] = 0;
	g_rp_seed_n = g_rp_seed_at = 0; g_rp_req_n = g_rp_req_at = 0; g_film_allow = 0;
	g_rec_seen = 0; g_rec_idle_from = 0; g_rec_last_check = ~0u; g_rec_last_tick = 0;
	g_seek_target = -1; g_seek_restart = 0; g_seek_back = 0;
}
static int header_int(const char *head, const char *key, int otherwise) { const char *p = strstr(head, key); return p ? (int)strtoul(p + strlen(key), NULL, 10) : otherwise; }
/* a film started from the main menu: 1 if it is on its way */
int __cdecl h2n_theatre_play(const char *path)
{
	char head[512], map[64] = "";
	const char *m;
	FILE *f;
	int diff;
	unsigned seed;
	const unsigned char *view = *(unsigned char *const *)0x4e6948u;
	if (g_th_session || g_rec != 1 || !g_film_armed || !view || *(const long *)(view + 8) != 3 || !h2n_theatre_ready()) { h2n_log("theatre: %s cannot be played now (the main menu is not up with a player signed in, or a film is playing)\n", path); return 0; }
	if (!(f = h2n_real_fopen(path, "rb"))) { h2n_log("theatre: %s cannot be opened\n", path); return 0; }
	if (!fgets(head, sizeof(head), f)) head[0] = 0;
	fclose(f);
	if (strncmp(head, "H2REC 2", 7) || !strstr(head, " film=1") || !(m = strstr(head, " map="))) { h2n_log("theatre: %s is not a film\n", path); return 0; }
	{ size_t k = strcspn(m + 5, " \r\n"); if (k >= sizeof(map)) k = sizeof(map) - 1; memcpy(map, m + 5, k); map[k] = 0; }
	diff = header_int(head, " diff=", 0); seed = (unsigned)header_int(head, " seed=", 1);
	if (g_rec_file) rec_end((int)g_rec_last_tick, "a film is played");
	replay_reset();
	replay_load(path);
	if (g_rec != 2 || !g_rp_film || !g_film_state) { h2n_log("theatre: %s could not be loaded as a film\n", path); replay_reset(); g_rec = 1; return 0; }
	seek_hook();
	h2n_playback_timing(1);
	if (!h2n_theatre_start_level(map, diff, seed)) { h2n_log("theatre: %s's level could not be started\n", path); h2n_playback_timing(0); replay_reset(); g_rec = 1; return 0; }
	snprintf(g_th_path, sizeof(g_th_path), "%s", path);
	g_th_session = 1; g_th_menu_frames = 0;
	h2n_log("theatre: playing %s (%s, difficulty %d): Esc or the controller's Back returns to the menu\n", path, map, diff);
	return 1;
}
/* the film over (its end, Esc or Back): the main menu asked for */
static void theatre_end(const char *why)
{
	if (g_th_session != 1) return;
	h2n_log("theatre: %s: back to the main menu\n", why);
	g_th_session = 2; g_th_menu_frames = 0;
	g_seek_target = -1; g_seek_back = 0; g_seek_restart = 0;   /* (a seek under way left: the level goes, and not its memory put back at the menu map's start) */
	g_rec = 0;                                           /* (the film's ticks, seeds and requests no longer laid over the game: the menu's own map starts next) */
	h2n_theatre_level_over();                            /* (and its level's ticks no longer counted) */
	game_main_menu_request(0);
}
/* (each frame, h2n_record_frame) 1 while the theatre handles the frame instead of the recorder */
static int theatre_frame(void)
{
	const unsigned char *view = *(unsigned char *const *)0x4e6948u;
	int menu = view && *(const long *)(view + 8) == 3;
	if (!g_th_session && g_th_pending[0])
	{	/* a film chosen in the menu's Theatre */
		char path[MAX_PATH];
		snprintf(path, sizeof(path), "%s", g_th_pending); g_th_pending[0] = 0;
		h2n_theatre_play(path);
		return 0;
	}
	if (!g_th_session)
	{	/* (tests) H2N_THEATRE_PLAY: the next film once the main menu is up (and has been for 2 s), then the run stopped */
		static const char *list = (const char *)1;
		static int up;
		if (list == (const char *)1) list = getenv("H2N_THEATRE_PLAY");
		if (!list || !*list || g_rec != 1) return g_th_test_done && menu && ++up > 120 ? 2 : 0;   /* (the last film over and the menu up 2 s: the run stopped) */
		if (!menu || !h2n_theatre_ready()) { up = 0; return 0; }
		if (++up < 120) return 0;
		{
			char path[MAX_PATH]; size_t k = strcspn(list, ";");
			if (k >= sizeof(path)) k = sizeof(path) - 1;
			memcpy(path, list, k); path[k] = 0;
			list += k; if (*list == ';') list++;
			up = 0;
			if (!*list) g_th_test_done = 1;
			h2n_theatre_play(path);
		}
		return 0;
	}
	if (g_th_session == 1)
	{	/* Esc (the window in front) or the controller's Back: the film left */
		void *window = gx_window_handle();
		int focused = !window || GetForegroundWindow() == (HWND)window;
		if (focused && (GetAsyncKeyState(VK_ESCAPE) & 0x8000)) { theatre_end("Esc"); return 1; }
		return 0;
	}
	if (!menu)
	{	/* on the way to the menu: asked for again every 10 s that it is not up (a level change asked for before it wins) */
		static int waited;
		g_th_menu_frames = 0;
		if (++waited % 600 == 0) { h2n_log("theatre: the main menu is not up yet: asked for again\n"); game_main_menu_request(0); }
		return 1;
	}
	if (++g_th_menu_frames < 2) return 1;
	/* the main menu is up again: the game's own timing, the recorder making films */
	h2n_playback_timing(0);
	h2n_theatre_level_over();
	replay_reset();
	g_rec = 1; g_film_on = film_on_now();
	g_th_session = 0;
	h2n_log("theatre: %s over; the main menu is back\n", g_th_path);
	return 1;
}
/* ---- the films the menu's Theatre lists (pcopts.c): recordings\recent, the newest first ---- */
#define TH_LIST_MAX 32
static char g_th_list[TH_LIST_MAX][MAX_PATH];
static int g_th_list_n;
static int film_name_rcmp(const void *a, const void *b) { return -strcmp((const char *)a, (const char *)b); }
int __cdecl h2n_theatre_films(void)
{
	static char names[512][MAX_PATH];
	char pattern[MAX_PATH];
	WIN32_FIND_DATAA fd;
	HANDLE h;
	int n = 0;
	g_th_list_n = 0;
	if (!g_film_armed || !g_film_dir[0]) return 0;
	snprintf(pattern, sizeof(pattern), "%s\\*.rec", g_film_dir);
	if ((h = FILM_CALL(k_ff_fn, "FindFirstFileA")(pattern, &fd)) == INVALID_HANDLE_VALUE) return 0;
	do { if (n < 512 && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) snprintf(names[n++], MAX_PATH, "%s", fd.cFileName); } while (FILM_CALL(k_fn_fn, "FindNextFileA")(h, &fd));
	FILM_CALL(k_fc_fn, "FindClose")(h);
	qsort(names, (size_t)n, MAX_PATH, film_name_rcmp);       /* (named by the time they began: the newest first) */
	for (int k = 0; k < n && g_th_list_n < TH_LIST_MAX; k++)
		snprintf(g_th_list[g_th_list_n++], MAX_PATH, "%s", names[k]);
	return g_th_list_n;
}
/* (gfx9.c, the theatre's timeline) the film's last tick, its map and difficulty; 0 if no film plays */
int __cdecl h2n_film_info(const char **map, int *diff)
{
	if (g_rec != 2 || !g_rp_end_tick) return 0;
	if (map) *map = g_rp_film_map[0] ? g_rp_film_map : NULL;
	if (diff) *diff = g_th_diff;
	return (int)g_rp_end_tick;
}
int __cdecl h2n_seek_goal(void) { return g_seek_target; }
/* film i's file name (yyyy-mm-dd_hh-mm-ss_map_difficulty.rec), or NULL */
const char *__cdecl h2n_theatre_film_name(int i) { return i >= 0 && i < g_th_list_n ? g_th_list[i] : NULL; }
/* film i chosen in the menu: played at the next frame (theatre_frame), out of the menu's own handling */
void __cdecl h2n_theatre_request(int i)
{
	if (i < 0 || i >= g_th_list_n || g_th_session) return;
	snprintf(g_th_pending, sizeof(g_th_pending), "%s\\%s", g_film_dir, g_th_list[i]);
	h2n_log("theatre: %s chosen in the menu\n", g_th_list[i]);
}
/* (rec_pad, a replay's reading) the controller's Back while a film plays in the menu's theatre: the film left */
static void theatre_pad(const h2n_pad *real)
{
	unsigned pressed = 0;
	(void)real;
	h2n_thpad(NULL, &pressed, NULL, NULL);
	if (g_th_session == 1 && (pressed & 0x2000)) theatre_end("the controller's Back");   /* (Backspace, also Back on the keyboard, is the normal speed key) */
}
