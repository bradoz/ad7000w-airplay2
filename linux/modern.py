#!/usr/bin/env python3
"""Pack the modern kernel (../kernel) and its programs for the speaker. See ../docs/modern-kernel.md.

    python modern.py PARTS OUT --wifi FILE --identity FILE --ssh DIR [--telnet] [--install BASE.bcd] [--version N] [--args "..."]

PARTS holds boot.bin, Image, philips-ad7000w.dtb, busybox, wpa_supplicant, sulu-wlan.fw, keeper, link, norapp, jail,
settings, dropbear and airplay; make.py builds them. With --install, OUT is an image to install: BASE's settings and resources, and
our program as the application. Without it, OUT is a program for an emulator, with its root file system in memory.
--ssh is a folder with `host`, the speaker's own ed25519 key (ssh-keygen), and maybe `maintenance.pub`, a key that may log in.
--env FILE (../.env) adds SPEAKER_SSH_PASSWORD (only its hash goes into the image) and SPEAKER_SSH_PUBLIC_KEY. --telnet
opens the shell on port 23 to everybody in the network, for tests.
BASE and the result hold the Wi-Fi password: never publish them.
"""
import argparse
import re
import struct
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE.parent), str(HERE)]
import bcdtool  # noqa: E402
import preloader  # noqa: E402
import shadow  # noqa: E402
import sshkey  # noqa: E402
from cramfs import cramfs  # noqa: E402

IN_MEMORY = 0x60B00000 + 0x1000             # boot.c puts the device tree and what follows it there
IN_FLASH = 0x401C0000 + 0x80 + 0x2000       # the updater's header, then the stock preloader, then our program
# No job control: saving to flash stops all programs for a moment, and the shell would take the menu for suspended.
PROFILE = b"[ -t 0 ] && [ -t 1 ] && { set +m; menu && exit; }\n"
APPLETS = """ash awk cat chmod chown cp cut date dd devmem df dmesg echo false find free grep head hexdump ifconfig kill killall ln ls md5sum
mkdir mount mv nc netstat pidof ping printf ps rm route sed setsid sh sleep sort stty tail telnetd test touch tr true udhcpc
umount uname uptime wc xargs [""".split()


def set_args(dtb, args):
    """Replace the kernel command line; the device tree keeps its size, so there must be room in the original."""
    at = dtb.index(b"earlycon console=hvc0")
    room = struct.unpack_from(">I", dtb, at - 8)[0]
    text = args.encode() + b"\0"
    assert len(text) <= room, f"command line longer than {room - 1}"
    return dtb[:at] + text.ljust(room, b"\0") + dtb[at + room:]


def settings(path):
    """NAME='value' lines; everything between the outer quotes counts as it is."""
    lines = path.read_text(encoding="utf-8").splitlines() if path.exists() else []
    found = (re.match(r"\s*(\w+)\s*=\s*(.*?)\s*$", line) for line in lines)
    return {m[1]: m[2][1:-1] if len(m[2]) > 1 and m[2][0] == m[2][-1] and m[2][0] in "'\"" else m[2] for m in found if m}


def login(ssh, env):
    """The files for logging in: the speaker's own key, the keys that may log in, and the password's hash."""
    password = env.get("SPEAKER_SSH_PASSWORD", "")
    keys = [env.get("SPEAKER_SSH_PUBLIC_KEY", "").strip()]
    keys += [p.read_text().strip() for p in (ssh / "maintenance.pub",) if p.exists()]
    keys = [k for k in keys if k]
    assert all(re.match(r"ssh-ed25519 [A-Za-z0-9+/=]+( [^\r\n]*)?$", k) for k in keys), "only ed25519 public keys"
    assert password or keys, "nobody could log in"
    word = "*"
    if password:
        assert len(password) >= 8, "SPEAKER_SSH_PASSWORD is shorter than 8 characters"
        word = shadow.sha512_crypt(password)
    yield "etc/passwd", 0o100644, f"root:x:0:0:root:/tmp:/bin/sh\n".encode()
    yield "etc/shadow", 0o100600, f"root:{word}:::::::\n".encode()
    yield "etc/ssh", 0o040700, b""
    yield "etc/ssh/host_key", 0o100600, sshkey.dropbear((ssh / "host").read_text())
    yield "etc/ssh/authorized_keys", 0o100600, "".join(k + "\n" for k in keys).encode()
    if not password:
        yield "etc/ssh/keys_only", 0o100600, b""


