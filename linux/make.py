#!/usr/bin/env python3
"""Build everything for the speaker and, if asked, install it, on Windows (with WSL) or Linux.

    python linux/make.py 24                 build image 24 from whatever changed
    python linux/make.py 24 --install       the same, then install it through the running speaker and wait for it
    python linux/make.py 1.0 --release      pack our programs for install.py; the package holds nothing private
    python linux/make.py --updates          are there newer versions of the kernel, Dropbear, BusyBox or the AirPlay library?
    options: --all (build every part again), --kernel 6.18.80 (move to that kernel), --only PART (build one part, no image)

The parts are kept in firmware/private-work/parts-modern; one is built again when its sources are newer. Needs `pip install ziglang`
and a Linux prepared with airplay/setup.sh (packages) and kernel/README.md. Sources of others are downloaded, with their
checksums compared, into the Linux user's home. Two parts are not built here: wpa_supplicant (tools/make_wpa_supplicant.py)
and sulu-wlan.fw, the radio's firmware (install.py downloads it). The image holds passwords: never publish it."""
import argparse
import hashlib
import io
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
TOP = HERE.parent
PRIVATE = TOP / "firmware"
PARTS = PRIVATE / "private-work" / "parts-modern"
WIFI = PRIVATE / "private-linux-wifi-home.conf"
VERSIONS = HERE / "versions.json"
TOOLS = {"keeper": "keeper", "norapp": "norapp", "link": "link", "jail": "jail", "settings": "settings"}


def versions():
    return json.loads(VERSIONS.read_text())


def linux(script, send=None):
    """Run a script in Linux as its user; `send` goes to its input. Returns the output; the script's messages are shown on failure."""
    cmd = ["bash", "-c", script]
    if os.name == "nt":
        cmd = ["wsl.exe", "-d", "Ubuntu-24.04", "-u", "root", "--cd", "~", "--exec", "bash", "-c", "eval \"$(echo " + b64(script) + " | base64 -d)\""]
    r = subprocess.run(cmd, input=send or b"", capture_output=True)
    if r.returncode:
        raise SystemExit((r.stderr + r.stdout[-3000:]).replace(b"\0", b"").decode(errors="replace")[-3000:])
    return r.stdout


def b64(text):
    import base64
    return base64.b64encode(text.encode()).decode()


def packed(folder, *more):
    """The folder as a tar file, with Unix line ends; `more` are files from elsewhere in the project, under their path there."""
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w") as t:
        for p, base in [(p, folder) for p in sorted(folder.rglob("*"))] + [(p, TOP) for p in more]:
            if p.is_file() and "target" not in p.parts:
                data = p.read_bytes()
                data = data if b"\0" in data else data.replace(b"\r\n", b"\n")
                i = tarfile.TarInfo(p.relative_to(base).as_posix())
                i.size, i.mode, i.mtime = len(data), 0o755, int(p.stat().st_mtime)
                t.addfile(i, io.BytesIO(data))
    return out.getvalue()


def fetch(url, sha):
    """Shell lines that leave the unpacked source of a release in the current folder."""
    name = url.rsplit("/", 1)[1]
    return f"""
        [ "$(sha256sum < {name} 2>/dev/null | cut -c1-64)" = {sha} ] || curl -sSfL -o {name} {url}
        [ "$(sha256sum < {name} | cut -c1-64)" = {sha} ] || {{ echo "wrong checksum: {name}" >&2; exit 1; }}
        d=$(basename {name} | sed 's/\\.tar\\..*//'); [ -d $d ] || tar xf {name}
        """


BEGIN = "set -e; [ -f ~/.cargo/env ] && . ~/.cargo/env; mkdir -p ~/ad7000w; cd ~/ad7000w; "


