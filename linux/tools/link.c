/* link: the module's side of the serial link to the main board (docs/main-board.md). Sets up the pins, answers the
   controller's requests and sends it messages. Commands come through the pipe /tmp/link, one per line:
     f REG B0 B1        two-byte message (hex); the value is also kept for direct reads
     v REG TEXT         text message, zero-terminated
     m REG TEXT         text message without the zero; ~ stands for a line end
     x REG B B B ...    message of any bytes (hex)
     k REG B0 B1 / t REG TEXT   only keep the value, no message
   What the controller writes goes to /tmp/link.log, and to the pipe /tmp/link.events as `REG B B ...` (hex bytes).
   The protocol and the FIFO rules follow zd1 (MIT licence,
   Copyright (c) 2026 Alex Pawlowski). */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef unsigned char u8;
typedef volatile unsigned vu;
static u8 *spi, *gpio, *pads, *tgen;
#define R(b, o) (*(vu *)((b) + (o)))
enum { CFG_SET = 0, CFG_CLR = 4, DIV = 8, NOP = 0xC, WD = 0x10, RXD = 0xE00, TXD = 0xE80, RXRST = 0xF00, TXRST = 0xF04,
	RXTHD = 0xF10, TXTHD = 0xF14, RXFILL = 0xF18, TXFREE = 0xF1C, TMTHD = 0xF24, FCFG_SET = 0xF30, FCFG_CLR = 0xF34 };
#define DEPTH 63

struct msg { u8 reg, wide; int len; u8 d[256]; };
static struct msg q[24], val[256];
static int qh, qn;
static u8 tx[1100];
static int txn, txp;
static FILE *logf;
static int events = -1;
static unsigned reads, writes, lines;

static void *map(int fd, unsigned at)
{
	void *p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)at);
	if (p == MAP_FAILED) { perror("link: mmap"); exit(1); }
	return p;
}

static void board(void)
{
	static const unsigned m[][2] = {{0, 0x102}, {4, 0x703}, {8, 0xF01}, {0xC, 0x706}, {0x10, 0x103}, {0x14, 0x207},
		{0x20, 0x20}, {0x24, 1}, {0x30, 0}};
	for (int c = 0; c < 16; c++)
		for (unsigned i = 0; i < sizeof m / sizeof *m; i++) R(pads, c * 0x100 + m[i][0]) = m[i][1];
	R(tgen, 0x28) = 0x00745048;	/* the clock gates stock has on, but the radio's (bit 19: its driver); writing only switches on */
	R(tgen, 0x40) = (R(tgen, 0x40) & 0x8000) | 0x200000;
	R(tgen, 0x50) = 0x3F;
	R(gpio, 0x40C) = 0x40; R(gpio, 0x408) = 0x1D00;	/* levels, then 6, 8, 10-12 become outputs */
	R(gpio, 0x404) = 0x1D40;

	const unsigned cfg = 0x5EF100;
	R(spi, CFG_CLR) = 1; R(spi, RXRST) = 0; R(spi, TXRST) = 0; R(spi, DIV) = 79998; R(spi, WD) = 0;
	R(spi, CFG_SET) = cfg; R(spi, CFG_CLR) = ~cfg; R(spi, NOP) = 0xFF; R(spi, CFG_SET) = 1;
	R(spi, TMTHD) = 0x10; R(spi, RXTHD) = 4; R(spi, TXTHD) = 0x3B; R(spi, FCFG_CLR) = ~0u; R(spi, FCFG_SET) = 1;
}

static void put(u8 b)
{
	if (txn + 2 > (int)sizeof tx) return;
	if (b == 0x27) { tx[txn++] = 0x27; tx[txn++] = 0x27; }
	else if (b == 0xFF) { tx[txn++] = 0x27; tx[txn++] = 1; }
	else tx[txn++] = b;
}

static void answer(const struct msg *m, int reg)
{
	put(m->wide ? 3 : 1); put(reg);
	if (m->wide) { put(m->len); put(m->len >> 8); }
	for (int i = 0; i < (m->wide ? m->len : 2); i++) put(m->d[i]);
}

static void request(int type, int reg, int b0, int b1, const u8 *d, int len)
{
	static const struct msg none;
	txn = txp = 0;
	if (type == 1 || type == 3) {
		if (logf && reads < 150) {
			struct timespec t;
			clock_gettime(CLOCK_MONOTONIC, &t);
			fprintf(logf, "%ld.%02ld read type %d reg %d\n", (long)t.tv_sec, t.tv_nsec / 10000000, type, reg);
			fflush(logf);
		}
		reads++;
		if (reg == 0 && qn) { answer(&q[qh], q[qh].reg); qh = (qh + 1) % 24; qn--; }
		else if (reg == 0) { struct msg e = none; e.wide = type == 3; answer(&e, 0); }
		else if (reg == 12) { struct msg e = none; e.wide = type == 3; e.len = 2; if (qn) e.d[0] = q[qh].reg; answer(&e, 12); }
		else { struct msg e = val[reg]; e.wide = type == 3; if (!e.len) e.len = type == 3 ? 0 : 2; answer(&e, reg); }
		return;
	}
	if (events >= 0 && reg != 69) {	/* 69: the same settings message again and again */
		char e[8 + 3 * 64];
		int n = sprintf(e, "%d", reg);
		if (type == 0) n += sprintf(e + n, " %02x %02x", b0, b1);
		for (int i = 0; i < len && i < 60; i++) n += sprintf(e + n, " %02x", d[i]);
		e[n++] = '\n';
		if (write(events, e, n) < 0) {}	/* full: nobody listens */
	}
	writes++;	/* stock sends no acknowledgement (its code and its log) */
	if (logf && lines++ < 3000) {
		struct timespec t;
		clock_gettime(CLOCK_MONOTONIC, &t);
		fprintf(logf, "%ld.%02ld write %d:", (long)t.tv_sec, t.tv_nsec / 10000000, reg);
		if (type == 0) fprintf(logf, " %02x %02x", b0, b1);
		for (int i = 0; i < len; i++) fprintf(logf, " %02x", d[i]);
		fprintf(logf, "\n");
		fflush(logf);
	}
}

