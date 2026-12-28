#!/bin/sh
# Build the speaker's BusyBox on Linux or WSL: ./busybox.sh SOURCE OUT. SOURCE is an unpacked busybox-1.36.1
# (sha256 of the .tar.bz2: b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314). Needs what
# ../airplay/setup.sh installs. Only what the start-up scripts and maintenance use.
# FEATURE_CMDLINE_MODULE_OPTIONS matters: without it insmod drops "macaddr=" without a word.
set -e
SYSROOT=${SYSROOT:-$HOME/sys}
OUT=$(realpath -m "$2")
B=$(mktemp -d)
# the compiler's helper functions (division and so on) come from Rust's library for the same processor
RT=$(ls "$(rustc +nightly-2026-10-20 --print sysroot)"/lib/rustlib/armv5te-unknown-linux-musleabi/lib/libcompiler_builtins-*.rlib)
EH=$(llvm-nm "$RT" 2>/dev/null | grep -o "[^ ]*rust_eh_personality" | sort -u | head -1)
cat > "$B/cc" <<EOF
#!/bin/sh
T="clang --target=armv5te-linux-musleabi -march=armv5te -mtune=arm926ej-s -mfloat-abi=soft --sysroot=$SYSROOT -Wno-ignored-optimization-argument -Wno-unused-command-line-argument"
case " \$* " in *" -c "*|*" -E "*|*" -S "*|*" --version "*|*" -v "*|*" -print"*) exec \$T "\$@";; esac
L=$SYSROOT/lib
exec \$T -fuse-ld=lld -nostdlib \$L/crt1.o \$L/crti.o $B/nounwind.o "\$@" -L\$L -lc $RT -Wl,--defsym=$EH=0 -lc \$L/crtn.o
EOF
chmod +x "$B/cc"
# that library mentions the exception handler, which nothing here uses
echo 'void __aeabi_unwind_cpp_pr0(void) {} void __aeabi_unwind_cpp_pr1(void) {}' > "$B/nounwind.c"
"$B/cc" -c -Os "$B/nounwind.c" -o "$B/nounwind.o"
cd "$1"
make -s allnoconfig > /dev/null
for o in STATIC LFS INCLUDE_SUSv2 FEATURE_FANCY_TAIL LONG_OPTS SHOW_USAGE FEATURE_COMPRESS_USAGE BUSYBOX FEATURE_INSTALLER PLATFORM_LINUX UNIX98_PTYS FEATURE_DEVPTS \
	FEATURE_EDITING ASH ASH_ECHO ASH_PRINTF ASH_TEST ASH_JOB_CONTROL ASH_CMDCMD ASH_OPTIMIZE_FOR_SIZE SH_IS_ASH SH_MATH_SUPPORT \
	FEATURE_SH_MATH FEATURE_SH_MATH_64 FEATURE_SH_STANDALONE \
	CAT CHMOD CHOWN CP CUT DATE DD DF ECHO HEAD LN LS MKDIR MD5SUM MV PRINTF RM SLEEP SORT TAIL TEST TOUCH TR TRUE FALSE UNAME WC STTY \
	FEATURE_LS_FILETYPES FEATURE_LS_SORTFILES FEATURE_LS_TIMESTAMPS FEATURE_HUMAN_READABLE FEATURE_FANCY_SLEEP \
	AWK GREP SED FIND FEATURE_FIND_TYPE FEATURE_FIND_XDEV XARGS SETSID \
	MOUNT FEATURE_MOUNT_FLAGS UMOUNT DMESG INSMOD FEATURE_CMDLINE_MODULE_OPTIONS RMMOD LSMOD DEVMEM HEXDUMP \
	IFCONFIG FEATURE_IFCONFIG_STATUS FEATURE_IFCONFIG_HW ROUTE PING FEATURE_FANCY_PING UDHCPC NC NC_SERVER NETSTAT TELNETD FEATURE_TELNETD_STANDALONE \
	FREE KILL KILLALL PIDOF PS UPTIME; do
	sed -i "s/^# CONFIG_$o is not set/CONFIG_$o=y/" .config
done
yes '' | make -s oldconfig > /dev/null 2>&1 || true
make -s -j"$(nproc)" CC="$B/cc" LD=ld.lld AR=llvm-ar NM=llvm-nm STRIP=llvm-strip OBJCOPY=llvm-objcopy HOSTCC=gcc busybox_unstripped 2> "$B/log" || { grep -E "error|undefined" "$B/log" | head -20; exit 1; }
llvm-strip -s busybox_unstripped -o "$OUT"
rm -r "$B"
ls -l "$OUT"
