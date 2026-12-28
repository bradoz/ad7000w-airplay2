#!/bin/sh
# Build the receiver on Linux (or WSL): ./build.sh OUT. Needs rustup, clang, lld, and musl 1.2.5 installed for ARMv5
# in $SYSROOT (its headers plus the kernel's; see README.md).
set -e
cd "$(dirname "$0")"
sh library.sh
SYSROOT=${SYSROOT:-$HOME/sys}
W=${CARGO_TARGET_DIR:-$PWD/target}; mkdir -p "$W"; export CARGO_TARGET_DIR="$W"
cat > "$W/arm-cc" <<EOF
#!/bin/sh
exec clang --target=armv5te-linux-musleabi -march=armv5te -mfloat-abi=soft --sysroot=$SYSROOT -fuse-ld=lld -Wno-unused-command-line-argument "\$@"
EOF
chmod +x "$W/arm-cc"
export CC_armv5te_unknown_linux_musleabi="$W/arm-cc" AR_armv5te_unknown_linux_musleabi=llvm-ar
export CARGO_TARGET_ARMV5TE_UNKNOWN_LINUX_MUSLEABI_LINKER="$W/arm-cc"
cargo build --profile module --target armv5te-unknown-linux-musleabi -Zbuild-std=std,panic_abort -Zbuild-std-features=
cp "$W/armv5te-unknown-linux-musleabi/module/airplay" "$1"
ls -l "$1"
