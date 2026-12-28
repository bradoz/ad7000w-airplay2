/* keeper: process 1 of the modern system, and the one that keeps the watchdog quiet.
     keeper                 (as process 1) refresh the watchdog until the deadline passes; collect ended processes
     keeper SECONDS         set the deadline: that long after the start
     keeper +SECONDS        that long from now
     keeper updater | restart     at once, to Philips' updater or into the installed system
   After the deadline the chip resets and the updater starts, as after any crash. This program stays in memory as a whole,
   so it works on while the flash with all other programs is being written. */
#include <fcntl.h>
#include <linux/reboot.h>
#include <linux/watchdog.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#define FILE_NAME "/tmp/deadline"

static long up(void) { struct timespec t; clock_gettime(CLOCK_BOOTTIME, &t); return t.tv_sec; }

static void keep(void)
{
	long deadline = 90;
	int dog, seconds = 10;

	mlockall(MCL_CURRENT | MCL_FUTURE);
	dog = open("/dev/watchdog", O_WRONLY | O_CLOEXEC);
	ioctl(dog, WDIOC_SETTIMEOUT, &seconds);
	for (;;) {
		char b[16] = "";
		int f = open(FILE_NAME, O_RDONLY | O_CLOEXEC);
		if (f >= 0) {
			if (read(f, b, sizeof b - 1) > 0 && strchr(b, '\n')) deadline = atol(b);
			close(f);
		}
		if (up() < deadline) ioctl(dog, WDIOC_KEEPALIVE, 0);
		while (waitpid(-1, 0, WNOHANG) > 0) ;
		sleep(2);
	}
}

int main(int argc, char **argv)
{
	char b[16];
	if (getpid() == 1) keep();
	if (argc < 2) return 1;
	if (!strcmp(argv[1], "updater"))
		return syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART2, "updater");
	if (!strcmp(argv[1], "restart"))
		return syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2, LINUX_REBOOT_CMD_RESTART, 0);
	int n = sprintf(b, "%ld\n", atol(argv[1]) + (argv[1][0] == '+' ? up() : 0));
	int f = open(FILE_NAME ".new", O_WRONLY | O_CREAT | O_TRUNC, 0600);
	return f < 0 || write(f, b, n) != n || rename(FILE_NAME ".new", FILE_NAME);
}
