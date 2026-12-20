/* H2Classic: PlayStation controllers read directly. Windows gives a DualShock 4 or DualSense to games only as a plain
 * HID device (not XInput), so without Steam Input or DS4Windows the game would not see it. This file opens Sony's
 * controllers itself (hid.dll and SetupAPI, loaded by name) and turns their input reports into the console controller's
 * state, which input.c adds to the port's (XInput's and, in port 1, the keyboard's).
 *
 *   The pads: DualShock 4 (both models, and Sony's wireless adapter) and DualSense / DualSense Edge, over USB or
 *   Bluetooth. Looked for every two seconds; one unplugged or switched off is let go. The first one found is port 1's,
 *   the next port 2's, and so on (a free port is taken by the next one found).
 *   Buttons: Cross A, Circle B, Square X, Triangle Y, L1 the White button (the left shoulder), R1 Black, L2 and R2 the
 *   triggers, Options Start, Share / Create and the touch pad's click Back, L3 and R3 the sticks' clicks.
 *   Vibration: the game's two motor speeds go to the pad's two motors (the left the heavy one, as on the console's
 *   controller). The DualShock 4's light bar shows the port: blue, red, green, pink.
 *   With Steam Input or DS4Windows also running, the pad comes through XInput too: the two are added together in the
 *   same port (the same presses), so it still plays as one controller. H2N_PSDIRECT=0 (ps_direct=0 in settings.ini)
 *   turns this off.
 *
 * Report layouts (as SDL's hidapi drivers read them):
 *   DualShock 4: report 0x01 (USB, and Bluetooth until it is switched to full reports), its data from byte 1; report
 *     0x11 (Bluetooth, full), from byte 3. Data: +0..3 sticks LX LY RX RY (0-255, 128 the middle, Y down), +4 the
 *     d-pad's direction (low 4 bits: 0 up, clockwise, 8 none) and Square, Cross, Circle, Triangle (bits 4-7), +5 L1 R1
 *     L2 R2 Share Options L3 R3 (bits 0-7), +6 PS and the touch pad (bits 0, 1), +7 L2 and +8 R2 (0-255).
 *   DualSense: report 0x01 over USB from byte 1, report 0x31 over Bluetooth from byte 2: +0..3 sticks, +4 L2, +5 R2,
 *     +6 a counter, +7 the d-pad and face buttons, +8 the shoulders and the rest, +9 PS and the touch pad (as above).
 *     Over Bluetooth the pad first sends the DualShock 4's short report 0x01 until it is sent a full output report.
 *   Output: DualShock 4 report 0x05 over USB (32 bytes: 1 = 0x07, 4 the right (light) motor, 5 the left (heavy) motor,
 *     6-8 the light bar's red, green, blue); report 0x11 over Bluetooth (78 bytes: 1 = 0xc4, 3 = 0x03, then the same
 *     from byte 6, and a CRC-32 of 0xa2 and the first 74 bytes at 74). DualSense report 0x02 over USB (48 bytes: 1 =
 *     0x03, 3 right motor, 4 left motor); report 0x31 over Bluetooth (78 bytes: 1 = 0x02, then the same from byte 2,
 *     and the CRC). Each pad's reads and writes are done on a thread of its own, so the game never waits on them. */
#include <windows.h>
#include <setupapi.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

void h2n_log(const char *format, ...);

typedef struct h2n_pad { unsigned buttons; unsigned char analog[8]; short lx, ly, rx, ry; } h2n_pad;
enum { PAD_UP = 1, PAD_DOWN = 2, PAD_LEFT = 4, PAD_RIGHT = 8, PAD_START = 0x10, PAD_BACK = 0x20, PAD_LEFT_THUMB = 0x40, PAD_RIGHT_THUMB = 0x80 };
enum { AN_A, AN_B, AN_X, AN_Y, AN_BLACK, AN_WHITE, AN_LEFT_TRIGGER, AN_RIGHT_TRIGGER };

