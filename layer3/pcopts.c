/* ---- (s11a) PC Options: the game's own menus edit h2classic\settings.ini ----
 * The settings screen (Settings, under the main menu) has a third item, PC Options. It opens the game's variant
 * category screen (screen 0xdd: rows of a name and a value) and, for a row, the variant parameter screen (0xdf: a
 * title, a description and the values to pick from). Those two screens are the game's own code and layouts. The
 * decompilation is not changed for it: at start (h2n_pc_install, before the game's entry function) this file puts its
 * own methods into the four classes' vtables (the settings list, the category list, the parameter list and the
 * parameter screen), each calling the game's own method unless the screen is showing PC Options, points the lists'
 * item handlers at its own, and makes the settings list's record pool three long instead of two (one byte of its
 * constructor). A value picked is written to settings.ini as H2Classic Settings writes it, and the running game takes
 * it as it takes a change saved by H2Classic Settings (main.c, h2n_live_poll): the named event is set, and between two
 * frames the file is read again. What only a start can take (Game Version, the intro, the attract video, a change to or
 * from DLSS) is saved for the next start, and its description says so.
 *
 * The texts are the game's: 16-bit characters (word), at most 0x100 with the terminating zero. ---- */
#include "h2n.h"
#include <math.h>
#include <ctype.h>

typedef unsigned short wchar16;

/* ---- settings.ini: its lines in order, known keys replaced in place, new ones added at the end ---- */
#define INI_LINES 256
#define INI_WIDTH 300
static char g_ini[INI_LINES][INI_WIDTH];
static int g_ini_count;
static const char *const k_ini = ".\\h2classic\\settings.ini";

static void ini_load(void)
{
	FILE *f = h2n_real_fopen(k_ini, "r");
	g_ini_count = 0;
	if (!f) return;
	while (g_ini_count < INI_LINES && fgets(g_ini[g_ini_count], INI_WIDTH, f))
	{
		char *end = g_ini[g_ini_count] + strlen(g_ini[g_ini_count]);
		while (end > g_ini[g_ini_count] && (end[-1] == '\n' || end[-1] == '\r')) *--end = 0;
		g_ini_count++;
	}
	fclose(f);
}
/* the line of the key, or -1 */
static int ini_find(const char *key)
{
	size_t n = strlen(key);
	for (int i = 0; i < g_ini_count; i++)
	{
		const char *s = g_ini[i];
		while (*s == ' ' || *s == '\t') s++;
		if (!_strnicmp(s, key, n))
		{
			const char *t = s + n;
			while (*t == ' ' || *t == '\t') t++;
			if (*t == '=') return i;
		}
	}
	return -1;
}
static const char *ini_get(const char *key, const char *otherwise)
{
	static char value[INI_WIDTH];
	int i = ini_find(key);
	const char *s;
	char *end;
	if (i < 0) return otherwise;
	s = strchr(g_ini[i], '=') + 1;
	while (*s == ' ' || *s == '\t') s++;
	snprintf(value, sizeof(value), "%s", s);
	for (end = value + strlen(value); end > value && (end[-1] == ' ' || end[-1] == '\t'); ) *--end = 0;
	return value;
}
static void ini_set(const char *key, const char *value)
{
	int i = ini_find(key);
	if (i < 0)
	{
		if (g_ini_count >= INI_LINES) return;
		i = g_ini_count++;
	}
	snprintf(g_ini[i], INI_WIDTH, "%s=%s", key, value);
}
static void ini_remove(const char *key)
{
	int i = ini_find(key);
	if (i < 0) return;
	memmove(g_ini[i], g_ini[i + 1], (size_t)(g_ini_count - i - 1) * INI_WIDTH);
	g_ini_count--;
}
static int ini_save(void)
{
	FILE *f;
	{	/* the system's own (xapi.c's CreateDirectoryA is the game's, with its drive letters) */
		BOOL (WINAPI *make)(const char *, void *) = (void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "CreateDirectoryA");
		if (make) make(".\\h2classic", NULL);
	}
	if (!(f = h2n_real_fopen(k_ini, "w"))) { h2n_log("PC Options: %s could not be written\n", k_ini); return 0; }
	for (int i = 0; i < g_ini_count; i++) { fputs(g_ini[i], f); fputc('\n', f); }
	fclose(f);
	return 1;
}
/* the game reads the file again between two frames (main.c, h2n_live_poll), as when H2Classic Settings saved it */
static void ini_signal(void)
{
	HANDLE e = OpenEventA(EVENT_MODIFY_STATE, FALSE, "H2Classic_settings_changed");
	if (!e) return;
	SetEvent(e);
	CloseHandle(e);
}

/* ---- (s11a) Resolution: every size the monitor has a mode for (32-bit colour, 640x480 and up), smallest first. In a
   window it is the window's inside; in full screen the display is switched to it (gfx9.c display_set); borderless is
   always the desktop. The desktop's own size is always in the list. ---- */
