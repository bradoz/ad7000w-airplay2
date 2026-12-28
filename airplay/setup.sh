#!/bin/sh
# Prepare a fresh Ubuntu 24.04 (WSL is fine) for build.sh: tools, the Rust toolchain, and musl for ARMv5 in ~/sys.
# Run as root.
set -e
apt-get update -qq
apt-get install -y -qq build-essential clang lld llvm perl git curl linux-libc-dev-armel-cross
cd "$HOME"
curl -sSf https://static.rust-lang.org/rustup/dist/x86_64-unknown-linux-gnu/rustup-init -o rustup-init
curl -sSf https://static.rust-lang.org/rustup/dist/x86_64-unknown-linux-gnu/rustup-init.sha256 -o rustup-init.sha
[ "$(sha256sum < rustup-init | cut -c1-64)" = "$(cut -c1-64 rustup-init.sha)" ]
chmod +x rustup-init
./rustup-init -y -q --profile minimal --default-toolchain nightly-2026-10-20 -c rust-src -t armv5te-unknown-linux-musleabi
curl -sSfL https://deb.debian.org/debian/pool/main/m/musl/musl_1.2.5.orig.tar.gz -o musl.tgz
echo "a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4  musl.tgz" | sha256sum -c
tar xzf musl.tgz
cd musl-1.2.5
CC="clang --target=armv5te-linux-musleabi -march=armv5te -mfloat-abi=soft" AR=llvm-ar RANLIB=llvm-ranlib LIBCC=" " \
	./configure --target=arm-linux-musleabi --prefix="$HOME/sys" --disable-shared
make -j"$(nproc)" && make install
for d in linux asm asm-generic; do ln -sfn /usr/arm-linux-gnueabi/include/$d "$HOME/sys/include/$d"; done
