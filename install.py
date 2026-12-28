#!/usr/bin/env python3
"""Install the AirPlay 2 system on a Philips Fidelio AD7000W, over Wi-Fi. Needs Python 3.8 or later and nothing else.

    python install.py                  ask what is needed, build an image for your speaker and install it
    python install.py --build-only     the same, without contacting a speaker
    python install.py --original       put Philips' firmware back
    options: --ip ADDRESS (of the speaker), --folder DIR (where your settings and images are kept),
             --parts DIR (programs you built yourself)

THIS CAN BREAK THE SPEAKER FOR GOOD. It was tested on one speaker.

Philips' firmware and the radio's firmware are not part of this project; they are downloaded from where others published them,
and compared with known checksums. The image holds your Wi-Fi password: do not share it or the folder my-speaker."""
import argparse
import getpass
import hashlib
import html
import http.client
import os
import re
import secrets
import socket
import subprocess
import sys
import time
import urllib.request
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from urllib.parse import urlsplit

TOP = Path(__file__).resolve().parent
sys.path[:0] = [str(TOP), str(TOP / "linux")]
import bcdtool  # noqa: E402
import sshkey  # noqa: E402

STOCK = ("s9110.102.3710_bcd.bcd", "https://raw.githubusercontent.com/mbriney/ADW7000W_Firmware/e75230a7d7a1c2f774b4b8a67626b25479999a78/s9110.102.3710_bcd.bcd",
         "99948b623adaf9377040879ae4f48f4eec8e051097d3e5ebb1206e36fcc82e01")
PROGRAMS = ("ad7000w-parts-1.0-beta1.zip", "https://github.com/bradoz/ad7000w-airplay2/releases/download/v1.0-beta1/ad7000w-parts-1.0-beta1.zip",
            "47803fa5e67eb51d9451fa6d448dd24fc5c51642afcb0880f397fb1043aeecab")
RADIO = ("sulu-wlan.fw", "https://raw.githubusercontent.com/pawlowskialex/zd1/589b1a18db616b18e01cf3293fe80a9ac6abd04c/blobs/nokia-hd1/rootfs/lib/firmware/"
         "sulu-wlan.fw-rev78512", "25e08f35cce03f6fe829cadbfac043b8ae9e70c18a7482660e81116cd5161d50")
MODEL, VERSION = "AD7000W", "s9110.102.3710"
OK = "button=++++++Ok++++++"
WEB = 80
UPLOAD_RATE = 150 * 1024        # bytes a second; the updater has little memory


class Stop(Exception):
    """A reason to stop, for the user."""


# ------------------------------------------------------------------ what goes into the image

def download(folder, source):
    name, url, sha = source
    path = folder / name
    if not path.exists() or hashlib.sha256(path.read_bytes()).hexdigest() != sha:
        print(f"Downloading {name} ...")
        try:
            with urllib.request.urlopen(url, timeout=60) as r:
                data = r.read(16 << 20)
        except OSError as e:
            raise Stop(f"{url}: {e}")
        if hashlib.sha256(data).hexdigest() != sha:
            raise Stop(f"{url} is not the file this was tested with.")
        path.write_bytes(data)
    return path


def programs(folder):
    """Our programs, unpacked from the package of the release."""
    to = folder / "parts"
    to.mkdir(exist_ok=True)
    with zipfile.ZipFile(download(folder, PROGRAMS)) as z:
        for name in z.namelist():
            if "/" not in name:
                (to / name).write_bytes(z.read(name))
    return to


def private(path, text):
    """Write a file that other users of this computer cannot read (on Windows the folder's own rights decide)."""
    if path.exists():
        path.unlink()
    with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def check_wifi(ssid, password):
    if not 1 <= len(ssid.encode()) <= 32 or not ssid.isprintable():
        return "A network name has 1 to 32 characters."
    if not re.fullmatch(r"[ -~]{8,63}", password):
        return "A Wi-Fi password has 8 to 63 characters: letters, digits and signs without accents."
    if ssid[0] in "[]" or password[0] in "[]":
        return "A name or password that starts with [ or ] does not fit into Philips' settings. Please use another network, such as a guest network."
    return None


