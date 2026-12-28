/* Erasing and writing the speaker's flash chip. Before including it, define NOR_FIRST and NOR_END: nothing outside can be
   written. While it works, the chip answers all reads with its state, so no other program may use the file system there. */
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
typedef volatile unsigned short vu16;
#define BLOCK 0x10000u
#define WORDS (BLOCK / 2)
static int fd;
static vu16 *cmd;

static vu16 *map(unsigned at)
{
	void *p = mmap(0, BLOCK, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x40000000 + at);
	if (p == MAP_FAILED) { perror("mmap"); _exit(1); }
	return p;
}
static void reset(void) { cmd[0] = 0xF0; usleep(10); }
static void unlock(void) { cmd[0x555] = 0xAA; cmd[0x2AA] = 0x55; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static int erase(unsigned at)
{
	if (at < NOR_FIRST || at >= NOR_END || at % BLOCK) return 1;
	vu16 *b = map(at);
	double end = now() + 10;
	unlock(); cmd[0x555] = 0x80; unlock(); b[0] = 0x30;
	usleep(1000);
	while (b[0] != 0xFFFF && now() < end) usleep(2000);
	reset();
	int bad = 0;
	for (unsigned i = 0; i < WORDS; i++) bad |= b[i] != 0xFFFF;
	munmap((void *)b, BLOCK);
	return bad;
}
static int program(unsigned at, const unsigned short *d, unsigned from, unsigned to)
{
	if (at < NOR_FIRST || at >= NOR_END || at % BLOCK || to > WORDS) return 1;
	vu16 *b = map(at);
	int bad = 0;
	for (unsigned i = from; i < to && !bad; i++) {
		if (d[i] == 0xFFFF) continue;
		unlock(); cmd[0x555] = 0xA0; b[i] = d[i];
		unsigned n = 0;
		while (b[i] != d[i]) if (++n > 200000) { bad = 1; break; }	/* 10-300 us is normal */
	}
	reset();
	for (unsigned i = from; i < to; i++) bad |= b[i] != d[i];
	munmap((void *)b, BLOCK);
	return bad;
}
/* d 0: is it blank? */
static int differs(unsigned at, const void *d)
{
	vu16 *b = map(at);
	const unsigned short *s = d;
	int r = 0;
	for (unsigned i = 0; i < WORDS && !r; i++) r = b[i] != (s ? s[i] : 0xFFFF);
	munmap((void *)b, BLOCK);
	return r;
}

/* Must come first. Only one program at a time gets past this: two that stop all others would stop each other for good. The
   lock goes when the program ends. */
static int nor_open(void)
{
	int lock = open("/tmp/flash.lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (lock < 0 || flock(lock, LOCK_EX)) { perror("flash.lock"); return 0; }
	fd = open("/dev/mem", O_RDWR | O_SYNC);
	if (fd < 0) return 0;
	cmd = map(0);
	return 1;
}
/* Is it the chip we know? For some microseconds nothing else can be read from it. */
static int nor_known(void)
{
	reset(); cmd[0x55] = 0x98;
	int ok = cmd[0x10] == 'Q' && cmd[0x11] == 'R' && cmd[0x12] == 'Y' && cmd[0x27] == 23;
	reset();
	return ok;
}