#define SIZES_MOST 96
static int g_sizes[SIZES_MOST][2], g_size_count;
static void size_add(int w, int h)
{
	int i, k;
	if (w < 640 || h < 480) return;
	for (i = 0; i < g_size_count; i++) if (g_sizes[i][0] == w && g_sizes[i][1] == h) return;
	if (g_size_count >= SIZES_MOST) return;
	for (i = 0; i < g_size_count && (g_sizes[i][0] < w || (g_sizes[i][0] == w && g_sizes[i][1] < h)); i++) ;
	for (k = g_size_count; k > i; k--) { g_sizes[k][0] = g_sizes[k - 1][0]; g_sizes[k][1] = g_sizes[k - 1][1]; }
	g_sizes[i][0] = w; g_sizes[i][1] = h; g_size_count++;
}
static void make_sizes(void)
{
	DEVMODEA dm;
	int n;
	g_size_count = 0;
	for (n = 0; ; n++)
	{
		memset(&dm, 0, sizeof(dm)); dm.dmSize = sizeof(dm);
		if (!EnumDisplaySettingsA(NULL, n, &dm)) break;
		if (dm.dmBitsPerPel >= 32) size_add((int)dm.dmPelsWidth, (int)dm.dmPelsHeight);
	}
	memset(&dm, 0, sizeof(dm)); dm.dmSize = sizeof(dm);
	if (EnumDisplaySettingsA(NULL, ENUM_REGISTRY_SETTINGS, &dm)) size_add((int)dm.dmPelsWidth, (int)dm.dmPelsHeight);   /* (the desktop's) */
	if (!g_size_count) size_add(GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
	if (!g_size_count) { g_sizes[0][0] = 1280; g_sizes[0][1] = 720; g_size_count = 1; }
}
static int desktop_size(void)                       /* the list's entry for the desktop's own size */
{
	DEVMODEA dm;
	int i;
	memset(&dm, 0, sizeof(dm)); dm.dmSize = sizeof(dm);
	if (EnumDisplaySettingsA(NULL, ENUM_REGISTRY_SETTINGS, &dm))
		for (i = 0; i < g_size_count; i++) if (g_sizes[i][0] == (int)dm.dmPelsWidth && g_sizes[i][1] == (int)dm.dmPelsHeight) return i;
	return g_size_count - 1;
}

/* ---- the field of view (s11a) ----
 * Halo 2 keeps the view's height and widens it with the picture: across, a single player sees 62 degrees at 4:3 and 78
 * at 16:9 (the published figures, rounded; about 48.7 degrees high). FOV_HIGH is that height; across at any shape
 * is the shape times its tangent. The slider (Default, then 60 to 120 degrees across, in fives) widens the game's own
 * view by the ratio of the two tangents, so a scope's zoom and a split screen's share keep their proportion. */
#define FOV_HIGH 0.85081f                   /* 2 atan(tan(38.85 degrees) x 9/16), in radians: 62 at 4:3, 78 at 16:9 once rounded */
#define FOV_LEAST 60
#define FOV_MOST 120
#define FOV_STEP 5
#define FOV_STEPS ((FOV_MOST - FOV_LEAST) / FOV_STEP + 1)
float __cdecl h2n_ws_factor(void);          /* xapi.c */
int h2n_env_int(const char *name, int otherwise);   /* main.c */
static float fov_picture_shape(void) { return 4.0f / 3.0f * (h2n_env_int("H2N_WIDE", 0) ? h2n_ws_factor() : 1.0f); }
static float fov_default_degrees(void) { return 2.0f * atanf(tanf(FOV_HIGH * 0.5f) * fov_picture_shape()) * 57.29578f; }

/* ---- the options ---- */
enum
{
	OPT_DISPLAY, OPT_SIZE, OPT_SCALE, OPT_ASPECT, OPT_FOV, OPT_BARS, OPT_ZOOM, OPT_SUBS, OPT_VSYNC, OPT_LIMIT, OPT_AA, OPT_ANISO, OPT_SHADOW, OPT_DRAW, OPT_LODS, OPT_STREAM, OPT_HUD, OPT_ICONS, OPT_FPS, OPT_FILMS, OPT_TIMELINE, OPT_INTRO,
	OPT_VERSION,
	OPT_COUNT                               /* twenty-two: the variant category screen's list shows twelve rows and scrolls */
};
#define SCALE_MOST 20
static const char *const k_names[OPT_COUNT] = {
	"Display Mode", "Resolution", "Render Resolution", "Aspect Ratio", "Field of View", "Cinematic Bars", "Cutscene Zoom", "Subtitle Size", "VSync", "Frame Limit", "Anti-Aliasing",
	"Anisotropic Filtering", "Shadow Map Size", "Draw Distance", "Increased LODs", "Texture Streaming", "Hi-Res HUD", "Button Icons", "FPS Counter", "Recent Films", "Theatre Timeline", "Skip Intro", "Game Version" };
static const char *const k_icons[3] = { "auto", "xbox", "playstation" }, *const k_icons_names[3] = { "Automatic", "Xbox", "PlayStation" };
static const char *const k_display[3] = { "fullscreen", "borderless", "windowed" }, *const k_display_names[3] = { "Full Screen", "Borderless", "Windowed" };
static const char *const k_aspect[4] = { "4:3", "16:9", "21:9", "32:9" };
/* (s11a) Anti-Aliasing: DLSS and the quality levels are not offered here (settings.ini keeps what H2Classic Settings wrote) */
static const char *const k_aa[4] = { "off", "fxaa", "smaa", "taa" }, *const k_aa_names[4] = { "Off", "FXAA", "SMAA", "TAA" };
/* (s11a) Render Resolution: render_resolution= (gfx9.c wanted_scale): the picture's height, its width from its shape */
static const char *const k_res[5] = { "xbox", "720p", "1080p", "1440p", "2160p" }, *const k_res_names[5] = { "Xbox (480p)", "720p", "1080p", "1440p", "2160p (4K)" };
static const int k_res_lines[5] = { 480, 720, 1080, 1440, 2160 };
/* the one of them nearest a height */
static int res_nearest(double lines) { int i = 0; while (i < 4 && lines >= (k_res_lines[i] + k_res_lines[i + 1]) / 2.0) i++; return i; }
/* the picture's height on this screen (borderless, at the Aspect Ratio) */
static double screen_lines(void)
{
	int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
	const char *a = ini_get("widescreen", "16:9");
	double shape = !strcmp(a, "4:3") || !strcmp(a, "0") ? 4.0 / 3.0 : !strcmp(a, "21:9") ? 64.0 / 27.0 : !strcmp(a, "32:9") ? 32.0 / 9.0 : 16.0 / 9.0;
	if (w <= 0 || h <= 0) return 480.0;
	return (double)w / h > shape ? (double)h : w / shape;
}
/* (s11a) Shadow Map Size: shadow_map_size= (the size a light's 512x512 shadow map is made at; 2048 when not set) */
static const int k_shadow[4] = { 512, 1024, 2048, 4096 };
/* (s11a) Frame Limit: frame_limit= (0 = uncapped, the default), and Unlock Performance with it (it has no row of its own):
   30 is unlock_performance=0 (the game's own pacing), the others unlock_performance=1 */
static const int k_limit[5] = { 30, 60, 90, 120, 0 };
static const char *const k_off_on[2] = { "Off", "On" };
static const char *const k_version[2] = { "1.0", "1.5" };
static const int k_subs[6] = { 75, 100, 125, 150, 175, 200 };   /* (s11a) Subtitle Size: subtitle_size= (percent) */
static const char *const k_zoom_names[4] = { "Off", "A Little", "More", "Fill the Bars" };
static const char *const k_stream_names[2] = { "Console", "Instant" };   /* (s11a) Texture Streaming: texture_streaming= */
static const int k_aniso[5] = { 0, 2, 4, 8, 16 };          /* (s11a) Anisotropic Filtering: anisotropic_filtering= */
static const int k_draw[4] = { 100, 150, 200, 300 };       /* (s11a) Draw Distance: draw_distance= (percent) */
/* Draw Distance and Increased LODs not yet chosen: as Unlock Performance had them (300% and on with it, the game's without) */
static int unlock_now(void) { return atoi(ini_get("unlock_performance", "1")) ? 1 : 0; }

static int pick_of(const char *value, const char *const *list, int count, int otherwise)
{
	for (int i = 0; i < count; i++) if (!_stricmp(value, list[i])) return i;
	return otherwise;
}
static int aa_now(void) { return pick_of(ini_get("anti_aliasing", "off"), k_aa, 4, 0); }   /* (dlss reads as Off) */

/* (s11a) the rows the lists show: every option but Resolution while the Display Mode is Borderless (that is always the
   desktop's). A list's records hold option + 1 (g_record_map, when it is built), so a list keeps its rows as they were
   when it was made */
static int g_rows[OPT_COUNT], g_row_count;
static const int *g_record_map;
static int h2n_pc_count(void)
{
	int borderless;
	ini_load();
	borderless = pick_of(ini_get("display_mode", "borderless"), k_display, 3, 1) == 1;
	g_row_count = 0;
	for (int o = 0; o < OPT_COUNT; o++) if (!(o == OPT_SIZE && borderless)) g_rows[g_row_count++] = o;
	return g_row_count;
}

/* how many values the option has */
static int h2n_pc_value_count(int option)
{
	switch (option)
	{
	case OPT_DISPLAY: return 3;
	case OPT_SIZE: make_sizes(); return g_size_count;
	case OPT_SCALE: return 5;
	case OPT_SHADOW: return 4;
	case OPT_LIMIT: return 5;
	case OPT_ASPECT: return 4;
	case OPT_AA: return 4;
	case OPT_VERSION: return 2;
	case OPT_ZOOM: return 4;
	case OPT_SUBS: return 6;
	case OPT_ICONS: return 3;
	case OPT_FOV: return 1 + FOV_STEPS;
	case OPT_ANISO: return 5;
	case OPT_DRAW: return 4;
	case OPT_BARS: case OPT_VSYNC: case OPT_LODS: case OPT_STREAM: case OPT_HUD: case OPT_FPS: case OPT_FILMS: case OPT_TIMELINE: case OPT_INTRO: return 2;
	}
	return 0;
}

/* the value the option has now, as settings.ini holds it (with H2Classic Settings' defaults) */
static int h2n_pc_current(int option)
{
	ini_load();
	switch (option)
	{
	case OPT_DISPLAY: return pick_of(ini_get("display_mode", "borderless"), k_display, 3, 1);
	case OPT_SIZE:
	{
		int w = atoi(ini_get("window_width", "0")), h = atoi(ini_get("window_height", "0"));
		make_sizes();
		for (int i = 0; i < g_size_count; i++) if (g_sizes[i][0] == w && g_sizes[i][1] == h) return i;
		return desktop_size();
	}
	case OPT_SCALE:
	{
		const char *r = ini_get("render_resolution", "");
		size_t n = strlen(r);
		if (!_stricmp(r, "xbox")) return 0;
		if (n > 1 && r[n - 1] == 'p') return res_nearest(atof(r));
		if (!_stricmp(r, "native")) return res_nearest(screen_lines());
		if (*r) return res_nearest(screen_lines() * atoi(r) / 100.0);
		{ int m = atoi(ini_get("render_multiplier", "1")); return res_nearest(480.0 * (m < 1 ? 1 : m)); }   /* (not chosen here yet: render_multiplier) */
	}
	case OPT_LIMIT: { int z = atoi(ini_get("frame_limit", "0")), i; if (!unlock_now()) return 0; if (z <= 0) return 4; i = 0; while (i < 3 && z > (k_limit[i] + k_limit[i + 1]) / 2) i++; return i; }
	case OPT_SHADOW: { int z = atoi(ini_get("shadow_map_size", "2048")), i = 0; while (i < 3 && z >= k_shadow[i + 1]) i++; return i; }
	case OPT_ASPECT: { const char *w = ini_get("widescreen", "16:9"); return !strcmp(w, "0") ? 0 : pick_of(w, k_aspect, 4, 1); }
	case OPT_FOV: { int d = atoi(ini_get("field_of_view", "0")); return d < FOV_LEAST ? 0 : d > FOV_MOST ? FOV_STEPS : (d - FOV_LEAST + FOV_STEP / 2) / FOV_STEP + 1; }
	case OPT_BARS: return atoi(ini_get("cinematic_bars", "0")) ? 1 : 0;
	case OPT_SUBS: { int z = atoi(ini_get("subtitle_size", "100")), i = 0; while (i < 5 && z >= (k_subs[i] + k_subs[i + 1]) / 2) i++; return i; }
	case OPT_ZOOM: { int z = atoi(ini_get("cutscene_zoom", "0")); return z < 0 ? 0 : z > 3 ? 3 : z; }
	case OPT_VSYNC: return atoi(ini_get("vsync", "1")) ? 1 : 0;
	case OPT_AA: return aa_now();
	case OPT_ANISO: { int a = atoi(ini_get("anisotropic_filtering", "0")), i = 0; while (i < 4 && a >= k_aniso[i + 1]) i++; return i; }
	case OPT_DRAW:
	{
		const char *d = ini_get("draw_distance", "");
		int p = *d ? atoi(d) : unlock_now() ? 300 : 100, i = 0;
		while (i < 3 && p >= (k_draw[i] + k_draw[i + 1]) / 2) i++;
		return i;
	}
	case OPT_LODS: { const char *l = ini_get("increased_lods", ""); return *l ? (atoi(l) ? 1 : 0) : unlock_now(); }
	case OPT_STREAM: return atoi(ini_get("texture_streaming", "0")) ? 1 : 0;
	case OPT_HUD: return atoi(ini_get("hud_hires", "0")) ? 1 : 0;
	case OPT_ICONS: return pick_of(ini_get("button_icons", "auto"), k_icons, 3, 0);
	case OPT_FPS: return atoi(ini_get("fps_counter", "0")) ? 1 : 0;
	case OPT_FILMS: return atoi(ini_get("recent_films", "1")) ? 1 : 0;
	case OPT_TIMELINE: return atoi(ini_get("theatre_timeline", "1")) ? 1 : 0;
	case OPT_INTRO: return atoi(ini_get("skip_intro", "0")) ? 1 : 0;
	case OPT_VERSION: return !strcmp(ini_get("game_version", "1.0"), "1.5") ? 1 : 0;
	}
	return 0;
}

static void to_wide(const char *s, wchar16 *out)
{
	int i = 0;
	for (; s[i] && i < 0xff; i++) out[i] = (wchar16)(unsigned char)s[i];
	out[i] = 0;
}

static void h2n_pc_name(int option, wchar16 *out)
{
	to_wide(option >= 0 && option < OPT_COUNT ? k_names[option] : "", out);
}

/* the text of one of the option's values; value < 0: the one it has now */
static void h2n_pc_value_name(int option, int value, wchar16 *out)
{
	char text[64];
	const char *s = "";
	if (value < 0) value = h2n_pc_current(option);
	switch (option)
	{
	case OPT_DISPLAY: if (value < 3) s = k_display_names[value]; break;
	case OPT_SIZE: make_sizes(); if (value < g_size_count) { snprintf(text, sizeof(text), "%dx%d", g_sizes[value][0], g_sizes[value][1]); s = text; } break;
	case OPT_SCALE: if (value < 5) s = k_res_names[value]; break;
	case OPT_LIMIT: if (value < 4) { snprintf(text, sizeof(text), "%d", k_limit[value]); s = text; } else s = "Uncapped"; break;
	case OPT_SHADOW: if (value < 4) { snprintf(text, sizeof(text), value ? "%dx%d" : "%dx%d (Xbox)", k_shadow[value], k_shadow[value]); s = text; } break;
	case OPT_ASPECT: if (value < 4) s = k_aspect[value]; break;
	case OPT_AA: if (value < 4) s = k_aa_names[value]; break;
	case OPT_VERSION: if (value < 2) s = k_version[value]; break;
	case OPT_ZOOM: if (value < 4) s = k_zoom_names[value]; break;
	case OPT_SUBS: if (value < 6) { snprintf(text, sizeof(text), value == 1 ? "%d%% (Game's)" : "%d%%", k_subs[value]); s = text; } break;
	case OPT_ICONS: if (value < 3) s = k_icons_names[value]; break;
	case OPT_STREAM: s = k_stream_names[value ? 1 : 0]; break;
	case OPT_ANISO: if (value < 5) { if (value) snprintf(text, sizeof(text), "%dx", k_aniso[value]); s = value ? text : "Off"; } break;
	case OPT_DRAW: if (value < 4) { snprintf(text, sizeof(text), value ? "%d%%" : "%d%% (Game's)", k_draw[value]); s = text; } break;
	case OPT_FOV:
		if (value == 0) snprintf(text, sizeof(text), "Default (%d)", (int)(fov_default_degrees() + 0.5f));
		else snprintf(text, sizeof(text), "%d", FOV_LEAST + (value - 1) * FOV_STEP);
		s = text; break;
	case OPT_BARS: case OPT_VSYNC: case OPT_LODS: case OPT_HUD: case OPT_FPS: case OPT_FILMS: case OPT_TIMELINE: case OPT_INTRO: s = k_off_on[value ? 1 : 0]; break;
	}
	to_wide(s, out);
}

/* the line under the title of the value screen */
static void h2n_pc_description(int option, wchar16 *out)
{
	const char *s = "";
	switch (option)
	{
	case OPT_DISPLAY: s = "How the game's window covers the screen. Borderless is a window the size of the screen."; break;
	case OPT_SIZE: s = "The window's size when Windowed. In Full Screen the picture is drawn at this size and fitted to the screen with black bars."; break;
	case OPT_SCALE: s = "The resolution the game is drawn at, then fitted to the screen. Higher is sharper and costs more."; break;
	case OPT_LIMIT: s = "The most frames a second. 30 is the game's own pacing; above it, frames are drawn between the game's ticks. VSync caps at the display's rate."; break;
	case OPT_SHADOW: s = "The size of the shadow maps lights cast. Larger is sharper and costs more."; break;
	case OPT_ASPECT: s = "The shape of the picture. 4:3 is the Xbox's own."; break;
	case OPT_FOV: s = "How wide the view is, side to side, in degrees. A scope's zoom stays as strong. Cutscenes keep their own (see Cutscene Zoom)."; break;
	case OPT_BARS: s = "Black bars above and below cutscenes, as the game draws them at 4:3."; break;
	case OPT_SUBS: s = "The size of the subtitles in cutscenes. 100% is the game's own."; break;
	case OPT_ZOOM: s = "Widens the camera during cutscenes. Fill the Bars shows what the Cinematic Bars cover, the picture as tall as without them."; break;
	case OPT_VSYNC: s = "Waits for the display before showing a frame: no tearing."; break;
	case OPT_AA: s = "Smooths jagged edges."; break;
	case OPT_ANISO: s = "Keeps floors, walls and ground sharp when seen at an angle. Bump maps keep the game's own filtering."; break;
	case OPT_DRAW: s = "How far away objects, their detail and effects are still drawn. 100% is the game's own."; break;
	case OPT_LODS: s = "Objects and scenery always at their most detailed, and never faded out with distance."; break;
	case OPT_STREAM: s = "Instant reads each texture before it is drawn: no blurry textures sharpening a moment later. Console streams them as the Xbox does."; break;
	case OPT_HUD: s = "Draws the HUD, the motion tracker and menu pictures from sharper, enlarged art."; break;
	case OPT_ICONS: s = "The buttons shown in the game's text. Automatic shows PlayStation buttons while a PlayStation controller is connected."; break;
	case OPT_FPS: s = "The frames a second, in the top left corner."; break;
	case OPT_FILMS: s = "Records each campaign mission you play, to watch again in theatre. The last 20 are kept. Taken from the next mission."; break;
	case OPT_TIMELINE: s = "The bar along the bottom while a film plays: shown while paused, seeking, or just after a control is used. Start or H turns it on or off during a film."; break;
	case OPT_INTRO: s = "Starts at the menu without the intro video. Taken the next time the game starts."; break;
	case OPT_VERSION: s = "The game's version: 1.0 or the 1.5 title update. Taken the next time the game starts."; break;
	}
	to_wide(s, out);
}

/* a value picked: written to settings.ini (as H2Classic Settings writes it), and the running game told */
static void h2n_pc_choose(int option, int value)
{
	char text[32];
	if (option < 0 || option >= OPT_COUNT || value < 0 || value >= h2n_pc_value_count(option)) return;
	ini_load();
	switch (option)
	{
	case OPT_DISPLAY: ini_set("display_mode", k_display[value]); break;
	case OPT_SIZE:
		make_sizes();
		snprintf(text, sizeof(text), "%d", g_sizes[value][0]); ini_set("window_width", text);
		snprintf(text, sizeof(text), "%d", g_sizes[value][1]); ini_set("window_height", text);
		break;
	case OPT_SCALE: ini_set("render_resolution", k_res[value]); break;
	case OPT_LIMIT:
		/* Draw Distance and Increased LODs not chosen yet follow Unlock Performance: kept as they are shown now */
		if (!*ini_get("draw_distance", "")) { snprintf(text, sizeof(text), "%d", k_draw[h2n_pc_current(OPT_DRAW)]); ini_set("draw_distance", text); }
		if (!*ini_get("increased_lods", "")) ini_set("increased_lods", h2n_pc_current(OPT_LODS) ? "1" : "0");
		snprintf(text, sizeof(text), "%d", k_limit[value]); ini_set("frame_limit", text);
		ini_set("unlock_performance", value ? "1" : "0");
		break;
	case OPT_SHADOW: snprintf(text, sizeof(text), "%d", k_shadow[value]); ini_set("shadow_map_size", text); break;
	case OPT_ASPECT: ini_set("widescreen", k_aspect[value]); break;
	case OPT_FOV: snprintf(text, sizeof(text), "%d", value ? FOV_LEAST + (value - 1) * FOV_STEP : 0); ini_set("field_of_view", text); break;
	case OPT_BARS: ini_set("cinematic_bars", value ? "1" : "0"); break;
	case OPT_ZOOM: snprintf(text, sizeof(text), "%d", value); ini_set("cutscene_zoom", text); break;
	case OPT_SUBS: snprintf(text, sizeof(text), "%d", k_subs[value]); ini_set("subtitle_size", text); break;
	case OPT_VSYNC: ini_set("vsync", value ? "1" : "0"); break;
	case OPT_AA: ini_set("anti_aliasing", k_aa[value]); break;
	case OPT_ANISO: snprintf(text, sizeof(text), "%d", k_aniso[value]); ini_set("anisotropic_filtering", text); break;
	case OPT_DRAW: snprintf(text, sizeof(text), "%d", k_draw[value]); ini_set("draw_distance", text); break;
	case OPT_LODS: ini_set("increased_lods", value ? "1" : "0"); break;
	case OPT_STREAM: ini_set("texture_streaming", value ? "1" : "0"); break;
	case OPT_HUD: ini_set("hud_hires", value ? "1" : "0"); break;
	case OPT_ICONS: ini_set("button_icons", k_icons[value]); break;
	case OPT_FPS: ini_set("fps_counter", value ? "1" : "0"); break;
	case OPT_FILMS: ini_set("recent_films", value ? "1" : "0"); break;
	case OPT_TIMELINE: ini_set("theatre_timeline", value ? "1" : "0"); break;
	case OPT_INTRO: ini_set("skip_intro", value ? "1" : "0"); break;
	case OPT_VERSION: ini_set("game_version", k_version[value]); break;
	}
	h2n_log("PC Options: %s set to value %d\n", k_names[option], value);
	if (ini_save()) ini_signal();
}

/* ================================================================ the game's screens, from the layer ====
 * The classes' layouts, as the compiled decompilation has them (llvm-objdump of the objects): a list (c_class_1474e8)
 * keeps its user flags at +0x08, its record pool at +0x70 and its item handlers (a list of c_list_item_delegate) at
 * +0x84; a record pool its count at +0x20 and its records at +0x44 (8 bytes each here, the value at +4); a list's item
 * widget its record's datum index at +0x70. An item handler (c_list_item_handler) is a vtable, a list node, the owner
 * (+0x10) and the owner's method it calls (+0x14: a plain code address, thiscall). Vtable slots: a widget's text is
 * slot 15 (function_22f52e), a text's set_text slot 1; a list's v17 (build the records) 17, get_item_count 19, v20
 * (an item's texts) 20; a screen's v19 (after its bitmaps load) 19. */
#define PC_THISCALL __attribute__((thiscall))
#define PC_FASTCALL __attribute__((fastcall))
#define PC_STDCALL __attribute__((stdcall))
#define AT(p, offset, type) (*(type *)((char *)(p) + (offset)))

#define PC_CATEGORY 0x50434f50                  /* c_list_45d078::value688 of the PC Options screen: no category has it */
#define TH_CATEGORY 0x54484541                  /* the Theatre screen's (recent films) */
#define PC_SETTING 0x50430000                   /* c_variant_parameter_setting_list::setting_index: this plus the option */
#define IS_PC_SETTING(index) ((unsigned long)((index) - PC_SETTING) < 0x100u)

enum
{
	LIST_USER_FLAGS = 0x08, LIST_POOL = 0x70, LIST_HANDLERS = 0x84,
	POOL_COUNT = 0x20, POOL_RECORDS = 0x44, ITEM_DATUM = 0x70,
	HANDLER_OWNER = 0x10, HANDLER_METHOD = 0x14,
	SETTINGS_HANDLER = 0x208,                                          /* c_class_232671 ("settings list") */
	CATEGORY_ID = 0x688, CATEGORY_HANDLER = 0x690,                     /* c_list_45d078 ("variant category options list") */
	VALUES_HANDLER = 0x388, VALUES_SETTING = 0x3a0, VALUES_DEFINITION = 0x3a4,   /* c_variant_parameter_setting_list */
	SCREEN_LIST = 0x614,                                               /* c_screen_with_menu's list member */
	CATEGORY_SCREEN_ID = SCREEN_LIST + CATEGORY_ID,                   /* 0xc9c, as function_2c83e6 sets it */
	PARAMETERS_SIZE = 0x20, PARAMETERS_FIELD_C = 0x0c, PARAMETERS_LOAD = 0x1c,
};

/* the game's functions (the compiled decompilation's; free functions are fastcall there, /Gr) */
extern void *PC_FASTCALL g_data_new(const char *name, long count, long size) __asm__("?user_interface_data_new@@YIPAUs_record_pool@@PBDJJ@Z");
extern void PC_FASTCALL g_pool_ready(void *pool) __asm__("?record_pool_activate@@YIXPAUs_record_pool@@@Z");
extern long PC_FASTCALL g_pool_allocate(void *pool) __asm__("?record_pool_allocate@@YIJPAUs_record_pool@@@Z");
extern void *PC_FASTCALL g_pool_lookup(void *pool, long datum) __asm__("?record_pool_lookup@@YIPAEPAUs_record_pool@@J@Z");
extern void PC_FASTCALL g_delegate_register(void *list, void *delegate) __asm__("?delegate_register@@YIXPAUs_list_head@@PAVc_list_item_delegate@@@Z");
extern int PC_FASTCALL g_iterate(void *iterator) __asm__("?list_item_iterator_next@@YI_NPAUs_list_item_iterator@@@Z");
extern void PC_FASTCALL g_screen_request(void *parameters, unsigned short type, unsigned long *id, short user_flags, long channel, long window, long load) __asm__("?screen_parameters_initialize@@YIXPAUs_message@@GPAKFJJJ@Z");
extern void PC_FASTCALL g_open_parameter_screen(long setting, long channel, long window, unsigned short user_flags, _Bool alternate) __asm__("?variant_setting_screen_open@@YIXJJJG_N@Z");
extern void *PC_STDCALL g_load_category_screen(void *parameters) __asm__("?variant_category_screen_load@@YGPAVc_ui_screen@@PAUs_screen_parameters@@@Z");
extern void PC_THISCALL g_widget_v1(void *widget) __asm__("?v1@c_widget@@UAEXXZ");
extern void *PC_THISCALL g_find_child(void *widget, long type, short index, _Bool recursive) __asm__("?find_child@c_ui_widget@@QAEPAV1@JF_N@Z");
extern void *PC_THISCALL g_get_screen(void *widget) __asm__("?get_screen@c_ui_widget@@QAEPAVc_ui_screen@@XZ");
extern void PC_THISCALL g_start_animation(void *widget, long type) __asm__("?start_animation@c_ui_widget@@QAEXJ@Z");
extern void PC_THISCALL g_select_datum(void *list, long datum) __asm__("?select_datum@c_ui_item_list@@QAEXJ@Z");
extern void PC_THISCALL g_screen_v19(void *screen) __asm__("?v19@c_ui_screen@@UAEXXZ");
extern void PC_THISCALL g_settings_handle_item(void *list, void **controller, long *item) __asm__("?handle_item@c_profile_variant_menu@@QAEXPAPAUs_controller_reference@@PAJ@Z");
extern unsigned char g_settings_list_construct[] __asm__("??0c_profile_variant_menu@@QAE@G@Z");
/* the methods the vtables hold, to check them before anything is changed */
extern unsigned char g_settings_count[] __asm__("?get_item_count@c_profile_variant_menu@@UAEJXZ");
extern unsigned char g_settings_v20[] __asm__("?v20@c_profile_variant_menu@@UAEXPAVc_ui_widget@@J@Z");
extern unsigned char g_category_v17[] __asm__("?v17@c_variant_category_options_list@@UAEXXZ");
extern unsigned char g_category_v20[] __asm__("?v20@c_variant_category_options_list@@UAEXPAVc_ui_widget@@J@Z");
extern unsigned char g_values_v17[] __asm__("?v17@c_variant_parameter_setting_list@@UAEXXZ");
extern unsigned char g_values_v20[] __asm__("?v20@c_variant_parameter_setting_list@@UAEXPAVc_ui_widget@@J@Z");
extern unsigned char g_values_screen_v19[] __asm__("?v19@c_variant_parameter_setting_screen@@UAEXXZ");
/* the vtables (retail's, at retail's addresses: retail_syms.S) */
extern void *g_vt_settings[] __asm__("??_7c_profile_variant_menu@@6B@");
extern void *g_vt_category[] __asm__("??_7c_variant_category_options_list@@6B@");
extern void *g_vt_values[] __asm__("??_7c_variant_parameter_setting_list@@6B@");
extern void *g_vt_values_screen[] __asm__("??_7c_variant_parameter_setting_screen@@6B@");

typedef void *(PC_STDCALL *screen_load)(void *parameters);
typedef void (PC_THISCALL *method_widget)(void *self, void *widget, long index);
typedef void (PC_THISCALL *method_void)(void *self);
static method_widget g_old_settings_v20, g_old_category_v20, g_old_values_v20;
static method_void g_old_category_v17, g_old_values_v17, g_old_values_screen_v19;
static int g_pc_installed;

/* a widget's text set (the widget's text, then its set_text) */
static void set_widget_text(void *widget, wchar16 *text)
{
	void *buffer;
	if (!widget) return;
	buffer = ((void *(PC_THISCALL *)(void *))(*(void ***)widget)[15])(widget);
	if (buffer) ((void (PC_THISCALL *)(void *, wchar16 *))(*(void ***)buffer)[1])(buffer, text);
}
/* the record of an item widget, and the value it holds (the option or value plus one; 0: none) */
static long item_value(void *list, void *item)
{
	long datum = AT(item, ITEM_DATUM, long);
	void *record = datum != -1 ? g_pool_lookup(AT(list, LIST_POOL, void *), datum) : NULL;
	return record ? AT(record, 4, long) : 0;
}
/* the list's records: count of them, each holding its index plus one; its item handler calling the method given */
static void build_records(void *list, const char *name, long count, long handler, void *method)
{
	void *pool = g_data_new(name, count > 0 ? count : 1, 8);
	AT(list, LIST_POOL, void *) = pool;
	g_pool_ready(pool);
	for (long i = 0; i < AT(pool, POOL_COUNT, long); i++)
	{
		long datum = g_pool_allocate(pool);
		AT(AT(pool, POOL_RECORDS, char *), (datum & 0xffff) * 8 + 4, long) = g_record_map ? g_record_map[i] + 1 : i + 1;
	}
	AT(list, handler + HANDLER_METHOD, void *) = method;
	g_delegate_register((char *)list + LIST_HANDLERS, (char *)list + handler);
	g_widget_v1(list);
}

/* ---- Settings: the third item ---- */
static void PC_THISCALL pc_settings_handle_item(void *list, void **controller, long *item)
{
	if ((short)*item == 2)
	{	/* PC Options: the variant category screen in the main menu's channel, as the variant editor opens it
		   (0x2b77f5), showing the category PC_CATEGORY */
		unsigned char parameters[PARAMETERS_SIZE];
		void *screen;
		long controller_index = AT(*controller, 4, long);
		if (!g_pool_lookup(AT(list, LIST_POOL, void *), *item)) return;
		memset(parameters, 0, sizeof(parameters));
		g_screen_request(parameters, 0, NULL, (short)(1 << controller_index), 5, 4, (long)(ULONG_PTR)g_load_category_screen);
		screen = AT(parameters, PARAMETERS_LOAD, screen_load)(parameters);
		if (screen) AT(screen, CATEGORY_SCREEN_ID, long) = PC_CATEGORY;
		return;
	}
	g_settings_handle_item(list, controller, item);
}
/* the list's handler calls ours (which hands the first two items to the game's) */
static void settings_take_handler(void *list)
{
	if (AT(list, SETTINGS_HANDLER + HANDLER_OWNER, void *) == list && AT(list, SETTINGS_HANDLER + HANDLER_METHOD, void *) == (void *)g_settings_handle_item)
		AT(list, SETTINGS_HANDLER + HANDLER_METHOD, void *) = (void *)pc_settings_handle_item;
}
static long PC_THISCALL pc_settings_count(void *list) { settings_take_handler(list); return 3; }
static void PC_THISCALL pc_settings_v20(void *list, void *item, long index)
{
	g_old_settings_v20(list, item, index);
	settings_take_handler(list);
	if ((short)AT(item, ITEM_DATUM, long) == 2)
	{
		static wchar16 text[] = { 'P', 'C', ' ', 'O', 'p', 't', 'i', 'o', 'n', 's', 0 };
		set_widget_text(g_find_child(item, 6, 0, 0), text);
	}
}

/* ---- (s11a) the campaign pause menu: Settings (Controller Settings and PC Options) ----
 * c_pause_game_list (pause_game.cpp; its constructor in unknown_23068b.cpp) makes five records (resume, revert, restart,
 * controller settings, quit) and names them in v20. v20 names the fourth "Settings", and its handler (+0x308) sends it
 * here: as the controller settings open (pause_game_list_choose_settings), the pause screen goes and a Settings screen
 * of ours (two rows: the game's Controller Settings, and PC Options) opens in its channel (screen vtable slot 20) and
 * window (slot 21). */
#define PAUSE_HANDLER 0x308
extern void PC_THISCALL g_pause_handle_item(void *list, void **controller, long *item) __asm__("?handle_item@c_pause_game_list@@QAEXPAPAUs_controller_reference@@PAJ@Z");
extern unsigned char g_pause_v20[] __asm__("?v20@c_pause_game_list@@UAEXPAVc_ui_widget@@J@Z");
extern void *g_vt_pause[] __asm__("??_7c_pause_game_list@@6B@");
static method_widget g_old_pause_v20;
/* ---- (s11a) PC Options in a game ----
 * The variant screens the main menu's PC Options uses (0xdd, 0xdf) are the main menu's: a level does not load them, and
 * opened there they draw nothing. In a game the pause menu's own screens are used: Controller Settings (0xc8,
 * c_mp_controller_settings_screen and its list: five rows, scrolling) lists the options as "name: value", and Look
 * Sensitivity (0x2a, c_look_sensitivity_settings_screen: four rows, scrolling) the values of the one chosen. Each is
 * made by a load proc of ours that runs the game's, then gives its list our records under our pool's name (which is how
 * every other hook knows the list is ours) and binds the rows to them again (assign_items). Each screen's get_load_proc gives ours for ours, so going back (function_14800c
 * makes the screen again from it) brings back the PC Options list, showing the value just chosen. */
#define INGAME_LIST_POOL "pc options in game"
#define INGAME_SETTINGS_POOL "settings in game"      /* the pause menu's Settings: Controller Settings, PC Options */
#define INGAME_VALUES_POOL "pc option values in game"
#define MPCS_HANDLER 0x308                  /* c_mp_controller_settings_game_list's handler (after items[5]) */
#define LOOK_HANDLER 0x28c                  /* c_look_sensitivity_settings_edit_list's (after items[4] and value288) */
extern void *PC_STDCALL g_load_mpcs(void *parameters) __asm__("?mp_controller_settings_screen_load@@YGPAVc_ui_screen@@PAUs_screen_parameters@@@Z");
extern void *PC_STDCALL g_load_look(void *parameters) __asm__("?look_sensitivity_settings_screen_load@@YGPAVc_ui_screen@@PAUs_screen_parameters@@@Z");
extern void PC_FASTCALL g_go_back(long channel, long window) __asm__("?window_manager_go_back@@YIXJJ@Z");
extern void PC_THISCALL g_select_item(void *list, short item) __asm__("?select_item@c_ui_item_list@@QAEXF@Z");
extern void *g_vt_mpcs_list[] __asm__("??_7c_mp_controller_settings_game_list@@6B@");
extern void *g_vt_look_list[] __asm__("??_7c_look_sensitivity_settings_edit_list@@6B@");
extern void *g_vt_mpcs_screen[] __asm__("??_7c_mp_controller_settings_screen@@6B@");
extern void *g_vt_look_screen[] __asm__("??_7c_look_sensitivity_settings_screen@@6B@");
extern unsigned char g_mpcs_v20[] __asm__("?v20@c_mp_controller_settings_game_list@@UAEXPAVc_ui_widget@@J@Z");
extern unsigned char g_look_v20[] __asm__("?v20@c_look_sensitivity_settings_edit_list@@UAEXPAVc_ui_widget@@J@Z");
extern unsigned char g_look_screen_v19[] __asm__("?v19@c_look_sensitivity_settings_screen@@UAEXXZ");
extern unsigned char g_mpcs_get_load[] __asm__("?get_load_proc@c_mp_controller_settings_screen@@UAEP6GPAVc_ui_screen@@PAUs_screen_parameters@@@ZXZ");
extern unsigned char g_look_get_load[] __asm__("?get_load_proc@c_look_sensitivity_settings_screen@@UAEP6GPAVc_ui_screen@@PAUs_screen_parameters@@@ZXZ");
static method_widget g_old_mpcs_v20, g_old_look_v20;
static method_void g_old_mpcs_screen_v19, g_old_look_screen_v19;
static int g_ingame_option = -1;
extern void PC_THISCALL g_assign_items(void *list, long datum) __asm__("?assign_items@c_ui_item_list@@QAEXJ@Z");

static void PC_THISCALL pc_ingame_list_handle_item_fwd(void *list, void **controller, long *item);
static int pool_is(void *list, const char *name) { char *pool = AT(list, LIST_POOL, char *); return pool && !strncmp(pool, name, 0x20); }
static long list_call(void *list, int slot) { return ((long (PC_THISCALL *)(void *))(*(void ***)list)[slot])(list); }   /* v11: channel, v12: window */
static void open_ingame(void *list_or_screen, int channel_slot, int window_slot, void **controller, screen_load load)
{
	unsigned char parameters[PARAMETERS_SIZE];
	long window = list_call(list_or_screen, window_slot), channel = list_call(list_or_screen, channel_slot);
	memset(parameters, 0, sizeof(parameters));
	g_screen_request(parameters, 0, NULL, (short)(1 << AT(*controller, 4, long)), channel, window, (long)(ULONG_PTR)load);
	AT(parameters, PARAMETERS_LOAD, screen_load)(parameters);
}
/* the list given our records (its handler calling the method given; the constructor registered the handler) and its
   rows bound to them from the first */
static void ingame_records(void *list, const char *name, long count, long handler, void *method)
{
	void *pool = g_data_new(name, count > 0 ? count : 1, 8);
	long first = -1;
	g_pool_ready(pool);
	for (long i = 0; i < AT(pool, POOL_COUNT, long); i++)
	{
		long datum = g_pool_allocate(pool);
		if (i == 0) first = datum;
		AT(AT(pool, POOL_RECORDS, char *), (datum & 0xffff) * 8 + 4, long) = g_record_map ? g_record_map[i] + 1 : i + 1;
	}
	AT(list, LIST_POOL, void *) = pool;
	AT(list, handler + HANDLER_METHOD, void *) = method;
	if (first != -1) g_assign_items(list, first);
}
static void ingame_values_records(void *list);
static void *PC_STDCALL pc_load_ingame_list(void *parameters)
{
	void *screen = g_load_mpcs(parameters);
	if (screen) { int n = h2n_pc_count(); g_record_map = g_rows; ingame_records((char *)screen + SCREEN_LIST, INGAME_LIST_POOL, n, MPCS_HANDLER, (void *)pc_ingame_list_handle_item_fwd); g_record_map = NULL; }
	return screen;
}
static void PC_THISCALL pc_ingame_settings_handle_item(void *list, void **controller, long *item);
static void *PC_STDCALL pc_load_ingame_settings(void *parameters)
{
	void *screen = g_load_mpcs(parameters);
	if (screen) ingame_records((char *)screen + SCREEN_LIST, INGAME_SETTINGS_POOL, 2, MPCS_HANDLER, (void *)pc_ingame_settings_handle_item);
	return screen;
}
static void *PC_STDCALL pc_load_ingame_values(void *parameters)
{
	void *screen = g_load_look(parameters);
	if (screen && g_ingame_option >= 0) ingame_values_records((char *)screen + SCREEN_LIST);
	return screen;
}
static void PC_THISCALL pc_ingame_values_handle_item(void *list, void **controller, long *item)
{
	void *record = g_pool_lookup(AT(list, LIST_POOL, void *), *item);
	(void)controller;
	if (record && AT(record, 4, long) > 0 && g_ingame_option >= 0) h2n_pc_choose(g_ingame_option, AT(record, 4, long) - 1);
	g_go_back(list_call(list, 11), list_call(list, 12));
}
static void PC_THISCALL pc_ingame_list_handle_item_fwd(void *list, void **controller, long *item)
{
	void *record = g_pool_lookup(AT(list, LIST_POOL, void *), *item);
	if (!record || AT(record, 4, long) <= 0) return;
	g_ingame_option = AT(record, 4, long) - 1;
	open_ingame(list, 11, 12, controller, pc_load_ingame_values);   /* as the controller settings open theirs */
}
static void ingame_values_records(void *list)
{
	ingame_records(list, INGAME_VALUES_POOL, h2n_pc_value_count(g_ingame_option), LOOK_HANDLER, (void *)pc_ingame_values_handle_item);
}
/* Settings: the game's own Controller Settings, or PC Options, each in its place (as the controller settings open theirs) */
static void PC_THISCALL pc_ingame_settings_handle_item(void *list, void **controller, long *item)
{
	void *record = g_pool_lookup(AT(list, LIST_POOL, void *), *item);
	if (!record) return;
	if (AT(record, 4, long) == 1) open_ingame(list, 11, 12, controller, g_load_mpcs);
	else if (AT(record, 4, long) == 2) open_ingame(list, 11, 12, controller, pc_load_ingame_list);
}
static void PC_THISCALL pc_mpcs_v20(void *list, void *item, long index)
{
	wchar16 text[0x100], value[0x80];
	long option, n;
	if (pool_is(list, INGAME_SETTINGS_POOL))
	{
		static wchar16 controller_text[] = { 'C', 'o', 'n', 't', 'r', 'o', 'l', 'l', 'e', 'r', ' ', 'S', 'e', 't', 't', 'i', 'n', 'g', 's', 0 }, pc_text[] = { 'P', 'C', ' ', 'O', 'p', 't', 'i', 'o', 'n', 's', 0 };
		long which = item_value(list, item);
		if (which == 1 || which == 2) set_widget_text(g_find_child(item, 6, 0, 0), which == 1 ? controller_text : pc_text);
		return;
	}
	if (!pool_is(list, INGAME_LIST_POOL)) { g_old_mpcs_v20(list, item, index); return; }
	if ((option = item_value(list, item) - 1) < 0) return;
	text[0] = 0; h2n_pc_name(option, text);
	for (n = 0; text[n]; n++) {}
	text[n++] = ':'; text[n++] = ' ';
	value[0] = 0; h2n_pc_value_name(option, -1, value);
	for (long i = 0; value[i] && n < 0xff; i++) text[n++] = value[i];
	text[n] = 0;
	set_widget_text(g_find_child(item, 6, 0, 0), text);
}
static void PC_THISCALL pc_look_v20(void *list, void *item, long index)
{
	wchar16 text[0x100];
	long value;
	if (!pool_is(list, INGAME_VALUES_POOL)) { g_old_look_v20(list, item, index); return; }
	if ((value = item_value(list, item) - 1) < 0) return;
	text[0] = 0; h2n_pc_value_name(g_ingame_option, value, text);
	set_widget_text(g_find_child(item, 6, 0, 0), text);
}
static void PC_THISCALL pc_mpcs_screen_v19(void *screen)
{
	if (pool_is((char *)screen + SCREEN_LIST, INGAME_LIST_POOL))
	{
		static wchar16 title[] = { 'P', 'C', ' ', 'O', 'P', 'T', 'I', 'O', 'N', 'S', 0 };
		set_widget_text(g_find_child(screen, 6, 0, 0), title);
	}
	else if (pool_is((char *)screen + SCREEN_LIST, INGAME_SETTINGS_POOL))
	{
		static wchar16 title[] = { 'S', 'E', 'T', 'T', 'I', 'N', 'G', 'S', 0 };
		set_widget_text(g_find_child(screen, 6, 0, 0), title);
	}
	g_old_mpcs_screen_v19(screen);
}
static void PC_THISCALL pc_look_screen_v19(void *screen)
{
	void *list = (char *)screen + SCREEN_LIST;
	wchar16 text[0x100];
	if (!pool_is(list, INGAME_VALUES_POOL)) { g_old_look_screen_v19(screen); return; }
	text[0] = 0; h2n_pc_name(g_ingame_option, text); set_widget_text(g_find_child(screen, 6, 0, 0), text);
	text[0] = 0; h2n_pc_description(g_ingame_option, text);
	for (long i = 0; text[i]; i++) if (text[i] == '.' && text[i + 1] == ' ') { text[i + 1] = 0; break; }   /* its first sentence: this screen has two lines for it */
	set_widget_text(g_find_child(screen, 6, 2, 0), text);   /* the screen's third text: its description (the second is the line at the bottom) */
	g_select_item(list, (short)h2n_pc_current(g_ingame_option));
	g_screen_v19(screen);
}
static void *PC_THISCALL pc_mpcs_get_load(void *screen)
{
	void *list = (char *)screen + SCREEN_LIST;
	return pool_is(list, INGAME_LIST_POOL) ? (void *)pc_load_ingame_list : pool_is(list, INGAME_SETTINGS_POOL) ? (void *)pc_load_ingame_settings : (void *)g_load_mpcs;
}
static void *PC_THISCALL pc_look_get_load(void *screen) { return pool_is((char *)screen + SCREEN_LIST, INGAME_VALUES_POOL) ? (void *)pc_load_ingame_values : (void *)g_load_look; }
static int swap(void **slot, void *expected, void *ours, void **old);
static int vtable_slot(void **vtable, void *method) { for (int i = 0; i < 40; i++) if (vtable[i] == method) return i; return -1; }
static int ingame_install(void)
{
	int mpcs_load = vtable_slot(g_vt_mpcs_screen, g_mpcs_get_load), look_load = vtable_slot(g_vt_look_screen, g_look_get_load);
	void *unused;
	if (mpcs_load < 0 || look_load < 0 || g_vt_mpcs_list[20] != (void *)g_mpcs_v20 || g_vt_look_list[20] != (void *)g_look_v20
		|| g_vt_look_screen[19] != (void *)g_look_screen_v19 || g_vt_mpcs_screen[19] != (void *)g_screen_v19)
		return 0;
	swap(&g_vt_mpcs_list[20], g_mpcs_v20, (void *)pc_mpcs_v20, (void **)&g_old_mpcs_v20);
	swap(&g_vt_look_list[20], g_look_v20, (void *)pc_look_v20, (void **)&g_old_look_v20);
	swap(&g_vt_mpcs_screen[19], g_screen_v19, (void *)pc_mpcs_screen_v19, (void **)&g_old_mpcs_screen_v19);
	swap(&g_vt_look_screen[19], g_look_screen_v19, (void *)pc_look_screen_v19, (void **)&g_old_look_screen_v19);
	swap(&g_vt_mpcs_screen[mpcs_load], g_mpcs_get_load, (void *)pc_mpcs_get_load, &unused);
	swap(&g_vt_look_screen[look_load], g_look_get_load, (void *)pc_look_get_load, &unused);
	return 1;
}
static void PC_THISCALL pc_pause_handle_item(void *list, void **controller, long *item)
{
	if ((short)*item == 3)
	{	/* Settings, where Controller Settings was: as those open (pause_game_list_choose_settings), the pause screen goes and
		   ours opens in its place */
		void *screen = g_get_screen(list);
		if (!screen || !g_pool_lookup(AT(list, LIST_POOL, void *), *item)) return;
		g_start_animation(screen, 3);
		open_ingame(screen, 20, 21, controller, pc_load_ingame_settings);
		return;
	}
	g_pause_handle_item(list, controller, item);
}
static void PC_THISCALL pc_pause_v20(void *list, void *item, long index)
{
	g_old_pause_v20(list, item, index);
	if (AT(list, PAUSE_HANDLER + HANDLER_OWNER, void *) == list && AT(list, PAUSE_HANDLER + HANDLER_METHOD, void *) == (void *)g_pause_handle_item)
		AT(list, PAUSE_HANDLER + HANDLER_METHOD, void *) = (void *)pc_pause_handle_item;
	if ((short)AT(item, ITEM_DATUM, long) == 3)
	{
		static wchar16 text[] = { 'S', 'e', 't', 't', 'i', 'n', 'g', 's', 0 };
		set_widget_text(g_find_child(item, 6, 0, 0), text);
	}
}

/* ---- the category screen: one row per option (the first Theatre: the recent films, on a category screen of its own) ---- */
#define TH_ROW 0xff                              /* (the Theatre row's "option") */
static void open_category_screen(void **controller, long id)
{	/* as the Settings list opens PC Options */
	unsigned char parameters[PARAMETERS_SIZE];
	void *screen;
	memset(parameters, 0, sizeof(parameters));
	g_screen_request(parameters, 0, NULL, (short)(1 << AT(*controller, 4, long)), 5, 4, (long)(ULONG_PTR)g_load_category_screen);
	screen = AT(parameters, PARAMETERS_LOAD, screen_load)(parameters);
	if (screen) AT(screen, CATEGORY_SCREEN_ID, long) = id;
}
static void PC_THISCALL pc_category_handle_item(void *list, void **controller, long *item)
{
	void *record = g_pool_lookup(AT(list, LIST_POOL, void *), *item);
	if (record && AT(record, 4, long) == TH_ROW + 1) { open_category_screen(controller, TH_CATEGORY); return; }
	if (record && AT(record, 4, long) > 0)
		g_open_parameter_screen(PC_SETTING + AT(record, 4, long) - 1, 3, 4, AT(list, LIST_USER_FLAGS, unsigned short), 0);
}
/* ---- Theatre: the recent films (input.c), the newest first; one chosen is played in this session ---- */
int __cdecl h2n_theatre_films(void);
const char *__cdecl h2n_theatre_film_name(int i);
void __cdecl h2n_theatre_request(int i);
static int g_th_rows, g_th_films_shown;
static void PC_THISCALL th_category_handle_item(void *list, void **controller, long *item)
{
	void *record = g_pool_lookup(AT(list, LIST_POOL, void *), *item);
	(void)controller;
	if (record && AT(record, 4, long) > 0 && AT(record, 4, long) <= g_th_rows) h2n_theatre_request(AT(record, 4, long) - 1);
}
static const char *const k_missions[][2] = {
	{ "00a_introduction", "The Heretic" }, { "01a_tutorial", "The Armory" }, { "01b_spacestation", "Cairo Station" },
	{ "03a_oldmombasa", "Outskirts" }, { "03b_newmombasa", "Metropolis" }, { "04a_gasgiant", "The Arbiter" },
	{ "04b_floodlab", "The Oracle" }, { "05a_deltaapproach", "Delta Halo" }, { "05b_deltatowers", "Regret" },
	{ "06a_sentinelwalls", "Sacred Icon" }, { "06b_floodzone", "Quarantine Zone" }, { "07a_highcharity", "Gravemind" },
	{ "07b_forerunnership", "High Charity" }, { "08a_deltacliffs", "Uprising" }, { "08b_deltacontrol", "The Great Journey" },
};
/* (gfx9.c, the theatre's timeline) a campaign map's mission name, or NULL */
const char *__cdecl h2n_mission_name(const char *map)
{
	for (unsigned k = 0; map && k < sizeof(k_missions) / sizeof(k_missions[0]); k++) if (!_stricmp(map, k_missions[k][0])) return k_missions[k][1];
	return NULL;
}
/* a film's row from its file name (yyyy-mm-dd_hh-mm-ss_map_difficulty.rec): the mission; its difficulty and when */
static void th_film_texts(int i, wchar16 *name, wchar16 *value)
{
	const char *file = h2n_theatre_film_name(i), *map, *diff;
	char buf[MAX_PATH], left[96], right[96];
	static const char *const months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
	int y = 0, mo = 0, d = 0, h = 0, mi = 0;
	name[0] = value[0] = 0;
	if (!file) return;
	snprintf(buf, sizeof(buf), "%s", file);
	if (strlen(buf) > 4 && !_stricmp(buf + strlen(buf) - 4, ".rec")) buf[strlen(buf) - 4] = 0;
	sscanf(buf, "%d-%d-%d_%d-%d", &y, &mo, &d, &h, &mi);
	map = strlen(buf) > 20 ? buf + 20 : buf;                  /* (after "yyyy-mm-dd_hh-mm-ss_") */
	diff = strrchr(map, '_');
	if (diff && diff > map) { *(char *)diff = 0; diff++; } else diff = "";
	snprintf(left, sizeof(left), "%s", map);
	for (unsigned k = 0; k < sizeof(k_missions) / sizeof(k_missions[0]); k++)
		if (!_stricmp(map, k_missions[k][0])) { snprintf(left, sizeof(left), "%s", k_missions[k][1]); break; }
	if (mo >= 1 && mo <= 12)
		snprintf(right, sizeof(right), "%c%s %s %d %02d:%02d", diff[0] ? toupper((unsigned char)diff[0]) : ' ', diff[0] ? diff + 1 : "", months[mo - 1], d, h, mi);
	else snprintf(right, sizeof(right), "%s", diff);
	to_wide(left, name); to_wide(right, value);
}
static void PC_THISCALL pc_category_v17(void *list)
{
	if (AT(list, CATEGORY_ID, long) == TH_CATEGORY)
	{
		g_th_rows = h2n_theatre_films();
		build_records(list, "theatre films list", g_th_rows, CATEGORY_HANDLER, (void *)th_category_handle_item);
		return;
	}
	if (AT(list, CATEGORY_ID, long) != PC_CATEGORY) { g_old_category_v17(list); return; }
	{
		static int rows[OPT_COUNT + 1];
		int n = h2n_pc_count();
		g_th_films_shown = h2n_theatre_films();          /* (the Theatre row's count, as the list is built) */
		rows[0] = TH_ROW; memcpy(rows + 1, g_rows, (size_t)n * sizeof(int));
		g_record_map = rows; build_records(list, "pc options list", n + 1, CATEGORY_HANDLER, (void *)pc_category_handle_item); g_record_map = NULL;
	}
}
static void PC_THISCALL pc_category_v20(void *list, void *item, long index)
{
	wchar16 text[0x100];
	long option;
	if (AT(list, CATEGORY_ID, long) == TH_CATEGORY)
	{
		wchar16 value[0x100];
		long film = item_value(list, item) - 1;
		if (film < 0) return;
		if (film >= g_th_rows) { static const char none[] = "No films yet"; to_wide(none, text); value[0] = 0; }
		else th_film_texts((int)film, text, value);
		set_widget_text(g_find_child(item, 6, 0, 0), text);
		set_widget_text(g_find_child(item, 6, 1, 0), value);
		return;
	}
	if (AT(list, CATEGORY_ID, long) != PC_CATEGORY) { g_old_category_v20(list, item, index); return; }
	if ((option = item_value(list, item) - 1) < 0) return;
	if (option == TH_ROW)
	{
		char films[32];
		int n = g_th_films_shown;
		snprintf(films, sizeof(films), n == 1 ? "1 film" : "%d films", n);
		to_wide("Theatre", text); set_widget_text(g_find_child(item, 6, 0, 0), text);
		to_wide(films, text); set_widget_text(g_find_child(item, 6, 1, 0), text);
		return;
	}
	text[0] = 0; h2n_pc_name(option, text); set_widget_text(g_find_child(item, 6, 0, 0), text);
	text[0] = 0; h2n_pc_value_name(option, -1, text); set_widget_text(g_find_child(item, 6, 1, 0), text);
}

/* ---- the parameter screen: the option's values ---- */
static void PC_THISCALL pc_values_handle_item(void *list, void **controller, long *item)
{
	void *record = g_pool_lookup(AT(list, LIST_POOL, void *), *item);
	(void)controller;
	if (record && AT(record, 4, long) > 0) h2n_pc_choose(AT(list, VALUES_SETTING, long) - PC_SETTING, AT(record, 4, long) - 1);
	g_start_animation(g_get_screen(list), 3);    /* the screen closes, as for a variant's value */
}
static void PC_THISCALL pc_values_v17(void *list)
{
	long setting = AT(list, VALUES_SETTING, long);
	if (!IS_PC_SETTING(setting)) { g_old_values_v17(list); return; }
	AT(list, VALUES_DEFINITION, void *) = NULL;
	build_records(list, "pc option value list", h2n_pc_value_count(setting - PC_SETTING), VALUES_HANDLER, (void *)pc_values_handle_item);
}
static void PC_THISCALL pc_values_v20(void *list, void *item, long index)
{
	wchar16 text[0x100];
	long setting = AT(list, VALUES_SETTING, long), value;
	if (!IS_PC_SETTING(setting)) { g_old_values_v20(list, item, index); return; }
	if ((value = item_value(list, item) - 1) < 0) return;
	text[0] = 0; h2n_pc_value_name(setting - PC_SETTING, value, text); set_widget_text(g_find_child(item, 6, 0, 0), text);
}
static void PC_THISCALL pc_values_screen_v19(void *screen)
{
	void *list = (char *)screen + SCREEN_LIST;
	long setting = AT(list, VALUES_SETTING, long), option, current;
	wchar16 text[0x100];
	struct { void *item; void *pool; long datum; long index; } iterator;   /* s_list_item_iterator */
	if (!IS_PC_SETTING(setting)) { g_old_values_screen_v19(screen); return; }
	option = setting - PC_SETTING;
	text[0] = 0; h2n_pc_name(option, text); set_widget_text(g_find_child(screen, 6, 0, 0), text);
	text[0] = 0; h2n_pc_description(option, text); set_widget_text(g_find_child(screen, 6, 2, 0), text);
	current = h2n_pc_current(option);       /* the item of the value it has now has the focus */
	iterator.item = NULL; iterator.pool = AT(list, LIST_POOL, void *); iterator.datum = -1; iterator.index = -1;
	while (g_iterate(&iterator))
		if (AT(iterator.item, 4, long) - 1 == current) { g_select_datum(list, iterator.datum); break; }
	g_screen_v19(screen);
}

/* ---- at start: everything is checked first; nothing is changed unless all of it is as expected ---- */
static int swap(void **slot, void *expected, void *ours, void **old)
{
	DWORD was;
	if (*slot != expected) return 0;
	if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &was)) return 0;
	*old = *slot; *slot = ours;
	VirtualProtect(slot, sizeof(*slot), was, &was);
	return 1;
}
/* ---- (s11a) Cinematic Bars: the game's cutscene letterbox at every aspect ratio ----
 * function_13ccf0 gives the screen between the letterbox bars and the two bars; function_13c780 fills the bars (their
 * alpha and their height follow the cutscene's letterbox amount, so they slide in), and function_13cf00 puts the
 * subtitles above the lower one. The height is the letterbox amount times an eighth of the screen, but only when the
 * console is not set to widescreen (g_485ac2), or at the main menu: at 16:9 the bars have no height. With
 * cinematic_bars=1 (H2N_CINEBARS) the two calls are sent here, and the game's own function is asked with the
 * widescreen byte clear for that moment, so it gives the 4:3 bars: an eighth of the picture's height each. */