typedef struct hid_attributes { ULONG size; USHORT vendor, product, version; } hid_attributes;
typedef struct hid_caps { USHORT usage, usage_page, input_length, output_length, feature_length, reserved[17], counts[10]; } hid_caps;
static void (WINAPI *s_hid_guid)(GUID *);
static BOOLEAN (WINAPI *s_hid_attributes)(HANDLE, hid_attributes *);
static BOOLEAN (WINAPI *s_hid_preparsed)(HANDLE, void **);
static BOOLEAN (WINAPI *s_hid_free_preparsed)(void *);
static LONG (WINAPI *s_hid_caps)(void *, hid_caps *);
static BOOLEAN (WINAPI *s_hid_set_output)(HANDLE, void *, ULONG);
static HDEVINFO (WINAPI *s_get_class_devs)(const GUID *, PCSTR, HWND, DWORD);
static BOOL (WINAPI *s_enum_interfaces)(HDEVINFO, PSP_DEVINFO_DATA, const GUID *, DWORD, PSP_DEVICE_INTERFACE_DATA);
static BOOL (WINAPI *s_interface_detail)(HDEVINFO, PSP_DEVICE_INTERFACE_DATA, PSP_DEVICE_INTERFACE_DETAIL_DATA_A, DWORD, PDWORD, PSP_DEVINFO_DATA);
static BOOL (WINAPI *s_destroy_list)(HDEVINFO);
/* (the game has its own CreateFileA, ReadFile, WriteFile and CreateThread: Windows' are found by name) */
static HANDLE (WINAPI *k_create_file)(const char *, DWORD, DWORD, void *, DWORD, DWORD, HANDLE);
static BOOL (WINAPI *k_read_file)(HANDLE, void *, DWORD, DWORD *, void *);
static BOOL (WINAPI *k_write_file)(HANDLE, const void *, DWORD, DWORD *, void *);
static HANDLE (WINAPI *k_create_thread)(void *, SIZE_T, LPTHREAD_START_ROUTINE, void *, DWORD, DWORD *);

#define PADS 4
typedef struct hidpad
{
	int used;                       /* the slot holds an open pad (its port is the slot's number) */
	char path[512];
	HANDLE read, write;             /* two handles: a pending read does not hold up a write */
	int ds5, bt;                    /* a DualSense; over Bluetooth */
	unsigned in_length, out_length;
	h2n_pad state;                  /* the last report, as the console controller's */
	int have;                       /* a report has come */
	unsigned want_left, want_right, sent_left, sent_right;   /* the motor speeds asked for (0-255) and the last sent */
	int sent;                       /* an output report has been sent (the light bar is set) */
} hidpad;
static hidpad g_pads[PADS];
static CRITICAL_SECTION g_lock;
static volatile LONG g_started;
static int g_off = -1;

static int sony_pad(USHORT product, int *ds5)
{
	switch (product)
	{
	case 0x05c4: case 0x09cc: case 0x0ba0: *ds5 = 0; return 1;    /* DualShock 4, v2, wireless adapter */
	case 0x0ce6: case 0x0df2: *ds5 = 1; return 1;                 /* DualSense, DualSense Edge */
	}
	return 0;
}

