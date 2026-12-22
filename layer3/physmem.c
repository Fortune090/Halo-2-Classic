/* H2Classic: the Xbox's physical memory.
 *
 * On the console all RAM is visible at 0x80000000 + physical address, and again (write-combined, for filling textures
 * and frame buffers) at 0xF0000000 + physical address. The game relies on both: it takes one fixed block at physical
 * 0x61000-0x3145000 whose saved state holds raw addresses, and it ORs 0xF0000000 into pointers Direct3D hands it.
 * So one block of shared memory is mapped at both places. Physical 0-64 MB is the console's own; everything above
 * that is ours (64 MB), for what the Xbox's Direct3D would take from contiguous memory (frame buffers, created textures). */
#include "h2n.h"

#define PHYS_SIZE   0x08000000u            /* 128 MB, as on an upgraded console */
#define PHYS_VIEW   0x80000000u
#define PHYS_ALIAS  0xf0000000u
#define ARENA_FIRST 0x04000000u            /* above the console's 64 MB */

static int g_alias;
static CRITICAL_SECTION g_arena_lock;
struct block { DWORD offset, size; int used; struct block *next; };
static struct block *g_blocks;

/* ---- when there is no view at 0xF0000000: redirect each access through it to the view at 0x80000000 ---- */
static LONG g_alias_redirects;
static int alias_fix(DWORD *reg)
{
	if (*reg < PHYS_ALIAS || *reg >= PHYS_ALIAS + PHYS_SIZE) return 0;
	*reg -= PHYS_ALIAS - PHYS_VIEW;
	return 1;
}
static LONG CALLBACK alias_handler(EXCEPTION_POINTERS *e)
{
	const EXCEPTION_RECORD *r = e->ExceptionRecord;
	CONTEXT *c = e->ContextRecord;
	DWORD *regs[8] = { &c->Eax, &c->Ecx, &c->Edx, &c->Ebx, &c->Esp, &c->Ebp, &c->Esi, &c->Edi };
	const BYTE *p = (const BYTE *)c->Eip;
	int fixed = 0, address16 = 0;
	BYTE op;
	DWORD touched;
	if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2) return EXCEPTION_CONTINUE_SEARCH;
	touched = (DWORD)r->ExceptionInformation[1];
	if (touched < PHYS_ALIAS || touched >= PHYS_ALIAS + PHYS_SIZE) return EXCEPTION_CONTINUE_SEARCH;
	/* which registers form the address: the string instructions use esi/edi, everything else has a ModRM byte */
	for (;; p++)
	{
		if (*p == 0x67) address16 = 1;
		else if (!(*p == 0x66 || *p == 0xf2 || *p == 0xf3 || *p == 0xf0 || *p == 0x2e || *p == 0x36 || *p == 0x3e || *p == 0x26 || *p == 0x64 || *p == 0x65)) break;
	}
	op = *p++;
	if ((op >= 0xa4 && op <= 0xa7) || (op >= 0xaa && op <= 0xaf)) fixed = alias_fix(&c->Esi) + alias_fix(&c->Edi);
	else if (op == 0xd7) fixed = alias_fix(&c->Ebx);
	else if (!(op >= 0xa0 && op <= 0xa3) && !address16)
	{
		BYTE modrm;
		if (op == 0x0f) { op = *p++; if (op == 0x38 || op == 0x3a) p++; }
		modrm = *p++;
		if ((modrm >> 6) != 3)
		{
			int rm = modrm & 7;
			if (rm == 4)
			{
				BYTE sib = *p;
				if (!((sib & 7) == 5 && (modrm >> 6) == 0)) fixed += alias_fix(regs[sib & 7]);
				if (((sib >> 3) & 7) != 4 && (sib >> 6) == 0) fixed += alias_fix(regs[(sib >> 3) & 7]);
			}
			else if (!(rm == 5 && (modrm >> 6) == 0)) fixed = alias_fix(regs[rm]);
		}
	}
	if (!fixed) return EXCEPTION_CONTINUE_SEARCH;
	if (InterlockedIncrement(&g_alias_redirects) == 1)
		h2n_log("       first access through the 0xF0000000 view (at %08lx, touching %08lx): redirected to the 0x80000000 view\n", (unsigned long)c->Eip, (unsigned long)touched);
	return EXCEPTION_CONTINUE_EXECUTION;
}