extern void PC_FASTCALL g_letterbox(short *screen, short *top_bar, short *bottom_bar) __asm__("?cutscene_letterbox_get_rectangles@@YIXPAUshort_rectangle2d@@00@Z");
extern void PC_FASTCALL g_cutscene_bars(void) __asm__("?cutscene_draw_overlay@@YIXXZ");
extern void PC_FASTCALL g_cutscene_subtitles(void) __asm__("?cutscene_draw_subtitle@@YIXXZ");
int h2n_env_int(const char *name, int otherwise);   /* main.c */
extern unsigned char g_console_wide __asm__("?g_485ac2@@3EA");   /* byte g_485ac2 (bool in the decompilation before 16 Dec 2026) */
static void PC_FASTCALL pc_letterbox(short *screen, short *top_bar, short *bottom_bar)
{
	unsigned char wide = g_console_wide;
	if (wide && h2n_env_int("H2N_CINEBARS", 0)) g_console_wide = 0;
	g_letterbox(screen, top_bar, bottom_bar);
	g_console_wide = wide;
}
static int bars_redirect(unsigned char *function)
{
	for (unsigned i = 0; i < 0x180; i++)
	{
		unsigned char *call = function + i;
		DWORD was;
		if (call[0] != 0xe8 || call + 5 + *(long *)(call + 1) != (unsigned char *)g_letterbox) continue;
		if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &was)) return 0;
		*(long *)(call + 1) = (long)((unsigned char *)pc_letterbox - (call + 5));
		VirtualProtect(call + 1, 4, was, &was);
		FlushInstructionCache(GetCurrentProcess(), call, 5);
		return 1;
	}
	return 0;
}
/* (s11a) Cutscene Zoom: function_2f800 copies the camera into the view that is drawn (its position, its directions, its
 * field of view); the projection, the culling and the level of detail all come from that view. During a cutscene
 * (g_510c50 byte 5) the field of view's tangent is made wider by the chosen amount times the letterbox amount (the
 * float at g_510c50, 0 to 1 as the bars slide in), so the camera eases out with the bars. Fill the Bars is 4/3: the bars
 * cover a quarter of the height, and the picture between them then reaches as high and low as the whole screen did. */
