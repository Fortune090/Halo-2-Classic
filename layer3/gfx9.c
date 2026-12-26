/* H2Classic: the picture. A window and a Direct3D 9 device behind the console's Direct3D calls.
 *
 * The console's GPU is programmed with a vertex program (its own instruction set), register combiners (its own
 * pixel pipeline) and textures in its own layouts. This file turns each of those into the Direct3D 9 equivalent as
 * it is first used: vertex programs and combiner settings become shader model 3 byte code (written directly, so no
 * shader compiler is needed on the PC), textures are unpacked into ordinary ones, and every surface the game draws
 * into is a render-target texture, so that it can be drawn from again. */
#define COBJMACROS
#include <windows.h>
#ifndef H2N_VA                           /* (s10r) one program for both game versions: the address is picked at run time */
extern int h2n_v15;                     /* main.c: 0 = game version 1.0 (the disc's default.xbe), 1 = 1.5 (the title update's) */
#define H2N_VA(v10, v15) (h2n_v15 ? (v15) : (v10))
#define H2N_VA2(v10, v15) { (v10), (v15) }   /* in a table: both, picked with [h2n_v15] */
#endif
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <emmintrin.h>
#include <stdarg.h>
#include <direct.h>
#include "gfx.h"
#include "gfx_aa.h"
#include "gfx_dlss.h"

/* Hi-res HUD/menu text: the game draws letters from a live font-cache bitmap; stb_truetype re-rasterizes each cached
 * glyph from the real outline fonts (Conduit / Handel Gothic) into a 4x copy of that page, bound in its place. */
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

void h2n_log(const char *format, ...);
int h2n_env_int(const char *name, int otherwise);
int h2n_hud_drawing(void);              /* xd3d.cpp: a HUD element, the motion tracker, or a menu picture is being drawn */
int __cdecl h2n_pad_icon_set(void);     /* padicons.c: 0 the game's button glyphs, 1 PlayStation icons */
int h2n_pad_icon_draw(unsigned ch, unsigned char *dst, unsigned stride, int gw, int gh, int scale);
FILE *h2n_real_fopen(const char *name, const char *mode);
void h2n_window_open(void);
void h2n_display_rate(HWND window);
void __cdecl h2n_perf(int point);
/* (render thread, H2N_RENDERTHREAD) on: the gx_* calls are recorded on the game's thread and carried out on a thread of their
   own. What a draw takes from the game's state besides its gx_state is taken as it is recorded, and read back here */
static int g_rt;
int __cdecl h2n_autotest_tick(void);
static int g_rt_cur_hud, g_rt_cur_fp, g_rt_cur_copied; static unsigned g_rt_cur_cserial, g_rt_cur_pserial;   /* the draw being carried out: h2n_hud_drawing() and g_485a76 as it was recorded; its vertices copied with it */
static int rt_hud_drawing(void) { return g_rt ? g_rt_cur_hud : h2n_hud_drawing(); }
static int rt_first_person(void) { return g_rt ? g_rt_cur_fp : *(volatile const unsigned char *)H2N_VA(0x485a76, 0x492296); }

static HWND g_window;
static IDirect3D9 *g_d3d;
static int g_ex;
static volatile int g_prof_tick = -1;   /* (H2N_PROFILE) the level tick of the frame last shown */                 /* the device is a Direct3D 9Ex one (H2N_AA=dlss: its textures can be shared with the DLSS helper) */
static IDirect3DDevice9 *g_device;
static D3DPRESENT_PARAMETERS g_pp;
static unsigned g_frame;
static int g_closed, g_lost, g_shot_request, g_trace;
float __cdecl h2n_ws_factor(void);                /* (xapi.c) */
static int g_new_window, g_display_mode;           /* (s9w: the window from the settings; 0 windowed, 1 borderless, 2 full screen) */
static RECT g_picture_rect;                       /* (s9w: where the game's picture goes in the window's picture) */
static unsigned g_trace_frame;     /* H2N_GFXFRAME: describe every draw of this frame, and save every surface drawn into at its end */
static unsigned g_trace_left;      /* (key file "trace"; H2N_GFXFRAME) describe this many frames, starting with the next one */
static int g_trace_now;            /* the frame being drawn is one of those */
#define FRAME_TRACE (g_trace_now)
#define SCALE_LIMIT 20             /* (s10z) Render Scale goes to x20: 12800x9600 (Direct3D 9's largest surface is 16384 a side on today's cards) */
static float g_scale_most = SCALE_LIMIT;   /* (s10u) the largest scale this device allows: by its largest texture, and (s10z) by what it had memory for */
static unsigned g_width, g_height;
static int g_scale_lower;          /* (s10z) a surface could not be made at this scale: one lower from the next frame on (picture_follow) */
#define SCALED_FAILED(hr) do { if (g_sx > 1.0f || g_sy > 1.0f) g_scale_lower = 1; (void)(hr); } while (0)
#define NO_MEMORY(hr) ((hr) == (HRESULT)0x8876017CL || (hr) == (HRESULT)0x8007000EL)   /* D3DERR_OUTOFVIDEOMEMORY, E_OUTOFMEMORY */
#ifdef H2N_SCALE_TEST              /* (test builds here only, never sent) as if the card had no room for surfaces above this scale */
#define SCALE_REFUSED (g_sx > (H2N_SCALE_TEST))
#else
#define SCALE_REFUSED 0
#endif
static unsigned g_scale = 1;       /* the test window (no window settings): a whole number of times (H2N_RENDER, H2N_SSAA) - g_sx and g_sy follow it */
/* (s11a) Render Scale: every surface the game draws into is g_sx times its width and g_sy times its height - Native, the
 * picture's own pixels on the screen (the game's 640x480 drawn anamorphically for 16:9 or 21:9: each axis its own
 * factor), 75%, 50% or 25% of that, or the Xbox's own size (1). Each surface keeps the factors it was made with (a
 * light's shadow map has its own: Shadow Quality), and what is drawn into it uses those (g_cur_sx, g_cur_sy). */
static float g_sx = 1.0f, g_sy = 1.0f;
static float g_cur_sx = 1.0f, g_cur_sy = 1.0f;
static unsigned scaled(unsigned v, float k) { unsigned r = (unsigned)(v * k + 0.5f); return r ? r : 1; }
static IDirect3DSurface9 *g_half_surface[4]; static unsigned g_half_size[4];   /* the steps of halving a picture drawn larger than the window */
static unsigned g_ssaa;            /* H2N_SSAA: the picture drawn this many times the window in each direction, then averaged down */
static unsigned g_window_width, g_window_height;  /* the window's picture: the game's, times H2N_SCALE; 16:9 when the console is set to widescreen (H2N_WIDE) */
static unsigned g_window_scale = 1;/* the window, and the Direct3D 9 back buffer behind it, is this many times the game's picture (H2N_SCALE) */
static int g_lazy, g_lazy_draw = 1;/* H2N_GFXLAZY: draw only the frames that are saved as pictures (to run a level fast without a graphics card) */
static unsigned g_lazy_run;        /* frames still to draw before the picture that was asked for is saved */
/* where a pixel is: the console's GPU takes the middle of the first pixel to be at (0.5, 0.5), Direct3D 9 at (0, 0). The
   game's vertex programs write positions for the console, so half a pixel is taken off (H2N_GFXHALF, in hundredths of a pixel) */
static float g_half = -0.5f;
static int g_depth_mode = 1;       /* H2N_GFXDEPTH=0: depth as the stage 8 build made it (the program's z, cut off at the depth buffer's range) */
static unsigned g_notes;

static void note(const char *format, ...)       /* things worth one line in the log, but not thousands */
{
	char text[400];
	va_list a;
	if (g_notes >= 200) return;
	va_start(a, format); vsnprintf(text, sizeof(text), format, a); va_end(a);
	h2n_log("       picture: %s\n", text);
	if (++g_notes == 200) h2n_log("       picture: (no more notes will be written)\n");
}
static int note_once(unsigned *seen, unsigned capacity, unsigned value)
{
	unsigned i;
	for (i = 0; i < capacity && seen[i] != 0xffffffffu; i++) if (seen[i] == value) return 0;
	if (i < capacity) seen[i] = value;
	return 1;
}

/* ================================================================ window and device ==== */
/* (s10v) the mouse. Its movement comes as raw input (WM_INPUT: the mouse's own counts, not the pointer's, so Windows'
 * pointer speed and acceleration play no part) and is handed to input.c; interp.c adds it to the look. While the game is
 * taking the player's look (in a game, no menu up, this window the active one - h2n_mouse_wanted, interp.c) the pointer
 * is hidden and kept inside the window; in the menus, when paused, and whenever another window is active it is free -
 * and so it is for a player on a controller (h2n_km_player, input.c: the keyboard or mouse was what port 1 used last). */
void __cdecl h2n_mouse_raw(long dx, long dy);
void __cdecl h2n_mouse_wheel(void);
void __cdecl h2n_mouse_captured(int on);
int __cdecl h2n_mouse_wanted(void);
int __cdecl h2n_km_player(void);
int __cdecl h2n_fc_holds_mouse(void);             /* (interp.c) the theatre's free camera flies: the mouse is its */
static int g_mouse_held, g_mouse_raw_ok;
static void mouse_capture(void)
{
	int want = g_window && !g_closed && g_mouse_raw_ok && GetForegroundWindow() == g_window && ((h2n_km_player() && h2n_mouse_wanted()) || h2n_fc_holds_mouse());
	if (want)
	{
		RECT r;
		POINT a, b;
		if (GetClientRect(g_window, &r))
		{	/* (each frame: the window may have been moved or resized) */
			a.x = r.left; a.y = r.top; b.x = r.right; b.y = r.bottom;
			ClientToScreen(g_window, &a); ClientToScreen(g_window, &b);
			r.left = a.x; r.top = a.y; r.right = b.x; r.bottom = b.y;
			ClipCursor(&r);
		}
	}
	if (want == g_mouse_held) return;
	g_mouse_held = want;
	h2n_mouse_captured(want);
	{ static int told; if (told < 12) { told++; h2n_log("       mouse: the pointer is %s%s\n", want ? "held in the window (the game is taking the look)" : "free again", told == 12 ? " (said twelve times; not again)" : ""); } }
	if (want) SetCursor(NULL);
	else { ClipCursor(NULL); if (g_display_mode != 2) SetCursor(LoadCursorA(NULL, (LPCSTR)IDC_ARROW)); }
}
/* (s10w) The window's picture is always as large as the window itself is - its inside, in the screen's own pixels - whatever
 * Window Size asked for. Until now the picture was Window Size, and each frame was fitted to the window by Direct3D's
 * Present: a second resizing whenever the two differed - a window Windows made smaller because it did not fit the screen,
 * a maximized or dragged window, and every borderless or full-screen window whose Window Size was not the screen's (the
 * user: 3440x1440 shrunk and 2560x1080 enlarged into the same window looked different). Now the device's back buffer is
 * the window's size: the game's drawing (640x480 times Render Scale) is resized once, straight onto the pixels shown, and
 * Present copies one to one. Window Size is the size a WINDOWED window is given; when the window's size is another one
 * (or changes), the device is reset to it between two frames. */
static int g_want_w, g_want_h;                    /* Window Size as asked for (what a windowed window is given) */
static int g_refused_w, g_refused_h;              /* a window size the device did not take: not tried again while the window has it */
static int client_size(int *w, int *h)
{
	RECT r;
	if (!g_window || IsIconic(g_window) || !GetClientRect(g_window, &r)) return 0;
	*w = r.right - r.left; *h = r.bottom - r.top;
	return *w >= 64 && *h >= 48;
}
/* a framed window's outside for the inside in r: with the frame's size on a screen Windows scales (the program counts in
   the screen's own pixels since s10w, main.c dpi_aware; AdjustWindowRect alone gives the unscaled frame, and the inside
   would come out a little smaller than asked). Windows 10 1607 and later have the call; before that, the plain one. */
static void frame_rect(RECT *r, DWORD style)
{
	HMODULE user = GetModuleHandleA("user32.dll");
	BOOL (WINAPI *for_dpi)(RECT *, DWORD, BOOL, DWORD, UINT) = user ? (void *)GetProcAddress(user, "AdjustWindowRectExForDpi") : NULL;
	UINT (WINAPI *system_dpi)(void) = user ? (void *)GetProcAddress(user, "GetDpiForSystem") : NULL;
	UINT (WINAPI *window_dpi)(HWND) = user ? (void *)GetProcAddress(user, "GetDpiForWindow") : NULL;
	UINT dpi = g_window && window_dpi ? window_dpi(g_window) : system_dpi ? system_dpi() : 0;
	if (!for_dpi || dpi < 96 || !for_dpi(r, style, FALSE, 0, dpi)) AdjustWindowRect(r, style, FALSE);
}
/* the window's picture w x h, and the game's picture inside it: as large as fits with its shape kept, in the middle */
static void picture_size(int w, int h, int *pw_out, int *ph_out)
{
	double aspect = h2n_env_int("H2N_WIDE", 0) ? 4.0 / 3.0 * h2n_ws_factor() : 4.0 / 3.0;   /* 16:9, or 64:27 for 21:9 (s9y) */
	int pw, ph;
	if ((double)w / h > aspect) { ph = h; pw = (int)(h * aspect + 0.5); }
	else { pw = w; ph = (int)(w / aspect + 0.5); }
	if (pw > w) pw = w;
	if (ph > h) ph = h;
	*pw_out = pw; *ph_out = ph;
}
/* (s11a) Render Resolution's factors for a picture of pw x ph on the screen. H2N_RESOLUTION (settings.ini
 * render_resolution): xbox, or a height in pixels - 720p, 1080p, 1440p, 2160p - drawn at the picture's shape (16:9 at
 * 1440p: 2560x1440; 4:3: 1920x1440); also native, or a percentage of native (75, 50, 25). Without it, as before: H2N_RENDER, a whole number of times the
 * game's 640x480 (render_multiplier), or H2N_RENDERSCALE, a percentage of the picture's height (a settings.ini from
 * before s10t). Each factor at least a quarter of the Xbox's, and at most what the device allows. */
static void wanted_scale(int pw, int ph, float *sx, float *sy)
{
	const char *res = getenv("H2N_RESOLUTION");
	float w = (float)(g_width ? g_width : 640), h = (float)(g_height ? g_height : 480);
	if (res && *res)
	{
		size_t n = strlen(res);
		if (n > 1 && (res[n - 1] == 'p' || res[n - 1] == 'P') && atoi(res) >= 240 && pw > 0 && ph > 0)
		{	/* a height: that many lines, as wide as the picture's shape makes them */
			float lines = (float)atoi(res);
			*sy = lines / h; *sx = lines * pw / ph / w;
		}
		else
		{
			float k = !_stricmp(res, "xbox") ? 0.0f : !_stricmp(res, "native") ? 1.0f : (float)atoi(res) / 100.0f;
			if (k <= 0.0f || pw <= 0 || ph <= 0) *sx = *sy = 1.0f;
			else { *sx = pw * k / w; *sy = ph * k / h; }
		}
	}
	else if (getenv("H2N_RENDER")) { int n = h2n_env_int("H2N_RENDER", 1); *sx = *sy = (float)(n < 1 || n > SCALE_LIMIT ? 1 : n); }
	else
	{
		int pct = h2n_env_int("H2N_RENDERSCALE", 100), n = (int)(ph * (pct < 25 ? 25 : pct > 400 ? 400 : pct) / 100.0 / h + 0.5);
		*sx = *sy = (float)(n < 1 ? 1 : n > 8 ? 8 : n);
	}
	if (*sx < 0.25f) *sx = 0.25f;
	if (*sy < 0.25f) *sy = 0.25f;
	if (g_scale_most > 0.0f && *sx > g_scale_most) *sx = g_scale_most;
	if (g_scale_most > 0.0f && *sy > g_scale_most) *sy = g_scale_most;
}
static const char *scale_name(void)
{
	static char text[64];
	const char *res = getenv("H2N_RESOLUTION");
	if (res && *res) snprintf(text, sizeof(text), "%s%s (x%.2f across, x%.2f down: %ux%u)", res, (res[0] >= '0' && res[0] <= '9' && res[strlen(res) - 1] != 'p') ? "% of native" : "", g_sx, g_sy,
		scaled(g_width ? g_width : 640, g_sx), scaled(g_height ? g_height : 480, g_sy));
	else snprintf(text, sizeof(text), "x%.2f", g_sx);
	return text;
}
static int g_mode_w, g_mode_h;                      /* full screen's Resolution (0: the screen's) - picture_client */
static int g_picture_stretched;                     /* (s11a) the picture fills the back buffer whatever its shape; shown at its shape on the screen */
static void picture_fit(int w, int h)
{
	int pw, ph, cw, ch;
	picture_size(w, h, &pw, &ph);
	/* (s11a) full screen at a Resolution other than the screen's: the game's picture fills all of it (a 16:9 picture at
	   1024x768 is drawn squeezed) and gx_present shows it at the Aspect Ratio's shape on the screen - stretched back */
	g_picture_stretched = g_display_mode == 2 && g_mode_w && w == g_mode_w && h == g_mode_h && client_size(&cw, &ch) && (cw != w || ch != h);
	if (g_picture_stretched) { pw = w; ph = h; }
	g_window_width = (unsigned)w; g_window_height = (unsigned)h;
	g_picture_rect.left = (w - pw) / 2; g_picture_rect.top = (h - ph) / 2;
	g_picture_rect.right = g_picture_rect.left + pw; g_picture_rect.bottom = g_picture_rect.top + ph;
}
/* input.c: the pointer is over the picture's window (its client area), or held in it - a mouse button then counts */
int gx_pointer_over(void)
{
	POINT p;
	RECT r;
	if (!g_window) return 0;
	if (g_mouse_held) return 1;
	if (!GetCursorPos(&p) || !ScreenToClient(g_window, &p) || !GetClientRect(g_window, &r)) return 0;
	return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}
/* (s11a) Full screen at a Resolution (PC Options): the display keeps the desktop's own mode, and the picture is drawn at
   that Resolution and shown fitted to the screen with its shape kept (black at the sides or above and below) - as a
   window that does not fit is shown (gx_present). A display mode of that size would be stretched to the panel by most
   displays, a 4:3 one too. Windowed and borderless: the window's own size. */
static int picture_client(int *w, int *h)
{
	if (!client_size(w, h)) return 0;
	if (g_display_mode == 2 && g_mode_w >= 320 && g_mode_h >= 240 && g_mode_w <= *w && g_mode_h <= *h) { *w = g_mode_w; *h = g_mode_h; }
	return 1;
}
static LRESULT CALLBACK window_proc(HWND w, UINT message, WPARAM wp, LPARAM lp)
{
	switch (message)
	{
	case WM_CLOSE: g_closed = 1; return 0;
	case WM_INPUT:
	{
		RAWINPUT in;
		UINT size = sizeof(in);
		if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &in, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1 && in.header.dwType == RIM_TYPEMOUSE
			&& !(in.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE))
			h2n_mouse_raw(in.data.mouse.lLastX, in.data.mouse.lLastY);
		break;
	}
	case WM_MOUSEWHEEL: h2n_mouse_wheel(); return 0;
	case WM_KILLFOCUS: case WM_ACTIVATEAPP:
		if (message == WM_KILLFOCUS || !wp) { if (g_mouse_held) { g_mouse_held = 0; h2n_mouse_captured(0); ClipCursor(NULL); } }
		break;
	case WM_KEYDOWN:
		/* (s10x) F11 (two frames described in the log) and F12 (a picture of the frame saved) are gone from the keyboard: the
		   test launcher's key file still asks for them ("trace", "shot": input.c) */
		if (wp == VK_F9) { extern void __cdecl h2n_trace_window_start(void); h2n_trace_window_start(); }   /* (H2N_INTERP=3: a cutscene, frame by frame, for 4 s) */
		break;
	case WM_ERASEBKGND:
	{	/* black around the picture (gdi32's stock brush, looked up: the layer does not link gdi32) */
		static HBRUSH black;
		RECT all;
		if (!black) { HGDIOBJ (WINAPI *stock)(int) = (void *)GetProcAddress(LoadLibraryA("gdi32.dll"), "GetStockObject"); black = stock ? (HBRUSH)stock(BLACK_BRUSH) : NULL; }
		GetClientRect(w, &all);
		if (black) FillRect((HDC)wp, &all, black);
		return 1;
	}
	case WM_SIZE: InvalidateRect(w, NULL, TRUE); break;
	case WM_SETCURSOR: if ((g_display_mode == 2 || g_mouse_held) && LOWORD(lp) == HTCLIENT) { SetCursor(NULL); return TRUE; } break;   /* (s9w: no pointer over the game in full screen; s10v: nor while the mouse looks) */
	}
	return DefWindowProcA(w, message, wp, lp);
}

static void pump(void)
{
	MSG m;
	while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
}

int gx_running(void) { return g_device != NULL; }
void gx_request_shot(void) { g_shot_request = 1; }
void gx_request_trace(void) { if (!g_trace_left) g_trace_left = 2; }
void *gx_window_handle(void) { return g_window; }
int gx_closed(void) { return g_closed; }
void __cdecl h2n_menu_exit(void)             /* (s10j) the main menu's EXIT: closes as the window's close button does */
{
	h2n_log("       the main menu's EXIT was chosen: the program closes\n");
	g_closed = 1;
}

/* ---- s9r: Direct3D 9 is called only when what a call sets differs from what was set last (H2N_GFXCACHE=0: every call
 * made, as before). Each draw used to set every state, sampler, texture, shader and all 197 vertex and 39 pixel
 * constants, whether or not they had changed - some 60 calls and 4 KB of constants a draw. What the device holds is kept
 * here as it is set; a call is left out when it would set the same value again. All of this file's calls that set the
 * device's state go through these, so the copy is always the device's; it is forgotten when the device is created or
 * reset (Direct3D 9 then starts from its defaults). Nothing the game sees changes: the same values reach the device. ---- */
static int g_cache_on = 1;
static unsigned g_calls_made, g_calls_saved;      /* (for the log: since the last report) */
static struct
{
	DWORD rs[256]; unsigned char rs_known[256];
	DWORD sampler[4][14]; unsigned char sampler_known[4][14];
	IDirect3DBaseTexture9 *texture[4]; unsigned char texture_known[4];
	IDirect3DVertexShader9 *vs; IDirect3DVertexDeclaration9 *declaration; IDirect3DPixelShader9 *ps; unsigned char vs_known, declaration_known, ps_known;
	IDirect3DSurface9 *target, *depth; unsigned char target_known, depth_known;
	D3DVIEWPORT9 viewport; unsigned char viewport_known;
	RECT scissor; unsigned char scissor_known;
	float vc[256][4]; unsigned char vc_known[256];
	float pc[64][4]; unsigned char pc_known[64];
	unsigned vc_serial;     /* (render thread) the copy of the game's 192 constants registers 0-191 hold now; 0: not known */
} g_ss;
static void ss_forget(void) { memset(&g_ss, 0, sizeof(g_ss)); }
static unsigned g_ss_wrong;                        /* (H2N_GFXCACHE=2, a test: each call left out is checked against the device's own state) */
static void ss_wrong(const char *what, unsigned a, unsigned b)
{
	if (++g_ss_wrong <= 20) h2n_log("       picture: H2N_GFXCACHE=2 check: %s is %08x on the device, %08x here\n", what, a, b);
}
static void ss_rs(D3DRENDERSTATETYPE t, DWORD v)
{
	if (g_cache_on && (unsigned)t < 256 && g_ss.rs_known[t] && g_ss.rs[t] == v)
	{
		g_calls_saved++;
		if (g_cache_on == 2) { DWORD x = 0; IDirect3DDevice9_GetRenderState(g_device, t, &x); if (x != v) ss_wrong("a render state", x, v); }
		return;
	}
	IDirect3DDevice9_SetRenderState(g_device, t, v); g_calls_made++;
	if ((unsigned)t < 256) { g_ss.rs[t] = v; g_ss.rs_known[t] = 1; }
}
static void ss_sampler(unsigned stage, D3DSAMPLERSTATETYPE t, DWORD v)
{
	if (g_cache_on && stage < 4 && (unsigned)t < 14 && g_ss.sampler_known[stage][t] && g_ss.sampler[stage][t] == v)
	{
		g_calls_saved++;
		if (g_cache_on == 2) { DWORD x = 0; IDirect3DDevice9_GetSamplerState(g_device, stage, t, &x); if (x != v) ss_wrong("a sampler state", x, v); }
		return;
	}
	IDirect3DDevice9_SetSamplerState(g_device, stage, t, v); g_calls_made++;
	if (stage < 4 && (unsigned)t < 14) { g_ss.sampler[stage][t] = v; g_ss.sampler_known[stage][t] = 1; }
}
static void ss_texture(unsigned stage, IDirect3DBaseTexture9 *t)       /* (the device holds a reference to what is bound: an address is not reused while bound) */
{
	if (g_cache_on && stage < 4 && g_ss.texture_known[stage] && g_ss.texture[stage] == t)
	{
		g_calls_saved++;
		if (g_cache_on == 2) { IDirect3DBaseTexture9 *x = NULL; IDirect3DDevice9_GetTexture(g_device, stage, &x); if (x) IDirect3DBaseTexture9_Release(x); if (x != t) ss_wrong("a texture", (unsigned)(ULONG_PTR)x, (unsigned)(ULONG_PTR)t); }
		return;
	}
	IDirect3DDevice9_SetTexture(g_device, stage, t); g_calls_made++;
	if (stage < 4) { g_ss.texture[stage] = t; g_ss.texture_known[stage] = 1; }
}
static void ss_vs(IDirect3DVertexShader9 *v)
{
	if (g_cache_on && g_ss.vs_known && g_ss.vs == v)
	{
		g_calls_saved++;
		if (g_cache_on == 2) { IDirect3DVertexShader9 *x = NULL; IDirect3DDevice9_GetVertexShader(g_device, &x); if (x) IDirect3DVertexShader9_Release(x); if (x != v) ss_wrong("the vertex shader", (unsigned)(ULONG_PTR)x, (unsigned)(ULONG_PTR)v); }
		return;
	}
	IDirect3DDevice9_SetVertexShader(g_device, v); g_calls_made++; g_ss.vs = v; g_ss.vs_known = 1;
}
static void ss_declaration(IDirect3DVertexDeclaration9 *v)
{
	if (g_cache_on && g_ss.declaration_known && g_ss.declaration == v) { g_calls_saved++; return; }
	IDirect3DDevice9_SetVertexDeclaration(g_device, v); g_calls_made++; g_ss.declaration = v; g_ss.declaration_known = 1;
}
static void ss_ps(IDirect3DPixelShader9 *v)
{
	if (g_cache_on && g_ss.ps_known && g_ss.ps == v)
	{
		g_calls_saved++;
		if (g_cache_on == 2) { IDirect3DPixelShader9 *x = NULL; IDirect3DDevice9_GetPixelShader(g_device, &x); if (x) IDirect3DPixelShader9_Release(x); if (x != v) ss_wrong("the pixel shader", (unsigned)(ULONG_PTR)x, (unsigned)(ULONG_PTR)v); }
		return;
	}
	IDirect3DDevice9_SetPixelShader(g_device, v); g_calls_made++; g_ss.ps = v; g_ss.ps_known = 1;
}
static void ss_target(IDirect3DSurface9 *v)
{
	if (g_cache_on && g_ss.target_known && g_ss.target == v)
	{
		g_calls_saved++;
		if (g_cache_on == 2) { IDirect3DSurface9 *x = NULL; IDirect3DDevice9_GetRenderTarget(g_device, 0, &x); if (x) IDirect3DSurface9_Release(x); if (x != v) ss_wrong("the target", (unsigned)(ULONG_PTR)x, (unsigned)(ULONG_PTR)v); }
		return;
	}
	IDirect3DDevice9_SetRenderTarget(g_device, 0, v); g_calls_made++; g_ss.target = v; g_ss.target_known = 1;
	g_ss.viewport_known = 0; g_ss.scissor_known = 0;          /* (Direct3D 9 sets the viewport and the scissor to the whole new target) */
}
static void ss_depth(IDirect3DSurface9 *v)
{
	if (g_cache_on && g_ss.depth_known && g_ss.depth == v)
	{
		g_calls_saved++;
		if (g_cache_on == 2) { IDirect3DSurface9 *x = NULL; IDirect3DDevice9_GetDepthStencilSurface(g_device, &x); if (x) IDirect3DSurface9_Release(x); if (x != v) ss_wrong("the depth buffer", (unsigned)(ULONG_PTR)x, (unsigned)(ULONG_PTR)v); }
		return;
	}
	IDirect3DDevice9_SetDepthStencilSurface(g_device, v); g_calls_made++; g_ss.depth = v; g_ss.depth_known = 1;
}
static void ss_viewport(const D3DVIEWPORT9 *v)
{
	if (g_cache_on && g_ss.viewport_known && !memcmp(&g_ss.viewport, v, sizeof(*v)))
	{
		g_calls_saved++;
		if (g_cache_on == 2) { D3DVIEWPORT9 x; memset(&x, 0, sizeof(x)); IDirect3DDevice9_GetViewport(g_device, &x); if (memcmp(&x, v, sizeof(x))) ss_wrong("the viewport (x)", x.X, v->X); }
		return;
	}
	IDirect3DDevice9_SetViewport(g_device, v); g_calls_made++; g_ss.viewport = *v; g_ss.viewport_known = 1;
}
static void ss_scissor(const RECT *r)
{
	if (g_cache_on && g_ss.scissor_known && !memcmp(&g_ss.scissor, r, sizeof(*r))) { g_calls_saved++; return; }
	IDirect3DDevice9_SetScissorRect(g_device, r); g_calls_made++; g_ss.scissor = *r; g_ss.scissor_known = 1;
}
static __inline int reg_same(const float *a, const float *b)        /* one register's 16 bytes the same (compared inline: a memcmp call each was most of ss_constants) */
{
	return _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)a), _mm_loadu_si128((const __m128i *)b))) == 0xffff;
}
static void ss_constants(int pixel, unsigned start, const float *data, unsigned count)   /* only the registers that differ, in runs */
{
	float (*shadow)[4] = pixel ? g_ss.pc : g_ss.vc;
	unsigned char *known = pixel ? g_ss.pc_known : g_ss.vc_known;
	if (!pixel && start < 192) g_ss.vc_serial = 0;
	unsigned limit = pixel ? 64u : 256u, i = 0, run, made = g_calls_made;
	if (!g_cache_on || start + count > limit)
	{
		if (pixel) IDirect3DDevice9_SetPixelShaderConstantF(g_device, start, data, count); else IDirect3DDevice9_SetVertexShaderConstantF(g_device, start, data, count);
		g_calls_made++;
		if (start + count <= limit) for (i = 0; i < count; i++) { memcpy(shadow[start + i], data + 4 * i, 16); known[start + i] = 1; }
		return;
	}
	while (i < count)
	{
		if (known[start + i] && reg_same(shadow[start + i], data + 4 * i))
		{
			if (g_cache_on == 2)
			{
				float x[4] = { 0, 0, 0, 0 };
				if (pixel) IDirect3DDevice9_GetPixelShaderConstantF(g_device, start + i, x, 1); else IDirect3DDevice9_GetVertexShaderConstantF(g_device, start + i, x, 1);
				if (memcmp(x, data + 4 * i, 16)) ss_wrong(pixel ? "a pixel constant" : "a vertex constant", start + i, 0);
			}
			i++; continue;
		}
		for (run = i; run < count && !(known[start + run] && reg_same(shadow[start + run], data + 4 * run)); run++)
		{
			memcpy(shadow[start + run], data + 4 * run, 16); known[start + run] = 1;
		}
		if (pixel) IDirect3DDevice9_SetPixelShaderConstantF(g_device, start + i, data + 4 * i, run - i); else IDirect3DDevice9_SetVertexShaderConstantF(g_device, start + i, data + 4 * i, run - i);
		g_calls_made++;
		i = run;
	}
	if (g_calls_made == made) g_calls_saved++;
}

/* ---- s9r: where the draw's time goes (the log's "picture time", every 5 s). The processor's time stamp counter, read at
 * the edges of each part of this file's work; turned into milliseconds against the performance counter at each report. ---- */
enum { CT_TARGETS, CT_SHADERS, CT_TEXTURES, CT_DEPTHCOPY, CT_VERTICES, CT_STATE, CT_DRAWCALL, CT_SELFREAD, CT_CLEAR, CT_QUERIES, CT_ALL_GX, CT_PUSH, CT_COUNT };
static gx_u64 g_ct[CT_COUNT], g_ct_at, g_ct_nested;
static gx_u64 tsc(void) { return __builtin_ia32_rdtsc(); }
gx_u64 __cdecl h2n_gfx_tsc(void) { return tsc(); }
gx_u64 __cdecl h2n_gfx_gx_total(void) { return g_ct[CT_ALL_GX]; }
void __cdecl h2n_gfx_push_time(gx_u64 reading) { g_ct[CT_PUSH] += reading; }
static void ct_mark(int category)               /* the time since the last mark goes to this part (less what was counted inside it) */
{
	gx_u64 now = tsc(), spent = now - g_ct_at;
	g_ct[category] += spent > g_ct_nested ? spent - g_ct_nested : 0;
	g_ct_nested = 0; g_ct_at = now;
}

static void set_defaults(void)
{
	g_cache_on = h2n_env_int("H2N_GFXCACHE", 1);
	ss_forget();                                        /* (a new or reset device: its defaults, not what was set before) */
	ss_rs(D3DRS_LIGHTING, FALSE);
	ss_rs(D3DRS_CLIPPING, TRUE);
}

static int gx_open_now(unsigned width, unsigned height)
{
	WNDCLASSA wc;
	RECT r;
	HMODULE library;
	IDirect3D9 *(WINAPI *create)(UINT);
	HRESULT hr;
	DWORD style = WS_OVERLAPPEDWINDOW;
	unsigned scale, fit;
	static const DWORD processing[3] = { D3DCREATE_HARDWARE_VERTEXPROCESSING, D3DCREATE_MIXED_VERTEXPROCESSING, D3DCREATE_SOFTWARE_VERTEXPROCESSING };
	int i;

	if (g_device) return 1;
	if (!h2n_env_int("H2N_WINDOW", 1)) { h2n_log("       picture: H2N_WINDOW=0, so no window is opened and nothing is drawn\n"); return 0; }
	g_trace = h2n_env_int("H2N_GFXTRACE", 0);
	g_trace_frame = (unsigned)h2n_env_int("H2N_GFXFRAME", 0);
	g_scale = (unsigned)h2n_env_int("H2N_RENDER", 1);
	if (g_scale < 1 || g_scale > SCALE_LIMIT) g_scale = 1;   /* (s10t) up to 10: 6400x4800; (s10z) up to 20: 12800x9600 */
	g_sx = g_sy = (float)g_scale;
	g_lazy = h2n_env_int("H2N_GFXLAZY", 0); g_lazy_draw = !g_lazy;
	g_half = h2n_env_int("H2N_GFXHALF", -50) / 100.0f;
	g_depth_mode = h2n_env_int("H2N_GFXDEPTH", 1);
	library = LoadLibraryA("d3d9.dll");
	if (library && aa_mode() == AA_DLSS)
	{
		/* DLSS: a Direct3D 9Ex device, whose textures can be shared with the helper's Direct3D 11 device */
		HRESULT (WINAPI *create_ex)(UINT, IDirect3D9Ex **) = (void *)GetProcAddress(library, "Direct3DCreate9Ex");
		IDirect3D9Ex *ex = NULL;
		if (create_ex && SUCCEEDED(create_ex(D3D_SDK_VERSION, &ex)) && ex) { g_d3d = (IDirect3D9 *)ex; g_ex = 1; }
		else dlss_failed("Direct3D 9Ex could not be started");
	}
	create = library ? (void *)GetProcAddress(library, "Direct3DCreate9") : NULL;
	for (i = 0; create && !g_d3d && i < 5; i++) { if (i) Sleep(300); g_d3d = create(D3D_SDK_VERSION); }
	if (!g_d3d)
	{
		h2n_log("*** picture: Direct3D 9 did not start (%s); no window is opened and nothing will be drawn\n",
			!library ? "d3d9.dll did not load" : !create ? "d3d9.dll has no Direct3DCreate9" : "Direct3DCreate9 gave nothing, five times");
		return 0;
	}

	memset(&wc, 0, sizeof(wc));
	wc.lpfnWndProc = window_proc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "h2classic"; wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
	RegisterClassA(&wc);
	/* s9w: the window from the settings - H2N_WINDOW_SIZE=<width>x<height> (the picture's size in pixels) and H2N_DISPLAY=windowed
	   (resizable), borderless or fullscreen (both cover the screen; fullscreen also stays on top and hides the pointer). The
	   game's picture keeps its shape (4:3, or 16:9 with H2N_WIDE) inside it, with black around, and the window can be
	   resized freely: the picture is fitted to it, never stretched. Without either setting, the window is as before. */
	{
		const char *size_text = getenv("H2N_WINDOW_SIZE"), *mode_text = getenv("H2N_DISPLAY");
		int want_w = 0, want_h = 0, screen_w, screen_h;
		if (size_text) sscanf(size_text, "%dx%d", &want_w, &want_h);
		g_display_mode = !mode_text ? 0 : !_stricmp(mode_text, "fullscreen") ? 2 : !_stricmp(mode_text, "borderless") ? 1 : 0;
		if (g_display_mode == 2 && size_text && want_w >= 320 && want_h >= 240 && want_w <= 16384 && want_h <= 16384) { g_mode_w = want_w; g_mode_h = want_h; }   /* (s11a) */
		screen_w = GetSystemMetrics(SM_CXSCREEN); screen_h = GetSystemMetrics(SM_CYSCREEN);
		g_new_window = size_text || mode_text;
		if (g_new_window)
		{
			int pw, ph, pct = h2n_env_int("H2N_RENDERSCALE", 100), cw = 0, ch = 0;
			if (want_w < 320 || want_h < 240 || want_w > 16384 || want_h > 16384) { want_w = g_display_mode ? screen_w : 1280; want_h = g_display_mode ? screen_h : 960; }
			g_want_w = want_w; g_want_h = want_h;
			g_window_scale = 1; scale = 1; g_ssaa = 0;      /* (render scale takes the place of H2N_SSAA here) */
			if (g_display_mode)
			{
				style = WS_POPUP;
				g_window = CreateWindowExA(g_display_mode == 2 ? WS_EX_TOPMOST : 0, "h2classic", "H2Classic", style, 0, 0, screen_w, screen_h, NULL, NULL, wc.hInstance, NULL);
			}
			else
			{
				r.left = 0; r.top = 0; r.right = want_w; r.bottom = want_h;
				frame_rect(&r, style);
				g_window = CreateWindowExA(0, "h2classic", "H2Classic", style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
			}
			/* (s10w) the picture is the window's own size: the screen's for borderless and full screen, and for a window what
			   Windows gave it (a window that does not fit the screen is made smaller) */
			if (g_window) { ShowWindow(g_window, SW_SHOWNORMAL); pump(); }
			if (!picture_client(&cw, &ch)) { cw = g_display_mode ? screen_w : want_w; ch = g_display_mode ? screen_h : want_h; }
			picture_fit(cw, ch);
			pw = g_picture_rect.right - g_picture_rect.left; ph = g_picture_rect.bottom - g_picture_rect.top;
			(void)pct;
			wanted_scale(pw, ph, &g_sx, &g_sy);
			h2n_log("       picture: %s, the picture %ux%u - the window's own size (%dx%d of it the game's), render scale %s: drawn at %ux%u\n",
				g_display_mode == 2 ? "full screen" : g_display_mode ? "borderless window over the screen" : "a window that can be resized",
				g_window_width, g_window_height, pw, ph, scale_name(), scaled(width, g_sx), scaled(height, g_sy));
			if (!g_display_mode && (cw != want_w || ch != want_h))
				h2n_log("       picture: Window Size asked for %dx%d; the window Windows gave is %dx%d inside (the screen is %dx%d)\n", want_w, want_h, cw, ch, screen_w, screen_h);
			else if (g_display_mode == 1 && size_text && (cw != want_w || ch != want_h))
				h2n_log("       picture: Resolution (%dx%d) is for windowed and full screen; a borderless window is the desktop, %dx%d\n", want_w, want_h, cw, ch);
		}
	}
	if (!g_new_window)
	{
	/* H2N_SSAA=n (supersampling): the window as usual, the picture drawn n times as large in each direction (H2N_RENDER is not used) */
	g_ssaa = (unsigned)h2n_env_int("H2N_SSAA", 0);
	if (g_ssaa >= 2) g_scale = 1; else g_ssaa = 0;
	for (fit = 1; fit < 8 && GetSystemMetrics(SM_CXSCREEN) >= (int)(width * (fit + 1)) + 64 && GetSystemMetrics(SM_CYSCREEN) >= (int)(height * (fit + 1)) + 120; fit++) { }
	scale = g_scale > 1 ? (g_scale < fit ? g_scale : fit) : fit >= 2 ? 2 : 1;
	scale = (unsigned)h2n_env_int("H2N_SCALE", (int)scale);
	if (scale < 1 || scale > 8) scale = 1;
	g_window_scale = scale;
	if (g_ssaa)
	{
		unsigned most = 8 / scale;                    /* drawn at most 8 times the game's picture, a whole number of times the window */
		if (most < 2) { h2n_log("       picture: H2N_SSAA: the window is already %u times the picture, so it cannot be drawn larger; no supersampling\n", scale); g_ssaa = 0; }
		else { if (g_ssaa > most) { h2n_log("       picture: H2N_SSAA=%u: at most %u with this window\n", g_ssaa, most); g_ssaa = most; } g_scale = scale * g_ssaa; }
	}
	g_sx = g_sy = (float)g_scale;
	/* a console set to widescreen still draws 640x480; the television stretches that picture to 16:9, and so does this window */
	g_window_height = height * scale; g_window_width = h2n_env_int("H2N_WIDE", 0) ? (g_window_height * 16 + 4) / 9 : width * scale;
	r.left = 0; r.top = 0; r.right = (LONG)g_window_width; r.bottom = (LONG)g_window_height;
	AdjustWindowRect(&r, style, FALSE);
	g_window = CreateWindowExA(0, "h2classic", "H2Classic", style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
	}
	if (!g_window) { h2n_log("*** picture: the window could not be created (error %lu); nothing will be drawn\n", GetLastError()); return 0; }
	{	/* (s10v) the mouse's own movement to this window (usage page 1, usage 2: a mouse) */
		RAWINPUTDEVICE device;
		device.usUsagePage = 1; device.usUsage = 2; device.dwFlags = 0; device.hwndTarget = g_window;
		g_mouse_raw_ok = RegisterRawInputDevices(&device, 1, sizeof(device)) != 0;
		if (!g_mouse_raw_ok) h2n_log("       mouse: raw input could not be registered (error %lu); the mouse does not look\n", GetLastError());
	}
	ShowWindow(g_window, SW_SHOWNORMAL);
	pump();

	memset(&g_pp, 0, sizeof(g_pp));
	g_pp.BackBufferWidth = g_window_width; g_pp.BackBufferHeight = g_window_height; g_pp.BackBufferFormat = D3DFMT_X8R8G8B8; g_pp.BackBufferCount = 1;
	g_pp.SwapEffect = D3DSWAPEFFECT_COPY; g_pp.hDeviceWindow = g_window; g_pp.Windowed = TRUE;
	g_pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
	hr = E_FAIL;
	for (i = 0; i < 3 && FAILED(hr); i++)
	{
		if (g_ex)
		{
			IDirect3DDevice9Ex *ex = NULL;
			hr = IDirect3D9Ex_CreateDeviceEx((IDirect3D9Ex *)g_d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_window, processing[i] | D3DCREATE_FPU_PRESERVE | D3DCREATE_MULTITHREADED, &g_pp, NULL, &ex);
			g_device = SUCCEEDED(hr) ? (IDirect3DDevice9 *)ex : NULL;
		}
		else hr = IDirect3D9_CreateDevice(g_d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_window, processing[i] | D3DCREATE_FPU_PRESERVE | D3DCREATE_MULTITHREADED, &g_pp, &g_device);
	}
	if (FAILED(hr) && g_ex)
	{
		/* no 9Ex device: the ordinary one, and TAA in place of DLSS */
		IDirect3D9 *(WINAPI *create9)(UINT) = (void *)GetProcAddress(library, "Direct3DCreate9");
		dlss_failed("the Direct3D 9Ex device could not be created");
		IDirect3D9_Release(g_d3d); g_d3d = create9 ? create9(D3D_SDK_VERSION) : NULL; g_ex = 0;
		for (i = 0; g_d3d && i < 3 && FAILED(hr); i++)
			hr = IDirect3D9_CreateDevice(g_d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, g_window, processing[i] | D3DCREATE_FPU_PRESERVE | D3DCREATE_MULTITHREADED, &g_pp, &g_device);
	}
	if (FAILED(hr)) { g_device = NULL; h2n_log("*** picture: the Direct3D 9 device could not be created (%08lx); nothing will be drawn\n", (unsigned long)hr); return 0; }
	{
		D3DADAPTER_IDENTIFIER9 id;
		D3DCAPS9 caps;
		memset(&id, 0, sizeof(id)); memset(&caps, 0, sizeof(caps));
		IDirect3D9_GetAdapterIdentifier(g_d3d, D3DADAPTER_DEFAULT, 0, &id);
		IDirect3DDevice9_GetDeviceCaps(g_device, &caps);
		{ extern DWORD h2n_aniso_most; h2n_aniso_most = caps.MaxAnisotropy > 1 ? caps.MaxAnisotropy : 1; }    /* (s11a) Anisotropic Filtering's most */
		while (g_scale > 1 && (caps.MaxTextureWidth < width * g_scale || caps.MaxTextureHeight < height * g_scale)) g_scale--;
		if (caps.MaxTextureWidth && caps.MaxTextureHeight)
		{
			float most_w = (float)caps.MaxTextureWidth / width, most_h = (float)caps.MaxTextureHeight / height;
			g_scale_most = most_w < most_h ? most_w : most_h;
			if (g_scale_most > SCALE_LIMIT) g_scale_most = SCALE_LIMIT;
			if (g_sx > g_scale_most) g_sx = g_scale_most;
			if (g_sy > g_scale_most) g_sy = g_scale_most;
		}
		h2n_log("       picture: window %ux%u, the game's %ux%u picture drawn at %ux%u (render scale %s), Direct3D 9%s on \"%s\", vertex shaders %lu.%lu, pixel shaders %lu.%lu, vertex processing %s\n",
			g_new_window ? g_window_width : width * scale, g_new_window ? g_window_height : height * scale, width, height, scaled(width, g_sx), scaled(height, g_sy), scale_name(), g_ex ? "Ex" : "", id.Description, (caps.VertexShaderVersion >> 8) & 255, caps.VertexShaderVersion & 255,
			(caps.PixelShaderVersion >> 8) & 255, caps.PixelShaderVersion & 255, i == 1 ? "hardware" : i == 2 ? "mixed" : "software");
		if (g_ex) dlss_start(g_d3d);
		if (!g_depth_mode || g_half != -0.5f || g_lazy)
			h2n_log("       picture: test switches: depth %s, pixel shift %g, %s\n", g_depth_mode ? "as the console's" : "as stage 8's (H2N_GFXDEPTH=0)", g_half, g_lazy ? "only the frames that are saved are drawn (H2N_GFXLAZY)" : "every frame drawn");
		if (g_ssaa)
			h2n_log("       picture: supersampling (H2N_SSAA=%u): drawn at %ux%u, %s\n", g_ssaa, width * g_scale, height * g_scale,
				g_scale == scale * g_ssaa ? "the window's size times H2N_SSAA, averaged down" : "less than asked (the device's largest texture)");
		if (aa_mode() != AA_OFF)
			h2n_log("       picture: anti-aliasing H2N_AA=%s asked for: each player's 3D view, before its HUD is drawn\n", aa_mode() == AA_FXAA ? "fxaa" : aa_mode() == AA_SMAA ? "smaa" : aa_mode() == AA_DLSS ? "dlss" : "taa");
		if ((caps.VertexShaderVersion & 0xffff) < 0x300 || (caps.PixelShaderVersion & 0xffff) < 0x300)
			h2n_log("*** picture: this graphics device does not offer shader model 3, which the picture needs; expect a black window\n");
	}
	g_width = width; g_height = height;
	set_defaults();
	h2n_window_open();
	h2n_display_rate(g_window);       /* (H2N_UNLOCK: the vertical blank follows this window's display - timing.c) */
	return 1;
}

static void save_surface(IDirect3DSurface9 *surface, unsigned width, unsigned height, const char *name)
{
	IDirect3DSurface9 *copy = NULL;
	D3DLOCKED_RECT lock;
	FILE *f;
	D3DSURFACE_DESC description;
	/* the copy in ordinary memory has to have the surface's own format */
	if (FAILED(IDirect3DSurface9_GetDesc(surface, &description))) return;
	if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(g_device, width, height, description.Format, D3DPOOL_SYSTEMMEM, &copy, NULL))) return;
	if (SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(g_device, surface, copy)) && SUCCEEDED(IDirect3DSurface9_LockRect(copy, &lock, NULL, D3DLOCK_READONLY)))
	{
		f = h2n_real_fopen(name, "wb");
		if (f)
		{
			unsigned char header[54];
			unsigned row = width * 4, size = 54 + row * height, y;
			memset(header, 0, sizeof(header));
			header[0] = 'B'; header[1] = 'M'; memcpy(header + 2, &size, 4); header[10] = 54; header[14] = 40;
			memcpy(header + 18, &width, 4); memcpy(header + 22, &height, 4); header[26] = 1; header[28] = 32;
			fwrite(header, 1, 54, f);
			for (y = height; y-- > 0;) fwrite((const unsigned char *)lock.pBits + y * lock.Pitch, 1, row, f);
			fclose(f);
			h2n_log("       picture: frame %u saved as %s\n", g_frame, name);
		}
		IDirect3DSurface9_UnlockRect(copy);
	}
	IDirect3DSurface9_Release(copy);
}

/* (s10r) F11 also keeps the text pages: the 16-bit textures (A4R4G4B4) the game draws its letters from - it writes each
 * letter's pixels into one of these itself, so a wrong letter on the screen is either wrong here already (the game's
 * font cache) or drawn wrongly from a right page. Saved from the game's memory at the end of a described frame as
 * h2classic_surface_<frame>_<memory>.bmp: the left half is the page's coverage (alpha) as grey, the right half its colour. */
static gx_texture g_text_pages[8];
static unsigned g_text_page_count, g_text_vertex_lines;
static void unpack_level(unsigned *out, unsigned out_pitch, const unsigned char *source, const gx_texture *t, unsigned width, unsigned height, unsigned depth, unsigned slice, unsigned level);
static int text_page_note(const gx_texture *t)
{
	unsigned i;
	if (!t->memory || (t->format != 0x04 && t->format != 0x1d) || t->cube || t->volume || t->width > 512 || t->height > 512 || !t->width || !t->height) return 0;
	for (i = 0; i < g_text_page_count; i++) if (g_text_pages[i].memory == t->memory) return 1;
	if (g_text_page_count < 8) g_text_pages[g_text_page_count++] = *t;
	return 1;
}
static void text_pages_save(void)
{
	unsigned i;
	for (i = 0; i < g_text_page_count; i++)
	{
		const gx_texture *t = &g_text_pages[i];
		unsigned w = t->width, h = t->height, x, y, size = 54 + w * 2 * 4 * h, w2 = w * 2;
		unsigned *pixels = malloc(w * h * 4), *row = malloc(w * 2 * 4);
		unsigned char header[54];
		char name[80];
		FILE *f;
		if (!pixels || !row) { free(pixels); free(row); continue; }
		unpack_level(pixels, w * 4, t->memory, t, w, h, 1, 0, 0);
		snprintf(name, sizeof(name), "h2classic_surface_%05u_%08x.bmp", g_frame, (unsigned)(size_t)t->memory);
		f = h2n_real_fopen(name, "wb");
		if (f)
		{
			memset(header, 0, sizeof(header));
			header[0] = 'B'; header[1] = 'M'; memcpy(header + 2, &size, 4); header[10] = 54; header[14] = 40;
			memcpy(header + 18, &w2, 4); memcpy(header + 22, &h, 4); header[26] = 1; header[28] = 32;
			fwrite(header, 1, 54, f);
			for (y = h; y-- > 0;)
			{
				for (x = 0; x < w; x++)
				{
					unsigned c = pixels[y * w + x];
					row[x] = 0xff000000u | (c >> 24) * 0x010101u;
					row[w + x] = 0xff000000u | (c & 0xffffffu);
				}
				fwrite(row, 4, w * 2, f);
			}
			fclose(f);
			h2n_log("       picture: frame %u: text page %p (%ux%u, the letters' own texture) saved from the game's memory as %s\n", g_frame, t->memory, w, h, name);
		}
		free(pixels); free(row);
	}
	g_text_page_count = 0; g_text_vertex_lines = 0;
}

/* ---- Hi-res text (milestone 1): recover each on-screen glyph's character and its rectangle in the font-cache
 * bitmap, read straight from the game's memory, to confirm the mapping before anything is re-rendered.
 *   g_glyphs_storage (0x4b62a0 / 1.5 0x4c2ac0): +0x0c = s_bitmap_view* (the cache bitmap: +4 width, +6 height),
 *     +0x10 = s_font_render_entry[512], each 8 bytes { long character_index; short x, y; } (x,y in the bitmap).
 *   *(s_record_pool**) at 0x54d574 / 1.5 0x55c404: +0x20 maximum_count, +0x24 record size (0x38), +0x44 data.
 *     record = s_font_character (0x38): +0x04 key.font_index, +0x08 key.character (Unicode), +0x20 header.width,
 *     +0x22 header.height, +0x34 render_index (back to the entry). character_index indexes records as (& 0xffff).
 * H2N_TEXTDIAG=<n>: every n frames, write the recovered glyphs - grouped into rows by y, in x order - to the log,
 * so the on-screen text reads back as strings when the mapping is right. */
struct glyph_rec { short x, y, w, h; unsigned font; unsigned ch; };
static int glyph_cmp(const void *a, const void *b)
{
	const struct glyph_rec *p = a, *q = b;
	if (p->y != q->y) return p->y - q->y;
	return p->x - q->x;
}
static void text_glyphs_diag(void)
{
	static unsigned last_frame;
	unsigned period = (unsigned)h2n_env_int("H2N_TEXTDIAG", 0);
	const unsigned char *gs, *entries, *pool, *data, *bitmap;
	struct glyph_rec g[256];
	unsigned i, recsize, maxrec, n = 0, row_font = 0;
	int prev_y, row_h = 0;
	char line[700]; unsigned li;
	if (!period && h2n_env_int("H2N_HUDDUMP", 0)) period = 180;   /* ride along with the dump the user already runs */
	if (!period) return;
	if (g_frame < last_frame + period) return;
	gs = (const unsigned char *)H2N_VA(0x4b62a0u, 0x4c2ac0u);
	pool = *(const unsigned char * const *)H2N_VA(0x54d574u, 0x55c404u);
	if (!gs || !pool) return;
	recsize = *(const unsigned *)(pool + 0x24);
	maxrec  = *(const unsigned *)(pool + 0x20);
	data    = *(const unsigned char * const *)(pool + 0x44);
	bitmap  = *(const unsigned char * const *)(gs + 0x0c);
	if (!data || recsize != 0x38)
	{
		static int told; if (!told) { told = 1; h2n_log("       text: H2N_TEXTDIAG: record pool looks wrong (size %#x, data %p)\n", recsize, (void *)data); }
		return;
	}
	last_frame = g_frame;
	entries = gs + 0x10;
	for (i = 0; i < 512 && n < 256; i++)
	{
		const unsigned char *e = entries + i * 8;
		unsigned ci = *(const unsigned *)e;
		unsigned ri = ci & 0xffff;
		const unsigned char *rec;
		if (ci == 0xffffffffu || ri >= maxrec) continue;
		rec = data + ri * recsize;
		if (*(const unsigned *)(rec + 0x34) != i) continue;   /* render_index must point back to this entry */
		g[n].x = *(const short *)(e + 4);
		g[n].y = *(const short *)(e + 6);
		g[n].w = *(const short *)(rec + 0x20);
		g[n].h = *(const short *)(rec + 0x22);
		g[n].font = *(const unsigned *)(rec + 0x04);
		g[n].ch   = *(const unsigned *)(rec + 0x08);
		n++;
	}
	qsort(g, n, sizeof g[0], glyph_cmp);
	h2n_log("       text: frame %u: %u cached glyphs; bitmap %p %dx%d\n", g_frame, n, (void *)bitmap,
		bitmap ? *(const short *)(bitmap + 4) : 0, bitmap ? *(const short *)(bitmap + 6) : 0);
	li = 0; prev_y = -30000; row_font = 0;
	for (i = 0; i < n; i++)
	{
		unsigned ch = g[i].ch;
		if (g[i].y - prev_y > 3 && li)                       /* a new row */
		{
			line[li] = 0; h2n_log("       text:   font %u h%d [%s]\n", row_font, row_h, line); li = 0;
		}
		if (!li) { row_font = g[i].font; row_h = g[i].h; }    /* a row's font/height = its first glyph's */
		prev_y = g[i].y;
		if (li < sizeof line - 12)
		{
			if (ch >= 0x20 && ch < 0x7f) line[li++] = (char)ch;
			else li += (unsigned)snprintf(line + li, sizeof line - li, "<%u>", ch);
		}
	}
	if (li) { line[li] = 0; h2n_log("       text:   font %u h%d [%s]\n", row_font, row_h, line); }
}

/* ================================================================ byte code ==== */
typedef struct code { unsigned *t; unsigned n, capacity; } code;
static void put(code *c, unsigned v)
{
	if (c->n == c->capacity) { c->capacity = c->capacity ? c->capacity * 2 : 512; c->t = realloc(c->t, c->capacity * 4); }
	c->t[c->n++] = v;
}
enum { RT_TEMP = 0, RT_INPUT = 1, RT_CONST = 2, RT_ADDR = 3, RT_OUTPUT = 6, RT_COLOROUT = 8, RT_DEPTHOUT = 9, RT_SAMPLER = 10 };
enum { OP_MOV = 1, OP_ADD = 2, OP_SUB = 3, OP_MAD = 4, OP_MUL = 5, OP_RCP = 6, OP_RSQ = 7, OP_DP3 = 8, OP_DP4 = 9, OP_MIN = 10, OP_MAX = 11, OP_SLT = 12, OP_SGE = 13,
	OP_EXP = 14, OP_LOG = 15, OP_LIT = 16, OP_DST = 17, OP_LRP = 18, OP_FRC = 19, OP_DCL = 31, OP_ABS = 35, OP_MOVA = 46, OP_TEXKILL = 65, OP_TEX = 66, OP_CMP = 88,
	OP_DSX = 91, OP_DSY = 92 };
enum { USAGE_POSITION = 0, USAGE_TEXCOORD = 5, USAGE_COLOR = 10 };
#define RTYPE(t) ((((unsigned)(t) & 7u) << 28) | (((unsigned)(t) & 0x18u) << 8))
#define DST(t, n, mask) (0x80000000u | RTYPE(t) | (unsigned)(n) | ((unsigned)(mask) << 16))
#define SATURATE 0x00100000u
#define SRC(t, n, swizzle) (0x80000000u | RTYPE(t) | (unsigned)(n) | ((unsigned)(swizzle) << 16))
#define NEGATE 0x01000000u
#define ABS_NEG 0x0C000000u          /* (s10k) -|x| (shader model 3) */
#define REL_ADDRESS 0x2000u
#define SWZ(x, y, z, w) ((unsigned)(x) | ((unsigned)(y) << 2) | ((unsigned)(z) << 4) | ((unsigned)(w) << 6))
#define XYZW SWZ(0, 1, 2, 3)
#define XXXX SWZ(0, 0, 0, 0)
#define YYYY SWZ(1, 1, 1, 1)
#define ZZZZ SWZ(2, 2, 2, 2)
#define WWWW SWZ(3, 3, 3, 3)
#define M_X 1
#define M_Y 2
#define M_Z 4
#define M_W 8
#define M_XYZ 7
#define M_ALL 15
#define TEMP(n) SRC(RT_TEMP, n, XYZW)
#define CONSTANT(n) SRC(RT_CONST, n, XYZW)
static void ins(code *c, unsigned op, unsigned count, ...)
{
	va_list a;
	unsigned i;
	put(c, op | (count << 24));
	va_start(a, count);
	for (i = 0; i < count; i++) put(c, va_arg(a, unsigned));
	va_end(a);
}
static void declare(code *c, unsigned usage, unsigned index, unsigned type, unsigned number)
{
	ins(c, OP_DCL, 2, 0x80000000u | usage | (index << 16), DST(type, number, M_ALL));
}
static unsigned swizzle_of(unsigned token) { return (token >> 16) & 255; }
static unsigned with_swizzle(unsigned token, unsigned swizzle) { return (token & ~0x00ff0000u) | (swizzle << 16); }
static unsigned component(unsigned token, unsigned which)      /* the same operand, with one of its four components in all four places */
{
	unsigned s = (swizzle_of(token) >> (which * 2)) & 3;
	return with_swizzle(token, SWZ(s, s, s, s));
}
/* (lookups) the hashes here are only ever compared within one run (texture contents, shader programs and keys), so the
 * hash can be anything good: two lanes of murmur3's mixing, 8 bytes a step, instead of FNV-1a's one multiply a byte
 * (about 6x faster; textures' per-frame checks and every draw's shader keys go through it). H2N_FASTHASH=0: FNV-1a. */
static int g_fast_hash = -1;
static unsigned rotl32(unsigned x, int r) { return (x << r) | (x >> (32 - r)); }
static unsigned hash_words(const void *data, unsigned bytes, unsigned h)
{
	const unsigned char *p = data;
	unsigned i;
	if (g_fast_hash < 0) g_fast_hash = h2n_env_int("H2N_FASTHASH", 1) ? 1 : 0;
	if (g_fast_hash)
	{
		unsigned a = h, b = h ^ 0x9e3779b9u, k, m;
		for (i = 0; i + 8 <= bytes; i += 8)
		{
			memcpy(&k, p + i, 4); memcpy(&m, p + i + 4, 4);
			k *= 0xcc9e2d51u; k = rotl32(k, 15); k *= 0x1b873593u; a ^= k; a = rotl32(a, 13); a = a * 5 + 0xe6546b64u;
			m *= 0xcc9e2d51u; m = rotl32(m, 15); m *= 0x1b873593u; b ^= m; b = rotl32(b, 13); b = b * 5 + 0xe6546b64u;
		}
		for (; i < bytes; i++) a = (a ^ p[i]) * 16777619u;
		a ^= rotl32(b, 16) ^ bytes;
		a ^= a >> 16; a *= 0x85ebca6bu; a ^= a >> 13; a *= 0xc2b2ae35u; a ^= a >> 16;
		return a;
	}
	for (i = 0; i < bytes; i++) h = (h ^ p[i]) * 16777619u;
	return h;
}
static int g_lookup_memo = -1;          /* (lookups) H2N_LOOKUPMEMO=0: every draw's shaders looked up by hash, as before */
static int lookup_memo(void) { if (g_lookup_memo < 0) g_lookup_memo = h2n_env_int("H2N_LOOKUPMEMO", 1) ? 1 : 0; return g_lookup_memo; }

static void dump_words(const char *what, const unsigned *words, unsigned count)       /* for a shader Direct3D 9 refused: enough to see why from the log */
{
	static unsigned dumps;
	unsigned i;
	if (dumps++ >= 24) return;
	h2n_log("       picture: %s (%u words):", what, count);
	for (i = 0; i < count && i < 1200; i++) h2n_log("%s%08x", i % 16 ? " " : "\n         ", words[i]);
	h2n_log("\n");
}

/* Windows' Direct3D 9 checks a shader before it accepts it (Wine does not), so every shader written here is
 * checked first by the documented rules that such a check enforces: an instruction may read one constant register,
 * one input register and three temporaries; a register is written before it is read; reciprocal, root, exponent and
 * logarithm take one component; inputs and samplers are declared; every declared output is written in full. */
static unsigned check_shader(const unsigned *t, unsigned count, const char *what, unsigned hash)
{
	unsigned i = 1, problems = 0, index = 0, k;
	unsigned char written[32], out_declared[16], out_written[16];
	unsigned inputs_declared = 0, samplers_declared = 0, address_written = 0, depth_written = 0;
	int pixel = (t[0] >> 16) == 0xffff;
	memset(written, 0, sizeof(written)); memset(out_declared, 0, sizeof(out_declared)); memset(out_written, 0, sizeof(out_written));
#define PROBLEM(...) do { if (problems++ < 6) { char text[200]; snprintf(text, sizeof(text), __VA_ARGS__); note("%s %08x, instruction %u (word %u): %s", what, hash, index, i, text); } } while (0)
	while (i < count && (t[i] & 0xffff) != 0xffff)
	{
		unsigned op = t[i] & 0xffff, length = (t[i] >> 24) & 15, first = i + 1, n;
		unsigned constants[4], constant_count = 0, input_registers[4], input_count = 0, temporaries[4], temporary_count = 0;
		unsigned destination, mask, type;
		if (first + length > count) { PROBLEM("runs past the end"); break; }
		if (op == OP_DCL)
		{
			unsigned reg = t[first + 1];
			type = ((reg >> 28) & 7) | ((reg >> 8) & 0x18);
			if (type == RT_INPUT) inputs_declared |= 1u << (reg & 31);
			else if (type == RT_SAMPLER) samplers_declared |= 1u << (reg & 31);
			else if (type == RT_OUTPUT && (reg & 0x7ff) < 16) out_declared[reg & 0x7ff] |= (reg >> 16) & 15;
			i = first + length;
			continue;
		}
		destination = t[first]; mask = (destination >> 16) & 15; type = ((destination >> 28) & 7) | ((destination >> 8) & 0x18);
		for (n = first + (op == OP_TEXKILL ? 0 : 1); n < first + length; n++)
		{
			unsigned source = t[n], source_type = ((source >> 28) & 7) | ((source >> 8) & 0x18), number = source & 0x7ff, swizzle = (source >> 16) & 255, read = 0, c;
			unsigned position = n - first - 1;          /* which source of the instruction */
			if (op == OP_TEXKILL) { swizzle = XYZW; read = mask; }
			else if (op == OP_DP3) read = 7;
			else if (op == OP_DP4 || op == OP_LIT || op == OP_DST) read = 15;
			else if (op == OP_RCP || op == OP_RSQ || op == OP_EXP || op == OP_LOG)
			{
				read = 1;
				if (swizzle != (swizzle & 3) * 0x55) PROBLEM("a one-component operation is given several components");
			}
			else if (op == OP_TEX) read = position == 0 ? 7 : 0;
			else if (op == OP_MOVA) read = mask;
			else read = mask;
			if (source_type == RT_CONST) { for (k = 0; k < constant_count && constants[k] != number; k++) { } if (k == constant_count && constant_count < 4) constants[constant_count++] = number; }
			else if (source_type == RT_INPUT)
			{
				for (k = 0; k < input_count && input_registers[k] != number; k++) { }
				if (k == input_count && input_count < 4) input_registers[input_count++] = number;
				if (!(inputs_declared & (1u << (number & 31)))) PROBLEM("reads input %u, which is not declared", number);
			}
			else if (source_type == RT_SAMPLER) { if (!(samplers_declared & (1u << (number & 31)))) PROBLEM("uses sampler %u, which is not declared", number); }
			else if (source_type == RT_TEMP && number < 32)
			{
				for (k = 0; k < temporary_count && temporaries[k] != number; k++) { }
				if (k == temporary_count && temporary_count < 4) temporaries[temporary_count++] = number;
				for (c = 0; c < 4; c++)
					if ((read & (1u << c)) && !(written[number] & (1u << ((swizzle >> (2 * c)) & 3)))) { PROBLEM("reads r%u.%c before it is written", number, "xyzw"[(swizzle >> (2 * c)) & 3]); break; }
			}
			else if (source_type == RT_ADDR && !pixel) { if (!address_written) PROBLEM("uses the address register before it is written"); }
			if ((source & REL_ADDRESS) && !pixel) { n++; if (!address_written) PROBLEM("indexes constants before the address register is written"); }
		}
		if (constant_count > 1) PROBLEM("reads %u different constant registers (c%u, c%u); one is allowed", constant_count, constants[0], constants[1]);
		if (input_count > 1) PROBLEM("reads %u different input registers; one is allowed", input_count);
		if (temporary_count > 3) PROBLEM("reads %u different temporaries; three are allowed", temporary_count);
		if (op != OP_TEXKILL)
		{
			if (!mask) PROBLEM("writes nothing");
			if (type == RT_TEMP && (destination & 0x7ff) < 32) written[destination & 0x7ff] |= (unsigned char)mask;
			else if ((type == RT_OUTPUT && !pixel) || (type == RT_COLOROUT && pixel)) { if ((destination & 0x7ff) < 16) out_written[destination & 0x7ff] |= (unsigned char)mask; }
			else if (type == RT_DEPTHOUT && pixel)       /* the depth: one value, from one component, written once */
			{
				unsigned swizzle = (t[first + 1] >> 16) & 255;
				if (op != OP_MOV || swizzle != (swizzle & 3) * 0x55) PROBLEM("the depth is not written by a move of one component");
				if (depth_written++) PROBLEM("the depth is written twice");
			}
			else if (type == RT_ADDR && !pixel) address_written = 1;
			else PROBLEM("writes a register of type %u", type);
		}
		index++;
		i = first + length;
	}
	if (i >= count) PROBLEM("has no end");
	if (index > 512) PROBLEM("has %u instructions; 512 are sure to be allowed", index);
	if (pixel) { if (out_written[0] != 15) PROBLEM("does not write the whole colour"); }
	else for (k = 0; k < 16; k++) if (out_declared[k] != out_written[k]) PROBLEM("output %u is declared %x and written %x", k, out_declared[k], out_written[k]);
#undef PROBLEM
	return problems;
}
static unsigned g_shaders_made, g_shaders_refused, g_shader_problems;
static int dump_wanted(unsigned hash)       /* H2N_GFXDUMP=<hash>[,<hash>...]: write these programs and combiner settings, and the shaders made from them, to the log */
{
	const char *list = getenv("H2N_GFXDUMP");
	while (list && *list)
	{
		char *end;
		unsigned long v = strtoul(list, &end, 16);
		if (end == list) break;
		if ((unsigned)v == hash) return 1;
		list = end;
		while (*list == ',' || *list == ' ') list++;
	}
	return 0;
}

/* A shader Direct3D 9 refused although the check above passed it: find out which instruction it is. Each instruction
 * is tried alone in a small shader that has the same declarations, every temporary written beforehand and every
 * output written afterwards, so the one Direct3D 9 will not take shows itself. */
static void probe_refused(const unsigned *t, unsigned count, const char *what, unsigned hash)
{
	static unsigned probed;
	unsigned pixel = (t[0] >> 16) == 0xffff, i = 1, declarations_end = 1, k, tried = 0, refused = 0, tested[256], tested_count = 0;
	unsigned outputs[16], output_count = 0;
	code base;
	if (probed++ >= 4) return;
	while (i < count && (t[i] & 0xffff) == OP_DCL)
	{
		unsigned reg = t[i + 2], type = ((reg >> 28) & 7) | ((reg >> 8) & 0x18);
		if (type == RT_OUTPUT && !pixel && output_count < 16) outputs[output_count++] = reg & 0x7ff;
		i += 1 + ((t[i] >> 24) & 15);
	}
	declarations_end = i;
	for (k = 0; k <= 1; k++)       /* first the frame alone, then each instruction in it */
	{
		unsigned j = declarations_end;
		while (j < count && (t[j] & 0xffff) != 0xffff)
		{
			unsigned length = 1 + ((t[j] >> 24) & 15), n, h = hash_words(&t[j], length * 4, 2166136261u), seen = 0;
			IUnknown *made = NULL;
			HRESULT hr;
			memset(&base, 0, sizeof(base));
			for (n = 0; n < declarations_end; n++) put(&base, t[n]);
			for (n = 0; n < 32; n++) ins(&base, OP_MOV, 2, DST(RT_TEMP, n, M_ALL), SRC(RT_CONST, 0, XYZW));
			if (!pixel) ins(&base, OP_MOVA, 2, DST(RT_ADDR, 0, M_X), SRC(RT_CONST, 0, XXXX));
			if (k) { for (n = 0; n < tested_count; n++) if (tested[n] == h) seen = 1; if (!seen) for (n = 0; n < length; n++) put(&base, t[j + n]); }
			if (pixel) ins(&base, OP_MOV, 2, DST(RT_COLOROUT, 0, M_ALL), SRC(RT_CONST, 0, XYZW));
			else for (n = 0; n < output_count; n++) ins(&base, OP_MOV, 2, DST(RT_OUTPUT, outputs[n], M_ALL), SRC(RT_CONST, 0, XYZW));
			put(&base, 0x0000ffff);
			if (!seen || !k)
			{
				hr = pixel ? IDirect3DDevice9_CreatePixelShader(g_device, (const DWORD *)base.t, (IDirect3DPixelShader9 **)&made)
					: IDirect3DDevice9_CreateVertexShader(g_device, (const DWORD *)base.t, (IDirect3DVertexShader9 **)&made);
				if (SUCCEEDED(hr) && made) IUnknown_Release(made);
				if (!k)
				{
					if (FAILED(hr)) { h2n_log("       picture: %s %08x: even its declarations with nothing else are refused (%08lx)\n", what, hash, (unsigned long)hr); dump_words("that frame", base.t, base.n); free(base.t); return; }
					free(base.t);
					break;
				}
				tried++;
				if (tested_count < 256) tested[tested_count++] = h;
				if (FAILED(hr) && refused++ < 6)
				{
					char text[160];
					unsigned used = 0;
					for (n = 0; n < length && used < sizeof(text) - 10; n++) used += (unsigned)snprintf(text + used, sizeof(text) - used, " %08x", t[j + n]);
					h2n_log("       picture: %s %08x: Direct3D 9 refuses this instruction on its own (word %u):%s\n", what, hash, j, text);
				}
			}
			free(base.t);
			j += length;
		}
	}
	h2n_log("       picture: %s %08x: %u different instructions tried on their own, %u refused%s\n", what, hash, tried, refused,
		refused ? "" : " (so it is the shader as a whole that is refused: its size, its declarations or the order of things)");
}

/* ================================================================ vertex programs ==== */
/* registers of the translated program: r0-r11 the console's, r12 its position output (which it can read back),
 * r13-r22 its other outputs, r27-r30 scratch. constants: c0-c191 the console's, c192 and c193 turn the screen
 * coordinates the program produces back into clip space, c194 = (0, 1, 0.5, 2), c195 = limits for "rcc",
 * c196 = (P, Q, R, 0): the depth Direct3D 9 cuts triangles by is (z * w) * P + w * Q + R (see gx_draw).
 * Besides the console's outputs the shader writes texture coordinate 5 = (z * w, w, 0, 1): the pixel shader makes
 * the depth of each pixel from it, as the console's GPU does from the position itself. */
enum { VR_POSITION = 12, VR_OUTPUT = 13, VR_ATTR = 23, VR_MAC = 27, VR_ILU = 28, VR_SCRATCH = 29, VR_SCRATCH2 = 30, VR_ZERO = 31, VC_SCALE = 192, VC_OFFSET = 193, VC_NUMBERS = 194, VC_LIMITS = 195, VC_DEPTH = 196,
	VC_HELPERS = 5, VC_ATTR = 200, VA_MOST = 4 };
/* (VR_ATTR, VC_ATTR) An attribute the game gives one value for all of a draw's vertices (SetVertexData4f: the console
 * reads it as a vertex attribute) used to be written into every vertex here - and the vertex cache could not take such
 * a draw at all: 130-360 draws and 40,000-85,000 vertices a frame of the level's geometry decoded again every frame, the
 * largest part of the render thread's own work. A variant of the program's shader now reads up to VA_MOST of them from
 * constant registers c200-c203, through temporaries r23-r26 (an instruction may read only one constant register), and
 * its vertices hold only the attributes that do differ from vertex to vertex: the cache takes those draws. */
typedef struct vertex_shader { unsigned hash, length, inputs, told, const_mask; unsigned key[136][4]; IDirect3DVertexShader9 *shader; IDirect3DVertexDeclaration9 *declaration; unsigned slot[16], stride; struct vertex_shader *next; } vertex_shader;
static vertex_shader *g_vertex_shaders[256];
static void shader_record(char kind, const void *key, unsigned bytes);   /* (shader warm-up, below pixel_shader_for) */
static double hx_now(void);
static double g_shader_create_ms;          /* time in Direct3D 9's CreateVertexShader / CreatePixelShader */

static unsigned field(const unsigned *w, int word, int shift, int bits) { return (w[word] >> shift) & ((1u << bits) - 1); }
static unsigned d3d_mask(unsigned m) { return ((m & 8) >> 3) | ((m & 4) >> 1) | ((m & 2) << 1) | ((m & 1) << 3); }

typedef struct operand { unsigned token[2], count; } operand;
static unsigned g_vp_const_mask;     /* (while a shader is made) its attributes read from constants: see VR_ATTR */
static operand vp_source(const unsigned *w, int which, unsigned *inputs)
{
	static const int place[3][7] = {      /* word and shift of: negate, x, y, z, w, register, multiplexer */
		{ 8, 6, 4, 2, 0, 28, 26 }, { 25, 23, 21, 19, 17, 13, 11 }, { 10, 8, 6, 4, 2, 0, 28 } };
	const int *p = place[which];
	int w1 = which == 0 ? 1 : 2;
	unsigned negate = field(w, w1, p[0], 1), swizzle = SWZ(field(w, w1, p[1], 2), field(w, w1, p[2], 2), field(w, w1, p[3], 2), field(w, w1, p[4], 2));
	unsigned reg = which == 0 ? field(w, 2, 28, 4) : which == 1 ? field(w, 2, 13, 4) : (field(w, 2, 0, 2) << 2) | field(w, 3, 30, 2);
	unsigned mux = which == 0 ? field(w, 2, 26, 2) : which == 1 ? field(w, 2, 11, 2) : field(w, 3, 28, 2);
	operand o;
	o.count = 1; o.token[1] = 0;
	switch (mux)
	{
	case 1: o.token[0] = SRC(RT_TEMP, reg > 12 ? 12 : reg, swizzle); break;
	case 2:
		if (g_vp_const_mask & (1u << field(w, 1, 9, 4)))     /* (one value for all vertices: its temporary, loaded from c200+ at the start) */
		{ o.token[0] = SRC(RT_TEMP, VR_ATTR + (unsigned)__builtin_popcount(g_vp_const_mask & ((1u << field(w, 1, 9, 4)) - 1)), swizzle); break; }
		o.token[0] = SRC(RT_INPUT, field(w, 1, 9, 4), swizzle); *inputs |= 1u << field(w, 1, 9, 4); break;
	case 3:
		o.token[0] = SRC(RT_CONST, field(w, 1, 13, 8), swizzle);
		if (field(w, 3, 1, 1)) { o.token[0] |= REL_ADDRESS; o.token[1] = SRC(RT_ADDR, 0, XXXX); o.count = 2; }
		break;
	default: o.token[0] = SRC(RT_TEMP, VR_ZERO, XXXX); break;       /* a register, not a constant: an instruction may read only one constant register */
	}
	if (negate) o.token[0] |= NEGATE;
	return o;
}
static void put_operand(code *c, operand o) { put(c, o.token[0]); if (o.count == 2) put(c, o.token[1]); }
static void vp_op(code *c, unsigned op, unsigned destination, int n, operand *o)
{
	unsigned count = 1;
	int i;
	for (i = 0; i < n; i++) count += o[i].count;
	put(c, op | (count << 24)); put(c, destination);
	for (i = 0; i < n; i++) put_operand(c, o[i]);
}
static operand scalar(operand o) { o.token[0] = component(o.token[0], 0); return o; }

static const char *const vp_mac_names[16] = { "nop", "mov", "mul", "add", "mad", "dp3", "dph", "dp4", "dst", "min", "max", "slt", "sge", "arl", "?", "?" };
static const char *const vp_ilu_names[8] = { "nop", "mov", "rcp", "rcc", "rsq", "exp", "log", "lit" };

static void vp_describe(const unsigned *w, char *text, unsigned size)
{
	static const char *const mux_names = "?rvc";
	unsigned mac = field(w, 1, 21, 4), ilu = field(w, 1, 25, 3), n = 0;
	int i;
	n += snprintf(text + n, size - n, "%s/%s", vp_mac_names[mac], vp_ilu_names[ilu]);
	for (i = 0; i < 3; i++)
	{
		unsigned inputs = 0;
		operand o = vp_source(w, i, &inputs);
		unsigned mux = i == 0 ? field(w, 2, 26, 2) : i == 1 ? field(w, 2, 11, 2) : field(w, 3, 28, 2);
		unsigned s = swizzle_of(o.token[0]);
		n += snprintf(text + n, size - n, " %s%c%u%s.%c%c%c%c", o.token[0] & NEGATE ? "-" : "", mux_names[mux], o.token[0] & 0x7ff, o.count == 2 ? "[a0]" : "",
			"xyzw"[s & 3], "xyzw"[(s >> 2) & 3], "xyzw"[(s >> 4) & 3], "xyzw"[(s >> 6) & 3]);
	}
	snprintf(text + n, size - n, " -> r%u mask %x (ilu mask %x), %s%u mask %x from %s%s", field(w, 3, 20, 4), field(w, 3, 24, 4), field(w, 3, 16, 4),
		field(w, 3, 11, 1) ? "o" : "c", field(w, 3, 3, 8), field(w, 3, 12, 4), field(w, 3, 2, 1) ? "ilu" : "mac", field(w, 3, 0, 1) ? " END" : "");
}

static vertex_shader *vertex_shader_for_mask(const unsigned (*program)[4], unsigned start, unsigned const_mask)
{
	unsigned length = 0, hash, i, inputs = 0, temps_read = 0, outputs = 0;
	vertex_shader *v;
	code c;
	D3DVERTEXELEMENT9 elements[17];
	HRESULT hr;

	while (start + length < 136) { length++; if (program[start + length - 1][3] & 1) break; }
	{
		/* (lookups) most draws use the program the draw before did: compare with that one before hashing */
		static vertex_shader *last, *last_variant;
		vertex_shader *memo = const_mask ? last_variant : last;
		if (memo && lookup_memo() && memo->const_mask == const_mask && memo->length == length && !memcmp(memo->key, program[start], length * 16)) return memo;
		hash = hash_words(program[start], length * 16, 2166136261u);
		for (v = g_vertex_shaders[hash & 255]; v; v = v->next)
			if (v->hash == hash && v->length == length && v->const_mask == const_mask && !memcmp(v->key, program[start], length * 16)) { if (const_mask) last_variant = v; else last = v; return v; }
	}

	v = calloc(1, sizeof(*v));
	v->hash = hash; v->length = length; v->const_mask = const_mask; memcpy(v->key, program[start], length * 16);
	v->next = g_vertex_shaders[hash & 255]; g_vertex_shaders[hash & 255] = v;
	g_vp_const_mask = const_mask;

	/* what it reads, so that temporaries start at zero as they do on the console */
	for (i = 0; i < length; i++)
	{
		const unsigned *w = program[start + i];
		unsigned mac = field(w, 1, 21, 4), ilu = field(w, 1, 25, 3);
		int uses[3] = { mac != 0, mac == 2 || (mac >= 4 && mac <= 12), mac == 3 || mac == 4 || ilu != 0 };
		int k;
		for (k = 0; k < 3; k++)
			if (uses[k])
			{
				unsigned mux = k == 0 ? field(w, 2, 26, 2) : k == 1 ? field(w, 2, 11, 2) : field(w, 3, 28, 2);
				unsigned reg = k == 0 ? field(w, 2, 28, 4) : k == 1 ? field(w, 2, 13, 4) : (field(w, 2, 0, 2) << 2) | field(w, 3, 30, 2);
				if (mux == 1) temps_read |= 1u << (reg > 12 ? 12 : reg);
				if (mux == 2) inputs |= 1u << field(w, 1, 9, 4);
			}
	}
	v->inputs = inputs & ~const_mask;

	memset(&c, 0, sizeof(c));
	put(&c, 0xfffe0300);
	for (i = 0; i < 16; i++) if (v->inputs & (1u << i)) declare(&c, USAGE_TEXCOORD, i, RT_INPUT, i);
	declare(&c, USAGE_POSITION, 0, RT_OUTPUT, 0);
	declare(&c, USAGE_COLOR, 0, RT_OUTPUT, 1);
	declare(&c, USAGE_COLOR, 1, RT_OUTPUT, 2);
	for (i = 0; i < 5; i++) declare(&c, USAGE_TEXCOORD, i, RT_OUTPUT, 3 + i);
	declare(&c, USAGE_TEXCOORD, 5, RT_OUTPUT, 8);
	for (i = 0; i <= 12; i++) ins(&c, OP_MOV, 2, DST(RT_TEMP, i, M_ALL), SRC(RT_CONST, VC_NUMBERS, i == 12 ? SWZ(0, 0, 0, 1) : XXXX));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_ZERO, M_ALL), SRC(RT_CONST, VC_NUMBERS, XXXX));
	for (i = 0; i < 10; i++) ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_OUTPUT + i, M_ALL), SRC(RT_CONST, VC_NUMBERS, i == 2 ? YYYY : SWZ(0, 0, 0, 1)));
	for (i = 0; i < (unsigned)__builtin_popcount(const_mask); i++) ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_ATTR + i, M_ALL), CONSTANT(VC_ATTR + i));   /* (see VR_ATTR) */
	(void)temps_read;
	for (i = 0; i < length; i++) if (field(program[start + i], 3, 1, 1)) break;
	if (i < length) ins(&c, OP_MOVA, 2, DST(RT_ADDR, 0, M_X), SRC(RT_CONST, VC_NUMBERS, XXXX));      /* the address register starts at zero */

	for (i = 0; i < length; i++)
	{
		const unsigned *w = program[start + i];
		unsigned mac = field(w, 1, 21, 4), ilu = field(w, 1, 25, 3);
		unsigned mac_mask = d3d_mask(field(w, 3, 24, 4)), ilu_mask = d3d_mask(field(w, 3, 16, 4)), out_mask = d3d_mask(field(w, 3, 12, 4));
		unsigned out_r = field(w, 3, 20, 4), out_is_register = field(w, 3, 11, 1), out_address = field(w, 3, 3, 8), out_from_ilu = field(w, 3, 2, 1);
		unsigned mac_result = DST(RT_TEMP, VR_MAC, M_ALL), ilu_result = DST(RT_TEMP, VR_ILU, M_ALL), scratch = DST(RT_TEMP, VR_SCRATCH, M_ALL);
		operand o[3], t[3];
		int have_address = 0;
		if (g_trace) { char text[200]; vp_describe(w, text, sizeof(text)); h2n_log("       vertex program %08x +%u: %s\n", hash, i, text); }
		{ unsigned unused = 0; o[0] = vp_source(w, 0, &unused); o[1] = vp_source(w, 1, &unused); o[2] = vp_source(w, 2, &unused); }
		if (out_r > 12) out_r = 12;
		switch (mac)
		{
		case 0: break;
		case 1: vp_op(&c, OP_MOV, mac_result, 1, o); break;
		case 2: vp_op(&c, OP_MUL, mac_result, 2, o); break;
		case 3: t[0] = o[0]; t[1] = o[2]; vp_op(&c, OP_ADD, mac_result, 2, t); break;      /* add takes its second operand from input C */
		case 4: vp_op(&c, OP_MAD, mac_result, 3, o); break;
		case 5: vp_op(&c, OP_DP3, mac_result, 2, o); break;
		case 6:
			vp_op(&c, OP_DP3, scratch, 2, o);
			t[0].count = 1; t[0].token[0] = TEMP(VR_SCRATCH); t[1] = o[1]; t[1].token[0] = component(o[1].token[0], 3);
			vp_op(&c, OP_ADD, mac_result, 2, t);
			break;
		case 7: vp_op(&c, OP_DP4, mac_result, 2, o); break;
		case 8: vp_op(&c, OP_DST, mac_result, 2, o); break;
		case 9: vp_op(&c, OP_MIN, mac_result, 2, o); break;
		case 10: vp_op(&c, OP_MAX, mac_result, 2, o); break;
		case 11: vp_op(&c, OP_SLT, mac_result, 2, o); break;
		case 12: vp_op(&c, OP_SGE, mac_result, 2, o); break;
		case 13:                                                                              /* the address register takes the floor */
			/* the console adds a little before taking the floor, so that an index kept as byte/255 and scaled
			 * back up (bone numbers) lands on its whole number; without it 7/255 * 765 gives bone 20, not 21 */
			t[0] = scalar(o[0]);
			vp_op(&c, OP_MOV, scratch, 1, t);
			ins(&c, OP_ADD, 3, scratch, TEMP(VR_SCRATCH), SRC(RT_CONST, VC_LIMITS, ZZZZ));
			ins(&c, OP_FRC, 2, DST(RT_TEMP, VR_SCRATCH2, M_ALL), TEMP(VR_SCRATCH));
			ins(&c, OP_ADD, 3, scratch, TEMP(VR_SCRATCH), TEMP(VR_SCRATCH2) | NEGATE);
			have_address = 1;
			break;
		default: note("vertex program %08x uses an unknown operation %u", hash, mac); break;
		}
		switch (ilu)
		{
		case 0: break;
		case 1: vp_op(&c, OP_MOV, ilu_result, 1, &o[2]); break;
		case 2: t[0] = scalar(o[2]); vp_op(&c, OP_RCP, ilu_result, 1, t); break;
		case 3:                                                                               /* reciprocal, kept within limits */
			t[0] = scalar(o[2]);
			vp_op(&c, OP_RCP, ilu_result, 1, t);
			ins(&c, OP_SGE, 3, scratch, TEMP(VR_ILU), SRC(RT_CONST, VC_NUMBERS, XXXX));                                  /* 1 where it is not negative */
			ins(&c, OP_MAD, 4, scratch, TEMP(VR_SCRATCH), SRC(RT_CONST, VC_NUMBERS, WWWW), SRC(RT_CONST, VC_NUMBERS, YYYY) | NEGATE);   /* its sign */
			ins(&c, OP_MUL, 3, DST(RT_TEMP, VR_SCRATCH2, M_ALL), TEMP(VR_ILU), TEMP(VR_SCRATCH));                    /* its size */
			ins(&c, OP_MAX, 3, DST(RT_TEMP, VR_SCRATCH2, M_ALL), TEMP(VR_SCRATCH2), SRC(RT_CONST, VC_LIMITS, XXXX));
			ins(&c, OP_MIN, 3, DST(RT_TEMP, VR_SCRATCH2, M_ALL), TEMP(VR_SCRATCH2), SRC(RT_CONST, VC_LIMITS, YYYY));
			ins(&c, OP_MUL, 3, ilu_result, TEMP(VR_SCRATCH2), TEMP(VR_SCRATCH));
			break;
		case 4: t[0] = scalar(o[2]); vp_op(&c, OP_RSQ, ilu_result, 1, t); break;
		case 5:                                                                               /* (2^floor(x), x - floor(x), 2^x, 1) */
			/* floor is taken as x - frc(x), which is NaN for an infinite x where the console's 2^floor(-inf) is 0: x is held
			   to +-FLT_MAX first (the same results for every finite x; 2^-FLT_MAX is 0 like 2^-inf) */
			t[0] = scalar(o[2]);
			vp_op(&c, OP_MOV, DST(RT_TEMP, VR_ILU, M_W), 1, t);
			ins(&c, OP_MAX, 3, DST(RT_TEMP, VR_ILU, M_W), SRC(RT_TEMP, VR_ILU, WWWW), SRC(RT_CONST, VC_LIMITS, WWWW) | NEGATE);
			ins(&c, OP_MIN, 3, DST(RT_TEMP, VR_ILU, M_W), SRC(RT_TEMP, VR_ILU, WWWW), SRC(RT_CONST, VC_LIMITS, WWWW));
			ins(&c, OP_FRC, 2, DST(RT_TEMP, VR_ILU, M_Y), SRC(RT_TEMP, VR_ILU, WWWW));
			ins(&c, OP_ADD, 3, DST(RT_TEMP, VR_SCRATCH, M_ALL), SRC(RT_TEMP, VR_ILU, WWWW), SRC(RT_TEMP, VR_ILU, YYYY) | NEGATE);
			ins(&c, OP_EXP, 2, DST(RT_TEMP, VR_ILU, M_X), SRC(RT_TEMP, VR_SCRATCH, XXXX));
			ins(&c, OP_EXP, 2, DST(RT_TEMP, VR_ILU, M_Z), SRC(RT_TEMP, VR_ILU, WWWW));
			ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_ILU, M_W), SRC(RT_CONST, VC_NUMBERS, YYYY));
			break;
		case 6:                                                                               /* (floor(log2 x), x / 2^floor, log2 x, 1) */
			t[0] = scalar(o[2]);
			vp_op(&c, OP_LOG, DST(RT_TEMP, VR_ILU, M_Z), 1, t);
			/* log2(0): Direct3D 9 documents -FLT_MAX, some drivers (NVIDIA) give -inf, and frc(-inf) is NaN, which ran through the
			   active camouflage's bend into its texture coordinates (flat corner-coloured triangles on the user's PC). Held to
			   +-FLT_MAX: floor stays -FLT_MAX and every later 2^floor is 0, as the console's -inf gives (xemu: LOG(0) = -inf) */
			ins(&c, OP_MAX, 3, DST(RT_TEMP, VR_ILU, M_Z), SRC(RT_TEMP, VR_ILU, ZZZZ), SRC(RT_CONST, VC_LIMITS, WWWW) | NEGATE);
			ins(&c, OP_MIN, 3, DST(RT_TEMP, VR_ILU, M_Z), SRC(RT_TEMP, VR_ILU, ZZZZ), SRC(RT_CONST, VC_LIMITS, WWWW));
			ins(&c, OP_FRC, 2, DST(RT_TEMP, VR_SCRATCH, M_ALL), SRC(RT_TEMP, VR_ILU, ZZZZ));
			ins(&c, OP_ADD, 3, DST(RT_TEMP, VR_ILU, M_X), SRC(RT_TEMP, VR_ILU, ZZZZ), SRC(RT_TEMP, VR_SCRATCH, XXXX) | NEGATE);
			ins(&c, OP_EXP, 2, DST(RT_TEMP, VR_ILU, M_Y), SRC(RT_TEMP, VR_SCRATCH, XXXX));
			ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_ILU, M_W), SRC(RT_CONST, VC_NUMBERS, YYYY));
			break;
		case 7: vp_op(&c, OP_LIT, ilu_result, 1, &o[2]); break;
		}
		if (have_address) ins(&c, OP_MOVA, 2, DST(RT_ADDR, 0, M_X), SRC(RT_TEMP, VR_SCRATCH, XXXX));
		if (mac && mac != 13 && mac_mask) ins(&c, OP_MOV, 2, DST(RT_TEMP, out_r, mac_mask), TEMP(VR_MAC));
		if (ilu && ilu_mask) ins(&c, OP_MOV, 2, DST(RT_TEMP, mac ? 1 : out_r, ilu_mask), TEMP(VR_ILU));
		if (out_mask && (out_from_ilu ? ilu != 0 : (mac != 0 && mac != 13)))
		{
			unsigned from = TEMP(out_from_ilu ? VR_ILU : VR_MAC);
			if (!out_is_register) { static unsigned seen[8] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u }; if (note_once(seen, 8, hash)) note("vertex program %08x writes a constant; that write is left out", hash); }
			else
			{
				unsigned which = out_address & 15;
				if (which == 0) ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_POSITION, out_mask), from);
				else if (which >= 3 && which <= 12) { ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_OUTPUT + which - 3, out_mask), from); outputs |= 1u << which; }
				/* the fog register holds one number. A write puts its first masked component there (x before y before z before w),
				   whatever the mask names: the water's program writes "oFog.w" and nothing else. (xemu's reading of the console:
				   "Writes to the oFog register apply the most significant masked component to x".) The pixel shader reads x. */
				if (which == 5 && !(out_mask & M_X))
					ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_OUTPUT + 2, M_X), SRC(RT_TEMP, out_from_ilu ? VR_ILU : VR_MAC, out_mask & M_Y ? YYYY : out_mask & M_Z ? ZZZZ : WWWW));
			}
		}
	}
	/* the program leaves screen coordinates in its position; Direct3D 9 wants them before the viewport and the divide.
	   x and y: scaled and moved, then times w. z stays the program's: (z * w, w) goes to the pixel shader, and the z that
	   Direct3D 9 itself gets only decides where triangles are cut off (each instruction reads one constant register). */
	ins(&c, OP_MUL, 3, DST(RT_TEMP, VR_SCRATCH, M_XYZ), TEMP(VR_POSITION), CONSTANT(VC_SCALE));
	ins(&c, OP_ADD, 3, DST(RT_TEMP, VR_SCRATCH, M_XYZ), TEMP(VR_SCRATCH), CONSTANT(VC_OFFSET));
	ins(&c, OP_MUL, 3, DST(RT_TEMP, VR_SCRATCH, M_XYZ), TEMP(VR_SCRATCH), SRC(RT_TEMP, VR_POSITION, WWWW));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_SCRATCH, M_W), SRC(RT_TEMP, VR_POSITION, WWWW));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_ILU, M_X), SRC(RT_TEMP, VR_SCRATCH, ZZZZ));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_ILU, M_Y), SRC(RT_TEMP, VR_POSITION, WWWW));
	/* w as a part of the depth buffer's range is worked out here, per vertex, by the same one instruction in every program,
	   and the pixel shader takes it as it comes: two passes over the same triangles then get the same depth to the bit, which
	   the passes that test for equal depth need. (Left as a multiplication in the pixel shader, a driver that works on the two
	   shaders together may move it in front of the interpolation for one pass and not for the other: Mesa does.) */
	ins(&c, OP_MUL, 3, DST(RT_TEMP, VR_ILU, M_Z), SRC(RT_TEMP, VR_POSITION, WWWW), SRC(RT_CONST, VC_DEPTH, WWWW));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, VR_ILU, M_W), SRC(RT_CONST, VC_NUMBERS, SWZ(1, 1, 1, 1)));
	ins(&c, OP_MOV, 2, DST(RT_OUTPUT, 8, M_ALL), TEMP(VR_ILU));
	ins(&c, OP_MUL, 3, DST(RT_TEMP, VR_SCRATCH2, M_X), SRC(RT_TEMP, VR_SCRATCH, ZZZZ), SRC(RT_CONST, VC_DEPTH, XXXX));
	ins(&c, OP_MAD, 4, DST(RT_TEMP, VR_SCRATCH2, M_X), SRC(RT_TEMP, VR_POSITION, WWWW), SRC(RT_CONST, VC_DEPTH, YYYY), SRC(RT_TEMP, VR_SCRATCH2, XXXX));
	ins(&c, OP_ADD, 3, DST(RT_TEMP, VR_SCRATCH, M_Z), SRC(RT_TEMP, VR_SCRATCH2, XXXX), SRC(RT_CONST, VC_DEPTH, ZZZZ));
	ins(&c, OP_MOV, 2, DST(RT_OUTPUT, 0, M_ALL), TEMP(VR_SCRATCH));
	ins(&c, OP_MOV, 2, DST(RT_OUTPUT, 1, M_ALL), TEMP(VR_OUTPUT + 0));          /* oD0 */
	ins(&c, OP_MOV, 2, DST(RT_OUTPUT, 2, M_ALL), TEMP(VR_OUTPUT + 1));          /* oD1 */
	for (i = 0; i < 4; i++) ins(&c, OP_MOV, 2, DST(RT_OUTPUT, 3 + i, M_ALL), TEMP(VR_OUTPUT + 6 + i));   /* oT0-oT3 */
	ins(&c, OP_MOV, 2, DST(RT_OUTPUT, 7, M_ALL), TEMP(VR_OUTPUT + 2));          /* oFog */
	put(&c, 0x0000ffff);

	g_shader_problems += check_shader(c.t, c.n, "the shader for vertex program", hash);
	{ double t0 = hx_now(); hr = IDirect3DDevice9_CreateVertexShader(g_device, (const DWORD *)c.t, &v->shader); g_shader_create_ms += hx_now() - t0; }
	if (SUCCEEDED(hr) && !const_mask) shader_record('V', program[start], length * 16);   /* (variants are not recorded: older builds cut the file at a record they do not know) */
	g_shaders_made++; if (FAILED(hr)) g_shaders_refused++;
	if (dump_wanted(hash)) { dump_words("the console's program", (const unsigned *)program[start], length * 4); dump_words("the shader made from it", c.t, c.n); }
	if (FAILED(hr))
	{
		v->shader = NULL;
		note("vertex program %08x (%u instructions) was not accepted by Direct3D 9 (%08lx); what uses it is not drawn", hash, length, (unsigned long)hr);
		dump_words("the console's program", (const unsigned *)program[start], length * 4);
		dump_words("the shader made from it", c.t, c.n);
		probe_refused(c.t, c.n, "the shader for vertex program", hash);
	}
	else if (g_trace) h2n_log("       vertex program %08x: %u instructions -> %u words of shader, reads attributes %04x, writes outputs %04x\n", hash, length, c.n, inputs, outputs);
	free(c.t);

	g_vp_const_mask = 0;
	v->stride = 0;
	for (i = 0; i < 16; i++)
		if (v->inputs & (1u << i))
		{
			D3DVERTEXELEMENT9 *e = &elements[v->stride / 16];
			e->Stream = 0; e->Offset = (WORD)v->stride; e->Type = D3DDECLTYPE_FLOAT4; e->Method = D3DDECLMETHOD_DEFAULT; e->Usage = D3DDECLUSAGE_TEXCOORD; e->UsageIndex = (BYTE)i;
			v->slot[i] = v->stride; v->stride += 16;
		}
	{
		D3DVERTEXELEMENT9 end = D3DDECL_END();
		elements[v->stride / 16] = end;
	}
	if (!v->stride) v->stride = 16;
	IDirect3DDevice9_CreateVertexDeclaration(g_device, elements, &v->declaration);
	return v;
}

static vertex_shader *vertex_shader_for(const unsigned (*program)[4], unsigned start) { return vertex_shader_for_mask(program, start, 0); }

/* ================================================================ register combiners ==== */
/* registers of the translated shader: r0, r1 the combiners' own; r2-r5 the four textures; r6, r7 the two colours;
 * r8 fog (colour, and the factor in alpha); r9-r12 the inputs A-D of a stage; r13-r15 its results AB, CD and
 * their sum; r16 E*F; r17 colour 1 + r0; r18 scratch. constants: c0-c7 and c8-c15 the two constants of each stage,
 * c16, c17 the final combiner's, c18 the fog colour, c19 = (0, 1, 0.5, 2) (the only register numbers are taken
 * from: an instruction may read one constant register, so -1, -2 and -0.5 are its components negated),
 * c21-c24 one over the size of each texture that is addressed in texels, c25 = (127.5, 0, 0, 0). */
enum { PR_TEXTURE = 2, PR_COLOR = 6, PR_FOG = 8, PR_A = 9, PR_AB = 13, PR_CD = 14, PR_SUM = 15, PR_EF = 16, PR_V1R0 = 17, PR_SCRATCH = 18, PR_DOT = 19, PR_WORK = 20, PR_DEPTH = 24,
	PC_CONSTANT0 = 0, PC_CONSTANT1 = 8, PC_FINAL0 = 16, PC_FINAL1 = 17, PC_FOG = 18, PC_NUMBERS = 19, PC_NUMBERS2 = 20, PC_TEXEL = 21, PC_MORE = 25, PC_BUMP = 26, PC_LUMINANCE = 30,
	PC_DEPTH = 34, PC_DEPTH_BYTES = 36, PC_SHADOW = 39, PC_COUNT = 40 };
/* r19 keeps the dot products of the dot-product texture modes (stage n in component n); r20-r22 are more scratch.
 * c26-c29 are the bump-environment matrices of the stages, c30-c33 their luminance scale and offset.
 * The depth of a pixel (r24, r25 scratch): the console's GPU keeps, for each pixel, the w of the position (the game
 * always asks for that: "w buffering") or its z, moved by the polygon offset and held to the range the game set.
 * Direct3D 9 on a PC has no w buffer, so the shader writes that depth itself, from texture coordinate 5 = (z * w, w):
 * c34 = (1 / the depth buffer's largest value, lowest depth kept, highest depth kept, the offset's units), all as
 * parts of the depth buffer's range; c35.x = the offset's slope factor. */
/* the depth as the console keeps it, in three bytes: N = the depth as a whole number of 24 bits; "top" = N / 65536, then the
   middle and the low byte. value: the register and component holding the depth as a part of the range; out: a register that
   gets (middle, low, 0, top) / 255, which read as a colour is red, green, blue, alpha. k: the first of three constants,
   (16777215, 0.5, 1/65536, 1/256), (-65536, -256, 1/255, 0), (8388608, 0, 0.5, 0); t: the first of three scratch registers.
   The rounding: N is the nearest whole number. Half is added before the fraction is dropped only below 8388608: from there
   up a 32-bit number has no room for the half, and the product is a whole number already. */
static void emit_depth_bytes(code *c, unsigned value, unsigned out, unsigned k, unsigned t)
{
	unsigned n = DST(RT_TEMP, t, M_X), self = SRC(RT_TEMP, t, XXXX);
	ins(c, OP_MUL, 3, n, value, SRC(RT_CONST, k, XXXX));
	ins(c, OP_ADD, 3, DST(RT_TEMP, t + 1, M_X), self, SRC(RT_CONST, k + 2, XXXX) | NEGATE);
	ins(c, OP_CMP, 4, DST(RT_TEMP, t + 1, M_X), SRC(RT_TEMP, t + 1, XXXX), SRC(RT_CONST, k + 2, YYYY), SRC(RT_CONST, k + 2, ZZZZ));
	ins(c, OP_ADD, 3, n, self, SRC(RT_TEMP, t + 1, XXXX));
	ins(c, OP_FRC, 2, DST(RT_TEMP, t + 1, M_X), self);
	ins(c, OP_ADD, 3, n, self, SRC(RT_TEMP, t + 1, XXXX) | NEGATE);                                              /* N */
	ins(c, OP_MUL, 3, DST(RT_TEMP, t + 2, M_X), self, SRC(RT_CONST, k, ZZZZ));
	ins(c, OP_FRC, 2, DST(RT_TEMP, t + 1, M_X), SRC(RT_TEMP, t + 2, XXXX));
	ins(c, OP_ADD, 3, DST(RT_TEMP, t + 2, M_X), SRC(RT_TEMP, t + 2, XXXX), SRC(RT_TEMP, t + 1, XXXX) | NEGATE);  /* the top byte */
	ins(c, OP_MAD, 4, n, SRC(RT_TEMP, t + 2, XXXX), SRC(RT_CONST, k + 1, XXXX), self);                           /* what is left */
	ins(c, OP_MUL, 3, DST(RT_TEMP, t + 2, M_Y), self, SRC(RT_CONST, k, WWWW));
	ins(c, OP_FRC, 2, DST(RT_TEMP, t + 1, M_X), SRC(RT_TEMP, t + 2, YYYY));
	ins(c, OP_ADD, 3, DST(RT_TEMP, t + 2, M_Y), SRC(RT_TEMP, t + 2, YYYY), SRC(RT_TEMP, t + 1, XXXX) | NEGATE);  /* the middle byte */
	ins(c, OP_MAD, 4, DST(RT_TEMP, t + 2, M_Z), SRC(RT_TEMP, t + 2, YYYY), SRC(RT_CONST, k + 1, YYYY), self);    /* the low byte */
	ins(c, OP_MUL, 3, DST(RT_TEMP, out, M_X | M_Y | M_W), SRC(RT_TEMP, t + 2, SWZ(1, 2, 2, 0)), SRC(RT_CONST, k + 1, ZZZZ));
	ins(c, OP_MOV, 2, DST(RT_TEMP, out, M_Z), SRC(RT_CONST, k + 1, WWWW));
}
static void depth_bytes_constants(float (*k)[4])
{
	k[0][0] = 16777215.0f; k[0][1] = 0.5f; k[0][2] = 1.0f / 65536.0f; k[0][3] = 1.0f / 256.0f;
	k[1][0] = -65536.0f; k[1][1] = -256.0f; k[1][2] = 1.0f / 255.0f; k[1][3] = 0.0f;
	k[2][0] = 8388608.0f; k[2][1] = 0.0f; k[2][2] = 0.5f; k[2][3] = 0.0f;
}
typedef struct pixel_key
{
	unsigned alpha_inputs[8], rgb_inputs[8], alpha_outputs[8], rgb_outputs[8];
	unsigned final_abcd, final_efg, combiner_count, texture_modes, dot_mapping, input_texture, compare_mode;
	unsigned char kind[4], texel_addressed[4], alpha_kill[4];     /* kind: 0 nothing bound, 1 2D, 2 cube, 3 volume */
	unsigned char shadow[4];                                      /* (s10k) a stage that reads a depth buffer: its compare (1 never .. 8 always), + 0x10: 16-bit depth */
	unsigned combiners;
	unsigned depth;                                               /* 0: the depth is not written; 1: it is w; 2: it is z; plus 4: with the polygon offset */
} pixel_key;
typedef struct pixel_shader { pixel_key key; unsigned hash, told; IDirect3DPixelShader9 *shader; struct pixel_shader *next; } pixel_shader;
static pixel_shader *g_pixel_shaders[256];

static unsigned combiner_register(unsigned reg, unsigned stage, int final)
{
	switch (reg)
	{
	case 1: return final ? CONSTANT(PC_FINAL0) : CONSTANT(PC_CONSTANT0 + stage);
	case 2: return final ? CONSTANT(PC_FINAL1) : CONSTANT(PC_CONSTANT1 + stage);
	case 3: return TEMP(PR_FOG);
	case 4: return TEMP(PR_COLOR);
	case 5: return TEMP(PR_COLOR + 1);
	case 8: case 9: case 10: case 11: return TEMP(PR_TEXTURE + reg - 8);
	case 12: return TEMP(0);
	case 13: return TEMP(1);
	case 14: return final ? TEMP(PR_V1R0) : SRC(RT_CONST, PC_NUMBERS, XXXX);
	case 15: return final ? TEMP(PR_EF) : SRC(RT_CONST, PC_NUMBERS, XXXX);
	}
	return SRC(RT_CONST, PC_NUMBERS, XXXX);
}
/* one combiner input into a register: "input" is the console's byte (register, alpha flag, mapping) */
static void combiner_input(code *c, unsigned destination, unsigned mask, unsigned input, unsigned stage, int final, int alpha_part)
{
	unsigned reg = input & 15, alpha = (input >> 4) & 1, mapping = (input >> 5) & 7;
	unsigned source = combiner_register(reg, stage, final), d = DST(RT_TEMP, destination, mask), self = TEMP(destination);
	if (reg == 0 || ((reg == 14 || reg == 15) && !final)) source = SRC(RT_CONST, PC_NUMBERS, XXXX);
	else if (alpha_part) source = with_swizzle(source, alpha ? WWWW : ZZZZ);
	else if (alpha) source = with_swizzle(source, WWWW);
	if (((source >> 28) & 7) == RT_CONST && (source & 0x7ff) != PC_NUMBERS && mapping < 6)
	{
		/* Direct3D 9 lets an instruction read only one constant register: bring the stage's constant into the register first */
		ins(c, OP_MOV, 2, d, source);
		source = self;
	}
	switch (mapping)
	{
	case 0: ins(c, OP_MAX, 3, d, source, SRC(RT_CONST, PC_NUMBERS, XXXX)); break;
	case 1: ins(c, OP_MOV, 2, d | SATURATE, source); ins(c, OP_ADD, 3, d, SRC(RT_CONST, PC_NUMBERS, YYYY), self | NEGATE); break;
	case 2: ins(c, OP_MAX, 3, d, source, SRC(RT_CONST, PC_NUMBERS, XXXX)); ins(c, OP_MAD, 4, d, self, SRC(RT_CONST, PC_NUMBERS, WWWW), (SRC(RT_CONST, PC_NUMBERS, YYYY) | NEGATE)); break;
	case 3: ins(c, OP_MAX, 3, d, source, SRC(RT_CONST, PC_NUMBERS, XXXX)); ins(c, OP_MAD, 4, d, self, (SRC(RT_CONST, PC_NUMBERS, WWWW) | NEGATE), SRC(RT_CONST, PC_NUMBERS, YYYY)); break;
	case 4: ins(c, OP_MAX, 3, d, source, SRC(RT_CONST, PC_NUMBERS, XXXX)); ins(c, OP_ADD, 3, d, self, (SRC(RT_CONST, PC_NUMBERS, ZZZZ) | NEGATE)); break;
	case 5: ins(c, OP_MAX, 3, d, source, SRC(RT_CONST, PC_NUMBERS, XXXX)); ins(c, OP_ADD, 3, d, SRC(RT_CONST, PC_NUMBERS, ZZZZ), self | NEGATE); break;
	case 6: ins(c, OP_MOV, 2, d, source); break;
	case 7: ins(c, OP_MOV, 2, d, source | NEGATE); break;
	}
}
/* the output mapping of a stage, then the limits every combiner result is held to */
static void combiner_output_map(code *c, unsigned reg, unsigned mask, unsigned mapping)
{
	unsigned d = DST(RT_TEMP, reg, mask), self = TEMP(reg);
	switch (mapping)
	{
	case 0x08: ins(c, OP_ADD, 3, d, self, (SRC(RT_CONST, PC_NUMBERS, ZZZZ) | NEGATE)); break;
	case 0x10: ins(c, OP_ADD, 3, d, self, self); break;
	case 0x18: ins(c, OP_MAD, 4, d, self, SRC(RT_CONST, PC_NUMBERS, WWWW), (SRC(RT_CONST, PC_NUMBERS, YYYY) | NEGATE)); break;
	case 0x20: ins(c, OP_ADD, 3, d, self, self); ins(c, OP_ADD, 3, d, self, self); break;
	case 0x30: ins(c, OP_MUL, 3, d, self, SRC(RT_CONST, PC_NUMBERS, ZZZZ)); break;
	}
	ins(c, OP_MAX, 3, d, self, (SRC(RT_CONST, PC_NUMBERS, YYYY) | NEGATE));
	ins(c, OP_MIN, 3, d, self, SRC(RT_CONST, PC_NUMBERS, YYYY));
}
static int combiner_destination(unsigned reg)
{
	switch (reg) { case 4: return PR_COLOR; case 5: return PR_COLOR + 1; case 8: case 9: case 10: case 11: return PR_TEXTURE + (int)reg - 8; case 12: return 0; case 13: return 1; }
	return -1;
}
static void combiner_half(code *c, const pixel_key *k, unsigned stage, int alpha_part)
{
	unsigned inputs = alpha_part ? k->alpha_inputs[stage] : k->rgb_inputs[stage], outputs = alpha_part ? k->alpha_outputs[stage] : k->rgb_outputs[stage];
	unsigned mask = alpha_part ? M_W : M_XYZ, flags = outputs >> 12, mapping = flags & 0x38, i;
	unsigned factor_stage0 = (k->combiner_count >> 12) & 1 ? stage : 0, factor_stage1 = (k->combiner_count >> 16) & 1 ? stage : 0;
	for (i = 0; i < 4; i++)
	{
		unsigned input = (inputs >> (24 - 8 * i)) & 255, reg = input & 15;
		combiner_input(c, PR_A + i, mask, input, reg == 1 ? factor_stage0 : factor_stage1, 0, alpha_part);
	}
	if (!alpha_part && (flags & 2)) ins(c, OP_DP3, 3, DST(RT_TEMP, PR_AB, mask), TEMP(PR_A), TEMP(PR_A + 1));
	else ins(c, OP_MUL, 3, DST(RT_TEMP, PR_AB, mask), TEMP(PR_A), TEMP(PR_A + 1));
	if (!alpha_part && (flags & 1)) ins(c, OP_DP3, 3, DST(RT_TEMP, PR_CD, mask), TEMP(PR_A + 2), TEMP(PR_A + 3));
	else ins(c, OP_MUL, 3, DST(RT_TEMP, PR_CD, mask), TEMP(PR_A + 2), TEMP(PR_A + 3));
	if (flags & 4)
	{
		/* choose AB or CD by r0's alpha: its top bit, or its lowest */
		if ((k->combiner_count >> 8) & 1) ins(c, OP_ADD, 3, DST(RT_TEMP, PR_SCRATCH, M_ALL), SRC(RT_TEMP, 0, WWWW), (SRC(RT_CONST, PC_NUMBERS, ZZZZ) | NEGATE));
		else
		{
			ins(c, OP_MUL, 3, DST(RT_TEMP, PR_SCRATCH, M_ALL), SRC(RT_TEMP, 0, WWWW), SRC(RT_CONST, PC_MORE, XXXX));
			ins(c, OP_FRC, 2, DST(RT_TEMP, PR_SCRATCH, M_ALL), TEMP(PR_SCRATCH));
			ins(c, OP_ADD, 3, DST(RT_TEMP, PR_SCRATCH, M_ALL), TEMP(PR_SCRATCH), (SRC(RT_CONST, PC_NUMBERS, ZZZZ) | NEGATE));
		}
		ins(c, OP_CMP, 4, DST(RT_TEMP, PR_SUM, mask), TEMP(PR_SCRATCH), TEMP(PR_CD), TEMP(PR_AB));
	}
	else ins(c, OP_ADD, 3, DST(RT_TEMP, PR_SUM, mask), TEMP(PR_AB), TEMP(PR_CD));
	combiner_output_map(c, PR_AB, mask, mapping);
	combiner_output_map(c, PR_CD, mask, mapping);
	combiner_output_map(c, PR_SUM, mask, mapping);
}
static void combiner_write(code *c, const pixel_key *k, unsigned stage, int alpha_part)
{
	unsigned outputs = alpha_part ? k->alpha_outputs[stage] : k->rgb_outputs[stage], mask = alpha_part ? M_W : M_XYZ, flags = outputs >> 12;
	int ab = combiner_destination((outputs >> 4) & 15), cd = combiner_destination(outputs & 15), sum = combiner_destination((outputs >> 8) & 15);
	if (ab >= 0) ins(c, OP_MOV, 2, DST(RT_TEMP, ab, mask), TEMP(PR_AB));
	if (cd >= 0) ins(c, OP_MOV, 2, DST(RT_TEMP, cd, mask), TEMP(PR_CD));
	if (sum >= 0) ins(c, OP_MOV, 2, DST(RT_TEMP, sum, mask), TEMP(PR_SUM));
	if (!alpha_part)
	{
		if (ab >= 0 && (flags & 0x80)) ins(c, OP_MOV, 2, DST(RT_TEMP, ab, M_W), SRC(RT_TEMP, PR_AB, ZZZZ));
		if (cd >= 0 && (flags & 0x40)) ins(c, OP_MOV, 2, DST(RT_TEMP, cd, M_W), SRC(RT_TEMP, PR_CD, ZZZZ));
	}
}

/* the dot product of a stage's texture coordinate with an earlier texture, read as a vector: into r19's component */
static void stage_dot(code *c, const pixel_key *k, unsigned stage)
{
	unsigned input = stage == 2 ? (k->input_texture >> 16) & 15 : stage == 3 ? (k->input_texture >> 20) & 15 : 0;
	unsigned mapping = (k->dot_mapping >> (4 * (stage - 1))) & 7;
	if (input >= stage) input = 0;
	if (mapping == 0) ins(c, OP_MOV, 2, DST(RT_TEMP, PR_SCRATCH, M_XYZ), TEMP(PR_TEXTURE + input));
	else if (mapping == 4)
	{
		/* PS_DOTMAPPING_HILO_1: the texel as two 16-bit numbers and a one: (H, L, 1) with 0x0000 = 0 and 0xffff = 1 (the SDK's
		   words). H is alpha and red, L is green and blue (as xemu reads the console). This is how the game reads a depth buffer
		   finely: its fog looks a depth up in a table by H, where 8 bits would give bands. */
		ins(c, OP_MUL, 3, DST(RT_TEMP, PR_SCRATCH, M_X | M_Y), SRC(RT_TEMP, PR_TEXTURE + input, SWZ(3, 1, 1, 1)), SRC(RT_CONST, PC_MORE, ZZZZ));
		ins(c, OP_MAD, 4, DST(RT_TEMP, PR_SCRATCH, M_X | M_Y), SRC(RT_TEMP, PR_TEXTURE + input, SWZ(0, 2, 2, 2)), SRC(RT_CONST, PC_MORE, WWWW), TEMP(PR_SCRATCH));
		ins(c, OP_MOV, 2, DST(RT_TEMP, PR_SCRATCH, M_Z), SRC(RT_CONST, PC_NUMBERS, YYYY));
	}
	else
	{
		if (mapping != 1) { static unsigned seen[8] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u }; if (note_once(seen, 8, mapping)) note("dot-product mapping %u of the console's pixel pipeline is drawn as mapping 1 (-1 to 1); what uses it may look wrong", mapping); }
		ins(c, OP_MAD, 4, DST(RT_TEMP, PR_SCRATCH, M_XYZ), TEMP(PR_TEXTURE + input), SRC(RT_CONST, PC_NUMBERS, WWWW), (SRC(RT_CONST, PC_NUMBERS, YYYY) | NEGATE));
	}
	ins(c, OP_DP3, 3, DST(RT_TEMP, PR_DOT, 1u << stage), SRC(RT_INPUT, 2 + stage, XYZW), TEMP(PR_SCRATCH));
}

/* (s10k) A LIGHT'S SHADOW MAP. A stage whose texture is a depth buffer (a light's shadow map, drawn in a depth-only pass)
 * does not give colours on the console: the GPU compares the depth stored there with the coordinate's r (divided by q,
 * in the depth buffer's units, 0 to 0xffffff) by the render state D3DRS_SHADOWFUNC, and the texture reads 1 where the
 * compare holds and 0 where it fails (the game sets GREATER for the lights' pass: lit where what the light sees is
 * farther than the pixel). With a projective 2D lookup the stored depth is compared with 0 (as xemu does). Here the
 * depth buffer is the INTZ texture of that memory: read, scaled to the buffer's units, and compared the same way.
 * Before, such a stage read nothing (format 0x2e "not unpacked"): 0, so the light's pass added nothing wherever
 * the game drew it with its shadow map - near the light. */
static void shadow_compare(code *c, const pixel_key *k, unsigned i, unsigned mode, unsigned coordinate, unsigned d)
{
	unsigned func = (k->shadow[i] & 15) - 1u, max = (k->shadow[i] & 0x10) ? YYYY : XXXX;
	ins(c, OP_MOV, 2, DST(RT_TEMP, PR_SCRATCH, M_ALL), coordinate);
	ins(c, OP_RCP, 2, DST(RT_TEMP, PR_SCRATCH, M_W), with_swizzle(coordinate, WWWW));
	ins(c, OP_MUL, 3, DST(RT_TEMP, PR_SCRATCH, M_XYZ), coordinate, SRC(RT_TEMP, PR_SCRATCH, WWWW));
	if (mode == 2) ins(c, OP_MAX, 3, DST(RT_TEMP, PR_WORK, M_X), SRC(RT_TEMP, PR_SCRATCH, ZZZZ), SRC(RT_CONST, PC_NUMBERS, XXXX));   /* r, at least 0 */
	else ins(c, OP_MOV, 2, DST(RT_TEMP, PR_WORK, M_X), SRC(RT_CONST, PC_NUMBERS, XXXX));                                      /* 2D: compared with 0 */
	ins(c, OP_MIN, 3, DST(RT_TEMP, PR_WORK, M_X), SRC(RT_TEMP, PR_WORK, XXXX), SRC(RT_CONST, PC_SHADOW, max));                /* at most the buffer's largest */
	if (k->texel_addressed[i]) ins(c, OP_MUL, 3, DST(RT_TEMP, PR_SCRATCH, M_X | M_Y), TEMP(PR_SCRATCH), CONSTANT(PC_TEXEL + i));
	ins(c, OP_TEX, 3, DST(RT_TEMP, PR_WORK + 1, M_ALL), TEMP(PR_SCRATCH), SRC(RT_SAMPLER, i, XYZW));                       /* the stored depth, 0 to 1 */
	ins(c, OP_MAD, 4, DST(RT_TEMP, PR_WORK, M_Y), SRC(RT_TEMP, PR_WORK + 1, XXXX), SRC(RT_CONST, PC_SHADOW, max), SRC(RT_TEMP, PR_WORK, XXXX) | NEGATE);   /* stored - r */
	ins(c, OP_MOV, 2, DST(RT_TEMP, PR_WORK, M_Z), SRC(RT_TEMP, PR_WORK, YYYY) | ABS_NEG);   /* -|stored - r| */
	switch (func)
	{
	case 1: ins(c, OP_CMP, 4, d, SRC(RT_TEMP, PR_WORK, YYYY), SRC(RT_CONST, PC_NUMBERS, XXXX), SRC(RT_CONST, PC_NUMBERS, YYYY)); break;            /* less */
	case 2: ins(c, OP_CMP, 4, d, SRC(RT_TEMP, PR_WORK, ZZZZ), SRC(RT_CONST, PC_NUMBERS, YYYY), SRC(RT_CONST, PC_NUMBERS, XXXX)); break;            /* equal */
	case 3: ins(c, OP_CMP, 4, d, SRC(RT_TEMP, PR_WORK, YYYY) | NEGATE, SRC(RT_CONST, PC_NUMBERS, YYYY), SRC(RT_CONST, PC_NUMBERS, XXXX)); break;   /* less or equal */
	case 4: ins(c, OP_CMP, 4, d, SRC(RT_TEMP, PR_WORK, YYYY) | NEGATE, SRC(RT_CONST, PC_NUMBERS, XXXX), SRC(RT_CONST, PC_NUMBERS, YYYY)); break;   /* greater */
	case 5: ins(c, OP_CMP, 4, d, SRC(RT_TEMP, PR_WORK, ZZZZ), SRC(RT_CONST, PC_NUMBERS, XXXX), SRC(RT_CONST, PC_NUMBERS, YYYY)); break;            /* not equal */
	case 6: ins(c, OP_CMP, 4, d, SRC(RT_TEMP, PR_WORK, YYYY), SRC(RT_CONST, PC_NUMBERS, YYYY), SRC(RT_CONST, PC_NUMBERS, XXXX)); break;            /* greater or equal */
	case 7: ins(c, OP_MOV, 2, d, SRC(RT_CONST, PC_NUMBERS, YYYY)); break;                                                                          /* always */
	default: ins(c, OP_MOV, 2, d, SRC(RT_CONST, PC_NUMBERS, XXXX)); break;                                                                         /* never */
	}
}
static pixel_shader *pixel_shader_for(const pixel_key *k)
{
	static pixel_shader *last;          /* (lookups) the draw before's: compared before hashing */
	unsigned hash, i, count = k->combiner_count & 15;
	pixel_shader *p;
	if (last && lookup_memo() && !memcmp(&last->key, k, sizeof(*k))) return last;
	hash = hash_words(k, sizeof(*k), 2166136261u);
	code c;
	HRESULT hr;
	static unsigned seen_modes[24] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u };

	for (p = g_pixel_shaders[hash & 255]; p; p = p->next) if (p->hash == hash && !memcmp(&p->key, k, sizeof(*k))) { last = p; return p; }
	p = calloc(1, sizeof(*p));
	p->key = *k; p->hash = hash; p->next = g_pixel_shaders[hash & 255]; g_pixel_shaders[hash & 255] = p;

	memset(&c, 0, sizeof(c));
	put(&c, 0xffff0300);
	declare(&c, USAGE_COLOR, 0, RT_INPUT, 0);
	declare(&c, USAGE_COLOR, 1, RT_INPUT, 1);
	for (i = 0; i < 5; i++) declare(&c, USAGE_TEXCOORD, i, RT_INPUT, 2 + i);
	if (k->depth) declare(&c, USAGE_TEXCOORD, 5, RT_INPUT, 7);
	for (i = 0; i < 4; i++) if (k->kind[i]) ins(&c, OP_DCL, 2, 0x80000000u | ((k->kind[i] + 1u) << 27), DST(RT_SAMPLER, i, M_ALL));

	ins(&c, OP_MOV, 2, DST(RT_TEMP, 0, M_ALL), SRC(RT_CONST, PC_NUMBERS, XXXX));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, 1, M_ALL), SRC(RT_CONST, PC_NUMBERS, XXXX));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_COLOR, M_ALL) | SATURATE, SRC(RT_INPUT, 0, XYZW));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_COLOR + 1, M_ALL) | SATURATE, SRC(RT_INPUT, 1, XYZW));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_FOG, M_XYZ), CONSTANT(PC_FOG));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_FOG, M_W) | SATURATE, SRC(RT_INPUT, 6, XXXX));
	ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_DOT, M_ALL), SRC(RT_CONST, PC_NUMBERS, XXXX));
	for (i = 0; i < 4; i++)
	{
		unsigned mode = k->combiners ? (k->texture_modes >> (5 * i)) & 31 : (k->kind[i] ? 1 : 0), t = PR_TEXTURE + i, coordinate = SRC(RT_INPUT, 2 + i, XYZW);
		unsigned d = DST(RT_TEMP, t, M_ALL), scratch = DST(RT_TEMP, PR_SCRATCH, M_ALL);
		unsigned input = i == 2 ? (k->input_texture >> 16) & 15 : i == 3 ? (k->input_texture >> 20) & 15 : 0;
		if (input >= i) input = 0;
		if (mode == 0x11 && i == 0) mode = 0;
		if (mode && mode != 4 && mode != 5 && mode != 0x11 && !k->kind[i]) { if (mode >= 9 && mode <= 0x12 && mode != 0xf && mode != 0x10 && i) stage_dot(&c, k, i); mode = 0; }
		if (mode >= 6 && mode != 0x11 && i == 0) mode = 0;
		switch (mode)
		{
		case 0: ins(&c, OP_MOV, 2, d, SRC(RT_CONST, PC_NUMBERS, XXXX)); break;
		case 1:                                                                               /* a 2D texture, divided by q */
			if (k->shadow[i]) { shadow_compare(&c, k, i, mode, coordinate, d); break; }     /* (s10k) a shadow map */
			if (k->kind[i] == 2) { ins(&c, OP_TEX, 3, d, coordinate, SRC(RT_SAMPLER, i, XYZW)); break; }
			ins(&c, OP_MOV, 2, scratch, coordinate);
			ins(&c, OP_RCP, 2, DST(RT_TEMP, PR_SCRATCH, M_W), with_swizzle(coordinate, WWWW));
			ins(&c, OP_MUL, 3, DST(RT_TEMP, PR_SCRATCH, M_XYZ), coordinate, SRC(RT_TEMP, PR_SCRATCH, WWWW));
			if (k->texel_addressed[i]) ins(&c, OP_MUL, 3, DST(RT_TEMP, PR_SCRATCH, M_XYZ), TEMP(PR_SCRATCH), CONSTANT(PC_TEXEL + i));
			ins(&c, OP_TEX, 3, d, TEMP(PR_SCRATCH), SRC(RT_SAMPLER, i, XYZW));
			break;
		case 2:                                                                               /* a volume texture, divided by q */
			if (k->shadow[i]) { shadow_compare(&c, k, i, mode, coordinate, d); break; }     /* (s10k) a shadow map, compared with r */
			ins(&c, OP_MOV, 2, scratch, coordinate);
			ins(&c, OP_RCP, 2, DST(RT_TEMP, PR_SCRATCH, M_W), with_swizzle(coordinate, WWWW));
			ins(&c, OP_MUL, 3, DST(RT_TEMP, PR_SCRATCH, M_XYZ), coordinate, SRC(RT_TEMP, PR_SCRATCH, WWWW));
			ins(&c, OP_TEX, 3, d, TEMP(PR_SCRATCH), SRC(RT_SAMPLER, i, XYZW));
			break;
		case 3: ins(&c, OP_TEX, 3, d, coordinate, SRC(RT_SAMPLER, i, XYZW)); break;           /* a cube map */
		case 4: ins(&c, OP_MOV, 2, d | SATURATE, coordinate); break;                          /* the coordinate itself as a colour */
		case 5:                                                                               /* clip: the pixel goes when a coordinate is on the wrong side */
		{
			unsigned compare = (k->compare_mode >> (4 * i)) & 15, n;
			ins(&c, OP_MOV, 2, scratch, coordinate);
			for (n = 0; n < 4; n++)
				if (!(compare & (1u << n)))    /* "less than": kept when negative */
					ins(&c, OP_ADD, 3, DST(RT_TEMP, PR_SCRATCH, 1u << n), with_swizzle(coordinate, XYZW) | NEGATE, SRC(RT_CONST, PC_MORE, YYYY) | NEGATE);
			put(&c, OP_TEXKILL | (1u << 24)); put(&c, DST(RT_TEMP, PR_SCRATCH, M_ALL));
			ins(&c, OP_MOV, 2, d, SRC(RT_CONST, PC_NUMBERS, XXXX));
			break;
		}
		case 6: case 7:                                                                       /* the coordinate, moved by an earlier texture through a 2x2 matrix */
			ins(&c, OP_MAD, 4, DST(RT_TEMP, PR_SCRATCH, M_XYZ), TEMP(PR_TEXTURE + input), SRC(RT_CONST, PC_NUMBERS, WWWW), (SRC(RT_CONST, PC_NUMBERS, YYYY) | NEGATE));
			ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_WORK, M_ALL), coordinate);
			ins(&c, OP_MAD, 4, DST(RT_TEMP, PR_WORK, M_X | M_Y), SRC(RT_TEMP, PR_SCRATCH, ZZZZ), SRC(RT_CONST, PC_BUMP + i, SWZ(0, 1, 0, 1)), TEMP(PR_WORK));
			ins(&c, OP_MAD, 4, DST(RT_TEMP, PR_WORK, M_X | M_Y), SRC(RT_TEMP, PR_SCRATCH, YYYY), SRC(RT_CONST, PC_BUMP + i, SWZ(2, 3, 2, 3)), TEMP(PR_WORK));
			if (k->texel_addressed[i]) ins(&c, OP_MUL, 3, DST(RT_TEMP, PR_WORK, M_XYZ), TEMP(PR_WORK), CONSTANT(PC_TEXEL + i));
			ins(&c, OP_TEX, 3, d, TEMP(PR_WORK), SRC(RT_SAMPLER, i, XYZW));
			if (mode == 7)
			{
				ins(&c, OP_MAD, 4, DST(RT_TEMP, PR_SCRATCH, M_X), SRC(RT_TEMP, PR_TEXTURE + input, XXXX), SRC(RT_CONST, PC_LUMINANCE + i, XXXX), SRC(RT_CONST, PC_LUMINANCE + i, YYYY));
				ins(&c, OP_MUL, 3, DST(RT_TEMP, t, M_XYZ), TEMP(t), SRC(RT_TEMP, PR_SCRATCH, XXXX));
			}
			break;
		case 9:                                                                               /* looked up at (previous dot product, this one) */
			stage_dot(&c, k, i);
			ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_WORK, M_ALL), SRC(RT_TEMP, PR_DOT, i == 3 ? SWZ(2, 3, 3, 3) : i == 2 ? SWZ(1, 2, 2, 2) : SWZ(0, 1, 1, 1)));
			if (k->texel_addressed[i]) ins(&c, OP_MUL, 3, DST(RT_TEMP, PR_WORK, M_XYZ), TEMP(PR_WORK), CONSTANT(PC_TEXEL + i));   /* a texel-addressed texture (the camouflage's copy of the screen): the two dot products are texels */
			ins(&c, OP_TEX, 3, d, TEMP(PR_WORK), SRC(RT_SAMPLER, i, XYZW));
			break;
		case 0xb:                                                                             /* a cube map looked up along the three dot products */
			stage_dot(&c, k, i);
			if (i == 2 && ((k->texture_modes >> 15) & 31) >= 9) stage_dot(&c, k, 3);
			ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_WORK, M_ALL), SRC(RT_TEMP, PR_DOT, SWZ(1, 2, 3, 3)));
			ins(&c, OP_TEX, 3, d, TEMP(PR_WORK), SRC(RT_SAMPLER, i, XYZW));
			break;
		case 0xc: case 0x12:                                                                  /* a cube map looked up along the reflection of the eye about them */
			stage_dot(&c, k, i);
			ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_WORK, M_ALL), SRC(RT_TEMP, PR_DOT, SWZ(1, 2, 3, 3)));
			if (mode == 0xc)
			{
				ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_WORK + 1, M_X), SRC(RT_INPUT, 3, WWWW));
				ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_WORK + 1, M_Y), SRC(RT_INPUT, 4, WWWW));
				ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_WORK + 1, M_Z | M_W), SRC(RT_INPUT, 5, WWWW));
			}
			else ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_WORK + 1, M_ALL), SRC(RT_CONST, PC_NUMBERS, SWZ(0, 0, 1, 1)));
			ins(&c, OP_DP3, 3, DST(RT_TEMP, PR_WORK + 2, M_X), TEMP(PR_WORK), TEMP(PR_WORK + 1));
			ins(&c, OP_DP3, 3, DST(RT_TEMP, PR_WORK + 2, M_Y), TEMP(PR_WORK), TEMP(PR_WORK));
			ins(&c, OP_RCP, 2, DST(RT_TEMP, PR_WORK + 2, M_Y), SRC(RT_TEMP, PR_WORK + 2, YYYY));
			ins(&c, OP_MUL, 3, DST(RT_TEMP, PR_WORK + 2, M_X), SRC(RT_TEMP, PR_WORK + 2, XXXX), SRC(RT_TEMP, PR_WORK + 2, YYYY));
			ins(&c, OP_ADD, 3, DST(RT_TEMP, PR_WORK + 2, M_X), SRC(RT_TEMP, PR_WORK + 2, XXXX), SRC(RT_TEMP, PR_WORK + 2, XXXX));
			ins(&c, OP_MAD, 4, DST(RT_TEMP, PR_SCRATCH, M_ALL), TEMP(PR_WORK), SRC(RT_TEMP, PR_WORK + 2, XXXX), TEMP(PR_WORK + 1) | NEGATE);
			ins(&c, OP_TEX, 3, d, TEMP(PR_SCRATCH), SRC(RT_SAMPLER, i, XYZW));
			break;
		case 0xd: case 0xe:                                                                   /* a volume or cube map looked up at the three dot products */
			stage_dot(&c, k, i);
			ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_WORK, M_ALL), SRC(RT_TEMP, PR_DOT, SWZ(1, 2, 3, 3)));
			ins(&c, OP_TEX, 3, d, TEMP(PR_WORK), SRC(RT_SAMPLER, i, XYZW));
			break;
		case 0xf: case 0x10:                                                                  /* looked up at two channels of an earlier texture */
			ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_WORK, M_ALL), SRC(RT_TEMP, PR_TEXTURE + input, mode == 0xf ? SWZ(3, 0, 0, 0) : SWZ(1, 2, 2, 2)));
			ins(&c, OP_TEX, 3, d, TEMP(PR_WORK), SRC(RT_SAMPLER, i, XYZW));
			break;
		case 0x11:                                                                            /* only the dot product, for a later stage */
			stage_dot(&c, k, i);
			ins(&c, OP_MOV, 2, d, SRC(RT_CONST, PC_NUMBERS, XXXX));
			break;
		default:
			if (i && mode >= 9) stage_dot(&c, k, i);
			if (note_once(seen_modes, 24, mode)) note("texture mode %u of the console's pixel pipeline is not drawn yet; that texture reads as black", mode);
			ins(&c, OP_MOV, 2, d, SRC(RT_CONST, PC_NUMBERS, XXXX));
			break;
		}
		if (k->alpha_kill[i] && mode)
		{
			ins(&c, OP_ADD, 3, scratch, SRC(RT_TEMP, t, WWWW), SRC(RT_CONST, PC_MORE, YYYY) | NEGATE);
			put(&c, OP_TEXKILL | (1u << 24)); put(&c, DST(RT_TEMP, PR_SCRATCH, M_ALL));
		}
	}
	if (!k->combiners)
	{
		/* no pixel shader set: the first texture times the colour, or the colour alone */
		if (k->kind[0]) ins(&c, OP_MUL, 3, DST(RT_COLOROUT, 0, M_ALL), TEMP(PR_TEXTURE), TEMP(PR_COLOR));
		else ins(&c, OP_MOV, 2, DST(RT_COLOROUT, 0, M_ALL), TEMP(PR_COLOR));
	}
	else
	{
		ins(&c, OP_MOV, 2, DST(RT_TEMP, 0, M_W), SRC(RT_TEMP, PR_TEXTURE, WWWW));
		if (count > 8) count = 8;
		for (i = 0; i < count; i++)
		{
			/* both halves read the registers as they were before the stage; rgb goes through r13-r15, alpha through their alpha */
			combiner_half(&c, k, i, 0);
			combiner_half(&c, k, i, 1);
			combiner_write(&c, k, i, 0);
			combiner_write(&c, k, i, 1);
		}
		if (!k->final_abcd && !k->final_efg) ins(&c, OP_MOV, 2, DST(RT_COLOROUT, 0, M_ALL) | SATURATE, TEMP(0));
		else
		{
			unsigned settings = k->final_efg & 255;
			combiner_input(&c, PR_A, M_XYZ, (k->final_efg >> 24) & 255, 0, 1, 0);
			combiner_input(&c, PR_A + 1, M_XYZ, (k->final_efg >> 16) & 255, 0, 1, 0);
			ins(&c, OP_MUL, 3, DST(RT_TEMP, PR_EF, M_XYZ), TEMP(PR_A), TEMP(PR_A + 1));
			ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_EF, M_W), SRC(RT_CONST, PC_NUMBERS, XXXX));
			if (settings & 0x40) ins(&c, OP_ADD, 3, DST(RT_TEMP, PR_A, M_XYZ), SRC(RT_CONST, PC_NUMBERS, YYYY), TEMP(PR_COLOR + 1) | NEGATE);
			else ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_A, M_XYZ), TEMP(PR_COLOR + 1));
			if (settings & 0x20) ins(&c, OP_ADD, 3, DST(RT_TEMP, PR_A + 1, M_XYZ), SRC(RT_CONST, PC_NUMBERS, YYYY), TEMP(0) | NEGATE);
			else ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_A + 1, M_XYZ), TEMP(0));
			ins(&c, OP_ADD, 3, DST(RT_TEMP, PR_V1R0, M_XYZ) | (settings & 0x80 ? SATURATE : 0), TEMP(PR_A), TEMP(PR_A + 1));
			ins(&c, OP_MOV, 2, DST(RT_TEMP, PR_V1R0, M_W), SRC(RT_CONST, PC_NUMBERS, XXXX));
			for (i = 0; i < 4; i++) combiner_input(&c, PR_A + i, M_XYZ, (k->final_abcd >> (24 - 8 * i)) & 255, 0, 1, 0);
			combiner_input(&c, PR_SUM, M_W, (k->final_efg >> 8) & 255, 0, 1, 1);
			ins(&c, OP_LRP, 4, DST(RT_TEMP, PR_SUM, M_XYZ), TEMP(PR_A), TEMP(PR_A + 1), TEMP(PR_A + 2));
			ins(&c, OP_ADD, 3, DST(RT_TEMP, PR_SUM, M_XYZ), TEMP(PR_SUM), TEMP(PR_A + 3));
			ins(&c, OP_MOV, 2, DST(RT_COLOROUT, 0, M_ALL) | SATURATE, TEMP(PR_SUM));
		}
	}
	if (k->depth & 3)
	{
		unsigned d = DST(RT_TEMP, PR_DEPTH, M_X), self = SRC(RT_TEMP, PR_DEPTH, XXXX);
		if ((k->depth & 3) == 1) ins(&c, OP_MOV, 2, d, SRC(RT_INPUT, 7, ZZZZ));                                   /* w, as a part of the depth buffer's range (the vertex shader's ending) */
		else
		{
			ins(&c, OP_RCP, 2, DST(RT_TEMP, PR_DEPTH, M_Y), SRC(RT_INPUT, 7, YYYY));                                /* (z * w) / w: z as it runs across the screen */
			ins(&c, OP_MUL, 3, d, SRC(RT_INPUT, 7, XXXX), SRC(RT_TEMP, PR_DEPTH, YYYY));
			ins(&c, OP_MUL, 3, d, self, SRC(RT_CONST, PC_DEPTH, XXXX));
		}
		if (k->depth & 4)
		{
			ins(&c, OP_DSX, 2, DST(RT_TEMP, PR_DEPTH + 1, M_X), self);
			ins(&c, OP_DSY, 2, DST(RT_TEMP, PR_DEPTH + 1, M_Y), self);
			ins(&c, OP_ABS, 2, DST(RT_TEMP, PR_DEPTH + 1, M_X | M_Y), SRC(RT_TEMP, PR_DEPTH + 1, SWZ(0, 1, 1, 1)));
			ins(&c, OP_MAX, 3, DST(RT_TEMP, PR_DEPTH + 1, M_X), SRC(RT_TEMP, PR_DEPTH + 1, XXXX), SRC(RT_TEMP, PR_DEPTH + 1, YYYY));
			ins(&c, OP_MAD, 4, d, SRC(RT_TEMP, PR_DEPTH + 1, XXXX), SRC(RT_CONST, PC_DEPTH + 1, XXXX), self);
			ins(&c, OP_ADD, 3, d, self, SRC(RT_CONST, PC_DEPTH, WWWW));
		}
		ins(&c, OP_MAX, 3, d, self, SRC(RT_CONST, PC_DEPTH, YYYY));
		ins(&c, OP_MIN, 3, d, self, SRC(RT_CONST, PC_DEPTH, ZZZZ));
		ins(&c, OP_MOV, 2, DST(RT_DEPTHOUT, 0, M_ALL), self);
	}
	put(&c, 0x0000ffff);
	g_shader_problems += check_shader(c.t, c.n, "the shader for combiner setting", hash);
	{ double t0 = hx_now(); hr = IDirect3DDevice9_CreatePixelShader(g_device, (const DWORD *)c.t, &p->shader); g_shader_create_ms += hx_now() - t0; }
	if (SUCCEEDED(hr)) shader_record('P', k, sizeof(*k));
	g_shaders_made++; if (FAILED(hr)) g_shaders_refused++;
	if (dump_wanted(hash)) { dump_words("the console's combiner setting", (const unsigned *)k, sizeof(*k) / 4); dump_words("the shader made from it", c.t, c.n); }
	if (FAILED(hr) && k->depth)
	{
		/* Direct3D 9 here will not take a shader that writes the depth. Then no draw gets one: the depth goes back to what the
		   stage 8 build made (the program's z, cut off at the depth buffer's range: no sky, and distant things less exact). */
		pixel_key plain = *k;
		plain.depth = 0;
		note("combiner setting %08x was refused by Direct3D 9 (%08lx) with the depth written; from here on the depth is made the way the stage 8 build made it (H2N_GFXDEPTH=0)", hash, (unsigned long)hr);
		dump_words("the shader that was refused", c.t, c.n); probe_refused(c.t, c.n, "the shader for combiner setting", hash);
		free(c.t);
		g_depth_mode = 0;
		p->shader = pixel_shader_for(&plain)->shader;
		return p;
	}
	if (FAILED(hr))
	{
		p->shader = NULL;
		note("combiner setting %08x (%u stages) was not accepted by Direct3D 9 (%08lx); what uses it is not drawn", hash, count, (unsigned long)hr);
		dump_words("the console's setting", (const unsigned *)k, sizeof(*k) / 4);
		dump_words("the shader made from it", c.t, c.n);
		probe_refused(c.t, c.n, "the shader for combiner setting", hash);
	}
	else if (g_trace) h2n_log("       combiner setting %08x: %u stages, texture modes %05x, final %08x %08x -> %u words of shader\n", hash, count, k->texture_modes, k->final_abcd, k->final_efg, c.n);
	free(c.t);
	return p;
}

/* ================================================================ shader warm-up ==== */
/* Making a shader costs a few milliseconds (our translation, then Direct3D 9 and the driver), and a map start or a new
 * effect wants dozens at once: 20-150 ms hitches. Every shader's key (a vertex program's words, a combiner setting) is
 * written to .\h2classic\shaders.bin as it is first made; at the next start the keys are read back and their shaders
 * made ahead of need, a few milliseconds a frame from the first frames on (H2N_SHADERWARM_MS, default 4), so the game
 * finds them made. A shader wanted before the warm-up reaches it is made then, as before. A shader is the same pure
 * function of its key, so the file holds no shader code and stays valid across builds (it is started again when the
 * key's layout changes). H2N_SHADERCACHE=0 = neither read nor written. */
#define SHADER_FILE ".\\h2classic\\shaders.bin"
typedef struct shader_file_head { char magic[8]; unsigned version, pixel_key_bytes, program_rows; } shader_file_head;
static FILE *g_sc_file;                       /* appended to as shaders are made */
static unsigned char *g_sc_data;              /* the records read at start, replayed by shader_warm_step */
static unsigned g_sc_size, g_sc_at, g_sc_records, g_sc_made, g_sc_frames;
static unsigned *g_sc_set, g_sc_set_mask, g_sc_set_count;   /* keys already in the file (hashes; 0 = empty) */
static int g_sc_state;                        /* 0 not opened, 1 open, -1 off */
static int g_sc_warming;
static double g_sc_ms, g_sc_create0;
static unsigned shader_key_hash(char kind, const void *key, unsigned bytes)
{
	unsigned h = hash_words(key, bytes, 2166136261u ^ (unsigned)(unsigned char)kind);
	return h ? h : 1;
}
static int shader_set_add(unsigned h)          /* 1 = added, 0 = there already */
{
	unsigned i;
	if (!g_sc_set || g_sc_set_count * 2 >= g_sc_set_mask)
	{
		unsigned old_mask = g_sc_set_mask, *old = g_sc_set, j, mask = old ? old_mask * 2 + 1 : 4095;
		unsigned *set = (unsigned *)calloc((size_t)mask + 1, sizeof(unsigned));
		if (!set) return 1;
		g_sc_set = set; g_sc_set_mask = mask; g_sc_set_count = 0;
		if (old) { for (j = 0; j <= old_mask; j++) if (old[j]) shader_set_add(old[j]); free(old); }
	}
	for (i = h & g_sc_set_mask; g_sc_set[i]; i = (i + 1) & g_sc_set_mask) if (g_sc_set[i] == h) return 0;
	g_sc_set[i] = h; g_sc_set_count++;
	return 1;
}
static void shader_cache_open(void)
{
	shader_file_head want, head;
	FILE *f;
	long n;
	int fresh = 1;
	if (g_sc_state) return;
	g_sc_state = -1;
	if (!h2n_env_int("H2N_SHADERCACHE", 1)) { note("shader warm-up: off (H2N_SHADERCACHE=0)"); return; }
	memset(&want, 0, sizeof(want));
	memcpy(want.magic, "H2SHADER", 8); want.version = 1; want.pixel_key_bytes = sizeof(pixel_key); want.program_rows = 136;
	if ((f = h2n_real_fopen(SHADER_FILE, "rb")) != NULL)
	{
		fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
		if (n >= (long)sizeof(head) && n < 64L * 1024 * 1024 && fread(&head, sizeof(head), 1, f) == 1 && !memcmp(&head, &want, sizeof(want)))
		{
			unsigned size = (unsigned)(n - (long)sizeof(head)), at = 0;
			g_sc_data = (unsigned char *)malloc(size ? size : 1);
			if (g_sc_data && fread(g_sc_data, 1, size, f) == size)
			{
				/* the whole records (a run cut short may leave half of one at the end: dropped, and the file cut there) */
				while (at + 8 <= size)
				{
					unsigned kind, bytes;
					memcpy(&kind, g_sc_data + at, 4); memcpy(&bytes, g_sc_data + at + 4, 4);
					if (!((kind == 'V' && bytes && bytes % 16 == 0 && bytes <= 136 * 16) || (kind == 'P' && bytes == sizeof(pixel_key))) || at + 8 + bytes > size) break;
					shader_set_add(shader_key_hash((char)kind, g_sc_data + at + 8, bytes));
					g_sc_records++;
					at += 8 + bytes;
				}
				g_sc_size = at;
				fresh = 0;
			}
			else { free(g_sc_data); g_sc_data = NULL; }
		}
		fclose(f);
	}
	if (fresh)
	{
		if ((f = h2n_real_fopen(SHADER_FILE, "wb")) != NULL) { fwrite(&want, sizeof(want), 1, f); fclose(f); }
		note("shader warm-up: no usable %s - shaders are written to it as they are made, and made ahead at the next start", SHADER_FILE);
	}
	else
	{
		/* rewrite only if a half record was dropped; otherwise just append */
		if ((f = h2n_real_fopen(SHADER_FILE, "rb+")) != NULL)
		{
			fseek(f, 0, SEEK_END);
			if (ftell(f) != (long)(sizeof(want) + g_sc_size))
			{
				fclose(f);
				if ((f = h2n_real_fopen(SHADER_FILE, "wb")) != NULL) { fwrite(&want, sizeof(want), 1, f); fwrite(g_sc_data, 1, g_sc_size, f); }
			}
			if (f) fclose(f);
		}
		note("shader warm-up: %u shaders known from %s - made ahead over the first frames", g_sc_records, SHADER_FILE);
	}
	g_sc_file = h2n_real_fopen(SHADER_FILE, "ab");
	g_sc_state = 1;
}
static void shader_record(char kind, const void *key, unsigned bytes)
{
	unsigned k = (unsigned)(unsigned char)kind;
	if (g_sc_warming) return;
	if (!g_sc_state) shader_cache_open();
	if (g_sc_state != 1 || !g_sc_file) return;
	if (!shader_set_add(shader_key_hash(kind, key, bytes))) return;
	if (g_sc_set_count > 50000) return;           /* (a runaway: stop growing the file) */
	fwrite(&k, 4, 1, g_sc_file); fwrite(&bytes, 4, 1, g_sc_file); fwrite(key, 1, bytes, g_sc_file);
	fflush(g_sc_file);
}
/* once a frame (gx_present): make the next shaders from the file, for up to H2N_SHADERWARM_MS */
static void shader_warm_step(void)
{
	static int budget = -1;
	double t0;
	if (!g_sc_state) shader_cache_open();
	if (!g_sc_data || g_sc_at >= g_sc_size || !g_device) return;
	if (budget < 0) { budget = h2n_env_int("H2N_SHADERWARM_MS", 4); if (budget < 1) budget = 1; g_sc_create0 = g_shader_create_ms; }
	t0 = hx_now();
	g_sc_warming = 1;
	while (g_sc_at < g_sc_size && hx_now() - t0 < (double)budget)
	{
		unsigned kind, bytes;
		const unsigned char *key;
		memcpy(&kind, g_sc_data + g_sc_at, 4); memcpy(&bytes, g_sc_data + g_sc_at + 4, 4);
		key = g_sc_data + g_sc_at + 8;
		g_sc_at += 8 + bytes;
		if (kind == 'V')
		{
			static unsigned program[136][4];
			memset(program, 0, sizeof(program));
			memcpy(program, key, bytes);
			vertex_shader_for((const unsigned (*)[4])program, 0);
		}
		else
		{
			pixel_key k;
			memcpy(&k, key, sizeof(k));
			pixel_shader_for(&k);
		}
		g_sc_made++;
	}
	g_sc_warming = 0;
	g_sc_ms += hx_now() - t0;
	g_sc_frames++;
	if (g_sc_at >= g_sc_size)
	{
		note("shader warm-up: %u shaders made ahead in %.0f ms over %u frames (Direct3D 9's part %.0f ms)", g_sc_made, g_sc_ms, g_sc_frames, g_shader_create_ms - g_sc_create0);
		free(g_sc_data); g_sc_data = NULL;
	}
}

/* ================================================================ textures ==== */
typedef struct texture_entry
{
	const unsigned char *memory;
	unsigned format, width, height, depth, levels, cube, volume, content, checked_frame, used_frame, bytes;
	unsigned quick;                     /* its fingerprint (quick_hash) when content was last made */
	unsigned ww;                        /* (ww) when its pages were made read-only, just before content was last made from them (0: not watched) */
	unsigned hires;                     /* the Direct3D texture is 4x the game's sheet; width and height stay the game's */
	unsigned no_hires;                  /* the sheet's pixels change every frame (a glyph ring / video): keep the game's size */
	unsigned confirmed;                 /* the same pixels were still there a frame later */
	unsigned change_streak;             /* how many near-consecutive frames the pixels have been rewritten */
	unsigned change_frame;              /* the last frame the pixels were seen to change */
	IDirect3DBaseTexture9 *texture;
	IDirect3DBaseTexture9 *staging;     /* 9Ex device (H2N_AA=dlss), where a format cannot be dynamic: filled here, then copied in */
	unsigned job, job_gen;              /* its streaming job (slot + 1; 0 none) and that slot's generation then */
} texture_entry;
static void texture_drop(IDirect3DBaseTexture9 **texture, IDirect3DBaseTexture9 **staging)
{
	if (*texture) IDirect3DBaseTexture9_Release(*texture);
	if (*staging) IDirect3DBaseTexture9_Release(*staging);
	*texture = *staging = NULL;
}
#define TEXTURE_SLOTS 16384
static texture_entry g_textures[TEXTURE_SLOTS];
static unsigned g_texture_count, g_texture_uploads, g_texture_sweeps, g_texture_limit, g_texture_sweep_wanted;

/* The table is keyed by where the game keeps a texture, and a slot once taken stayed taken: after enough levels (s9e:
 * three in a row, 12 minutes) all 3,072 slots allowed were in use, new textures got none and were drawn black. When the
 * table holds 3,072 textures (the most s9e ever had alive, so no more memory than before; H2N_GFXTEXLIMIT for tests)
 * fills up, at the end of that frame the entries not used for ten seconds of frames give their Direct3D 9 texture back
 * (and if that is not enough, the least recently used, down to half the limit) and the rest are placed afresh. A texture the game uses again is simply unpacked again. */
static int texture_older(const void *x, const void *y)
{
	const texture_entry *a = (const texture_entry *)x, *b = (const texture_entry *)y;
	return (int)(g_frame - b->used_frame) - (int)(g_frame - a->used_frame);       /* most recently used first */
}
static void texture_sweep(void)
{
	static texture_entry kept[TEXTURE_SLOTS];
	unsigned n = 0, released = 0, i;
	for (i = 0; i < TEXTURE_SLOTS; i++)
	{
		texture_entry *e = &g_textures[i];
		if (!e->memory) continue;
		if (e->texture && g_frame - e->used_frame < 600) kept[n++] = *e;
		else if (e->texture) { texture_drop(&e->texture, &e->staging); released++; }
	}
	/* still more than three quarters of the limit: keep the most recently used half, so that sweeps stay rare */
	if (n > g_texture_limit * 3 / 4)
	{
		qsort(kept, n, sizeof(kept[0]), texture_older);
		while (n > g_texture_limit / 2) { n--; texture_drop(&kept[n].texture, &kept[n].staging); released++; }   /* s9s: the macro names its argument twice (n went down by two a call, and half the textures were never released) */
	}
	memset(g_textures, 0, sizeof(g_textures));
	for (i = 0; i < n; i++)
	{
		unsigned slot = (unsigned)(((size_t)kept[i].memory >> 4) * 2654435761u) % TEXTURE_SLOTS;
		while (g_textures[slot].memory) slot = (slot + 1) % TEXTURE_SLOTS;
		g_textures[slot] = kept[i];
	}
	g_texture_count = n;
	if (g_texture_sweeps++ < 20) note("the texture table was full: %u textures let go (not used lately first), %u kept", released, n);
}

typedef struct target_entry
{
	const unsigned char *memory;
	unsigned width, height, depth, real_width, real_height;      /* width, height: the game's; real: ours (times the render scale) */
	float sx, sy;                                          /* (s11a) the factors it was made with: the render scale's, or a shadow map's */
	unsigned char shadow;                                  /* (s11a) made as a light's shadow map (Shadow Quality) */
	IDirect3DTexture9 *texture; IDirect3DSurface9 *surface;
	/* a depth buffer the game also reads as a picture (see "reading the depth buffer"): the copy it reads, whether the copy is behind, the stencil values that can be in the buffer */
	IDirect3DTexture9 *copy; IDirect3DSurface9 *copy_surface;
	unsigned char stale, stencil_any, stencil_values[256];
	unsigned stencil_count;
	unsigned stamp;                                        /* (s10g) when it was last drawn into or cleared: g_target_stamp then */
} target_entry;
#define TARGET_SLOTS 64
static target_entry g_targets[TARGET_SLOTS];
static unsigned g_target_stamp, g_frame_stamp, g_targets_made;   /* (s10g) uses so far; g_target_stamp when this frame began; surfaces made */
static target_entry *g_scene_color, *g_scene_depth;   /* (declared again with the anti-aliasing below: what the view's 3D was drawn into) */
static target_entry *g_color_target, *g_depth_target;      /* what the last draw or clear went into, and the depth buffer it used */

static unsigned format_bytes(unsigned f)       /* bytes per texel; 0 for the block-compressed formats and the ones not handled */
{
	switch (f)
	{
	case 0x00: case 0x01: case 0x0b: case 0x13: case 0x19: case 0x1b: case 0x1f: return 1;
	case 0x02: case 0x03: case 0x04: case 0x05: case 0x10: case 0x11: case 0x1a: case 0x1c: case 0x1d: case 0x20: case 0x16: case 0x17: case 0x27: case 0x28: case 0x29: return 2;
	case 0x06: case 0x07: case 0x12: case 0x1e: case 0x3a: case 0x3b: case 0x3c: case 0x3f: case 0x40: case 0x41: case 0x33: return 4;
	}
	return 0;
}
static D3DFORMAT format_compressed(unsigned f) { return f == 0x0c ? D3DFMT_DXT1 : f == 0x0e ? D3DFMT_DXT3 : f == 0x0f ? D3DFMT_DXT5 : D3DFMT_UNKNOWN; }

static unsigned texel_color(const unsigned char *p, unsigned f, const unsigned *palette)
{
	unsigned v, a, r, g, b;
	switch (f)
	{
	case 0x00: case 0x13: return 0xff000000u | p[0] * 0x010101u;                              /* luminance */
	case 0x01: case 0x1b: return p[0] * 0x01010101u;                                          /* alpha = luminance */
	case 0x19: case 0x1f: return ((unsigned)p[0] << 24) | 0xffffffu;                          /* alpha */
	case 0x0b: return palette ? palette[p[0]] : 0xff000000u | p[0] * 0x010101u;
	case 0x1a: case 0x20: return ((unsigned)p[1] << 24) | p[0] * 0x010101u;                   /* alpha, luminance */
	case 0x02: case 0x10: v = p[0] | (p[1] << 8); a = v & 0x8000 ? 255 : 0; goto five_five_five;
	case 0x03: case 0x1c: v = p[0] | (p[1] << 8); a = 255;
	five_five_five:
		r = (v >> 10) & 31; g = (v >> 5) & 31; b = v & 31;
		return (a << 24) | (((r << 3) | (r >> 2)) << 16) | (((g << 3) | (g >> 2)) << 8) | ((b << 3) | (b >> 2));
	case 0x04: case 0x1d: v = p[0] | (p[1] << 8); return (((v >> 12) & 15) * 17u << 24) | (((v >> 8) & 15) * 17u << 16) | (((v >> 4) & 15) * 17u << 8) | ((v & 15) * 17u);
	case 0x05: case 0x11:
		v = p[0] | (p[1] << 8); r = (v >> 11) & 31; g = (v >> 5) & 63; b = v & 31;
		return 0xff000000u | (((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8) | ((b << 3) | (b >> 2));
	case 0x06: case 0x12: memcpy(&v, p, 4); return v;
	case 0x07: case 0x1e: memcpy(&v, p, 4); return v | 0xff000000u;
	case 0x3a: case 0x3f: memcpy(&v, p, 4); return (v & 0xff00ff00u) | ((v >> 16) & 255) | ((v & 255) << 16);
	case 0x3b: case 0x40: memcpy(&v, p, 4); return ((v & 255) << 24) | (((v >> 8) & 255) << 16) | (((v >> 16) & 255) << 8) | (v >> 24);
	case 0x3c: case 0x41: memcpy(&v, p, 4); return ((v & 255) << 24) | (v >> 8);
	case 0x28: return 0xff000000u | ((unsigned)(unsigned char)(p[1] + 128) << 8) | (unsigned char)(p[0] + 128) | 0x800000;    /* signed pair, stored biased: U in blue, V in green */
	case 0x16: case 0x17: case 0x29: return 0xff000000u | ((unsigned)p[1] << 16) | ((unsigned)p[0] << 8) | p[0];
	}
	return 0xffff00ffu;
}
static void swizzle_masks(unsigned width, unsigned height, unsigned depth, unsigned *mx, unsigned *my, unsigned *mz)
{
	unsigned x = 0, y = 0, z = 0, bit = 1, mask_bit = 1;
	int done;
	do
	{
		done = 1;
		if (bit < width) { x |= mask_bit; mask_bit <<= 1; done = 0; }
		if (bit < height) { y |= mask_bit; mask_bit <<= 1; done = 0; }
		if (bit < depth) { z |= mask_bit; mask_bit <<= 1; done = 0; }
		bit <<= 1;
	} while (!done);
	*mx = x; *my = y; *mz = z;
}
/* one level (one slice of it) into 32-bit colours */
static void unpack_level(unsigned *out, unsigned out_pitch, const unsigned char *source, const gx_texture *t, unsigned width, unsigned height, unsigned depth, unsigned slice, unsigned level)
{
	unsigned bytes = format_bytes(t->format), x, y;
	if (t->linear)
	{
		unsigned pitch = level == 0 && t->pitch ? t->pitch : width * bytes;
		for (y = 0; y < height; y++)
			for (x = 0; x < width; x++)
				((unsigned *)((unsigned char *)out + y * out_pitch))[x] = texel_color(source + y * pitch + x * bytes, t->format, t->palette);
	}
	else
	{
		unsigned mx, my, mz, ox, oy, oz = 0, i;
		swizzle_masks(width, height, depth, &mx, &my, &mz);
		for (i = 0; i < slice; i++) oz = (oz - mz) & mz;
		for (y = 0, oy = 0; y < height; y++, oy = (oy - my) & my)
			for (x = 0, ox = 0; x < width; x++, ox = (ox - mx) & mx)
				((unsigned *)((unsigned char *)out + y * out_pitch))[x] = texel_color(source + (ox | oy | oz) * bytes, t->format, t->palette);
	}
}
static unsigned content_hash(const gx_texture *t)
{
	unsigned faces = t->cube ? 6 : 1, bytes = t->level_bytes[0], h = 2166136261u, f;
	for (f = 0; f < faces; f++)
	{
		const unsigned char *p = t->memory + f * t->face_bytes;
		if (bytes <= 8192) h = hash_words(p, bytes, h);
		else
		{
			unsigned step = (bytes - 64) / 96, i;
			for (i = 0; i < 96; i++) h = hash_words(p + i * step, 64, h);
			h = hash_words(p + bytes - 64, 64, h);
		}
	}
	if (t->palette) h = hash_words(t->palette, 1024, h);
	return h;
}
/* A texture's fingerprint: four 64-byte lines of level 0 (its start, a third, two thirds, its end), the last face's start
 * and the palette. content_hash reads 97 lines of every texture a draw uses, every frame - ~1.5 MB a frame and the
 * largest part of the render thread's own time that was left. texture_for now looks at this every frame and makes
 * content_hash (whose value is what the Hi-Res HUD's sheets are found by: unchanged) only when it differs, on every
 * 16th frame for each texture (staggered), and on every frame for the HUD's sheets and for what changed in the last 64
 * frames. content_hash is itself a sample: a change it would see is now seen within 16 frames at the latest, a new
 * texture written over an old one (all of it different) at once. H2N_TEXQUICK=0: content_hash every frame, as before. */
static unsigned quick_hash(const gx_texture *t)
{
	unsigned bytes = t->level_bytes[0], h = 0x811c9dc5u;
	const unsigned char *p = t->memory;
	if (bytes <= 256) h = hash_words(p, bytes, h);
	else
	{
		unsigned third = (bytes / 3) & ~63u;
		h = hash_words(p, 64, h); h = hash_words(p + third, 64, h); h = hash_words(p + 2 * third, 64, h); h = hash_words(p + bytes - 64, 64, h);
	}
	if (t->cube) h = hash_words(t->memory + 5 * t->face_bytes, bytes < 64 ? bytes : 64, h);
	if (t->palette) h = hash_words(t->palette, 1024, h);
	return h;
}
/* (ww) write watching (physmem.c): a texture whose pages the game has not written since content was made from them
 * needs no look at all - not even quick_hash. Its pages are made read-only just before content_hash reads them; e->ww
 * is then the moment to compare the pages' marks with. A texture any of whose pages stay writable (hot: written every
 * frame; or outside the physical memory) is not watched, and checked as before. H2N_WRITEWATCH=0: off. */
int h2n_ww_on(void);
int h2n_ww_clean(const void *p, unsigned bytes, unsigned gen);
unsigned h2n_ww_close(const void *p, unsigned bytes);
void h2n_ww_frame(void);
void h2n_ww_report(unsigned *faults, unsigned *closes, unsigned *reads);
static int g_ww = -1;
static unsigned g_ww_skipped_textures, g_ww_skipped_vc, g_ww_vc_dirty, g_ww_vc_unwatched, g_ww_vc_noentry;
static unsigned tex_span(const gx_texture *t)
{
	unsigned i, levels = t->levels ? t->levels : 1, span = 0;
	if (levels > 12) levels = 12;
	for (i = 0; i < levels; i++) if (t->level_offset[i] + t->level_bytes[i] > span) span = t->level_offset[i] + t->level_bytes[i];
	return t->cube ? 5 * t->face_bytes + span : span;
}
static int tex_clean(const gx_texture *t, unsigned gen)
{
	return gen && h2n_ww_clean(t->memory, tex_span(t), gen) && (!t->palette || h2n_ww_clean(t->palette, 1024, gen));
}
static unsigned tex_close(const gx_texture *t)       /* -> the e->ww to keep (0: not all of it could be watched) */
{
	unsigned gen;
	if (g_ww < 0) g_ww = h2n_ww_on();
	if (!g_ww || !t->memory) return 0;
	if (t->palette && !h2n_ww_close(t->palette, 1024)) return 0;
	gen = h2n_ww_close(t->memory, tex_span(t));
	return tex_clean(t, gen) ? gen : 0;
}
static void unpack_blocks(unsigned *out, unsigned out_pitch, const unsigned char *source, unsigned format, unsigned width, unsigned height);
static HRESULT make_texture(const gx_texture *t, unsigned levels, D3DFORMAT format, DWORD usage, D3DPOOL pool, IDirect3DBaseTexture9 **out)
{
	HRESULT hr;
	*out = NULL;
	if (t->cube) hr = IDirect3DDevice9_CreateCubeTexture(g_device, t->width, levels, usage, format, pool, (IDirect3DCubeTexture9 **)out, NULL);
	else if (t->volume) hr = IDirect3DDevice9_CreateVolumeTexture(g_device, t->width, t->height, t->depth, levels, usage, format, pool, (IDirect3DVolumeTexture9 **)out, NULL);
	else hr = IDirect3DDevice9_CreateTexture(g_device, t->width, t->height, levels, usage, format, pool, (IDirect3DTexture9 **)out, NULL);
	if (FAILED(hr)) *out = NULL;
	return hr;
}
/* (hitch) H2N_HITCH=<ms> (test builds): a frame longer than that gets its own line in the log - where its time went
 * (timing.c's parts of the frame, this file's parts of the draw) and the slow work it did (textures made and uploaded,
 * HUD sheets upgraded: their hi-res files read, or enlarged here). Off (0) by default; nothing is changed either way. */
typedef struct hx_ev { unsigned n; double ms, most; } hx_ev;
static hx_ev g_hx_upload, g_hx_create, g_hx_upgrade, g_hx_bin, g_hx_enlarge, g_hx_text;
static unsigned g_hx_big_w, g_hx_big_h, g_hx_big_redrawn, g_hx_shaders0, g_hx_targets, g_hx_glyphs, g_hx_text_full, g_hx_text_patched;
static double g_hx_big_ms, g_hx_tick;
static double hx_now(void)
{
	LARGE_INTEGER c;
	if (!g_hx_tick) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_hx_tick = 1000.0 / (double)f.QuadPart; }
	QueryPerformanceCounter(&c);
	return (double)c.QuadPart * g_hx_tick;
}
static void hx_add(hx_ev *e, double t0) { double ms = hx_now() - t0; e->n++; e->ms += ms; if (ms > e->most) e->most = ms; }
static void upload_body(texture_entry *e, const gx_texture *t)
;
static void tex_job_cancel(texture_entry *e);
static void upload(texture_entry *e, const gx_texture *t)
{ double hx0 = hx_now(); tex_job_cancel(e); upload_body(e, t); hx_add(&g_hx_upload, hx0); }
static void upload_range(IDirect3DBaseTexture9 *into, const gx_texture *t, unsigned first, unsigned end)
{
	unsigned faces = t->cube ? 6 : 1, face, level;
	D3DFORMAT compressed = format_compressed(t->format);
	int by_hand = compressed != D3DFMT_UNKNOWN && ((t->width | t->height) & 3);
	for (face = 0; face < faces; face++)
		for (level = first; level < end; level++)
		{
			unsigned width = t->width >> level, height = t->height >> level, depth = t->depth >> level;
			const unsigned char *source = t->memory + face * t->face_bytes + t->level_offset[level];
			D3DLOCKED_RECT lock;
			HRESULT hr;
			if (!width) width = 1;
			if (!height) height = 1;
			if (!depth) depth = 1;
			if (t->volume)
			{
				D3DLOCKED_BOX box;
				unsigned z;
				if (FAILED(IDirect3DVolumeTexture9_LockBox((IDirect3DVolumeTexture9 *)into, level, &box, NULL, 0))) continue;
				for (z = 0; z < depth; z++) unpack_level((unsigned *)((unsigned char *)box.pBits + z * box.SlicePitch), (unsigned)box.RowPitch, source, t, width, height, depth, z, level);
				IDirect3DVolumeTexture9_UnlockBox((IDirect3DVolumeTexture9 *)into, level);
				continue;
			}
			hr = t->cube ? IDirect3DCubeTexture9_LockRect((IDirect3DCubeTexture9 *)into, (D3DCUBEMAP_FACES)face, level, &lock, NULL, 0)
				: IDirect3DTexture9_LockRect((IDirect3DTexture9 *)into, level, &lock, NULL, 0);
			if (FAILED(hr)) continue;
			if (by_hand) unpack_blocks(lock.pBits, (unsigned)lock.Pitch, source, t->format, width, height);
			else if (compressed != D3DFMT_UNKNOWN)
			{
				unsigned block = t->format == 0x0c ? 8 : 16, across = (width + 3) / 4, down = (height + 3) / 4, y;
				for (y = 0; y < down; y++) memcpy((unsigned char *)lock.pBits + y * lock.Pitch, source + y * across * block, across * block);
			}
			else unpack_level(lock.pBits, (unsigned)lock.Pitch, source, t, width, height, 1, 0, level);
			if (t->cube) IDirect3DCubeTexture9_UnlockRect((IDirect3DCubeTexture9 *)into, (D3DCUBEMAP_FACES)face, level);
			else IDirect3DTexture9_UnlockRect((IDirect3DTexture9 *)into, level);
		}
}
static void upload_body(texture_entry *e, const gx_texture *t)
{
	g_texture_uploads++;
	upload_range(e->staging ? e->staging : e->texture, t, 0, e->levels);
	if (e->staging) IDirect3DDevice9_UpdateTexture(g_device, e->staging, e->texture);
}
/* block-compressed textures whose size is not a multiple of four (Direct3D 9 will not create those) are unpacked here */
static void unpack_blocks(unsigned *out, unsigned out_pitch, const unsigned char *source, unsigned format, unsigned width, unsigned height)
{
	unsigned across = (width + 3) / 4, down = (height + 3) / 4, bx, by, i, x, y, block = format == 0x0c ? 8 : 16;
	for (by = 0; by < down; by++)
		for (bx = 0; bx < across; bx++)
		{
			const unsigned char *b = source + (by * across + bx) * block, *cb = format == 0x0c ? b : b + 8;
			unsigned c0 = cb[0] | (cb[1] << 8), c1 = cb[2] | (cb[3] << 8), bits, colors[4], alpha[16], r[4], g[4], bl[4];
			memcpy(&bits, cb + 4, 4);
			r[0] = ((c0 >> 11) & 31) * 255 / 31; g[0] = ((c0 >> 5) & 63) * 255 / 63; bl[0] = (c0 & 31) * 255 / 31;
			r[1] = ((c1 >> 11) & 31) * 255 / 31; g[1] = ((c1 >> 5) & 63) * 255 / 63; bl[1] = (c1 & 31) * 255 / 31;
			if (c0 > c1 || format != 0x0c)
			{
				r[2] = (2 * r[0] + r[1]) / 3; g[2] = (2 * g[0] + g[1]) / 3; bl[2] = (2 * bl[0] + bl[1]) / 3;
				r[3] = (r[0] + 2 * r[1]) / 3; g[3] = (g[0] + 2 * g[1]) / 3; bl[3] = (bl[0] + 2 * bl[1]) / 3;
				for (i = 0; i < 4; i++) colors[i] = 0xff000000u | (r[i] << 16) | (g[i] << 8) | bl[i];
			}
			else
			{
				r[2] = (r[0] + r[1]) / 2; g[2] = (g[0] + g[1]) / 2; bl[2] = (bl[0] + bl[1]) / 2;
				for (i = 0; i < 3; i++) colors[i] = 0xff000000u | (r[i] << 16) | (g[i] << 8) | bl[i];
				colors[3] = 0;
			}
			for (i = 0; i < 16; i++) alpha[i] = 255;
			if (format == 0x0e) for (i = 0; i < 16; i++) alpha[i] = ((b[i / 2] >> (4 * (i & 1))) & 15) * 17;
			else if (format == 0x0f)
			{
				unsigned a[8], n;
				unsigned long long codes = 0;
				a[0] = b[0]; a[1] = b[1];
				for (n = 0; n < 6; n++) codes |= (unsigned long long)b[2 + n] << (8 * n);
				if (a[0] > a[1]) for (n = 1; n < 7; n++) a[n + 1] = ((7 - n) * a[0] + n * a[1]) / 7;
				else { for (n = 1; n < 5; n++) a[n + 1] = ((5 - n) * a[0] + n * a[1]) / 5; a[6] = 0; a[7] = 255; }
				for (i = 0; i < 16; i++) alpha[i] = a[(codes >> (3 * i)) & 7];
			}
			for (i = 0; i < 16; i++)
			{
				x = bx * 4 + (i & 3); y = by * 4 + (i >> 2);
				if (x < width && y < height)
				{
					unsigned color = colors[(bits >> (2 * i)) & 3];
					if (format != 0x0c) color = (color & 0xffffffu) | (alpha[i] << 24);
					((unsigned *)((unsigned char *)out + y * out_pitch))[x] = color;
				}
			}
		}
}

static void target_release(struct target_entry *e);
static IDirect3DTexture9 *depth_copy(struct target_entry *e);
/* (s10g) One piece of the console's memory can be drawn into at several sizes, and as a colour picture and as a depth
 * buffer, in one frame - your Metropolis capture: 0x82b1b000 is a 128x128 picture, then a light's 512x512 shadow map
 * (its depth), then a 160x120 picture. Each use has its own surface here, kept from frame to frame. (Until s10f one
 * memory had one surface, made again whenever the size or kind changed: in the shadow map's passes that was twice a
 * draw, 4096x4096 each at render scale 8 - about 95 ms a frame.) What reads the memory gets the one of the size it
 * reads, the last drawn into if there are several. */
static target_entry *target_find(const unsigned char *memory)       /* the one last drawn into */
{
	unsigned i;
	target_entry *best = NULL;
	if (!memory) return NULL;
	for (i = 0; i < TARGET_SLOTS; i++) if (g_targets[i].memory == memory && (!best || g_targets[i].stamp > best->stamp)) best = &g_targets[i];
	return best;
}
static target_entry *target_find_sized(const unsigned char *memory, unsigned width, unsigned height)
{
	unsigned i;
	target_entry *best = NULL;
	if (!memory) return NULL;
	for (i = 0; i < TARGET_SLOTS; i++)
		if (g_targets[i].memory == memory && g_targets[i].width == width && g_targets[i].height == height && (!best || g_targets[i].stamp > best->stamp)) best = &g_targets[i];
	return best ? best : target_find(memory);
}
static target_entry *target_find_depth(const unsigned char *memory, unsigned width, unsigned height)   /* (s10k) the depth surface drawn at that memory, that size first */
{
	unsigned i;
	target_entry *best = NULL, *any = NULL;
	if (!memory) return NULL;
	for (i = 0; i < TARGET_SLOTS; i++)
		if (g_targets[i].memory == memory && g_targets[i].depth && g_targets[i].texture)
		{
			if (g_targets[i].width == width && g_targets[i].height == height && (!best || g_targets[i].stamp > best->stamp)) best = &g_targets[i];
			if (!any || g_targets[i].stamp > any->stamp) any = &g_targets[i];
		}
	return best ? best : any;
}
static unsigned depth_format_bits(unsigned f)    /* (s10k) the console's depth buffer formats read as a shadow map: 24 or 16 bits (0: not one, or a float one) */
{
	switch (f)
	{
	case 0x2a: case 0x2e: return 24;               /* D24S8, LIN_D24S8 */
	case 0x2c: case 0x30: return 16;               /* D16, LIN_D16 */
	}
	return 0;
}

/* H2N_HUDHIRES: a HUD sheet, the motion tracker's, or a menu picture, drawn from four times as many texels.
 * The game's quads and texture coordinates stay as they are (PC_TEXEL still divides by the game's width and
 * height). The enlargement is Catmull-Rom of the unpacked sheet, so a sprite keeps its place on the sheet.
 * A sheet whose pixels change after they have settled — the glyph ring — is put back at the game's size and
 * left there. The first frame a sheet is seen it is drawn as the game uploaded it; the next frame, if those
 * pixels are still there and a HUD or menu picture is drawing, it is enlarged. */
static int g_hudhires = -1;
static int hudhires_on(void)
{
	if (g_hudhires < 0) g_hudhires = h2n_env_int("H2N_HUDHIRES", 0) ? 1 : 0;
	return g_hudhires;
}
static int hud_sheet(const gx_texture *t)
{
	if (!hudhires_on() || !rt_hud_drawing()) return 0;
	if (t->cube || t->volume || t->depth > 1) return 0;
	if (!t->width || !t->height || t->width > 512 || t->height > 512) return 0;
	if (!format_bytes(t->format) && format_compressed(t->format) == D3DFMT_UNKNOWN) return 0;
	return 1;
}
static int texture_create_body(texture_entry *e, const gx_texture *t, unsigned levels, unsigned scale)
;
static int texture_create(texture_entry *e, const gx_texture *t, unsigned levels, unsigned scale)
{ double hx0 = hx_now(); int r = texture_create_body(e, t, levels, scale); hx_add(&g_hx_create, hx0); return r; }
static int texture_create_body(texture_entry *e, const gx_texture *t, unsigned levels, unsigned scale)
{
	D3DFORMAT format;
	gx_texture sized;
	HRESULT hr;
	static int staging_test = -1;
	/* an enlarged sheet: the levels its caller asks for (HUD_MIPS = a chain down to the game's size, filled by
	   hud_store; 1 for meters) */
	unsigned gpu_levels = scale > 1 ? (levels ? levels : 1u) : levels;

	if (staging_test < 0) staging_test = h2n_env_int("H2N_GFXSTAGING", 0);
	format = scale == 1 && format_compressed(t->format) != D3DFMT_UNKNOWN && !((t->width | t->height) & 3)
		? format_compressed(t->format) : D3DFMT_A8R8G8B8;
	sized = *t;
	sized.width = t->width * scale;
	sized.height = t->height * scale;
	if (!sized.depth) sized.depth = 1;
	/* a 9Ex device (H2N_AA=dlss) has no managed pool: dynamic textures in the default pool, filled the same way; where a
	   format cannot be dynamic, a default-pool texture filled from a system-memory twin (UpdateTexture) */
	hr = g_ex && staging_test ? E_FAIL : make_texture(&sized, gpu_levels, format, g_ex ? D3DUSAGE_DYNAMIC : 0, g_ex ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED, &e->texture);
	if (FAILED(hr) && g_ex)
	{
		hr = make_texture(&sized, gpu_levels, format, 0, D3DPOOL_DEFAULT, &e->texture);
		if (SUCCEEDED(hr) && FAILED(hr = make_texture(&sized, gpu_levels, format, 0, D3DPOOL_SYSTEMMEM, &e->staging))) texture_drop(&e->texture, &e->staging);
		if (SUCCEEDED(hr) && scale == 1)
		{
			static unsigned told;
			if (told++ < 4) note("a %ux%ux%u texture (format %#x) cannot be dynamic here: it is filled through system memory", t->width, t->height, t->depth, t->format);
		}
	}
	if (FAILED(hr)) { e->texture = NULL; return 0; }
	return 1;
}
static void hud_weights(float t, float *weights)
{
	float square = t * t, cube = square * t;
	weights[0] = -0.5f * t + square - 0.5f * cube;
	weights[1] = 1.0f - 2.5f * square + 1.5f * cube;
	weights[2] = 0.5f * t + 2.0f * square - 1.5f * cube;
	weights[3] = -0.5f * square + 0.5f * cube;
}
/* four times as wide and tall. Input texel centres stay at half-texel points, so the sheet's alignment holds. */
static unsigned char *hud_enlarge_body(const unsigned char *bgra, unsigned width, unsigned height)
;
static unsigned char *hud_enlarge(const unsigned char *bgra, unsigned width, unsigned height)
{ double hx0 = hx_now(); unsigned char * r = hud_enlarge_body(bgra, width, height); hx_add(&g_hx_enlarge, hx0); return r; }
static unsigned char *hud_enlarge_body(const unsigned char *bgra, unsigned width, unsigned height)
{
	unsigned char *out;
	unsigned x, y, channel, i, hidden = 0;
	int packed;
	if (!bgra || !width || !height || width > 512 || height > 512) return NULL;
	out = (unsigned char *)malloc((size_t)width * height * 64);
	if (!out) return NULL;
	/* A sheet with real colour under zero alpha (on 2% or more of its texels) keeps data in its channels, not
	   art: an emblem packs two designs, one in red/green and one in blue/alpha, and a meter keeps its fill
	   order in colour. Its colour is enlarged plainly; weighting by alpha would wipe the red/green design
	   wherever the blue/alpha one is empty (emblems drawn in the wrong colours). */
	for (i = 0; i < width * height; i++)
		if (!bgra[i * 4 + 3] && (bgra[i * 4] | bgra[i * 4 + 1] | bgra[i * 4 + 2])) hidden++;
	packed = hidden * 50u >= width * height;
	/* The cubic is separable: first across (each source row -> 4x as wide, colour premultiplied by alpha unless packed),
	   then down. The same sums as the 4x4 taps per output texel, in about a third of the time. Empty texels are stored
	   black; weighting the colour by alpha keeps that black out of the edge (the alpha test would otherwise draw it as
	   a dark outline). The 4x positions repeat every 4 outputs, so there are only 4 weight sets. */
	{
		unsigned w4 = width * 4, h4 = height * 4;
		float *across = (float *)malloc((size_t)height * w4 * 4 * sizeof(float));
		float wt[4][4];
		int off[4];
		if (!across) { free(out); return NULL; }
		for (i = 0; i < 4; i++)
		{
			float s = (i + 0.5f) * 0.25f - 0.5f;
			int is = (int)s;
			if (s < (float)is) is--;
			off[i] = is;                               /* -1 for phases 0, 1; 0 for 2, 3 (relative to the output's source texel) */
			hud_weights(s - (float)is, wt[i]);
		}
		for (y = 0; y < height; y++)
		{
			const unsigned char *src = bgra + (size_t)y * width * 4;
			float *dst = across + (size_t)y * w4 * 4;
			for (x = 0; x < w4; x++)
			{
				const float *w = wt[x & 3];
				int base = (int)(x >> 2) + off[x & 3], k;
				float v0 = 0.0f, v1 = 0.0f, v2 = 0.0f, a = 0.0f;
				for (k = 0; k < 4; k++)
				{
					int px = base + k - 1;
					const unsigned char *texel;
					float m;
					if (px < 0) px = 0;
					if (px >= (int)width) px = (int)width - 1;
					texel = src + (unsigned)px * 4;
					m = packed ? w[k] : w[k] * texel[3];
					v0 += texel[0] * m; v1 += texel[1] * m; v2 += texel[2] * m; a += texel[3] * w[k];
				}
				dst[x * 4] = v0; dst[x * 4 + 1] = v1; dst[x * 4 + 2] = v2; dst[x * 4 + 3] = a;
			}
		}
		for (y = 0; y < h4; y++)
		{
			const float *w = wt[y & 3], *r[4];
			int base = (int)(y >> 2) + off[y & 3], k;
			unsigned char *o = out + (size_t)y * w4 * 4;
			for (k = 0; k < 4; k++)
			{
				int py = base + k - 1;
				if (py < 0) py = 0;
				if (py >= (int)height) py = (int)height - 1;
				r[k] = across + (size_t)py * w4 * 4;
			}
			for (x = 0; x < w4 * 4; x += 4)
			{
				float value[3], cover;
				cover = r[0][x + 3] * w[0] + r[1][x + 3] * w[1] + r[2][x + 3] * w[2] + r[3][x + 3] * w[3];
				for (channel = 0; channel < 3; channel++)
					value[channel] = r[0][x + channel] * w[0] + r[1][x + channel] * w[1] + r[2][x + channel] * w[2] + r[3][x + channel] * w[3];
				o[x + 3] = (unsigned char)(cover < 0.0f ? 0 : cover > 255.0f ? 255 : cover + 0.5f);
				for (channel = 0; channel < 3; channel++)
				{
					float colour = packed ? value[channel] : cover > 1.0f ? value[channel] / cover : 0.0f;
					o[x + channel] = (unsigned char)(colour < 0.0f ? 0 : colour > 255.0f ? 255 : colour + 0.5f);
				}
			}
		}
		free(across);
	}
	return out;
}
static int hud_rgba(const gx_texture *t, unsigned *dest)
{
	if (format_compressed(t->format) != D3DFMT_UNKNOWN)
		unpack_blocks(dest, t->width * 4, t->memory, t->format, t->width, t->height);
	else if (format_bytes(t->format))
		unpack_level(dest, t->width * 4, t->memory, t, t->width, t->height, 1, 0, 0);
	else
		return 0;
	return 1;
}
/* one mip level from the one above (BGRA, 2x2 box). A sheet with data in its channels (real colour under zero
   alpha, as hud_enlarge tests) averages every channel plainly; art averages colour weighted by alpha, so the black
   stored under empty texels does not darken the edges. */
static void hud_mip_down(const unsigned char *src, unsigned width, unsigned height, unsigned char *dst, int packed)
{
	unsigned x, y, w2 = width / 2, h2 = height / 2, c;
	for (y = 0; y < h2; y++)
		for (x = 0; x < w2; x++)
		{
			const unsigned char *p[4];
			unsigned char *o = dst + ((size_t)y * w2 + x) * 4;
			unsigned a = 0, k;
			p[0] = src + ((size_t)(2 * y) * width + 2 * x) * 4; p[1] = p[0] + 4;
			p[2] = p[0] + (size_t)width * 4;                 p[3] = p[2] + 4;
			for (k = 0; k < 4; k++) a += p[k][3];
			o[3] = (unsigned char)((a + 2) / 4);
			for (c = 0; c < 3; c++)
			{
				unsigned v = 0;
				if (packed || !a) { for (k = 0; k < 4; k++) v += p[k][c]; o[c] = packed ? (unsigned char)((v + 2) / 4) : 0; }
				else { for (k = 0; k < 4; k++) v += p[k][c] * p[k][3]; o[c] = (unsigned char)((v + a / 2) / a); }
			}
		}
}
static int hud_store(texture_entry *e, const unsigned char *pixels, unsigned width, unsigned height)
{
	IDirect3DBaseTexture9 *into = e->staging ? e->staging : e->texture;
	D3DLOCKED_RECT lock;
	unsigned y, row_bytes = width * 4, level, levels = IDirect3DBaseTexture9_GetLevelCount(into), i, hidden = 0;
	unsigned char *cur = NULL, *next;
	const unsigned char *from = pixels;
	int packed = 0;
	for (level = 0; level < levels; level++)
	{
		if (level)
		{
			if ((width | height) & 1 || width < 2 || height < 2) break;
			if (level == 1)            /* the test is made once, on the full-size sheet */
			{
				for (i = 0; i < width * height; i++)
					if (!pixels[i * 4 + 3] && (pixels[i * 4] | pixels[i * 4 + 1] | pixels[i * 4 + 2])) hidden++;
				packed = hidden * 50u >= width * height;
			}
			next = (unsigned char *)malloc((size_t)(width / 2) * (height / 2) * 4);
			if (!next) break;
			hud_mip_down(from, width, height, next, packed);
			free(cur);
			from = cur = next;
			width /= 2; height /= 2; row_bytes = width * 4;
		}
		if (FAILED(IDirect3DTexture9_LockRect((IDirect3DTexture9 *)into, level, &lock, NULL, 0))) { free(cur); return level > 0; }
		for (y = 0; y < height; y++)
			memcpy((unsigned char *)lock.pBits + (size_t)y * (unsigned)lock.Pitch, from + (size_t)y * row_bytes, row_bytes);
		IDirect3DTexture9_UnlockRect((IDirect3DTexture9 *)into, level);
	}
	free(cur);
	if (e->staging) IDirect3DDevice9_UpdateTexture(g_device, e->staging, e->texture);
	return 1;
}
/* A redrawn plate bound in place of the 4x enlargement. The game's decoded pixels (BGRA, the game's width and
   height) are hashed; a plate whose hash and size are in .\h2classic\hud_hires\manifest.txt is drawn from the
   named .bin (BGRA, four times as wide and tall) instead. The hash ignores the colour of fully clear texels, so a
   redraw matches whatever a different map stored under alpha 0. H2N_HUDDUMP writes each plate's hash (and a BMP)
   to .\h2classic\hud_dump, to learn the hashes of plates a redraw did not match. */
typedef struct hud_override { unsigned key, width, height; char *path; } hud_override;
static hud_override *g_hud_overrides;
static unsigned g_hud_override_count;
static int g_hud_overrides_loaded;
static unsigned hud_plate_key(const unsigned char *bgra, unsigned width, unsigned height)
{
	unsigned h = 2166136261u, i, n = width * height;
	for (i = 0; i < n; i++)
	{
		const unsigned char *p = bgra + i * 4;
		unsigned char a = p[3], b = a ? p[0] : 0, g = a ? p[1] : 0, r = a ? p[2] : 0;
		h = (h ^ b) * 16777619u; h = (h ^ g) * 16777619u; h = (h ^ r) * 16777619u; h = (h ^ a) * 16777619u;
	}
	return h;
}
static void hud_overrides_load(void)
{
	FILE *f;
	char line[512];
	unsigned n = 0;
	if (g_hud_overrides_loaded) return;
	g_hud_overrides_loaded = 1;
	f = h2n_real_fopen(".\\h2classic\\hud_hires\\manifest.txt", "rb");
	if (!f) return;
	while (fgets(line, sizeof(line), f)) if (line[0] && line[0] != '#' && line[0] != '\n' && line[0] != '\r') n++;
	rewind(f);
	g_hud_overrides = (hud_override *)calloc(n ? n : 1, sizeof(hud_override));
	if (!g_hud_overrides) { fclose(f); return; }
	while (fgets(line, sizeof(line), f))
	{
		unsigned key, w, h;
		char relp[400], full[512];
		size_t i;
		if (line[0] == '#' || line[0] == '\n' || line[0] == '\r' || !line[0]) continue;
		if (sscanf(line, "%x %u %u %399[^\r\n]", &key, &w, &h, relp) != 4) continue;
		for (i = 0; relp[i]; i++) if (relp[i] == '/') relp[i] = '\\';
		snprintf(full, sizeof(full), ".\\h2classic\\hud_hires\\%s", relp);
		g_hud_overrides[g_hud_override_count].key = key;
		g_hud_overrides[g_hud_override_count].width = w;
		g_hud_overrides[g_hud_override_count].height = h;
		g_hud_overrides[g_hud_override_count].path = _strdup(full);
		g_hud_override_count++;
	}
	fclose(f);
	note("HUD hi-res: %u redrawn plates from .\\h2classic\\hud_hires\\manifest.txt", g_hud_override_count);
}
static const hud_override *hud_override_find(unsigned key, unsigned width, unsigned height)
{
	unsigned i;
	hud_overrides_load();
	for (i = 0; i < g_hud_override_count; i++)
		if (g_hud_overrides[i].key == key && g_hud_overrides[i].width == width && g_hud_overrides[i].height == height)
			return &g_hud_overrides[i];
	return NULL;
}
static unsigned char *hud_override_pixels_body(const hud_override *o)
;
static unsigned char *hud_override_pixels(const hud_override *o)
{ double hx0 = hx_now(); unsigned char * r = hud_override_pixels_body(o); hx_add(&g_hx_bin, hx0); return r; }
static unsigned char *hud_override_pixels_body(const hud_override *o)
{
	FILE *f = o->path ? h2n_real_fopen(o->path, "rb") : NULL;
	size_t want = (size_t)o->width * 4 * (size_t)o->height * 4 * 4, got;
	unsigned char *buf;
	if (!f) return NULL;
	buf = (unsigned char *)malloc(want);
	if (!buf) { fclose(f); return NULL; }
	got = fread(buf, 1, want, f);
	fclose(f);
	if (got != want) { free(buf); return NULL; }
	return buf;
}
static int huddump_on(void) { static int on = -1; if (on < 0) on = h2n_env_int("H2N_HUDDUMP", 0) ? 1 : 0; return on; }
static void hud_dump(unsigned key, const unsigned char *bgra, unsigned width, unsigned height)
{
	static unsigned seen[8192], seen_n;
	char name[128];
	FILE *f;
	unsigned x, y, size = 54 + width * height * 4, i;
	for (i = 0; i < seen_n; i++) if (seen[i] == key) return;
	if (seen_n < 8192) seen[seen_n++] = key;
	_mkdir(".\\h2classic");
	_mkdir(".\\h2classic\\hud_dump");
	if ((f = h2n_real_fopen(".\\h2classic\\hud_dump\\seen.txt", "ab"))) { fprintf(f, "%08x %u %u\n", key, width, height); fclose(f); }
	snprintf(name, sizeof(name), ".\\h2classic\\hud_dump\\plate_%08x_%ux%u.bmp", key, width, height);
	if ((f = h2n_real_fopen(name, "wb")))
	{
		unsigned char header[54];
		memset(header, 0, sizeof(header));
		header[0] = 'B'; header[1] = 'M'; memcpy(header + 2, &size, 4); header[10] = 54; header[14] = 40;
		memcpy(header + 18, &width, 4); memcpy(header + 22, &height, 4); header[26] = 1; header[28] = 32;
		fwrite(header, 1, 54, f);
		for (y = height; y-- > 0;)
			for (x = 0; x < width; x++)
			{
				const unsigned char *p = bgra + (y * width + x) * 4;
				unsigned c = p[0] | (p[1] << 8) | (p[2] << 16) | 0xff000000u;
				fwrite(&c, 4, 1, f);
			}
		fclose(f);
	}
	/* raw BGRA (real alpha), top-down, width*height*4 bytes: the exact plate, for rebuilding hi-res overrides */
	snprintf(name, sizeof(name), ".\\h2classic\\hud_dump\\plate_%08x_%ux%u.bin", key, width, height);
	if ((f = h2n_real_fopen(name, "wb")))
	{
		fwrite(bgra, 1, (size_t)width * height * 4, f);
		fclose(f);
	}
}
/* Upgraded sheets remembered by their pixels. When the game rewrites a sheet (a bitmap streamed in again, often to
 * another place, or a sheet swapped between a few variants), it used to fall back to the game's size until it was
 * upgraded again - a frame or more, and while it kept changing, the whole time. Pixels that were upgraded before get
 * the same 4x texture back at once. Least recently used out first; at most HIRES_CACHE_BYTES (the game is 32-bit).
 * The letters' page is not kept (it has its own path, and its pixels rarely repeat). */
#define HIRES_CACHE 256
#define HIRES_CACHE_BYTES (64u << 20)
typedef struct hires_cached { unsigned content, format, width, height, used_frame, bytes; IDirect3DBaseTexture9 *texture; } hires_cached;
static hires_cached g_hc[HIRES_CACHE];
static unsigned g_hc_bytes, g_hc_hits;
static int text_is_font_page(const gx_texture *t);
static void hires_cache_clear(void)
{
	unsigned i;
	for (i = 0; i < HIRES_CACHE; i++)
		if (g_hc[i].texture) { IDirect3DBaseTexture9_Release(g_hc[i].texture); g_hc[i].texture = NULL; }
	g_hc_bytes = 0;
}
static IDirect3DBaseTexture9 *hires_cache_get(const gx_texture *t, unsigned content)
{
	unsigned i;
	for (i = 0; i < HIRES_CACHE; i++)
	{
		hires_cached *c = &g_hc[i];
		if (c->texture && c->content == content && c->format == t->format && c->width == t->width && c->height == t->height)
		{
			c->used_frame = g_frame;
			IDirect3DBaseTexture9_AddRef(c->texture);
			if (g_hc_hits++ < 20) note("HUD sheet %ux%u: pixels seen before, its 4x copy used again", t->width, t->height);
			return c->texture;
		}
	}
	return NULL;
}
static void hires_cache_put(const texture_entry *e, const gx_texture *t)
{
	unsigned i, bytes = t->width * t->height * 16 * 4 * 4 / 3, slot = HIRES_CACHE;   /* 4x level + its 2x, 1x mips */
	if (!e->texture || !e->hires || bytes > HIRES_CACHE_BYTES / 4 || text_is_font_page(t)) return;
	for (i = 0; i < HIRES_CACHE; i++)              /* the same pixels again: replace */
		if (g_hc[i].texture && g_hc[i].content == e->content && g_hc[i].format == t->format && g_hc[i].width == t->width && g_hc[i].height == t->height)
		{ IDirect3DBaseTexture9_Release(g_hc[i].texture); g_hc[i].texture = NULL; g_hc_bytes -= g_hc[i].bytes; }
	for (;;)
	{
		unsigned oldest = HIRES_CACHE, n = 0;
		slot = HIRES_CACHE;
		for (i = 0; i < HIRES_CACHE; i++)
		{
			if (!g_hc[i].texture) { if (slot == HIRES_CACHE) slot = i; continue; }
			n++;
			if (oldest == HIRES_CACHE || g_frame - g_hc[i].used_frame > g_frame - g_hc[oldest].used_frame) oldest = i;
		}
		if (slot != HIRES_CACHE && g_hc_bytes + bytes <= HIRES_CACHE_BYTES) break;
		if (oldest == HIRES_CACHE || !n) return;
		IDirect3DBaseTexture9_Release(g_hc[oldest].texture); g_hc[oldest].texture = NULL; g_hc_bytes -= g_hc[oldest].bytes;
	}
	g_hc[slot].content = e->content; g_hc[slot].format = t->format; g_hc[slot].width = t->width; g_hc[slot].height = t->height;
	g_hc[slot].used_frame = g_frame; g_hc[slot].bytes = bytes; g_hc[slot].texture = e->texture;
	IDirect3DBaseTexture9_AddRef(e->texture);
	g_hc_bytes += bytes;
}
/* An enlarged (4x) sheet gets its own mip chain down to the game's size (4x, 2x, 1x): it is usually drawn smaller
   than 4x, and one level read bilinearly would skip texels - thin edges stepping and shimmering (the motion sensor's
   ring). Not a meter: its colour is a fill-order ramp the shader compares with the ammo / charge level, and averaging
   it into smaller levels mixes neighbouring bullets' values, so the edges of empty bullets light up. */
#define HUD_MIPS 3u
static int hud_is_meter(const hud_override *o)
{
	return o && o->path && (strstr(o->path, "\\meters\\") || strstr(o->path, "score_meter"));
}
static IDirect3DTexture9 *hud_enlarge_gpu(const unsigned char *bgra, unsigned width, unsigned height);
static hx_ev g_hx_gpu;          /* (hitch) sheets enlarged on the GPU */
static int hud_upgrade_body(texture_entry *e, const gx_texture *t)
;
static int hud_upgrade(texture_entry *e, const gx_texture *t)
{ double hx0 = hx_now(); int r = hud_upgrade_body(e, t); hx_add(&g_hx_upgrade, hx0); { double ms = hx_now() - hx0; if (ms > g_hx_big_ms) { g_hx_big_ms = ms; g_hx_big_w = t->width; g_hx_big_h = t->height; g_hx_big_redrawn = (unsigned)e->hires; } } return r; }
static int hud_upgrade_body(texture_entry *e, const gx_texture *t)
{
	unsigned *src;
	unsigned char *big;
	const hud_override *ov;
	unsigned key;
	int redrawn = 0;
	IDirect3DBaseTexture9 *kept = e->texture, *kept_staging = e->staging;
	unsigned levels = e->levels;
	src = (unsigned *)malloc((size_t)t->width * t->height * 4);
	if (!src) return 0;
	if (!hud_rgba(t, src)) { free(src); return 0; }
	key = hud_plate_key((const unsigned char *)src, t->width, t->height);
	if (huddump_on()) hud_dump(key, (const unsigned char *)src, t->width, t->height);
	ov = hud_override_find(key, t->width, t->height);
	if (ov && (big = hud_override_pixels(ov)) != NULL) redrawn = 1;
	else
	{
		/* No redraw: enlarged on the GPU (well under a millisecond, any size) - the CPU's enlarge as the fallback */
		IDirect3DTexture9 *gpu;
		double g0 = hx_now();
		if ((gpu = hud_enlarge_gpu((const unsigned char *)src, t->width, t->height)) != NULL)
		{
			hx_add(&g_hx_gpu, g0);
			free(src);
			texture_drop(&kept, &kept_staging);
			e->texture = (IDirect3DBaseTexture9 *)gpu; e->staging = NULL;
			e->levels = levels; e->hires = 1;
			hires_cache_put(e, t);
			{
				static unsigned told;
				if (told++ < 400) note("HUD sheet %ux%u enlarged on the GPU to %ux%u", t->width, t->height, t->width * 4, t->height * 4);
			}
			return 1;
		}
	}
	if (!redrawn)
	{
		/* No redraw and no GPU enlarge: a big sheet (larger than 256x256 - the loading screen's spinners, soft art) is left at the game's
		   size. Enlarging one on the CPU took ~100 ms in the middle of a frame and gains little for soft art.
		   H2N_HUDENLARGE_MAX = the most texels enlarged (default 65536 = 256x256). */
		static int most = -1;
		if (most < 0) most = h2n_env_int("H2N_HUDENLARGE_MAX", 65536);
		if (t->width * t->height > (unsigned)most)
		{
			static unsigned told;
			if (told++ < 20) note("HUD sheet %ux%u: no hi-res file, too big to enlarge here - left at its size", t->width, t->height);
			free(src);
			e->no_hires = 1;
			return 0;
		}
		big = hud_enlarge((const unsigned char *)src, t->width, t->height);
	}
	free(src);
	if (!big) return 0;
	/* Debug aid (off by default): H2N_HUDTINT=1 tints redrawn plates magenta, to confirm an
	   override is actually what is drawn on screen. Normal play leaves it off. */
	if (redrawn && h2n_env_int("H2N_HUDTINT", 0))
	{
		unsigned n = t->width * 4 * t->height * 4, i;
		for (i = 0; i < n; i++)
		{
			unsigned char *p = big + i * 4;
			if (p[3] > 8) { p[0] = 255; p[1] = 0; p[2] = 255; } /* BGR: magenta */
		}
	}
	e->texture = NULL;
	e->staging = NULL;
	if (!texture_create(e, t, redrawn && hud_is_meter(ov) ? 1u : HUD_MIPS, 4) || !hud_store(e, big, t->width * 4, t->height * 4))
	{
		texture_drop(&e->texture, &e->staging);
		e->texture = kept;
		e->staging = kept_staging;
		e->levels = levels;
		free(big);
		return 0;
	}
	texture_drop(&kept, &kept_staging);
	e->levels = levels;
	e->hires = 1;
	free(big);
	hires_cache_put(e, t);
	{
		static unsigned told;
		if (told++ < 400) note("HUD sheet %ux%u %s to %ux%u", t->width, t->height, redrawn ? "redrawn" : "enlarged", t->width * 4, t->height * 4);
	}
	return 1;
}

/* ================================================================ hi-res text ==== */
/* The game rasterizes each letter once into a shared font-cache bitmap (A4R4G4B4, one 256x256 page) and draws quads
 * that sample it; the upscaler leaves that page at 1x because it keeps changing. Instead we read the font cache from
 * the game's memory - for each cached glyph, its Unicode character, its font and its rectangle in the page (see the
 * offsets below, confirmed against the decompilation) - and re-rasterize every glyph from the real outline fonts into
 * a 4x copy of the page. That copy is bound exactly as a 4x HUD plate is (the game's texture coordinates and the
 * texel divisor stay the page's size, so the same quads sample the sharp copy). The vertex colour still tints it.
 *   g_glyphs_storage (0x4b62a0 / 1.5 0x4c2ac0): +0x0c s_bitmap_view* (page: +4 width, +6 height),
 *     +0x10 s_font_render_entry[512] { long character_index; short x, y; }.
 *   *(s_record_pool**) 0x54d574 / 1.5 0x55c404: +0x20 maximum_count, +0x24 record size (0x38), +0x44 data.
 *     record s_font_character (0x38): +0x04 key.font_index (a slot into the font table), +0x08 key.character,
 *     +0x20 header.width, +0x22 header.height, +0x34 render_index. character_index indexes records as (& 0xffff). */
typedef struct ttf_face { unsigned char *data; stbtt_fontinfo info; int ok; } ttf_face;
static ttf_face g_face[2];          /* 0 = Conduit (HUD/menus/body), 1 = Handel Gothic (titles) */
static int g_faces_tried;
static const unsigned char *g_tp_memory;    /* the page we manage (its console memory) */
static unsigned g_tp_built_content;         /* e->content at the last build (4x, or 1x with icons) */
static int g_tp_set;                        /* the button icons the build draws (h2n_pad_icon_set) */
static int g_tp_built_set;                  /* ... and the ones the page holds now */
static unsigned g_tp_failed_content = 1;    /* e->content at the last 4x build that could not be made */
/* one cached glyph as text_page_build sees it */
typedef struct text_cell { short gx, gy, gw, gh; unsigned ch, ci, hash; int slot, font, face, glyph, by0, by1, ink_bot, has_ink, same; float cx, ratio; } text_cell;
static text_cell g_tp_cells[512];
/* What each font-cache slot held when the 4x page was last drawn, so a rebuild redraws only the letters that changed
 * (the whole page took 40-200 ms - every glyph re-rasterised - each time any new text appeared). A cell counts as the
 * same when its entry, character, font, rectangle and original pixels are, and it would be drawn at the same font
 * scale and baseline. Ink is clipped to each letter's own cell (the game draws only that cell), so redrawing one
 * letter never touches another. */
typedef struct text_drawn { unsigned ci, ch, hash; short gx, gy, gw, gh; int font, valid; float scale, base, ratio; } text_drawn;
static text_drawn g_tp_drawn[512];
static unsigned char *g_tp_big;             /* the 4x page as last drawn (BGRA) */
static unsigned g_tp_big_w, g_tp_big_h;
static int g_tp_big_set;                    /* the button icons it was drawn with */
static const unsigned char *g_tp_big_memory;
static IDirect3DBaseTexture9 *g_tp_tex_ok;  /* the 4x texture last stored whole from g_tp_big (then kept up by patches) */
/* rasterised outline glyphs, kept: a letter that comes back (the game's cache moves letters around as text changes)
 * is not rasterised again. Direct-mapped by (face, glyph, scale). */
typedef struct text_raster { int face, glyph, x0, y0, w, h; float scale; unsigned char *bits; } text_raster;
#define TEXT_RASTERS 1024
static text_raster g_tp_raster[TEXT_RASTERS];
static float g_tmp_ratio[512];
static int g_tmp_base[512];
/* per font (index into the font table): one 4x outline scale and one baseline row inside its cells, and how many
 * glyphs each estimate came from (an estimate is only replaced by one from at least as many glyphs) */
static float g_font_scale[16];
static int g_font_base[16], g_font_nscale[16], g_font_nbase[16], g_font_cellh[16];

static unsigned char *text_read_file(const char *path, unsigned *size_out)
{
	FILE *f = h2n_real_fopen(path, "rb");
	unsigned char *buf = NULL; long n;
	if (!f) return NULL;
	if (!fseek(f, 0, SEEK_END) && (n = ftell(f)) > 0 && !fseek(f, 0, SEEK_SET))
	{
		buf = (unsigned char *)malloc((size_t)n);
		if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) { free(buf); buf = NULL; }
		else if (buf && size_out) *size_out = (unsigned)n;
	}
	fclose(f);
	return buf;
}
static void text_faces_load(void)
{
	static const char *path[2] = { ".\\h2classic\\hud_hires\\fonts\\conduit.otf", ".\\h2classic\\hud_hires\\fonts\\handel.ttf" };
	int i;
	if (g_faces_tried) return;
	g_faces_tried = 1;
	for (i = 0; i < 2; i++)
	{
		unsigned sz = 0;
		g_face[i].data = text_read_file(path[i], &sz);
		if (g_face[i].data && stbtt_InitFont(&g_face[i].info, g_face[i].data, stbtt_GetFontOffsetForIndex(g_face[i].data, 0)))
			g_face[i].ok = 1;
		else { note("hi-res text: could not load %s (text stays low-res for it)", path[i]); free(g_face[i].data); g_face[i].data = NULL; }
	}
}
/* A glyph record's key.font_index is the RESOLVED font id (the font files in load order, duplicates shared), not the
 * font-table slot: function_1f490 looks glyphs up by g_4e28f4[slot]. Map id -> slot through the game's own table,
 * then slot -> face by font_table.txt (0 fixedsys-9, 1 conduit-12, 2 handel_gothic-11, 3 handel_gothic-24,
 * 4 conduit-13, 5 conduit-12, 6 conduit-13, 7 conduit-12, 8 MSLCD-14, 9 conduit-16, 10 handel_gothic-13). */
static int text_table_slot_face(unsigned slot)
{
	switch (slot) { case 2: case 3: case 10: return 1;                               /* Handel Gothic */
	case 1: case 4: case 5: case 6: case 7: case 9: return 0;                        /* Conduit */
	default: return -1; }                                                            /* fixedsys, MSLCD, unknown */
}
static int text_slot_face(unsigned id)   /* resolved font id -> outline face, or -1 to leave the glyph alone */
{
	const long *table = (const long *)H2N_VA(0x4e28f4u, 0x4ef1c4u);
	unsigned s;
	if (table)
		for (s = 0; s < 11; s++)
			if (table[s] == (long)id) return text_table_slot_face(s);
	/* the table not filled yet: the ids as the stock font_table.txt resolves them (unique files in load order) */
	switch (id) { case 2: case 3: case 7: return 1;                                  /* handel_gothic-11, -24, -13 */
	case 1: case 4: case 6: return 0;                                                /* conduit-12, -13, -16 */
	default: return -1; }                                                            /* 0 fixedsys, 5 MSLCD */
}
/* the game's pixel fonts (fixedsys-9, MSLCD-14 - the HUD's ammo and counter digits): square-pixel designs with no
 * outline to redraw them from, which a smooth enlarge only blurs; they are enlarged 4x as square pixels instead */
static int text_is_pixel_font(unsigned id)
{
	const long *table = (const long *)H2N_VA(0x4e28f4u, 0x4ef1c4u);
	unsigned s;
	if (table)
		for (s = 0; s < 11; s++)
			if (table[s] == (long)id) return s == 0 || s == 8;
	return id == 0 || id == 5;                                                       /* fixedsys-9, MSLCD-14 */
}
/* the live font-cache page: A4R4G4B4 and the same size as g_glyphs_storage's bitmap view */
static int text_is_font_page(const gx_texture *t)
{
	const unsigned char *gs, *bmp;
	/* the page has one level: a mipmapped A4R4G4B4 256x256 is a model's skin (03a's Shade turret drew black when its
	   skin was taken for the letters' page) */
	if ((t->format != 0x04 && t->format != 0x1d) || t->cube || t->volume || !t->width || !t->height || t->levels > 1) return 0;
	gs = (const unsigned char *)H2N_VA(0x4b62a0u, 0x4c2ac0u);
	if (!gs) return 0;
	bmp = *(const unsigned char * const *)(gs + 0x0c);
	if (!bmp) return 0;
	return t->width == (unsigned)*(const unsigned short *)(bmp + 4) && t->height == (unsigned)*(const unsigned short *)(bmp + 6);
}
/* one glyph re-rasterised from its outline the way a real font render does it: at its FONT's one shared scale, sitting
 * on its font's one shared baseline (base4, 4x page rows), centred horizontally on the original glyph's coverage-
 * weighted centre (centre4, 4x page columns; sub-pixel exact, so spacing is the game's own). Every glyph of a line
 * therefore has the same size and baseline - no per-glyph fitting, which is what made letters wobble. White with the
 * coverage in alpha so the vertex colour tints it. big is BGRA, top-down. Returns 0 if there is nothing to draw (the
 * caller then keeps the original pixels, so nothing vanishes). */
static unsigned char *text_glyph_bits(ttf_face *face, int glyph, float scale, int *x0, int *y0, int *w, int *h)
{
	int ix1, iy1;
	unsigned char *b;
	if (glyph == 0) return NULL;
	stbtt_GetGlyphBitmapBox(&face->info, glyph, scale, scale, x0, y0, &ix1, &iy1);
	*w = ix1 - *x0; *h = iy1 - *y0;
	if (*w <= 0 || *h <= 0 || !(b = (unsigned char *)malloc((size_t)*w * *h))) return NULL;
	stbtt_MakeGlyphBitmap(&face->info, b, *w, *h, *w, scale, scale, glyph);
	return b;
}
/* outermost ink column (>= 50%) of row `row` of a glyph bitmap: the rightmost if right, else the leftmost; -1 if none */
static int text_row_edge(const unsigned char *b, int w, int row, int right)
{
	int x;
	if (right) { for (x = w - 1; x >= 0; x--) if (b[row * w + x] >= 128) return x; }
	else { for (x = 0; x < w; x++) if (b[row * w + x] >= 128) return x; }
	return -1;
}
/* Conduit ITC's "g" is double-storey (a bowl over a closed loop); the game's bitmap Conduit draws a single-storey "g":
 * the bowl and stem of a "q" whose stem curves round under the bowl and up again on the left - a "U" with a short left
 * arm. Built from the font's own outlines so the curve is Conduit's: "q" above the baseline, and below it the lower
 * half of Conduit's "o" fitted between the bowl's left edge and the stem's right edge, its underside exactly max_down
 * rows below the baseline, joined to q's stem. The left arm stops at arm_top (rows below the baseline, measured from
 * the game's own "g"; < 0 = unknown). Bitmap in baseline coordinates like stbtt's (x0, y0 = its top-left). NULL if it
 * cannot. */
static unsigned char *text_single_storey_g(ttf_face *face, float scale, int max_down, float arm_top, int *x0, int *y0, int *w, int *h)
{
	int qx0, qy0, qw, qh, ox0, oy0, ow, oh, qrow, qr, ql, bowl_l = 1 << 20, oL = 1 << 20, oR = -1, oT = 1 << 20, oB = -1;
	int X0, X1, Y0, Y1, x, y, shift;
	float sr, k, join, left_end;
	unsigned char *q = text_glyph_bits(face, stbtt_FindGlyphIndex(&face->info, 'q'), scale, &qx0, &qy0, &qw, &qh);
	unsigned char *o = text_glyph_bits(face, stbtt_FindGlyphIndex(&face->info, 'o'), scale, &ox0, &oy0, &ow, &oh);
	unsigned char *g = NULL;
	if (!q || !o || qy0 + qh <= 2) goto done;
	qrow = (qy0 + qh) / 2 - qy0;                   /* halfway down q's descender: only the stem is there */
	qr = text_row_edge(q, qw, qrow, 1); ql = text_row_edge(q, qw, qrow, 0);
	if (qr < 0 || ql < 0) goto done;
	for (y = 0; y < qh && qy0 + y < 0; y++) { x = text_row_edge(q, qw, y, 0); if (x >= 0 && qx0 + x < bowl_l) bowl_l = qx0 + x; }
	if (bowl_l >= qx0 + ql) goto done;
	for (y = 0; y < oh; y++)                       /* the o's ink box */
		for (x = 0; x < ow; x++)
			if (o[y * ow + x] >= 128) { if (x < oL) oL = x; if (x > oR) oR = x; if (y < oT) oT = y; if (y > oB) oB = y; }
	if (oR <= oL || oB <= oT) goto done;
	sr = (float)(qx0 + qr + 1);
	if (max_down <= 0 || max_down > qy0 + qh) max_down = qy0 + qh;   /* never deeper than the font's own descender */
	k = (sr - (float)bowl_l) / (float)(oR + 1 - oL);                   /* o's width onto bowl-left .. stem-right */
	shift = max_down - (oy0 + oB + 1);                                 /* o's underside onto max_down */
	join = (float)(oy0 + (oT + oB + 1) / 2 + shift);                   /* the o's middle, where its sides are upright */
	if (join < 0.0f) join = 0.0f;
	if (arm_top < 0.0f) arm_top = join + (float)(max_down - join) * 0.4f;
	left_end = (float)bowl_l + (sr - (float)bowl_l) * 0.4f;           /* left of this the left arm, which stops at arm_top */
	X0 = qx0 < bowl_l ? qx0 : bowl_l; X1 = qx0 + qw;
	Y0 = qy0; Y1 = max_down;
	if (Y1 <= 0 || !(g = (unsigned char *)calloc((size_t)(X1 - X0) * (Y1 - Y0), 1))) goto done;
	for (y = Y0; y < Y1; y++)
		for (x = X0; x < X1; x++)
		{
			int v = 0, qy = y - qy0, qx = x - qx0, oy = y - shift - oy0;
			/* q: everything above the baseline; below it the bowl's overshoot (left of the stem) and the stem down to
			 * where the o's upright right side takes over */
			if (qy >= 0 && qy < qh && qx >= 0 && qx < qw && (y < 0 || qx < ql - 1 || (float)y < join + 1.0f)) v = q[qy * qw + qx];
			if (y >= 0 && oy >= 0 && oy < oh)
			{
				float start = (float)x + 0.5f < left_end ? arm_top : join, cover = (float)(y + 1) - start;
				float sx = (float)oL + ((float)x + 0.5f - (float)bowl_l) / k - 0.5f, fx;
				int xi = (int)floor(sx), a = 0, b = 0, ov;
				if (cover > 0.0f)
				{
					fx = sx - (float)xi;
					if (xi >= 0 && xi < ow) a = o[oy * ow + xi];
					if (xi + 1 >= 0 && xi + 1 < ow) b = o[oy * ow + xi + 1];
					ov = (int)((a * (1.0f - fx) + b * fx) * (cover < 1.0f ? cover : 1.0f) + 0.5f);
					if (ov > v) v = ov;
				}
			}
			g[(size_t)(y - Y0) * (X1 - X0) + (x - X0)] = (unsigned char)v;
		}
	*x0 = X0; *y0 = Y0; *w = X1 - X0; *h = Y1 - Y0;
done:
	free(q); free(o);
	return g;
}
static int text_blit_glyph(unsigned char *big, unsigned w4, unsigned h4, ttf_face *face, int glyph, float scale, float base4, float centre4, int has_centre, int cell_x4, int cell_top4, int cell_bot4, int single_g, float g_arm4, int clip_x1, int clip_y1)
{
	int ix0, iy0, iy1, gw, gh, ox, B, up, down, r0, r1, r, x, y, cached = 0;
	float su = 1.0f, sd = 1.0f;
	unsigned char *gbm = NULL;
	double sum = 0.0, sumx = 0.0;
	if (glyph == 0 || scale <= 0.0f) return 0;
	B = (int)floor(base4 + 0.5f);
	if (single_g) gbm = text_single_storey_g(face, scale, cell_bot4 - B, g_arm4, &ix0, &iy0, &gw, &gh);
	if (!gbm)
	{
		int fi = (int)(face - g_face);
		unsigned bits, k;
		text_raster *c;
		memcpy(&bits, &scale, 4);
		k = ((unsigned)glyph * 2654435761u ^ bits * 40503u ^ (unsigned)fi * 97u) % TEXT_RASTERS;
		c = &g_tp_raster[k];
		if (!(c->bits && c->face == fi && c->glyph == glyph && c->scale == scale))
		{
			unsigned char *b = text_glyph_bits(face, glyph, scale, &ix0, &iy0, &gw, &gh);
			if (!b) return 0;
			free(c->bits);
			c->bits = b; c->face = fi; c->glyph = glyph; c->scale = scale; c->x0 = ix0; c->y0 = iy0; c->w = gw; c->h = gh;
		}
		gbm = c->bits; ix0 = c->x0; iy0 = c->y0; gw = c->w; gh = c->h; cached = 1;
	}
	if (!gbm) return 0;
	iy1 = iy0 + gh;
	for (y = 0; y < gh; y++)
		for (x = 0; x < gw; x++) { double a = gbm[y * gw + x]; sum += a; sumx += a * (x + 0.5); }
	if (has_centre && sum > 0.0) ox = (int)floor(centre4 - sumx / sum + 0.5);
	else ox = cell_x4 + ix0;                       /* no original ink to centre on: pen at the cell's left */
	/* The game draws only the glyph's own cell (and clips text a little above its bottom), so ink outside it is cut off. The outline's descenders (g, j, p, q, y)
	 * and accents can reach further than the bitmap font's did: squash just the part above or below the baseline that
	 * would leave the cell so it ends at the cell's edge, leaving the letter's size and baseline untouched. */
	B = (int)floor(base4 + 0.5f);
	up = -iy0; down = iy1;                         /* rows above / below the baseline */
	if (up > 0 && B - cell_top4 > 0 && up > B - cell_top4) su = (float)(B - cell_top4) / (float)up;
	if (down > 0 && cell_bot4 - B > 0 && down > cell_bot4 - B) sd = (float)(cell_bot4 - B) / (float)down;
	r0 = B - (int)ceil(up * su); r1 = B + (int)ceil(down * sd);
	for (r = r0; r < r1; r++)
	{
		float t = (float)r + 0.5f - (float)B, sy = (t < 0.0f ? t / su : t / sd) + (float)up - 0.5f, fy;
		int y0;
		if (r < 0 || (unsigned)r >= h4 || r < cell_top4 || r >= clip_y1) continue;   /* only inside the letter's own cell */
		if (sy < 0.0f) sy = 0.0f;
		if (sy > (float)(gh - 1)) sy = (float)(gh - 1);
		y0 = (int)sy; fy = sy - (float)y0;
		y = y0 + 1 < gh ? y0 + 1 : y0;
		for (x = 0; x < gw; x++)
		{
			int dx = ox + x;
			unsigned char a = (unsigned char)(gbm[y0 * gw + x] * (1.0f - fy) + gbm[y * gw + x] * fy + 0.5f);
			unsigned char *p;
			int dy = r;
			if (!a || dx < 0 || (unsigned)dx >= w4 || dx < cell_x4 || dx >= clip_x1) continue;
			p = big + ((size_t)dy * w4 + dx) * 4;
			if (a >= p[3]) { p[0] = p[1] = p[2] = 255; p[3] = a; }   /* white + coverage */
		}
	}
	if (!cached) free(gbm);
	return 1;
}
/* Hi-res icon glyphs. The game's fonts carry the inline icons of its text (controller buttons, weapons, medals,
 * player colours: U+E000-E131) as coloured bitmap glyphs. .\h2classic\hud_hires\fonts\icons\ holds the same fonts at
 * twice the size (the "OG Xbox buttons" Conduit set, the game's own font format), whose icons are real 2x redraws. An
 * icon is taken from there when one of those fonts has the same character at exactly twice the game's cell. Font file
 * (font_loading.cpp): +0x400 u32[65536] character -> record index; +0x40400 records of 16 bytes { short advance;
 * ushort packed_size; short width, height, origin_x, origin_y; ulong data offset }; the data is run-length coded
 * A4R4G4B4, decoded by icon_decode (a port of the game's function_122610). */
typedef struct icon_font { unsigned char *data; unsigned size, missing; } icon_font;
static icon_font g_icon_fonts[3];
static int g_icon_fonts_tried;
static unsigned icon_decode(const unsigned char *src, unsigned size, unsigned *out, unsigned n);
/* the mean brightness (0..45) of a glyph's solid pixels, -1 if it has none */
static int icon_brightness(const icon_font *f, unsigned ch)
{
	unsigned index, offset, n, k, *px, sum = 0, count = 0;
	unsigned short packed;
	short w, h;
	memcpy(&index, f->data + 0x400 + ch * 4, 4);
	if (index == f->missing || 0x40400u + (index + 1) * 16u > f->size) return -1;
	memcpy(&packed, f->data + 0x40400 + index * 16 + 2, 2); memcpy(&w, f->data + 0x40400 + index * 16 + 4, 2); memcpy(&h, f->data + 0x40400 + index * 16 + 6, 2); memcpy(&offset, f->data + 0x40400 + index * 16 + 12, 4);
	if (w <= 0 || h <= 0 || offset >= f->size || packed > f->size - offset) return -1;
	n = (unsigned)w * (unsigned)h;
	if (!(px = (unsigned *)malloc((size_t)n * 4))) return -1;
	if (icon_decode(f->data + offset, packed, px, n) == n)
		for (k = 0; k < n; k++) if ((px[k] >> 24) >= 204) { sum += (px[k] & 255) + ((px[k] >> 8) & 255) + ((px[k] >> 16) & 255); count++; }
	free(px);
	return count ? (int)(sum * 45u / (count * 765u)) : -1;
}
static void icon_fonts_load(void)
{
	static const char *names[3] = { "conduit-12", "conduit-13", "conduit-9" };
	int i;
	if (g_icon_fonts_tried) return;
	g_icon_fonts_tried = 1;
	for (i = 0; i < 3; i++)
	{
		char path[260];
		FILE *f;
		long n;
		snprintf(path, sizeof(path), ".\\h2classic\\hud_hires\\fonts\\icons\\%s", names[i]);
		if (!(f = h2n_real_fopen(path, "rb"))) continue;
		fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
		if (n > 0x40400 && (g_icon_fonts[i].data = (unsigned char *)malloc((size_t)n)) != NULL)
		{
			if (fread(g_icon_fonts[i].data, 1, (size_t)n, f) == (size_t)n)
			{
				g_icon_fonts[i].size = (unsigned)n;
				memcpy(&g_icon_fonts[i].missing, g_icon_fonts[i].data + 0x400, 4);   /* U+0000's entry: "no glyph" */
			}
			else { free(g_icon_fonts[i].data); g_icon_fonts[i].data = NULL; }
		}
		fclose(f);
	}
	for (i = 0; i < 3; i++)
	{	/* the game's text: "black-button" is U+E104, "white-button" U+E105 (user_interface_text_parser.cpp), and the game's
		   own fonts draw them so; a 2x set with the two pictures the other way round (its conduit-13) is put right here */
		icon_font *f = &g_icon_fonts[i];
		int black, white;
		if (!f->size) continue;
		black = icon_brightness(f, 0xe104); white = icon_brightness(f, 0xe105);
		if (black >= 0 && white >= 0 && black > white)
		{
			unsigned a, b;
			memcpy(&a, f->data + 0x400 + 0xe104 * 4, 4); memcpy(&b, f->data + 0x400 + 0xe105 * 4, 4);
			memcpy(f->data + 0x400 + 0xe104 * 4, &b, 4); memcpy(f->data + 0x400 + 0xe105 * 4, &a, 4);
			note("hi-res icons: %s has the Black and White buttons' pictures swapped (U+E104 / U+E105): put right", names[i]);
		}
	}
	for (i = 0; i < 3 && !g_icon_fonts[i].size; i++) {}
	note("hi-res icons: %s", i < 3 ? "2x icon fonts loaded from .\\h2classic\\hud_hires\\fonts\\icons" : "no icon fonts (icons are smoothed instead)");
}
static unsigned icon_pixel(unsigned alpha, unsigned colour) { return ((((alpha << 1) | (alpha & 1)) << 12) | colour) & 0xffffu; }
/* decodes packed A4R4G4B4 into out (n pixels, BGRA); returns the number of pixels the data holds */
static unsigned icon_decode(const unsigned char *src, unsigned size, unsigned *out, unsigned n)
{
	unsigned i = 0, count = 0, colour = 0xfff, k, run;
	unsigned short px[8];
	while (i < size)
	{
		unsigned code = src[i], type = code >> 6, m = 0;
		if (type > 1)
		{
			px[m++] = (unsigned short)icon_pixel((code >> 3) & 7, colour);
			if (type != 2) px[m++] = (unsigned short)icon_pixel(code & 7, colour);
			else
			{
				static const unsigned char runs[8] = { 0, 4, 3, 2, 5, 4, 3, 2 }, solid[8] = { 0, 1, 1, 1, 0, 0, 0, 0 };
				for (k = 0; k < runs[code & 7]; k++) px[m++] = (unsigned short)(solid[code & 7] ? colour | 0xf000u : colour);
			}
			i++;
		}
		else
		{
			run = code & 0x3f;
			if (run == 0 && type == 0)
			{
				unsigned v;
				if (i + 2 >= size) break;
				v = src[i + 1] * 256u + src[i + 2];
				colour = v & 0xfff;
				px[m++] = (unsigned short)v;
				i += 3;
			}
			else
			{
				unsigned p = icon_pixel(type == 0 ? 0 : 7, colour);
				for (k = 0; k < run; k++, count++)
					if (out && count < n) out[count] = p;
				i++;
				continue;
			}
		}
		for (k = 0; k < m; k++, count++)
			if (out && count < n) out[count] = px[k];
	}
	if (out)        /* A4R4G4B4 -> BGRA */
		for (k = 0; k < n && k < count; k++)
		{
			unsigned v = out[k];
			out[k] = ((v & 15) * 17) | (((v >> 4) & 15) * 17) << 8 | (((v >> 8) & 15) * 17) << 16 | ((v >> 12) * 17) << 24;
		}
	return count;
}
/* the 2x glyph of character ch whose bitmap is exactly w2 x h2, decoded to BGRA (caller frees), or NULL */
static unsigned *icon_glyph(unsigned ch, int w2, int h2)
{
	int i;
	icon_fonts_load();
	if (ch < 0xe000 || ch > 0xf8ff) return NULL;
	for (i = 0; i < 3; i++)
	{
		const icon_font *f = &g_icon_fonts[i];
		unsigned index, offset, n;
		const unsigned char *r;
		short w, h;
		unsigned short packed;
		unsigned *out;
		if (!f->size) continue;
		memcpy(&index, f->data + 0x400 + ch * 4, 4);
		if (index == f->missing || 0x40400u + (index + 1) * 16u > f->size) continue;
		r = f->data + 0x40400 + index * 16;
		memcpy(&packed, r + 2, 2); memcpy(&w, r + 4, 2); memcpy(&h, r + 6, 2); memcpy(&offset, r + 12, 4);
		if (w != w2 || h != h2 || offset >= f->size || packed > f->size - offset) continue;
		n = (unsigned)w * (unsigned)h;
		if (!(out = (unsigned *)malloc((size_t)n * 4))) return NULL;
		if (icon_decode(f->data + offset, packed, out, n) == n) return out;
		free(out);
	}
	return NULL;
}
/* fall back for a glyph we do not re-render (a font we do not map, or a character the outline lacks - the inline
 * weapon/button icons of HUD messages): the 2x icon redraw when there is one (enlarged 8x and halved to the 4x page),
 * else the game's own cell enlarged 4x with the HUD plates' smooth cubic (hud_enlarge), so it is not drawn as blocks;
 * nearest 4x only if neither can be done. Colour under zero alpha is cleared first: in a glyph it is not data, and
 * left in it would make hud_enlarge take the glyph for a packed sheet. page is BGRA. */
static void text_copy_cell(unsigned char *big, unsigned w4, const unsigned *page, unsigned pw, int gx, int gy, int gw, int gh, unsigned ch, int pixel_font)
{
	int sx, sy, dx, dy;
	unsigned *cell, *hi;
	if (gw <= 0 || gh <= 0) return;
	if (pixel_font && (ch < 0xe000 || ch > 0xf8ff)) goto square;   /* a pixel font's letters and digits: square pixels */
	if ((hi = icon_glyph(ch, gw * 2, gh * 2)) != NULL)
	{
		unsigned char *up;
		int i, W = gw * 4, H = gh * 4;
		for (i = 0; i < gw * gh * 4; i++) if (!(hi[i] >> 24)) hi[i] = 0;
		up = hud_enlarge((const unsigned char *)hi, (unsigned)gw * 2, (unsigned)gh * 2);      /* 8x the cell */
		free(hi);
		if (up)
		{
			for (sy = 0; sy < H; sy++)
				for (sx = 0; sx < W; sx++)
				{
					float a = 0, c[3] = { 0, 0, 0 };
					unsigned char *o = big + ((size_t)(gy * 4 + sy) * w4 + (size_t)(gx * 4 + sx)) * 4;
					int j;
					for (dy = 0; dy < 2; dy++)
						for (dx = 0; dx < 2; dx++)
						{
							const unsigned char *p = up + ((size_t)(sy * 2 + dy) * (size_t)(W * 2) + (size_t)(sx * 2 + dx)) * 4;
							a += p[3];
							for (j = 0; j < 3; j++) c[j] += p[j] * (float)p[3];
						}
					for (j = 0; j < 3; j++) o[j] = (unsigned char)(a > 0 ? c[j] / a + 0.5f : 0);
					o[3] = (unsigned char)(a / 4 + 0.5f);
				}
			free(up);
			return;
		}
	}
	cell = (unsigned *)malloc((size_t)gw * gh * 4);
	if (cell)
	{
		unsigned char *up;
		int i;
		for (sy = 0; sy < gh; sy++)
			memcpy(cell + (size_t)sy * gw, page + (size_t)(gy + sy) * pw + gx, (size_t)gw * 4);
		for (i = 0; i < gw * gh; i++) if (!(cell[i] >> 24)) cell[i] = 0;
		up = hud_enlarge((const unsigned char *)cell, (unsigned)gw, (unsigned)gh);
		free(cell);
		if (up)
		{
			for (sy = 0; sy < gh * 4; sy++)
				memcpy(big + ((size_t)(gy * 4 + sy) * w4 + (size_t)gx * 4) * 4, up + (size_t)sy * gw * 16, (size_t)gw * 16);
			free(up);
			return;
		}
	}
square:
	for (sy = 0; sy < gh; sy++)
		for (sx = 0; sx < gw; sx++)
		{
			unsigned px = page[(size_t)(gy + sy) * pw + (gx + sx)];
			if (!(px >> 24)) px = 0;
			for (dy = 0; dy < 4; dy++)
				for (dx = 0; dx < 4; dx++)
					*(unsigned *)(big + ((size_t)((gy + sy) * 4 + dy) * w4 + ((gx + sx) * 4 + dx)) * 4) = px;
		}
}
/* Writes the rectangle x0,y0 - x1,y1 of big (the 4x page, BGRA) and its mip levels into tex, which already holds the
 * rest. The game adds letters a few at a time with text drawn in between, so the page changed 10-65 times a frame;
 * sending all of it (1024x1024 and its mips) each time cost ~3 ms a time. A managed texture is locked over just the
 * rectangle; a default-pool one (Direct3D 9Ex) gets it through a small system-memory surface and UpdateSurface - a
 * copy on the GPU, in order with the draws, so nothing waits for draws that still read the old page. 0 = could not. */
static int text_page_patch(IDirect3DTexture9 *tex, const unsigned char *big, unsigned w4, unsigned h4, unsigned x0, unsigned y0, unsigned x1, unsigned y1)
{
	D3DSURFACE_DESC desc;
	unsigned levels, level, w, h, y;
	unsigned char *cur, *next;
	if (FAILED(IDirect3DTexture9_GetLevelDesc(tex, 0, &desc)) || desc.Width != w4 || desc.Height != h4 || desc.Format != D3DFMT_A8R8G8B8) return 0;
	x0 &= ~3u; y0 &= ~3u; x1 = (x1 + 3) & ~3u; y1 = (y1 + 3) & ~3u;          /* whole texels of the 1x mip */
	if (x1 > w4) x1 = w4;
	if (y1 > h4) y1 = h4;
	if (x1 <= x0 || y1 <= y0) return 1;
	w = x1 - x0; h = y1 - y0;
	if (!(cur = (unsigned char *)malloc((size_t)w * h * 4))) return 0;
	for (y = 0; y < h; y++) memcpy(cur + (size_t)y * w * 4, big + ((size_t)(y0 + y) * w4 + x0) * 4, (size_t)w * 4);
	levels = IDirect3DTexture9_GetLevelCount(tex);
	for (level = 0; level < levels; level++)
	{
		RECT r;
		D3DLOCKED_RECT lock;
		if (level)
		{
			if ((w | h | x0 | y0) & 1 || w < 2 || h < 2) break;
			if (!(next = (unsigned char *)malloc((size_t)(w / 2) * (h / 2) * 4))) { free(cur); return 0; }
			hud_mip_down(cur, w, h, next, 0);
			free(cur); cur = next;
			w /= 2; h /= 2; x0 /= 2; y0 /= 2;
		}
		r.left = (LONG)x0; r.top = (LONG)y0; r.right = (LONG)(x0 + w); r.bottom = (LONG)(y0 + h);
		if (desc.Pool == D3DPOOL_MANAGED || desc.Pool == D3DPOOL_SYSTEMMEM)
		{
			if (FAILED(IDirect3DTexture9_LockRect(tex, level, &lock, &r, 0))) { free(cur); return 0; }
			for (y = 0; y < h; y++) memcpy((unsigned char *)lock.pBits + (size_t)y * (unsigned)lock.Pitch, cur + (size_t)y * w * 4, (size_t)w * 4);
			IDirect3DTexture9_UnlockRect(tex, level);
		}
		else
		{
			IDirect3DSurface9 *sys = NULL, *dst = NULL;
			POINT at;
			int ok = 0;
			if (SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(g_device, w, h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL)) &&
				SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lock, NULL, 0)))
			{
				for (y = 0; y < h; y++) memcpy((unsigned char *)lock.pBits + (size_t)y * (unsigned)lock.Pitch, cur + (size_t)y * w * 4, (size_t)w * 4);
				IDirect3DSurface9_UnlockRect(sys);
				at.x = (LONG)x0; at.y = (LONG)y0;
				ok = SUCCEEDED(IDirect3DTexture9_GetSurfaceLevel(tex, level, &dst)) && SUCCEEDED(IDirect3DDevice9_UpdateSurface(g_device, sys, NULL, dst, &at));
			}
			if (dst) IDirect3DSurface9_Release(dst);
			if (sys) IDirect3DSurface9_Release(sys);
			if (!ok)
			{
				static unsigned told;
				if (told++ < 3) note("hi-res text: could not update part of the page (level %u) - storing it whole", level);
				free(cur);
				return 0;
			}
		}
	}
	free(cur);
	/* The texture object stays the same, so the state cache would skip SetTexture for the next text draw - and a managed
	 * texture's changes reach the GPU's copy when it is bound or preloaded: without this, letters added since the page
	 * was last bound drew from the old copy (empty cells: text that sometimes did not show). Send the changes now, and
	 * unbind it wherever it is bound so the next draw binds it again. */
	if (desc.Pool == D3DPOOL_MANAGED) IDirect3DBaseTexture9_PreLoad((IDirect3DBaseTexture9 *)tex);
	for (level = 0; level < 4; level++)
		if (g_ss.texture_known[level] && g_ss.texture[level] == (IDirect3DBaseTexture9 *)tex)
		{
			IDirect3DDevice9_SetTexture(g_device, level, NULL);
			g_ss.texture[level] = NULL;
		}
	return 1;
}
/* (re)build the 4x copy of the page from the font cache and bind it as e->texture, mirroring hud_upgrade's safe swap */
static void text_page_build(texture_entry *e, const gx_texture *t)
{
	unsigned w4 = t->width * 4, h4 = t->height * 4;
	const unsigned char *gs, *entries, *pool, *data;
	unsigned recsize, maxrec, i, levels = e->levels ? e->levels : 1;
	unsigned char *big;
	unsigned *page;                       /* the live page decoded to linear BGRA: the real ink box of each glyph */
	IDirect3DBaseTexture9 *kept, *kept_staging;
	unsigned n_drawn = 0, n_copied = 0, n_mapped = 0;   /* diag */
	text_cell *cells = g_tp_cells;
	int ncells, f;
	text_faces_load();
	{ static unsigned told; if (told++ < 2) note("hi-res text: page %ux%u fmt %#x faces conduit=%d handel=%d", t->width, t->height, t->format, g_face[0].ok, g_face[1].ok); }
	if (!g_face[0].ok && !g_face[1].ok) return;
	gs = (const unsigned char *)H2N_VA(0x4b62a0u, 0x4c2ac0u);
	pool = *(const unsigned char * const *)H2N_VA(0x54d574u, 0x55c404u);
	if (!gs || !pool) return;
	recsize = *(const unsigned *)(pool + 0x24);
	maxrec  = *(const unsigned *)(pool + 0x20);
	data    = *(const unsigned char * const *)(pool + 0x44);
	if (!data || recsize != 0x38) return;
	entries = gs + 0x10;
	double hx0 = hx_now();
	unsigned dx0 = ~0u, dy0 = ~0u, dx1 = 0, dy1 = 0;     /* what this build changed, in 4x page pixels */
	if (!g_tp_big || g_tp_big_w != w4 || g_tp_big_h != h4 || g_tp_big_set != g_tp_set || g_tp_big_memory != g_tp_memory)
	{
		/* a new page (or icon set): everything is drawn again */
		free(g_tp_big);
		g_tp_big = (unsigned char *)calloc((size_t)w4 * h4, 4);
		if (!g_tp_big) return;
		g_tp_big_w = w4; g_tp_big_h = h4; g_tp_big_set = g_tp_set; g_tp_big_memory = g_tp_memory;
		memset(g_tp_drawn, 0, sizeof(g_tp_drawn));
		g_hx_text_full++;
	}
	big = g_tp_big;
	page = (unsigned *)malloc((size_t)t->width * t->height * 4);
	if (page && !hud_rgba(t, page)) { free(page); page = NULL; }
	/* Pass 1: every cached glyph - its cell, its font, its outline glyph, and from the original page its ink rows (at
	 * 50% coverage, which is where an anti-aliased edge really is) and its coverage-weighted horizontal centre. */
	ncells = 0;
	for (i = 0; i < 512; i++)
	{
		const unsigned char *ent = entries + i * 8, *rec;
		unsigned ci = *(const unsigned *)ent, ri = ci & 0xffff;
		text_cell *c;
		int x, y;
		double sum = 0.0, sumx = 0.0;
		unsigned hash = 2166136261u;
		const text_drawn *d = &g_tp_drawn[i];
		if (ci == 0xffffffffu || ri >= maxrec) { g_tp_drawn[i].valid = 0; continue; }
		rec = data + (size_t)ri * recsize;
		if (*(const unsigned *)(rec + 0x34) != i) { g_tp_drawn[i].valid = 0; continue; }
		c = &cells[ncells];
		c->slot = (int)i; c->ci = ci;
		c->font = (int)*(const unsigned *)(rec + 0x04);
		c->ch = *(const unsigned *)(rec + 0x08);
		c->gx = *(const short *)(ent + 4); c->gy = *(const short *)(ent + 6);
		c->gw = *(const short *)(rec + 0x20); c->gh = *(const short *)(rec + 0x22);
		if (c->gw <= 0 || c->gh <= 0 || c->gx < 0 || c->gy < 0 || (unsigned)(c->gx + c->gw) > t->width || (unsigned)(c->gy + c->gh) > t->height) { g_tp_drawn[i].valid = 0; continue; }
		c->face = (c->font >= 0 && c->font < 16) ? text_slot_face((unsigned)c->font) : -1;
		if (c->face >= 0 && !g_face[c->face].ok) c->face = -1;
		c->by0 = c->gh; c->by1 = -1; c->ink_bot = 0; c->cx = 0.0f; c->has_ink = 0; c->ratio = 0.0f;
		if (page)
			for (y = 0; y < c->gh; y++)
				for (x = 0; x < c->gw; x++)
				{
					unsigned px = page[(size_t)(c->gy + y) * t->width + (c->gx + x)], a = px >> 24;
					hash = (hash ^ (a ? px : 0)) * 16777619u;
					sum += a; sumx += a * (x + 0.5);
					if (a >= 128) { if (y < c->by0) c->by0 = y; if (y > c->by1) c->by1 = y; }
					if (a >= 32 && y + 1 > c->ink_bot) c->ink_bot = y + 1;   /* below the last row with real ink */
				}
		if (sum > 0.0) { c->cx = (float)(sumx / sum); c->has_ink = 1; }
		c->hash = hash;
		c->same = d->valid && d->ci == ci && d->ch == c->ch && d->hash == hash && d->font == c->font && d->gx == c->gx && d->gy == c->gy && d->gw == c->gw && d->gh == c->gh;
		if (c->same) c->ratio = d->ratio;              /* its outline measured before: no need to look it up again */
		c->glyph = c->face >= 0 ? stbtt_FindGlyphIndex(&g_face[c->face].info, (int)c->ch) : 0;
		ncells++;
	}
	/* Pass 2: per font, ONE scale (median over its glyphs of original ink height / outline ink height) and ONE baseline
	 * (the commonest bottom edge among letters and digits without descenders). Kept across rebuilds - a font's metrics
	 * never change - and only replaced by an estimate from at least as many glyphs, so the size does not drift. */
	for (f = 0; f < 16; f++)
	{
		int n = 0, nb = 0, j, k, face = -1, cellh = 0;
		float ref = 0.0f;
		for (j = 0; j < ncells; j++)
		{
			text_cell *c = &cells[j];
			int ix0, iy0, ix1, iy1, h;
			if (c->font != f || c->face < 0 || !c->glyph || c->by1 < c->by0) continue;
			if (face < 0) { face = c->face; ref = stbtt_ScaleForPixelHeight(&g_face[face].info, 1000.0f); cellh = c->gh; }
			h = c->by1 - c->by0 + 1;
			if (c->ratio == 0.0f)              /* not measured yet (ratio < 0: measured, not usable) */
			{
				stbtt_GetGlyphBitmapBox(&g_face[face].info, c->glyph, ref, ref, &ix0, &iy0, &ix1, &iy1);
				c->ratio = h >= 4 && iy1 > iy0 ? (float)h / (float)(iy1 - iy0) : -1.0f;
			}
			if (c->ratio > 0.0f) g_tmp_ratio[n++] = c->ratio;
			if (c->ch < 128 && ((c->ch >= '0' && c->ch <= '9') || (c->ch >= 'A' && c->ch <= 'Z') || (c->ch >= 'a' && c->ch <= 'z')) && !strchr("gjpqyQJ", (int)c->ch))
				g_tmp_base[nb++] = c->by1 + 1;
		}
		if (face < 0) continue;
		if (g_font_cellh[f] != cellh) { g_font_cellh[f] = cellh; g_font_nscale[f] = 0; g_font_nbase[f] = 0; }
		if (n > 0 && n >= g_font_nscale[f])
		{
			for (j = 1; j < n; j++) { float v = g_tmp_ratio[j]; for (k = j - 1; k >= 0 && g_tmp_ratio[k] > v; k--) g_tmp_ratio[k + 1] = g_tmp_ratio[k]; g_tmp_ratio[k + 1] = v; }
			g_font_scale[f] = ref * 4.0f * ((n & 1) ? g_tmp_ratio[n / 2] : 0.5f * (g_tmp_ratio[n / 2 - 1] + g_tmp_ratio[n / 2]));
			g_font_nscale[f] = n;
		}
		if (nb > 0 && nb >= g_font_nbase[f])
		{
			int best = g_tmp_base[0], bestn = 0;
			for (j = 0; j < nb; j++)
			{
				int cnt = 0;
				for (k = 0; k < nb; k++) cnt += g_tmp_base[k] == g_tmp_base[j];
				if (cnt > bestn || (cnt == bestn && g_tmp_base[j] > best)) { bestn = cnt; best = g_tmp_base[j]; }
			}
			g_font_base[f] = best;
			g_font_nbase[f] = nb;
		}
	}
	/* Pass 3: draw - only the cells that changed since the last build (or would now be drawn at another font scale or
	 * baseline); each is cleared and drawn again inside its own rectangle. Glyphs we cannot re-render keep the original
	 * pixels (enlarged), so no text ever vanishes. */
	for (i = 0; i < (unsigned)ncells; i++)
	{
		text_cell *c = &cells[i];
		text_drawn *d = &g_tp_drawn[c->slot];
		int drawn = 0, fok = c->font >= 0 && c->font < 16, row;
		float scale_now = fok && g_font_nscale[c->font] > 0 ? g_font_scale[c->font] : 0.0f;
		float base_now = fok && g_font_nbase[c->font] > 0 ? (float)g_font_base[c->font] : (float)(c->by1 >= c->by0 ? c->by1 + 1 : c->gh);
		if (c->same && d->scale == scale_now && d->base == base_now) continue;      /* drawn already, just so */
		for (row = c->gy * 4; row < (c->gy + c->gh) * 4; row++)
			memset(big + ((size_t)row * w4 + (size_t)c->gx * 4) * 4, 0, (size_t)c->gw * 16);
		d->valid = 1; d->ci = c->ci; d->ch = c->ch; d->hash = c->hash; d->font = c->font;
		d->gx = c->gx; d->gy = c->gy; d->gw = c->gw; d->gh = c->gh; d->scale = scale_now; d->base = base_now; d->ratio = c->ratio;
		g_hx_glyphs++;
		if ((unsigned)c->gx * 4 < dx0) dx0 = (unsigned)c->gx * 4;
		if ((unsigned)c->gy * 4 < dy0) dy0 = (unsigned)c->gy * 4;
		if ((unsigned)(c->gx + c->gw) * 4 > dx1) dx1 = (unsigned)(c->gx + c->gw) * 4;
		if ((unsigned)(c->gy + c->gh) * 4 > dy1) dy1 = (unsigned)(c->gy + c->gh) * 4;
		/* a controller button with a PlayStation icon (padicons.c), drawn at 4x in its glyph's cell */
		if (g_tp_set && h2n_pad_icon_draw(c->ch, big + ((size_t)c->gy * 4 * w4 + (size_t)c->gx * 4) * 4, w4 * 4, c->gw, c->gh, 4)) continue;
		if (c->face >= 0 && c->glyph && fok && g_font_nscale[c->font] > 0)
		{
			float base = base_now;
			/* bottom limit: the game clips text below the cell's bottom too (a "g" tail was cut flat where the "p" stem
			 * ends), so a glyph may reach only as low as the original letter's own ink did - with at least one original
			 * pixel below the baseline left for the round letters' overshoot - and never past the cell */
			int bot4 = (c->gy + c->gh) * 4;
			if (c->has_ink)
			{
				int ink4 = (c->gy + c->ink_bot) * 4, min4 = (int)floor((c->gy + base) * 4.0f + 0.5f) + 4;
				if (ink4 < min4) ink4 = min4;
				if (ink4 < bot4) bot4 = ink4;
			}
			/* the game's own "g": where its tail's left arm starts (the first ink in its left part below the gap under the
			 * bowl), in 4x rows below the baseline, sub-pixel from that row's coverage - the single-storey "g" copies it */
			float g_arm4 = -1.0f;
			if (c->face == 0 && c->ch == 'g' && c->has_ink && page)
			{
				int bx = (int)base, x, y, l = c->gw, r = -1, gap = 0;
				for (y = 0; y < c->gh; y++)
					for (x = 0; x < c->gw; x++)
						if ((page[(size_t)(c->gy + y) * t->width + (c->gx + x)] >> 24) >= 96) { if (x < l) l = x; if (x > r) r = x; }
				for (y = bx; r > l && y < c->gh; y++)
				{
					unsigned amax = 0;
					for (x = l; x <= l + (r - l) * 2 / 5; x++)
					{
						unsigned a = page[(size_t)(c->gy + y) * t->width + (c->gx + x)] >> 24;
						if (a > amax) amax = a;
					}
					if (amax < 96) gap = 1;
					else if (gap) { g_arm4 = (float)(y - bx) * 4.0f + (1.0f - (float)amax / 255.0f) * 4.0f; break; }
				}
			}
			n_mapped++;
			drawn = text_blit_glyph(big, w4, h4, &g_face[c->face], c->glyph, g_font_scale[c->font],
				(float)(c->gy + base) * 4.0f, (float)(c->gx + c->cx) * 4.0f, c->has_ink, c->gx * 4, c->gy * 4, bot4, c->face == 0 && c->ch == 'g', g_arm4,
				(c->gx + c->gw) * 4, (c->gy + c->gh) * 4);
			if (drawn) n_drawn++;
		}
		if (!drawn && page) { text_copy_cell(big, w4, page, t->width, c->gx, c->gy, c->gw, c->gh, c->ch, c->font >= 0 && text_is_pixel_font((unsigned)c->font)); n_copied++; }
		else if (!drawn) d->valid = 0;                 /* nothing to draw it from: try again next time */
	}
	{ static unsigned told; if (told++ < 2) note("hi-res text: built page - mapped %u, re-rendered %u, copied-original %u", n_mapped, n_drawn, n_copied); }
	{
		static unsigned told;
		if (told++ < 3)
			for (f = 0; f < 16; f++)
				if (g_font_nscale[f]) note("hi-res text: font %d cell h%d: scale %.5f (from %d glyphs), baseline row %d (from %d)", f, g_font_cellh[f], g_font_scale[f], g_font_nscale[f], g_font_base[f], g_font_nbase[f]);
	}
	free(page);
	/* the 4x texture already bound holds this page up to this build's changes: send just the changed rectangle */
	static int patch_on = -1;
	if (patch_on < 0) patch_on = h2n_env_int("H2N_TEXTPATCH", 1);
	if (patch_on && e->hires && e->texture && e->texture == g_tp_tex_ok && !e->staging &&
		(dx1 <= dx0 || text_page_patch((IDirect3DTexture9 *)e->texture, big, w4, h4, dx0, dy0, dx1, dy1)))
	{
		g_tp_built_content = e->content;
		g_hx_text_patched++;
		hx_add(&g_hx_text, hx0);
		return;
	}
	kept = e->texture; kept_staging = e->staging;
	e->texture = NULL; e->staging = NULL;
	if (!texture_create(e, t, HUD_MIPS, 4) || !hud_store(e, big, w4, h4))
	{
		texture_drop(&e->texture, &e->staging);
		e->texture = kept; e->staging = kept_staging;      /* keep what was there (the 1x page) */
		g_tp_tex_ok = NULL;
	}
	else
	{
		texture_drop(&kept, &kept_staging);
		e->levels = levels; e->hires = 1; g_tp_built_content = e->content;
		g_tp_tex_ok = e->texture;
	}
	hx_add(&g_hx_text, hx0);                           /* (big is kept for the next build) */
}
/* The page at the game's size: its own pixels, with the PlayStation icons (padicons.c) drawn over the button glyphs'
 * cells when g_tp_set asks for them. Used while Hi-Res HUD's 4x page is off (or cannot be made). The 1x texture
 * texture_for keeps for the page is written in place; a 4x one is first made 1x again. */
static void text_page_flat(texture_entry *e, const gx_texture *t)
{
	const unsigned char *gs, *entries, *pool, *data;
	unsigned recsize, maxrec, i, n = 0;
	unsigned *page;
	if (e->hires || !e->texture)
	{
		texture_drop(&e->texture, &e->staging);
		e->hires = 0;
		if (!texture_create(e, t, e->levels ? e->levels : 1, 1)) return;
	}
	if (!g_tp_set) { upload(e, t); g_tp_built_content = e->content; return; }   /* the game's own pixels */
	page = (unsigned *)malloc((size_t)t->width * t->height * 4);
	if (!page) return;
	if (!hud_rgba(t, page)) { free(page); return; }
	gs = (const unsigned char *)H2N_VA(0x4b62a0u, 0x4c2ac0u);
	pool = *(const unsigned char * const *)H2N_VA(0x54d574u, 0x55c404u);
	if (gs && pool && *(const unsigned *)(pool + 0x24) == 0x38 && (data = *(const unsigned char * const *)(pool + 0x44)) != NULL)
	{
		recsize = 0x38;
		maxrec = *(const unsigned *)(pool + 0x20);
		entries = gs + 0x10;
		for (i = 0; i < 512; i++)          /* every cached glyph: its character and its cell (see text_page_build) */
		{
			const unsigned char *ent = entries + i * 8, *rec;
			unsigned ci = *(const unsigned *)ent, ri = ci & 0xffff;
			int gx, gy, gw, gh;
			if (ci == 0xffffffffu || ri >= maxrec) continue;
			rec = data + (size_t)ri * recsize;
			if (*(const unsigned *)(rec + 0x34) != i) continue;
			gx = *(const short *)(ent + 4); gy = *(const short *)(ent + 6);
			gw = *(const short *)(rec + 0x20); gh = *(const short *)(rec + 0x22);
			if (gw <= 0 || gh <= 0 || gx < 0 || gy < 0 || (unsigned)(gx + gw) > t->width || (unsigned)(gy + gh) > t->height) continue;
			n += (unsigned)h2n_pad_icon_draw(*(const unsigned *)(rec + 0x08), (unsigned char *)(page + (size_t)gy * t->width + gx), t->width * 4, gw, gh, 1);
		}
	}
	if (hud_store(e, (const unsigned char *)page, t->width, t->height)) g_tp_built_content = e->content;
	free(page);
	{ static unsigned told; if (n && told++ < 2) note("controller icons: %u button glyphs on the letters' page drawn as PlayStation buttons", n); }
}
/* called from texture_for for the font-cache page: build/refresh it (the 4x copy while Hi-Res HUD's text is on, else the
   game's size with the controller icons) and return it in place of the page */
static IDirect3DBaseTexture9 *text_page_texture(texture_entry *e, const gx_texture *t, int *enlarged)
{
	int want4 = hudhires_on() && h2n_env_int("H2N_HUDTEXT", 1);
	g_tp_set = h2n_pad_icon_set();
	/* The letters' page's own change check. texture_for's content_hash samples ~5% of a texture (96 x 64 bytes), and the
	 * game does not always lock the page when it adds a letter: a new letter missed by the samples left the page
	 * "unchanged", so it was never drawn into the 4x copy (PRESS START TO CO T E). Here: the game's glyph table (512
	 * entries, 4 KB) on every use - a new letter is a new entry - and the whole page once a frame or when the table
	 * changes. */
	{
		static unsigned last_entries = 1, last_page, last_frame = ~0u;
		const unsigned char *gs = (const unsigned char *)H2N_VA(0x4b62a0u, 0x4c2ac0u);
		unsigned entries = gs ? hash_words(gs + 0x10, 512 * 8, 2166136261u) : 0;
		/* (e->content differs from last_page after texture_for saw a change - the game locked the page - or a new frame) */
		if (entries != last_entries || g_frame != last_frame || e->memory != g_tp_memory || e->content != last_page)
		{
			last_page = hash_words(t->memory, t->level_bytes[0], entries);
			last_entries = entries; last_frame = g_frame;
		}
		e->content = last_page;
	}
	if (e->memory != g_tp_memory) { g_tp_memory = e->memory; g_tp_built_content = ~e->content; g_tp_failed_content = ~e->content; }
	if (e->content != g_tp_built_content || g_tp_set != g_tp_built_set || (want4 ? !e->hires && e->content != g_tp_failed_content : e->hires))
	{
		if (want4 && e->content != g_tp_failed_content)
		{
			text_page_build(e, t);
			if (!e->hires || g_tp_built_content != e->content) g_tp_failed_content = e->content;   /* not again for these pixels */
		}
		if (!want4 || !e->hires || g_tp_built_content != e->content) text_page_flat(e, t);
		g_tp_built_set = g_tp_set;
	}
	e->used_frame = g_frame;
	*enlarged = e->hires ? 1 : 0;
	return e->texture;
}

/* ================================================================ texture streaming thread ==== */
/* A new area's first frame used to make and fill dozens of textures in one go: the unpacking here, then the driver
 * copying each to the GPU at its first draw - 100-200 ms frames. Now a new 2D texture of 128 texels or more with mip
 * levels gets only its small levels (64 and under) filled at once and is drawn from those (SetLOD: Direct3D 9 keeps the
 * larger levels off the GPU); a worker thread fills the large levels from a copy of the game's data and sends them to
 * the GPU (SetLOD 0, PreLoad), one texture after another. The device is made multithreaded, so its calls from both
 * threads are safe. Such a texture is blurry for a frame or a few. H2N_TEXTHREAD=0 = everything at once, as before. */
typedef struct tex_job
{
	int state;                        /* 0 free, 1 queued, 2 being filled */
	int cancel;
	unsigned gen;
	IDirect3DBaseTexture9 *tex;       /* (a reference of the job's own) */
	gx_texture t;                     /* memory and palette point into snap */
	unsigned char *snap;
	unsigned tail, levels;
} tex_job;
#define TEX_JOBS 512
static tex_job g_tj[TEX_JOBS];
static unsigned g_tj_queue[TEX_JOBS], g_tj_head, g_tj_tail, g_tj_next;
static CRITICAL_SECTION g_tj_lock;
static HANDLE g_tj_sem, g_tj_thread;
static int g_tj_on = -1;
static volatile LONG g_tj_queued, g_tj_done, g_tj_sync;     /* (hitch) per frame */
static volatile LONG g_tj_busy_us;
static void upload_range(IDirect3DBaseTexture9 *into, const gx_texture *t, unsigned first, unsigned end);
static DWORD WINAPI tex_job_thread(LPVOID unused)
{
	(void)unused;
	for (;;)
	{
		tex_job *j;
		unsigned slot;
		LARGE_INTEGER a, b, f;
		WaitForSingleObject(g_tj_sem, INFINITE);
		EnterCriticalSection(&g_tj_lock);
		slot = g_tj_queue[g_tj_head % TEX_JOBS]; g_tj_head++;
		j = &g_tj[slot];
		if (j->cancel)
		{
			IDirect3DBaseTexture9 *tex = j->tex;
			free(j->snap); j->snap = NULL; j->tex = NULL; j->state = 0; j->gen++;
			LeaveCriticalSection(&g_tj_lock);
			if (tex) IDirect3DBaseTexture9_Release(tex);
			continue;
		}
		j->state = 2;
		LeaveCriticalSection(&g_tj_lock);
		QueryPerformanceCounter(&a);
		upload_range(j->tex, &j->t, 0, j->tail);
		IDirect3DBaseTexture9_SetLOD(j->tex, 0);
		IDirect3DBaseTexture9_PreLoad(j->tex);
		QueryPerformanceCounter(&b); QueryPerformanceFrequency(&f);
		InterlockedExchangeAdd(&g_tj_busy_us, (LONG)((b.QuadPart - a.QuadPart) * 1000000 / f.QuadPart));
		IDirect3DBaseTexture9_Release(j->tex);
		EnterCriticalSection(&g_tj_lock);
		free(j->snap); j->snap = NULL; j->tex = NULL; j->state = 0; j->gen++;
		LeaveCriticalSection(&g_tj_lock);
		InterlockedIncrement(&g_tj_done);
		Sleep(0);                     /* (the draws come first) */
	}
	return 0;
}
static int tex_jobs_ready(void)
{
	if (g_tj_on >= 0) return g_tj_on;
	g_tj_on = 0;
	/* (off by default: the user saw the ground black for a moment while moving with it on - the worker locks and fills levels of a
	   texture the draws are already using; H2N_TEXTHREAD=1 turns it on) */
	if (g_ex || !h2n_env_int("H2N_TEXTHREAD", 0)) { note("texture streaming thread: off%s", g_ex ? " (Direct3D 9Ex device)" : " (H2N_TEXTHREAD=1: on)"); return 0; }
	InitializeCriticalSection(&g_tj_lock);
	g_tj_sem = CreateSemaphoreA(NULL, 0, TEX_JOBS, NULL);
	{
		/* (the game has a CreateThread of its own: Windows' is found by name, as padicons.c does) */
		HANDLE (WINAPI *create_thread)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD) =
			(HANDLE (WINAPI *)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD))GetProcAddress(GetModuleHandleA("kernel32.dll"), "CreateThread");
		if (g_tj_sem && create_thread) g_tj_thread = create_thread(NULL, 0, tex_job_thread, NULL, 0, NULL);
	}
	if (!g_tj_thread) { note("texture streaming thread: could not be started"); return 0; }
	SetThreadPriority(g_tj_thread, THREAD_PRIORITY_BELOW_NORMAL);
	g_tj_on = 1;
	note("texture streaming thread: on - new textures' large levels are filled and sent to the GPU off the draw thread (H2N_TEXTHREAD=0: off)");
	return 1;
}
/* before e's texture is written again (or replaced): its job is dropped, or waited for if it is being filled now */
static void tex_job_cancel(texture_entry *e)
{
	tex_job *j;
	unsigned gen;
	if (!e->job) return;
	j = &g_tj[e->job - 1]; gen = e->job_gen; e->job = 0;
	EnterCriticalSection(&g_tj_lock);
	if (j->gen != gen || j->state == 0) { LeaveCriticalSection(&g_tj_lock); return; }
	if (j->state == 1)
	{
		j->cancel = 1;
		if (j->tex) IDirect3DBaseTexture9_SetLOD(j->tex, 0);   /* (whoever writes it next fills every level) */
		LeaveCriticalSection(&g_tj_lock);
		return;
	}
	LeaveCriticalSection(&g_tj_lock);
	while (*(volatile unsigned *)&j->gen == gen && *(volatile int *)&j->state != 0) Sleep(0);
}
static void upload_streamed(texture_entry *e, const gx_texture *t)
{
	unsigned tail, bytes, slot = 0, i;
	tex_job *j = NULL;
	tex_job_cancel(e);
	if (!tex_jobs_ready() || e->staging || t->cube || t->volume || e->levels < 2 || t->levels < e->levels || (t->width < 128 && t->height < 128)
		|| hud_sheet(t) || text_is_font_page(t) || e->hires)
	{ upload(e, t); return; }
	for (tail = 0; tail < e->levels && ((t->width >> tail) > 64 || (t->height >> tail) > 64); tail++) {}
	if (tail == 0 || tail >= e->levels) { upload(e, t); return; }
	bytes = t->level_offset[tail - 1] + t->level_bytes[tail - 1];
	for (i = 1; i < tail; i++) if (t->level_offset[i] < t->level_offset[i - 1]) { upload(e, t); return; }
	EnterCriticalSection(&g_tj_lock);
	for (i = 0; i < TEX_JOBS; i++)
	{
		unsigned s = (g_tj_next + i) % TEX_JOBS;
		if (g_tj[s].state == 0) { slot = s; j = &g_tj[s]; g_tj_next = s + 1; break; }
	}
	if (j) { j->state = 1; j->cancel = 0; }                    /* (claimed: only this thread claims) */
	LeaveCriticalSection(&g_tj_lock);
	if (!j) { InterlockedIncrement(&g_tj_sync); upload(e, t); return; }
	j->snap = (unsigned char *)malloc((size_t)bytes + (t->palette ? 1024 : 0));
	if (!j->snap)
	{
		EnterCriticalSection(&g_tj_lock); j->state = 0; j->gen++; LeaveCriticalSection(&g_tj_lock);
		upload(e, t); return;
	}
	memcpy(j->snap, t->memory, bytes);
	j->t = *t; j->t.memory = j->snap;
	if (t->palette) { memcpy(j->snap + bytes, t->palette, 1024); j->t.palette = (const unsigned *)(j->snap + bytes); }
	j->tail = tail; j->levels = e->levels;
	/* now: the small levels, and draw from them until the worker has the rest */
	{ double hx0 = hx_now(); upload_range(e->texture, t, tail, e->levels); hx_add(&g_hx_upload, hx0); }
	IDirect3DBaseTexture9_SetLOD(e->texture, tail);
	IDirect3DBaseTexture9_AddRef(e->texture);
	j->tex = e->texture;
	e->job = slot + 1; e->job_gen = j->gen;
	EnterCriticalSection(&g_tj_lock);
	g_tj_queue[g_tj_tail % TEX_JOBS] = slot; g_tj_tail++;
	LeaveCriticalSection(&g_tj_lock);
	{ BOOL __stdcall layer_release(HANDLE, LONG, LONG *) __asm__("_ReleaseSemaphore@12"); layer_release(g_tj_sem, 1, NULL); }   /* (timing.c's stand-in: Windows' own for this one) */
	InterlockedIncrement(&g_tj_queued);
}

static int texquick_on(void) { static int on = -1; if (on < 0) on = h2n_env_int("H2N_TEXQUICK", 1) ? 1 : 0; return on; }
static IDirect3DBaseTexture9 *texture_for(const gx_texture *t, int *kind, int *enlarged)
{
	unsigned slot = (unsigned)(((size_t)t->memory >> 4) * 2654435761u) % TEXTURE_SLOTS, probe;
	texture_entry *e = NULL;
	target_entry *target = target_find_sized(t->memory, t->width, t->height);
	static unsigned seen_formats[24] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u };
	unsigned levels = t->levels ? t->levels : 1, first_content = 0;
	int tp, have_content = 0;

	*enlarged = 0;
	*kind = t->cube ? 2 : t->volume ? 3 : 1;
	if (target && target->texture && !target->depth) { *kind = 1; return (IDirect3DBaseTexture9 *)target->texture; }     /* something the game drew */
	static int shadow_maps = -1;                                                                                         /* (s10k) H2N_SHADOWMAP=0: as before (a shadow map reads as nothing) */
	if (shadow_maps < 0) shadow_maps = h2n_env_int("H2N_SHADOWMAP", 1) ? 1 : 0;
	if (shadow_maps && depth_format_bits(t->format) && g_depth_mode)                                                     /* (s10k) a shadow map: its depth, read and compared by the pixel shader */
	{
		target_entry *depth = target_find_depth(t->memory, t->width, t->height);
		if (depth) { *kind = 1; return (IDirect3DBaseTexture9 *)depth->texture; }
	}
	if (target && target->depth && format_bytes(t->format) == 4 && g_depth_mode)                                         /* its depth buffer, read as colours (not with stage 8's depth: that is not what the game expects to read) */
	{
		IDirect3DTexture9 *copy = depth_copy(target);
		*kind = copy ? 1 : 0;
		return (IDirect3DBaseTexture9 *)copy;
	}
	if (!format_bytes(t->format) && format_compressed(t->format) == D3DFMT_UNKNOWN)
	{
		if (note_once(seen_formats, 24, t->format)) note("texture format %#x of the console is not unpacked yet; such textures are left out", t->format);
		*kind = 0;
		return NULL;
	}
	if (levels > 12) levels = 12;
	if (!g_texture_limit) { g_texture_limit = (unsigned)h2n_env_int("H2N_GFXTEXLIMIT", 3072); if (g_texture_limit < 64 || g_texture_limit > TEXTURE_SLOTS / 2) g_texture_limit = 3072; }
	if (g_texture_count >= g_texture_limit) g_texture_sweep_wanted = 1;     /* done between two frames, when no texture is waiting to be bound */
	for (probe = 0; probe < TEXTURE_SLOTS; probe++)
	{
		texture_entry *candidate = &g_textures[(slot + probe) % TEXTURE_SLOTS];
		if (candidate->memory == t->memory) { e = candidate; break; }
		if (!candidate->memory) { if (g_texture_count < TEXTURE_SLOTS * 3 / 4) { e = candidate; g_texture_count++; } break; }
	}
	if (!e) { *kind = 0; return NULL; }
	if (e->texture && (e->format != t->format || e->width != t->width || e->height != t->height || e->depth != t->depth || e->levels != levels || e->cube != t->cube || e->volume != t->volume))
		texture_drop(&e->texture, &e->staging);
	e->memory = t->memory;
	/* the letters' page is ours: redrawn at 4x (Hi-Res HUD), or with the PlayStation icons, or put back after them */
	tp = text_is_font_page(t) && ((hudhires_on() && h2n_env_int("H2N_HUDTEXT", 1)) || g_tp_built_set || (e->memory == g_tp_memory && e->hires) || h2n_pad_icon_set());
	if (!e->texture)
	{
		e->ww = tp ? 0 : tex_close(t);           /* (before anything is read from it) */
		e->format = t->format; e->width = t->width; e->height = t->height; e->depth = t->depth; e->levels = levels; e->cube = t->cube; e->volume = t->volume;
		e->hires = 0; e->no_hires = 0; e->confirmed = 0; e->change_streak = 0; e->change_frame = 0;
		if (hudhires_on() && !tp && !t->cube && !t->volume)
		{
			unsigned content = first_content = content_hash(t);
			IDirect3DBaseTexture9 *cached = hires_cache_get(t, content);
			have_content = 1;
			if (cached)            /* a sheet upgraded before, back again: its 4x copy straight away */
			{
				e->texture = cached; e->staging = NULL; e->hires = 1; e->confirmed = 1;
				e->content = content; e->checked_frame = g_frame;
				e->used_frame = g_frame;
				*enlarged = 1;
				return e->texture;
			}
		}
		if (!texture_create(e, t, levels, 1))
		{
			note("a %ux%ux%u texture (format %#x, %u levels) could not be created", t->width, t->height, t->depth, t->format, levels);
			*kind = 0;
			return NULL;
		}
		e->content = have_content ? first_content : content_hash(t);
		e->quick = quick_hash(t);
		e->checked_frame = g_frame;
		upload_streamed(e, t);
	}
	else if (e->checked_frame != g_frame && e->ww && !tp && tex_clean(t, e->ww))
	{
		/* (ww) not written since content was made: the same pixels, as when content_hash finds them unchanged below */
		e->checked_frame = g_frame; e->confirmed = 1; e->change_streak = 0;
		g_ww_skipped_textures++;
	}
	else if (e->checked_frame != g_frame && texquick_on() && !tp && !e->hires && !(e->change_frame && g_frame - e->change_frame < 64)
		&& ((g_frame + (unsigned)(e - g_textures)) & 15) && quick_hash(t) == e->quick)
		e->checked_frame = g_frame;                 /* (its fingerprint as when content was made: see quick_hash) */
	else if (e->checked_frame != g_frame)
	{
		unsigned ww = tp ? 0 : tex_close(t);
		unsigned content = content_hash(t);
		e->quick = quick_hash(t);
		e->checked_frame = g_frame;
		e->ww = ww;
		if (content != e->content)
		{
			/* Rewritten after it had settled. An occasional change (a reticle swapping to another
			 * variant) is still a static sheet: rebuild at 1x, then immediately re-upgrade with the
			 * new pixels so the low-res sheet is never shown. Only sheets that keep changing on
			 * near-consecutive frames (a glyph ring / video) skip the upgrade while they churn;
			 * once they settle again, change_streak resets below and they can be upgraded. */
			IDirect3DBaseTexture9 *cached;
			if (g_frame - e->change_frame <= 2) e->change_streak++;
			else e->change_streak = 1;
			e->change_frame = g_frame;
			e->content = content;
			if (hudhires_on() && !tp && !t->cube && !t->volume && (cached = hires_cache_get(t, content)) != NULL)
			{
				/* pixels upgraded before (a variant it swaps back to, or a bitmap streamed in again): no 1x frame */
				texture_drop(&e->texture, &e->staging);
				e->texture = cached; e->hires = 1; e->confirmed = 1;
				e->used_frame = g_frame;
				*enlarged = 1;
				return e->texture;
			}
			/* the letters' page is not put back to 1x here: text_page_texture updates its own texture (only the letters
			   that changed, in place) - dropping it on every change made each of the 10-65 changes a frame rebuild it all */
			if (!tp && e->hires)
			{
				{
					static unsigned told;
					if (told++ < 40) note("HUD sheet %ux%u changed (streak %u): rebuilding%s", t->width, t->height, e->change_streak, e->change_streak < 4 ? " and re-upgrading" : " (churning, left at 1x)");
				}
				texture_drop(&e->texture, &e->staging);
				e->hires = 0;
				if (!texture_create(e, t, levels, 1))
				{
					note("a %ux%ux%u texture (format %#x, %u levels) could not be created", t->width, t->height, t->depth, t->format, levels);
					*kind = 0;
					return NULL;
				}
			}
			if (!tp) upload_streamed(e, t);
			if (e->change_streak < 4 && hud_sheet(t) && !tp)   /* (the letters' page is redrawn by text_page_texture) */
			{
				e->confirmed = 1;
				hud_upgrade(e, t);
			}
			else e->confirmed = 0;
		}
		else
		{
			e->confirmed = 1;
			e->change_streak = 0;   /* settled: allow upgrade again after a churn */
		}
	}
	if (e->texture && tp)
		return text_page_texture(e, t, enlarged);     /* the letters' page: bind a 4x copy redrawn from the outline fonts */
	if (e->texture && e->confirmed && !e->no_hires && !e->hires && hud_sheet(t))
		hud_upgrade(e, t);
	e->used_frame = g_frame;
	*enlarged = e->hires ? 1 : 0;
	return e->texture;
}
static void gx_memory_changed_now(const unsigned char *memory)       /* the game locked it: look at it again the next time it is used */
{
	unsigned slot = (unsigned)(((size_t)memory >> 4) * 2654435761u) % TEXTURE_SLOTS, probe;
	for (probe = 0; probe < TEXTURE_SLOTS; probe++)
	{
		texture_entry *e = &g_textures[(slot + probe) % TEXTURE_SLOTS];
		if (!e->memory) return;
		if (e->memory == memory) { e->checked_frame = ~0u; e->content = ~e->content; e->ww = 0; return; }
	}
}
static void gx_memory_gone_now(const unsigned char *memory)
{
	unsigned slot = (unsigned)(((size_t)memory >> 4) * 2654435761u) % TEXTURE_SLOTS, probe;
	target_entry *target;
	if (!g_device) return;
	while ((target = target_find(memory)) != NULL) target_release(target);
	for (probe = 0; probe < TEXTURE_SLOTS; probe++)
	{
		texture_entry *e = &g_textures[(slot + probe) % TEXTURE_SLOTS];
		if (!e->memory) return;
		if (e->memory == memory)
		{
			/* the slot stays taken (other entries may have been placed past it); only the Direct3D 9 texture goes */
			if (e->texture) texture_drop(&e->texture, &e->staging);
			return;
		}
	}
}

static void target_release(target_entry *e)
{
	if (e->copy_surface) IDirect3DSurface9_Release(e->copy_surface);
	if (e->copy) IDirect3DTexture9_Release(e->copy);
	if (e->surface) IDirect3DSurface9_Release(e->surface);
	if (e->texture) IDirect3DTexture9_Release(e->texture);
	memset(e, 0, sizeof(*e));
}

/* ================================================================ reading the depth buffer ==== */
/* The game reads its depth buffer as a picture: it binds the buffer's memory as a 32-bit colour texture (its fog pass
 * does, to know how far away each pixel is and whether it is sky). On the console that is the same memory, read as
 * colours: of each 32-bit word the top 24 bits are the depth and the low 8 the stencil value, so alpha, red and green
 * are the three bytes of the depth and blue is the stencil. Direct3D 9 cannot show a depth buffer as colours, so the
 * depth buffer is made as a texture whose depth can be read ("INTZ"), and before a draw that reads it a copy in
 * colours is filled in: one pass writes the three depth bytes, and one pass for each stencil value that can be in
 * the buffer writes that value into blue where the stencil test finds it. The copy is what the game's draw reads. */
static IDirect3DVertexShader9 *g_copy_vs;
static IDirect3DPixelShader9 *g_copy_ps_depth, *g_copy_ps_flat;
static IDirect3DVertexDeclaration9 *g_copy_declaration;
static unsigned g_depth_copies, g_depth_copy_passes;
static int g_targets_changed;       /* a copy was made: the render target and all the state are not the game's any more */
#define FORMAT_INTZ ((D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'))

static void stencil_value_add(target_entry *e, unsigned value)
{
	unsigned i;
	value &= 255;
	for (i = 0; i < e->stencil_count; i++) if (e->stencil_values[i] == value) return;
	if (e->stencil_count < 256) e->stencil_values[e->stencil_count++] = (unsigned char)value;
}
/* what a draw can leave in the stencil buffer */
static void stencil_track(target_entry *e, const gx_state *s)
{
	unsigned ops[3], i;
	if (!e || !s->stencil || !(s->stencil_write_mask & 255)) return;
	ops[0] = s->stencil_fail; ops[1] = s->stencil_zfail; ops[2] = s->stencil_pass;
	for (i = 0; i < 3; i++)
	{
		if (ops[i] == 0x1e00) continue;                                               /* keep */
		e->stale = 1;
		if (ops[i] == 0) stencil_value_add(e, 0);                                     /* zero */
		else if (ops[i] == 0x1e01 && (s->stencil_write_mask & 255) == 255) stencil_value_add(e, s->stencil_ref);   /* replace */
		else e->stencil_any = 1;                                                      /* counted up or down, inverted, or written in part: it can be anything */
	}
}
static int copy_shaders(void)
{
	static int tried;
	static const D3DVERTEXELEMENT9 elements[] = { { 0, 0, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 }, { 0, 16, D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 }, D3DDECL_END() };
	code c;
	if (tried) return g_copy_vs && g_copy_ps_depth && g_copy_ps_flat && g_copy_declaration;
	tried = 1;
	memset(&c, 0, sizeof(c));
	put(&c, 0xfffe0300);
	declare(&c, USAGE_POSITION, 0, RT_INPUT, 0); declare(&c, USAGE_TEXCOORD, 0, RT_INPUT, 1);
	declare(&c, USAGE_POSITION, 0, RT_OUTPUT, 0); declare(&c, USAGE_TEXCOORD, 0, RT_OUTPUT, 1);
	ins(&c, OP_MOV, 2, DST(RT_OUTPUT, 0, M_ALL), SRC(RT_INPUT, 0, XYZW));
	ins(&c, OP_MOV, 2, DST(RT_OUTPUT, 1, M_ALL), SRC(RT_INPUT, 1, XYZW));
	put(&c, 0x0000ffff);
	g_shader_problems += check_shader(c.t, c.n, "the shader that copies a depth buffer (vertices)", 0);
	if (FAILED(IDirect3DDevice9_CreateVertexShader(g_device, (const DWORD *)c.t, &g_copy_vs))) g_copy_vs = NULL;
	free(c.t);
	/* the depth, read from the depth buffer's texture, as its three bytes */
	memset(&c, 0, sizeof(c));
	put(&c, 0xffff0300);
	declare(&c, USAGE_TEXCOORD, 0, RT_INPUT, 0);
	ins(&c, OP_DCL, 2, 0x80000000u | (2u << 27), DST(RT_SAMPLER, 0, M_ALL));
	ins(&c, OP_TEX, 3, DST(RT_TEMP, 4, M_ALL), SRC(RT_INPUT, 0, XYZW), SRC(RT_SAMPLER, 0, XYZW));
	emit_depth_bytes(&c, SRC(RT_TEMP, 4, XXXX), 3, 0, 0);
	ins(&c, OP_MOV, 2, DST(RT_COLOROUT, 0, M_ALL), TEMP(3));
	put(&c, 0x0000ffff);
	g_shader_problems += check_shader(c.t, c.n, "the shader that copies a depth buffer (depth)", 0);
	if (FAILED(IDirect3DDevice9_CreatePixelShader(g_device, (const DWORD *)c.t, &g_copy_ps_depth))) { g_copy_ps_depth = NULL; dump_words("the shader that copies a depth buffer", c.t, c.n); }
	free(c.t);
	memset(&c, 0, sizeof(c));
	put(&c, 0xffff0300);
	ins(&c, OP_MOV, 2, DST(RT_COLOROUT, 0, M_ALL), SRC(RT_CONST, 0, XYZW));
	put(&c, 0x0000ffff);
	if (FAILED(IDirect3DDevice9_CreatePixelShader(g_device, (const DWORD *)c.t, &g_copy_ps_flat))) g_copy_ps_flat = NULL;
	free(c.t);
	if (FAILED(IDirect3DDevice9_CreateVertexDeclaration(g_device, elements, &g_copy_declaration))) g_copy_declaration = NULL;
	if (!(g_copy_vs && g_copy_ps_depth && g_copy_ps_flat && g_copy_declaration)) note("the shaders that copy a depth buffer for reading were not accepted by Direct3D 9; what reads the depth buffer (fog) is not drawn right");
	return g_copy_vs && g_copy_ps_depth && g_copy_ps_flat && g_copy_declaration;
}
static IDirect3DTexture9 *depth_copy_inner(target_entry *e);
static IDirect3DTexture9 *depth_copy(target_entry *e)
{
	gx_u64 t0 = tsc(), spent;
	IDirect3DTexture9 *r = depth_copy_inner(e);
	spent = tsc() - t0;
	g_ct[CT_DEPTHCOPY] += spent; g_ct_nested += spent;
	return r;
}
static IDirect3DTexture9 *depth_copy_inner(target_entry *e)
{
	IDirect3DDevice9 *d = g_device;
	D3DVIEWPORT9 viewport;
	float quad[4][8], constants[3][4], dx, dy;
	unsigned i, values;
	if (!e->texture || !copy_shaders()) return NULL;
	if (!e->copy)
	{
		if (FAILED(IDirect3DDevice9_CreateTexture(d, e->real_width, e->real_height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &e->copy, NULL))) { e->copy = NULL; SCALED_FAILED(0); return NULL; }
		if (FAILED(IDirect3DTexture9_GetSurfaceLevel(e->copy, 0, &e->copy_surface))) { IDirect3DTexture9_Release(e->copy); e->copy = NULL; e->copy_surface = NULL; return NULL; }
		e->stale = 1;
	}
	if (!e->stale) return e->copy;
	/* a quad over the whole surface, each pixel reading its own texel (Direct3D 9 puts the middle of a pixel half a pixel from where its texel is) */
	dx = 1.0f / e->real_width; dy = 1.0f / e->real_height;
	for (i = 0; i < 4; i++)
	{
		float u = (float)(i & 1), v = (float)(i >> 1);
		quad[i][0] = u * 2.0f - 1.0f - dx; quad[i][1] = 1.0f - v * 2.0f + dy; quad[i][2] = 0.5f; quad[i][3] = 1.0f;
		quad[i][4] = u; quad[i][5] = v; quad[i][6] = 0.0f; quad[i][7] = 1.0f;
	}
	viewport.X = 0; viewport.Y = 0; viewport.Width = e->real_width; viewport.Height = e->real_height; viewport.MinZ = 0.0f; viewport.MaxZ = 1.0f;
	ss_target(e->copy_surface);
	ss_depth(NULL);
	ss_viewport(&viewport);
	ss_rs(D3DRS_ALPHATESTENABLE, FALSE); ss_rs(D3DRS_ALPHABLENDENABLE, FALSE);
	ss_rs(D3DRS_ZENABLE, D3DZB_FALSE); ss_rs(D3DRS_ZWRITEENABLE, FALSE);
	ss_rs(D3DRS_STENCILENABLE, FALSE); ss_rs(D3DRS_CULLMODE, D3DCULL_NONE);
	ss_rs(D3DRS_FILLMODE, D3DFILL_SOLID); ss_rs(D3DRS_SCISSORTESTENABLE, FALSE);
	ss_rs(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
	ss_vs(g_copy_vs); ss_declaration(g_copy_declaration); ss_ps(g_copy_ps_depth);
	depth_bytes_constants(constants);
	ss_constants(1, 0, &constants[0][0], 3);
	ss_texture(0, (IDirect3DBaseTexture9 *)e->texture);
	ss_sampler(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); ss_sampler(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
	ss_sampler(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT); ss_sampler(0, D3DSAMP_MINFILTER, D3DTEXF_POINT); ss_sampler(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	for (i = 1; i < 4; i++) ss_texture(i, NULL);
	IDirect3DDevice9_DrawPrimitiveUP(d, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));
	g_depth_copy_passes++;
	/* the stencil values, into blue: only where the stencil buffer holds the value */
	ss_texture(0, NULL);
	ss_depth(e->surface);
	ss_ps(g_copy_ps_flat);
	ss_rs(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_BLUE);
	ss_rs(D3DRS_STENCILENABLE, TRUE); ss_rs(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
	ss_rs(D3DRS_STENCILMASK, 255); ss_rs(D3DRS_STENCILWRITEMASK, 0);
	ss_rs(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP); ss_rs(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP); ss_rs(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
	values = e->stencil_any ? 256 : e->stencil_count;
	if (e->stencil_any) { static int told; if (!told) { told = 1; note("the stencil buffer is read back after being counted up or down: all 256 values are looked for, which is slow"); } }
	for (i = 0; i < values; i++)
	{
		unsigned value = e->stencil_any ? i : e->stencil_values[i];
		if (!value) continue;                                 /* blue is zero already */
		constants[0][0] = 0.0f; constants[0][1] = 0.0f; constants[0][2] = value / 255.0f; constants[0][3] = 0.0f;
		ss_constants(1, 0, &constants[0][0], 1);
		ss_rs(D3DRS_STENCILREF, value);
		IDirect3DDevice9_DrawPrimitiveUP(d, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));
		g_depth_copy_passes++;
	}
	ss_rs(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
	e->stale = 0;
	g_depth_copies++; g_targets_changed = 1;
	if (FRAME_TRACE) h2n_log("       the depth buffer %p is copied for reading as a picture (%u stencil value%s looked for)\n", e->memory, values, values == 1 ? "" : "s");
	return e->copy;
}

/* ---- HUD sheets enlarged on the GPU (Direct3D 9Ex). The CPU's 4x cubic took 30 ms for a 256x256 sheet and 120 ms for
 * a 512x512 one, in the middle of a frame. The same work as shaders (gfx_hud_shaders.h, scripts/gen_hud_shaders.py):
 *   1. the decoded sheet (what the CPU path enlarges, and what the hi-res files are keyed by) into the top-left of a
 *      512x512 scratch texture;
 *   2. hud_enlarge: the alpha-weighted Catmull-Rom 4x of hud_enlarge_body, into a 2048x2048 scratch target;
 *   3. hud_down twice: the 2x and 1x mip levels, as hud_mip_down makes them (alpha-weighted 2x2 boxes);
 *   4. the 4x and 2x results copied into the sheet's own texture (a render target with 3 levels; a level cannot be
 *      read while the level under it is drawn, hence the scratch targets).
 * Done from texture_for, inside a draw: the state goes through the state cache and g_targets_changed makes the draw
 * set its own target again, as for the depth copies. H2N_HUDGPU=0 turns it off (the CPU's enlarge). ---- */
#include "gfx_hud_shaders.h"
#define HUD_GPU_SOURCE 512u
static IDirect3DPixelShader9 *g_hud_enlarge_ps, *g_hud_down_ps;
static IDirect3DTexture9 *g_hud_scratch[3];        /* the source (512), the 4x (2048) and the 2x (1024) */
static IDirect3DSurface9 *g_hud_scratch_surface[3];
static int hud_gpu_ready(void)
{
	static int tried, ok;
	static const unsigned size[3] = { HUD_GPU_SOURCE, HUD_GPU_SOURCE * 4, HUD_GPU_SOURCE * 2 };
	unsigned i;
	if (tried) return ok;
	tried = 1;
	if (!g_ex || !h2n_env_int("H2N_HUDGPU", 1) || !copy_shaders()) return 0;
	g_shader_problems += check_shader((const unsigned *)g_hud_enlarge_ps_code, sizeof(g_hud_enlarge_ps_code) / 4, "the HUD enlarge shader", 0);
	g_shader_problems += check_shader((const unsigned *)g_hud_down_ps_code, sizeof(g_hud_down_ps_code) / 4, "the HUD mip shader", 0);
	if (FAILED(IDirect3DDevice9_CreatePixelShader(g_device, g_hud_enlarge_ps_code, &g_hud_enlarge_ps))) g_hud_enlarge_ps = NULL;
	if (FAILED(IDirect3DDevice9_CreatePixelShader(g_device, g_hud_down_ps_code, &g_hud_down_ps))) g_hud_down_ps = NULL;
	ok = g_hud_enlarge_ps && g_hud_down_ps;
	for (i = 0; ok && i < 3; i++)
	{
		if (FAILED(IDirect3DDevice9_CreateTexture(g_device, size[i], size[i], 1, i ? D3DUSAGE_RENDERTARGET : 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_hud_scratch[i], NULL)))
		{ g_hud_scratch[i] = NULL; ok = 0; break; }
		if (FAILED(IDirect3DTexture9_GetSurfaceLevel(g_hud_scratch[i], 0, &g_hud_scratch_surface[i]))) { g_hud_scratch_surface[i] = NULL; ok = 0; }
	}
	if (!ok)
	{
		for (i = 0; i < 3; i++)
		{
			if (g_hud_scratch_surface[i]) { IDirect3DSurface9_Release(g_hud_scratch_surface[i]); g_hud_scratch_surface[i] = NULL; }
			if (g_hud_scratch[i]) { IDirect3DTexture9_Release(g_hud_scratch[i]); g_hud_scratch[i] = NULL; }
		}
		if (g_hud_enlarge_ps) { IDirect3DPixelShader9_Release(g_hud_enlarge_ps); g_hud_enlarge_ps = NULL; }
		if (g_hud_down_ps) { IDirect3DPixelShader9_Release(g_hud_down_ps); g_hud_down_ps = NULL; }
		note("HUD sheets: the GPU enlarge could not be set up - they are enlarged on the CPU");
		return 0;
	}
	note("HUD sheets: enlarged on the GPU");
	return 1;
}
/* one pass: a quad over (0,0)-(vw,vh) of target, texcoords 0..tu, 0..tv (in source texels: the shaders divide) */
static void hud_gpu_pass(IDirect3DSurface9 *target, unsigned vw, unsigned vh, IDirect3DTexture9 *source, unsigned tw, unsigned th,
	float tu, float tv, IDirect3DPixelShader9 *ps, float packed, const float *clamp4)
{
	D3DVIEWPORT9 viewport;
	float quad[4][8], c[2][4], dx = 1.0f / vw, dy = 1.0f / vh;
	unsigned i;
	for (i = 0; i < 4; i++)
	{
		float u = (float)(i & 1), v = (float)(i >> 1);
		quad[i][0] = u * 2.0f - 1.0f - dx; quad[i][1] = 1.0f - v * 2.0f + dy; quad[i][2] = 0.5f; quad[i][3] = 1.0f;
		quad[i][4] = u * tu; quad[i][5] = v * tv; quad[i][6] = 0.0f; quad[i][7] = 1.0f;
	}
	ss_target(target);
	viewport.X = 0; viewport.Y = 0; viewport.Width = vw; viewport.Height = vh; viewport.MinZ = 0.0f; viewport.MaxZ = 1.0f;
	ss_viewport(&viewport);
	ss_ps(ps);
	ss_texture(0, (IDirect3DBaseTexture9 *)source);
	c[0][0] = 1.0f / tw; c[0][1] = 1.0f / th; c[0][2] = 0.0f; c[0][3] = 0.0f;
	c[1][0] = packed; c[1][1] = 1.0f; c[1][2] = 0.0f; c[1][3] = 0.0f;
	ss_constants(1, 0, &c[0][0], 2);
	if (clamp4) ss_constants(1, 9, clamp4, 1);
	IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));
}
static IDirect3DTexture9 *hud_enlarge_gpu(const unsigned char *bgra, unsigned width, unsigned height)
{
	IDirect3DDevice9 *d = g_device;
	IDirect3DTexture9 *out = NULL;
	IDirect3DSurface9 *sys = NULL, *level[3] = { NULL, NULL, NULL };
	D3DLOCKED_RECT lock;
	POINT at = { 0, 0 };
	RECT r;
	unsigned i, y, hidden = 0, w4 = width * 4, h4 = height * 4;
	float packed, clamp4[4];
	int ok = 0;
	if (!width || !height || width > HUD_GPU_SOURCE || height > HUD_GPU_SOURCE || !hud_gpu_ready()) return NULL;
	for (i = 0; i < width * height; i++)
		if (!bgra[i * 4 + 3] && (bgra[i * 4] | bgra[i * 4 + 1] | bgra[i * 4 + 2])) hidden++;
	packed = hidden * 50u >= width * height ? 1.0f : 0.0f;      /* as hud_enlarge_body and hud_store decide it */
	/* 1. the sheet into the source scratch */
	if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(d, width, height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL))) return NULL;
	if (FAILED(IDirect3DSurface9_LockRect(sys, &lock, NULL, 0))) { IDirect3DSurface9_Release(sys); return NULL; }
	for (y = 0; y < height; y++) memcpy((unsigned char *)lock.pBits + (size_t)y * (unsigned)lock.Pitch, bgra + (size_t)y * width * 4, (size_t)width * 4);
	IDirect3DSurface9_UnlockRect(sys);
	if (FAILED(IDirect3DDevice9_UpdateSurface(d, sys, NULL, g_hud_scratch_surface[0], &at))) { IDirect3DSurface9_Release(sys); return NULL; }
	IDirect3DSurface9_Release(sys);
	if (FAILED(IDirect3DDevice9_CreateTexture(d, w4, h4, HUD_MIPS, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &out, NULL))) return NULL;
	for (i = 0; i < HUD_MIPS; i++)
		if (FAILED(IDirect3DTexture9_GetSurfaceLevel(out, i, &level[i]))) { level[i] = NULL; goto done; }
	/* the state for all the passes (as depth_copy sets it) */
	ss_depth(NULL);
	ss_rs(D3DRS_ALPHATESTENABLE, FALSE); ss_rs(D3DRS_ALPHABLENDENABLE, FALSE);
	ss_rs(D3DRS_ZENABLE, D3DZB_FALSE); ss_rs(D3DRS_ZWRITEENABLE, FALSE);
	ss_rs(D3DRS_STENCILENABLE, FALSE); ss_rs(D3DRS_CULLMODE, D3DCULL_NONE);
	ss_rs(D3DRS_FILLMODE, D3DFILL_SOLID); ss_rs(D3DRS_SCISSORTESTENABLE, FALSE);
	ss_rs(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
	ss_vs(g_copy_vs); ss_declaration(g_copy_declaration);
	ss_sampler(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); ss_sampler(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
	ss_sampler(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT); ss_sampler(0, D3DSAMP_MINFILTER, D3DTEXF_POINT); ss_sampler(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
	for (i = 1; i < 4; i++) ss_texture(i, NULL);
	g_targets_changed = 1;                 /* the draw that asked for this sets its own target again */
	/* 2. 4x, edges clamped to the sheet's own texels */
	clamp4[0] = 0.5f / HUD_GPU_SOURCE; clamp4[1] = (width - 0.5f) / HUD_GPU_SOURCE;
	clamp4[2] = 0.5f / HUD_GPU_SOURCE; clamp4[3] = (height - 0.5f) / HUD_GPU_SOURCE;
	hud_gpu_pass(g_hud_scratch_surface[1], w4, h4, g_hud_scratch[0], HUD_GPU_SOURCE, HUD_GPU_SOURCE, (float)width, (float)height, g_hud_enlarge_ps, packed, clamp4);
	r.left = 0; r.top = 0; r.right = (LONG)w4; r.bottom = (LONG)h4;
	if (FAILED(IDirect3DDevice9_StretchRect(d, g_hud_scratch_surface[1], &r, level[0], NULL, D3DTEXF_NONE))) goto done;
	/* 3. 2x and 1x */
	hud_gpu_pass(g_hud_scratch_surface[2], width * 2, height * 2, g_hud_scratch[1], HUD_GPU_SOURCE * 4, HUD_GPU_SOURCE * 4, (float)w4, (float)h4, g_hud_down_ps, packed, NULL);
	r.right = (LONG)(width * 2); r.bottom = (LONG)(height * 2);
	if (FAILED(IDirect3DDevice9_StretchRect(d, g_hud_scratch_surface[2], &r, level[1], NULL, D3DTEXF_NONE))) goto done;
	hud_gpu_pass(level[2], width, height, g_hud_scratch[2], HUD_GPU_SOURCE * 2, HUD_GPU_SOURCE * 2, (float)(width * 2), (float)(height * 2), g_hud_down_ps, packed, NULL);
	ok = 1;
done:
	ss_target(g_hud_scratch_surface[2]);   /* (the cache must not keep the address of a surface released below) */
	ss_texture(0, NULL);
	for (i = 0; i < HUD_MIPS; i++) if (level[i]) IDirect3DSurface9_Release(level[i]);
	if (!ok)
	{
		static unsigned told;
		if (told++ < 3) note("HUD sheet %ux%u: the GPU enlarge failed - enlarged on the CPU", width, height);
		IDirect3DTexture9_Release(out);
		return NULL;
	}
	return out;
}

/* ================================================================ what the game draws into ==== */
/* (s11a) Shadow Quality (H2N_SHADOWRES: 512 the Xbox's, 1024, 2048, 4096 for its 512x512): a light's shadow map is made
 * at that size whatever the render scale (2048 when not set); 0: as the render scale makes every surface. */
static int g_shadow_res = -1;
void __cdecl gx_shadow_live(void) { g_shadow_res = -1; }
static float shadow_factor(const gx_surface *s)
{
	static int told;
	int size;
	if (g_shadow_res < 0) { g_shadow_res = h2n_env_int("H2N_SHADOWRES", 2048); h2n_log("       picture: Shadow Quality %d%s\n", g_shadow_res, g_shadow_res >= 256 ? " (a light's 512x512 shadow map is made at that size)" : " (shadow maps follow the render scale)"); }
	size = g_shadow_res;
	if (size < 256 || size > 8192 || s->width != s->height) return 0.0f;
	if (!told) { told = 1; note("a light's shadow map %ux%u is made %dx%d (Shadow Quality)", s->width, s->height, size * (int)s->width / 512, size * (int)s->height / 512); }
	return (float)size / 512.0f;
}
static target_entry *target_for(const gx_surface *s, int depth, int shadow)
{
	target_entry *e = NULL, *oldest = NULL;
	unsigned i, others = 0;
	HRESULT hr;
	float sx = g_sx, sy = g_sy, k = shadow ? shadow_factor(s) : 0.0f;
	if (k > 0.0f) { if (k > g_scale_most) k = g_scale_most; sx = sy = k; }
	/* (s10g) the surface of this memory, size and kind, if there is one; four kinds or sizes of one memory at most are kept */
	for (i = 0; i < TARGET_SLOTS; i++)
	{
		target_entry *c = &g_targets[i];
		if (c->memory != s->memory) continue;
		if (c->width == s->width && c->height == s->height && c->depth == (unsigned)depth)
		{
			if (c->sx == sx && c->sy == sy) { e = c; break; }
			/* a shadow map bound as an ordinary depth buffer: kept, when it is at least as large as what it goes with */
			if (depth && !shadow && c->shadow && c->real_width >= scaled(s->width, sx) && c->real_height >= scaled(s->height, sy)) { e = c; break; }
			/* made at other factors (a shadow map size or render scale changed, or this memory drawn as a shadow map and as
			   an ordinary surface): made again at these */
			if (c == g_scene_color) g_scene_color = NULL;
			if (c == g_scene_depth) g_scene_depth = NULL;
			target_release(c);
			continue;
		}
		others++;
		if (!oldest || c->stamp < oldest->stamp) oldest = c;
	}
	if (e) { e->stamp = ++g_target_stamp; return e; }
	if (others >= 4 && oldest && oldest->stamp <= g_frame_stamp && oldest != g_scene_color && oldest != g_scene_depth) target_release(oldest);
	for (i = 0; i < TARGET_SLOTS && g_targets[i].memory; i++) { }
	if (i == TARGET_SLOTS)
	{
		/* all taken: the one drawn into longest ago goes, if that was before this frame */
		target_entry *lru = NULL;
		for (i = 0; i < TARGET_SLOTS; i++) if (!lru || g_targets[i].stamp < lru->stamp) lru = &g_targets[i];
		if (!lru || lru->stamp > g_frame_stamp || lru == g_scene_color || lru == g_scene_depth) { note("more than %u surfaces are being drawn into; the newest is left out", TARGET_SLOTS); return NULL; }
		target_release(lru);
		i = (unsigned)(lru - g_targets);
	}
	e = &g_targets[i];
	e->stamp = ++g_target_stamp;
	g_targets_made++; g_hx_targets++;
	e->memory = s->memory; e->width = s->width; e->height = s->height; e->depth = (unsigned)depth;
	e->sx = sx; e->sy = sy; e->shadow = (unsigned char)(k > 0.0f);
	e->real_width = scaled(s->width, sx); e->real_height = scaled(s->height, sy);
	if (depth)
	{
		static int plain;
		hr = plain ? E_FAIL : SCALE_REFUSED ? (HRESULT)0x8876017CL : IDirect3DDevice9_CreateTexture(g_device, e->real_width, e->real_height, 1, D3DUSAGE_DEPTHSTENCIL, FORMAT_INTZ, D3DPOOL_DEFAULT, &e->texture, NULL);
		if (SUCCEEDED(hr)) hr = IDirect3DTexture9_GetSurfaceLevel(e->texture, 0, &e->surface);
		if (FAILED(hr))
		{
			if (e->texture) { IDirect3DTexture9_Release(e->texture); e->texture = NULL; }
			if ((g_sx > 1.0f || g_sy > 1.0f) && NO_MEMORY(hr)) SCALED_FAILED(hr);   /* (s10z) no memory for one this large is not "this device has none" */
			else if (!plain) { plain = 1; note("this graphics device has no depth buffer that can be read as a texture (INTZ, %08lx); what reads the depth buffer (fog) is not drawn right", (unsigned long)hr); }
			hr = SCALE_REFUSED ? (HRESULT)0x8876017CL : IDirect3DDevice9_CreateDepthStencilSurface(g_device, e->real_width, e->real_height, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE, &e->surface, NULL);
		}
		e->stale = 1; e->stencil_count = 0; e->stencil_any = 1;      /* nothing is known of what a new buffer holds */
	}
	else
	{
		hr = SCALE_REFUSED ? (HRESULT)0x8876017CL : IDirect3DDevice9_CreateTexture(g_device, e->real_width, e->real_height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &e->texture, NULL);
		if (SUCCEEDED(hr)) hr = IDirect3DTexture9_GetSurfaceLevel(e->texture, 0, &e->surface);
		if (SUCCEEDED(hr)) IDirect3DDevice9_ColorFill(g_device, e->surface, NULL, 0);
	}
	if (FAILED(hr)) { SCALED_FAILED(hr); note("a %ux%u %s surface could not be created at %ux%u (%08lx)", s->width, s->height, depth ? "depth" : "colour", e->real_width, e->real_height, (unsigned long)hr); memset(e, 0, sizeof(*e)); return NULL; }
	if (g_trace) h2n_log("       picture: new %s surface %ux%u for the game's memory %p\n", depth ? "depth" : "colour", s->width, s->height, s->memory);
	return e;
}
/* (s10g) A depth-only pass - a light's shadow map: the console's colour surface set at the depth buffer's own memory, with
 * colour writes off, so only the depth is written there. That memory's surface is the depth buffer; Direct3D 9 still wants
 * a colour target, which gets a scratch surface of the same size, kept and never read. (Until s10f the colour and the depth
 * of one memory each took the other's place, so both were made again for every draw of the pass, and its depth was lost
 * from one draw to the next.) */
static target_entry g_scratch_color;
static target_entry *scratch_color(unsigned real_width, unsigned real_height)
{
	target_entry *e = &g_scratch_color;
	if (e->surface && e->real_width == real_width && e->real_height == real_height) return e;
	if (e->surface) { IDirect3DSurface9_Release(e->surface); e->surface = NULL; }
	{
		static const D3DFORMAT formats[3] = { (D3DFORMAT)MAKEFOURCC('N', 'U', 'L', 'L'), D3DFMT_R5G6B5, D3DFMT_A8R8G8B8 };   /* the drivers' "no colour" surface first */
		unsigned f;
		for (f = 0; f < 3 && !e->surface; f++)
			if (FAILED(IDirect3DDevice9_CreateRenderTarget(g_device, real_width, real_height, formats[f], D3DMULTISAMPLE_NONE, 0, FALSE, &e->surface, NULL))) e->surface = NULL;
	}
	if (!e->surface) { note("a %ux%u scratch colour surface for a depth-only pass could not be made", real_width, real_height); return NULL; }
	e->real_width = real_width; e->real_height = real_height;
	g_targets_made++; g_hx_targets++;
	return e;
}
static int set_targets(const gx_state *s)
{
	target_entry *color, *depth = NULL;
	if (s->target.memory && s->target.memory == s->depth.memory)
	{
		gx_surface d = s->depth;
		if (d.width < s->target.width) d.width = s->target.width;
		if (d.height < s->target.height) d.height = s->target.height;
		depth = target_for(&d, 1, 1);
		color = depth && depth->surface ? scratch_color(depth->real_width, depth->real_height) : NULL;
		g_color_target = color; g_depth_target = depth;
		if (!color || !depth) return 0;
		g_cur_sx = depth->sx; g_cur_sy = depth->sy;
		ss_target(color->surface);
		ss_depth(depth->surface);
		return 1;
	}
	color = s->target.memory ? target_for(&s->target, 0, 0) : NULL;
	g_color_target = color; g_depth_target = NULL;
	if (!color || !color->surface) return 0;
	g_cur_sx = color->sx; g_cur_sy = color->sy;
	if (s->depth.memory)
	{
		gx_surface d = s->depth;
		if (d.width < s->target.width) d.width = s->target.width;
		if (d.height < s->target.height) d.height = s->target.height;
		depth = target_for(&d, 1, 0);
	}
	g_depth_target = depth;
	ss_target(color->surface);
	ss_depth(depth ? depth->surface : NULL);
	return 1;
}

/* ================================================================ state ==== */
static DWORD blend_factor(unsigned v)
{
	switch (v)
	{
	case 0: return D3DBLEND_ZERO; case 1: return D3DBLEND_ONE;
	case 0x300: return D3DBLEND_SRCCOLOR; case 0x301: return D3DBLEND_INVSRCCOLOR; case 0x302: return D3DBLEND_SRCALPHA; case 0x303: return D3DBLEND_INVSRCALPHA;
	case 0x304: return D3DBLEND_DESTALPHA; case 0x305: return D3DBLEND_INVDESTALPHA; case 0x306: return D3DBLEND_DESTCOLOR; case 0x307: return D3DBLEND_INVDESTCOLOR;
	case 0x308: return D3DBLEND_SRCALPHASAT;
	case 0x8001: case 0x8003: return D3DBLEND_BLENDFACTOR; case 0x8002: case 0x8004: return D3DBLEND_INVBLENDFACTOR;
	}
	return D3DBLEND_ONE;
}
static DWORD blend_operation(unsigned v)
{
	switch (v) { case 0x800a: case 0xf005: return D3DBLENDOP_SUBTRACT; case 0x800b: case 0xf004: return D3DBLENDOP_REVSUBTRACT; case 0x8007: return D3DBLENDOP_MIN; case 0x8008: return D3DBLENDOP_MAX; }
	return D3DBLENDOP_ADD;
}
static DWORD compare(unsigned v) { return v >= 0x200 && v <= 0x207 ? v - 0x200 + 1 : D3DCMP_ALWAYS; }
static DWORD stencil_operation(unsigned v)
{
	switch (v) { case 0: return D3DSTENCILOP_ZERO; case 0x1e01: return D3DSTENCILOP_REPLACE; case 0x1e02: return D3DSTENCILOP_INCRSAT; case 0x1e03: return D3DSTENCILOP_DECRSAT;
		case 0x150a: return D3DSTENCILOP_INVERT; case 0x8507: return D3DSTENCILOP_INCR; case 0x8508: return D3DSTENCILOP_DECR; }
	return D3DSTENCILOP_KEEP;
}
static DWORD address_mode(unsigned v) { return v == 1 ? D3DTADDRESS_WRAP : v == 2 ? D3DTADDRESS_MIRROR : v == 4 ? D3DTADDRESS_BORDER : D3DTADDRESS_CLAMP; }
static DWORD filter_mode(unsigned v, int mip) { return v == 0 ? (mip ? D3DTEXF_NONE : D3DTEXF_POINT) : v == 1 ? D3DTEXF_POINT : mip ? D3DTEXF_LINEAR : v == 3 ? D3DTEXF_ANISOTROPIC : D3DTEXF_LINEAR; }
/* ---- (s11a) Anisotropic Filtering (PC Options, settings.ini anisotropic_filtering, H2N_ANISO: 0/1 off, 2 to 16) ----
 * The Xbox game asks for none, so floors, walls and terrain seen at a grazing angle blur toward their smaller mip
 * levels. Given, at most the graphics card's most, to a stage's 2D texture with mip levels that the game filters
 * linearly at its own coordinates. Left as the game has them (as OpenCE does): pictures the game drew (one level), the
 * screen copies (texel-addressed), palettized and signed textures, and every bump or normal map - a texture a later
 * stage reads as a vector (bump environment and dot product modes), or one the combiners take into a dot product
 * expanded to -1..1. A normal map's finer levels at a grazing angle turn each texel's normal, and the light and the
 * reflections it bends speckle the floors with single bright pixels that anti-aliasing cannot smooth. */
DWORD h2n_aniso_most = 16;                      /* the device's MaxAnisotropy (gx_open) */
#define g_aniso_most h2n_aniso_most
static int g_aniso = -1;
static unsigned g_aniso_draws;
static int aniso_wanted(void)
{
	if (g_aniso < 0)
	{
		int want = h2n_env_int("H2N_ANISO", 0);
		g_aniso = want < 2 ? 1 : want > (int)g_aniso_most ? (int)g_aniso_most : want;
		h2n_log("       picture: anisotropic filtering %s (H2N_ANISO=%d; the graphics card's most %lux)\n", g_aniso > 1 ? "on" : "off", want, (unsigned long)g_aniso_most);
		if (g_aniso > 1) h2n_log("       picture: anisotropic filtering %dx on the surfaces' textures (not bump or normal maps, nor what the game draws)\n", g_aniso);
	}
	return g_aniso;
}
void __cdecl gx_aniso_live(void) { g_aniso = -1; g_aniso_draws = 0; }
/* a stage that reads its 2D texture at its own coordinates */
static int aniso_stage_plain(const pixel_key *k, unsigned i)
{
	return k->kind[i] == 1 && !k->shadow[i] && (!k->combiners || ((k->texture_modes >> (5 * i)) & 31) == 1);
}
/* the stages whose texture is read as a vector: a bump or a normal map */
static unsigned aniso_vectors(const pixel_key *k)
{
	unsigned skip = 0, j, b, n;
	if (!k->combiners) return 0;
	for (j = 1; j < 4; j++)
	{
		unsigned mode = (k->texture_modes >> (5 * j)) & 31, input = j == 2 ? (k->input_texture >> 16) & 15 : j == 3 ? (k->input_texture >> 20) & 15 : 0;
		if (input >= j) input = 0;
		if (mode >= 6 && mode <= 0x12) skip |= 1u << input;          /* bump environment map, BRDF, dot products, dependent reads */
	}
	n = k->combiner_count & 15;
	if (n > 8) n = 8;
	for (j = 0; j < n; j++)
	{
		unsigned flags = k->rgb_outputs[j] >> 12, in = k->rgb_inputs[j];
		for (b = 0; b < 4; b++)
		{
			unsigned input = (in >> (24 - 8 * b)) & 255, reg = input & 15, mapping = (input >> 5) & 7;
			if (!(b < 2 ? flags & 2 : flags & 1)) continue;             /* AB or CD is a dot product */
			if (reg >= 8 && reg <= 11 && !(input & 0x10) && mapping >= 2) skip |= 1u << (reg - 8);   /* a texture's colour, expanded or signed */
		}
	}
	return skip;
}
static void color_vector(unsigned color, float *v)
{
	v[0] = ((color >> 16) & 255) / 255.0f; v[1] = ((color >> 8) & 255) / 255.0f; v[2] = (color & 255) / 255.0f; v[3] = (color >> 24) / 255.0f;
}

static void apply_state(const gx_state *s)
{
	IDirect3DDevice9 *d = g_device;
	D3DVIEWPORT9 viewport;
	DWORD mask = ((s->color_mask >> 16) & 1 ? D3DCOLORWRITEENABLE_RED : 0) | ((s->color_mask >> 8) & 1 ? D3DCOLORWRITEENABLE_GREEN : 0)
		| (s->color_mask & 1 ? D3DCOLORWRITEENABLE_BLUE : 0) | ((s->color_mask >> 24) & 1 ? D3DCOLORWRITEENABLE_ALPHA : 0);
	viewport.X = s->viewport_x; viewport.Y = s->viewport_y; viewport.Width = s->viewport_width; viewport.Height = s->viewport_height; viewport.MinZ = 0.0f; viewport.MaxZ = 1.0f;
	if (viewport.X + viewport.Width > s->target.width) viewport.Width = s->target.width > viewport.X ? s->target.width - viewport.X : 1;
	if (viewport.Y + viewport.Height > s->target.height) viewport.Height = s->target.height > viewport.Y ? s->target.height - viewport.Y : 1;
	{	/* (s11a) at the bound surface's factors, each edge rounded as the surface's size is */
		unsigned x1 = scaled(viewport.X + viewport.Width, g_cur_sx), y1 = scaled(viewport.Y + viewport.Height, g_cur_sy);
		viewport.X = viewport.X ? scaled(viewport.X, g_cur_sx) : 0; viewport.Y = viewport.Y ? scaled(viewport.Y, g_cur_sy) : 0;
		viewport.Width = x1 > viewport.X ? x1 - viewport.X : 1; viewport.Height = y1 > viewport.Y ? y1 - viewport.Y : 1;
	}
	ss_viewport(&viewport);
	ss_rs(D3DRS_ALPHATESTENABLE, s->alpha_test != 0);
	ss_rs(D3DRS_ALPHAFUNC, compare(s->alpha_func));
	ss_rs(D3DRS_ALPHAREF, s->alpha_ref & 255);
	ss_rs(D3DRS_ALPHABLENDENABLE, s->blend != 0);
	ss_rs(D3DRS_SRCBLEND, blend_factor(s->blend_source));
	ss_rs(D3DRS_DESTBLEND, blend_factor(s->blend_destination));
	ss_rs(D3DRS_BLENDOP, blend_operation(s->blend_op));
	ss_rs(D3DRS_BLENDFACTOR, s->blend_color);
	ss_rs(D3DRS_COLORWRITEENABLE, mask);
	ss_rs(D3DRS_ZENABLE, s->z_enable && s->depth.memory ? D3DZB_TRUE : D3DZB_FALSE);
	ss_rs(D3DRS_ZWRITEENABLE, s->z_write != 0);
	ss_rs(D3DRS_ZFUNC, compare(s->z_func));
	ss_rs(D3DRS_STENCILENABLE, s->stencil != 0 && s->depth.memory);
	ss_rs(D3DRS_STENCILFUNC, compare(s->stencil_func));
	ss_rs(D3DRS_STENCILREF, s->stencil_ref);
	ss_rs(D3DRS_STENCILMASK, s->stencil_mask);
	ss_rs(D3DRS_STENCILWRITEMASK, s->stencil_write_mask);
	ss_rs(D3DRS_STENCILFAIL, stencil_operation(s->stencil_fail));
	ss_rs(D3DRS_STENCILZFAIL, stencil_operation(s->stencil_zfail));
	ss_rs(D3DRS_STENCILPASS, stencil_operation(s->stencil_pass));
	ss_rs(D3DRS_CULLMODE, s->cull == 0x900 ? D3DCULL_CW : s->cull == 0x901 ? D3DCULL_CCW : D3DCULL_NONE);
	{
		static int test = -1;
		if (test < 0) test = h2n_env_int("H2N_GFXTEST", 0);
		if (test & 1) ss_rs(D3DRS_ZENABLE, D3DZB_FALSE);
		if (test & 2) ss_rs(D3DRS_STENCILENABLE, FALSE);
		if (test & 4) ss_rs(D3DRS_CULLMODE, D3DCULL_NONE);
	}
	ss_rs(D3DRS_FILLMODE, s->fill == 0x1b00 ? D3DFILL_POINT : s->fill == 0x1b01 ? D3DFILL_WIREFRAME : D3DFILL_SOLID);
	ss_rs(D3DRS_SHADEMODE, s->shade == 0x1d00 ? D3DSHADE_FLAT : D3DSHADE_GOURAUD);
	if (s->scissor_on)
	{
		RECT r;
		r.left = (LONG)(s->scissor[0] * g_cur_sx + 0.5f); r.top = (LONG)(s->scissor[1] * g_cur_sy + 0.5f); r.right = (LONG)(s->scissor[2] * g_cur_sx + 0.5f); r.bottom = (LONG)(s->scissor[3] * g_cur_sy + 0.5f);
		ss_scissor(&r);
	}
	ss_rs(D3DRS_SCISSORTESTENABLE, s->scissor_on != 0);
}

/* ================================================================ drawing ==== */
static float *g_vertices;
static unsigned g_remap_stamp[65536], g_remap_generation, g_remap_capacity, g_remapped_draws;   /* (s10f) see gx_draw */
static double g_converted_vertices, g_range_vertices;                 /* (s10f) a frame's vertices converted, and what the draws' index ranges span */
static unsigned short g_remap_index[65536], *g_remap_order;
static unsigned g_vertex_capacity;
static unsigned short *g_indices;
static unsigned g_index_capacity;
static unsigned g_draws, g_draws_skipped;

static void decode_attribute(float *out, const unsigned char *p, unsigned type)
{
	unsigned count = type >> 4, kind = type & 15, i;
	float f[4];
	short h[4];
	out[0] = 0.0f; out[1] = 0.0f; out[2] = 0.0f; out[3] = 1.0f;
	switch (kind)
	{
	case 2:
		if (count == 7) { memcpy(f, p, 12); out[0] = f[0]; out[1] = f[1]; out[3] = f[2]; }
		else { if (count > 4) count = 4; memcpy(f, p, count * 4); for (i = 0; i < count; i++) out[i] = f[i]; }
		break;
	case 0: out[0] = p[2] * (1.0f / 255.0f); out[1] = p[1] * (1.0f / 255.0f); out[2] = p[0] * (1.0f / 255.0f); out[3] = p[3] * (1.0f / 255.0f); break;   /* (multiplies: a divide each was a third of decoding) */
	case 5: if (count > 4) count = 4; memcpy(h, p, count * 2); for (i = 0; i < count; i++) out[i] = (float)h[i]; break;
	case 1: if (count > 4) count = 4; memcpy(h, p, count * 2); for (i = 0; i < count; i++) out[i] = h[i] < -32767 ? -1.0f : h[i] * (1.0f / 32767.0f); break;
	case 4: if (count > 4) count = 4; for (i = 0; i < count; i++) out[i] = p[i] * (1.0f / 255.0f); break;
	case 6:
	{
		unsigned v;
		int x, y, z;
		memcpy(&v, p, 4);
		x = (int)(v << 21) >> 21; y = (int)(v << 10) >> 21; z = (int)v >> 22;
		out[0] = x < -1023 ? -1.0f : x * (1.0f / 1023.0f); out[1] = y < -1023 ? -1.0f : y * (1.0f / 1023.0f); out[2] = z < -511 ? -1.0f : z * (1.0f / 511.0f);
		break;
	}
	}
}

/* ================================================================ vertex cache ==== */
/* Every draw used to decode each vertex it uses from the game's packed formats into floats and hand them over with
 * DrawPrimitiveUP (copied again by Direct3D): ~100,000 vertices and 2-4 ms a frame, though most of a level's geometry
 * never changes. Now the floats are kept in a vertex buffer per layout and source (the vertex program's inputs and the
 * attributes' addresses, strides and types), with a copy of the source bytes they came from. Each draw compares the
 * bytes of just the vertices it uses with that copy (memcmp: far cheaper than decoding) - so memory the game fills
 * again, even between two draws of one frame, is always seen - decodes again only those that differ, and draws from the
 * buffer. A buffer that keeps changing (particles) goes back to the old way for a while. Managed pool (survives a reset);
 * the indices go through one dynamic index buffer. Not on a 9Ex device. H2N_VCACHE=0 = off; H2N_VCACHE_MB = budget. */
typedef struct vc_stream { const unsigned char *base; unsigned stride, elem; unsigned char *shadow; } vc_stream;
typedef struct vc_entry
{
	unsigned key, inputs, stride, lo, hi, streams;
	unsigned slot[16], atype[16], astride[16];
	const unsigned char *aptr[16];
	vc_stream s[16];
	unsigned char astream[16];
	IDirect3DVertexBuffer9 *vb;
	unsigned bytes, used_frame, change_frame, change_frames, dynamic_until;
	unsigned ww;                        /* (ww) its streams made read-only just before they were last found the same as the copy (0: not) */
	struct vc_entry *next;
} vc_entry;
#define VC_BUCKETS 4096
static vc_entry *g_vc[VC_BUCKETS];
static int g_vc_on = -1;
static unsigned g_vc_budget, g_vc_bytes, g_vc_entries, g_vc_evict_frame;
static IDirect3DIndexBuffer9 *g_vc_ib;          /* default pool, dynamic: released before a reset */
static unsigned g_vc_ib_at;
#define VC_IB_INDICES (1u << 20)
static IDirect3DVertexBuffer9 *g_vc_bound_vb; static int g_vc_bound_ib;   /* (no longer read: vc_draw binds every time) */
static unsigned g_vc_why[6], g_vc_why_v[6];   /* (5 s report) draws not from the cache, and their vertices: no stride, range, copied, constant attribute, budget, changing */
static unsigned g_vc_hits, g_vc_misses, g_vc_built, g_vc_updated, g_vc_dynamic, g_vc_hit_vertices, g_vc_redecoded;   /* (5 s report) */
static unsigned vc_attr_size(unsigned type)
{
	unsigned count = type >> 4, kind = type & 15;
	switch (kind)
	{
	case 2: return count == 7 ? 12 : (count > 4 ? 4 : count) * 4;
	case 0: case 6: return 4;
	case 1: case 5: return (count > 4 ? 4 : count) * 2;
	case 4: return count > 4 ? 4 : count;
	}
	return 4;
}
static int vc_ready(void)
{
	if (g_vc_on >= 0) return g_vc_on;
	g_vc_on = !g_ex && h2n_env_int("H2N_VCACHE", 1);
	g_vc_budget = (unsigned)h2n_env_int("H2N_VCACHE_MB", 384) * 1024u * 1024u;
	note("vertex cache: %s", g_vc_on ? "on - unchanged vertices are drawn from vertex buffers kept on the GPU (H2N_VCACHE=0: off)" : g_ex ? "off (Direct3D 9Ex device)" : "off (H2N_VCACHE=0)");
	return g_vc_on;
}
/* before a reset (the index buffer is in the default pool), and after one (what is bound is forgotten) */
static void vc_device_lost(void)
{
	if (g_vc_ib) { IDirect3DIndexBuffer9_Release(g_vc_ib); g_vc_ib = NULL; }
	g_vc_bound_vb = NULL; g_vc_bound_ib = 0;
}
static void vc_free(vc_entry *e)
{
	unsigned i;
	if (e->vb) IDirect3DVertexBuffer9_Release(e->vb);
	for (i = 0; i < e->streams; i++) free(e->s[i].shadow);
	g_vc_bytes -= e->bytes; g_vc_entries--;
	free(e);
}
static void vc_evict(unsigned older_than)
{
	unsigned b;
	for (b = 0; b < VC_BUCKETS; b++)
	{
		vc_entry **pp = &g_vc[b];
		while (*pp)
		{
			vc_entry *e = *pp;
			if (g_frame - e->used_frame > older_than) { *pp = e->next; if (g_vc_bound_vb == e->vb) g_vc_bound_vb = NULL; vc_free(e); }
			else pp = &e->next;
		}
	}
}
/* decode vertices first..last (source numbering) of e into its buffer */
static int vc_decode(vc_entry *e, unsigned first, unsigned last)
{
	unsigned char *locked;
	unsigned a, v, fstride = e->stride / 4;
	if (FAILED(IDirect3DVertexBuffer9_Lock(e->vb, (first - e->lo) * e->stride, (last - first + 1) * e->stride, (void **)&locked, 0))) return 0;
	for (a = 0; a < 16; a++)
	{
		float *out;
		const unsigned char *src;
		if (!(e->inputs & (1u << a))) continue;
		out = (float *)locked + e->slot[a] / 4;
		src = e->aptr[a] + (size_t)first * e->astride[a];
		if (e->atype[a] == 0x42) for (v = first; v <= last; v++, out += fstride, src += e->astride[a]) memcpy(out, src, 16);
		else for (v = first; v <= last; v++, out += fstride, src += e->astride[a]) decode_attribute(out, src, e->atype[a]);
	}
	IDirect3DVertexBuffer9_Unlock(e->vb);
	g_vc_redecoded += last - first + 1;
	return 1;
}
static void vc_copy_shadow(vc_entry *e, unsigned first, unsigned last)
{
	unsigned i;
	for (i = 0; i < e->streams; i++)
	{
		vc_stream *st = &e->s[i];
		size_t from = (size_t)(first - e->lo) * st->stride, bytes = (size_t)(last - first) * st->stride + st->elem;
		if (!st->stride) { from = 0; bytes = st->elem; }
		memcpy(st->shadow + from, st->base + (st->stride ? (size_t)first * st->stride : 0), bytes);
	}
}
/* The entry for this draw, its vertices low..high (and, for a draw that uses only some of them, the indices) checked
 * against the game's memory and brought up to date. NULL = draw it the old way. */
static unsigned vc_stream_bytes(const vc_entry *e, const vc_stream *x) { return x->stride ? (e->hi - e->lo) * x->stride + x->elem : x->elem; }
static const unsigned char *vc_stream_first(const vc_entry *e, const vc_stream *x) { return x->base + (x->stride ? (size_t)e->lo * x->stride : 0); }
static int vc_stream_clean(const vc_entry *e, const vc_stream *x, unsigned gen) { return h2n_ww_clean(vc_stream_first(e, x), vc_stream_bytes(e, x), gen); }
static unsigned vc_stream_close(const vc_entry *e, const vc_stream *x) { return h2n_ww_close(vc_stream_first(e, x), vc_stream_bytes(e, x)); }
static vc_entry *vc_get(const gx_state *s, const vertex_shader *vs, unsigned low, unsigned high, const unsigned short *indices, unsigned count, int sparse)
{
	unsigned a, key = 2166136261u, b, i, streams = 0, changed_lo = ~0u, changed_hi = 0;
	unsigned char astream[16];
	vc_stream st[16];
	vc_entry *e;
	if (!vc_ready()) return NULL;
	if (!vs->stride || high < low || high - low >= 65536u) { g_vc_why[vs->stride ? 1 : 0]++; g_vc_why_v[vs->stride ? 1 : 0] += high - low + 1; return NULL; }
	if (g_rt && g_rt_cur_copied) { g_vc_why[2]++; g_vc_why_v[2] += high - low + 1; return NULL; }     /* (render thread: inline vertices, at a new place in the ring each draw) */
	key = (key ^ vs->inputs) * 16777619u; key = (key ^ vs->stride) * 16777619u;
	for (a = 0; a < 16; a++)
	{
		const gx_attribute *at = &s->attribute[a];
		unsigned size, k;
		if (!(vs->inputs & (1u << a))) continue;
		if (!at->data) { g_vc_why[3]++; g_vc_why_v[3] += high - low + 1; return NULL; }     /* a value for all vertices (it changes from draw to draw): the old way */
		key = (key ^ (unsigned)(ULONG_PTR)at->data) * 16777619u; key = (key ^ at->stride) * 16777619u; key = (key ^ at->type) * 16777619u; key = (key ^ vs->slot[a]) * 16777619u;
		size = vc_attr_size(at->type);
		for (k = 0; k < streams; k++)
			if (st[k].stride == at->stride && (at->stride ? (at->data + at->stride > st[k].base && at->data < st[k].base + at->stride) : at->data == st[k].base))
				break;
		if (k == streams) { st[k].base = at->data; st[k].stride = at->stride; st[k].elem = size; st[k].shadow = NULL; streams++; }
		else
		{
			const unsigned char *end = st[k].base + st[k].elem > at->data + size ? st[k].base + st[k].elem : at->data + size;
			if (at->data < st[k].base) st[k].base = at->data;
			st[k].elem = (unsigned)(end - st[k].base);
		}
		astream[a] = (unsigned char)k;
	}
	b = key % VC_BUCKETS;
	for (e = g_vc[b]; e; e = e->next)
	{
		if (e->key != key || e->inputs != vs->inputs || e->stride != vs->stride) continue;
		for (a = 0; a < 16; a++)
			if ((vs->inputs & (1u << a)) && (e->aptr[a] != s->attribute[a].data || e->astride[a] != s->attribute[a].stride || e->atype[a] != s->attribute[a].type || e->slot[a] != vs->slot[a])) break;
		if (a == 16) break;
	}
	if (e && e->dynamic_until > g_frame) { g_vc_dynamic++; g_vc_why[5]++; g_vc_why_v[5] += high - low + 1; return NULL; }
	if (e && e->streams == streams && low >= e->lo && high <= e->hi)
	{
		unsigned ww = 0;
		/* (ww) none of its streams written since they were last found the same as the copy: nothing to compare */
		if (e->ww)
		{
			for (i = 0; i < e->streams && vc_stream_clean(e, &e->s[i], e->ww); i++) {}
			if (i == e->streams) { e->used_frame = g_frame; g_vc_hits++; g_vc_hit_vertices += high - low + 1; g_ww_skipped_vc++; return e; }
			g_ww_vc_dirty++;
		}
		else g_ww_vc_noentry++;
		/* otherwise made read-only first, then all of it compared (not only what this draw uses), so that the next draw can rely on it */
		if (g_ww < 0) g_ww = h2n_ww_on();
		if (g_ww)
		{
			for (i = 0; i < e->streams; i++) { unsigned g = vc_stream_close(e, &e->s[i]); if (!g) break; ww = g; }
			if (i < e->streams) ww = 0;
			for (i = 0; ww && i < e->streams; i++) if (!vc_stream_clean(e, &e->s[i], ww)) ww = 0;
			if (ww) { low = e->lo; high = e->hi; sparse = 0; }
			else g_ww_vc_unwatched++;
		}
		e->ww = 0;
		/* compare what this draw uses with the copy */
		for (i = 0; i < e->streams; i++)
		{
			vc_stream *x = &e->s[i];
			if (!x->stride)
			{
				if (memcmp(x->shadow, x->base, x->elem)) { changed_lo = e->lo; changed_hi = e->hi; }
				continue;
			}
			if (!sparse)
			{
				if (memcmp(x->shadow + (size_t)(low - e->lo) * x->stride, x->base + (size_t)low * x->stride, (size_t)(high - low) * x->stride + x->elem))
				{ if (low < changed_lo) changed_lo = low; if (high > changed_hi) changed_hi = high; }
			}
			else
				for (a = 0; a < count; a++)
				{
					unsigned v = indices[a];
					if (memcmp(x->shadow + (size_t)(v - e->lo) * x->stride, x->base + (size_t)v * x->stride, x->elem))
					{ if (v < changed_lo) changed_lo = v; if (v > changed_hi) changed_hi = v; }
				}
		}
		e->used_frame = g_frame;
		if (changed_lo > changed_hi) { e->ww = ww; g_vc_hits++; g_vc_hit_vertices += high - low + 1; return e; }
		/* changed: the copy and the floats of those vertices again; a buffer that changes on most frames goes back to the old way */
		if (e->change_frame != g_frame)
		{
			e->change_frames = g_frame - e->change_frame > 60 ? 1 : e->change_frames + 1;
			e->change_frame = g_frame;
			if (e->change_frames >= 6) { e->dynamic_until = g_frame + 600; e->change_frames = 0; g_vc_dynamic++; return NULL; }
		}
		vc_copy_shadow(e, changed_lo, changed_hi);
		if (!vc_decode(e, changed_lo, changed_hi)) return NULL;
		e->ww = ww;
		g_vc_updated++;
		return e;
	}
	/* new, or this draw reaches past what the entry holds: (re)made over both ranges */
	{
		unsigned lo = low, hi = high, bytes, vbytes;
		vc_entry *n;
		if (e) { if (e->lo < lo) lo = e->lo; if (e->hi > hi) hi = e->hi; }
		if (hi - lo >= 65536u) return NULL;
		if (g_vc_bytes > g_vc_budget && g_vc_evict_frame != g_frame) { g_vc_evict_frame = g_frame; vc_evict(120); }
		if (g_vc_bytes > g_vc_budget) { g_vc_misses++; return NULL; }
		n = (vc_entry *)calloc(1, sizeof(*n));
		if (!n) return NULL;
		n->key = key; n->inputs = vs->inputs; n->stride = vs->stride; n->lo = lo; n->hi = hi; n->streams = streams;
		for (a = 0; a < 16; a++)
			if (vs->inputs & (1u << a)) { n->slot[a] = vs->slot[a]; n->atype[a] = s->attribute[a].type; n->astride[a] = s->attribute[a].stride; n->aptr[a] = s->attribute[a].data; n->astream[a] = astream[a]; }
		vbytes = (hi - lo + 1) * vs->stride;
		bytes = vbytes;
		for (i = 0; i < streams; i++)
		{
			size_t sb = st[i].stride ? (size_t)(hi - lo) * st[i].stride + st[i].elem : st[i].elem;
			n->s[i] = st[i];
			n->s[i].base = st[i].base;
			n->s[i].shadow = (unsigned char *)malloc(sb);
			if (!n->s[i].shadow) { n->streams = i; n->bytes = 0; g_vc_entries++; vc_free(n); return NULL; }
			memcpy(n->s[i].shadow, st[i].base + (st[i].stride ? (size_t)lo * st[i].stride : 0), sb);
			bytes += (unsigned)sb;
		}
		n->bytes = bytes; g_vc_bytes += bytes; g_vc_entries++;
		if (FAILED(IDirect3DDevice9_CreateVertexBuffer(g_device, vbytes, D3DUSAGE_WRITEONLY, 0, D3DPOOL_MANAGED, &n->vb, NULL)) || !vc_decode(n, lo, hi))
		{ vc_free(n); return NULL; }
		n->used_frame = g_frame; n->change_frame = g_frame - 1000;
		if (e)
		{
			vc_entry **pp = &g_vc[b];
			while (*pp && *pp != e) pp = &(*pp)->next;
			if (*pp) *pp = e->next;
			if (g_vc_bound_vb == e->vb) g_vc_bound_vb = NULL;
			vc_free(e);
		}
		n->next = g_vc[b]; g_vc[b] = n;
		g_vc_built++;
		return n;
	}
}
/* the draw from an entry: indices (already relative to e->lo) through the dynamic index buffer */
static HRESULT vc_draw(vc_entry *e, D3DPRIMITIVETYPE type, unsigned primitives, int use_indices, const unsigned short *idx, unsigned index_count, unsigned first_vertex)
{
	/* (set every time: the UP draws here and in gfx_aa.c leave stream 0 and the indices unset behind our back) */
	IDirect3DDevice9_SetStreamSource(g_device, 0, e->vb, 0, e->stride);
	if (!use_indices) return IDirect3DDevice9_DrawPrimitive(g_device, type, first_vertex, primitives);
	{
		unsigned short *out;
		DWORD flags = D3DLOCK_NOOVERWRITE;
		if (!g_vc_ib)
		{
			if (FAILED(IDirect3DDevice9_CreateIndexBuffer(g_device, VC_IB_INDICES * 2, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &g_vc_ib, NULL)))
			{ g_vc_ib = NULL; return E_FAIL; }
			g_vc_ib_at = VC_IB_INDICES; g_vc_bound_ib = 0;
		}
		if (index_count > VC_IB_INDICES) return E_FAIL;
		if (g_vc_ib_at + index_count > VC_IB_INDICES) { g_vc_ib_at = 0; flags = D3DLOCK_DISCARD; }
		if (FAILED(IDirect3DIndexBuffer9_Lock(g_vc_ib, g_vc_ib_at * 2, index_count * 2, (void **)&out, flags))) return E_FAIL;
		memcpy(out, idx, index_count * 2);
		IDirect3DIndexBuffer9_Unlock(g_vc_ib);
		IDirect3DDevice9_SetIndices(g_device, g_vc_ib);
		g_vc_ib_at += index_count;
		return IDirect3DDevice9_DrawIndexedPrimitive(g_device, type, 0, 0, e->hi - e->lo + 1, g_vc_ib_at - index_count, primitives);
	}
}


/* for a frame that is being described (F11, H2N_GFXFRAME): what a draw changed in the surface it went into. The surface is
   read back before and after; the count of changed pixels, the box they lie in and one of them go to the log, so that two
   frames that should be the same can be compared draw by draw. */
static IDirect3DSurface9 *g_read_surface[2];
static unsigned g_read_width, g_read_height;
static int read_target(int which)
{
	target_entry *e = g_color_target;
	if (!e || !e->surface) return 0;
	if (g_read_width != e->real_width || g_read_height != e->real_height)
	{
		int i;
		for (i = 0; i < 2; i++) { if (g_read_surface[i]) IDirect3DSurface9_Release(g_read_surface[i]); g_read_surface[i] = NULL; }
		g_read_width = e->real_width; g_read_height = e->real_height;
		for (i = 0; i < 2; i++)
			if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(g_device, g_read_width, g_read_height, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &g_read_surface[i], NULL))) { g_read_surface[i] = NULL; g_read_width = 0; return 0; }
	}
	return SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(g_device, e->surface, g_read_surface[which]));
}
static void describe_change(void)
{
	D3DLOCKED_RECT before, after;
	unsigned x, y, changed = 0, x0 = ~0u, y0 = ~0u, x1 = 0, y1 = 0, sample_before = 0, sample_after = 0, sample_x = 0, sample_y = 0, upper = 0, lower = 0;
	if (!g_read_surface[0] || !g_read_surface[1]) return;
	if (FAILED(IDirect3DSurface9_LockRect(g_read_surface[0], &before, NULL, D3DLOCK_READONLY))) return;
	if (FAILED(IDirect3DSurface9_LockRect(g_read_surface[1], &after, NULL, D3DLOCK_READONLY))) { IDirect3DSurface9_UnlockRect(g_read_surface[0]); return; }
	for (y = 0; y < g_read_height; y++)
	{
		const unsigned *a = (const unsigned *)((const unsigned char *)before.pBits + y * before.Pitch), *b = (const unsigned *)((const unsigned char *)after.pBits + y * after.Pitch);
		for (x = 0; x < g_read_width; x++)
			if (a[x] != b[x])
			{
				if (!changed || (x >= g_read_width / 3 && x < g_read_width * 2 / 3 && y >= g_read_height / 3 && y < g_read_height * 2 / 3 && !(sample_x >= g_read_width / 3 && sample_x < g_read_width * 2 / 3 && sample_y >= g_read_height / 3 && sample_y < g_read_height * 2 / 3)))
					{ sample_before = a[x]; sample_after = b[x]; sample_x = x; sample_y = y; }
				changed++;
				if (x < x0) x0 = x;
				if (x > x1) x1 = x;
				if (y < y0) y0 = y;
				if (y > y1) y1 = y;
				/* which side of the diagonal from the top left to the bottom right corner: a draw made of two triangles that changes one side only shows here */
				if ((unsigned long long)x * g_read_height > (unsigned long long)y * g_read_width) upper++; else lower++;
			}
	}
	IDirect3DSurface9_UnlockRect(g_read_surface[1]); IDirect3DSurface9_UnlockRect(g_read_surface[0]);
	if (!changed) h2n_log("            changed nothing in the surface\n");
	else h2n_log("            changed %u pixels in (%u,%u)-(%u,%u) of %ux%u; above the diagonal %u, below %u; at (%u,%u) %08x -> %08x\n", changed, x0, y0, x1, y1, g_read_width, g_read_height, upper, lower,
		sample_x, sample_y, sample_before, sample_after);
}

static unsigned g_draws_lazy, g_self_reads;
/* H2Classic, the Widescreen Fix (xd3d.cpp, h2n_hud_*): what is drawn into this surface is narrowed by k about the x pivot,
   in the console's screen coordinates - folded into the constants that map them back to clip space (c192 / c193) */
static const unsigned char *g_sq_target;
static float g_sq_pivot, g_sq_k = 1.0f;
static unsigned g_sq_draws;
static void gx_squeeze_now(const unsigned char *target, float pivot, float k) { g_sq_target = target; g_sq_pivot = pivot; g_sq_k = k; }
/* ================================================================ a player's view: its 3D, then its HUD ==== */
/* H2Classic, anti-aliasing (gfx_aa.c): the game draws each player's view with function_2ba10 (unknown_023540.cpp): its 3D by
   function_13680, then its HUD and windows. h2n_scene_13680 stands in that one call (scripts/scene_hook.py points the call
   in function_2ba10 at it) and runs it between gx_scene_begin and gx_scene_end. The view's 3D draws are recognised in
   between (w-buffered and depth-tested, into a surface of the console's whole picture), shifted by the frame's sub-pixel
   offset when the anti-aliasing is temporal, and the view is anti-aliased once they are done, before the HUD. */
static int g_scene_on;                     /* between the two */
static target_entry *g_scene_color, *g_scene_depth;   /* what the view's 3D was drawn into (its first 3D draw) */
static unsigned g_scene_viewport[4];       /* that draw's viewport, in the console's pixels */
static int g_scene_first_person;           /* the depth was copied before the first-person draws in this view (taa) */
static unsigned g_scene_jittered;          /* 3D draws shifted, all views */
static const unsigned char *g_presented[4];/* the surfaces the game has shown (its back buffers): a view's 3D is drawn straight into one */
static unsigned g_scene_first_draw;       /* (for the log) */
static int presented(const unsigned char *memory)
{
	unsigned i;
	for (i = 0; i < 4; i++) if (g_presented[i] == memory) return 1;
	return 0;
}

static int scene_view(aa_view *v)
{
	target_entry *c = g_scene_color, *d = g_scene_depth;
	unsigned x0 = g_scene_viewport[0], y0 = g_scene_viewport[1], w = g_scene_viewport[2], h = g_scene_viewport[3];
	if (!c || !c->texture || !c->surface || !w || !h || x0 >= c->width || y0 >= c->height) return 0;
	if (x0 + w > c->width) w = c->width - x0;
	if (y0 + h > c->height) h = c->height - y0;
	memset(v, 0, sizeof(*v));
	v->color = c->texture; v->color_surface = c->surface;
	v->full_width = c->real_width; v->full_height = c->real_height;
	if (d && d->texture) { v->depth = d->texture; v->depth_width = d->real_width; v->depth_height = d->real_height; }
	v->x = x0 ? scaled(x0, c->sx) : 0; v->y = y0 ? scaled(y0, c->sy) : 0;
	v->width = scaled(x0 + w, c->sx) - v->x; v->height = scaled(y0 + h, c->sy) - v->y;
	v->half_width = w * 0.5f; v->half_height = h * 0.5f;
	return 1;
}
static void gx_scene_begin_now(const aa_capture *camera)       /* (camera: read as the view began; NULL: read now) */
{
	g_scene_on = 1; g_scene_color = NULL; g_scene_depth = NULL; g_scene_first_person = 0; g_scene_first_draw = g_draws + 1;
	if (camera) aa_scene_begin_from(camera); else aa_scene_begin();
}
static unsigned g_scene_notes;              /* the first views, described in the log (where their 3D went) */
static void gx_scene_end_now(void)
{
	aa_view v;
	if (g_scene_on && g_scene_notes < 4 && aa_mode() != AA_OFF)
	{
		g_scene_notes++;
		if (!g_scene_color) note("anti-aliasing: view %u had no 3D draw", g_scene_notes);
		else note("anti-aliasing: view %u: its 3D was drawn into the game's memory %p (%ux%u), viewport %u %u %u %u, depth %p%s, frame %u, draws %u-%u",
			g_scene_notes, g_scene_color->memory, g_scene_color->width, g_scene_color->height, g_scene_viewport[0], g_scene_viewport[1], g_scene_viewport[2], g_scene_viewport[3],
			g_scene_depth ? g_scene_depth->memory : NULL, g_scene_depth && g_scene_depth->texture ? " (readable)" : "", g_frame + 1, g_scene_first_draw, g_draws);
	}
	if (g_scene_on && g_scene_color && g_device && !g_lost && g_lazy_draw && aa_mode() != AA_OFF && scene_view(&v))
	{
		if (aa_scene(g_device, &v)) g_targets_changed = 1;
		ss_forget();          /* (gfx_aa.c sets the device's state itself: what the state cache holds is not the device's any more) */
	}
	g_scene_on = 0; g_scene_color = NULL; g_scene_depth = NULL;
}
/* the game's function_13680 (unknown_01cf50.cpp: void __fastcall function_13680(bool)) and the call that stands in it */
extern void __fastcall h2n_real_13680(int enabled) __asm__("?render_view_draw_scene@@YIX_N@Z");
static int rt_recording(void);
static void rt_scene(int begin);
void __fastcall h2n_scene_13680(int enabled)
{
	if (rt_recording()) { rt_scene(1); h2n_real_13680(enabled & 0xff); rt_scene(0); return; }
	gx_scene_begin_now(NULL);
	h2n_real_13680(enabled & 0xff);
	gx_scene_end_now();
}

static void gx_draw_inner(const gx_state *s, unsigned primitive, unsigned count, const unsigned short *indices, unsigned first);
static void gx_draw_now(const gx_state *s, unsigned primitive, unsigned count, const unsigned short *indices, unsigned first)
{
	gx_u64 t0 = tsc();
	g_ct_at = t0; g_ct_nested = 0;
	gx_draw_inner(s, primitive, count, indices, first);
	g_ct[CT_ALL_GX] += tsc() - t0;
}
static void gx_draw_inner(const gx_state *s, unsigned primitive, unsigned count, const unsigned short *indices, unsigned first)
{
	vertex_shader *vs;
	pixel_shader *ps;
	pixel_key key;
	IDirect3DBaseTexture9 *textures[4];
	int enlarged[4];
	unsigned i, low = first, high = first + count - 1, vertices, a, primitives, index_count = 0, remap;
	float helper[VC_HELPERS][4], pixel_constants[PC_COUNT][4];
	D3DPRIMITIVETYPE type;
	int use_indices = indices != NULL, depth_tested, w_buffer, clamp, read_before = 0, scene3d;
	float jitter_x, jitter_y;
	HRESULT hr;
	static unsigned seen_primitives[12] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u };

	if (!g_device || g_lost || !count) return;
	g_draws++;
	if (!g_lazy_draw) { g_draws_lazy++; return; }
	if (!s->program_selected)
	{
		static int told;
		if (!told) { told = 1; note("something is drawn with the console's fixed vertex pipeline (vertex format %#x); that is not drawn yet", s->fvf); }
		g_draws_skipped++;
		return;
	}
	if (!set_targets(s)) { g_draws_skipped++; return; }
	ct_mark(CT_TARGETS);
	/* (render thread) the program is a copy made only when it changed (pserial): the same copy and start, the same shader - no
	   compare of up to 2 KB of program with the last one's (vertex_shader_for_mask's memo) on every draw */
	static unsigned vs_pserial, vs_start, vs_mask; static vertex_shader *vs_last, *vs_variant;
	int same_program = g_rt && g_rt_cur_pserial && g_rt_cur_pserial == vs_pserial && s->program_start == vs_start && lookup_memo();
	vs = same_program ? vs_last : vertex_shader_for(s->program, s->program_start);
	if (!same_program) { vs_pserial = g_rt ? g_rt_cur_pserial : 0; vs_start = s->program_start; vs_last = vs; vs_variant = NULL; }
	static int vattr = -1;
	if (vattr < 0) vattr = h2n_env_int("H2N_VATTR", 1) ? 1 : 0;     /* (H2N_VATTR=0: such draws as before, the values written into every vertex) */
	if (vattr && vs->shader && vc_ready())          /* attributes with one value for all vertices: the variant that reads them from constants (see VR_ATTR) */
	{
		unsigned cm = 0;
		for (a = 0; a < 16; a++) if ((vs->inputs & (1u << a)) && !s->attribute[a].data) cm |= 1u << a;
		if (cm && cm != vs->inputs && __builtin_popcount(cm) <= VA_MOST)
		{
			vertex_shader *variant = vs_pserial && vs_variant && vs_mask == cm ? vs_variant : vertex_shader_for_mask(s->program, s->program_start, cm);
			vs_variant = variant; vs_mask = cm;
			if (variant->shader) vs = variant;
		}
	}
	ct_mark(CT_SHADERS);
	if (!vs->shader) { g_draws_skipped++; return; }

	/* the pixel side */
	memset(&key, 0, sizeof(key));
	key.combiners = s->combiners != 0;
	for (i = 0; i < 4; i++)
	{
		int kind = 0;
		enlarged[i] = 0;
		textures[i] = s->texture[i].memory ? texture_for(&s->texture[i], &kind, &enlarged[i]) : NULL;
		key.kind[i] = (unsigned char)(textures[i] ? kind : 0);
		key.texel_addressed[i] = (unsigned char)(textures[i] && s->texture[i].linear);
		key.alpha_kill[i] = (unsigned char)(textures[i] && s->sampler[i].alpha_kill);
		if (textures[i] && depth_format_bits(s->texture[i].format) && s->shadow_func >= 0x200 && s->shadow_func <= 0x207)
		{
			static unsigned told;
			key.shadow[i] = (unsigned char)((s->shadow_func - 0x200 + 1) | (depth_format_bits(s->texture[i].format) == 16 ? 0x10 : 0));   /* (s10k) */
			if (told++ < 3) note("a light's shadow map (format %#x, %ux%u) read by stage %u and compared (%#x) in frame %u", s->texture[i].format, s->texture[i].width, s->texture[i].height, i, s->shadow_func, g_frame);
		}
	}
	ct_mark(CT_TEXTURES);
	if (s->combiners)
	{
		unsigned stages = s->combiner_count & 15;
		if (stages > 8) stages = 8;
		for (i = 0; i < stages; i++) { key.alpha_inputs[i] = s->alpha_inputs[i]; key.rgb_inputs[i] = s->rgb_inputs[i]; key.alpha_outputs[i] = s->alpha_outputs[i]; key.rgb_outputs[i] = s->rgb_outputs[i]; }
		key.final_abcd = s->final_abcd; key.final_efg = s->final_efg; key.combiner_count = s->combiner_count; key.texture_modes = s->texture_modes;
		key.dot_mapping = s->dot_mapping; key.input_texture = s->input_texture; key.compare_mode = s->compare_mode;
	}
	/* A draw that reads the surface it is drawing into (the menus tint the picture behind them that way, each pixel from itself).
	   On the console that is the same memory read and written; in Direct3D 9 a texture may not be drawn into while it is read,
	   and what a graphics card then gives is not defined. So the draw reads a copy of the surface as it was just before it. */
	for (i = 0; i < 4; i++)
		if (textures[i] && g_color_target && s->texture[i].memory == s->target.memory && (IDirect3DBaseTexture9 *)g_color_target->texture == textures[i])
		{
			target_entry *e = g_color_target;
			unsigned k;
			if (!e->copy)
			{
				if (FAILED(IDirect3DDevice9_CreateTexture(g_device, e->real_width, e->real_height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &e->copy, NULL))) { e->copy = NULL; SCALED_FAILED(0); break; }
				if (FAILED(IDirect3DTexture9_GetSurfaceLevel(e->copy, 0, &e->copy_surface))) { IDirect3DTexture9_Release(e->copy); e->copy = NULL; e->copy_surface = NULL; break; }
			}
			if (FAILED(IDirect3DDevice9_StretchRect(g_device, e->surface, NULL, e->copy_surface, NULL, D3DTEXF_NONE))) break;
			for (k = i; k < 4; k++) if (textures[k] == (IDirect3DBaseTexture9 *)e->texture) textures[k] = (IDirect3DBaseTexture9 *)e->copy;
			g_self_reads++;
			if (FRAME_TRACE) h2n_log("       the next draw reads the surface it draws into: it is given a copy of the surface as it is now\n");
			break;
		}
	ct_mark(CT_SELFREAD);
	/* anti-aliasing: a 3D draw of the player's view being drawn (w-buffered, depth-tested, into a surface of the whole picture:
	   the game's back buffer, where the view's 3D goes, or a surface it draws first with the same depth buffer; all of them are
	   shifted by the same offset so that their depths agree). The view is the part of the back buffer its 3D was drawn into. */
	scene3d = g_scene_on && s->z_enable == 2 && s->depth.memory && s->target.width == g_width && s->target.height == g_height && g_color_target;
	{ static int told, diag = -1; if (diag < 0) diag = getenv("H2N_AADIAG") != NULL; if (s->z_enable && told < 30 && diag) {   /* (read once: getenv on every draw was most of "surfaces") */ told++; h2n_log("       AADIAG: scene %d z %u depth %p target %p %ux%u (want %ux%u) colour %p presented %d\n", g_scene_on, (unsigned)s->z_enable, (void *)s->depth.memory, (void *)s->target.memory, (unsigned)s->target.width, (unsigned)s->target.height, (unsigned)g_width, (unsigned)g_height, (void *)g_color_target, presented(s->target.memory)); } }
	if (scene3d)
	{
		if (!g_scene_color && presented(s->target.memory))
		{
			g_scene_color = g_color_target; g_scene_depth = g_depth_target;
			g_scene_viewport[0] = s->viewport_x; g_scene_viewport[1] = s->viewport_y; g_scene_viewport[2] = s->viewport_width; g_scene_viewport[3] = s->viewport_height;
			aa_scene_constants(s->constants);
		}
		/* the game draws the first-person arms and weapon between g_485a76 = 1 and 0 (unknown_0350e0.cpp, function_2bcd0): the depth
		   as it is just before them tells their pixels apart afterwards (they move with the camera) */
		if (!g_scene_first_person && (aa_mode() == AA_TAA || aa_mode() == AA_DLSS) && rt_first_person() && g_scene_color && g_color_target == g_scene_color)
		{
			aa_view v;
			g_scene_first_person = 1;
			if (scene_view(&v)) { aa_first_person(g_device, &v); g_targets_changed = 1; ss_forget(); }
		}
	}
	if (g_targets_changed) { g_targets_changed = 0; if (!set_targets(s)) { g_draws_skipped++; return; } }     /* a depth buffer was copied for reading on the way */
	ct_mark(CT_TARGETS);
	/* the depth: tested at all? the w of the position (the game's choice everywhere) or its z? clamped to the range, or cut off at it? */
	depth_tested = s->z_enable && s->depth.memory;
	w_buffer = s->z_enable == 2;
	clamp = (s->depth_clip & 0x10) != 0;
	if (s->z_enable == 1) { static int told; if (!told) { told = 1; note("something is drawn with the plain z buffer; everything so far used the w buffer"); } }
	if (s->depth_clip & ~0x10u) { static unsigned seen[6] = { ~0u, ~0u, ~0u, ~0u, ~0u, ~0u }; if (note_once(seen, 6, s->depth_clip)) note("depth clip control %#x: only its clamp bit (0x10) is acted on", s->depth_clip); }
	key.depth = g_depth_mode && depth_tested ? (w_buffer ? 1u : 2u) | (s->offset_on ? 4u : 0u) : 0;
	ps = pixel_shader_for(&key);
	ct_mark(CT_SHADERS);
	if (!ps->shader) { g_draws_skipped++; return; }

	/* the vertices: every attribute the program reads, as four floats */
	if (use_indices)
	{
		low = 0xffff; high = 0;
		for (i = 0; i < count; i++) { if (indices[i] < low) low = indices[i]; if (indices[i] > high) high = indices[i]; }
	}
	vertices = high - low + 1;
	/* (s10f) a draw whose indices use only some of the vertices between their lowest and highest (a level's large shared
	   vertex buffers: the user's Outskirts rooftops, 1,285 draws and 20 ms a frame here) gets only the vertices it uses
	   converted and handed over, numbered in the order they first appear; what is drawn is the same */
	g_range_vertices += vertices;
	remap = use_indices && vertices > count + 64;
	vc_entry *vc = vc_get(s, vs, low, high, indices, count, (int)remap);
	if (vc) { remap = 0; low = vc->lo; }           /* (drawn from the vertex cache: indices relative to its first vertex) */
	if (remap)
	{
		if (++g_remap_generation == 0) { memset(g_remap_stamp, 0, sizeof(g_remap_stamp)); g_remap_generation = 1; }
		if (count > g_remap_capacity) { g_remap_capacity = count + 4096; g_remap_order = realloc(g_remap_order, g_remap_capacity * sizeof(unsigned short)); }
		vertices = 0;
		for (i = 0; i < count; i++)
		{
			unsigned v = indices[i];
			if (g_remap_stamp[v] != g_remap_generation)
			{
				g_remap_stamp[v] = g_remap_generation; g_remap_index[v] = (unsigned short)vertices; g_remap_order[vertices++] = (unsigned short)v;
			}
		}
		g_remapped_draws++;
	}
	if (!vc)
	{
	g_converted_vertices += vertices;
	if (vertices * vs->stride / 4 > g_vertex_capacity) { g_vertex_capacity = vertices * vs->stride / 4 + 4096; g_vertices = realloc(g_vertices, g_vertex_capacity * sizeof(float)); }
	for (a = 0; a < 16; a++)
	{
		const gx_attribute *attribute = &s->attribute[a];
		float *out;
		if (!(vs->inputs & (1u << a))) continue;
		out = g_vertices + vs->slot[a] / 4;
		if (!attribute->data)
			for (i = 0; i < vertices; i++, out += vs->stride / 4) memcpy(out, s->current[a], 16);
		else if (attribute->type == 0x42)
			for (i = 0; i < vertices; i++, out += vs->stride / 4) memcpy(out, attribute->data + (size_t)(remap ? g_remap_order[i] : low + i) * attribute->stride, 16);
		else
			for (i = 0; i < vertices; i++, out += vs->stride / 4) decode_attribute(out, attribute->data + (size_t)(remap ? g_remap_order[i] : low + i) * attribute->stride, attribute->type);
	}
	}

	/* the primitives: quads become triangles, everything else has a Direct3D 9 equivalent */
	switch (primitive)
	{
	case 1: type = D3DPT_POINTLIST; primitives = count; break;
	case 2: type = D3DPT_LINELIST; primitives = count / 2; break;
	case 3: case 4: type = D3DPT_LINESTRIP; primitives = count - 1; break;
	case 5: type = D3DPT_TRIANGLELIST; primitives = count / 3; break;
	case 6: case 9: type = D3DPT_TRIANGLESTRIP; primitives = count - 2; break;
	case 7: case 10: type = D3DPT_TRIANGLEFAN; primitives = count - 2; break;
	case 8: type = D3DPT_TRIANGLELIST; primitives = count / 4 * 2; break;
	default:
		if (note_once(seen_primitives, 12, primitive)) note("primitive type %u is not drawn", primitive);
		g_draws_skipped++;
		return;
	}
	if (count < (type == D3DPT_POINTLIST ? 1u : type == D3DPT_LINELIST || type == D3DPT_LINESTRIP ? 2u : 3u) || !primitives) return;
	if (use_indices || primitive == 8 || primitive == 3)
	{
		unsigned needed = primitive == 8 ? count / 4 * 6 : count + 1;
		if (needed > g_index_capacity) { g_index_capacity = needed + 4096; g_indices = realloc(g_indices, g_index_capacity * 2); }
#define INDEX(n) ((unsigned short)(remap ? g_remap_index[indices[n]] : (use_indices ? indices[n] : first + (n)) - low))
		if (primitive == 8)
			for (i = 0; i + 3 < count; i += 4)
			{
				g_indices[index_count++] = INDEX(i); g_indices[index_count++] = INDEX(i + 1); g_indices[index_count++] = INDEX(i + 2);
				g_indices[index_count++] = INDEX(i); g_indices[index_count++] = INDEX(i + 2); g_indices[index_count++] = INDEX(i + 3);
			}
		else
		{
			for (i = 0; i < count; i++) g_indices[index_count++] = INDEX(i);
			if (primitive == 3) { g_indices[index_count++] = INDEX(0); primitives = count; }
		}
#undef INDEX
		use_indices = 1;
	}

	ct_mark(CT_VERTICES);
	apply_state(s);
	ss_vs(vs->shader);
	ss_declaration(vs->declaration);
	ss_ps(ps->shader);
	/* (render thread) the game's thread copies the constants into the ring only when they change, each copy numbered: a
	   draw with the copy the last upload came from has the same 192 registers, and comparing them again (192 compares a
	   draw) is left out */
	if (g_rt && g_rt_cur_cserial && g_rt_cur_cserial == g_ss.vc_serial) g_calls_saved++;
	else { ss_constants(0, 0, &s->constants[0][0], 192); g_ss.vc_serial = g_rt ? g_rt_cur_cserial : 0; }
	memset(pixel_constants, 0, sizeof(pixel_constants));
	{
		/* the program ends in the console's screen coordinates: x and y in pixels, z in the depth buffer's units, w as it was.
		   x and y go back to what Direct3D 9 takes (the viewport undone; half a pixel taken off, see g_half). */
		float zmax = s->depth_max > 0.0f ? s->depth_max : 16777215.0f, low_depth = s->clip_min, high_depth = s->clip_max;
		float half_width = s->viewport_width * 0.5f, half_height = s->viewport_height * 0.5f, p, q, r;
		const float tolerance = 1.0f / 2097152.0f;      /* 2^-21: eight steps of a 24-bit depth, for the rounding of a few operations on 32-bit numbers */
		helper[0][0] = 1.0f / half_width; helper[0][1] = -1.0f / half_height; helper[0][2] = 1.0f; helper[0][3] = 0.0f;
		helper[1][0] = -(s->viewport_x + half_width) / half_width + g_half / (g_cur_sx * half_width);
		helper[1][1] = (s->viewport_y + half_height) / half_height - g_half / (g_cur_sy * half_height);
		helper[1][2] = 0.0f; helper[1][3] = 0.0f;
		if (g_sq_target && s->target.memory == g_sq_target && g_sq_k != 1.0f)
		{
			/* x -> pivot + (x - pivot) k before the mapping x * c192.x + c193.x */
			helper[1][0] += g_sq_pivot * (1.0f - g_sq_k) / half_width;
			helper[0][0] *= g_sq_k;
			g_sq_draws++;
		}
		/* anti-aliasing (taa): the view's 3D moved by this frame's sub-pixel offset (Playdead's FrustumJitter moves the frustum by
		   the sample, which moves the picture the other way: x by -sample, y by -sample in texture coordinates, which run down) */
		if (scene3d && aa_jitter(&jitter_x, &jitter_y))
		{
			helper[1][0] -= jitter_x / (g_cur_sx * half_width);
			helper[1][1] += jitter_y / (g_cur_sy * half_height);
			g_scene_jittered++;
		}
		helper[2][0] = 0.0f; helper[2][1] = 1.0f; helper[2][2] = 0.5f; helper[2][3] = 2.0f;
		helper[3][0] = 5.42101e-20f; helper[3][1] = 1.884467e19f; helper[3][2] = 0.001f; helper[3][3] = 3.402823466e38f;   /* .w: FLT_MAX, for LOG and EXP */
		/* The console's GPU does not cut triangles at a near and a far plane. For each pixel it takes the depth (w, or z) and
		   either drops the pixel when that is outside the range the game set (SetDepthClipPlanes; otherwise all of the depth
		   buffer's range), or, with the clamp bit of the depth clip control, holds it to the range. It drops what is behind the
		   eye (w below zero) in both cases. Direct3D 9 cuts triangles where its own z leaves 0..w, so that z is made to say the
		   same thing: z = (z*w)*P + w*Q + R. The depth each pixel is given comes from the pixel shader (c34), not from this z. */
		if (!g_depth_mode) { p = 1.0f / zmax; q = 0.0f; r = 0.0f; }                 /* stage 8: the program's z over the depth buffer's range */
		else if (clamp) { p = 0.0f; q = 0.5f; r = -tolerance * (w_buffer ? zmax : 1.0f); } /* nothing is cut off but what is behind the eye (or all but touching it) */
		else
		{
			float low = low_depth * (1.0f - tolerance), high = high_depth * (1.0f + tolerance);
			if (w_buffer && low < tolerance * zmax) low = tolerance * zmax;        /* Direct3D 9 cannot cut at w = 0 itself */
			if (!(high > low)) { p = 0.0f; q = 0.0f; r = -1.0f; }                   /* an empty range: nothing is drawn */
			else if (w_buffer) { p = 0.0f; q = high / (high - low); r = -low * high / (high - low); }    /* 0 at w = low, w at w = high */
			else { p = 1.0f / (high - low); q = -low / (high - low); r = 0.0f; }                        /* 0 at z = low, w at z = high */
		}
		helper[4][0] = p; helper[4][1] = q; helper[4][2] = r; helper[4][3] = 1.0f / zmax;       /* .w: what turns w into a part of the depth buffer's range */
		ss_constants(0, VC_SCALE, &helper[0][0], VC_HELPERS);
		if (vs->const_mask)
		{
			float values[VA_MOST][4];
			unsigned n = 0;
			for (a = 0; a < 16; a++) if (vs->const_mask & (1u << a)) memcpy(values[n++], s->current[a], 16);
			ss_constants(0, VC_ATTR, &values[0][0], n);
		}
		pixel_constants[PC_DEPTH][0] = 1.0f / zmax; pixel_constants[PC_DEPTH][1] = low_depth / zmax; pixel_constants[PC_DEPTH][2] = high_depth / zmax;
		pixel_constants[PC_DEPTH][3] = s->offset_units / zmax;
		pixel_constants[PC_DEPTH + 1][0] = s->offset_slope * (g_cur_sx > g_cur_sy ? g_cur_sx : g_cur_sy);   /* the slope is per pixel of the console */
		depth_bytes_constants(&pixel_constants[PC_DEPTH_BYTES]);
	}
	for (i = 0; i < 8; i++) { color_vector(s->constant0[i], pixel_constants[PC_CONSTANT0 + i]); color_vector(s->constant1[i], pixel_constants[PC_CONSTANT1 + i]); }
	color_vector(s->final_constant0, pixel_constants[PC_FINAL0]); color_vector(s->final_constant1, pixel_constants[PC_FINAL1]); color_vector(s->fog_color, pixel_constants[PC_FOG]);
	pixel_constants[PC_NUMBERS][0] = 0.0f; pixel_constants[PC_NUMBERS][1] = 1.0f; pixel_constants[PC_NUMBERS][2] = 0.5f; pixel_constants[PC_NUMBERS][3] = 2.0f;
	pixel_constants[PC_MORE][0] = 127.5f; pixel_constants[PC_MORE][1] = 1.0f / 512.0f; pixel_constants[PC_MORE][2] = 65280.0f / 65535.0f; pixel_constants[PC_MORE][3] = 255.0f / 65535.0f;
	pixel_constants[PC_SHADOW][0] = 16777215.0f; pixel_constants[PC_SHADOW][1] = 65535.0f; pixel_constants[PC_SHADOW][2] = 0.0f; pixel_constants[PC_SHADOW][3] = 0.0f;   /* (s10k) a depth buffer's largest value */
	int aniso_level = aniso_wanted();
	unsigned aniso_skip = aniso_level > 1 ? aniso_vectors(&key) : 0;
	for (i = 0; i < 4; i++)
	{
		const gx_sampler *sampler = &s->sampler[i];
		pixel_constants[PC_TEXEL + i][0] = s->texture[i].width ? 1.0f / s->texture[i].width : 1.0f;
		pixel_constants[PC_TEXEL + i][1] = s->texture[i].height ? 1.0f / s->texture[i].height : 1.0f;
		pixel_constants[PC_TEXEL + i][2] = 1.0f; pixel_constants[PC_TEXEL + i][3] = 1.0f;
		memcpy(pixel_constants[PC_BUMP + i], sampler->bump, 16);
		pixel_constants[PC_LUMINANCE + i][0] = sampler->luminance_scale; pixel_constants[PC_LUMINANCE + i][1] = sampler->luminance_offset;
		ss_texture(i, textures[i]);
		if (!textures[i]) continue;
		ss_sampler(i, D3DSAMP_ADDRESSU, s->texture[i].linear ? D3DTADDRESS_CLAMP : address_mode(sampler->address_u));
		ss_sampler(i, D3DSAMP_ADDRESSV, s->texture[i].linear ? D3DTADDRESS_CLAMP : address_mode(sampler->address_v));
		ss_sampler(i, D3DSAMP_ADDRESSW, address_mode(sampler->address_w));
		if (key.shadow[i])                                                       /* (s10k) a shadow map: each compare on one stored depth */
		{
			ss_sampler(i, D3DSAMP_MAGFILTER, D3DTEXF_POINT); ss_sampler(i, D3DSAMP_MINFILTER, D3DTEXF_POINT); ss_sampler(i, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
		}
		else if (enlarged[i])                                                /* the 4x sheet: the game's point filter would throw the extra texels away */
		{
			ss_sampler(i, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
			ss_sampler(i, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
			/* trilinear over its 4x/2x/1x chain (texture_create): drawn smaller than 4x it no longer skips texels */
			ss_sampler(i, D3DSAMP_MIPFILTER, IDirect3DBaseTexture9_GetLevelCount(textures[i]) > 1 ? D3DTEXF_LINEAR : D3DTEXF_NONE);
		}
		else
		{
		DWORD minf = filter_mode(sampler->min, 0), mipf = s->texture[i].levels > 1 ? filter_mode(sampler->mip, 1) : D3DTEXF_NONE;
		/* (s11a) Anisotropic Filtering: a surface's own texture seen at an angle - a 2D texture with mip levels, read
		   linearly at its own coordinates, not a picture the game drew (one level), not a bump or normal map */
		int aniso = aniso_level > 1 && (minf == D3DTEXF_LINEAR || minf == D3DTEXF_ANISOTROPIC) && mipf != D3DTEXF_NONE && aniso_stage_plain(&key, i)
			&& !(aniso_skip & (1u << i)) && !key.texel_addressed[i] && !s->texture[i].linear && !s->texture[i].palette
			&& !(sampler->color_sign & 0xF0000000u) && IDirect3DBaseTexture9_GetLevelCount(textures[i]) > 1;
		ss_sampler(i, D3DSAMP_MAGFILTER, filter_mode(sampler->mag, 0) == D3DTEXF_ANISOTROPIC ? D3DTEXF_LINEAR : filter_mode(sampler->mag, 0));
		ss_sampler(i, D3DSAMP_MINFILTER, aniso ? D3DTEXF_ANISOTROPIC : minf);
		ss_sampler(i, D3DSAMP_MIPFILTER, mipf);
		ss_sampler(i, D3DSAMP_MAXANISOTROPY, aniso ? (DWORD)aniso_level : sampler->max_anisotropy ? sampler->max_anisotropy : 1);
		if (aniso) g_aniso_draws++;
		}
		ss_sampler(i, D3DSAMP_BORDERCOLOR, sampler->border_color);
		if (key.shadow[i] || enlarged[i]) ss_sampler(i, D3DSAMP_MAXANISOTROPY, 1);
	}
	ss_constants(1, 0, &pixel_constants[0][0], PC_COUNT);

	if (FRAME_TRACE) read_before = read_target(0);
	ct_mark(CT_STATE);
	if (vc) hr = vc_draw(vc, type, primitives, use_indices, g_indices, index_count, first - low);
	else
	{
		if (use_indices) hr = IDirect3DDevice9_DrawIndexedPrimitiveUP(g_device, type, 0, vertices, primitives, g_indices, D3DFMT_INDEX16, g_vertices, vs->stride);
		else hr = IDirect3DDevice9_DrawPrimitiveUP(g_device, type, primitives, g_vertices, vs->stride);
		g_vc_bound_vb = NULL; g_vc_bound_ib = 0;   /* (the UP draws leave stream 0 and the indices unset) */
	}
	ct_mark(CT_DRAWCALL);
	if (FAILED(hr)) { static int told; if (!told) { told = 1; note("a draw call was refused by Direct3D 9 (%08lx)", (unsigned long)hr); } g_draws_skipped++; }
	if (g_depth_target)
	{
		if (depth_tested && s->z_write) g_depth_target->stale = 1;
		stencil_track(g_depth_target, s);
	}
	if (FRAME_TRACE)
	{
		h2n_log("       draw %u: primitive %u, %u vertices%s, program %08x (start %u), combiners %08x (%u stages, modes %05x), target %p %ux%u depth %p, viewport %u %u %u %u\n", g_draws, primitive, count,
			indices ? " indexed" : "", vs->hash, s->program_start, ps->hash, s->combiner_count & 15, s->texture_modes, s->target.memory, s->target.width, s->target.height, s->depth.memory,
			s->viewport_x, s->viewport_y, s->viewport_width, s->viewport_height);
		h2n_log("            blend %u %x %x op %x, alpha test %u %x %u, z %u write %u func %x, cull %x, mask %x, stencil %u, c10 %g %g %g %g, c11 %g %g %g %g\n", s->blend, s->blend_source, s->blend_destination,
			s->blend_op, s->alpha_test, s->alpha_func, s->alpha_ref, s->z_enable, s->z_write, s->z_func, s->cull, s->color_mask, s->stencil,
			s->constants[10][0], s->constants[10][1], s->constants[10][2], s->constants[10][3], s->constants[11][0], s->constants[11][1], s->constants[11][2], s->constants[11][3]);
		h2n_log("            stencil func %x ref %x mask %x write %x fail %x zfail %x pass %x, z bias %u\n", s->stencil_func, s->stencil_ref, s->stencil_mask, s->stencil_write_mask, s->stencil_fail, s->stencil_zfail, s->stencil_pass, s->z_bias);
		h2n_log("            depth: %s, range %g..%g of %g, clip control %#x, offset %s slope %g units %g; scissor %s %d %d %d %d\n", !s->z_enable ? "not tested" : w_buffer ? "w" : "z", s->clip_min, s->clip_max, s->depth_max,
			s->depth_clip, s->offset_on ? "on" : "off", s->offset_slope, s->offset_units, s->scissor_on ? "on" : "off", s->scissor[0], s->scissor[1], s->scissor[2], s->scissor[3]);
		if (read_before && read_target(1)) describe_change();
		/* the console's own program and combiner setting, once for each in a run: with these a wrong draw can be worked out from the log alone */
		if (!vs->told)
		{
			unsigned n;
			vs->told = 1;
			h2n_log("            program %08x, %u instructions:", vs->hash, vs->length);
			for (n = 0; n < vs->length * 4 && n < 136 * 4; n++) h2n_log(" %08x", vs->key[n / 4][n % 4]);
			h2n_log("\n");
		}
		if (!ps->told)
		{
			unsigned n; const unsigned *w = (const unsigned *)&ps->key;
			ps->told = 1;
			h2n_log("            combiners %08x:", ps->hash);
			for (n = 0; n < sizeof(ps->key) / 4; n++) h2n_log(" %08x", w[n]);
			h2n_log("\n");
		}
		if (h2n_env_int("H2N_GFXCONST", 0))      /* a test: the vertex constants this draw is given (bones are 50 and up) */
		{
			int k;
			for (k = 0; k < 192; k++)
			{
				const float *v = s->constants[k];
				if ((k < 12 || (k >= 50 && k < 110) || k >= 168 || h2n_env_int("H2N_GFXCONST", 0) > 1) && (v[0] != 0 || v[1] != 0 || v[2] != 0 || v[3] != 0))
				{
					unsigned bits[4];
					memcpy(bits, v, 16);
					h2n_log("            c%d: %g %g %g %g  (%08x %08x %08x %08x)\n", k, v[0], v[1], v[2], v[3], bits[0], bits[1], bits[2], bits[3]);
				}
			}
		}
		for (i = 0; i < 4; i++)
			if (s->texture[i].memory)
				h2n_log("            texture %u: %p format %#x %ux%ux%u levels %u%s%s%s -> %s\n", i, s->texture[i].memory, s->texture[i].format, s->texture[i].width, s->texture[i].height, s->texture[i].depth,
					s->texture[i].levels, s->texture[i].linear ? " texel-addressed" : "", s->texture[i].cube ? " cube" : "", s->texture[i].volume ? " volume" : "",
					!textures[i] ? "not available" : target_find(s->texture[i].memory) ? "a surface the game drew" : "unpacked");
		for (a = 0; a < 16; a++)
			if (vs->inputs & (1u << a))
			{
				const float *f = g_vertices + vs->slot[a] / 4;
				h2n_log("            attribute %u (%s type %#x): %g %g %g %g | %g %g %g %g\n", a, s->attribute[a].data ? "stream" : "constant", s->attribute[a].type, f[0], f[1], f[2], f[3],
					f[vs->stride / 4], f[vs->stride / 4 + 1], f[vs->stride / 4 + 2], f[vs->stride / 4 + 3]);
			}
		{
			/* a test: H2N_GFXVERTS=<vertex program hash>: every vertex of the described draws that use that program, as the
			   program gets it (scripts/vpemu.py runs the program on them).
			   (s10r) And every vertex of a draw of letters (one that reads a text page), up to 6000 a frame: where each
			   letter's quad lies and which part of the page it shows */
			const char *want = getenv("H2N_GFXVERTS");
			int letters = 0;
			for (i = 0; i < 4; i++) if (text_page_note(&s->texture[i])) letters = 1;
			if (letters && g_text_vertex_lines + vertices > 6000) letters = 0;
			if (letters) g_text_vertex_lines += vertices;
			if (letters || (want && (unsigned)strtoul(want, NULL, 16) == vs->hash))
			{
				unsigned v;
				for (v = 0; v < vertices; v++)
				{
					h2n_log("            vertex %u:", v);
					for (a = 0; a < 16; a++)
						if (vs->inputs & (1u << a))
						{
							const float *f = g_vertices + v * (vs->stride / 4) + vs->slot[a] / 4;
							h2n_log(" v%u %.9g %.9g %.9g %.9g", a, f[0], f[1], f[2], f[3]);
						}
					h2n_log("\n");
				}
			}
		}
	}
}

/* some of a surface's four channels set to a colour: a rectangle over the surface (or the part named), drawn with the
 * colour write mask of those channels and nothing else in the way */
static void clear_channels(unsigned channels, unsigned color, const D3DRECT *r, const D3DVIEWPORT9 *whole)
{
	static const float corner[4][2] = { { -1.0f, 1.0f }, { 1.0f, 1.0f }, { -1.0f, -1.0f }, { 1.0f, -1.0f } };
	IDirect3DDevice9 *d = g_device;
	D3DVIEWPORT9 viewport = *whole;
	float quad[4][8], constant[4];
	unsigned i;
	if (!copy_shaders()) { static int told; if (!told) { told = 1; note("a clear of some colour channels only could not be drawn; it is left out"); } return; }
	if (r)
	{
		LONG x1 = r->x1 < 0 ? 0 : r->x1, y1 = r->y1 < 0 ? 0 : r->y1, x2 = r->x2 > (LONG)whole->Width ? (LONG)whole->Width : r->x2, y2 = r->y2 > (LONG)whole->Height ? (LONG)whole->Height : r->y2;
		if (x2 <= x1 || y2 <= y1) return;
		viewport.X = (DWORD)x1; viewport.Y = (DWORD)y1; viewport.Width = (DWORD)(x2 - x1); viewport.Height = (DWORD)(y2 - y1);
	}
	for (i = 0; i < 4; i++) { quad[i][0] = corner[i][0]; quad[i][1] = corner[i][1]; quad[i][2] = 0.5f; quad[i][3] = 1.0f; quad[i][4] = 0.0f; quad[i][5] = 0.0f; quad[i][6] = 0.0f; quad[i][7] = 1.0f; }
	color_vector(color, constant);
	ss_viewport(&viewport);
	ss_rs(D3DRS_ALPHATESTENABLE, FALSE); ss_rs(D3DRS_ALPHABLENDENABLE, FALSE);
	ss_rs(D3DRS_ZENABLE, D3DZB_FALSE); ss_rs(D3DRS_ZWRITEENABLE, FALSE);
	ss_rs(D3DRS_STENCILENABLE, FALSE); ss_rs(D3DRS_CULLMODE, D3DCULL_NONE);
	ss_rs(D3DRS_FILLMODE, D3DFILL_SOLID); ss_rs(D3DRS_SCISSORTESTENABLE, FALSE);
	ss_rs(D3DRS_COLORWRITEENABLE, (channels & 1 ? D3DCOLORWRITEENABLE_RED : 0) | (channels & 2 ? D3DCOLORWRITEENABLE_GREEN : 0) | (channels & 4 ? D3DCOLORWRITEENABLE_BLUE : 0) | (channels & 8 ? D3DCOLORWRITEENABLE_ALPHA : 0));
	ss_vs(g_copy_vs); ss_declaration(g_copy_declaration); ss_ps(g_copy_ps_flat);
	ss_constants(1, 0, constant, 1);
	for (i = 0; i < 4; i++) ss_texture(i, NULL);
	IDirect3DDevice9_DrawPrimitiveUP(d, D3DPT_TRIANGLESTRIP, 2, quad, sizeof(quad[0]));
	ss_rs(D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
}

static void gx_clear_inner(const gx_state *s, unsigned flags, unsigned color, float z, unsigned stencil, const int *rectangle);
static void gx_clear_now(const gx_state *s, unsigned flags, unsigned color, float z, unsigned stencil, const int *rectangle)
{
	gx_u64 t0 = tsc(), spent;
	g_ct_nested = 0;
	gx_clear_inner(s, flags, color, z, stencil, rectangle);
	spent = tsc() - t0;
	g_ct[CT_CLEAR] += spent; g_ct[CT_ALL_GX] += spent;
}
static void gx_clear_inner(const gx_state *s, unsigned flags, unsigned color, float z, unsigned stencil, const int *rectangle)
{
	/* the console clears red, green, blue and alpha each by its own flag (D3DCLEAR_TARGET_R, _G, _B, _A: 0x10 to 0x80); Direct3D 9
	   clears all four or none, whatever the colour write mask says, so a clear of some of them is drawn as a rectangle instead */
	unsigned channels = (flags >> 4) & 15;
	DWORD what = (channels == 15 ? D3DCLEAR_TARGET : 0) | (flags & 1 && s->depth.memory ? D3DCLEAR_ZBUFFER : 0) | (flags & 2 && s->depth.memory ? D3DCLEAR_STENCIL : 0);
	D3DVIEWPORT9 viewport;
	D3DRECT r;
	if (!g_device || g_lost || !(what || channels) || !g_lazy_draw || !set_targets(s)) return;
	if (FRAME_TRACE)
	{
		h2n_log("       clear: flags %x colour %08x z %g stencil %u, target %p %ux%u depth %p", flags, color, z, stencil, s->target.memory, s->target.width, s->target.height, s->depth.memory);
		if (rectangle) h2n_log(", rectangle %d %d %d %d", rectangle[0], rectangle[1], rectangle[2], rectangle[3]);
		h2n_log("\n");
	}
	viewport.X = 0; viewport.Y = 0; viewport.Width = scaled(s->target.width, g_cur_sx); viewport.Height = scaled(s->target.height, g_cur_sy); viewport.MinZ = 0.0f; viewport.MaxZ = 1.0f;
	if (g_color_target && g_color_target->real_width && viewport.Width > g_color_target->real_width) viewport.Width = g_color_target->real_width;
	if (g_color_target && g_color_target->real_height && viewport.Height > g_color_target->real_height) viewport.Height = g_color_target->real_height;
	ss_viewport(&viewport);
	ss_rs(D3DRS_SCISSORTESTENABLE, FALSE);
	int use_rect = rectangle != NULL;
	if (rectangle) { r.x1 = (LONG)(rectangle[0] * g_cur_sx + 0.5f); r.y1 = (LONG)(rectangle[1] * g_cur_sy + 0.5f); r.x2 = (LONG)(rectangle[2] * g_cur_sx + 0.5f); r.y2 = (LONG)(rectangle[3] * g_cur_sy + 0.5f); }
	else
	{
		/* s9l: no rectangle - the console's Direct3D clears the viewport, not the whole surface (as Direct3D 8 and 9 do). With
		   two players the game clears each player's view before drawing it; clearing the whole surface wiped the first
		   player's half (your co-op picture: player 1 all the clear colour, 0x475b63). */
		unsigned x0 = s->viewport_x, y0 = s->viewport_y, x1 = s->viewport_x + s->viewport_width, y1 = s->viewport_y + s->viewport_height;
		if (x1 > s->target.width) x1 = s->target.width;
		if (y1 > s->target.height) y1 = s->target.height;
		if (x0 < x1 && y0 < y1 && (x0 || y0 || x1 < s->target.width || y1 < s->target.height))
		{
			static int told;
			r.x1 = (LONG)(x0 * g_cur_sx + 0.5f); r.y1 = (LONG)(y0 * g_cur_sy + 0.5f); r.x2 = (LONG)(x1 * g_cur_sx + 0.5f); r.y2 = (LONG)(y1 * g_cur_sy + 0.5f);
			use_rect = 1;
			if (!told) { told = 1; note("a clear of part of a surface (the viewport %u %u %u %u): only that part is cleared, as on the console", x0, y0, x1 - x0, y1 - y0); }
		}
	}
	{ static int test = -1; if (test < 0) test = h2n_env_int("H2N_GFXTEST", 0); if (!color && (test & 8)) color = 0x00606060; }      /* a test: what is drawn black on black shows on grey */
	if (what) IDirect3DDevice9_Clear(g_device, use_rect ? 1 : 0, use_rect ? &r : NULL, what, color, z, stencil);
	if (channels && channels != 15) clear_channels(channels, color, use_rect ? &r : NULL, &viewport);
	if (g_depth_target && (what & (D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL)))
	{
		g_depth_target->stale = 1;
		if (what & D3DCLEAR_STENCIL)
		{
			if (!use_rect) { g_depth_target->stencil_count = 0; g_depth_target->stencil_any = 0; }
			stencil_value_add(g_depth_target, stencil);
		}
	}
}

/* ================================================================ the visibility test ==== */
/* The console counts the pixels that pass the depth test between a begin and an end, and gives the count for the
 * end's number some time later (the game draws a lens flare by how much of its light source came through). Direct3D 9
 * has the same thing as an occlusion query. The count is in the console's pixels: ours, over the render scale squared. */
#define VISIBILITY_SLOTS 16384
static struct { IDirect3DQuery9 *query; unsigned char state; unsigned pixels; } g_visibility[VISIBILITY_SLOTS];     /* state: 0 never asked, 1 waiting, 2 known */
static IDirect3DQuery9 *g_query_open, *g_query_spare[64];
static unsigned g_query_spares, g_visibility_begun, g_visibility_known, g_visibility_seen, g_visibility_unsupported;

static void query_put_back(IDirect3DQuery9 *q)
{
	if (g_query_spares < 64) g_query_spare[g_query_spares++] = q; else IDirect3DQuery9_Release(q);
}
static void gx_visibility_begin_inner(void);
static void gx_visibility_begin_now(void)
{
	gx_u64 t0 = tsc(), spent;
	gx_visibility_begin_inner();
	spent = tsc() - t0; g_ct[CT_QUERIES] += spent; g_ct[CT_ALL_GX] += spent;
}
static void gx_visibility_begin_inner(void)
{
	g_visibility_begun++;
	if (!g_device || g_lost || g_visibility_unsupported) return;
	if (g_query_open) { IDirect3DQuery9_Issue(g_query_open, D3DISSUE_END); query_put_back(g_query_open); g_query_open = NULL; }     /* begun again: the count starts over */
	if (g_query_spares) g_query_open = g_query_spare[--g_query_spares];
	else if (FAILED(IDirect3DDevice9_CreateQuery(g_device, D3DQUERYTYPE_OCCLUSION, &g_query_open)))
	{
		g_query_open = NULL; g_visibility_unsupported = 1;
		note("this graphics device has no occlusion queries; every visibility test will say that nothing was visible (no lens flares)");
		return;
	}
	IDirect3DQuery9_Issue(g_query_open, D3DISSUE_BEGIN);
	if (FRAME_TRACE) h2n_log("       visibility test: begin\n");
}
static void gx_visibility_end_inner(unsigned index);
static void gx_visibility_end_now(unsigned index)
{
	gx_u64 t0 = tsc(), spent;
	gx_visibility_end_inner(index);
	spent = tsc() - t0; g_ct[CT_QUERIES] += spent; g_ct[CT_ALL_GX] += spent;
}
static void gx_visibility_end_inner(unsigned index)
{
	if (FRAME_TRACE) h2n_log("       visibility test: end, number %u\n", index);
	if (index >= VISIBILITY_SLOTS) { if (g_query_open) { IDirect3DQuery9_Issue(g_query_open, D3DISSUE_END); query_put_back(g_query_open); g_query_open = NULL; } return; }
	if (g_visibility[index].query) { query_put_back(g_visibility[index].query); g_visibility[index].query = NULL; }      /* an older test of this number that nobody read */
	if (!g_query_open) { g_visibility[index].state = 2; g_visibility[index].pixels = 0; return; }
	IDirect3DQuery9_Issue(g_query_open, D3DISSUE_END);
	g_visibility[index].query = g_query_open; g_visibility[index].state = 1;
	g_query_open = NULL;
}
int h2n_async_step(void);
static int gx_visibility_result_inner(unsigned index, unsigned *pixels);
static int gx_visibility_result_now(unsigned index, unsigned *pixels)
{
	gx_u64 t0 = tsc(), spent;
	int r = gx_visibility_result_inner(index, pixels);
	spent = tsc() - t0; g_ct[CT_QUERIES] += spent; g_ct[CT_ALL_GX] += spent;
	return r;
}
static int gx_visibility_result_inner(unsigned index, unsigned *pixels)
{
	DWORD count = 0;
	HRESULT hr;
	*pixels = 0;
	if (index >= VISIBILITY_SLOTS || !g_visibility[index].state) return -1;
	if (g_visibility[index].state == 1)
	{
		hr = g_visibility[index].query ? IDirect3DQuery9_GetData(g_visibility[index].query, &count, sizeof(count), D3DGETDATA_FLUSH) : E_FAIL;
		if (hr == S_FALSE && h2n_async_step())               /* (record/replay: the answer waited for - when it comes may not change what the game does) */
		{
			static unsigned late;
			LARGE_INTEGER f, now, until;
			QueryPerformanceFrequency(&f); QueryPerformanceCounter(&until); until.QuadPart += f.QuadPart / 10;     /* (at most 100 ms) */
			while (hr == S_FALSE && QueryPerformanceCounter(&now) && now.QuadPart < until.QuadPart) { YieldProcessor(); hr = IDirect3DQuery9_GetData(g_visibility[index].query, &count, sizeof(count), D3DGETDATA_FLUSH); }
			if (hr == S_FALSE && late++ < 5) h2n_log("       visibility test: number %u still not answered after 100 ms of waiting (a replay may part here)\n", index);
		}
		if (hr == S_FALSE) return 0;                         /* the graphics card has not got that far */
		if (FAILED(hr)) count = 0;
		if (g_visibility[index].query) { query_put_back(g_visibility[index].query); g_visibility[index].query = NULL; }
		g_visibility[index].pixels = (unsigned)(count / (g_sx * g_sy) + 0.5f);      /* (in the game's pixels) */
		g_visibility[index].state = 2;
		g_visibility_known++; if (g_visibility[index].pixels) g_visibility_seen++;
		if (FRAME_TRACE) h2n_log("       visibility test: number %u is known: %u pixels\n", index, g_visibility[index].pixels);
	}
	*pixels = g_visibility[index].pixels;
	return 1;
}
static void release_queries(void)       /* the device is being reset: queries do not outlive that */
{
	unsigned i;
	if (g_query_open) { IDirect3DQuery9_Release(g_query_open); g_query_open = NULL; }
	for (i = 0; i < g_query_spares; i++) IDirect3DQuery9_Release(g_query_spare[i]);
	g_query_spares = 0;
	for (i = 0; i < VISIBILITY_SLOTS; i++)
		if (g_visibility[i].query) { IDirect3DQuery9_Release(g_visibility[i].query); g_visibility[i].query = NULL; g_visibility[i].state = 2; g_visibility[i].pixels = 0; }
}

/* ================================================================ each frame ==== */
static void release_targets(void)
{
	unsigned i;
	for (i = 0; i < TARGET_SLOTS; i++) target_release(&g_targets[i]);
	if (g_scratch_color.surface) IDirect3DSurface9_Release(g_scratch_color.surface);
	memset(&g_scratch_color, 0, sizeof(g_scratch_color));
	g_color_target = NULL; g_depth_target = NULL;
	release_queries();
	for (i = 0; i < 4; i++) if (g_half_surface[i]) { IDirect3DSurface9_Release(g_half_surface[i]); g_half_surface[i] = NULL; }
	aa_release();
}

/* (hitch) called by timing.c at the end of every frame: total = the frame's ms, parts = timing.c's line for it (or NULL) */
void __cdecl h2n_gfx_hitch(double total, const char *parts)
{
	static gx_u64 ct0[CT_COUNT], tsc0;
	static double qpc0, per_ms;
	static int limit = -1;
	static unsigned logged;
	gx_u64 t1 = tsc();
	double q1 = hx_now();
	unsigned i;
	if (limit < 0) { limit = h2n_env_int("H2N_HITCH", 0); if (limit > 0) h2n_log("       hitch: frames longer than %d ms are logged one by one (H2N_HITCH)\n", limit); }
	if (!tsc0) { tsc0 = t1; qpc0 = q1; }
	else if (q1 - qpc0 > 200.0) per_ms = (double)(t1 - tsc0) / (q1 - qpc0);      /* the TSC's ticks a millisecond, over the whole run */
	if (limit > 0 && parts && total >= (double)limit && per_ms > 0.0 && logged < 400)
	{
		double d[CT_COUNT];
		for (i = 0; i < CT_COUNT; i++) d[i] = (double)(g_ct[i] >= ct0[i] ? g_ct[i] - ct0[i] : g_ct[i]) / per_ms;      /* (the 5 s report zeroes g_ct) */
		logged++;
		h2n_log("       hitch %u: frame %.1f ms (%s) | ours in the draw: GPU commands %.1f, surfaces %.1f, shaders %.1f (%u made), textures %.1f, vertices %.1f, state %.1f, draw calls %.1f, clears %.1f, visibility %.1f"
			" | textures made %u (%.1f ms, slowest %.1f), uploaded %u (%.1f, slowest %.1f); HUD sheets upgraded %u (%.1f, slowest %.1f: %ux%u, %s), hi-res files read %u (%.1f, slowest %.1f), enlarged here %u (%.1f, slowest %.1f), on the GPU %u (%.1f, slowest %.1f); surfaces made %u; letters' page rebuilt %u (%.1f ms, slowest %.1f; %u whole, %u patched, %u letters drawn); textures streamed: %ld queued, %ld done (%.1f ms on the worker), %ld at once (no free job)\n",
			logged, total, parts, d[CT_PUSH], d[CT_TARGETS], d[CT_SHADERS], g_shaders_made - g_hx_shaders0, d[CT_TEXTURES], d[CT_VERTICES], d[CT_STATE], d[CT_DRAWCALL], d[CT_CLEAR], d[CT_QUERIES],
			g_hx_create.n, g_hx_create.ms, g_hx_create.most, g_hx_upload.n, g_hx_upload.ms, g_hx_upload.most,
			g_hx_upgrade.n, g_hx_upgrade.ms, g_hx_upgrade.most, g_hx_big_w, g_hx_big_h, g_hx_big_redrawn ? "4x" : "left 1x",
			g_hx_bin.n, g_hx_bin.ms, g_hx_bin.most, g_hx_enlarge.n, g_hx_enlarge.ms, g_hx_enlarge.most, g_hx_gpu.n, g_hx_gpu.ms, g_hx_gpu.most, g_hx_targets, g_hx_text.n, g_hx_text.ms, g_hx_text.most, g_hx_text_full, g_hx_text_patched, g_hx_glyphs,
			(long)g_tj_queued, (long)g_tj_done, g_tj_busy_us / 1000.0, (long)g_tj_sync);
	}
	InterlockedExchange(&g_tj_queued, 0); InterlockedExchange(&g_tj_done, 0); InterlockedExchange(&g_tj_sync, 0); InterlockedExchange(&g_tj_busy_us, 0);
	memset(&g_hx_text, 0, sizeof(hx_ev)); memset(&g_hx_gpu, 0, sizeof(hx_ev)); g_hx_glyphs = 0; g_hx_text_full = 0; g_hx_text_patched = 0;
	memcpy(ct0, g_ct, sizeof(ct0));
	memset(&g_hx_upload, 0, sizeof(hx_ev)); memset(&g_hx_create, 0, sizeof(hx_ev)); memset(&g_hx_upgrade, 0, sizeof(hx_ev));
	memset(&g_hx_bin, 0, sizeof(hx_ev)); memset(&g_hx_enlarge, 0, sizeof(hx_ev));
	g_hx_big_ms = 0; g_hx_big_w = g_hx_big_h = 0; g_hx_shaders0 = g_shaders_made; g_hx_targets = 0;
}
/* s9r: every 5 s with the frame time (timing.c): this file's part of the draw, by part */
void __cdecl h2n_gfx_perf_report(unsigned frames, double draw_ms)
{
	static LARGE_INTEGER q0;
	static gx_u64 t0;
	LARGE_INTEGER q1, f;
	gx_u64 t1 = tsc();
	double per_ms, ours, gx, n = frames ? (double)frames : 1.0;
	QueryPerformanceCounter(&q1); QueryPerformanceFrequency(&f);
	if (!q0.QuadPart || !frames || q1.QuadPart <= q0.QuadPart || t1 <= t0) { q0 = q1; t0 = t1; memset(g_ct, 0, sizeof(g_ct)); g_calls_made = g_calls_saved = 0; g_remapped_draws = 0; g_converted_vertices = g_range_vertices = 0; g_targets_made = 0; return; }
	per_ms = (double)(t1 - t0) / ((double)(q1.QuadPart - q0.QuadPart) * 1000.0 / (double)f.QuadPart);
	q0 = q1; t0 = t1;
#define CT_MS(c) ((double)g_ct[c] / per_ms / n)
	gx = CT_MS(CT_ALL_GX); ours = gx + CT_MS(CT_PUSH);
	h2n_log("       picture time (ms a frame, of the draw's %.2f): ours %.2f = reading the game's GPU commands %.2f, draws %.2f (surfaces %.2f, depth copies for reading %.2f, "
		"shaders %.2f, textures %.2f, vertices %.2f, state and constants %.2f, Direct3D 9's draw calls %.2f, copies for draws that read what they draw into %.2f), clears %.2f, visibility tests %.2f; "
		"the game's own work and the rest %.2f; Direct3D 9 state calls %.0f a frame, %.0f left out as unchanged%s; vertices converted %.0f a frame (the draws' index ranges span %.0f), %.0f draws given only the vertices they use; surfaces made %.2f a frame\n",
		draw_ms, ours, CT_MS(CT_PUSH), gx - CT_MS(CT_CLEAR) - CT_MS(CT_QUERIES), CT_MS(CT_TARGETS), CT_MS(CT_DEPTHCOPY), CT_MS(CT_SHADERS), CT_MS(CT_TEXTURES),
		CT_MS(CT_VERTICES), CT_MS(CT_STATE), CT_MS(CT_DRAWCALL), CT_MS(CT_SELFREAD), CT_MS(CT_CLEAR), CT_MS(CT_QUERIES),
		draw_ms > ours ? draw_ms - ours : 0.0, g_calls_made / n, g_calls_saved / n, g_cache_on ? "" : " (H2N_GFXCACHE=0: none left out)", g_converted_vertices / n, g_range_vertices / n, g_remapped_draws / n, g_targets_made / n);
#undef CT_MS
	if (g_vc_on > 0 && frames)
		h2n_log("       vertex cache (a frame): %u draws from it (%u vertices), %u brought up to date, %u vertices decoded (%u entries made), %u draws the old way for changing data; %u entries, %.0f MB\n",
			g_vc_hits / frames, g_vc_hit_vertices / frames, g_vc_updated / frames, g_vc_redecoded / frames, g_vc_built / frames, g_vc_dynamic / frames, g_vc_entries, g_vc_bytes / 1048576.0);
	if (g_vc_on > 0 && frames)
		h2n_log("       vertex cache, draws not from it (a frame; vertices): range %u (%u), inline vertices %u (%u), a value for all vertices %u (%u), changing %u (%u), no inputs %u (%u)\n",
			g_vc_why[1] / frames, g_vc_why_v[1] / frames, g_vc_why[2] / frames, g_vc_why_v[2] / frames, g_vc_why[3] / frames, g_vc_why_v[3] / frames, g_vc_why[5] / frames, g_vc_why_v[5] / frames, g_vc_why[0] / frames, g_vc_why_v[0] / frames);
	if (g_ww > 0 && frames)
	{
		unsigned faults, closes, reads;
		h2n_ww_report(&faults, &closes, &reads);
		h2n_log("       write watching (a frame): textures not looked at %u, vertex cache draws not compared %u; and in these %u frames: the game's writes caught %u, ranges made read-only %u, file reads into watched memory %u; vertex cache compares: not watched before %u, written since %u, could not be watched %u\n",
			g_ww_skipped_textures / frames, g_ww_skipped_vc / frames, frames, faults, closes, reads, g_ww_vc_noentry / frames, g_ww_vc_dirty / frames, g_ww_vc_unwatched / frames);
	}
	g_ww_skipped_textures = g_ww_skipped_vc = g_ww_vc_dirty = g_ww_vc_unwatched = g_ww_vc_noentry = 0;
	memset(g_vc_why, 0, sizeof(g_vc_why)); memset(g_vc_why_v, 0, sizeof(g_vc_why_v));
	g_vc_hits = g_vc_hit_vertices = g_vc_updated = g_vc_redecoded = g_vc_built = g_vc_dynamic = g_vc_misses = 0;
	memset(g_ct, 0, sizeof(g_ct)); g_calls_made = g_calls_saved = 0; g_remapped_draws = 0; g_converted_vertices = g_range_vertices = 0; g_targets_made = 0;
}
void gx_report(void)
{
	if (g_device) h2n_log("picture: %u shaders made, %u refused by Direct3D 9, %u faults found by this build's own check of them; visibility tests: %u begun, %u answered, %u of those saw something; the depth buffer was copied for reading %u times (%u passes); %u draws read the surface they drew into\n",
		g_shaders_made, g_shaders_refused, g_shader_problems, g_visibility_begun, g_visibility_known, g_visibility_seen, g_depth_copies, g_depth_copy_passes, g_self_reads);
	if (g_device) { aa_report(); if (aa_mode() == AA_TAA || aa_mode() == AA_DLSS) h2n_log("picture: anti-aliasing: %u 3D draws moved by the sub-pixel offsets\n", g_scene_jittered); }
}

void gx_frame_counts(unsigned *draws, unsigned *skipped, unsigned *uploads)
{
	*draws = g_draws; *skipped = g_draws_skipped; *uploads = g_texture_uploads;
	g_draws = 0; g_draws_skipped = 0; g_texture_uploads = 0;
}
/* ---- H2N_FPS=1 (s9v): the frames a second the window shows, counted over half a second, in its top left corner ----
 * Drawn on the window's own picture after the game's (dots of a 3x5 digit font, no texture), with every Direct3D 9 state
 * put back afterwards (a state block, and the target and depth surfaces, which a state block does not hold). */
static int g_fps_wanted = -1;                 /* the FPS counter (H2N_FPS; s10u: settable while the game runs) */
static IDirect3DStateBlock9 *g_fps_block;
static void dots_text(const char *text, int right);
static void fps_overlay(void)
{
	static DWORD start, frames, shown;
	char text[12];
	DWORD now = GetTickCount();
	if (g_fps_wanted < 0) g_fps_wanted = h2n_env_int("H2N_FPS", 0) ? 1 : 0;
	if (!g_fps_wanted || !g_device) return;
	frames++;
	if (!start) start = now;
	if (now - start >= 500) { shown = (DWORD)(frames * 1000.0 / (now - start) + 0.5); frames = 0; start = now; }
	snprintf(text, sizeof(text), "%lu", (unsigned long)(shown > 99999 ? 99999 : shown));
	dots_text(text, 0);
}
/* (theatre, timing.c) a replay paused, slowed or hurried: "||", "1/2", "4x", ">>" in the top right corner */
const char *__cdecl h2n_theatre_label(void);
static int theatre_bar(void);
static void theatre_overlay(void)
{
	const char *label;
	if (!g_device) return;
	if (theatre_bar() == 1) return;              /* (the timeline shows the speed itself) */
	label = h2n_theatre_label();
	if (label) dots_text(label, 1);
}
/* ---- (theatre) the timeline: a panel along the picture's bottom while a film plays - the play state and speed, the
 * mission, the time and the film's length, a track with where it is (and where a seek goes), and the controls' hints (the
 * controller's, or the keyboard's when that was used last). Shown, while it is on (Start / H; PC Options' Theatre Timeline), when paused, seeking, or for 4 s
 * after a control is used (timing.c h2n_theatre_bar). Text from an atlas of ASCII baked once from the game's own font
 * (Conduit, hud_hires\fonts; Segoe UI if it is not there), drawn on the window's picture as dots_text does. ---- */
int __cdecl h2n_theatre_bar(int *tick, int *paused, const char **speed, int *keyboard, const char **notice);   /* timing.c */
int __cdecl h2n_film_info(const char **map, int *diff);                                  /* input.c */
int __cdecl h2n_seek_goal(void);                                                         /* input.c */
const char *__cdecl h2n_mission_name(const char *map);                                   /* pcopts.c */
#define TB_W 1024
#define TB_H 512
#define TB_PX 64.0f
static IDirect3DTexture9 *g_tb_tex;
static stbtt_bakedchar g_tb_chars[95];
static float g_tb_white[2];                       /* (a solid block's texel, for the panel and the track) */
static unsigned char *g_tb_font;
static int g_tb_failed;
/* the controller's buttons: the game's own glyphs (its fonts' U+E100-E111: A B X Y, Black, White, the triggers, the d-pad,
   Start, Back, the sticks), from the 2x icon font when there is one (hud_hires\fonts\icons, as the HUD's text takes
   them), else the game's own conduit-13 (h2classic\Z\fonts); PlayStation icons (padicons.c) when those are the set shown */
#define TB_ICONS 18
static struct { float u0, v0, u1, v1, aspect; int ok; } g_tb_icon[TB_ICONS];
static int g_tb_icon_set = -1;
int h2n_pad_icon_draw(unsigned ch, unsigned char *dst, unsigned stride, int gw, int gh, int scale);   /* padicons.c */
/* character ch of a font file in the game's format, decoded (BGRA, caller frees), or NULL */
static unsigned *tb_font_glyph(const unsigned char *d, unsigned size, unsigned ch, int *w_out, int *h_out)
{
	unsigned missing, index, offset, n;
	unsigned short packed;
	short w, h;
	unsigned *out;
	if (!d || size < 0x40400) return NULL;
	memcpy(&missing, d + 0x400, 4); memcpy(&index, d + 0x400 + ch * 4, 4);
	if (index == missing || 0x40400u + (index + 1) * 16u > size) return NULL;
	memcpy(&packed, d + 0x40400 + index * 16 + 2, 2); memcpy(&w, d + 0x40400 + index * 16 + 4, 2); memcpy(&h, d + 0x40400 + index * 16 + 6, 2); memcpy(&offset, d + 0x40400 + index * 16 + 12, 4);
	if (w <= 0 || h <= 0 || w > 128 || h > 64 || offset >= size || packed > size - offset) return NULL;
	n = (unsigned)w * (unsigned)h;
	if (!(out = (unsigned *)malloc((size_t)n * 4))) return NULL;
	if (icon_decode(d + offset, packed, out, n) != n) { free(out); return NULL; }
	*w_out = w; *h_out = h;
	return out;
}
/* the icons into the atlas's bottom rows (from y0), each in a slot of its own */
static void tb_icons_build(unsigned char *base, int pitch, int y0)
{
	static unsigned char *game_font; static unsigned game_size; static int game_tried;
	int k, x = 16, ps = h2n_pad_icon_set() == 1, from_2x = 0;
	icon_fonts_load();
	if (!game_tried) { game_tried = 1; game_font = text_read_file(".\\h2classic\\Z\\fonts\\conduit-13", &game_size); }
	for (k = 0; k < TB_ICONS; k++)
	{
		unsigned ch = 0xe100u + (unsigned)k, *px = NULL;
		int w = 0, h = 0, gw = 0, gh = 0, y;
		unsigned *g1 = tb_font_glyph(game_font, game_size, ch, &gw, &gh);   /* (the game's 1x cell: its size) */
		g_tb_icon[k].ok = 0;
		if (g_icon_fonts[1].size && (px = tb_font_glyph(g_icon_fonts[1].data, g_icon_fonts[1].size, ch, &w, &h)) != NULL) from_2x = 1;
		else if (g1) { px = g1; g1 = NULL; w = gw; h = gh; }
		if (g1) free(g1);
		if (!px || x + w + 4 > TB_W || y0 + h > TB_H - 10) { free(px); continue; }
		for (y = 0; y < h; y++) memcpy(base + (y0 + y) * pitch + x * 4, px + y * w, (size_t)w * 4);
		free(px);
		if (ps && gw > 0 && gh > 0 && w % gw == 0 && h / gh == w / gw)
		{	/* PlayStation: drawn over the game's cells as padicons draws them in the text (the d-pad and sticks: the game's) */
			h2n_pad_icon_draw(ch, base + y0 * pitch + x * 4, (unsigned)pitch, gw, gh, w / gw);
		}
		g_tb_icon[k].u0 = (float)x / TB_W; g_tb_icon[k].v0 = (float)y0 / TB_H;
		g_tb_icon[k].u1 = (float)(x + w) / TB_W; g_tb_icon[k].v1 = (float)(y0 + h) / TB_H;
		g_tb_icon[k].aspect = (float)w / (float)h; g_tb_icon[k].ok = 1;
		x += w + 4;
	}
	g_tb_icon_set = ps;
	h2n_log("       theatre: the timeline's button icons from %s%s\n", from_2x ? "the 2x icon font (hud_hires\\fonts\\icons)" : "the game's font (Z\\fonts\\conduit-13)", ps ? ", PlayStation's drawn over them" : "");
}
typedef struct tb_vertex { float x, y, z, rhw; DWORD colour; float u, v; } tb_vertex;
static tb_vertex g_tb_v[6 * 600];
static unsigned g_tb_n;
static int tb_atlas(void)
{
	unsigned char *bits;
	D3DLOCKED_RECT lr;
	int rows, x, y;
	if (g_tb_tex && g_tb_icon_set != (h2n_pad_icon_set() == 1)) { IDirect3DTexture9_Release(g_tb_tex); g_tb_tex = NULL; g_tb_failed = 0; }   /* (the icon set changed: made again) */
	if (g_tb_tex) return 1;
	if (g_tb_failed) return 0;
	g_tb_failed = 1;
	if (!g_tb_font)
	{
		unsigned size = 0;
		char path[MAX_PATH];
		g_tb_font = text_read_file(".\\h2classic\\hud_hires\\fonts\\conduit.otf", &size);
		if (!g_tb_font) { GetWindowsDirectoryA(path, sizeof(path)); strncat(path, "\\Fonts\\segoeui.ttf", sizeof(path) - strlen(path) - 1); g_tb_font = text_read_file(path, &size); }
		if (!g_tb_font) { h2n_log("       theatre: no font for the timeline (conduit.otf, segoeui.ttf): none drawn\n"); return 0; }
	}
	if (!(bits = (unsigned char *)calloc(TB_W, TB_H))) return 0;
	rows = stbtt_BakeFontBitmap(g_tb_font, stbtt_GetFontOffsetForIndex(g_tb_font, 0), TB_PX, bits, TB_W, TB_H, 32, 95, g_tb_chars);
	if (rows <= 0 || rows > TB_H - 52) { free(bits); h2n_log("       theatre: the timeline's font did not fit its atlas: none drawn\n"); return 0; }
	for (y = TB_H - 8; y < TB_H; y++) for (x = 0; x < 8; x++) bits[y * TB_W + x] = 255;
	g_tb_white[0] = 4.0f / TB_W; g_tb_white[1] = (TB_H - 4.0f) / TB_H;
	if (FAILED(IDirect3DDevice9_CreateTexture(g_device, TB_W, TB_H, 1, g_ex ? D3DUSAGE_DYNAMIC : 0, D3DFMT_A8R8G8B8, g_ex ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED, &g_tb_tex, NULL)))
	{ g_tb_tex = NULL; free(bits); h2n_log("       theatre: the timeline's texture could not be made: none drawn\n"); return 0; }
	if (SUCCEEDED(IDirect3DTexture9_LockRect(g_tb_tex, 0, &lr, NULL, g_ex ? D3DLOCK_DISCARD : 0)))
	{
		for (y = 0; y < TB_H; y++)
		{
			DWORD *row = (DWORD *)((unsigned char *)lr.pBits + y * lr.Pitch);
			for (x = 0; x < TB_W; x++) row[x] = ((DWORD)bits[y * TB_W + x] << 24) | 0xffffffu;
		}
		tb_icons_build((unsigned char *)lr.pBits, lr.Pitch, TB_H - 50);
		IDirect3DTexture9_UnlockRect(g_tb_tex, 0);
	}
	free(bits);
	g_tb_failed = 0;
	return 1;
}
static void tb_quad(float l, float t, float r, float b, DWORD c, float u0, float v0, float u1, float v1)
{
	tb_vertex q[6] = { { l, t, 0, 1, c, u0, v0 }, { r, t, 0, 1, c, u1, v0 }, { l, b, 0, 1, c, u0, v1 }, { r, t, 0, 1, c, u1, v0 }, { r, b, 0, 1, c, u1, v1 }, { l, b, 0, 1, c, u0, v1 } };
	if (g_tb_n + 6 > sizeof(g_tb_v) / sizeof(g_tb_v[0])) return;
	memcpy(g_tb_v + g_tb_n, q, sizeof(q)); g_tb_n += 6;
}
static void tb_rect(float l, float t, float r, float b, DWORD c) { tb_quad(l, t, r, b, c, g_tb_white[0], g_tb_white[1], g_tb_white[0], g_tb_white[1]); }
static void tb_tri(float x0, float y0, float x1, float y1, float x2, float y2, DWORD c)
{
	tb_vertex q[3] = { { x0, y0, 0, 1, c, g_tb_white[0], g_tb_white[1] }, { x1, y1, 0, 1, c, g_tb_white[0], g_tb_white[1] }, { x2, y2, 0, 1, c, g_tb_white[0], g_tb_white[1] } };
	if (g_tb_n + 3 > sizeof(g_tb_v) / sizeof(g_tb_v[0])) return;
	memcpy(g_tb_v + g_tb_n, q, sizeof(q)); g_tb_n += 3;
}
static float tb_width(const char *text, float size)
{
	float w = 0.0f;
	for (; *text; text++) if (*text >= 32 && *text < 127) w += g_tb_chars[*text - 32].xadvance;
	return w * size / TB_PX;
}
/* text with its baseline at y, from x; the width taken back */
static float tb_text(float x, float y, const char *text, float size, DWORD c)
{
	float k = size / TB_PX, px = 0.0f, py = 0.0f;
	for (; *text; text++)
	{
		stbtt_aligned_quad q;
		if (*text < 32 || *text >= 127) continue;
		stbtt_GetBakedQuad(g_tb_chars, TB_W, TB_H, *text - 32, &px, &py, &q, 1);
		if (q.x1 > q.x0) tb_quad(x + q.x0 * k, y + q.y0 * k, x + q.x1 * k, y + q.y1 * k, c, q.s0, q.t0, q.s1, q.t1);
	}
	return px * k;
}
/* a button's tag (its name on a coloured block) and what it does; the width taken */
static float tb_hint(float x, float y, float size, const char *button, const char *does, int draw)
{
	static const struct { const char *tag; signed char icons[3]; } k_icons[] = {
		{ "A", { 0, -1 } }, { "X", { 2, -1 } }, { "Y", { 3, -1 } }, { "LB RB", { 5, 4, -1 } }, { "LT RT", { 6, 7, -1 } }, { "D-pad", { 8, 9, -1 } },
		{ "D-pad >", { 11, -1 } }, { "Start", { 12, -1 } }, { "Back", { 13, -1 } }, { "L stick", { 14, -1 } }, { "R stick", { 15, -1 } } };
	DWORD fill = 0xff505860u, ink = 0xffffffffu;
	unsigned t;
	for (t = 0; t < sizeof(k_icons) / sizeof(k_icons[0]); t++)
		if (!strcmp(button, k_icons[t].tag))
		{	/* the game's own button pictures, the text's height and a little more */
			float ih = size * 1.25f, w = 0.0f;
			int i, all = 1;
			for (i = 0; k_icons[t].icons[i] >= 0; i++) all &= g_tb_icon[k_icons[t].icons[i]].ok;
			if (!all) break;
			for (i = 0; k_icons[t].icons[i] >= 0; i++)
			{
				int k = k_icons[t].icons[i];
				float iw = ih * g_tb_icon[k].aspect;
				if (draw) tb_quad(x + w, y - size * 0.98f, x + w + iw, y - size * 0.98f + ih, 0xffffffffu, g_tb_icon[k].u0, g_tb_icon[k].v0, g_tb_icon[k].u1, g_tb_icon[k].v1);
				w += iw + size * 0.12f;
			}
			w += size * 0.25f;
			if (draw) tb_text(x + w, y, does, size, 0xffd8dde4u);
			return w + tb_width(does, size) + size * 1.3f;
		}
	float pad = size * 0.3f, bw = tb_width(button, size) + pad * 2, w;
	if (!strcmp(button, "A")) fill = 0xff2e9e3eu;
	else if (!strcmp(button, "B")) fill = 0xffc83232u;
	else if (!strcmp(button, "X")) fill = 0xff2f62d0u;
	else if (!strcmp(button, "Y")) { fill = 0xffe0b820u; ink = 0xff101010u; }
	if (bw < size * 1.1f) bw = size * 1.1f;
	if (draw)
	{
		tb_rect(x, y - size * 0.95f, x + bw, y + size * 0.3f, fill);
		tb_text(x + (bw - tb_width(button, size)) * 0.5f, y, button, size, ink);
	}
	w = bw + size * 0.35f;
	if (draw) tb_text(x + w, y, does, size, 0xffd8dde4u);
	return w + tb_width(does, size) + size * 1.3f;
}
static void tb_clock(char *out, size_t n, int ticks)
{
	int s = ticks > 0 ? ticks / 30 : 0;
	if (s >= 3600) snprintf(out, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
	else snprintf(out, n, "%d:%02d", s / 60, s % 60);
}
static int theatre_bar(void)
{
	static const char *const diffs[4] = { "Easy", "Normal", "Heroic", "Legendary" };
	static const char *const pad_hints[][2] = { { "A", "Play / Pause" }, { "D-pad", "Speed" }, { "X", "Normal" }, { "LB RB", "-30 s / +30 s" }, { "Y", "Free camera" }, { "Start", "Hide" }, { "Back", "Exit" } };
	static const char *const pad_paused[2] = { "D-pad >", "Step" };
	static const char *const pad_free[][2] = { { "L stick", "Fly" }, { "R stick", "Look" }, { "LT RT", "Down / Up" }, { "L stick", "Click: Faster" } };
	static const char *const key_hints[][2] = { { "Space", "Play / Pause" }, { "[ ]", "Speed" }, { "Backspace", "Normal" }, { "Left Right", "-30 s / +30 s" }, { "Home", "Start" }, { "F", "Free camera" }, { "H", "Hide" }, { "Esc", "Exit" } };
	static const char *const key_paused[2] = { ".", "Step" };
	static const char *const key_free[][2] = { { "W A S D", "Fly" }, { "Mouse", "Look" }, { "Q E", "Down / Up" }, { "Shift", "Faster" } };
	int tick, paused, keyboard, end, diff = -1, goal, k, free_cam = h2n_fc_holds_mouse(), what;
	const char *speed, *map = NULL, *mission, *notice = NULL;
	char left[64], title[96], right[48], a[24], b[24];
	float W, H, L, T, u, x0, x1, top, big, small, y, x, track_l, track_r, f, hw;
	IDirect3DSurface9 *back = NULL, *target = NULL, *depth = NULL;
	if (!(what = h2n_theatre_bar(&tick, &paused, &speed, &keyboard, &notice)) || !tb_atlas()) return 0;
	end = h2n_film_info(&map, &diff);
	goal = h2n_seek_goal();
	W = (float)(g_new_window ? g_picture_rect.right - g_picture_rect.left : (LONG)g_window_width);
	H = (float)(g_new_window ? g_picture_rect.bottom - g_picture_rect.top : (LONG)g_window_height);
	L = g_new_window ? (float)g_picture_rect.left : 0.0f; T = g_new_window ? (float)g_picture_rect.top : 0.0f;
	if (W < 64 || H < 64) return 0;
	u = H / 100.0f;
	x0 = L + 4 * u; x1 = L + W - 4 * u;
	big = 3.0f * u; small = 2.2f * u;
	g_tb_n = 0;
	if (notice)
	{	/* the timeline's mode, just changed: in the top right corner */
		float nw = tb_width(notice, big) + 3 * u;
		tb_rect(x1 - nw, T + 4 * u, x1, T + 9.5f * u, 0xa0000000u);
		tb_text(x1 - nw + 1.5f * u, T + 7.8f * u, notice, big, 0xffffffffu);
	}
	if (what != 1) goto draw;
	/* the hints: the controls for what is being used (the free camera's on a row of their own), in as many rows as the
	   panel's width needs */
	const char *list[16][2];
	int n = 0, row_of[16], rows = 1;
	float row_w[4] = { 0, 0, 0, 0 };
	if (keyboard) { for (k = 0; k < 8; k++) { list[n][0] = key_hints[k][0]; list[n++][1] = key_hints[k][1]; } if (paused) { list[n][0] = key_paused[0]; list[n++][1] = key_paused[1]; } }
	else { for (k = 0; k < 7; k++) { list[n][0] = pad_hints[k][0]; list[n++][1] = pad_hints[k][1]; } if (paused) { list[n][0] = pad_paused[0]; list[n++][1] = pad_paused[1]; } }
	hw = x1 - x0 - 4 * u;
	{
		int first_free = n;
		if (free_cam) for (k = 0; k < 4 && n < 16; k++) { list[n][0] = keyboard ? key_free[k][0] : pad_free[k][0]; list[n++][1] = keyboard ? key_free[k][1] : pad_free[k][1]; }
		for (k = 0; k < n; k++)
		{
			float w = tb_hint(0, 0, small, list[k][0], list[k][1], 0);
			int r = rows - 1;
			if ((k == first_free || row_w[r] + w > hw) && row_w[r] > 0 && rows < 4) r = rows++;
			row_of[k] = r; row_w[r] += w;
		}
	}
	top = T + H - 4 * u - 10.4f * u - rows * 3.6f * u;
	tb_rect(x0, top, x1, T + H - 4 * u, 0xa0000000u);
	/* the first row: the state and speed; the mission; the time */
	y = top + 4.2f * u;
	if (paused) { tb_rect(x0 + 2 * u, y - big * 0.75f, x0 + 2.6f * u, y, 0xffffffffu); tb_rect(x0 + 3.2f * u, y - big * 0.75f, x0 + 3.8f * u, y, 0xffffffffu); }
	else tb_tri(x0 + 2 * u, y - big * 0.8f, x0 + 2 * u, y, x0 + 3.8f * u, y - big * 0.4f, 0xffffffffu);
	snprintf(left, sizeof(left), "%s", paused ? "Paused" : speed);
	if (left[0] >= 'a' && left[0] <= 'z') left[0] = (char)(left[0] - 32);
	tb_text(x0 + 5 * u, y, left, big, 0xffffffffu);
	mission = map ? h2n_mission_name(map) : NULL;
	if (mission || map) snprintf(title, sizeof(title), "%s%s%s", mission ? mission : map, diff >= 0 && diff < 4 ? "  -  " : "", diff >= 0 && diff < 4 ? diffs[diff] : "");
	else title[0] = 0;
	if (title[0]) tb_text(L + (W - tb_width(title, big)) * 0.5f, y, title, big, 0xffe8ecf0u);
	tb_clock(a, sizeof(a), tick); tb_clock(b, sizeof(b), end);
	if (end > 0) snprintf(right, sizeof(right), "%s / %s", a, b); else snprintf(right, sizeof(right), "%s", a);
	tb_text(x1 - 2 * u - tb_width(right, big), y, right, big, 0xffffffffu);
	/* the track */
	y = top + 7.2f * u;
	track_l = x0 + 2 * u; track_r = x1 - 2 * u;
	f = end > 0 ? (float)tick / (float)end : 0.0f; if (f > 1.0f) f = 1.0f; if (f < 0.0f) f = 0.0f;
	tb_rect(track_l, y - 0.35f * u, track_r, y + 0.35f * u, 0xff3a4048u);
	tb_rect(track_l, y - 0.35f * u, track_l + (track_r - track_l) * f, y + 0.35f * u, 0xff5ab4ffu);
	if (goal >= 0 && end > 0)
	{
		float g = (float)goal / (float)end; if (g > 1.0f) g = 1.0f;
		x = track_l + (track_r - track_l) * g;
		tb_rect(x - 0.25f * u, y - 1.0f * u, x + 0.25f * u, y + 1.0f * u, 0xffffd040u);
	}
	x = track_l + (track_r - track_l) * f;
	tb_rect(x - 0.4f * u, y - 1.1f * u, x + 0.4f * u, y + 1.1f * u, 0xffffffffu);
	{
		int r;
		for (r = 0; r < rows; r++)
		{
			float size = row_w[r] > hw ? small * hw / row_w[r] : small;
			x = L + (W - (row_w[r] > hw ? hw : row_w[r])) * 0.5f; y = top + 11.6f * u + r * 3.6f * u;
			for (k = 0; k < n; k++) if (row_of[k] == r) x += tb_hint(x, y, size, list[k][0], list[k][1], 1);
		}
	}
draw:
	/* drawn on the window's picture, every state put back */
	if (!g_fps_block && FAILED(IDirect3DDevice9_CreateStateBlock(g_device, D3DSBT_ALL, &g_fps_block))) return 0;
	IDirect3DStateBlock9_Capture(g_fps_block);
	IDirect3DDevice9_GetRenderTarget(g_device, 0, &target);
	IDirect3DDevice9_GetDepthStencilSurface(g_device, &depth);
	if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(g_device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back)))
	{
		IDirect3DDevice9_SetRenderTarget(g_device, 0, back);
		IDirect3DDevice9_SetDepthStencilSurface(g_device, NULL);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZWRITEENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHABLENDENABLE, TRUE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_BLENDOP, D3DBLENDOP_ADD);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHATESTENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_STENCILENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_SCISSORTESTENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_FILLMODE, D3DFILL_SOLID);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_LIGHTING, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_COLORWRITEENABLE, 0xf);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRGBWRITEENABLE, FALSE);
		IDirect3DDevice9_SetTexture(g_device, 0, (IDirect3DBaseTexture9 *)g_tb_tex);
		IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
		IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
		IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
		IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
		IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
		IDirect3DDevice9_SetSamplerState(g_device, 0, D3DSAMP_SRGBTEXTURE, FALSE);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXCOORDINDEX, 0);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
		IDirect3DDevice9_SetTextureStageState(g_device, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
		IDirect3DDevice9_SetTextureStageState(g_device, 1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
		IDirect3DDevice9_SetPixelShader(g_device, NULL);
		IDirect3DDevice9_SetVertexShader(g_device, NULL);
		IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
		IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLELIST, g_tb_n / 3, g_tb_v, sizeof(g_tb_v[0]));
		IDirect3DDevice9_SetRenderTarget(g_device, 0, target);
		IDirect3DDevice9_SetDepthStencilSurface(g_device, depth);
		IDirect3DSurface9_Release(back);
	}
	if (target) IDirect3DSurface9_Release(target);
	if (depth) IDirect3DSurface9_Release(depth);
	IDirect3DStateBlock9_Apply(g_fps_block);
	return what;
}
/* a few letters in dots of a 3x5 font, on black, in the picture's top left (right = 0) or top right corner */
static void dots_text(const char *text, int right)
{
	static const unsigned short glyph[10] = { 0x7b6f, 0x2c97, 0x73e7, 0x73cf, 0x5bc9, 0x79cf, 0x79ef, 0x7249, 0x7bef, 0x7bcf };  /* 3x5, row by row */
	struct dot { float x, y, z, rhw; DWORD colour; } v[6 * 96];
	IDirect3DSurface9 *back = NULL, *target = NULL, *depth = NULL;
	unsigned n = 0, digits = (unsigned)strlen(text);
	float d, x0, y0;
	if (digits > 6) digits = 6;
	if (!g_fps_block && FAILED(IDirect3DDevice9_CreateStateBlock(g_device, D3DSBT_ALL, &g_fps_block))) { g_fps_wanted = 0; h2n_log("       picture: H2N_FPS: no state block, no counter\n"); return; }
	d = (float)(g_window_height / 180 > 2 ? g_window_height / 180 : 2);
	x0 = d * 2; y0 = d * 2;
	if (right) x0 = (float)(g_new_window ? g_picture_rect.right - g_picture_rect.left : (LONG)g_window_width) - d * 2 - digits * 4 * d + d;
	if (g_new_window) { x0 += (float)g_picture_rect.left; y0 += (float)g_picture_rect.top; }
#define H2N_QUAD(l, t, r, b, c) do { struct dot q[6] = { { l, t, 0, 1, c }, { r, t, 0, 1, c }, { l, b, 0, 1, c }, { r, t, 0, 1, c }, { r, b, 0, 1, c }, { l, b, 0, 1, c } }; \
		memcpy(v + n, q, sizeof(q)); n += 6; } while (0)
	H2N_QUAD(x0 - d, y0 - d, x0 + digits * 4 * d, y0 + 6 * d, 0xff000000u);
	for (unsigned c = 0; c < digits; c++)
	{
		char ch = text[c];
		unsigned g = ch >= '0' && ch <= '9' ? glyph[ch - '0'] : ch == '/' ? 0x12a4 : ch == 'x' ? 0x0aa8 : ch == '|' ? 0x2492 : ch == '>' ? 0x4454 : 0;
		for (int bit = 0; bit < 15; bit++)
			if (g >> (14 - bit) & 1)
			{
				float l = x0 + c * 4 * d + (bit % 3) * d, t = y0 + (bit / 3) * d;
				H2N_QUAD(l, t, l + d, t + d, 0xffffffffu);
			}
	}
#undef H2N_QUAD
	IDirect3DStateBlock9_Capture(g_fps_block);
	IDirect3DDevice9_GetRenderTarget(g_device, 0, &target);
	IDirect3DDevice9_GetDepthStencilSurface(g_device, &depth);
	if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(g_device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back)))
	{
		IDirect3DDevice9_SetRenderTarget(g_device, 0, back);
		IDirect3DDevice9_SetDepthStencilSurface(g_device, NULL);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_ZWRITEENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHABLENDENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_ALPHATESTENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_STENCILENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_SCISSORTESTENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_CULLMODE, D3DCULL_NONE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_FILLMODE, D3DFILL_SOLID);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_LIGHTING, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_FOGENABLE, FALSE);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_COLORWRITEENABLE, 0xf);
		IDirect3DDevice9_SetRenderState(g_device, D3DRS_SRGBWRITEENABLE, FALSE);
		IDirect3DDevice9_SetTexture(g_device, 0, NULL);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
		IDirect3DDevice9_SetTextureStageState(g_device, 0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
		IDirect3DDevice9_SetTextureStageState(g_device, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
		IDirect3DDevice9_SetPixelShader(g_device, NULL);
		IDirect3DDevice9_SetVertexShader(g_device, NULL);
		IDirect3DDevice9_SetFVF(g_device, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
		IDirect3DDevice9_DrawPrimitiveUP(g_device, D3DPT_TRIANGLELIST, n / 3, v, sizeof(v[0]));
		IDirect3DDevice9_SetRenderTarget(g_device, 0, target);
		IDirect3DDevice9_SetDepthStencilSurface(g_device, depth);
		IDirect3DSurface9_Release(back);
	}
	if (target) IDirect3DSurface9_Release(target);
	if (depth) IDirect3DSurface9_Release(depth);
	IDirect3DStateBlock9_Apply(g_fps_block);
}

/* ================================================================ (s10u) the settings, changed while the game runs ====
 * H2Classic Settings can stay open (or be opened) while the game runs; it saves h2classic\settings.ini at every change
 * and tells the game, which reads the file again between two frames (main.c h2n_live_poll) and calls these for what
 * changed. Only the window from the settings is changed (the test window stays as it was started).
 *   Display Mode: the same window, given the other frame and place - no new device.
 *   Window Size: the back buffer is the window's picture, so the device is reset to the new size (as after a lost
 *     device: every surface drawn into is let go first and made again by the next draws).
 *   Render Scale: the surfaces are let go and made again at the new multiple; the device stays.
 *   Aspect Ratio: xapi.c has given the game its widescreen setting and the factor; here the picture's place in the window. */
void __cdecl gx_fps_live(void) { g_fps_wanted = h2n_env_int("H2N_FPS", 0) ? 1 : 0; }
/* (s11a) Frame Limit (H2N_FPSLIMIT: 30, 60, 90, 120; 0 or unset = uncapped): before each Present, the frame waits until
   1/limit of a second has passed since the last one was due - a high-resolution waitable timer for most of the wait,
   a spin for the last part. The game's time is the vblanks a frame took (timing.c), so a held frame is a longer frame to
   it and nothing runs slow. Above 30 it needs Unlock Performance; with VSync on the display's rate is the ceiling. */
static int g_limit = -1;
static LONGLONG g_limit_due, g_limit_freq;
static HANDLE g_limit_timer;
void __cdecl gx_fpslimit_live(void) { g_limit = -1; }
static int g_limit_forced;                     /* (theatre in the menu, timing.c) a film's frames held to the display's rate */
void __cdecl gx_fpslimit_force(int fps) { g_limit_forced = fps; g_limit = -1; }
static void frame_limit_wait(void)
{
	LARGE_INTEGER now;
	LONGLONG period;
	if (g_limit < 0)
	{
		g_limit = g_limit_forced > 0 ? g_limit_forced : h2n_env_int("H2N_FPSLIMIT", 0);
		if (g_limit < 0 || (g_limit > 0 && g_limit < 10) || g_limit > 1000) g_limit = 0;
		g_limit_due = 0;
		if (!g_limit_freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_limit_freq = f.QuadPart; }
		if (g_limit && !g_limit_timer)
		{
			g_limit_timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
			if (!g_limit_timer) g_limit_timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS);
		}
		if (g_limit) h2n_log("       picture: Frame Limit %d a second\n", g_limit);
		else h2n_log("       picture: Frame Limit off (uncapped)\n");
	}
	if (!g_limit) return;
	{	/* (theatre, timing.c) a replay hurried: more frames a second; as fast as it goes: none held */
		double __cdecl h2n_theatre_pace(double limit);
		double rate = h2n_theatre_pace((double)g_limit);
		if (rate <= 0.0) { g_limit_due = 0; return; }
		period = (LONGLONG)((double)g_limit_freq / rate);
	}
	QueryPerformanceCounter(&now);
	if (!g_limit_due || now.QuadPart - g_limit_due > period * 4) { g_limit_due = now.QuadPart + period; return; }   /* (first frame, or far behind: start again) */
	for (;;)
	{
		LONGLONG left;
		QueryPerformanceCounter(&now);
		left = g_limit_due - now.QuadPart;
		if (left <= 0) break;
		if (left > g_limit_freq / 500 && g_limit_timer)     /* more than 2 ms left: sleep all but 1.5 ms of it */
		{
			LARGE_INTEGER when;
			when.QuadPart = -(LONGLONG)((double)(left - g_limit_freq * 3 / 2000) * 10000000.0 / (double)g_limit_freq);
			if (when.QuadPart < 0 && SetWaitableTimer(g_limit_timer, &when, 0, NULL, NULL, FALSE)) WaitForSingleObject(g_limit_timer, 50);
			else Sleep(0);
		}
		else if (left > g_limit_freq / 500) Sleep(1);
		else YieldProcessor();
	}
	g_limit_due += period;
	if (now.QuadPart - g_limit_due > period) g_limit_due = now.QuadPart;   /* (a late frame does not earn a burst after it) */
}
void __cdecl gx_aa_live(void) { if (g_device && !g_lost) { aa_live(); ss_forget(); } }
/* (s11a) Hi-Res HUD changed while the game runs (PC Options, settings.ini hud_hires). Turned on: a sheet is enlarged the
 * next time it is bound while a HUD element or menu picture draws (texture_for already checks on every bind), and the
 * letters' page is redrawn at 4x. Turned off: each enlarged texture is let go, and is made again at the game's size from
 * the game's pixels the next time it is bound (the entry keeps its memory, so texture_for remakes it). */
void __cdecl gx_hud_live(void)
{
	int on = h2n_env_int("H2N_HUDHIRES", 0) ? 1 : 0;
	unsigned i, dropped = 0;
	if (on == hudhires_on()) return;
	g_hudhires = on;
	if (!on)
		for (i = 0; i < TEXTURE_SLOTS; i++)
		{
			texture_entry *e = &g_textures[i];
			if (e->memory && e->texture && e->hires) { texture_drop(&e->texture, &e->staging); e->hires = 0; dropped++; }
		}
	g_tp_memory = NULL;
	if (!on) hires_cache_clear();
	note("HUD hi-res turned %s while the game runs%s", on ? "on: sheets are enlarged as they are drawn" : "off", on ? "" : ": the enlarged sheets go back to the game's size");
	if (!on) note("HUD hi-res: %u enlarged textures let go", dropped);
}
static HRESULT reset_device(void)
{
	vc_device_lost();
	return g_ex ? IDirect3DDevice9Ex_ResetEx((IDirect3DDevice9Ex *)g_device, &g_pp, NULL) : IDirect3DDevice9_Reset(g_device, &g_pp);
}
/* (s10w) the picture made the window's size, and the surfaces made again for another render scale: the device is reset to
 * the window's inside when that is not the back buffer's size, as after a lost device. Returns what was done (1 the size,
 * 2 the scale). Between two frames only. */
static int picture_refit(void)
{
	int cw = 0, ch = 0, size_changed, scale_changed, pw, ph;
	float sx, sy;
	unsigned i;
	if (!picture_client(&cw, &ch) || (cw == g_refused_w && ch == g_refused_h)) { cw = (int)g_window_width; ch = (int)g_window_height; }
	size_changed = (unsigned)cw != g_window_width || (unsigned)ch != g_window_height;
	/* (s11a) the render scale for the picture this window will have (Native follows the window's size) */
	picture_size(cw, ch, &pw, &ph);
	wanted_scale(pw, ph, &sx, &sy);
	scale_changed = sx != g_sx || sy != g_sy;
	if (size_changed || scale_changed)
	{
		/* nothing of the old sizes stays bound or kept, as when the device was lost */
		IDirect3DSurface9 *back = NULL;
		if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(g_device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) && back) { IDirect3DDevice9_SetRenderTarget(g_device, 0, back); IDirect3DSurface9_Release(back); }
		IDirect3DDevice9_SetDepthStencilSurface(g_device, NULL);
		for (i = 0; i < 16; i++) IDirect3DDevice9_SetTexture(g_device, i, NULL);
		release_targets();
		for (i = 0; i < 2; i++) { if (g_read_surface[i]) IDirect3DSurface9_Release(g_read_surface[i]); g_read_surface[i] = NULL; }
		g_read_width = 0;
		for (i = 0; i < 4; i++) { if (g_half_surface[i]) { IDirect3DSurface9_Release(g_half_surface[i]); g_half_surface[i] = NULL; } g_half_size[i] = 0; }
		if (g_fps_block) { IDirect3DStateBlock9_Release(g_fps_block); g_fps_block = NULL; }
	}
	if (size_changed)
	{
		D3DPRESENT_PARAMETERS was = g_pp;
		HRESULT hr;
		g_pp.BackBufferWidth = (UINT)cw; g_pp.BackBufferHeight = (UINT)ch;
		hr = reset_device();
		if (g_window) InvalidateRect(g_window, NULL, TRUE);     /* (s11a) black again where the last picture was and this one is not */
		if (FAILED(hr))
		{
			h2n_log("*** picture: the device did not take the window's size %dx%d (%08lx); the picture stays %ux%u and is fitted to the window\n", cw, ch, (unsigned long)hr, g_window_width, g_window_height);
			g_refused_w = cw; g_refused_h = ch;
			g_pp = was;
			cw = (int)g_window_width; ch = (int)g_window_height; size_changed = 0;
			if (FAILED(reset_device())) { g_lost = 1; h2n_log("       picture: the graphics device has to be reset again (frame %u)\n", g_frame); }
		}
		else { g_refused_w = g_refused_h = 0; }
	}
	if (size_changed || scale_changed) set_defaults();
	picture_fit(cw, ch);
	if (!size_changed && (unsigned)cw == g_window_width)
	{	/* (the device kept the old size: the scale for that picture) */
		picture_size(cw, ch, &pw, &ph);
		wanted_scale(pw, ph, &sx, &sy);
	}
	g_sx = sx; g_sy = sy;
	if (!g_lost)
	{	/* black over the whole picture once: the game's picture covers its own rectangle only */
		IDirect3DSurface9 *back = NULL;
		if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(g_device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) && back)
		{
			IDirect3DDevice9_ColorFill(g_device, back, NULL, 0);
			IDirect3DSurface9_Release(back);
			IDirect3DDevice9_Present(g_device, NULL, NULL, NULL, NULL);
		}
	}
	InvalidateRect(g_window, NULL, TRUE);
	return (size_changed ? 1 : 0) | (scale_changed ? 2 : 0);
}
void __cdecl gx_live(void)
{
	const char *size_text = getenv("H2N_WINDOW_SIZE"), *mode_text = getenv("H2N_DISPLAY");
	int want_w = 0, want_h = 0, screen_w = GetSystemMetrics(SM_CXSCREEN), screen_h = GetSystemMetrics(SM_CYSCREEN), mode, done;
	int want_changed, mode_changed;
	if (!g_device || g_lost) return;
	if (!g_new_window) { h2n_log("       picture: the settings changed, but this is the test window (no window size or display mode at the start): it stays as it is\n"); return; }
	/* the same reading of the settings as when the window was opened (gx_open) */
	if (size_text) sscanf(size_text, "%dx%d", &want_w, &want_h);
	mode = !mode_text ? 0 : !_stricmp(mode_text, "fullscreen") ? 2 : !_stricmp(mode_text, "borderless") ? 1 : 0;
	if (want_w < 320 || want_h < 240 || want_w > 16384 || want_h > 16384) { want_w = mode ? screen_w : 1280; want_h = mode ? screen_h : 960; }
	want_changed = want_w != g_want_w || want_h != g_want_h;
	mode_changed = mode != g_display_mode;
	g_want_w = want_w; g_want_h = want_h;
	if (mode_changed || want_changed)
	{	/* (s11a) full screen's picture at the Resolution; the window's own size for the others */
		g_mode_w = mode == 2 && size_text ? want_w : 0; g_mode_h = mode == 2 && size_text ? want_h : 0;
	}
	if (mode_changed || (want_changed && mode != 1))
	{
		/* the same window with the other frame and place: over the screen without a frame (borderless, full screen - that
		   one on top of every window, as at the start), or a framed window whose inside is Window Size (or what of it
		   Windows lets a window on this screen have) */
		DWORD style = mode ? WS_POPUP : WS_OVERLAPPEDWINDOW;
		RECT r, at;
		int x = 0, y = 0, w = screen_w, h = screen_h;
		if (!mode)
		{
			r.left = 0; r.top = 0; r.right = want_w; r.bottom = want_h;
			frame_rect(&r, style);
			w = r.right - r.left; h = r.bottom - r.top;
			if (g_display_mode == 0 && !IsZoomed(g_window) && GetWindowRect(g_window, &at)) { x = at.left; y = at.top; }   /* a window already: it stays where it is */
			else { x = (screen_w - w) / 2; y = (screen_h - h) / 2; if (x < 0) x = 0; if (y < 0) y = 0; }
		}
		if (IsZoomed(g_window)) ShowWindow(g_window, SW_RESTORE);        /* (a maximized window is given its new size as a plain one) */
		SetWindowLongA(g_window, GWL_STYLE, (LONG)(style | WS_VISIBLE));
		SetWindowPos(g_window, mode == 2 ? HWND_TOPMOST : HWND_NOTOPMOST, x, y, w, h, SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
		g_display_mode = mode;
	}
	/* the picture for the window as it is now (also: the game's picture for another shape - Aspect Ratio) */
	done = picture_refit();
	h2n_log("       picture: settings changed while the game runs: %s, the picture %ux%u - the window's own size (%ldx%ld of it the game's), render scale %s: drawn at %ux%u%s%s%s\n",
		g_display_mode == 2 ? "full screen" : g_display_mode ? "borderless window over the screen" : "a window that can be resized",
		g_window_width, g_window_height, (long)(g_picture_rect.right - g_picture_rect.left), (long)(g_picture_rect.bottom - g_picture_rect.top), scale_name(), scaled(g_width, g_sx), scaled(g_height, g_sy),
		done & 1 ? "; the device was reset to the window's size" : "", done & 2 ? "; the surfaces are made again at the new scale" : "", mode_changed ? "; the window was changed" : "");
	if (g_display_mode == 1 && want_changed)
		h2n_log("       picture: Resolution (%dx%d) is for windowed and full screen; a borderless window is the desktop\n", want_w, want_h);
}
/* (s10w) once a frame, between two frames: has the window another size than the picture (maximized, dragged, restored)? */
static void picture_follow(void)
{
	int cw, ch;
	if (g_scale_lower)
	{	/* (s10z) the card had no room for the game's surfaces at this Render Scale: one step lower, and no higher again
		   in this run (each step that does not fit costs a frame) */
		g_scale_lower = 0;
		if (g_new_window && g_device && !g_lost && (g_sx > 1.0f || g_sy > 1.0f))
		{
			float was = g_sx > g_sy ? g_sx : g_sy;
			g_scale_most = was * 0.75f < 1.0f ? 1.0f : was * 0.75f;
			picture_refit();
			h2n_log("*** picture: the graphics card could not make the game's surfaces at Render Scale x%.2f (%ux%u; not enough graphics memory): at most x%.2f is used until the next start\n",
				was, scaled(g_width, was), scaled(g_height, was), g_scale_most);
		}
	}
	if (!g_new_window || !g_device || g_lost || !picture_client(&cw, &ch)) return;
	if (((unsigned)cw == g_window_width && (unsigned)ch == g_window_height) || (cw == g_refused_w && ch == g_refused_h)) return;
	if (picture_refit() & 1)
		h2n_log("       picture: the window is now %ux%u inside: the picture is drawn for that size (%ldx%ld of it the game's); the device was reset\n",
			g_window_width, g_window_height, (long)(g_picture_rect.right - g_picture_rect.left), (long)(g_picture_rect.bottom - g_picture_rect.top));
}


static void gx_present_now(const gx_surface *back, int tick)     /* (tick: the autotest's level tick as the frame was made) */
{
	static int began;
	static unsigned shots[16], shot_count, shot_every, shot_ticks;
	int shot_tick = -1;
	g_prof_tick = tick;
	static int shots_read;
	IDirect3DSurface9 *window_surface = NULL;
	target_entry *source;
	HRESULT hr;
	unsigned i;
	int shot, drawn = g_lazy_draw, soon = 0;

	if (!g_device) return;
	pump();
	mouse_capture();                  /* (s10v) the pointer held or let go, as the game takes the look or not */
	if (!shots_read)
	{
		const char *list = getenv("H2N_SHOT");
		shots_read = 1;
		shot_every = (unsigned)h2n_env_int("H2N_SHOT_EVERY", 0);
		shot_ticks = (unsigned)h2n_env_int("H2N_SHOT_TICKS", 0);
		while (list && *list && shot_count < 16) { shots[shot_count++] = (unsigned)strtoul(list, (char **)&list, 10); while (*list == ',' || *list == ' ') list++; }
	}
	if (g_texture_sweep_wanted) { g_texture_sweep_wanted = 0; texture_sweep(); }
	g_frame++;
	if (g_ww > 0) h2n_ww_frame();
	g_frame_stamp = g_target_stamp;      /* (s10g) surfaces used before now were used in an earlier frame */
	aa_frame();               /* anti-aliasing (taa): the next frame's sub-pixel offset */
	shot = 0;
	for (i = 0; i < shot_count; i++) { if (shots[i] == g_frame) shot = 1; if (shots[i] > g_frame && shots[i] <= g_frame + 3) soon = 1; }
	if (shot_every && g_frame % shot_every == 0) shot = 1;
	if (shot_every && (g_frame + 3) / shot_every != g_frame / shot_every) soon = 1;
	shot_tick = -1;
	if (shot_ticks)
	{
		/* (autotest) H2N_SHOT_TICKS=n: the first frame of every n-th tick of the autostarted level, named by the tick */
		static int last = -1;
		int t = tick;
		static int from = -2;
		if (from == -2) from = h2n_env_int("H2N_SHOT_FROM", 0);     /* (from this tick on only) */
		if (t < from) t = -1;
		if (t >= 0 && t != last && t % (int)shot_ticks == 0) { shot = 1; shot_tick = t; }
		if (t >= 0 && t % (int)shot_ticks >= (int)shot_ticks - 2) soon = 1;
		last = t;
	}
	if (g_lazy && g_shot_request)
	{
		/* a picture was asked for while frames are not being drawn: draw the next three (effects that build on the frame before need that) and save the third */
		if (!g_lazy_run) { g_lazy_run = 3; soon = 1; }
		else if (!--g_lazy_run) { shot = 1; g_shot_request = 0; }
		else soon = 1;
	}
	else { if (g_shot_request) shot = 1; g_shot_request = 0; }

	if (g_lost)
	{
		hr = IDirect3DDevice9_TestCooperativeLevel(g_device);
		if (hr == D3DERR_DEVICENOTRESET)
		{
			release_targets();
			for (i = 0; i < 2; i++) { if (g_read_surface[i]) IDirect3DSurface9_Release(g_read_surface[i]); g_read_surface[i] = NULL; }
			g_read_width = 0;
			vc_device_lost();
			if (SUCCEEDED(IDirect3DDevice9_Reset(g_device, &g_pp))) { g_lost = 0; began = 0; set_defaults(); h2n_log("       picture: the graphics device was lost and is back\n"); }
		}
		if (g_lost) { Sleep(10); return; }
	}
	if (!began) { IDirect3DDevice9_BeginScene(g_device); began = 1; }

	if (g_trace_now)       /* the frame that was described: every surface the game drew into, as it is at the end of the frame */
	{
		for (i = 0; i < TARGET_SLOTS; i++)
			if (g_targets[i].memory && g_targets[i].texture && !g_targets[i].depth)
			{
				char name[80];
				snprintf(name, sizeof(name), "h2classic_surface_%05u_%08x.bmp", g_frame, (unsigned)(size_t)g_targets[i].memory);
				save_surface(g_targets[i].surface, g_targets[i].real_width, g_targets[i].real_height, name);
			}
		text_pages_save();
		h2n_log("       picture: frame %u: the back buffer is the game's memory %p; %u draws\n", g_frame, back ? back->memory : NULL, g_draws);
		shot = 1;
	}
	text_glyphs_diag();   /* H2N_TEXTDIAG: recover on-screen glyphs from the font cache (hi-res text, milestone 1) */
	source = back ? target_find(back->memory) : NULL;
	if (back && back->memory && !presented(back->memory)) { for (i = 0; i < 4 && g_presented[i]; i++) { } g_presented[i < 4 ? i : 3] = back->memory; }
	if (g_scene_notes && g_scene_notes <= 4 && aa_mode() != AA_OFF) { static unsigned told; if (told < 4) { told++; note("anti-aliasing: frame %u shows the game's memory %p", g_frame, back ? back->memory : NULL); } }
	if (drawn && SUCCEEDED(IDirect3DDevice9_GetBackBuffer(g_device, 0, 0, D3DBACKBUFFER_TYPE_MONO, &window_surface)))
	{
		if (source && source->surface)
		{
			/* whole pixels where the window is a whole number of times the picture (or the same size); a smooth fit otherwise, as when the picture is drawn larger than the window */
			unsigned window_width = g_new_window ? (unsigned)(g_picture_rect.right - g_picture_rect.left) : g_window_width;
			unsigned window_height = g_new_window ? (unsigned)(g_picture_rect.bottom - g_picture_rect.top) : g_window_height;
			int whole = source->real_width <= window_width && source->real_height <= window_height && window_width % source->real_width == 0 && window_height % source->real_height == 0;
			IDirect3DSurface9 *from = source->surface;
			unsigned w = source->real_width, h = source->real_height, step = 0;
			/* drawn larger than the window (H2N_RENDER above H2N_SCALE): halved, four pixels into one, until one smooth step is left; that is what takes the stairs off edges */
			while (w >= window_width * 2 && h >= window_height * 2 && w >= 4 && h >= 4 && step < 4 && (w > window_width * 2 || h > window_height * 2))
			{
				if (!g_half_surface[step] || g_half_size[step] != ((w / 2) << 16 | (h / 2)))
				{
					if (g_half_surface[step]) { IDirect3DSurface9_Release(g_half_surface[step]); g_half_surface[step] = NULL; }
					if (FAILED(IDirect3DDevice9_CreateRenderTarget(g_device, w / 2, h / 2, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &g_half_surface[step], NULL))) { g_half_surface[step] = NULL; break; }
					g_half_size[step] = (w / 2) << 16 | (h / 2);
				}
				if (FAILED(IDirect3DDevice9_StretchRect(g_device, from, NULL, g_half_surface[step], NULL, D3DTEXF_LINEAR))) break;
				from = g_half_surface[step]; w /= 2; h /= 2; step++;
			}
			IDirect3DDevice9_StretchRect(g_device, from, NULL, window_surface, g_new_window ? &g_picture_rect : NULL, whole ? D3DTEXF_NONE : D3DTEXF_LINEAR);
			if (g_new_window)
			{	/* (s10w) black beside or above and below the game's picture: the back buffer is shown whole now */
				RECT bar[4] = { { 0, 0, g_picture_rect.left, (LONG)g_window_height }, { g_picture_rect.right, 0, (LONG)g_window_width, (LONG)g_window_height },
					{ 0, 0, (LONG)g_window_width, g_picture_rect.top }, { 0, g_picture_rect.bottom, (LONG)g_window_width, (LONG)g_window_height } };
				for (i = 0; i < 4; i++) if (bar[i].right > bar[i].left && bar[i].bottom > bar[i].top) IDirect3DDevice9_ColorFill(g_device, window_surface, &bar[i], 0);
			}
		}
		else IDirect3DDevice9_ColorFill(g_device, window_surface, NULL, 0);
		fps_overlay();                           /* (s9v: H2N_FPS; before a shot, so the shot has it too) */
		theatre_overlay();                       /* (a replay paused, slowed or hurried) */
		if (shot)
		{
			char name[64];
			if (shot_tick >= 0) snprintf(name, sizeof(name), "h2classic_tick_%05d.bmp", shot_tick);
			else snprintf(name, sizeof(name), "h2classic_frame_%05u.bmp", g_frame);
			save_surface(window_surface, g_window_width, g_window_height, name);
		}
		IDirect3DSurface9_Release(window_surface);
	}
	IDirect3DDevice9_EndScene(g_device);
	if (drawn) frame_limit_wait();               /* (s11a) Frame Limit */
	if (!g_rt) h2n_perf(8);                      /* (s9q: Direct3D 9's Present, timed; with the render thread: its wait, timed by gx_present) */
	if (g_new_window && drawn)
	{	/* (s10w) the picture is the window's size: shown pixel for pixel. Only while it is not - the frame in which the
		   window changed size, a window too small to draw for, a size the device refused - is the game's picture fitted to
		   the window as it is, its shape kept (s9w) */
		RECT client, to;
		LONG pw = g_picture_rect.right - g_picture_rect.left, ph = g_picture_rect.bottom - g_picture_rect.top, cw, ch;
		GetClientRect(g_window, &client);
		cw = client.right - client.left; ch = client.bottom - client.top;
		if (cw < 1 || ch < 1) cw = pw, ch = ph;
		if ((unsigned)cw == g_window_width && (unsigned)ch == g_window_height) hr = IDirect3DDevice9_Present(g_device, NULL, NULL, NULL, NULL);
		else {
		if (g_picture_stretched) picture_size(cw, ch, (int *)&pw, (int *)&ph);   /* (s11a) at the Aspect Ratio's shape, whatever the Resolution's */
		if ((LONGLONG)cw * ph > (LONGLONG)ch * pw) { to.top = 0; to.bottom = ch; to.left = (cw - (LONG)((LONGLONG)ch * pw / ph)) / 2; to.right = to.left + (LONG)((LONGLONG)ch * pw / ph); }
		else { to.left = 0; to.right = cw; to.top = (ch - (LONG)((LONGLONG)cw * ph / pw)) / 2; to.bottom = to.top + (LONG)((LONGLONG)cw * ph / pw); }
		hr = IDirect3DDevice9_Present(g_device, &g_picture_rect, &to, NULL, NULL);
		}
	}
	else hr = drawn ? IDirect3DDevice9_Present(g_device, NULL, NULL, NULL, NULL) : D3D_OK;
	if (!g_rt) h2n_perf(9);
	/* the next frame: is it one to describe (F11: the next two; H2N_GFXFRAME: that one), and, where only the frames that are saved are drawn, one to draw? */
	if (g_trace_now && g_trace_left) g_trace_left--;
	g_trace_now = (g_trace_frame && g_frame + 1 == g_trace_frame) || g_trace_left > 0;
	if (g_trace_now && g_trace_left) h2n_log("       picture: frame %u is described draw by draw\n", g_frame + 1);
	g_lazy_draw = !g_lazy || soon || g_trace_now;
	if (hr == D3DERR_DEVICELOST) { g_lost = 1; began = 0; h2n_log("       picture: the graphics device was lost (frame %u)\n", g_frame); return; }
	{	/* (s10u) settings changed in H2Classic Settings while the game runs are taken here, between two frames (main.c) */
		void __cdecl h2n_live_poll(void);
		h2n_live_poll();
		if (g_lost) { began = 0; return; }
		picture_follow();                 /* (s10w) the window has another size now: the picture is made that size */
		if (g_lost) { began = 0; return; }
	}
	shader_warm_step();                  /* shaders known from earlier runs, made ahead a few ms a frame */
	IDirect3DDevice9_BeginScene(g_device);
	began = 1;
}

/* ================================================================ the render thread (H2N_RENDERTHREAD=1) ====
 * The console's graphics chip works through the push buffer behind the processor, and the game is written for that: it
 * asks whether a resource is still in use (D3DResource_IsBusy) before it reuses its memory (its texture and geometry
 * caches), waits for it (BlockUntilNotBusy, a Lock without D3DLOCK_NOOVERWRITE), and the console's Direct3D keeps in each
 * resource's Lock field the push buffer's time of its last use. Here the gx_* calls are recorded in a ring on the game's
 * thread and carried out on a thread of their own, which owns the window and the Direct3D 9 device; xd3d.cpp stamps the
 * resources a draw uses with the draw's number, so the game's own waits keep the memory a recorded draw reads until it is
 * done. What a recorded draw points at that is the layer's (its vertex constants and program, its inline vertices, its
 * indices) is copied with it. The game's thread runs at most one frame ahead. */
#define RT_RING (64u << 20)
enum { RC_DATA = 1, RC_WRAP, RC_DRAW, RC_CLEAR, RC_PRESENT, RC_CHANGED, RC_FREE, RC_SQUEEZE, RC_VIS_BEGIN, RC_VIS_END, RC_SCENE_BEGIN, RC_SCENE_END, RC_GONE };
typedef struct rc_head { unsigned type, bytes, pad[2]; } rc_head;
typedef struct rc_draw { gx_state s; unsigned primitive, count, first; const unsigned short *indices; int hud, fp, copied; unsigned cserial, pserial; } rc_draw;
typedef struct rc_clear { gx_state s; unsigned flags, color, stencil; float z; int rect[4], has_rect; } rc_clear;
typedef struct rc_present { gx_surface back; int has_back, tick; } rc_present;
typedef struct rc_squeeze { const unsigned char *target; float pivot, k; } rc_squeeze;
typedef struct rc_vis { unsigned index; LONG gen; } rc_vis;
typedef struct rc_open { unsigned width, height; int result; HANDLE done; } rc_open;

static DWORD g_rt_tid;
static unsigned char *g_rt_ring;
static volatile LONG g_rt_put, g_rt_get, g_rt_free;      /* ring positions (bytes, counted on): published; carried out; reusable up to */
static unsigned g_rt_put_local;                           /* (the game's thread) written so far */
static volatile LONG g_rt_recorded, g_rt_executed;        /* commands */
static volatile LONG g_rt_frames_recorded, g_rt_frames_done;
static volatile LONG g_rt_sleeping, g_rt_main_waiting;
static HANDLE g_rt_wake, g_rt_progress;
static unsigned g_rt_program_serial;                      /* (the game's thread) the same for the vertex program */
static unsigned g_rt_constants_serial;                    /* (the game's thread) the number of the last copy of the constants */
static const void *g_rt_constants, *g_rt_program;        /* (the game's thread) the last copies, this frame */
static unsigned g_rt_constants_at, g_rt_program_at, g_rt_draw_at;   /* where they are in the ring; where the draw being recorded starts */
static int g_rt_in_draw;
static const unsigned char *g_rt_tr_base; static unsigned g_rt_tr_bytes;
static struct { volatile LONG gen_req, gen_done, pixels; } g_rt_vis[VISIBILITY_SLOTS];
static unsigned g_rt_vis_pending[1024]; static LONG g_rt_vis_pending_gen[1024]; static unsigned g_rt_vis_pending_n;
static double g_rt_wait_ms[3]; static unsigned g_rt_waits[3];     /* the game's thread waited: for room, for a frame, for a resource */

static int rt_recording(void) { return g_rt && GetCurrentThreadId() != g_rt_tid; }
static void rt_wake(void) { if (InterlockedCompareExchange(&g_rt_sleeping, 0, 1) == 1) SetEvent(g_rt_wake); }
static void rt_publish(void) { InterlockedExchange(&g_rt_put, (LONG)g_rt_put_local); rt_wake(); }
static void rt_commit(void) { InterlockedIncrement(&g_rt_recorded); rt_publish(); }

/* the game's thread waits for the render thread: kind 0 room in the ring, 1 a frame, 2 a command (a resource) */
static int rt_done_upto(LONG n) { return (LONG)(g_rt_executed - n) >= 0; }
static void rt_wait(int kind, LONG target)
{
	LARGE_INTEGER a, b, f;
	int done = 0;
	QueryPerformanceCounter(&a);
	rt_publish();
	while (!done)
	{
		InterlockedExchange(&g_rt_main_waiting, 1);
		if (kind == 1) done = (LONG)(g_rt_frames_done - target) >= 0;
		else if (kind == 2) done = rt_done_upto(target);
		else done = (unsigned)g_rt_get != (unsigned)target;       /* (room: anything carried out; the caller looks again) */
		if (!done) WaitForSingleObject(g_rt_progress, 20);
	}
	InterlockedExchange(&g_rt_main_waiting, 0);
	QueryPerformanceCounter(&b); QueryPerformanceFrequency(&f);
	g_rt_wait_ms[kind] += (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart; g_rt_waits[kind]++;
}
static void rt_room(unsigned bytes)
{
	while ((unsigned)(g_rt_put_local + bytes - (unsigned)g_rt_free) > RT_RING)
	{
		if ((unsigned)g_rt_get == g_rt_put_local)
		{
			/* everything recorded is done: the ring is free but for what the draw being recorded, and the copies the
			   next draws may still point at, are in */
			unsigned oldest = g_rt_put_local, at[3] = { g_rt_constants ? g_rt_constants_at : g_rt_put_local, g_rt_program ? g_rt_program_at : g_rt_put_local, g_rt_in_draw ? g_rt_draw_at : g_rt_put_local };
			int i;
			for (i = 0; i < 3; i++) if (g_rt_put_local - at[i] > g_rt_put_local - oldest) oldest = at[i];
			if ((unsigned)(g_rt_put_local + bytes - oldest) > RT_RING) { g_rt_constants = g_rt_program = NULL; oldest = g_rt_in_draw ? g_rt_draw_at : g_rt_put_local; }
			InterlockedExchange(&g_rt_free, (LONG)oldest);
			if ((unsigned)(g_rt_put_local + bytes - oldest) > RT_RING) { h2n_log("*** render thread: a draw's copies are larger than the ring\n"); ExitProcess(4); }
			continue;
		}
		rt_wait(0, (LONG)g_rt_get);
	}
}
static void *rt_alloc(unsigned type, unsigned payload, unsigned *at)
{
	unsigned bytes = (payload + (unsigned)sizeof(rc_head) + 15u) & ~15u, pos = g_rt_put_local % RT_RING;
	rc_head *h;
	if (pos + bytes > RT_RING)
	{
		rt_room(RT_RING - pos);
		h = (rc_head *)(g_rt_ring + pos); h->type = RC_WRAP; h->bytes = RT_RING - pos;
		g_rt_put_local += RT_RING - pos; pos = 0;
	}
	rt_room(bytes);
	if (at) *at = g_rt_put_local;
	h = (rc_head *)(g_rt_ring + pos); h->type = type; h->bytes = bytes;
	g_rt_put_local += bytes;
	return h + 1;
}
static const void *rt_copy(const void *from, unsigned bytes, unsigned *at)
{
	void *to = rt_alloc(RC_DATA, bytes, at);
	memcpy(to, from, bytes);
	return to;
}
/* a recorded state's pointers to the layer's own memory: the vertex constants and program, copied when they changed */
static void rt_state_copies(const gx_state *s, const void **constants, const void **program)
{
	*constants = NULL; *program = NULL;
	if (s->constants)
	{
		if (!g_rt_constants || memcmp(g_rt_constants, s->constants, 192 * 16)) { g_rt_constants = rt_copy(s->constants, 192 * 16, &g_rt_constants_at); if (!++g_rt_constants_serial) g_rt_constants_serial = 1; }
		*constants = g_rt_constants;
	}
	if (s->program)
	{
		if (!g_rt_program || memcmp(g_rt_program, s->program, 136 * 16)) { g_rt_program = rt_copy(s->program, 136 * 16, &g_rt_program_at); if (!++g_rt_program_serial) g_rt_program_serial = 1; }
		*program = g_rt_program;
	}
}

/* ---- the calls, recorded (the game's thread) or carried out (no render thread, or on it) ---- */
void __cdecl gx_transient(const void *base, unsigned bytes) { g_rt_tr_base = (const unsigned char *)base; g_rt_tr_bytes = bytes; }
void gx_draw(const gx_state *s, unsigned primitive, unsigned count, const unsigned short *indices, unsigned first)
{
	const void *constants, *program;
	const unsigned short *copied = NULL;
	const unsigned char *vertices = NULL;
	rc_draw *d;
	unsigned i;
	if (!rt_recording()) { gx_draw_now(s, primitive, count, indices, first); return; }
	g_rt_in_draw = 1; g_rt_draw_at = g_rt_put_local;
	rt_state_copies(s, &constants, &program);
	if (indices && count) copied = (const unsigned short *)rt_copy(indices, count * 2, NULL);
	if (g_rt_tr_base && g_rt_tr_bytes) vertices = (const unsigned char *)rt_copy(g_rt_tr_base, g_rt_tr_bytes, NULL);
	d = (rc_draw *)rt_alloc(RC_DRAW, sizeof(rc_draw), NULL);
	memcpy(&d->s, s, sizeof(gx_state));
	d->s.constants = (const float (*)[4])constants; d->s.program = (const unsigned (*)[4])program;
	if (vertices)
		for (i = 0; i < 16; i++)
			if (d->s.attribute[i].data >= g_rt_tr_base && d->s.attribute[i].data < g_rt_tr_base + g_rt_tr_bytes)
				d->s.attribute[i].data = vertices + (d->s.attribute[i].data - g_rt_tr_base);
	d->primitive = primitive; d->count = count; d->first = first; d->indices = indices ? copied : NULL;
	d->hud = h2n_hud_drawing(); d->fp = *(volatile const unsigned char *)H2N_VA(0x485a76, 0x492296); d->copied = vertices != NULL;
	d->cserial = constants ? g_rt_constants_serial : 0;
	d->pserial = program ? g_rt_program_serial : 0;
	g_rt_in_draw = 0;
	rt_commit();
}
void gx_clear(const gx_state *s, unsigned flags, unsigned color, float z, unsigned stencil, const int *rectangle)
{
	const void *constants, *program;
	rc_clear *c;
	if (!rt_recording()) { gx_clear_now(s, flags, color, z, stencil, rectangle); return; }
	g_rt_in_draw = 1; g_rt_draw_at = g_rt_put_local;
	rt_state_copies(s, &constants, &program);
	c = (rc_clear *)rt_alloc(RC_CLEAR, sizeof(rc_clear), NULL);
	memcpy(&c->s, s, sizeof(gx_state));
	c->s.constants = (const float (*)[4])constants; c->s.program = (const unsigned (*)[4])program;
	c->flags = flags; c->color = color; c->z = z; c->stencil = stencil;
	c->has_rect = rectangle != NULL;
	if (rectangle) memcpy(c->rect, rectangle, sizeof(c->rect));
	g_rt_in_draw = 0;
	rt_commit();
}
void gx_present(const gx_surface *back)
{
	rc_present *p;
	LONG frame;
	if (!rt_recording()) { gx_present_now(back, h2n_autotest_tick()); return; }
	p = (rc_present *)rt_alloc(RC_PRESENT, sizeof(rc_present), NULL);
	memset(p, 0, sizeof(*p));
	if (back) p->back = *back;
	p->has_back = back != NULL; p->tick = h2n_autotest_tick();
	g_rt_constants = g_rt_program = NULL;          /* (the ring is let go a frame at a time: the next frame's draws copy their own) */
	frame = InterlockedIncrement(&g_rt_frames_recorded);
	rt_commit();
	h2n_perf(8);
	if ((LONG)(g_rt_frames_done - (frame - 1)) < 0) rt_wait(1, frame - 1);    /* one frame ahead at most */
	h2n_perf(9);
}
void gx_memory_changed(const unsigned char *memory)
{
	if (!rt_recording()) { gx_memory_changed_now(memory); return; }
	*(const unsigned char **)rt_alloc(RC_CHANGED, sizeof(memory), NULL) = memory;
	rt_commit();
}
void gx_memory_gone(const unsigned char *memory)
{
	if (!rt_recording()) { gx_memory_gone_now(memory); return; }
	*(const unsigned char **)rt_alloc(RC_GONE, sizeof(memory), NULL) = memory;
	rt_commit();
}
void __cdecl h2n_contig_free(void *address);
void __cdecl gx_memory_free(void *memory)
{
	if (!rt_recording()) { gx_memory_gone_now((const unsigned char *)memory); h2n_contig_free(memory); return; }
	*(void **)rt_alloc(RC_FREE, sizeof(memory), NULL) = memory;
	rt_commit();
}
void __cdecl gx_squeeze(const unsigned char *target, float pivot, float k)
{
	rc_squeeze *q;
	if (!rt_recording()) { gx_squeeze_now(target, pivot, k); return; }
	q = (rc_squeeze *)rt_alloc(RC_SQUEEZE, sizeof(rc_squeeze), NULL);
	q->target = target; q->pivot = pivot; q->k = k;
	rt_commit();
}
static void rt_scene(int begin)
{
	if (begin) aa_scene_capture((aa_capture *)rt_alloc(RC_SCENE_BEGIN, sizeof(aa_capture), NULL));
	else rt_alloc(RC_SCENE_END, 0, NULL);
	rt_commit();
}
void gx_visibility_begin(void)
{
	if (!rt_recording()) { gx_visibility_begin_now(); return; }
	rt_alloc(RC_VIS_BEGIN, 0, NULL);
	rt_commit();
}
void gx_visibility_end(unsigned index)
{
	rc_vis *v;
	if (!rt_recording()) { gx_visibility_end_now(index); return; }
	v = (rc_vis *)rt_alloc(RC_VIS_END, sizeof(rc_vis), NULL);
	v->index = index; v->gen = index < VISIBILITY_SLOTS ? InterlockedIncrement(&g_rt_vis[index].gen_req) : 0;
	rt_commit();
}
int gx_visibility_result(unsigned index, unsigned *pixels)
{
	LONG want;
	if (!rt_recording()) return gx_visibility_result_now(index, pixels);
	*pixels = 0;
	if (index >= VISIBILITY_SLOTS || !(want = g_rt_vis[index].gen_req)) return -1;
	if (g_rt_vis[index].gen_done != want) return 0;                 /* (the render thread has not got that far, or the card) */
	*pixels = (unsigned)g_rt_vis[index].pixels;
	return 1;
}
/* the resources' stamps (xd3d.cpp) */
unsigned __cdecl gx_rt_stamp(void) { return rt_recording() ? (unsigned)g_rt_recorded + 1u : 0u; }
int __cdecl gx_rt_busy(unsigned stamp)
{
	if (!g_rt || !stamp || (LONG)(stamp - (unsigned)g_rt_recorded) > 0) return 0;      /* (not one of ours) */
	return !rt_done_upto((LONG)stamp);
}
void __cdecl h2n_swap_enter(void); void __cdecl h2n_swap_leave(void);
void __cdecl gx_rt_wait(unsigned stamp) { if (rt_recording() && gx_rt_busy(stamp)) { h2n_swap_enter(); rt_wait(2, (LONG)stamp); h2n_swap_leave(); } }
int __cdecl gx_rt_device_busy(void) { return g_rt && g_rt_executed != g_rt_recorded; }

/* ---- the render thread ---- */
static void rt_poll_visibility(void)
{
	unsigned i, kept = 0, px;
	for (i = 0; i < g_rt_vis_pending_n; i++)
	{
		unsigned index = g_rt_vis_pending[i];
		int r = gx_visibility_result_now(index, &px);
		if (r == 0) { g_rt_vis_pending[kept] = index; g_rt_vis_pending_gen[kept] = g_rt_vis_pending_gen[i]; kept++; continue; }
		InterlockedExchange(&g_rt_vis[index].pixels, r > 0 ? (LONG)px : 0);
		InterlockedExchange(&g_rt_vis[index].gen_done, g_rt_vis_pending_gen[i]);
	}
	g_rt_vis_pending_n = kept;
}
static void rt_execute(const rc_head *h)
{
	const void *p = h + 1;
	switch (h->type)
	{
	case RC_DRAW:
	{
		const rc_draw *d = (const rc_draw *)p;
		g_rt_cur_hud = d->hud; g_rt_cur_fp = d->fp; g_rt_cur_copied = d->copied; g_rt_cur_cserial = d->cserial; g_rt_cur_pserial = d->pserial;
		gx_draw_now(&d->s, d->primitive, d->count, d->indices, d->first);
		g_rt_cur_cserial = 0; g_rt_cur_pserial = 0;
		break;
	}
	case RC_CLEAR:
	{
		const rc_clear *c = (const rc_clear *)p;
		gx_clear_now(&c->s, c->flags, c->color, c->z, c->stencil, c->has_rect ? c->rect : NULL);
		break;
	}
	case RC_PRESENT:
	{
		const rc_present *r = (const rc_present *)p;
		gx_present_now(r->has_back ? &r->back : NULL, r->tick);
		rt_poll_visibility();
		break;
	}
	case RC_CHANGED: gx_memory_changed_now(*(const unsigned char * const *)p); break;
	case RC_GONE: gx_memory_gone_now(*(const unsigned char * const *)p); break;
	case RC_FREE: gx_memory_gone_now(*(const unsigned char * const *)p); h2n_contig_free(*(void * const *)p); break;
	case RC_SQUEEZE: { const rc_squeeze *q = (const rc_squeeze *)p; gx_squeeze_now(q->target, q->pivot, q->k); break; }
	case RC_VIS_BEGIN: gx_visibility_begin_now(); break;
	case RC_VIS_END:
	{
		const rc_vis *v = (const rc_vis *)p;
		gx_visibility_end_now(v->index);
		if (v->index < VISIBILITY_SLOTS)
		{
			unsigned i;
			for (i = 0; i < g_rt_vis_pending_n && g_rt_vis_pending[i] != v->index; i++) { }
			if (i == g_rt_vis_pending_n && g_rt_vis_pending_n < 1024) g_rt_vis_pending_n++;
			if (i < 1024) { g_rt_vis_pending[i] = v->index; g_rt_vis_pending_gen[i] = v->gen; }
		}
		break;
	}
	case RC_SCENE_BEGIN: gx_scene_begin_now((const aa_capture *)p); break;
	case RC_SCENE_END: gx_scene_end_now(); break;
	}
}
static DWORD WINAPI rt_main(void *argument)
{
	rc_open *o = (rc_open *)argument;
	o->result = gx_open_now(o->width, o->height);
	SetEvent(o->done);
	if (!o->result) return 0;
	for (;;)
	{
		unsigned get = (unsigned)g_rt_get, spins;
		const rc_head *h;
		if (get == (unsigned)g_rt_put)
		{
			for (spins = 0; spins < 4000 && get == (unsigned)g_rt_put; spins++) YieldProcessor();
			if (get == (unsigned)g_rt_put)
			{
				InterlockedExchange(&g_rt_sleeping, 1);
				if (get == (unsigned)g_rt_put) MsgWaitForMultipleObjects(1, &g_rt_wake, FALSE, 50, QS_ALLINPUT);
				InterlockedExchange(&g_rt_sleeping, 0);
				pump();                                  /* (the window is this thread's) */
			}
			continue;
		}
		h = (const rc_head *)(g_rt_ring + get % RT_RING);
		rt_execute(h);
		InterlockedExchange(&g_rt_get, (LONG)(get + h->bytes));
		if (h->type > RC_WRAP)
		{
			InterlockedIncrement(&g_rt_executed);
			if (h->type == RC_PRESENT) { InterlockedExchange(&g_rt_free, (LONG)(get + h->bytes)); InterlockedIncrement(&g_rt_frames_done); }
		}
		if (g_rt_main_waiting) SetEvent(g_rt_progress);
	}
}
/* ---- (test builds) H2N_PROFILE=<file>: where the game's thread and the render thread spend their time. A thread of its
 * own stops each of them about 1,000 times a second, notes the instruction it was at and lets it go on; the file gets
 * (thread, address) pairs of 32-bit words, thread 0 the game's, 1 the render thread. scripts/profile.py turns them into
 * functions and lines (the build's PDB). Only from level tick H2N_PROFILE_TICK on (the autotest's ticks; 0: always).
 * Off by default; nothing else changes. */
static HANDLE g_prof_threads[2];
static DWORD WINAPI prof_main(LPVOID arg)
{
	typedef DWORD (WINAPI *suspend_t)(HANDLE);
	typedef BOOL (WINAPI *context_t)(HANDLE, LPCONTEXT);
	typedef VOID (WINAPI *sleep_t)(DWORD);
	HMODULE kernel = GetModuleHandleA("kernel32.dll");
	suspend_t suspend = (suspend_t)GetProcAddress(kernel, "SuspendThread"), resume = (suspend_t)GetProcAddress(kernel, "ResumeThread");
	context_t context = (context_t)GetProcAddress(kernel, "GetThreadContext");
	sleep_t sleep = (sleep_t)GetProcAddress(kernel, "Sleep");
	typedef UINT (WINAPI *period_t)(UINT);
	HMODULE winmm = LoadLibraryA("winmm.dll");
	period_t period = winmm ? (period_t)GetProcAddress(winmm, "timeBeginPeriod") : NULL;
	FILE *f = (FILE *)arg;
	static unsigned buf[8192];
	unsigned n = 0;
	int from = h2n_env_int("H2N_PROFILE_TICK", 0);
	if (period) period(1);
	for (;;)
	{
		int t;
		sleep(1);
		if (from > 0 && g_prof_tick < from) continue;
		for (t = 0; t < 2; t++)
		{
			CONTEXT c;
			if (!g_prof_threads[t] || suspend(g_prof_threads[t]) == (DWORD)-1) continue;
			memset(&c, 0, sizeof(c));
			c.ContextFlags = CONTEXT_CONTROL;
			if (context(g_prof_threads[t], &c)) { buf[n++] = (unsigned)t; buf[n++] = (unsigned)c.Eip; }
			resume(g_prof_threads[t]);
		}
		if (n >= 8190) { fwrite(buf, 4, n, f); fflush(f); n = 0; }
	}
	return 0;
}
static void prof_start(HANDLE render_thread)
{
	typedef HANDLE (WINAPI *create_thread)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD);
	const char *name = getenv("H2N_PROFILE");
	create_thread create = (create_thread)GetProcAddress(GetModuleHandleA("kernel32.dll"), "CreateThread");
	FILE *f;
	HANDLE me = NULL, sampler;
	if (!name || !*name || !create) return;
	if (!(f = h2n_real_fopen(name, "wb"))) { h2n_log("       profile: %s could not be written\n", name); return; }
	DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &me, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
	g_prof_threads[0] = me; g_prof_threads[1] = render_thread;
	sampler = create(NULL, 0, prof_main, f, 0, NULL);
	if (sampler) SetThreadPriority(sampler, THREAD_PRIORITY_TIME_CRITICAL);
	h2n_log("       profile: the game's thread%s sampled about 1,000 times a second into %s (H2N_PROFILE)\n", render_thread ? " and the render thread" : "", name);
}
int gx_open(unsigned width, unsigned height)
{
	typedef HANDLE (WINAPI *create_thread)(LPSECURITY_ATTRIBUTES, SIZE_T, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD);
	typedef LPVOID (WINAPI *virtual_alloc)(LPVOID, SIZE_T, DWORD, DWORD);
	typedef BOOL (WINAPI *virtual_free)(LPVOID, SIZE_T, DWORD);
	HMODULE kernel = GetModuleHandleA("kernel32.dll");           /* (the layer has a CreateThread and a VirtualAlloc of its own, for the game's) */
	create_thread create = (create_thread)GetProcAddress(kernel, "CreateThread");
	virtual_alloc reserve = (virtual_alloc)GetProcAddress(kernel, "VirtualAlloc");
	virtual_free release = (virtual_free)GetProcAddress(kernel, "VirtualFree");
	rc_open o;
	HANDLE thread;
	if (g_device || g_rt) return 1;
	if (!h2n_env_int("H2N_RENDERTHREAD", 0) || !create || !reserve || !release || !(g_rt_ring = (unsigned char *)reserve(NULL, RT_RING, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)))
	{
		int r = gx_open_now(width, height);
		if (r) prof_start(NULL);
		return r;
	}
	g_rt_wake = CreateEventA(NULL, FALSE, FALSE, NULL);
	g_rt_progress = CreateEventA(NULL, FALSE, FALSE, NULL);
	o.width = width; o.height = height; o.result = 0; o.done = CreateEventA(NULL, TRUE, FALSE, NULL);
	thread = create(NULL, 16u << 20, rt_main, &o, STACK_SIZE_PARAM_IS_A_RESERVATION, &g_rt_tid);
	if (!thread) { release(g_rt_ring, 0, MEM_RELEASE); g_rt_ring = NULL; return gx_open_now(width, height); }
	WaitForSingleObject(o.done, INFINITE);
	CloseHandle(o.done);
	if (!o.result) return 0;
	SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
	g_rt = 1;
	h2n_log("       picture: drawn on a thread of its own (H2N_RENDERTHREAD): the game's thread records, at most a frame ahead\n");
	prof_start(thread);
	return 1;
}