void h2n_tell_user(const char *text);
static void __cdecl physmem_init(void)
{
	HANDLE mapping = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE | SEC_COMMIT, 0, PHYS_SIZE, NULL);
	void *view = mapping ? MapViewOfFileEx(mapping, FILE_MAP_ALL_ACCESS, 0, 0, PHYS_SIZE, (void *)PHYS_VIEW) : NULL;
	if (!view)
	{
		char text[300];
		snprintf(text, sizeof(text), "H2Classic: cannot place the game's memory at 0x80000000 (error %lu).\n"
			"This needs a 64-bit Windows, where a 32-bit program may use addresses above 2 GB.", GetLastError());
		h2n_tell_user(text);
		ExitProcess(2);
	}
	g_alias = MapViewOfFileEx(mapping, FILE_MAP_ALL_ACCESS, 0, 0, PHYS_SIZE, (void *)PHYS_ALIAS) != NULL;
	/* where the second view cannot be placed (Wine keeps its own libraries that high), an access through it is
	   caught and its pointer moved to the first view: slower, but the same memory */
	if (!g_alias) AddVectoredExceptionHandler(1, alias_handler);
	InitializeCriticalSection(&g_arena_lock);
	g_blocks = calloc(1, sizeof(*g_blocks));
	g_blocks->offset = ARENA_FIRST; g_blocks->size = PHYS_SIZE - ARENA_FIRST;
}
__attribute__((section(".CRT$XCC"), used)) static void (__cdecl *const physmem_init_entry)(void) = physmem_init;
int h2n_physmem_alias(void) { return g_alias; }

/* memory the Xbox's Direct3D would allocate itself; 4 KB granular, zeroed */
void *__cdecl h2n_contig_alloc(unsigned size)
{
	void *result = NULL;
	size = (size + 0xfffu) & ~0xfffu;
	if (!size) size = 0x1000;
	EnterCriticalSection(&g_arena_lock);
	for (struct block *b = g_blocks; b; b = b->next)
	{
		if (b->used || b->size < size) continue;
		if (b->size > size)
		{
			struct block *rest = calloc(1, sizeof(*rest));
			rest->offset = b->offset + size; rest->size = b->size - size; rest->next = b->next;
			b->next = rest; b->size = size;
		}
		b->used = 1;
		result = (void *)(PHYS_VIEW + b->offset);
		break;
	}
	LeaveCriticalSection(&g_arena_lock);
	if (result) memset(result, 0, size);
	else h2n_log("       out of contiguous memory for %u bytes\n", size);
	return result;
}
void __cdecl h2n_contig_free(void *address)
{
	DWORD offset = (DWORD)(ULONG_PTR)address - PHYS_VIEW;
	if (!address) return;
	EnterCriticalSection(&g_arena_lock);
	for (struct block *b = g_blocks, *previous = NULL; b; previous = b, b = b->next)
	{
		if (b->offset != offset || !b->used) continue;
		b->used = 0;
		if (b->next && !b->next->used) { struct block *n = b->next; b->size += n->size; b->next = n->next; free(n); }
		if (previous && !previous->used) { previous->size += b->size; previous->next = b->next; free(b); }
		break;
	}
	LeaveCriticalSection(&g_arena_lock);
}