def tool(name):
    out = PARTS / name
    if name == "boot.bin":
        cmd = ["-target", "arm-freestanding-eabi", "-mcpu=arm926ej_s", "-marm", "-Os", "-ffreestanding", "-fno-builtin", "-fno-sanitize=all",
               "-nostdlib", "-I.", "-Wl,-T,boot.ld", "-Wl,--build-id=none", "-o", f"{out}.elf", "start.S", "boot.c", "tinflate.c"]
    else:
        cmd = ["-target", "arm-linux-musleabi", "-mcpu=arm926ej_s", "-Wall", "-Os", "-static", "-s", "-fno-sanitize=all",
               f"tools/{TOOLS[name]}.c", "sync.c", "-o", str(out)]
    zig = [sys.executable, "-m", "ziglang"]
    r = subprocess.run(zig + ["cc"] + cmd, cwd=HERE, capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(r.stderr[-4000:])
    if name == "boot.bin":
        subprocess.run(zig + ["objcopy", "-O", "binary", f"{out}.elf", str(out)], check=True)
        for f in PARTS.glob("boot.bin.*"):
            f.unlink()


def airplay():
    data = linux(BEGIN + "mkdir -p airplay; cd airplay; find . -mindepth 1 -maxdepth 1 ! -name target -exec rm -rf {} +; tar x; "
                 "mkdir -p ../linux/rootfs; mv linux/rootfs/tell ../linux/rootfs/; rm -r linux; "
                 "sh library.sh >&2; cargo test --locked >&2; ./build.sh /tmp/airplay.out >&2; cat /tmp/airplay.out", packed(TOP / "airplay", HERE / "rootfs" / "tell"))
    (PARTS / "airplay").write_bytes(data)


def program(name):
    """BusyBox or Dropbear, with its build script here."""
    v = versions()[name]
    src = f"{name}-{v['version']}"
    data = linux(BEGIN + fetch(v["url"].replace("VERSION", v["version"]), v["sha256"]) +
                 f"cat > {name}.sh; sh {name}.sh {src} /tmp/{name}.out >&2; cat /tmp/{name}.out",
                 (HERE / f"{name}.sh").read_bytes().replace(b"\r\n", b"\n"))
    (PARTS / name).write_bytes(data)


def kernel():
    v = versions()["linux"]
    n = v["version"]
    data = linux(BEGIN + fetch(v["url"].replace("VERSION", n), v["sha256"]) + f"""
        rm -rf files; mkdir files; tar x -C files; sh files/apply.sh linux-{n} >&2; export ARCH=arm LLVM=1; mkdir -p out-{n}
        cp files/config out-{n}/.config; cd linux-{n}; make -s O=../out-{n} olddefconfig >&2
        cp ../out-{n}/.config /tmp/config-after; grep -E '=[ym]$' ../files/config | grep -v -E 'CONFIG_(CC|LD|AS|HAVE|TOOLS|PAHOLE|RUSTC?)_' > /tmp/want
        grep -vxFf ../out-{n}/.config /tmp/want | sed 's/^/no longer set: /' >&2 || true
        make -s -j$(nproc) O=../out-{n} Image bridgeco/philips-ad7000w.dtb >&2; cd ../out-{n}/arch/arm/boot
        tar c Image dts/bridgeco/philips-ad7000w.dtb""", packed(TOP / "kernel"))
    with tarfile.open(fileobj=io.BytesIO(data)) as t:
        for m in t.getmembers():
            (PARTS / Path(m.name).name).write_bytes(t.extractfile(m).read())


# part: what builds it, and the sources that make it old
def newest(*paths):
    files = [f for p in paths for f in (p.rglob("*") if p.is_dir() else [p]) if f.is_file() and "target" not in f.parts]
    return max(f.stat().st_mtime for f in files)


T = HERE / "tools"
RECIPES = {
    "boot.bin": (lambda: tool("boot.bin"), [HERE / f for f in ("start.S", "boot.c", "tinflate.c", "tinf.h", "boot.ld")]),
    **{n: (lambda n=n: tool(n), [T / f"{c}.c", HERE / "sync.c"] + ([T / "nor.h"] if n in ("norapp", "settings") else [])) for n, c in TOOLS.items()},
    "airplay": (airplay, [TOP / "airplay"]),
    "busybox": (lambda: program("busybox"), [HERE / "busybox.sh"]),
    "dropbear": (lambda: program("dropbear"), [HERE / "dropbear.sh"]),
    "Image": (kernel, [TOP / "kernel" / "files", TOP / "kernel" / "config", TOP / "kernel" / "apply.sh"]),
}


def build(everything, only):
    PARTS.mkdir(parents=True, exist_ok=True)
    for n in ("wpa_supplicant", "sulu-wlan.fw"):
        assert (PARTS / n).exists(), f"{PARTS / n} is missing, see the top of this file"
    made = json.loads((PARTS / "made.json").read_text()) if (PARTS / "made.json").exists() else {}
    source = {n: versions().get({"Image": "linux"}.get(n, n), {}).get("version") for n in RECIPES}
    old = [n for n, (_, src) in RECIPES.items() if (only == n if only else everything or not (PARTS / n).exists()
           or (PARTS / n).stat().st_mtime < newest(*src) or made.get(n) != source[n])]

    def one(n):
        t = time.time()
        RECIPES[n][0]()
        print(f"  {n}: {(PARTS / n).stat().st_size} bytes, {time.time() - t:.0f} s", flush=True)
    print("to build:", ", ".join(old) or "nothing", flush=True)
    with ThreadPoolExecutor(4) as pool:
        jobs = {n: pool.submit(one, n) for n in old}
    made.update({n: source[n] for n, j in jobs.items() if not j.exception()})
    (PARTS / "made.json").write_text(json.dumps(made))
    for j in jobs.values():
        j.result()


def image(number):
    out = PRIVATE / f"private-linux-{number}.bcd"
    subprocess.run([sys.executable, HERE / "modern.py", PARTS, out, "--wifi", WIFI, "--identity", PRIVATE / "private-airplay-identity",
                    "--ssh", PRIVATE / "private-ssh", "--version", number, "--install", PRIVATE / "private-linux-13.bcd"], check=True)
    return out


def release(version):
    """The package install.py downloads: our programs with their licences, without the radio's firmware. Holds nothing private."""
    files = {n: PARTS / n for n in [*RECIPES, "wpa_supplicant", "philips-ad7000w.dtb"]}
    files.update({f.relative_to(TOP).as_posix(): f for f in (TOP / "NOTICE.md", TOP / "LICENSE", *(TOP / "LICENSES").iterdir())})
    files.update({"LICENSES/zd1.txt": TOP / "airplay" / "LICENSE-zd1", "LICENSES/tinf.txt": HERE / "tinf-LICENSE"})
    out = PRIVATE / f"ad7000w-parts-{version}.zip"
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name, data in [("VERSION", version.encode() + b"\n"), *((n, f.read_bytes()) for n, f in sorted(files.items()))]:
            z.writestr(zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0)), data, zipfile.ZIP_DEFLATED, 9)
    print(f"{out}\nsha256 {hashlib.sha256(out.read_bytes()).hexdigest()}: put both into install.py (PROGRAMS)")