extern void PC_FASTCALL g_view_from_camera(void *view, const void *source, const void *first, const void *second) __asm__("?view_camera_from_placement@@YIXPAUs_view_camera_fields@@PBUs_camera_placement@@PBUs_view_grid_size@@2@Z");
extern unsigned char *g_cinematic __asm__("?g_510c50@@3PAUs_cutscene_globals@@A");
extern void *g_game_options __asm__("?g_4e6948@@3PAUs_game_options_view@@A");
static void PC_FASTCALL pc_view_from_camera(void *view, const void *source, const void *first, const void *second)
{
	static const float k_zoom[4] = { 1.0f, 1.1f, 1.2f, 4.0f / 3.0f };
	int zoom;
	g_view_from_camera(view, source, first, second);
	if (!source) return;
	if (!g_cinematic || !g_cinematic[5])
	{	/* the Field of View slider: in a campaign or a multiplayer game (not the main menu's scene), not in a cutscene */
		int degrees = h2n_env_int("H2N_FOV", 0);
		long state = g_game_options ? *(long *)((unsigned char *)g_game_options + 8) : 0;
		float camera = *(const float *)((const unsigned char *)source + 0x4c), *angle = (float *)((unsigned char *)view + 0x28);
		if (degrees >= 30 && degrees <= 150 && (state == 1 || state == 2) && camera > 0.01f && *angle > 0.01f)
		{
			float k = tanf(degrees * 0.5f / 57.29578f) / tanf(fov_default_degrees() * 0.5f / 57.29578f), wide = 2.0f * atanf(tanf(*angle * 0.5f) * k);
			if (wide > 0.0f && wide < 3.0f) *angle = wide;
		}
		return;
	}
	{	/* the main menu's scene counts as a cutscene too (byte 5 set, state 3): it keeps the game's own framing */
		long state = g_game_options ? *(long *)((unsigned char *)g_game_options + 8) : 0;
		if (state != 1 && state != 2) return;
	}
	zoom = h2n_env_int("H2N_CUTSCENE_ZOOM", 0);
	if (zoom > 0 && zoom < 4)
	{
		float amount = *(float *)g_cinematic, *angle = (float *)((unsigned char *)view + 0x28);
		if (!(amount > 0.0f)) return;
		if (amount > 1.0f) amount = 1.0f;
		float k = 1.0f + (k_zoom[zoom] - 1.0f) * amount, wide = 2.0f * atanf(tanf(*angle * 0.5f) * k);
		if (wide > 0.0f && wide < 3.0f) *angle = wide;
	}
}
extern void PC_FASTCALL g_player_view(void) __asm__("?render_view_initialize@@YIXJJJPAUs_render_view_setup@@JJPBUs_render_camera_source@@@Z");
static unsigned zoom_install(void)
{
	/* the two calls in function_223080, which sets up each player's view from the camera (a split screen's too) */
	unsigned char *function = (unsigned char *)g_player_view;
	unsigned found = 0;
	for (unsigned i = 0; i < 0x300 && found < 2; i++)
	{
		unsigned char *call = function + i;
		DWORD was;
		if (call[0] != 0xe8 || call + 5 + *(long *)(call + 1) != (unsigned char *)g_view_from_camera) continue;
		if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &was)) continue;
		*(long *)(call + 1) = (long)((unsigned char *)pc_view_from_camera - (call + 5));
		VirtualProtect(call + 1, 4, was, &was);
		FlushInstructionCache(GetCurrentProcess(), call, 5);
		found++;
	}
	return found;
}