void *__stdcall h2n_XPhysicalAlloc(SIZE_T size, ULONG_PTR physical, ULONG_PTR alignment, DWORD protect) __asm__("_XPhysicalAlloc@16");
void *__stdcall h2n_XPhysicalAlloc(SIZE_T size, ULONG_PTR physical, ULONG_PTR alignment, DWORD protect)
{
	void *got;
	(void)alignment; (void)protect;
	if (physical == (ULONG_PTR)-1) got = h2n_contig_alloc((unsigned)size);
	else if (physical + size <= ARENA_FIRST) got = (void *)(PHYS_VIEW + physical);       /* the console's own RAM: always there */
	else got = NULL;
	h2n_log("[%4u] XPhysicalAlloc(%lu bytes, physical %08lx) -> %p%s\n", h2n_next_sequence(), (unsigned long)size, (unsigned long)physical, got,
		g_alias ? "" : "  (no second view at 0xF0000000: accesses through it are redirected)");
	return got;
}
DWORD __stdcall h2n_XPhysicalProtect(void *address, SIZE_T size, DWORD protect) __asm__("_XPhysicalProtect@12");
DWORD __stdcall h2n_XPhysicalProtect(void *address, SIZE_T size, DWORD protect) { (void)address; (void)size; (void)protect; return 0; }
void __stdcall h2n_MmFreeContiguousMemory(void *address) __asm__("_MmFreeContiguousMemory@4");
void __stdcall h2n_MmFreeContiguousMemory(void *address) { (void)address; }
void *__stdcall h2n_XMemAllocDefault(SIZE_T size, DWORD attributes) __asm__("_XMemAllocDefault@8");
void *__cdecl h2n_calloc(unsigned size);
void *__stdcall h2n_XMemAllocDefault(SIZE_T size, DWORD attributes) { (void)attributes; return h2n_calloc((unsigned)size); }
void __stdcall h2n_XPhysicalFree(void *address) __asm__("_XPhysicalFree@4");
void __stdcall h2n_XPhysicalFree(void *address) { h2n_contig_free(address); }     /* the console's own RAM is never handed back */

/* ---- (ww) write watching: which pages of the physical memory the game has written since a given moment ----
 * The renderer checks every texture and vertex buffer it uses for changes, every frame (a hash of samples, a memcmp of
 * the vertices): most of what the render thread still spends of its own. Here such memory is made read-only once it has
 * been checked; the first write the game makes to a page after that faults, the handler below marks the page written
 * (and makes it writable again) and the write goes on. A check then only needs to look at its pages' marks: none
 * written since it last looked - nothing to compare. page_gen: when the page was made read-only (a count, g_ww_gen), or
 * WW_OPEN while it is writable (written, or never watched). A range is clean since g when all its pages are <= g.
 * Reads from files into such memory are made by Windows, which would fail on a read-only page rather than fault: the
 * game's ReadFile (xapi.c) opens the pages first (h2n_ww_open), and keeps them open while the read is in flight
 * (h2n_ww_pin). A page written soon after each time it is closed is left open for a while (hot): no fault every frame.
 * H2N_WRITEWATCH=0: off (every check compares, as before). */
