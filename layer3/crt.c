/* H2Classic: C++ runtime helpers the SDK compiler's code expects by name */
#include "h2n.h"
#include <malloc.h>
#include <emmintrin.h>
/* memcmp, for the layer and the game alike: the toolchain's own (zig's compiler_rt) compares one byte at a time, and the
   picture code's checks of what changed (the vertex cache's copies, the render thread's copies of the constants and the
   vertex program, the shader lookups) went through it - a sixth of the game's thread and an eighth of the render
   thread in a profile (scripts/profile.py). 16 bytes a step here (SSE2); the result is the same: the difference of the
   first two bytes that differ, as unsigned chars. */
int __cdecl memcmp(const void *a, const void *b, size_t n)
{
	const unsigned char *p = (const unsigned char *)a, *q = (const unsigned char *)b;
	while (n >= 16)
	{
		unsigned m = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_loadu_si128((const __m128i *)p), _mm_loadu_si128((const __m128i *)q)));
		if (m != 0xffffu) { unsigned i = (unsigned)__builtin_ctz(~m); return (int)p[i] - (int)q[i]; }
		p += 16; q += 16; n -= 16;
	}
	while (n >= 4)
	{
		unsigned x, y;
		__builtin_memcpy(&x, p, 4); __builtin_memcpy(&y, q, 4);
		if (x != y) break;
		p += 4; q += 4; n -= 4;
	}
	for (; n; n--, p++, q++) if (*p != *q) return (int)*p - (int)*q;
	return 0;
}
int __cdecl bcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n) != 0; }   /* (what the compiler may make of memcmp(...) == 0) */
/* every block the layer hands the game is 16-byte aligned and zeroed: Havok carves its own blocks out of what it is
   given and reads them with aligned SSE instructions, as it can on the console */
void *__cdecl h2n_calloc(unsigned size)
{
	void *p = _aligned_malloc(size ? size : 1, 16);
	if (p) memset(p, 0, size ? size : 1);
	return p;
}
void __cdecl h2n_free(void *address) { if (address) _aligned_free(address); }
void *__cdecl h2n_new(unsigned size) __asm__("??2@YAPAXI@Z");
void *__cdecl h2n_new(unsigned size) { return h2n_calloc(size); }
void __cdecl h2n_delete(void *p) __asm__("??3@YAXPAX@Z");
void __cdecl h2n_delete(void *p) { h2n_free(p); }
typedef void (__thiscall *member_function)(void *);
void __stdcall h2n_vector_constructor(void *p, unsigned size, int count, member_function construct, member_function destruct)
	__asm__("??_L@YGXPAXIHP6EX0@Z1@Z");
void __stdcall h2n_vector_constructor(void *p, unsigned size, int count, member_function construct, member_function destruct)
{
	(void)destruct;
	for (int i = 0; i < count; i++) construct((char *)p + i * size);
}
void __stdcall h2n_vector_destructor(void *p, unsigned size, int count, member_function destruct) __asm__("??_M@YGXPAXIHP6EX0@Z@Z");
void __stdcall h2n_vector_destructor(void *p, unsigned size, int count, member_function destruct)
{
	for (int i = count - 1; i >= 0; i--) destruct((char *)p + i * size);
}