/* (s11a) Texture Streaming: Instant (settings.ini texture_streaming=1, H2N_TEXSTREAM). Halo 2 streams textures from the
 * disk into a cache the console's memory holds. A texture drawn before its own level is in the cache is drawn from the
 * cache's small shared copy, or a smaller level, or not at all: it sharpens a moment later - the game's texture pop-in.
 * The background predictor (function_12c450) loads at most 5 a frame and only while 25 reads wait; some draws never
 * ask for a load at all (flags 0), and a draw that asks to wait is not made to wait when the shared copy is there
 * (function_12ce00: "result && !(flags & 0x80)" - bitmap flag 0x80 is "always wait for this one").
 * Instant sends the draws' texture fetches through pc_texture_fetch: each asks for the load and waits for it (flags
 * 1 and 2), and the bitmap counts as an always-wait one for that call, so its level is read before it is drawn. A
 * PC's disk reads a level in well under a millisecond; a new area's many textures at once can still be a short
 * stutter. The predictor's own requests (and the cutscene precache) are left as they are. */
typedef struct D3DTexture D3DTexture;
extern D3DTexture *PC_FASTCALL g_texture_fetch(void *bitmap, DWORD flags, float bias) __asm__("?texture_cache_bitmap_fetch_texture@@YIPAUD3DTexture@@PAUs_bitmap_data@@KM@Z");
extern char g_fetch_view[] __asm__("?fetch_bitmap_texture@@YIPAUD3DTexture@@PAUs_bitmap_view@@KM@Z");
extern char g_fetch_12310[] __asm__("?bitmap_get_texture_wait@@YIPAUD3DTexture@@PAUs_bitmap_view@@M@Z");
extern char g_fetch_12360[] __asm__("?bitmap_request_texture@@YIPAUD3DTexture@@PAUs_bitmap_view@@M@Z");
extern char g_fetch_1cfb0[] __asm__("?bitmap_get_full_texture@@YIPAUD3DTexture@@PAUs_bitmap_view@@@Z");
extern char g_fetch_surface[] __asm__("?surface_bitmap_texture@@YIPAUD3DTexture@@PAUs_bitmap_data@@KM@Z");
extern char g_fetch_d15e0[] __asm__("?bitmap_get_texture_at_bias@@YIPAUD3DTexture@@PAUs_bitmap_data@@M@Z");
extern char g_fetch_d1630[] __asm__("?bitmap_request_full_texture@@YIPAUD3DTexture@@PAUs_bitmap_data@@@Z");
extern char g_fetch_d1680[] __asm__("?bitmap_find_full_texture@@YIPAUD3DTexture@@PAUs_bitmap_data@@@Z");
/* A wait lasts as long as the one read (function_12c990 raises its priority to 7 and spins until the block is
 * resident; when the cache has no room, function_13d370 finds no block and nothing is waited for). Many new textures
 * in one frame add up, so the waiting has a budget: 6 ms a frame (the cache's own frame count, g_4e6488). Past it,
 * the rest of that frame's fetches still ask for their load, without waiting - drawn a moment later, but asked for. */