static unsigned crc32_of(const unsigned char *data, unsigned n, unsigned crc)
{
	unsigned i, k;
	crc = ~crc;
	for (i = 0; i < n; i++)
	{
		crc ^= data[i];
		for (k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
	}
	return ~crc;
}

static short axis(int v) { v *= 257; return (short)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
/* the console controller's state from one input report; 0 if it is not one we read */
static int parse(const hidpad *p, const unsigned char *r, unsigned n, h2n_pad *out)
{
	static const unsigned char hat[9] = { PAD_UP, PAD_UP | PAD_RIGHT, PAD_RIGHT, PAD_DOWN | PAD_RIGHT, PAD_DOWN, PAD_DOWN | PAD_LEFT, PAD_LEFT, PAD_UP | PAD_LEFT, 0 };
	const unsigned char *d;
	unsigned face, shoulders, misc, l2, r2;
	if (n < 10) return 0;
	if (p->ds5 && ((r[0] == 0x01 && !p->bt && n >= 11) || (r[0] == 0x31 && n >= 12)))
	{
		d = r + (r[0] == 0x31 ? 2 : 1);
		l2 = d[4]; r2 = d[5]; face = d[7]; shoulders = d[8]; misc = d[9];
	}
	else if (r[0] == 0x01 || (r[0] == 0x11 && !p->ds5 && n >= 12))
	{
		d = r + (r[0] == 0x11 ? 3 : 1);
		face = d[4]; shoulders = d[5]; misc = d[6]; l2 = d[7]; r2 = d[8];
	}
	else return 0;
	memset(out, 0, sizeof(*out));
	out->buttons = hat[(face & 15) < 8 ? face & 15 : 8];
	if (shoulders & 0x20) out->buttons |= PAD_START;
	if ((shoulders & 0x10) || (misc & 0x02)) out->buttons |= PAD_BACK;
	if (shoulders & 0x40) out->buttons |= PAD_LEFT_THUMB;
	if (shoulders & 0x80) out->buttons |= PAD_RIGHT_THUMB;
	if (face & 0x20) out->analog[AN_A] = 255;
	if (face & 0x40) out->analog[AN_B] = 255;
	if (face & 0x10) out->analog[AN_X] = 255;
	if (face & 0x80) out->analog[AN_Y] = 255;
	if (shoulders & 0x01) out->analog[AN_WHITE] = 255;
	if (shoulders & 0x02) out->analog[AN_BLACK] = 255;
	out->analog[AN_LEFT_TRIGGER] = (unsigned char)l2; out->analog[AN_RIGHT_TRIGGER] = (unsigned char)r2;
	/* 0-255 with 128 the middle (Y down) to the console's -32768..32767 (Y up) */
	out->lx = axis(d[0] - 128); out->ly = axis(128 - d[1]);
	out->rx = axis(d[2] - 128); out->ry = axis(128 - d[3]);
	return 1;
}

/* the output report for the motors (and the DualShock 4's light bar); its length, 0 if none can be made */
static unsigned output_report(const hidpad *p, int port, unsigned left, unsigned right, unsigned char *b, unsigned size)
{
	static const unsigned char colours[PADS][3] = { { 0, 0, 64 }, { 64, 0, 0 }, { 0, 64, 0 }, { 64, 0, 32 } };
	unsigned n, crc;
	unsigned char hdr = 0xa2;
	memset(b, 0, size);
	if (!p->ds5 && !p->bt)
	{
		n = 32; if (size < n) return 0;
		b[0] = 0x05; b[1] = 0x07; b[4] = (unsigned char)right; b[5] = (unsigned char)left;
		memcpy(b + 6, colours[port], 3);
		return n;
	}
	if (p->ds5 && !p->bt)
	{
		n = 48; if (size < n) return 0;
		b[0] = 0x02; b[1] = 0x03; b[3] = (unsigned char)right; b[4] = (unsigned char)left;
		return n;
	}
	n = 78; if (size < n) return 0;
	if (!p->ds5) { b[0] = 0x11; b[1] = 0xc4; b[3] = 0x03; b[6] = (unsigned char)right; b[7] = (unsigned char)left; memcpy(b + 8, colours[port], 3); }
	else { b[0] = 0x31; b[1] = 0x02; b[2] = 0x03; b[4] = (unsigned char)right; b[5] = (unsigned char)left; }
	crc = crc32_of(b, 74, crc32_of(&hdr, 1, 0));
	b[74] = (unsigned char)crc; b[75] = (unsigned char)(crc >> 8); b[76] = (unsigned char)(crc >> 16); b[77] = (unsigned char)(crc >> 24);
	return n;
}
static void send_output(hidpad *p, int port, unsigned left, unsigned right)
{
	unsigned char b[600];
	unsigned n = output_report(p, port, left, right, b, sizeof(b)), len;
	DWORD done = 0;
	if (!n) return;
	len = p->out_length > n && p->out_length <= sizeof(b) ? p->out_length : n;   /* Windows wants the longest output report's length */
	if (!k_write_file(p->write, b, len, &done, NULL) && s_hid_set_output) s_hid_set_output(p->write, b, n);
}

static void pad_close(int i, const char *why)
{
	hidpad *p = &g_pads[i];
	EnterCriticalSection(&g_lock);
	if (p->read != INVALID_HANDLE_VALUE) CloseHandle(p->read);
	if (p->write != INVALID_HANDLE_VALUE) CloseHandle(p->write);
	p->read = p->write = INVALID_HANDLE_VALUE;
	p->used = 0; p->have = 0;
	LeaveCriticalSection(&g_lock);
	h2n_log("       controller (read directly): the %s in port %d is gone (%s)\n", p->ds5 ? "DualSense" : "DualShock 4", i + 1, why);
}

static DWORD WINAPI pad_thread(void *arg)
{
	int i = (int)(INT_PTR)arg;
	hidpad *p = &g_pads[i];
	unsigned char buffer[1024];
	unsigned length = p->in_length && p->in_length <= sizeof(buffer) ? p->in_length : 64;
	int first = 1;
	for (;;)
	{
		DWORD n = 0;
		h2n_pad state;
		unsigned left, right;
		int send;
		if (!k_read_file(p->read, buffer, length, &n, NULL)) { pad_close(i, "unplugged or switched off"); return 0; }
		if (parse(p, buffer, n, &state))
		{
			EnterCriticalSection(&g_lock);
			p->state = state; p->have = 1;
			LeaveCriticalSection(&g_lock);
			if (first) { first = 0; h2n_log("       controller (read directly): the %s in port %d is sending its buttons (report %#x, %lu bytes)\n", p->ds5 ? "DualSense" : "DualShock 4", i + 1, buffer[0], (unsigned long)n); }
		}
		EnterCriticalSection(&g_lock);
		left = p->want_left; right = p->want_right;
		send = !p->sent || left != p->sent_left || right != p->sent_right;
		p->sent = 1; p->sent_left = left; p->sent_right = right;
		LeaveCriticalSection(&g_lock);
		if (send) send_output(p, i, left, right);
	}
}

static void pad_open(const char *path)
{
	HANDLE h;
	hid_attributes a;
	hid_caps caps;
	void *pre = NULL;
	int ds5 = 0, i, slot = -1;
	char lower[512];
	size_t k;
	for (i = 0; i < PADS; i++) if (g_pads[i].used && !_stricmp(g_pads[i].path, path)) return;   /* open already */
	for (i = 0; i < PADS && slot < 0; i++) if (!g_pads[i].used) slot = i;
	if (slot < 0) return;
	for (k = 0; path[k] && k < sizeof(lower) - 1; k++) lower[k] = (char)tolower((unsigned char)path[k]);
	lower[k] = 0;
	if (!strstr(lower, "054c")) return;                                   /* not Sony's (quick, before opening anything) */
	h = k_create_file(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (h == INVALID_HANDLE_VALUE) return;
	memset(&a, 0, sizeof(a)); a.size = sizeof(a);
	memset(&caps, 0, sizeof(caps));
	if (!s_hid_attributes(h, &a) || a.vendor != 0x054c || !sony_pad(a.product, &ds5)
		|| !s_hid_preparsed(h, &pre) || s_hid_caps(pre, &caps) != 0x00110000 || caps.usage_page != 1 || (caps.usage != 5 && caps.usage != 4))
	{
		if (pre) s_hid_free_preparsed(pre);
		CloseHandle(h);
		return;
	}
	s_hid_free_preparsed(pre);
	CloseHandle(h);
	{
		hidpad *p = &g_pads[slot];
		HANDLE r = k_create_file(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
		HANDLE w = r == INVALID_HANDLE_VALUE ? INVALID_HANDLE_VALUE : k_create_file(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
		static int told_hidden;
		if (r == INVALID_HANDLE_VALUE || w == INVALID_HANDLE_VALUE)
		{
			if (r != INVALID_HANDLE_VALUE) CloseHandle(r);
			if (!told_hidden++) h2n_log("       controller (read directly): a %s is there but cannot be opened (another program has it to itself - DS4Windows with HidHide?), error %lu\n", ds5 ? "DualSense" : "DualShock 4", (unsigned long)GetLastError());
			return;
		}
		EnterCriticalSection(&g_lock);
		memset(p, 0, sizeof(*p));
		strncpy(p->path, path, sizeof(p->path) - 1);
		p->read = r; p->write = w; p->ds5 = ds5;
		p->bt = strstr(lower, "{00001124-0000-1000-8000-00805f9b34fb}") != NULL;
		p->in_length = caps.input_length; p->out_length = caps.output_length;
		p->used = 1;
		LeaveCriticalSection(&g_lock);
		h2n_log("       controller (read directly): a %s over %s (product %04x, reports in %u / out %u bytes) is port %d's\n", ds5 ? "DualSense" : "DualShock 4", p->bt ? "Bluetooth" : "USB", a.product, caps.input_length, caps.output_length, slot + 1);
		if (!k_create_thread(NULL, 64 * 1024, pad_thread, (void *)(INT_PTR)slot, 0, NULL)) pad_close(slot, "no thread for it");
	}
}

static void scan(void)
{
	GUID guid;
	HDEVINFO list;
	SP_DEVICE_INTERFACE_DATA iface;
	DWORD i;
	s_hid_guid(&guid);
	list = s_get_class_devs(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (list == INVALID_HANDLE_VALUE) return;
	for (i = 0; ; i++)
	{
		union { SP_DEVICE_INTERFACE_DETAIL_DATA_A d; char bytes[600]; } detail;
		memset(&iface, 0, sizeof(iface)); iface.cbSize = sizeof(iface);
		if (!s_enum_interfaces(list, NULL, &guid, i, &iface)) break;
		memset(&detail, 0, sizeof(detail));
		detail.d.cbSize = sizeof(void *) == 8 ? 8 : 5;
		if (!s_interface_detail(list, &iface, &detail.d, sizeof(detail) - 1, NULL, NULL)) continue;
		pad_open(detail.d.DevicePath);
	}
	s_destroy_list(list);
}
static DWORD WINAPI scan_thread(void *unused)
{
	(void)unused;
	for (;;) { scan(); Sleep(2000); }
	return 0;
}

static int off(void)
{
	if (g_off < 0) { const char *v = getenv("H2N_PSDIRECT"); g_off = v && (*v == '0' || !_stricmp(v, "off")) ? 1 : 0; }
	return g_off;
}
static void start(void)
{
	HMODULE hid, setupapi, kernel = GetModuleHandleA("kernel32.dll");
	int i;
	if (g_started || InterlockedExchange(&g_started, 1)) return;
	if (off()) { h2n_log("       controller: PlayStation controllers are not read directly (H2N_PSDIRECT=0)\n"); return; }
	InitializeCriticalSection(&g_lock);
	for (i = 0; i < PADS; i++) g_pads[i].read = g_pads[i].write = INVALID_HANDLE_VALUE;
	hid = LoadLibraryA("hid.dll");
	setupapi = LoadLibraryA("setupapi.dll");
	if (hid)
	{
		s_hid_guid = (void *)GetProcAddress(hid, "HidD_GetHidGuid");
		s_hid_attributes = (void *)GetProcAddress(hid, "HidD_GetAttributes");
		s_hid_preparsed = (void *)GetProcAddress(hid, "HidD_GetPreparsedData");
		s_hid_free_preparsed = (void *)GetProcAddress(hid, "HidD_FreePreparsedData");
		s_hid_caps = (void *)GetProcAddress(hid, "HidP_GetCaps");
		s_hid_set_output = (void *)GetProcAddress(hid, "HidD_SetOutputReport");
	}
	if (setupapi)
	{
		s_get_class_devs = (void *)GetProcAddress(setupapi, "SetupDiGetClassDevsA");
		s_enum_interfaces = (void *)GetProcAddress(setupapi, "SetupDiEnumDeviceInterfaces");
		s_interface_detail = (void *)GetProcAddress(setupapi, "SetupDiGetDeviceInterfaceDetailA");
		s_destroy_list = (void *)GetProcAddress(setupapi, "SetupDiDestroyDeviceInfoList");
	}
	k_create_file = (void *)GetProcAddress(kernel, "CreateFileA");
	k_read_file = (void *)GetProcAddress(kernel, "ReadFile");
	k_write_file = (void *)GetProcAddress(kernel, "WriteFile");
	k_create_thread = (void *)GetProcAddress(kernel, "CreateThread");
	if (!s_hid_guid || !s_hid_attributes || !s_hid_preparsed || !s_hid_free_preparsed || !s_hid_caps || !s_get_class_devs || !s_enum_interfaces
		|| !s_interface_detail || !s_destroy_list || !k_create_file || !k_read_file || !k_write_file || !k_create_thread)
	{
		h2n_log("       controller: hid.dll or SetupAPI is not there; PlayStation controllers are not read directly\n");
		g_off = 1;
		return;
	}
	if (!k_create_thread(NULL, 64 * 1024, scan_thread, NULL, 0, NULL)) g_off = 1;
}

/* input.c: the PlayStation controller in port, added to what is in pad and the sticks already (buttons together, the
   larger of each trigger and each stick axis); 1 if one is there */
int h2n_hidpad_read(unsigned port, h2n_pad *pad, int *lx, int *ly, int *rx, int *ry)
{
	h2n_pad s;
	int i;
	start();
	if (off() || port >= PADS) return 0;
	EnterCriticalSection(&g_lock);
	if (!g_pads[port].used) { LeaveCriticalSection(&g_lock); return 0; }
	s = g_pads[port].state;
	i = g_pads[port].have;
	LeaveCriticalSection(&g_lock);
	if (!i) return 1;                                   /* open, no report yet: there, untouched */
	pad->buttons |= s.buttons;
	for (i = 0; i < 8; i++) if (s.analog[i] > pad->analog[i]) pad->analog[i] = s.analog[i];
	if (abs(s.lx) > abs(*lx)) *lx = s.lx;
	if (abs(s.ly) > abs(*ly)) *ly = s.ly;
	if (abs(s.rx) > abs(*rx)) *rx = s.rx;
	if (abs(s.ry) > abs(*ry)) *ry = s.ry;
	return 1;
}
/* input.c: the game's motor speeds (0-65535) for the PlayStation controller in port; the pad's thread sends them */
void h2n_hidpad_rumble(unsigned port, unsigned left, unsigned right)
{
	if (off() || port >= PADS || !g_started) return;
	EnterCriticalSection(&g_lock);
	if (g_pads[port].used) { g_pads[port].want_left = left >> 8; g_pads[port].want_right = right >> 8; }
	LeaveCriticalSection(&g_lock);
}
/* the program is closing: the motors are stopped (sent at once from here, as no read may come in time) */
void h2n_hidpad_rumble_stop(void)
{
	int i;
	if (off() || !g_started) return;
	EnterCriticalSection(&g_lock);
	for (i = 0; i < PADS; i++)
		if (g_pads[i].used && (g_pads[i].sent_left || g_pads[i].sent_right))
		{
			g_pads[i].want_left = g_pads[i].want_right = g_pads[i].sent_left = g_pads[i].sent_right = 0;
			send_output(&g_pads[i], i, 0, 0);
		}
	LeaveCriticalSection(&g_lock);
}
