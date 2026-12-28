/* settings load           print the saved settings (text); 1 if there are none
   settings save FILE      save FILE's text, at most 16 KB
   settings erase          forget everything
   They are in two blocks of the flash that the stock firmware leaves blank and that an update from Linux does not touch (Philips' may). Each save goes to the
   block with the older copy, its header last, so a power cut leaves the other copy. A block with foreign contents is never
   touched. All other programs stand still for the second or two of writing, because they run from the same chip. */
#define _GNU_SOURCE
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#define NOR_FIRST 0x760000u
#define NOR_END   0x780000u
#include "nor.h"
#define SLOTS 2
#define MOST 16384
#define MAGIC 0x54455337u	/* "7SET" */

struct head { unsigned magic, number, length, sum; };
union slot { struct head h; unsigned short w[WORDS]; unsigned char b[BLOCK]; };
static union slot s, t;

static unsigned crc(const unsigned char *p, unsigned n)
{
	unsigned c = ~0u;
	while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = c >> 1 ^ (-(c & 1) & 0xEDB88320); }
	return ~c;
}
/* 0 blank, 1 ours but no good, 2 good, -1 something else */
static int look(int n, union slot *to)
{
	vu16 *b = map(NOR_FIRST + n * BLOCK);
	int blank = 1;
	for (unsigned i = 0; i < WORDS; i++) blank &= (to->w[i] = b[i]) == 0xFFFF;
	munmap((void *)b, BLOCK);
	if (blank) return 0;
	if (to->h.magic == MAGIC && to->h.length <= MOST && crc(to->b + 16, to->h.length) == to->h.sum) return 2;
	/* an interrupted save has no magic yet, but its header area is blank */
	return to->h.magic == MAGIC || (to->h.magic & to->h.number & to->h.length & to->h.sum) == ~0u ? 1 : -1;
}
static int newest(int state[SLOTS])
{
	unsigned number[SLOTS] = {0};
	for (int i = 0; i < SLOTS; i++) if ((state[i] = look(i, &t)) == 2) number[i] = t.h.number;
	/* beside a good copy, anything is a save or an erase that was cut short */
	for (int i = 0; i < SLOTS; i++) if (state[i] == 2 && state[!i] < 0) state[!i] = 1;
	if (state[0] == 2 && state[1] == 2) return (int)(number[1] - number[0]) > 0;
	return state[0] == 2 ? 0 : state[1] == 2 ? 1 : -1;
}
static int write_slot(int n)
{
	unsigned at = NOR_FIRST + n * BLOCK;
	for (int k = 0; k < 3; k++)
		if (!erase(at) && !program(at, s.w, 8, (16 + s.h.length + 1) / 2) && !program(at, s.w, 0, 8)) return 0;
	return 1;
}

int main(int argc, char **argv)
{
	int state[SLOTS], bad = 0;
	setbuf(stdout, 0);
	if (argc < 2 || !nor_open()) { fprintf(stderr, "settings: cannot use the flash\n"); return 2; }
	int last = newest(state);
	if (!strcmp(argv[1], "load")) {
		if (last < 0) return 1;
		look(last, &t);
		for (unsigned n = 0; n < t.h.length;) {
			int r = write(1, t.b + 16 + n, t.h.length - n);
			if (r <= 0) return 2;
			n += r;
		}
		return 0;
	}
	int save = argc == 3 && !strcmp(argv[1], "save");
	if (!save && strcmp(argv[1], "erase")) return 2;
	memset(&s, 0xFF, sizeof s);
	if (save) {
		int f = open(argv[2], O_RDONLY), n = f < 0 ? -1 : read(f, s.b + 16, MOST + 1);
		if (n < 0 || n > MOST) { fprintf(stderr, "settings: cannot read it, or too long\n"); return 2; }
		s.b[16 + n] = 0xFF;
		if (last >= 0) {
			look(last, &t);
			if (t.h.length == (unsigned)n && !memcmp(t.b + 16, s.b + 16, n)) return 0;	/* nothing new: spare the flash */
		}
		s.h = (struct head){MAGIC, last < 0 ? 1 : t.h.number + 1, n, crc(s.b + 16, n)};
	}
	int to = last < 0 ? 0 : !last;
	if (state[to] < 0 || (!save && state[!to] < 0)) { fprintf(stderr, "settings: something else is stored there\n"); return 2; }
	if (mlockall(MCL_CURRENT | MCL_FUTURE)) { perror("settings"); return 2; }
	sigset_t all;
	sigfillset(&all);
	sigprocmask(SIG_BLOCK, &all, 0);	/* the end of a login must not leave the others standing */
	kill(-1, SIGSTOP);			/* not process 1, which feeds the watchdog */
	usleep(50000);				/* a read of the flash on its way */
	if (!nor_known()) bad = 1;
	else if (save) bad = write_slot(to);
	else for (int i = 0; i < SLOTS; i++) if (state[i]) bad |= erase(NOR_FIRST + i * BLOCK);
	kill(-1, SIGCONT);
	if (save && !bad) bad = look(to, &t) != 2 || newest(state) != to;
	if (bad) fprintf(stderr, "settings: writing failed; the copy before is still there\n");
	return bad ? 2 : 0;
}