#define WW_PAGES   (PHYS_SIZE >> 12)
#define WW_OPEN    0xffffffffu
#define WW_GROUP   4u                      /* pages opened together on a fault (16 KB): a stream of writes faults once per group */
static unsigned *g_ww_page_gen, *g_ww_closed_frame, *g_ww_hot_until;
static volatile LONG g_ww_gen = 1, g_ww_lock;
static volatile unsigned g_ww_frame;
static int g_ww_on = -1;
static volatile LONG g_ww_faults, g_ww_closes, g_ww_opens_read;
static DWORD g_ww_eip[16], g_ww_eip_count[16];      /* (test builds) where the writes caught were made */
static BOOL (WINAPI *g_ww_protect)(void *, SIZE_T, DWORD, DWORD *);
struct ww_pin { DWORD first, last; OVERLAPPED *where; unsigned frame; };
static struct ww_pin g_ww_pins[64];
static volatile LONG g_ww_pin_count;
static void ww_lock(void) { while (InterlockedCompareExchange(&g_ww_lock, 1, 0)) YieldProcessor(); }
static void ww_unlock(void) { InterlockedExchange(&g_ww_lock, 0); }
static void ww_set(DWORD first, DWORD count, DWORD protect)
{
	DWORD old;
	g_ww_protect((void *)(PHYS_VIEW + (first << 12)), count << 12, protect, &old);
	if (g_alias) g_ww_protect((void *)(PHYS_ALIAS + (first << 12)), count << 12, protect, &old);
}
static int ww_page(const void *p, DWORD *page)
{
	DWORD a = (DWORD)(ULONG_PTR)p;
	if (a >= PHYS_VIEW && a < PHYS_VIEW + PHYS_SIZE) { *page = (a - PHYS_VIEW) >> 12; return 1; }
	if (g_alias && a >= PHYS_ALIAS && a < PHYS_ALIAS + PHYS_SIZE) { *page = (a - PHYS_ALIAS) >> 12; return 1; }
	return 0;
}
static LONG CALLBACK ww_handler(EXCEPTION_POINTERS *e)
{
	const EXCEPTION_RECORD *r = e->ExceptionRecord;
	DWORD page, first, i, n = 0;
	if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->NumberParameters < 2 || r->ExceptionInformation[0] != 1) return EXCEPTION_CONTINUE_SEARCH;
	if (!ww_page((const void *)r->ExceptionInformation[1], &page)) return EXCEPTION_CONTINUE_SEARCH;
	ww_lock();
	first = page & ~(WW_GROUP - 1);
	for (i = first; i < first + WW_GROUP; i++)
		if (g_ww_page_gen[i] != WW_OPEN)
		{
			if (g_ww_frame - g_ww_closed_frame[i] <= 2) g_ww_hot_until[i] = g_ww_frame + 120;     /* written again right away: leave it open */
			g_ww_page_gen[i] = WW_OPEN; n++;
		}
	if (n)
	{
		DWORD eip = e->ContextRecord->Eip, k;
		ww_set(first, WW_GROUP, PAGE_READWRITE);
		for (k = 0; k < 16 && g_ww_eip[k] && g_ww_eip[k] != eip; k++) {}
		if (k < 16) { g_ww_eip[k] = eip; g_ww_eip_count[k]++; }
	}
	ww_unlock();
	/* nothing of ours closed it (another thread opened it a moment ago, or it was never ours): ours only if it is writable now */
	if (!n)
	{
		MEMORY_BASIC_INFORMATION m;
		if (!VirtualQuery((void *)r->ExceptionInformation[1], &m, sizeof(m)) || !(m.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE))) return EXCEPTION_CONTINUE_SEARCH;
	}
	else InterlockedIncrement(&g_ww_faults);
	return EXCEPTION_CONTINUE_EXECUTION;
}
int h2n_ww_on(void)
{
	if (g_ww_on < 0)
	{
		int h2n_env_int(const char *name, int otherwise);
		g_ww_on = h2n_env_int("H2N_WRITEWATCH", 1) ? 1 : 0;
		if (g_ww_on)
		{
			g_ww_protect = (void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "VirtualProtect");
			g_ww_page_gen = malloc(WW_PAGES * sizeof(unsigned));
			g_ww_closed_frame = calloc(WW_PAGES, sizeof(unsigned));
			g_ww_hot_until = calloc(WW_PAGES, sizeof(unsigned));
			if (!g_ww_protect || !g_ww_page_gen || !g_ww_closed_frame || !g_ww_hot_until) g_ww_on = 0;
			else
			{
				memset(g_ww_page_gen, 0xff, WW_PAGES * sizeof(unsigned));
				AddVectoredExceptionHandler(1, ww_handler);
				h2n_log("       write watching on: textures and vertices are compared only after the game wrote their pages\n");
			}
		}
	}
	return g_ww_on;
}
/* 1: every page of [p, p + bytes) is watched and unwritten since gen (0: never clean) */
int h2n_ww_clean(const void *p, unsigned bytes, unsigned gen)
{
	DWORD first, last, i;
	if (!gen || !bytes || !ww_page(p, &first) || !ww_page((const char *)p + bytes - 1, &last) || last < first) return 0;
	for (i = first; i <= last; i++) if (g_ww_page_gen[i] > gen) return 0;
	return 1;
}
static int ww_pinned(DWORD page)
{
	LONG i, n = g_ww_pin_count;
	for (i = 0; i < n; i++)
		if (g_ww_pins[i].where && page >= g_ww_pins[i].first && page <= g_ww_pins[i].last)
		{
			/* still in flight? (the game's OVERLAPPED: Internal is STATUS_PENDING until Windows has written all of it) */
			if (g_ww_frame - g_ww_pins[i].frame < 2 || g_ww_pins[i].where->Internal == 0x103) return 1;
			g_ww_pins[i].where = NULL;
		}
	return 0;
}
/* make [p, p + bytes) read-only where it is open; returns the count to check against later (0: not watchable) */
unsigned h2n_ww_close(const void *p, unsigned bytes)
{
	DWORD first, last, i, run = 0, frame = g_ww_frame;
	unsigned gen;
	if (!bytes || !ww_page(p, &first) || !ww_page((const char *)p + bytes - 1, &last) || last < first) return 0;
	ww_lock();
	gen = (unsigned)InterlockedIncrement(&g_ww_gen);
	for (i = first; i <= last + 1; i++)
	{
		if (i <= last && g_ww_page_gen[i] == WW_OPEN && (int)(g_ww_hot_until[i] - frame) <= 0 && !ww_pinned(i))
		{ g_ww_page_gen[i] = gen; g_ww_closed_frame[i] = frame; run++; continue; }
		if (run) { ww_set(i - run, run, PAGE_READONLY); InterlockedIncrement(&g_ww_closes); run = 0; }
	}
	ww_unlock();
	return gen;
}
/* Windows is about to write [p, p + bytes) (a file read): open it, and mark it written */
void h2n_ww_open(void *p, unsigned bytes, OVERLAPPED *in_flight)
{
	DWORD first, last, i, n = 0;
	if (g_ww_on <= 0 || !bytes || !ww_page(p, &first) || !ww_page((const char *)p + bytes - 1, &last) || last < first) return;
	ww_lock();
	for (i = first; i <= last; i++) if (g_ww_page_gen[i] != WW_OPEN) { g_ww_page_gen[i] = WW_OPEN; n++; }
	if (n) { ww_set(first, last - first + 1, PAGE_READWRITE); InterlockedIncrement(&g_ww_opens_read); }
	if (in_flight)
	{
		LONG k, count = g_ww_pin_count;
		for (k = 0; k < count && g_ww_pins[k].where; k++) {}
		if (k < 64)
		{
			g_ww_pins[k].first = first; g_ww_pins[k].last = last; g_ww_pins[k].frame = g_ww_frame; g_ww_pins[k].where = in_flight;
			if (k == count) InterlockedExchange(&g_ww_pin_count, count + 1);
		}
		else for (i = first; i <= last; i++) g_ww_hot_until[i] = g_ww_frame + 600;    /* (no room to follow it: left open ~10 s) */
	}
	ww_unlock();
}
void h2n_ww_frame(void) { g_ww_frame++; }
void h2n_ww_report(unsigned *faults, unsigned *closes, unsigned *reads)
{
	{
		char text[400]; int n = 0, k;
		ww_lock();
		for (k = 0; k < 16 && g_ww_eip[k]; k++) { if (g_ww_eip_count[k] >= 8) n += snprintf(text + n, sizeof(text) - n, " %08lx:%lu", (unsigned long)g_ww_eip[k], (unsigned long)g_ww_eip_count[k]); g_ww_eip[k] = 0; g_ww_eip_count[k] = 0; }
		ww_unlock();
		if (n) h2n_log("       write watching: writes caught at%s\n", text);
	}
	*faults = (unsigned)InterlockedExchange(&g_ww_faults, 0); *closes = (unsigned)InterlockedExchange(&g_ww_closes, 0); *reads = (unsigned)InterlockedExchange(&g_ww_opens_read, 0);
}