def install(bcd):
    """Through the running speaker, as linux/rootfs/update describes."""
    sys.path.insert(0, str(HERE / "tools"))
    from appimage import area
    ip = re.search(r"^IP=([\d.]+)", WIFI.read_text(), re.M)[1]
    with tempfile.TemporaryDirectory() as d:
        key = Path(d) / "key"       # ssh wants a key file nobody else can read
        shutil.copyfile(PRIVATE / "private-ssh" / "maintenance", key)
        key.chmod(0o600)
        ssh = ["ssh", "-o", f"UserKnownHostsFile={(PRIVATE / 'private-ssh' / 'known_hosts').as_posix()}", "-o", "ConnectTimeout=8", "-o", "IPQoS=none",
               "-o", "BatchMode=yes", "-o", "IdentitiesOnly=yes", "-i", key.as_posix(), f"root@{ip}"]
        run = lambda c, send=b"": subprocess.run(ssh + [c], input=send, capture_output=True)  # noqa: E731
        before = run("cat /etc/version")
        assert before.returncode == 0, before.stderr.decode()
        # the updater's header of the installed image, from the flash
        words = run("i=0; while [ $i -lt 128 ]; do devmem $((0x401C0000+i)) 32; i=$((i+4)); done").stdout.split()
        data = area(bcd.read_bytes(), b"".join(int(w, 16).to_bytes(4, "little") for w in words)).rstrip(b"\xff")
        data += b"\xff" * (-len(data) % 65536)
        assert run("killall receiver airplay 2>/dev/null; rm -f /tmp/area; cat > /tmp/area", data).returncode == 0, "copying failed"
        start = time.time()
        try:
            r = subprocess.run(ssh + ["update /tmp/area " + hashlib.md5(data).hexdigest()], capture_output=True, timeout=25)
            print((r.stdout + r.stderr).decode(errors="replace").strip()[-500:])
        except subprocess.TimeoutExpired:
            pass                    # the speaker restarted without a goodbye
        time.sleep(15)
        while time.time() - start < 150:
            try:
                socket.create_connection((ip, 5000), 2).close()
                break
            except OSError:
                time.sleep(1)
        else:
            raise SystemExit("the receiver did not come back; after a failure Philips' updater starts, see docs/update-recovery.md")
        now = run("cat /etc/version; tail -n 2 /tmp/wifi.log").stdout.decode().split("\n", 1)
        print(f"image {before.stdout.decode().strip()} -> {now[0]}, receiver up after {time.time() - start:.0f} s\n{now[1]}")
        assert f"private-linux-{now[0]}.bcd" == bcd.name, "the speaker runs something else"