int h2n_async_step(void);
extern long g_texture_frame __asm__("?g_4e6488@@3JA");
#define STREAMING_BUDGET_MS 6.0
static int g_streaming = -1;
static long g_streaming_frame;
static double g_streaming_spent, g_streaming_tick_ms;
static unsigned g_streaming_over, g_streaming_fetches, g_streaming_over_frames;
void h2n_pc_streaming_live(void) { g_streaming = -1; }
static D3DTexture *PC_FASTCALL pc_texture_fetch(void *bitmap, DWORD flags, float bias)
{
	unsigned short *bitmap_flags, kept;
	D3DTexture *texture;
	LARGE_INTEGER t0, t1;
	if (g_streaming < 0)
	{
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		g_streaming_tick_ms = 1000.0 / (double)f.QuadPart;
		g_streaming = h2n_env_int("H2N_TEXSTREAM", 0) ? 1 : 0;
		h2n_log("Texture Streaming: %s\n", g_streaming ? "Instant - each texture is read before it is drawn (up to 6 ms of waiting a frame)" : "Console - as the game streams them");
	}
	if (!g_streaming || !bitmap) return g_texture_fetch(bitmap, flags, bias);
	if (g_texture_frame != g_streaming_frame)
	{
		if (g_streaming_spent >= STREAMING_BUDGET_MS && g_streaming_over <= 3) h2n_log("Texture Streaming: a frame's waiting reached its budget (%.1f ms); the rest were asked for without waiting\n", g_streaming_spent);
		g_streaming_frame = g_texture_frame; g_streaming_spent = 0.0;
	}
	if (g_streaming_spent >= STREAMING_BUDGET_MS && !h2n_async_step()) return g_texture_fetch(bitmap, flags | 2, bias);   /* (record/replay: always wait - a time budget is not the same twice) */
	bitmap_flags = (unsigned short *)((unsigned char *)bitmap + 0xe);
	kept = *bitmap_flags & 0x80;
	*bitmap_flags |= 0x80;
	QueryPerformanceCounter(&t0);
	texture = g_texture_fetch(bitmap, flags | 3, bias);
	QueryPerformanceCounter(&t1);
	if (!kept) *bitmap_flags &= (unsigned short)~0x80;
	g_streaming_spent += (double)(t1.QuadPart - t0.QuadPart) * g_streaming_tick_ms;
	g_streaming_fetches++;
	if (g_streaming_spent >= STREAMING_BUDGET_MS) { g_streaming_over++; g_streaming_over_frames++; }
	return texture;
}

/* (s11a) the texture cache's log: how full it is and the scale it set. Every 200 ms texture_cache_update_scale (called
 * by the cache's per-frame update, function_12c600) raises the cache's scale (g_4e647c, 0 to 2) while the cache is
 * 85% full or more, or a load found no room (g_4e647a), and lowers it below 70%; the scale is added to every
 * texture's level, so above 0 every texture is drawn from a smaller copy. The call is sent through here: the usage is
 * read as the game reads it (the pages used in the last 5 ticks), and once a second a line is written while the scale
 * is above 0, the cache is 70% full or more, or a load found no room; every 30 seconds a summary. */
extern void PC_FASTCALL g_cache_scale(void) __asm__("?texture_cache_update_scale@@YIXXZ");
extern char g_cache_update[] __asm__("?texture_cache_update_frame@@YIXXZ");
extern unsigned char *g_texture_memory __asm__("?g_4e6464@@3PAUs_physical_object@@A");
extern float g_texture_scale __asm__("?g_4e647c@@3MA");
extern unsigned char g_texture_no_room __asm__("?g_4e647a@@3_NA");
extern long PC_FASTCALL g_used_pages(void *physical, long age) __asm__("?physical_memory_used_pages@@YIJPAUs_physical_object@@J@Z");
static void PC_FASTCALL pc_cache_scale(void)
{
	static unsigned calls, no_room, no_room_total;
	static float most_scale;
	static double most_usage;
	static DWORD summary_at;
	int failed = g_texture_no_room != 0;
	long pages = 0, used = 0, shift = 12;
	double usage = 0.0;
	if (g_texture_memory)
	{
		pages = *(long *)(g_texture_memory + 0x30); shift = *(long *)(g_texture_memory + 0x34);
		if (pages > 0) { used = g_used_pages(g_texture_memory, 5); usage = (double)used / (double)pages; }
	}
	g_cache_scale();
	if (failed) { no_room++; no_room_total++; }
	if (usage > most_usage) most_usage = usage;
	if (g_texture_scale > most_scale) most_scale = g_texture_scale;
	if (!summary_at) summary_at = GetTickCount();
	if (++calls % 5) return;
	if (g_texture_scale > 0.0f || usage >= 0.70 || no_room)
		h2n_log("Texture cache: %.0f%% full (%.1f of %.1f MB), scale %.2f%s; no room for a load in %u of the last 5 checks; Instant: %u fetches waited, %u frames at the 6 ms budget\n",
			usage * 100.0, used * (double)(1 << shift) / 1048576.0, pages * (double)(1 << shift) / 1048576.0, g_texture_scale,
			g_texture_scale >= 2.0f ? " (the smallest copies)" : g_texture_scale >= 1.0f ? " (one level smaller)" : g_texture_scale > 0.0f ? " (rising toward one level smaller)" : "",
			no_room, g_streaming_fetches, g_streaming_over_frames);
	no_room = 0; g_streaming_fetches = 0; g_streaming_over_frames = 0;
	if (GetTickCount() - summary_at >= 30000)
	{
		h2n_log("Texture cache (30 s): at most %.0f%% full of %.1f MB, scale at most %.2f, %u checks found no room for a load\n",
			most_usage * 100.0, pages * (double)(1 << shift) / 1048576.0, most_scale, no_room_total);
		most_usage = 0.0; most_scale = 0.0f; no_room_total = 0; summary_at = GetTickCount();
	}
}
static int cache_log_install(void)
{
	for (unsigned i = 0; i < 0x40; i++)
	{
		unsigned char *call = (unsigned char *)g_cache_update + i;
		DWORD was;
		if (call[0] != 0xe8 || call + 5 + *(long *)(call + 1) != (unsigned char *)g_cache_scale) continue;
		if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &was)) return 0;
		*(long *)(call + 1) = (long)((unsigned char *)pc_cache_scale - (call + 5));
		VirtualProtect(call + 1, 4, was, &was);
		FlushInstructionCache(GetCurrentProcess(), call, 5);
		return 1;
	}
	return 0;
}
/* (s11a) Texture Memory: the console's texture cache is what of its 64 MB a map leaves - 18 MB on a big map - and its
 * allocator holds at most 512 textures. A cutscene's close-ups fill it; a load then finds no room, and the cache's
 * scale rises (above), so every texture is drawn from a smaller copy until it empties: the pop-in that stays. Here,
 * when a map starts (texture_cache_initialize_for_new_map sizes the cache, method_13d8b0), the cache is given its own
 * block of the memory above the console's 64 MB (physmem.c: ours, mapped as the console's own) - H2N_TEXCACHE_MB,
 * 48 MB when not set, 0 for the game's own - taken before the map's first texture is loaded; the console's block the
 * game took is left unused. The 512 textures stay: the cache's entries (g_4e6454, 0x200 of them) are indexed by the
 * allocator's block index (function_12d2f0, texture_cache_entry_get), so more blocks wrote past that table (s11a: an
 * allocator of 4096 crashed in function_12d2f0 on 04a_gasgiant). */