def with_wifi(stock, ssid, password):
    """Philips' image with the network in its factory settings, so that Philips' updater, too, joins it after a failure."""
    header, sections = bcdtool.parse(stock)
    bodies = {s["name"]: s["data"] for s in sections}
    mark = b"[END_OF_ATTR_NAME_SPACE]\0"
    end = bodies["cne"].index(mark) + len(mark)
    tokens = bodies["cne"][:end - 1].split(b"\0")
    base = "Networking/DrvCfg/WlanCfg/Profile1/"
    new = {base + "SSID": (b"", ssid.encode()), base + "Security": (b"NONE", b"WPAPSK"),
           base + "WPAPSK/Passphrase": (b"", password.encode()), base + "WPAPSK/Cipher": (b"", b"AES")}
    group, i = [], 0
    while i < len(tokens):          # "[NAME" opens a group, "]" closes it, other names are followed by their value
        t = tokens[i]
        i += 1
        if t.startswith((b"[START_", b"[END_")):
            continue
        if t == b"]":
            group.pop()
        elif t.startswith(b"["):
            group.append(t[1:].decode("latin1"))
        else:
            name = "/".join(group + [t.decode("latin1")])
            if name in new:
                old, value = new.pop(name)
                if tokens[i] != old:
                    raise Stop("Philips' image has unexpected Wi-Fi settings.")
                tokens[i] = value
            i += 1
    if new:
        raise Stop("Philips' image lacks its Wi-Fi settings.")
    body = b"\0".join(tokens) + b"\0"
    bodies["cne"] = body + b"\xff" * (-len(body) % 4)
    return bcdtool.build(header, bodies)


def saved_wifi(folder):
    """The network of the last installation, from the image in the folder."""
    try:
        _, sections = bcdtool.parse((folder / "philips-with-wifi.bcd").read_bytes())
    except (OSError, bcdtool.BcdError):
        return None
    tokens = next(s["data"] for s in sections if s["name"] == "cne").split(b"\0")
    tokens = tokens[tokens.index(b"[Profile1"):]
    return tuple(tokens[tokens.index(k) + 1].decode() for k in (b"SSID", b"Passphrase"))


def linux_wifi(ssid, password):
    """The network for Linux: the address comes from the router; the hardware address is the one the factory gave the speaker."""
    other = ":".join(["02"] + [f"{b:02x}" for b in secrets.token_bytes(5)])
    psk = hashlib.pbkdf2_hmac("sha1", password.encode(), ssid.encode(), 4096, 32).hex()
    return (f"IF=wlan0\nIP=\nGW=\nMAC=factory\nOTHER={other}\n---\nap_scan=1\nnetwork={{\n ssid={ssid.encode().hex()}\n psk={psk}\n"
            " pairwise=CCMP\n group=CCMP\n proto=RSN\n key_mgmt=WPA-PSK\n scan_ssid=1\n}\n")


