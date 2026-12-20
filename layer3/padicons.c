/* H2Classic: PlayStation button icons. The game's fonts carry the Xbox controller's buttons as glyphs (U+E100-E111),
 * and every string that shows a button draws one of them. When a PlayStation controller is what the player uses, the
 * letters' page (gfx9.c, text_page_texture) gets these icons drawn over those glyphs' cells instead: Cross, Circle,
 * Square and Triangle for A, B, X and Y, L1 and R1 for the White and Black buttons, L2 and R2 for the triggers, and
 * Options and Share for Start and Back. The d-pad and the sticks keep the game's pictures (they look the same on both).
 * The game's own layout is untouched: each icon fills the cell of the glyph it replaces, at the same size.
 *
 * Which set shows (button_icons in settings.ini, H2N_ICONS; read at each use):
 *   auto (the default): PlayStation icons while a Sony controller is connected; otherwise the game's own. (Not by the
 *     device used last: Steam's desktop layout turns a PlayStation controller's presses into keys and mouse clicks,
 *     which look the same as the keyboard's, so a "keyboard used last" rule took the icons away from its players.)
 *   xbox: always the game's own.  playstation: always PlayStation icons.
 * A Sony controller is found by its USB or Bluetooth hardware id (vendor 054C and a controller's product id), looked
 * for every two seconds on a thread of its own (SetupAPI, loaded by name). It is found that way whether the game reads
 * it through Steam Input, DS4Windows or another program that makes it an XInput controller. XInput itself cannot tell
 * one controller from another, so with a PlayStation and an Xbox controller both connected, auto shows PlayStation
 * icons; choose xbox for that case.
 *
 * The pictures are drawn in code from simple shapes (a port of h2r's crates/formats/font/src/icons, which is under a
 * permissive licence); no vendor artwork is stored. A shape is a signed distance in the icon's design pixels; a pixel's
 * coverage is 0.5 minus its distance in output pixels, so the same icon is drawn sharp at 1x and at the hi-res page's 4x. */
#include <windows.h>
#include <setupapi.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

void h2n_log(const char *format, ...);

/* ================================================================ finding a PlayStation controller ==== */
static volatile LONG g_sony = -1;         /* -1 not looked yet, 0 none, 1 one connected */
static volatile LONG g_scan_started;
static char g_sony_id[128];

typedef HDEVINFO (WINAPI *get_class_devs_fn)(const GUID *, PCSTR, HWND, DWORD);
typedef BOOL (WINAPI *enum_device_fn)(HDEVINFO, DWORD, PSP_DEVINFO_DATA);
typedef BOOL (WINAPI *get_property_fn)(HDEVINFO, PSP_DEVINFO_DATA, DWORD, PDWORD, PBYTE, DWORD, PDWORD);
typedef BOOL (WINAPI *destroy_list_fn)(HDEVINFO);
static get_class_devs_fn s_get_class_devs;
static enum_device_fn s_enum_device;
static get_property_fn s_get_property;
static destroy_list_fn s_destroy_list;

/* Sony's controllers: DualShock 3, DualShock 4 (both models, and the wireless adapter), DualSense, DualSense Edge,
   the Access controller */