extern char g_cache_new_map[] __asm__("?texture_cache_initialize_for_new_map@@YIXXZ");
extern void PC_THISCALL g_cache_pages(void *physical, long pages) __asm__("?set_page_count@s_physical_object@@QAEXJ@Z");
extern unsigned long g_texture_base __asm__("?g_4e6460@@3KA");
void *__cdecl h2n_contig_alloc(unsigned size);
void *__cdecl h2n_calloc(unsigned size);
static void *g_texcache_memory;
static long g_texcache_pages;
static void PC_THISCALL pc_cache_pages(void *physical, long pages)
{
	static int wanted_mb = -1;
	if (wanted_mb < 0)
	{
		wanted_mb = h2n_env_int("H2N_TEXCACHE_MB", 48);
		if (wanted_mb < 0) wanted_mb = 0;
		if (wanted_mb > 56) wanted_mb = 56;
	}
	if (physical == (void *)g_texture_memory && pages > 0 && wanted_mb)
	{
		if (!g_texcache_memory)
		{	/* the block, once: the largest of 48, 40, 32 ... MB there is room for */
			for (int mb = wanted_mb; mb >= 16 && !g_texcache_memory; mb -= 8)
				if ((g_texcache_memory = h2n_contig_alloc((unsigned)mb << 20)) != NULL) g_texcache_pages = ((long)mb << 20) >> 12;
			if (!g_texcache_memory) { wanted_mb = 0; h2n_log("Texture Memory: no room above the console's memory; the game's own cache (%.1f MB)\n", pages / 256.0); }
		}
		if (g_texcache_memory && g_texcache_pages > pages)
		{
			g_texture_base = (unsigned long)(ULONG_PTR)g_texcache_memory;
			h2n_log("Texture Memory: the map's texture cache is %.1f MB (the game's would be %.1f MB)\n", g_texcache_pages / 256.0, pages / 256.0);
			pages = g_texcache_pages;
		}
	}
	g_cache_pages(physical, pages);
}
static int texcache_install(void)
{
	for (unsigned i = 0; i < 0x120; i++)
	{
		unsigned char *call = (unsigned char *)g_cache_new_map + i;
		DWORD was;
		if (call[0] != 0xe8 || call + 5 + *(long *)(call + 1) != (unsigned char *)g_cache_pages) continue;
		if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &was)) return 0;
		*(long *)(call + 1) = (long)((unsigned char *)pc_cache_pages - (call + 5));
		VirtualProtect(call + 1, 4, was, &was);
		FlushInstructionCache(GetCurrentProcess(), call, 5);
		return 1;
	}
	return 0;
}
static unsigned streaming_install(void)
{
	char *const functions[] = { g_fetch_view, g_fetch_12310, g_fetch_12360, g_fetch_1cfb0, g_fetch_surface, g_fetch_d15e0, g_fetch_d1630, g_fetch_d1680 };
	unsigned found = 0;
	for (unsigned f = 0; f < sizeof(functions) / sizeof(functions[0]); f++)
		for (unsigned i = 0; i < 0xa0; i++)
		{
			unsigned char *call = (unsigned char *)functions[f] + i;
			DWORD was;
			if (call[0] != 0xe8 || call + 5 + *(long *)(call + 1) != (unsigned char *)g_texture_fetch) continue;
			if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &was)) continue;
			*(long *)(call + 1) = (long)((unsigned char *)pc_texture_fetch - (call + 5));
			VirtualProtect(call + 1, 4, was, &was);
			FlushInstructionCache(GetCurrentProcess(), call, 5);
			found++;
			break;                              /* one call in each (identical bodies may be one function: found once) */
		}
	return found;
}

/* (s11a) Subtitle Size (settings.ini subtitle_size, H2N_SUBSIZE: a percentage, 100 the game's). The cutscene subtitles
 * (function_13cf00) are measured (function_13e9c0) and drawn twice, shadow and text (function_1fa50), each with a scale
 * of 1.0 the font draw honours: those three calls are sent through here with the scale times the size. The lines are
 * counted from the measured height over the font's unscaled line height (rounded up here), so the block still ends at
 * the same bottom and grows upward. */
extern char g_subtitles_fn[] __asm__("?cutscene_draw_subtitle@@YIXXZ");
extern void PC_FASTCALL g_text_measure(const unsigned short *text, const void *bounds, void *a, void *b, float scale) __asm__("?text_measure_string@@YIXPBGPBUshort_rectangle2d@@PAU1@2M@Z");
extern void PC_FASTCALL g_text_draw(const void *bounds, const unsigned short *text, const void *clip, const void *position, long line_gap, float scale, long color, const void *shadow)
	__asm__("?text_draw_string@@YIXPBUshort_rectangle2d@@PBGPBX2JMJ2@Z");
static float subtitle_scale(void)
{
	int p = h2n_env_int("H2N_SUBSIZE", 100);
	if (p < 50) p = 50;
	if (p > 300) p = 300;
	return p / 100.0f;
}
void __cdecl h2n_title_text(const short *rect);     /* xd3d.cpp */
extern long PC_FASTCALL g_font_height(long font) __asm__("?font_table_entry_line_spacing@@YIJJ@Z");
static void PC_FASTCALL pc_subtitle_measure(const unsigned short *text, const void *bounds, void *a, void *b, float scale)
{
	float k = subtitle_scale();
	g_text_measure(text, bounds, a, b, scale * k);
	if (k != 1.0f && b && bounds)
	{	/* the caller counts whole lines of the font's own height, rounding down (0 lines for one line at 75%, too few
		   above 100%: the text then has no room and is not drawn): the measured bottom is taken to the next whole line */
		short *got = (short *)b, top = ((const short *)bounds)[0];
		long line = g_font_height(9), h = got[2] - top;      /* (font 9: the subtitles') */
		if (line > 0 && h > 0) got[2] = (short)(top + (h + line - 1) / line * line);
	}
}
static void PC_FASTCALL pc_subtitle_draw(const void *bounds, const unsigned short *text, const void *clip, const void *position, long line_gap, float scale, long color, const void *shadow)
{
	/* (s11a) at 16:9 and wider the letters are narrowed to their 4:3 width about the subtitle's middle, as the chapter
	   titles are (xd3d.cpp h2n_title_text: the same text scope, the rectangle viewport-relative, centred) */
	h2n_title_text((const short *)bounds);
	g_text_draw(bounds, text, clip, position, line_gap, scale * subtitle_scale(), color, shadow);
	h2n_title_text(NULL);
}
static unsigned subtitles_install(void)
{
	unsigned found = 0;
	for (unsigned i = 0; i < 0x260; i++)
	{
		unsigned char *call = (unsigned char *)g_subtitles_fn + i, *to;
		DWORD was;
		if (call[0] != 0xe8) continue;
		to = call + 5 + *(long *)(call + 1);
		if (to != (unsigned char *)g_text_measure && to != (unsigned char *)g_text_draw) continue;
		if (!VirtualProtect(call + 1, 4, PAGE_EXECUTE_READWRITE, &was)) continue;
		*(long *)(call + 1) = (long)((to == (unsigned char *)g_text_measure ? (unsigned char *)pc_subtitle_measure : (unsigned char *)pc_subtitle_draw) - (call + 5));
		VirtualProtect(call + 1, 4, was, &was);
		FlushInstructionCache(GetCurrentProcess(), call, 5);
		found++;
		i += 4;
	}
	return found;
}
static void bars_install(void)
{
	int a = bars_redirect((unsigned char *)g_cutscene_bars), b = bars_redirect((unsigned char *)g_cutscene_subtitles);
	h2n_log("Cinematic Bars: %s (cinematic_bars / H2N_CINEBARS: %s)\n", a && b ? "ready" : a || b ? "only partly ready - a call to the letterbox was not found" : "not available - the calls to the letterbox were not found",
		h2n_env_int("H2N_CINEBARS", 0) ? "on" : "off");
	{
		unsigned calls = zoom_install();
		h2n_log("Subtitle Size: %u of 3 calls sent through it (subtitle_size / H2N_SUBSIZE: %d%%)\n", subtitles_install(), h2n_env_int("H2N_SUBSIZE", 100));
		h2n_log("Cutscene Zoom: %u of 2 calls to the camera's view sent through it (cutscene_zoom / H2N_CUTSCENE_ZOOM: %d)\n", calls, h2n_env_int("H2N_CUTSCENE_ZOOM", 0));
	}
	{
		unsigned calls = streaming_install();
		h2n_log("Texture Streaming: %u of the draws' texture fetches sent through it (texture_streaming / H2N_TEXSTREAM: %s)\n", calls, h2n_env_int("H2N_TEXSTREAM", 0) ? "Instant" : "Console");
		h2n_log("Texture Memory: %s (H2N_TEXCACHE_MB: %d)\n", texcache_install() ? "ready - set when a map starts" : "not available - the cache's sizing call was not found", h2n_env_int("H2N_TEXCACHE_MB", 48));
		h2n_log("Texture cache log: %s\n", cache_log_install() ? "on (a line a second while the cache is busy, a summary every 30 s)" : "not available - the call to the cache's scale was not found");
	}
}

void h2n_pc_install(void)
{
	static const unsigned char pool_size[] = { 0x6a, 0x04, 0x6a, 0x02, 0x33, 0xdb, 0x5a };   /* push 4; push 2; xor ebx, ebx; pop edx */
	unsigned char *at = NULL;
	void *unused;
	DWORD was;
	const char *off = getenv("H2N_PCOPTIONS");
	bars_install();
	if (off && (!strcmp(off, "0") || !_stricmp(off, "off"))) { h2n_log("PC Options: off (H2N_PCOPTIONS)\n"); return; }
	for (unsigned i = 0; i < 0x80; i++)
		if (!memcmp(g_settings_list_construct + i, pool_size, sizeof(pool_size))) { at = g_settings_list_construct + i + 3; break; }
	if (!at || g_vt_settings[19] != (void *)g_settings_count || g_vt_settings[20] != (void *)g_settings_v20
		|| g_vt_category[17] != (void *)g_category_v17 || g_vt_category[20] != (void *)g_category_v20
		|| g_vt_values[17] != (void *)g_values_v17 || g_vt_values[20] != (void *)g_values_v20 || g_vt_values_screen[19] != (void *)g_values_screen_v19)
	{
		h2n_log("PC Options: not added - the settings list's constructor or the screens' vtables are not as this build expects (%s)\n", at ? "a vtable" : "the constructor");
		return;
	}
	if (!VirtualProtect(at, 1, PAGE_EXECUTE_READWRITE, &was)) { h2n_log("PC Options: not added - the constructor cannot be written\n"); return; }
	*at = 3;                                /* the settings list's record pool: three records, the third PC Options (its items[3] holds no more) */
	VirtualProtect(at, 1, was, &was);
	FlushInstructionCache(GetCurrentProcess(), at, 1);
	swap(&g_vt_settings[19], g_settings_count, (void *)pc_settings_count, &unused);
	swap(&g_vt_settings[20], g_settings_v20, (void *)pc_settings_v20, (void **)&g_old_settings_v20);
	swap(&g_vt_category[17], g_category_v17, (void *)pc_category_v17, (void **)&g_old_category_v17);
	swap(&g_vt_category[20], g_category_v20, (void *)pc_category_v20, (void **)&g_old_category_v20);
	swap(&g_vt_values[17], g_values_v17, (void *)pc_values_v17, (void **)&g_old_values_v17);
	swap(&g_vt_values[20], g_values_v20, (void *)pc_values_v20, (void **)&g_old_values_v20);
	swap(&g_vt_values_screen[19], g_values_screen_v19, (void *)pc_values_screen_v19, (void **)&g_old_values_screen_v19);
	g_pc_installed = 1;
	h2n_log("PC Options: added to Settings (the game's variant screens 0xdd and 0xdf show the layer's options)\n");
	{	/* (s11a) and to the campaign pause menu: its Controller Settings becomes Settings (Controller Settings, PC Options) */
		if (g_vt_pause[20] != (void *)g_pause_v20 || !ingame_install())
			h2n_log("PC Options: not added to the pause menu - its list or the controller settings' screens are not as this build expects\n");
		else
		{
			swap(&g_vt_pause[20], g_pause_v20, (void *)pc_pause_v20, (void **)&g_old_pause_v20);
			h2n_log("PC Options: added to the pause menu (Settings: Controller Settings, PC Options)\n");
		}
	}
}

