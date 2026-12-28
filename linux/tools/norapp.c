/* norapp FILE [write [restart]]     make the application area of the flash (0x1C0000-0x71FFFF) equal to FILE, from its start.
   Without `write` it only counts the blocks that differ. FILE comes from appimage.py, whole or cut
   at a block boundary; what follows it in the area becomes blank.
   Order: the first block, which holds the header, is erased first and written last, its header at the very end. So until all
   is done the application is invalid and the speaker would start its updater, not a half-written system.
   With `restart` all other programs are stopped first, because the modern system runs from the flash that is written here, and
   the speaker restarts at the end: into the new system, or after a failure into the updater. Copy this program to /tmp first.
   Can be run again after a failure, as long as Linux keeps running. The bootloaders are out of its reach. */
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <unistd.h>
#define APP 0x1C0000u
#define END 0x720000u
#define NOR_FIRST APP
#define NOR_END END
#include "nor.h"

static const unsigned char *data;
static int n;
static const void *want(int i) { return i < n ? data + i * BLOCK : 0; }

static int write_all(void)
{
	const int all = (END - APP) / BLOCK;
	double t = now();
	int ok;
	for (int k = 0; k < 3; k++) if (!(ok = !erase(APP))) printf("first block: erase again\n"); else break;
	if (!ok) { printf("cannot erase the first block: stop\n"); return 1; }
	for (int i = 1; i < all; i++) {
		unsigned at = APP + i * BLOCK;
		const unsigned short *s = want(i);
		if (!differs(at, s)) continue;
		for (int k = 0; ; k++) {
			if (!erase(at) && (!s || !program(at, s, 0, WORDS))) break;
			printf("block %06x: again\n", at); fflush(stdout);
			if (k == 3) { printf("block %06x: FAILED\n", at); return 1; }
		}
		if (i % 8 == 0) { printf("%d/%d, %.0f s\n", i, all, now() - t); fflush(stdout); }
	}
	const unsigned short *s = want(0);
	if (program(APP, s, 64, WORDS) || program(APP, s, 0, 64)) { printf("first block: FAILED, run again\n"); return 1; }
	for (int i = 0; i < all; i++) if (differs(APP + i * BLOCK, want(i))) { printf("compare: FAILED at %d\n", i); return 1; }
	printf("written and compared in %.0f s\n", now() - t);
	return 0;
}

int main(int argc, char **argv)
{
	int chip = nor_open() && nor_known(), f = argc > 1 ? open(argv[1], O_RDONLY) : -1, todo = 0;
	off_t size = f < 0 ? 0 : lseek(f, 0, SEEK_END);
	if (size < BLOCK || size % BLOCK || size > END - APP) { printf("bad file: stop\n"); return 1; }
	data = mmap(0, size, PROT_READ, MAP_SHARED, f, 0);
	if (data == MAP_FAILED || memcmp(data + 0x30, "MetaInfo", 8)) { printf("not an application area: stop\n"); return 1; }
	if (!chip) { printf("not the chip expected: stop\n"); return 1; }
	n = size / BLOCK;
	for (int i = 0; i < (int)((END - APP) / BLOCK); i++) todo += differs(APP + i * BLOCK, want(i));
	printf("%d of %d blocks differ\n", todo, (int)((END - APP) / BLOCK)); fflush(stdout);
	if (!todo || argc < 3 || strcmp(argv[2], "write")) return 0;
	int alone = argc > 3 && !strcmp(argv[3], "restart");
	if (alone) {
		if (mlockall(MCL_CURRENT | MCL_FUTURE)) { perror("mlockall"); return 1; }
		printf("writing; restart in about a minute\n"); fflush(stdout);
		sleep(1);
		int nul = open("/dev/null", O_WRONLY);	/* whoever reads our output is about to stop */
		dup2(nul, 1); dup2(nul, 2);
		kill(-1, SIGSTOP);
	}
	int r = write_all();
	if (alone) reboot(RB_AUTOBOOT);	/* an incomplete application makes the preloader start the updater */
	return r;
}