def updates():
    def text(url):
        with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "curl/8"}), timeout=20) as r:
            return r.read().decode(errors="replace")
    v = versions()
    line = v["linux"]["version"].rsplit(".", 1)[0]
    try:
        new = [r for r in json.loads(text("https://www.kernel.org/releases.json"))["releases"] if r["version"].startswith(line + ".")]
        print(f"linux: {v['linux']['version']}, newest {line}: {new[0]['version'] + (' (END OF LIFE)' if new[0]['iseol'] else '') if new else 'not maintained any more'}")
    except (OSError, ValueError) as e:
        print("linux: cannot tell:", e)
    for name, url, pattern in (("dropbear", "https://matt.ucc.asn.au/dropbear/releases/", r"dropbear-(20\d\d\.\d+)\.tar\.bz2"),
                               ("busybox", "https://busybox.net/downloads/", r"busybox-(\d+\.\d+\.\d+)\.tar\.bz2")):
        try:
            found = max(set(re.findall(pattern, text(url))), key=lambda s: [int(x) for x in s.split(".")])
            print(f"{name}: {v[name]['version']}, newest {found}")
        except (OSError, ValueError) as e:
            print(f"{name}: cannot tell: {e}")
    print("Rust libraries: known problems, from the advisory database:")
    print(linux(BEGIN + "cat > Cargo.lock; command -v cargo-audit > /dev/null || { echo '  needs: cargo install cargo-audit --locked'; exit 0; }; "
                "cargo audit -f Cargo.lock 2>&1 | tail -n 40 || true", (TOP / "airplay" / "Cargo.lock").read_bytes()).decode())


def move_kernel(n):
    """Write a new kernel version and its checksum, from kernel.org's list, into versions.json."""
    assert re.fullmatch(r"\d+\.\d+\.\d+", n)
    major = n.split(".")[0]
    with urllib.request.urlopen(f"https://cdn.kernel.org/pub/linux/kernel/v{major}.x/sha256sums.asc", timeout=30) as r:
        sha = re.search(rf"^([0-9a-f]{{64}})  linux-{re.escape(n)}\.tar\.xz$", r.read().decode(), re.M)[1]
    v = versions()
    v["linux"].update(version=n, sha256=sha, url=f"https://cdn.kernel.org/pub/linux/kernel/v{major}.x/linux-VERSION.tar.xz")
    VERSIONS.write_text(json.dumps(v, indent=1) + "\n")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("number", nargs="?")
    p.add_argument("--install", action="store_true"), p.add_argument("--all", action="store_true"), p.add_argument("--release", action="store_true"), p.add_argument("--updates", action="store_true")
    p.add_argument("--only", choices=list(RECIPES)), p.add_argument("--kernel", metavar="VERSION")
    a = p.parse_args()
    if a.updates:
        return updates()
    if a.kernel:
        move_kernel(a.kernel)
    bcd = PRIVATE / f"private-linux-{a.number}.bcd"
    if a.number and bcd.exists() and not a.install:
        p.error(f"image {a.number} exists; take the next number")
    if not (a.number and bcd.exists()):     # an existing image is installed as it is
        build(a.all, a.only)
        if a.only or not a.number:
            return
        if a.release:
            return release(a.number)
        image(a.number)
    if a.install:
        install(bcd)


if __name__ == "__main__":
    main()
