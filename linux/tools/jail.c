/* jail receiver|wifi PROGRAM [ARGUMENTS...]: run PROGRAM as a user of its own, with as few rights as it can do with.
     receiver   user 100, no capabilities; may use the sound output. High priority, and the first to go when memory runs out
     wifi       user 101, only CAP_NET_ADMIN and CAP_NET_RAW
   It can never get more rights again, not by starting other programs either. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <grp.h>
#include <linux/capability.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#define SOUND "/dev/snd/pcmC0D0p"

static int fail(const char *what) { perror(what); return 126; }

int main(int argc, char **argv)
{
	int receiver = argc > 2 && !strcmp(argv[1], "receiver"), id = receiver ? 100 : 101;
	unsigned keep = receiver ? 0 : 1u << CAP_NET_ADMIN | 1u << CAP_NET_RAW;
	struct rlimit none = {0, 0}, files = {64, 64};
	struct __user_cap_header_struct h = {_LINUX_CAPABILITY_VERSION_3, 0};
	struct __user_cap_data_struct d[2] = {{keep, keep, keep}, {0, 0, 0}};

	if (argc < 3 || (!receiver && strcmp(argv[1], "wifi"))) { fprintf(stderr, "jail receiver|wifi PROGRAM ...\n"); return 2; }
	if (receiver) {
		int f = open("/proc/self/oom_score_adj", O_WRONLY);
		if (f >= 0) { write(f, "500", 3); close(f); }
		setpriority(PRIO_PROCESS, 0, -15);
		if (chown(SOUND, 0, id) || chmod(SOUND, 0660)) perror(SOUND);
	}
	setrlimit(RLIMIT_CORE, &none);
	setrlimit(RLIMIT_NOFILE, &files);
	for (int c = 0; c < 64; c++)
		if ((c > 31 || !(keep >> c & 1)) && prctl(PR_CAPBSET_READ, c) == 1 && prctl(PR_CAPBSET_DROP, c)) return fail("bounding set");
	if (prctl(PR_SET_KEEPCAPS, 1) || setgroups(0, 0) || setresgid(id, id, id) || setresuid(id, id, id)) return fail("user");
	if (syscall(SYS_capset, &h, d)) return fail("capset");
	for (int c = 0; c < 32; c++)
		if (keep >> c & 1 && prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, c, 0, 0)) return fail("ambient");
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return fail("no_new_privs");
	if (chdir("/")) return fail("/");
	execvp(argv[2], argv + 2);
	return fail(argv[2]);
}
