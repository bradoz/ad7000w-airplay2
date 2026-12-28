/* Atomic helpers the compiler asks for on ARMv5, built on the kernel's own compare-and-swap at 0xffff0fc0. */
typedef int (*cas_t)(int, int, volatile int *);
#define kcas ((cas_t)0xffff0fc0)
int cas4(volatile int *p, int o, int n) __asm__("__sync_val_compare_and_swap_4");
int cas4(volatile int *p, int o, int n) { int c; do { c = *p; if (c != o) return c; } while (kcas(o, n, p)); return o; }
static int sub(volatile unsigned char *p, int o, int n, int any)
{
	volatile int *w = (volatile int *)((unsigned)p & ~3u);
	int s = 8 * ((unsigned)p & 3), v, b;
	do {
		v = *w; b = (v >> s) & 255;
		if (!any && b != (o & 255)) return b;
	} while (kcas(v, (v & ~(255 << s)) | ((n & 255) << s), w));
	return b;
}
int cas1(volatile unsigned char *p, int o, int n) __asm__("__sync_val_compare_and_swap_1");
int cas1(volatile unsigned char *p, int o, int n) { return sub(p, o, n, 0); }
int xchg1(volatile unsigned char *p, int n) __asm__("__sync_lock_test_and_set_1");
int xchg1(volatile unsigned char *p, int n) { return sub(p, 0, n, 1); }
