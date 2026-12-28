/* Unpacks the kernel, puts everything in place and starts Linux. Runs at 0x60F00000. */
typedef unsigned u32;
int tinf_uncompress(void *dest, unsigned *dest_len, const void *source, unsigned source_len);
extern u32 header[6];

#define IMAGE    0x60008000u
#define KERNEL   0x60008000u
#define PACKED   0x60800000u		/* the compressed kernel while it is unpacked */
#define INITRD   0x60B00000u
#define ATAGS    ((u32 *)0x60000100)
#define DTB_MAGIC 0xEDFE0DD0u		/* a modern kernel: its device tree, 4 KB, comes before the initramfs */
#define MEMORY   (15u << 20)		/* 16 would add 1 MB; built once, never run on the speaker */
#define REG(a)   (*(volatile u32 *)(a))

static const char cmdline[24] __attribute__((aligned(4))) = "console=ttyS1,115200";

void feed(void) { REG(0xFFFF0210) = 0; }	/* refresh the watchdog; also called by the unpacker, every 16384 symbols */

static void copy(u32 to, u32 from, u32 n)
{
	u32 *d = (u32 *)to, *s = (u32 *)from;
	for (n = (n + 3) / 4; n--; *d++ = *s++)
		if (!(n & 0xfff)) feed();
}

static u32 adler(const unsigned char *p, u32 n)
{
	u32 a = 1, b = 0;
	while (n) {
		u32 k = n < 5552 ? n : 5552;
		n -= k;
		while (k--) { a += *p++; b += a; }
		a %= 65521; b %= 65521;
		feed();
	}
	return b << 16 | a;
}

void boot(void)
{
	u32 len = header[2], *t = ATAGS;

	copy(PACKED, IMAGE + header[0], header[1]);
	copy(INITRD, IMAGE + header[4], header[5]);
	if (tinf_uncompress((void *)KERNEL, &len, (void *)PACKED, header[1]) || len != header[2]
	    || adler((void *)KERNEL, len) != header[3])
		for (;;) ;			/* the watchdog returns us to the updater */

	*t++ = 5; *t++ = 0x54410001; *t++ = 0; *t++ = 4096; *t++ = 0;
	*t++ = 4; *t++ = 0x54410002; *t++ = MEMORY; *t++ = 0x60000000;
	*t++ = 4; *t++ = 0x54420005; *t++ = INITRD; *t++ = header[5];
	*t++ = 8; *t++ = 0x54410009; copy((u32)t, (u32)cmdline, sizeof cmdline); t += 6;
	*t++ = 0; *t++ = 0;
	t = REG(INITRD) == DTB_MAGIC ? (u32 *)INITRD : ATAGS;
	feed();
	__asm__ volatile(
		"mov r0, #0\n mcr p15, 0, r0, c7, c5, 0\n mcr p15, 0, r0, c7, c10, 4\n"
		"mov r1, %1\n mov r2, %2\n mov pc, %0"
		: : "r"(KERNEL), "r"(0x270F), "r"(t) : "r0", "r1", "r2");
	for (;;) ;
}
void *memset(void *d, int c, unsigned n) { unsigned char *p = d; while (n--) *p++ = c; return d; }
void *memcpy(void *d, const void *s, unsigned n) { unsigned char *p = d; const unsigned char *q = s; while (n--) *p++ = *q++; return d; }