static void receive(void)
{
	static u8 h[4], d[1100];
	static int n, left, len, esc;
	while (R(spi, RXFILL)) {
		u8 b = *(volatile u8 *)(spi + RXD);
		if (esc) { esc = 0; if (b == 1) b = 0xFF; }
		else if (b == 0xFF) continue;
		else if (b == 0x27) { esc = 1; continue; }
		if (left) {
			int k = len - left;
			if (k < (int)sizeof d) d[k] = b;
			if (--left == 0) request(2, h[1], 0, 0, d, len < (int)sizeof d ? len : (int)sizeof d);
			continue;
		}
		if (n == 0 && b > 3) continue;	/* not the start of a request */
		h[n++] = b;
		if (n < 4) continue;
		n = 0;
		if (h[0] == 2) {
			len = left = h[2] | h[3] << 8;
			if (len > 1029) len = left = 0;
			if (!len) request(2, h[1], 0, 0, d, 0);
		} else request(h[0], h[1], h[2], h[3], d, 0);
	}
}

static void w8(u8 b) { *(volatile u8 *)(spi + TXD) = b; }

static void feed(void)
{
	if (txp == 0 && txn && R(spi, TXFREE) >= DEPTH) w8(0xFF);
	while (txp < txn) {
		int room = R(spi, TXFREE);
		if (tx[txp] == 0x27) {		/* a pair goes in whole, behind enough queued bytes */
			int pad = 48 - (DEPTH - room);
			if (pad < 0) pad = 0;
			if (room < pad + 2) break;
			while (pad--) w8(0xFF);
			w8(tx[txp++]); w8(tx[txp++]);
		} else {
			if (!room) break;
			w8(tx[txp++]);
		}
	}
	R(gpio, qn ? 0x408 : 0x40C) = 0x40;
}

static void command(char *s)
{
	char c = *s, *e;
	struct msg m = {0};
	if (!c || s[1] != ' ') return;
	m.reg = strtoul(s + 2, &e, 10);
	if (c == 'v' || c == 't' || c == 'm') {
		if (*e == ' ') e++;
		m.wide = 1;
		for (; *e && m.len < 254; e++) {
			if (c == 'm' && *e == '~') { m.d[m.len++] = '\r'; m.d[m.len++] = '\n'; }
			else m.d[m.len++] = *e;
		}
		if (c != 'm') m.len++;
	} else {
		m.wide = c == 'x';
		while (m.len < 256) {
			char *o = e;
			unsigned v = strtoul(o, &e, 16);
			if (e == o) break;
			m.d[m.len++] = v;
		}
	}
	val[m.reg] = m;
	if (c == 'k' || c == 't') return;
	if (qn < 24) { q[(qh + qn) % 24] = m; qn++; }
	else if (logf) { fprintf(logf, "queue full\n"); fflush(logf); }
}

int main(void)
{
	static char buf[4096];
	int fd = open("/dev/mem", O_RDWR | O_SYNC), have = 0, tick = 0;
	if (fd < 0) return 1;
	spi = map(fd, 0xB1002000); pads = map(fd, 0xE0013000); tgen = map(fd, 0xE0007000); gpio = map(fd, 0xFFFF0000);
	logf = fopen("/tmp/link.log", "w");
	mkfifo("/tmp/link", 0600);
	mkfifo("/tmp/link.events", 0600);
	if (chown("/tmp/link", 0, 100) || chmod("/tmp/link", 0620)	/* the receiver's group, see jail.c */
	    || chown("/tmp/link.events", 0, 100) || chmod("/tmp/link.events", 0660)) perror("pipes");
	events = open("/tmp/link.events", O_RDWR | O_NONBLOCK);
	int in = open("/tmp/link", O_RDWR | O_NONBLOCK);	/* read-write: never at end of file */
	board();
	char init[][24] = {"k 17 21 00", "k 50 30 32", "t 56 0.0.0.0", "k 55 31 00", "k 59 30 00"};
	for (int i = 0; i < 5; i++) command(init[i]);
	for (;;) {
		receive();
		feed();
		int n = read(in, buf + have, sizeof buf - 1 - have);
		if (n > 0) {
			char *a = buf, *z;
			have += n; buf[have] = 0;
			while ((z = strchr(a, '\n'))) { *z = 0; command(a); a = z + 1; }
			have -= a - buf;
			memmove(buf, a, have);
			if (have == sizeof buf - 1) have = 0;
		}
		if (++tick % 200 == 0) {
			FILE *s = fopen("/tmp/link.state", "w");
			if (s) { fprintf(s, "reads %u writes %u queued %d\n", reads, writes, qn); fclose(s); }
		}
		usleep(2000);
	}
}