static int sony_controller(unsigned pid)
{
	static const unsigned pids[] = { 0x0268, 0x05c4, 0x09cc, 0x0ba0, 0x0ba1, 0x0ce6, 0x0df2, 0x0e5f };
	unsigned i;
	for (i = 0; i < sizeof(pids) / sizeof(pids[0]); i++) if (pids[i] == pid) return 1;
	return 0;
}
/* one hardware id, upper case: USB "...VID_054C&PID_09CC...", Bluetooth "...VID&0002054C_PID&09CC..." */
static int sony_id(const char *id)
{
	const char *v = strstr(id, "VID_054C"), *p;
	if (!v) { v = strstr(id, "VID&0002054C"); if (!v) v = strstr(id, "VID&0001054C"); }
	if (!v) return 0;
	p = strstr(v, "PID_");
	if (!p) p = strstr(v, "PID&");
	return p && sony_controller((unsigned)strtoul(p + 4, NULL, 16) & 0xffffu);
}
static int scan_enumerator(const char *enumerator)
{
	HDEVINFO list = s_get_class_devs(NULL, enumerator, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
	SP_DEVINFO_DATA info;
	DWORD i;
	int found = 0;
	if (list == INVALID_HANDLE_VALUE) return 0;
	for (i = 0; !found; i++)
	{
		char ids[1024];
		DWORD type = 0, size = 0;
		const char *id;
		memset(&info, 0, sizeof(info));
		info.cbSize = sizeof(info);
		if (!s_enum_device(list, i, &info)) break;
		memset(ids, 0, sizeof(ids));
		if (!s_get_property(list, &info, SPDRP_HARDWAREID, &type, (PBYTE)ids, sizeof(ids) - 2, &size)) continue;
		for (id = ids; *id && id < ids + sizeof(ids) - 2; id += strlen(id) + 1)
		{
			char upper[256];
			size_t k;
			for (k = 0; id[k] && k < sizeof(upper) - 1; k++) upper[k] = (char)toupper((unsigned char)id[k]);
			upper[k] = 0;
			if (sony_id(upper)) { strncpy(g_sony_id, upper, sizeof(g_sony_id) - 1); found = 1; break; }
		}
	}
	s_destroy_list(list);
	return found;
}
static DWORD WINAPI scan_thread(void *unused)
{
	LONG was = -1;
	int misses = 0;
	(void)unused;
	for (;;)
	{
		LONG now = scan_enumerator("HID") || scan_enumerator("USB");
		/* gone only after three looks in a row (six seconds) without it: a controller that Steam or DS4Windows briefly
		   takes away and gives back, or a Bluetooth hiccup, does not flip the icons */
		if (now) misses = 0;
		else if (was == 1 && ++misses < 3) now = 1;
		InterlockedExchange(&g_sony, now);
		if (now != was)
		{
			if (now) h2n_log("       controller icons: a PlayStation controller is connected (%s)\n", g_sony_id);
			else if (was >= 0) h2n_log("       controller icons: no PlayStation controller is connected now\n");
			was = now;
		}
		Sleep(2000);
	}
	return 0;
}
static void scan_start(void)
{
	HMODULE setupapi;
	HANDLE (WINAPI *create_thread)(void *, SIZE_T, LPTHREAD_START_ROUTINE, void *, DWORD, DWORD *);
	if (InterlockedExchange(&g_scan_started, 1)) return;
	setupapi = LoadLibraryA("setupapi.dll");
	if (setupapi)
	{
		s_get_class_devs = (get_class_devs_fn)GetProcAddress(setupapi, "SetupDiGetClassDevsA");
		s_enum_device = (enum_device_fn)GetProcAddress(setupapi, "SetupDiEnumDeviceInfo");
		s_get_property = (get_property_fn)GetProcAddress(setupapi, "SetupDiGetDeviceRegistryPropertyA");
		s_destroy_list = (destroy_list_fn)GetProcAddress(setupapi, "SetupDiDestroyDeviceInfoList");
	}
	/* (the game has a CreateThread of its own: Windows' is found by name, as xlan.c does) */
	create_thread = (void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "CreateThread");
	if (!s_get_class_devs || !s_enum_device || !s_get_property || !s_destroy_list || !create_thread)
	{
		h2n_log("       controller icons: SetupAPI is not there; a PlayStation controller is not looked for (button_icons=playstation still shows its icons)\n");
		InterlockedExchange(&g_sony, 0);
		return;
	}
	if (!create_thread(NULL, 64 * 1024, scan_thread, NULL, 0, NULL)) InterlockedExchange(&g_sony, 0);
}

/* 0: the game's own button glyphs; 1: PlayStation icons */
int __cdecl h2n_pad_icon_set(void)
{
	const char *v = getenv("H2N_ICONS");
	static int told = -1;
	int set;
	scan_start();
	if (v && (!_stricmp(v, "xbox") || !strcmp(v, "0"))) set = 0;
	else if (v && (!_stricmp(v, "playstation") || !_stricmp(v, "ps") || !strcmp(v, "2"))) set = 1;
	else set = g_sony == 1;
	if (set != told)
	{
		if (told >= 0 || set) h2n_log("       controller icons: %s (button_icons=%s; a PlayStation controller %s)\n", set ? "PlayStation" : "the game's own (Xbox)", v && *v ? v : "auto", g_sony == 1 ? "is connected" : "is not connected");
		told = set;
	}
	return set;
}

/* ================================================================ drawing ==== */
enum { SH_CIRCLE, SH_RRECT, SH_SEGMENT, SH_TRIANGLE, SH_OUTLINE, SH_INNER, SH_BOTH };
typedef struct shape { int kind; float a[6]; const struct shape *p, *q; } shape;
static shape circle(float cx, float cy, float r) { shape s = { SH_CIRCLE, { cx, cy, r } }; return s; }
static shape rrect(float x0, float y0, float x1, float y1, float r) { shape s = { SH_RRECT, { x0, y0, x1, y1, r } }; return s; }
static shape segment(float ax, float ay, float bx, float by, float t) { shape s = { SH_SEGMENT, { ax, ay, bx, by, t } }; return s; }
static shape triangle(float ax, float ay, float bx, float by, float cx, float cy) { shape s = { SH_TRIANGLE, { ax, ay, bx, by, cx, cy } }; return s; }
static shape outline(const shape *p, float t) { shape s = { SH_OUTLINE, { t }, p }; return s; }
static shape inner(const shape *p, float t) { shape s = { SH_INNER, { t }, p }; return s; }
static shape both(const shape *p, const shape *q) { shape s = { SH_BOTH, { 0 }, p, q }; return s; }

static float sdf(const shape *s, float x, float y)
{
	const float *a = s->a;
	switch (s->kind)
	{
	case SH_CIRCLE: return hypotf(x - a[0], y - a[1]) - a[2];
	case SH_RRECT:
	{
		float cx = (a[0] + a[2]) * 0.5f, cy = (a[1] + a[3]) * 0.5f, hw = (a[2] - a[0]) * 0.5f - a[4], hh = (a[3] - a[1]) * 0.5f - a[4];
		float qx = fabsf(x - cx) - hw, qy = fabsf(y - cy) - hh;
		return hypotf(qx > 0 ? qx : 0, qy > 0 ? qy : 0) + (qx > qy ? (qx < 0 ? qx : 0) : (qy < 0 ? qy : 0)) - a[4];
	}
	case SH_SEGMENT:
	{
		float dx = a[2] - a[0], dy = a[3] - a[1], len2 = dx * dx + dy * dy, t;
		if (len2 < 1e-6f) len2 = 1e-6f;
		t = ((x - a[0]) * dx + (y - a[1]) * dy) / len2;
		t = t < 0 ? 0 : t > 1 ? 1 : t;
		return hypotf(x - a[0] - t * dx, y - a[1] - t * dy) - a[4] * 0.5f;
	}
	case SH_TRIANGLE:
	{
		float area = 0, sign, d = -1e30f;
		int i;
		for (i = 0; i < 3; i++) { int j = (i + 1) % 3; area += a[i * 2] * a[j * 2 + 1] - a[j * 2] * a[i * 2 + 1]; }
		sign = area < 0 ? -1.0f : 1.0f;
		for (i = 0; i < 3; i++)
		{
			int j = (i + 1) % 3;
			float ex = a[j * 2] - a[i * 2], ey = a[j * 2 + 1] - a[i * 2 + 1], len = hypotf(ex, ey), e;
			if (len < 1e-6f) len = 1e-6f;
			e = sign * ((x - a[i * 2]) * ey - (y - a[i * 2 + 1]) * ex) / len;
			if (e > d) d = e;
		}
		return d;
	}
	case SH_OUTLINE: return fabsf(sdf(s->p, x, y)) - a[0] * 0.5f;
	case SH_INNER: return fabsf(sdf(s->p, x, y) + a[0] * 0.5f) - a[0] * 0.5f;
	case SH_BOTH: { float d1 = sdf(s->p, x, y), d2 = sdf(s->q, x, y); return d1 > d2 ? d1 : d2; }
	}
	return 1e30f;
}

/* an icon being drawn: straight RGBA floats, w x h output pixels; a design pixel is k output pixels, and the design's
   (0, 0) is output (ox, oy) */
typedef struct canvas { float *px; int w, h; float k, ox, oy; } canvas;
typedef void (*paint_fn)(const void *ctx, float x, float y, float rgba[4]);
static void blend(float *d, const float *src)
{
	float sa = src[3] < 0 ? 0 : src[3] > 1 ? 1 : src[3], da, a;
	int i;
	if (sa <= 0) return;
	da = d[3] * (1.0f - sa);
	a = sa + da;
	for (i = 0; i < 3; i++) d[i] = (src[i] * sa + d[i] * da) / a;
	d[3] = a;
}
static void fill(canvas *c, const shape *s, paint_fn paint, const void *ctx, const float *flat)
{
	int x, y;
	for (y = 0; y < c->h; y++)
		for (x = 0; x < c->w; x++)
		{
			float dx = ((float)x + 0.5f - c->ox) / c->k, dy = ((float)y + 0.5f - c->oy) / c->k;
			float cover = 0.5f - sdf(s, dx, dy) * c->k, rgba[4];
			if (cover <= 0) continue;
			if (cover > 1) cover = 1;
			if (paint) paint(ctx, dx, dy, rgba);
			else memcpy(rgba, flat, sizeof(rgba));
			rgba[3] *= cover;
			blend(c->px + ((size_t)y * c->w + x) * 4, rgba);
		}
}
static void fill_flat(canvas *c, const shape *s, float r, float g, float b, float a) { float rgba[4] = { r, g, b, a }; fill(c, s, NULL, NULL, rgba); }

/* a 5x7 dot-matrix letter set for the labels (drawn for h2r, not taken from a font): rows of five bits, left first */
static const unsigned char *letter(char ch)
{
	static const unsigned char L[7] = { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f }, R[7] = { 0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11 },
		one[7] = { 0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e }, two[7] = { 0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f };
	return ch == 'L' ? L : ch == 'R' ? R : ch == '1' ? one : ch == '2' ? two : NULL;
}
static void label(canvas *c, const char *text, int x0, int y0, float r, float g, float b, float a)
{
	for (; *text; text++, x0 += 6)
	{
		const unsigned char *rows = letter(*text);
		int dx, dy;
		if (!rows) continue;
		for (dy = 0; dy < 7; dy++)
			for (dx = 0; dx < 5; dx++)
				if (rows[dy] & (0x10 >> dx))
				{
					shape dot = rrect((float)(x0 + dx), (float)(y0 + dy), (float)(x0 + dx + 1), (float)(y0 + dy + 1), 0.0f);
					fill_flat(c, &dot, r, g, b, a);
				}
	}
}

/* The face buttons, Options and Share: a shaded ball in the manner of the game's A, B, X and Y (and of its dark
   Start and Back), with the symbol in a light tint of the ball's colour. Design 16 x 18. */
enum { SYM_CROSS, SYM_CIRCLE, SYM_SQUARE, SYM_TRIANGLE, SYM_OPTIONS, SYM_SHARE };
typedef struct ball { float cx, cy, r, base[3]; } ball;
static void ball_paint(const void *ctx, float x, float y, float rgba[4])
{
	const ball *b = (const ball *)ctx;
	float nx = (x - b->cx) / b->r, ny = (y - b->cy) / b->r, zz = 1.0f - nx * nx - ny * ny, z = zz > 0 ? sqrtf(zz) : 0;
	float diffuse = -0.35f * nx - 0.50f * ny + 0.78f * z, light, shine;
	int i;
	if (diffuse < 0) diffuse = 0;
	light = 0.36f + 0.76f * diffuse;
	shine = expf((-(nx + 0.32f) * (nx + 0.32f) - (ny + 0.48f) * (ny + 0.48f)) / 0.055f) * 0.38f;
	for (i = 0; i < 3; i++) { float v = b->base[i] * light + shine; rgba[i] = v > 1 ? 1 : v; }
	rgba[3] = 1.0f;
}
static void rim_paint(const void *ctx, float x, float y, float rgba[4])
{
	const ball *b = (const ball *)ctx;
	float l = 0.50f - 0.32f * ((x - b->cx) + (y - b->cy)) / b->r;
	l = l < 0.18f ? 0.18f : l > 0.88f ? 0.88f : l;
	rgba[0] = rgba[1] = rgba[2] = l; rgba[3] = 0.75f;
}
static void face(canvas *c, int symbol)
{
	static const float bases[6][3] = { { 0.22f, 0.42f, 0.90f }, { 0.84f, 0.19f, 0.19f }, { 0.80f, 0.34f, 0.68f }, { 0.12f, 0.62f, 0.44f }, { 0.20f, 0.20f, 0.22f }, { 0.20f, 0.20f, 0.22f } };
	ball b = { 8.0f, 10.0f, 7.5f };
	shape body, rim, s1, s2, s3;
	float s, ink[3];
	int i;
	memcpy(b.base, bases[symbol], sizeof(b.base));
	body = circle(b.cx, b.cy, b.r);
	fill(c, &body, ball_paint, &b, NULL);
	rim = inner(&body, 0.85f);
	fill(c, &rim, rim_paint, &b, NULL);
	s = b.r * 0.5f;
	for (i = 0; i < 3; i++) ink[i] = 0.86f + 0.14f * b.base[i];
	switch (symbol)
	{
	case SYM_CROSS:
		s1 = segment(b.cx - s, b.cy - s, b.cx + s, b.cy + s, 1.6f); fill_flat(c, &s1, ink[0], ink[1], ink[2], 1);
		s1 = segment(b.cx - s, b.cy + s, b.cx + s, b.cy - s, 1.6f); fill_flat(c, &s1, ink[0], ink[1], ink[2], 1);
		break;
	case SYM_CIRCLE: s1 = circle(b.cx, b.cy, s * 1.15f); s2 = outline(&s1, 1.5f); fill_flat(c, &s2, ink[0], ink[1], ink[2], 1); break;
	case SYM_SQUARE: s1 = rrect(b.cx - s, b.cy - s, b.cx + s, b.cy + s, 0.3f); s2 = outline(&s1, 1.5f); fill_flat(c, &s2, ink[0], ink[1], ink[2], 1); break;
	case SYM_TRIANGLE:
		s1 = triangle(b.cx, b.cy - s * 1.3f, b.cx + s * 1.25f, b.cy + s * 0.85f, b.cx - s * 1.25f, b.cy + s * 0.85f);
		s2 = outline(&s1, 1.5f); fill_flat(c, &s2, ink[0], ink[1], ink[2], 1);
		break;
	case SYM_OPTIONS:
		for (i = -1; i <= 1; i++) { s1 = segment(b.cx - 3.0f, b.cy + 2.5f * i, b.cx + 3.0f, b.cy + 2.5f * i, 1.2f); fill_flat(c, &s1, ink[0], ink[1], ink[2], 1); }
		break;
	case SYM_SHARE:
	{
		float hx = b.cx - 2.5f, hy = b.cy, ux = b.cx + 2.5f, uy = b.cy - 3.0f, wx = b.cx + 2.5f, wy = b.cy + 3.0f;
		s1 = segment(hx, hy, ux, uy, 1.0f); fill_flat(c, &s1, ink[0], ink[1], ink[2], 1);
		s1 = segment(hx, hy, wx, wy, 1.0f); fill_flat(c, &s1, ink[0], ink[1], ink[2], 1);
		s1 = circle(hx, hy, 1.4f); fill_flat(c, &s1, ink[0], ink[1], ink[2], 1);
		s2 = circle(ux, uy, 1.4f); fill_flat(c, &s2, ink[0], ink[1], ink[2], 1);
		s3 = circle(wx, wy, 1.4f); fill_flat(c, &s3, ink[0], ink[1], ink[2], 1);
		break;
	}
	}
}

/* L1 or R1, in the cell of the game's White or Black button: one shoulder button, dark like the game's Start and Back,
   its outer top corner rounder, with its name in white. Design 16 x 18. */
typedef struct gradient { float y0, y1, top[3], bottom[3]; } gradient;
static void gradient_paint(const void *ctx, float x, float y, float rgba[4])
{
	const gradient *g = (const gradient *)ctx;
	float t = (y - g->y0) / (g->y1 - g->y0 > 1 ? g->y1 - g->y0 : 1);
	int i;
	(void)x;
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	for (i = 0; i < 3; i++) rgba[i] = g->top[i] + (g->bottom[i] - g->top[i]) * t;
	rgba[3] = 1.0f;
}
static void bumper(canvas *c, int right)
{
	const float x0 = 0.5f, x1 = 15.5f, y0 = 4.0f, y1 = 16.0f;
	gradient g = { y0, y1, { 0.36f, 0.36f, 0.39f }, { 0.13f, 0.13f, 0.15f } };
	shape shoulder = right ? rrect(x0 - 8.0f, y0, x1, y1 + 8.0f, 6.0f) : rrect(x0, y0, x1 + 8.0f, y1 + 8.0f, 6.0f);
	shape box = rrect(x0, y0, x1, y1, 2.0f), body = both(&shoulder, &box), rim = inner(&body, 0.85f);
	fill(c, &body, gradient_paint, &g, NULL);
	fill_flat(c, &rim, 0.78f, 0.78f, 0.80f, 0.8f);
	label(c, right ? "R1" : "L1", 3, 6, 1, 1, 1, 1);
}

/* L2 and R2: both triggers side by side with one lit, as the game's own trigger pair shows them, white (the text's
   colour tints it, as it tints the game's). Design 45 x 19. */
static void trigger_pair(canvas *c, int lit_right)
{
	const float bw = 21.0f, gap = 3.0f, bh = 15.0f, y0 = 2.0f;
	int side;
	for (side = 0; side < 2; side++)
	{
		float x0 = side ? bw + gap : 0.0f, x1 = x0 + bw, y1 = y0 + bh;
		float body = side == lit_right ? 8.0f / 15.0f : 3.0f / 15.0f, edge = side == lit_right ? 1.0f : 4.0f / 15.0f;
		shape shoulder = side ? rrect(x0 - 8.0f, y0, x1, y1 + 8.0f, 6.0f) : rrect(x0, y0, x1 + 8.0f, y1 + 8.0f, 6.0f);
		shape box = rrect(x0, y0, x1, y1, 2.0f), s = both(&shoulder, &box), rim = inner(&s, 1.0f);
		fill_flat(c, &s, 1, 1, 1, body);
		fill_flat(c, &rim, 1, 1, 1, edge);
		label(c, side ? "R2" : "L2", (int)x0 + 5, (int)y0 + 4, 1, 1, 1, edge);
	}
}

/* Draws the PlayStation icon for button glyph ch into a cell of gw x gh glyph pixels at scale output pixels each:
   dst is the cell's top-left pixel (BGRA bytes, straight alpha), stride the bytes between its rows. The cell is
   cleared first. Returns 0, leaving the cell alone, for a character with no icon of its own. */
int h2n_pad_icon_draw(unsigned ch, unsigned char *dst, unsigned stride, int gw, int gh, int scale)
{
	canvas c;
	float dw, dh;
	int x, y;
	if (ch < 0xe100 || ch > 0xe10d || (ch >= 0xe108 && ch <= 0xe10b) || gw <= 0 || gh <= 0 || scale <= 0) return 0;
	dw = ch == 0xe106 || ch == 0xe107 ? 45.0f : 16.0f;
	dh = ch == 0xe106 || ch == 0xe107 ? 19.0f : 18.0f;
	c.w = gw * scale; c.h = gh * scale;
	c.k = (float)scale * ((float)gw / dw < (float)gh / dh ? (float)gw / dw : (float)gh / dh);   /* the game's cells are the design's size */
	c.ox = ((float)c.w - dw * c.k) * 0.5f; c.oy = ((float)c.h - dh * c.k) * 0.5f;
	c.px = (float *)calloc((size_t)c.w * c.h, 4 * sizeof(float));
	if (!c.px) return 0;
	switch (ch)
	{
	case 0xe100: face(&c, SYM_CROSS); break;
	case 0xe101: face(&c, SYM_CIRCLE); break;
	case 0xe102: face(&c, SYM_SQUARE); break;
	case 0xe103: face(&c, SYM_TRIANGLE); break;
	case 0xe104: bumper(&c, 1); break;          /* Black: the right shoulder button (input.c) */
	case 0xe105: bumper(&c, 0); break;          /* White: the left */
	case 0xe106: trigger_pair(&c, 0); break;
	case 0xe107: trigger_pair(&c, 1); break;
	case 0xe10c: face(&c, SYM_OPTIONS); break;  /* Start */
	case 0xe10d: face(&c, SYM_SHARE); break;    /* Back */
	}
	for (y = 0; y < c.h; y++)
		for (x = 0; x < c.w; x++)
		{
			const float *p = c.px + ((size_t)y * c.w + x) * 4;
			unsigned char *o = dst + (size_t)y * stride + (size_t)x * 4;
			float a = p[3] < 0 ? 0 : p[3] > 1 ? 1 : p[3];
			o[0] = (unsigned char)(p[2] * 255.0f + 0.5f); o[1] = (unsigned char)(p[1] * 255.0f + 0.5f); o[2] = (unsigned char)(p[0] * 255.0f + 0.5f);
			o[3] = (unsigned char)(a * 255.0f + 0.5f);
			if (!o[3]) o[0] = o[1] = o[2] = 0;
		}
	free(c.px);
	return 1;
}