def build(parts, folder, stock, radio, wifi, login):
    """Returns the image. The speaker's own keys are made once and kept in the folder."""
    missing = [n for n in ("boot.bin", "Image", "philips-ad7000w.dtb", "busybox", "wpa_supplicant", "keeper", "link", "norapp", "jail",
                           "settings", "dropbear", "airplay") if not (parts / n).exists()]
    if missing:
        raise Stop(f"{parts} lacks {', '.join(missing)}. Build them with linux/make.py.")
    ssh, identity = folder / "ssh", folder / "identity"
    ssh.mkdir(exist_ok=True)
    if not (ssh / "host").exists():
        private(ssh / "host", sshkey.new()[0])
    if not identity.exists():
        private(identity, secrets.token_hex(32) + "\n")
    base, conf, env, out = folder / "philips-with-wifi.bcd", folder / "wifi.conf", folder / "login", folder / "speaker.bcd"
    private(conf, linux_wifi(*wifi))
    private(env, f"SPEAKER_SSH_PASSWORD='{login}'\n")
    if out.exists():
        out.unlink()
    private(base, "")           # sets the rights
    base.write_bytes(with_wifi(stock.read_bytes(), *wifi))
    version = (parts / "VERSION").read_text().strip() if (parts / "VERSION").exists() else "test"
    try:
        r = subprocess.run([sys.executable, str(TOP / "linux" / "modern.py"), str(parts), str(out), "--wifi", str(conf), "--identity", str(identity),
                            "--ssh", str(ssh), "--env", str(env), "--radio", str(radio), "--version", version, "--install", str(base)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    finally:
        env.unlink()            # the image needs only the hash
        conf.unlink()
    if r.returncode:
        raise Stop("Building the image failed:\n" + r.stdout.decode(errors="replace")[-2000:])
    os.chmod(out, 0o600)
    return out


# ------------------------------------------------------------------ the speaker

def get(ip, path, timeout=5):
    """(where it redirects to, page), or None without an answer."""
    c = http.client.HTTPConnection(ip, WEB, timeout=timeout)
    try:
        c.request("GET", path)
        r = c.getresponse()
        return r.getheader("Location") or "", r.read(200000).decode("utf-8", "replace")
    except (OSError, http.client.HTTPException):
        return None
    finally:
        c.close()


def state(ip, timeout=3):
    """philips, updater, or None: no speaker that can take an image."""
    a = get(ip, "/", timeout)
    if a and "bl_index" in a[0]:
        return "updater"
    return "philips" if a and "/index.asp" in a[0] else None


def port_open(ip, port, timeout=1.5):
    try:
        socket.create_connection((ip, port), timeout).close()
        return True
    except OSError:
        return False


def neighbours(near=None):
    """All addresses in this computer's networks, and near a known one."""
    own = {near} if near else set()
    try:
        own |= set(socket.gethostbyname_ex(socket.gethostname())[2])
    except OSError:
        pass
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        try:
            s.connect(("192.0.2.1", 9))         # sends nothing; tells which address would be used
            own.add(s.getsockname()[0])
        except OSError:
            pass
    nets = sorted({a.rsplit(".", 1)[0] for a in own if not a.startswith("127.")})
    return [f"{n}.{i}" for n in nets for i in range(1, 255)]


def search(what, near=None):
    """All addresses for which what(address) is true."""
    def one(ip):
        try:
            return what(ip)
        except OSError:
            return None
    ips = neighbours(near)
    with ThreadPoolExecutor(64) as pool:
        return [ip for ip, found in zip(ips, pool.map(one, ips)) if found]


def about(ip):
    """What Philips' firmware says about the speaker: model and version."""
    a = get(ip, "/1000/firmware_update_prepare.asp", 15)
    text = re.sub(r"\s+", " ", re.sub(r"<[^>]*>|&nbsp;", " ", a[1])) if a else ""
    found = [re.search(p, text) for p in (r"Model Name: (\S+)", r"Firmware Version: (\S+)")]
    return tuple(m[1] if m else "?" for m in found)


def wait(seconds, what, step=1):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        r = what()
        if r:
            return r
        time.sleep(step)
    return None


def find(ip):
    """Returns address and state of the speaker, which must be ours to change."""
    if not ip:
        print("Looking for the speaker ...")
        found = search(lambda a: port_open(a, WEB) and state(a))
        if not found:
            raise Stop("No speaker found. It must be on, and in the same network as this computer. If you know its address, use --ip.\n"
                       "If it runs our system already: log in with ssh, choose Philips' updater in the menu, and start this again.")
        if len(found) > 1:
            raise Stop("Found more than one: " + ", ".join(found) + ". Choose with --ip.")
        ip = found[0]
    s = state(ip) or state(ip, 8)
    if not s:
        raise Stop(f"{ip} does not answer like Philips' firmware or its updater." + (
                   f"\nIf it runs our system already: ssh root@{ip}, choose Philips' updater, wait a minute, and start this again."
                   if port_open(ip, 22) else ""))
    if s == "philips":
        model, version = about(ip)
        if model != MODEL:
            raise Stop(f"The device at {ip} says it is a {model}, not an {MODEL}. Nothing was changed.")
        print(f"Found an {model} with Philips' firmware {version} at {ip}.")
        if version != VERSION:
            print(f"This was tested with {VERSION} only. Better run  python install.py --original  first, which installs that version.")
    else:
        print(f"Found a speaker in Philips' updater at {ip}. It does not tell its model: be sure that it is an {MODEL}.")
    return ip, s


def known_wifi(ip):
    """The network Philips' firmware uses now: name and password, from its own settings page. They work, or it would not answer.
    (Sending it new settings instead is no way to test them: it lost its Wi-Fi even with the right ones.)"""
    a = get(ip, "/1000/wireless_network_config.asp", 20)
    page = a[1] if a else ""
    kind = re.search(r"onLoad\(\s*'(\w*)',\s*\d+,\s*'(\w*)'", page)
    # the page as it is, with whatever signs the owner chose between the quotation marks
    found = [re.findall(p, page) for p in (r'name="SSID1?" value="(.+?)"\s*/?>', r'name="Passphrase1?" value="(.+?)" size="')]
    ssid, password = (html.unescape(f[-1]) if f else "" for f in found)
    if not kind or kind[1] not in ("WPAPSK", "WPA2PSK") or kind[2] != "AES":
        raise Stop("The speaker's Wi-Fi network does not use WPA2 with a password. Open http://" + ip + "/ and move it to one that does.\n"
                   "Nothing was changed.")
    problem = check_wifi(ssid, password)
    if problem:
        raise Stop(f"The speaker's Wi-Fi settings cannot be used. {problem}\nNothing was changed.")
    return ssid, password


def enter_updater(ip):
    print("Starting Philips' updater ...")
    get(ip, "/goform/formPrepareFirmwareUpdateHandler?" + OK, 20)
    get(ip, "/1000/firmware_update_prepare_indication.asp", 10)         # without this page it stays in the normal firmware
    if not wait(75, lambda: state(ip, 2) == "updater"):
        raise Stop("The updater did not start. Nothing was changed; the speaker may need to be unplugged and plugged in again.")


def send(ip, image, name):
    """Upload the image; returns the address of the updater's answer."""
    edge = "-" * 28 + secrets.token_hex(8)
    body = (f'--{edge}\r\nContent-Disposition: form-data; name="appFirmware"; filename="{name}"\r\nContent-Type: application/octet-stream\r\n\r\n'
            .encode() + image + f"\r\n--{edge}--\r\n".encode())
    with socket.create_connection((ip, WEB), 30) as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
        s.sendall(f"POST /goform/formPostHandler HTTP/1.1\r\nHost: {ip}\r\nUser-Agent: install.py\r\nAccept: */*\r\nContent-Length: {len(body)}\r\n"
                  f"Content-Type: multipart/form-data; boundary={edge}\r\n\r\n".encode())
        start, sent, shown = time.monotonic(), 0, -1
        while sent < len(body):
            sent += s.send(body[sent:sent + 4096])
            if 10 * sent // len(body) != shown:
                shown = 10 * sent // len(body)
                print(f"\r  sent {10 * shown} %", end="", flush=True)
            time.sleep(max(0, sent / UPLOAD_RATE - (time.monotonic() - start)))
        print()
        s.settimeout(60)
        answer = b""
        while b"\r\n\r\n" not in answer:
            more = s.recv(4096)
            if not more:
                break
            answer += more
    m = re.search(rb"^location:\s*(\S+)", answer, re.I | re.M)
    return urlsplit(m[1].decode("latin1")).path if m else ""


def flash(ip, path):
    """The speaker is in the updater. Nothing is written before the updater has checked the image and shown it."""
    image, name = path.read_bytes(), f"speaker-{secrets.token_hex(3)}.bcd"
    bcdtool.parse(image)
    time.sleep(25)              # it saves settings to the flash after it starts
    if not wait(20, lambda: "appFirmware" in (get(ip, "/1000/bl_firmware_update.asp", 8) or ("", ""))[1]):
        raise Stop("The updater shows no upload page. Nothing was written.")
    print("Sending the image ...")
    try:
        answer = send(ip, image, name)
    except OSError as e:
        raise Stop(f"Sending failed: {e}. Nothing was written. The speaker stays in the updater: start this again.")
    page = get(ip, answer, 15) if answer.endswith("/bl_confirm_download.asp") else None
    if not page or name not in page[1]:
        raise Stop("The updater did not accept the image. Nothing was written. The speaker stays in the updater: start this again.")
    print("The updater accepted it. Writing. DO NOT UNPLUG THE SPEAKER.")
    get(ip, "/goform/formDownloadConfirmationHandler?" + OK, 25)
    shown, failed, end = "", False, time.monotonic() + 150
    while time.monotonic() < end:
        a = get(ip, "/1000/firmware_update/bl_flash_burn_status.asp", 3)
        text = re.sub(r"<[^>]*>", " ", a[1]) if a else ""
        m = re.search(r"(\d+)\s*% completed", text)
        failed = "failed" in text.lower()
        if m and m[1] != shown:
            shown = m[1]
            print(f"\r  written {shown} %", end="", flush=True)
        if shown == "100" or failed:
            break
        time.sleep(2)
    print()
    if failed:
        raise Stop("The updater says that writing failed. Do not unplug the speaker; start this again.")
    if shown != "100":
        print("The updater stopped answering before it said 100 %. This need not be a failure; waiting for the speaker.")


# ------------------------------------------------------------------ talking to the user

def ask(text, check, secret=False):
    while True:
        value = getpass.getpass(text) if secret else input(text)
        problem = check(value)
        if not problem:
            return value
        print(problem)


def twice(text, check):
    while True:
        value = ask(text, check, True)
        if getpass.getpass("Again: ") == value:
            return value
        print("They differ.")


def ask_wifi():
    print("\nThe Wi-Fi network for the speaker. It must be 2.4 GHz with WPA2 (not WPA3 only).")
    ssid = ask("Name: ", lambda v: check_wifi(v, "x" * 8))
    return ssid, twice("Password (not shown): ", lambda v: check_wifi(ssid, v))


def check_login(v):
    if not re.fullmatch(r"[ -~]{8,64}", v):
        return "8 to 64 characters: letters, digits and signs without accents."
    return "Please without quotation marks at the ends." if v[0] in "'\"" or v[-1] in "'\"" else None


def agreed(what):
    print(f"\n{what}\nThis can break the speaker for good, and nobody will replace it.")
    return input("Type yes to go on: ").strip().lower() == "yes"


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--ip"), p.add_argument("--build-only", action="store_true"), p.add_argument("--original", action="store_true")
    p.add_argument("--parts", type=Path), p.add_argument("--folder", type=Path, default=TOP / "my-speaker")
    a = p.parse_args(argv)
    folder = a.folder
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    stock = download(folder, STOCK)
    if not a.original:
        radio, parts = download(folder, RADIO), a.parts or programs(folder)

    ip, now = (None, None) if a.build_only else find(a.ip)
    if now == "philips":
        wifi = known_wifi(ip)
        print(f"The new system will use the same Wi-Fi network: {wifi[0]}")
    else:
        wifi = saved_wifi(folder)           # it worked before; typing it again could go wrong
        if not (wifi and input(f"\nUse the Wi-Fi network of the last time, {wifi[0]}? (y/n) ").strip().lower() in ("y", "yes")):
            wifi = ask_wifi()
    if a.original:
        image = folder / "philips-with-wifi.bcd"
        private(image, "")
        image.write_bytes(with_wifi(stock.read_bytes(), *wifi))
    else:
        print("\nA password for the speaker's own menu (ssh root@ADDRESS), where you change its name, PIN, networks and volume limits.")
        image = build(parts, folder, stock, radio, wifi, twice("New password (not shown): ", check_login))
    print(f"\nThe image is ready: {image}")
    if a.build_only:
        return
    if not agreed(f"Now {'Philips' + chr(39) + ' firmware' if a.original else 'the new system'} will replace what is on the speaker at {ip}. "
                  "Its settings are erased."):
        raise Stop("Nothing was changed.")
    if now == "philips":
        enter_updater(ip)
    flash(ip, image)
    print("Waiting for the speaker to start ...")
    time.sleep(10)
    ready = (lambda x: state(x) == "philips") if a.original else (lambda x: port_open(x, 5000) and port_open(x, 22))
    new = wait(240, lambda: ip if ready(ip) else next(iter(search(ready, ip)), None), 3)
    if not new:
        raise Stop("The speaker was not found again. Give it five minutes: after a failure Philips' updater starts by itself, and you can\n"
                   "run this again. See docs/update-recovery.md.")
    if a.original:
        print(f"Done. Philips' firmware runs at http://{new}/")
    else:
        print(f"Done. Play to \"Fidelio\" from an iPhone, iPad or Mac.\nThe menu: ssh root@{new}   Apple Home: choose Home in that menu first.")


if __name__ == "__main__":
    try:
        main()
    except (Stop, bcdtool.BcdError) as e:
        sys.exit(f"\n{e}")
    except (KeyboardInterrupt, EOFError):
        sys.exit("\nStopped.")