/* ---- a first start without settings (no H2Classic Settings before it): settings.ini gets what H2Classic Settings
 * saves when nothing has been chosen there (its show() and save() on an empty file), so the window is the settings'
 * one - borderless, the screen's size - and every PC Options change can be taken while the game runs. The test
 * launcher's runs (H2N_SETTINGS=off) are left as they are. Before main.c reads the file. ---- */
void h2n_pc_first_settings(void)
{
	const char *use = getenv("H2N_SETTINGS");
	FILE *f;
	int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN), n;
	double ph;
	char text[32];
	if (use && (!_stricmp(use, "off") || !strcmp(use, "0"))) return;
	if ((f = h2n_real_fopen(k_ini, "r"))) { fclose(f); return; }
	g_ini_count = 0;
	/* Render Scale: H2Classic Settings' multiplier_for(screen, "16:9", 100%): the picture's height over 480 */
	ph = w <= 0 || h <= 0 ? 480.0 : (double)w / h > 16.0 / 9.0 ? (double)h : w / (16.0 / 9.0);
	n = (int)(ph / 480.0 + 0.5);
	snprintf(text, sizeof(text), "%d", n < 1 ? 1 : n > SCALE_MOST ? SCALE_MOST : n); ini_set("render_multiplier", text);
	ini_set("render_resolution", k_res[res_nearest(ph)]);   /* (s11a) PC Options' Render Resolution: the one nearest the screen's */
	snprintf(text, sizeof(text), "%d", w); ini_set("window_width", text);
	snprintf(text, sizeof(text), "%d", h); ini_set("window_height", text);
	ini_set("widescreen", "16:9");
	ini_set("display_mode", "borderless");
	ini_set("unlock_performance", "1");
	ini_set("vsync", "1");
	ini_set("fps_counter", "0");
	ini_set("anti_aliasing", "off");
	ini_set("skip_intro", "0");
	ini_set("game_version", "1.0");
	ini_set("network", "retail");
	ini_set("network_peer", "127.0.0.1:9368");
	ini_set("network_port", "9369");
	if (ini_save()) h2n_log("settings: no h2classic\\settings.ini yet - written with H2Classic Settings' defaults (borderless %dx%d, render scale x%s); PC Options under Settings changes them\n", w, h, ini_get("render_multiplier", "?"));
}

/* ---- (autotest) H2N_AUTOSTART=<map>: once the main menu is up and a player is signed in, start that campaign map (a name
 * such as 03b_newmombasa, or a whole scenarios\... path) at H2N_AUTODIFF (0 Easy .. 3 Legendary), as the campaign's own
 * "start the chosen map" does (function_23643f: the options made by function_138110, the map, the level's keys from the
 * campaign table, the signed in players), with a fixed random seed (H2N_AUTOSEED, default 1) so two runs play the same.
 * For automated tests (scripts/autotest.py); version 1.0 only. ---- */
extern void PC_FASTCALL g_options_new(void *options) __asm__("?game_options_set_defaults@@YIXPAUs_game_options@@@Z");
extern void PC_FASTCALL g_game_change(const void *options) __asm__("?main_request_map_change@@YIXPBUs_game_options@@@Z");
extern void *PC_FASTCALL g_level_find(const char *name) __asm__("?level_find_campaign_by_filename@@YIPAUs_entry_a@@PBD@Z");
extern void __stdcall g_local_players(void *entries, void *address, void *count) __asm__("?player_slots_list_local_players@@YGXPAX00@Z");
unsigned __cdecl h2n_frames(void);
static int g_at_phase;                /* 0 not started, 1 started (the menu's level still up), 2 the autostarted level is running,
                                         3 (a replay's seek back) the level started again, waiting for its map's start */
static DWORD g_at_last_tick;
static int g_at_saw_inactive;
static DWORD g_at_offset, g_at_last;   /* (the level's ticks counted on across the game's own restarts of its tick) */
/* (autotest) the game tick of the level H2N_AUTOSTART started, from its start; -1 before it: pictures, presses and the stop
   of a test keyed to this are at the same point of the game whatever the loading or the menus took */
int __cdecl h2n_autotest_tick(void)
{
	DWORD time;
	if (g_at_phase < 1 || g_at_phase == 3 || h2n_v15) return -1;
	time = *(DWORD *)0x510C54u;                             /* the game time globals (1.0): +0 active, +8 the tick */
	if (g_at_phase == 1)
	{
		DWORD tick;
		if (!time || !*(unsigned char *)time) { g_at_saw_inactive = 1; return -1; }
		tick = *(DWORD *)(time + 8);
		if (g_at_saw_inactive || tick < g_at_last_tick)
		{
			g_at_phase = 2;
			h2n_log("autotest: the level is running (frame %u); ticks count from here\n", h2n_frames());
		}
		else { g_at_last_tick = tick; return -1; }
	}
	if (!time || !*(unsigned char *)time) return -1;
	{
		/* the game's tick starts again within the level (after its opening cutscene): keep counting on from where it was */
		DWORD tick = *(DWORD *)(time + 8);
		if (tick < g_at_last)
		{
			g_at_offset += g_at_last + 1;
			h2n_log("autotest: the game's tick started again (frame %u): level tick %lu from here\n", h2n_frames(), (unsigned long)g_at_offset);
		}
		g_at_last = tick;
		return (int)(g_at_offset + tick);
	}
}
/* (a replay's seek back, input.c) the level is started again: no level tick until its map starts (h2n_autotest_level_begin,
   from game_map_begin), then they count from 0 as at its first start */
void __cdecl h2n_autotest_level_restart(void) { if (g_at_phase >= 2) g_at_phase = 3; }
void __cdecl h2n_autotest_level_begin(void)
{
	if (g_at_phase != 3) return;
	g_at_phase = 2; g_at_offset = g_at_last = 0;
	h2n_log("autotest: the level started again (frame %u); ticks count from 0\n", h2n_frames());
}
/* (a film, input.c: recorded from the menus, or replayed) its map has started and its game state is in place: the
   level's ticks count from 0 at the game's tick now - a mission resumed from a save starts far into the game's own count */
void __cdecl h2n_autotest_film_begin(void)
{
	DWORD time = *(DWORD *)0x510C54u, tick = time ? *(DWORD *)(time + 8) : 0;
	if (h2n_v15) return;
	g_at_phase = 2; g_at_offset = 0u - tick; g_at_last = tick;
	h2n_log("autotest: a film's level started (frame %u, the game's tick %lu); its ticks count from 0\n", h2n_frames(), (unsigned long)tick);
}
static const char *g_at_path;
void __cdecl h2n_autotest_film_end(void) { if (g_at_phase == 2 && !g_at_path) g_at_phase = 0; }   /* (a film's map over: no level ticks until the next; not in an autostarted run) */
/* (input.c) recent films: settings.ini's recent_films (1 on, the default; 0 off) and recent_films_keep (how many, 20) */
int __cdecl h2n_films_setting(int *keep)
{
	int on;
	ini_load();
	on = atoi(ini_get("recent_films", "1")) ? 1 : 0;
	if (keep) { *keep = atoi(ini_get("recent_films_keep", "20")); if (*keep < 1) *keep = 1; if (*keep > 500) *keep = 500; }
	return on;
}
/* (timing.c) the theatre's timeline at a film's start: settings.ini's theatre_timeline (1 on, the default; 0 off) */
int __cdecl h2n_timeline_setting(void)
{
	ini_load();
	return atoi(ini_get("theatre_timeline", "1")) ? 1 : 0;
}
static const char *g_at_path; static unsigned char *g_at_options;
static int autostart_options(unsigned char *options, const char *path, unsigned *waited_p);
static int g_at_film_seed_set, g_at_film_diff; static unsigned g_at_film_seed;   /* (theatre in the menu: the film's, not H2N_AUTOSEED / H2N_AUTODIFF) */
/* (theatre in the menu, input.c) a film's level started from the main menu with its options - as H2N_AUTOSTART starts one,
   so its ticks count from 0 and a seek back can start it again (h2n_autostart_again); 0 if no player is signed in */
int __cdecl h2n_theatre_start_level(const char *map, int diff, unsigned seed)
{
	static char path[0x104];
	static unsigned char options[0x1118 + 16];
	unsigned waited = 1;
	unsigned char *view = *(unsigned char **)H2N_VA(0x4e6948u, 0u);
	if (h2n_v15 || !view || *(long *)(view + 8) != 3) return 0;
	snprintf(path, sizeof(path), "scenarios\\solo\\%s\\%s", map, map);
	g_at_film_seed_set = 1; g_at_film_seed = seed; g_at_film_diff = diff;
	if (!autostart_options(options, path, &waited)) { g_at_film_seed_set = 0; return 0; }
	g_at_last_tick = *(DWORD *)0x510C54u ? *(DWORD *)(*(DWORD *)0x510C54u + 8) : 0;
	g_at_saw_inactive = 0;
	g_at_phase = 1;
	g_game_change(options);
	g_at_path = path; g_at_options = options;
	return 1;
}
/* (theatre in the menu, input.c) the main menu up with a player signed in: a film's level can be started */
int __cdecl h2n_theatre_ready(void)
{
	long count = 0;
	static unsigned char players[0x1000];                  /* (16 entries of 0xe4: player_slots_list_local_players clears them all) */
	unsigned char address[8];
	unsigned char *view = *(unsigned char **)H2N_VA(0x4e6948u, 0u);
	if (h2n_v15 || !view || *(long *)(view + 8) != 3) return 0;
	g_local_players(players, address, &count);
	return count > 0;
}
/* (theatre in the menu) the film over and the main menu back: no level ticks counted until the next */
void __cdecl h2n_theatre_level_over(void) { g_at_phase = 0; g_at_path = NULL; g_at_options = NULL; g_at_film_seed_set = 0; }
void __cdecl h2n_autostart_poll(void)
{
	static int state = -1;            /* -1 not looked, 0 off/done, 1 waiting */
	(void)h2n_autotest_tick();
	static unsigned waited;
	static char path[0x104];
	static unsigned char options[0x1118 + 16];
	unsigned char *view;
	const char *name;
	if (state == 0) return;
	if (state < 0)
	{
		name = getenv("H2N_AUTOSTART");
		state = 0;
		if (!name || !*name) return;
		if (h2n_v15) { h2n_log("autotest: H2N_AUTOSTART is for game version 1.0 only\n"); return; }
		if (strchr(name, '\\')) snprintf(path, sizeof(path), "%s", name);
		else snprintf(path, sizeof(path), "scenarios\\solo\\%s\\%s", name, name);
		h2n_log("autotest: %s will be started at difficulty %d once the main menu is up and a player is signed in\n", path, h2n_env_int("H2N_AUTODIFF", 0));
		state = 1;
	}
	view = *(unsigned char **)H2N_VA(0x4e6948u, 0u);          /* the game options (state at +8: 3 = the main menu) */
	if (!view || *(long *)(view + 8) != 3) return;
	if (!autostart_options(options, path, &waited)) return;
	g_at_last_tick = *(DWORD *)0x510C54u ? *(DWORD *)(*(DWORD *)0x510C54u + 8) : 0;
	g_at_phase = 1;
	g_game_change(options);
	g_at_path = path; g_at_options = options;
	state = 0;
}
/* (a replay's seek back, input.c) the autostarted level loaded again from the start, with the same options: 0 if it was
   never started */
int __cdecl h2n_autostart_again(void)
{
	unsigned waited = 1;
	if (!g_at_path || !autostart_options(g_at_options, g_at_path, &waited)) return 0;
	h2n_autotest_level_restart();
	g_game_change(g_at_options);
	return 1;
}
static int autostart_options(unsigned char *options, const char *path, unsigned *waited_p)
{
	long count = 0, *entry;
	unsigned char address[8];
	unsigned waited = *waited_p;
	memset(options, 0, 0x1118 + 16);
	g_local_players(options + 0x2d4, address, &count);
	if (count <= 0)
	{
		if (waited++ % 600 == 0) h2n_log("autotest: the main menu is up; waiting for a signed in player\n");
		*waited_p = waited;
		return 0;
	}
	g_options_new(options);
	options[0] = 1; options[1] = options[2] = options[3] = 0;              /* the state: campaign */
	*(unsigned *)(options + 0x10) = g_at_film_seed_set ? g_at_film_seed : (unsigned)h2n_env_int("H2N_AUTOSEED", 1); /* the random seed (the menu's: rand ^ ticks ^ time) */
	strncpy((char *)options + 0x1c, path, 0x103);
	*(short *)(options + 0x12a) = (short)(g_at_film_seed_set ? g_at_film_diff : h2n_env_int("H2N_AUTODIFF", 0));
	entry = (long *)g_level_find(path);
	*(long *)(options + 0x14) = entry ? entry[0] : 1;
	*(long *)(options + 0x18) = entry ? entry[1] : -1;
	g_local_players(options + 0x2d4, address, &count);
	options[0x2cc] = 1;
	memcpy(options + 0x2cd, address, 6);
	*(long *)(options + 0x268) = 1;
	memcpy(options + 0x26c, address, 6);
	options[0x12c] = count > 1;                                              /* split screen */
	options[0x12d] = count <= 1;                                             /* single player */
	h2n_log("autotest: starting %s (level keys %ld %ld%s), difficulty %d, %ld player(s), seed %u\n", path, *(long *)(options + 0x14), *(long *)(options + 0x18),
		entry ? "" : " - not in the campaign table", (int)*(short *)(options + 0x12a), count, *(unsigned *)(options + 0x10));
	return 1;
}