def root(parts, wifi, identity, version, ssh, telnet, env, radio):
    text = lambda p: p.read_bytes().replace(b"\r\n", b"\n")  # noqa: E731
    net, wpa = text(wifi).split(b"---\n")
    assert len(bytes.fromhex(identity.read_text().strip())) == 32, "not an identity file"
    exe, reg = 0o100755, 0o100600
    files = [(d, 0o040755, b"") for d in ("bin", "sbin", "dev", "proc", "sys", "tmp", "etc", "lib", "lib/firmware")]
    files += [("bin/busybox", exe, (parts / "busybox").read_bytes())]
    files += [("bin/" + a, 0o120777, b"busybox") for a in APPLETS]
    files += [("sbin/" + s.name if s.name != "init" else "init", exe, text(s)) for s in sorted((HERE / "rootfs").iterdir())]
    files += [("sbin/" + n, exe, (parts / f).read_bytes()) for n, f in
              (("keeper", "keeper"), ("boardlink", "link"), ("wpa_supplicant", "wpa_supplicant"), ("airplay", "airplay"), ("norapp", "norapp"), ("dropbear", "dropbear"), ("jail", "jail"), ("settings", "settings"))]
    files += [("lib/firmware/sulu-wlan.fw", 0o100644, radio.read_bytes()), ("etc/net.conf", reg, net),
              ("etc/wpa.conf", reg, wpa), ("etc/profile", 0o100644, PROFILE), ("etc/version", 0o100644, version.encode() + b"\n"), ("etc/airplay.identity", reg, identity.read_bytes().strip())]
    files += login(ssh, settings(env))
    if telnet:
        files += [("etc/telnet", 0o100644, b"")]
    # what the programs without root rights must read; the numbers are in tools/jail.c
    private = {"etc/airplay.identity": 100, "etc/wpa.conf": 101}
    files = [(p, 0o100640 if p in private else m, d) for p, m, d in files]
    return cramfs(files, private)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("parts", type=Path), p.add_argument("out", type=Path)
    p.add_argument("--wifi", type=Path, required=True), p.add_argument("--identity", type=Path, required=True)
    p.add_argument("--install", type=Path, metavar="BASE.bcd")
    p.add_argument("--args", default="earlycon=memlog,0x60fe0000 keep_bootcon console=hvc0 root=mtd:root rootfstype=cramfs ro init=/init "
                                     "coherent_pool=64K")
    p.add_argument("--version", default="test")
    p.add_argument("--ssh", type=Path, required=True)
    p.add_argument("--telnet", action="store_true")
    p.add_argument("--radio", type=Path, help="the radio's firmware, if it is not in PARTS")
    p.add_argument("--env", type=Path, default=HERE.parent / ".env")
    a = p.parse_args()

    boot = (a.parts / "boot.bin").read_bytes()
    if not a.install:               # start.S asks for the updater in case of a hang; here ask for nothing
        assert boot.count(b"\xef\xbe\xad\xde") == 1
        boot = boot.replace(b"\xef\xbe\xad\xde", b"\0\0\0\0")
    kernel = (a.parts / "Image").read_bytes()
    z = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    packed = z.compress(kernel) + z.flush()
    fs = root(a.parts, a.wifi, a.identity, a.version, a.ssh, a.telnet, a.env, a.radio or a.parts / "sulu-wlan.fw")

    pad = lambda b: bytes(b) + b"\0" * (-len(b) % 4096)  # noqa: E731
    out = pad(boot)
    k_at = len(out)
    out = pad(out + packed)
    d_at = len(out)
    fs_at = d_at + 4096
    dtb = set_args((a.parts / "philips-ad7000w.dtb").read_bytes(), a.args + ("" if a.install else " sulu_wdt.to_updater=0"))
    # Linux takes a power of two; what follows the file system there is of no interest
    place = struct.pack(">2I", IN_FLASH + fs_at if a.install else IN_MEMORY, 1 << (len(fs) - 1).bit_length())
    assert dtb.count(b"\x11" * 4 + b"\x22" * 4) == 2 and len(dtb) <= 4096
    dtb = dtb.replace(b"\x11" * 4 + b"\x22" * 4, place)
    out = bytearray(pad(out + dtb) + fs)
    moved = 4096 if a.install else 4096 + len(fs)       # what boot.c copies behind the kernel
    assert out[4:8] == b"LHPL" and len(kernel) < 0x7F0000 and len(packed) < 0x300000 and moved < 0x400000 and len(out) < 0x7F0000
    struct.pack_into("<6I", out, 8, k_at, len(packed), len(kernel), zlib.adler32(kernel), d_at, moved)

    if a.install:
        header, sections = bcdtool.parse(a.install.read_bytes())
        bodies = {s["name"]: s["data"] for s in sections}
        app = bytearray(bodies["app"])
        assert len(out) <= len(app) - 0x2000, "too big for the stock application's space"
        app[0x2000:] = out + b"\xff" * (len(app) - 0x2000 - len(out))
        struct.pack_into("<I", app, 0x28, len(out))
        preloader.fix_checksums(app)
        bodies["app"] = bytes(app)
        bcdtool.write_new(str(a.out), bcdtool.build(header, bodies))
    else:
        a.out.write_bytes(out)
    print(f"wrote {a.out}: program {len(out)} bytes, kernel {len(packed)}, root file system {len(fs)}")


if __name__ == "__main__":
    main()
