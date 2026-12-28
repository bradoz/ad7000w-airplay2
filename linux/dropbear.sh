#!/bin/sh
# Build the speaker's SSH server on Linux or WSL: ./dropbear.sh SOURCE OUT. SOURCE is an unpacked dropbear-2026.95 from
# https://matt.ucc.asn.au/dropbear/releases/. Needs what ../airplay/setup.sh installs.
# Server only, modern algorithms only, no forwarding of any kind: it opens a shell and runs commands, nothing else.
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
cp -r "$1" "$B/src"; cd "$B/src"
cat > localoptions.h <<EOF
#define DROPBEAR_SVR_PASSWORD_AUTH 1
#define DROPBEAR_SVR_PUBKEY_AUTH 1
#define DROPBEAR_CLIENT 0
#define DROPBEAR_RSA 0
#define DROPBEAR_DSS 0
#define DROPBEAR_ECDSA 0
#define DROPBEAR_ED25519 1
#define DROPBEAR_SK_KEYS 0
#define DROPBEAR_DH_GROUP14_SHA256 0
#define DROPBEAR_DH_GROUP14_SHA1 0
#define DROPBEAR_ECDH 0
#define DROPBEAR_CURVE25519 1
#define DROPBEAR_AES128 0
#define DROPBEAR_AES256 0
#define DROPBEAR_CHACHA20POLY1305 1
#define DROPBEAR_SHA1_HMAC 0
#define DROPBEAR_SVR_LOCALTCPFWD 0
#define DROPBEAR_SVR_REMOTETCPFWD 0
#define DROPBEAR_SVR_LOCALSTREAMFWD 0
#define DROPBEAR_SVR_REMOTESTREAMFWD 0
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_X11FWD 0
#define DROPBEAR_SFTPSERVER 0
#define INETD_MODE 0
#define DO_MOTD 0
#define MAX_UNAUTH_PER_IP 2
#define MAX_UNAUTH_CLIENTS 4
#define MAX_AUTH_TRIES 4
#define DEFAULT_IDLE_TIMEOUT 0
#define DEFAULT_PATH "/bin:/sbin"
#define DEFAULT_ROOT_PATH "/bin:/sbin"
#define DEFAULT_RECV_WINDOW 65536
EOF
./configure --host=arm-linux-musleabi --enable-static --enable-bundled-libtom --disable-zlib --disable-pam --disable-syslog \
	--disable-lastlog --disable-utmp --disable-utmpx --disable-wtmp --disable-wtmpx --disable-loginfunc --disable-harden \
	CC="$B/cc" AR=llvm-ar RANLIB=llvm-ranlib STRIP=llvm-strip CFLAGS="-Os -ffunction-sections -fdata-sections -fstack-protector-strong" \
	LDFLAGS="-static -Wl,--gc-sections" > "$B/configure.log" 2>&1 || { tail -20 "$B/configure.log"; exit 1; }
make -j"$(nproc)" PROGRAMS=dropbear STATIC=1 > "$B/log" 2>&1 || { grep -E "error|undefined|rror:" -A3 "$B/log" | head -30; exit 1; }
llvm-strip -s dropbear -o "$OUT"
rm -r "$B"
