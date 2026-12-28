# The system: kernel, drivers and programs

Linux 6.18 on the BridgeCo DM870 (ARM926EJ-S, 240 MHz, 16 MB of memory, 8 MB of flash). Measured on one speaker with 6.18.71.

| | |
|---|---|
| On the network after | about 6.4 s |
| Memory available, waiting / playing | about 7 MB / 5 to 6.5 MB |
| Flash used, of 4.76 MB | about 4 MB |

We found no earlier port of a newer kernel to this chip ("Sulu"). The hardware notes and register names of
[zd1](https://github.com/pawlowskialex/zd1), a project for a related speaker, made this one possible.

## Start

1. Philips' start code compares the checksum of our program and starts it; our loader ([boot.c](../linux/boot.c)) unpacks the kernel.
2. The kernel reads its programs straight from the flash, from a compressed read-only file system (cramfs). Only the pages in use take up
   memory. `linux/modern.py` packs it and writes its place into the device tree.
3. `/init` mounts the few other file systems, starts `start` in the background and becomes `keeper`.

| Program | Task |
|---|---|
| `keeper` | process 1. Feeds the watchdog until a deadline, which every successful step of the start moves on |
| `boardlink` | talks to the main board: volume, buttons, light ([main-board.md](main-board.md)) |
| `airplay` | the AirPlay receiver ([airplay/](../airplay/README.md)) |
| `wpa_supplicant`, `watch_network` | Wi-Fi; joins again when the router stops answering, then restarts the radio |
| `dropbear`, `menu` | SSH and the menu |
| `conf` | settings in the flash |
| `update` | installs a new image ([update-recovery.md](update-recovery.md)) |

**If something hangs,** the watchdog resets the chip. Early in a start, and during an update, Philips' updater starts then. An image that has
been on the network and has run for ten minutes restarts itself instead. A router that is off does not count as a failure.

After a failed start, `mount -t pstore pstore DIR` shows the kernel's messages.

## Settings

They are in two blocks of the flash, 0x760000 and 0x770000, used in turn, so that a complete copy survives a power cut during saving.
An update from Linux does not touch them; Philips' updater erases them.

Saving stops all programs for a second or two, because they run from the same chip. So the volume and the like are saved only when no music has
played for a while. A new Apple Home pairing is saved at once.

A change of network is a trial: it is saved only if the router answers, otherwise the old settings come back. The network built into the
image is always the last to be tried.

## Building

`python linux/make.py NUMBER` builds what changed and packs an image; `--install` also puts it on the speaker. `--updates` shows whether the
kernel, Dropbear, BusyBox or a Rust library needs a newer version, `--kernel 6.18.N` moves to one. Versions and checksums are in
`linux/versions.json`. The script's first lines say what it needs.

## Security

| Part | What it may do |
|---|---|
| `airplay` | its own user, no capabilities, only the system calls it needs ([guard.rs](../airplay/src/guard.rs)), starts no programs |
| `wpa_supplicant` | its own user, only `CAP_NET_ADMIN` and `CAP_NET_RAW` |
| `boardlink`, `keeper`, `dropbear`, scripts | root: hardware, watchdog, logins |
| `/tmp`, `/dev`, `/proc`, `/sys` | nothing there can be run, except in `/tmp` during an update; processes of other users are hidden |
| Kernel | stack, copy, list and allocator checks; no ordinary memory through `/dev/mem`; messages only for root |
| Network | only ports 22 (SSH) and 5000 (AirPlay) accept TCP connections |

- `linux/tools/jail.c` takes the rights away before it starts a program.
- SSH uses only ed25519 keys, curve25519 and ChaCha20-Poly1305, without forwarding. The image holds only the password's hash.
- A system call that is not on the receiver's list fails, and its number appears in `/tmp/airplay.log`.
- Not done: write protection of the kernel's own code. This processor cannot mark memory as not executable.

## Wi-Fi driver

[sulu_wlan.c](../kernel/files/drivers/net/wireless/sulu/sulu_wlan.c), about 700 lines for today's mac80211. The radio has its own processor,
which runs the maker's firmware unchanged. Measured: about 15 Mbit/s to the speaker and 5 from it; AirPlay needs at most 1.5.

### How the radio's processor is used

Found by reading the vendor's module and checked on the speaker.

- **Shared memory**, 128 KB. The last 16 bytes: a word we clear, the place of the event queue (0xF010), the place of the command
  queue (0x1FDE4), the version (0xBC0BC002).
- **A queue** starts with one word: slots << 16 | words of data per slot. Events: 16 slots of 32 words. Commands: 26 of 3.
- **A slot**: owner << 16 | sequence number, message << 16 | length in bytes, data. Owner 0 is free, 2 is filled; it is written last.
  The firmware looks for commands by itself. It announces events with interrupt 15.
- **Start**: load the firmware, release the reset, wait for event 1, then send start (1), hardware address (5), slot time (9) and
  four receive buffers (4).

| Command | Data | | Event | Data |
|---|---|---|---|---|
| 1 | start | | 1 | started: abilities in the third word |
| 2 | ask for the place of a counter table | | 2 | frame received: buffer |
| 3 | send: buffer, end of body, queue << 16 \| start of body | | 3 | frame sent: buffer, 1 if acknowledged, repeats |
| 4 | receive buffer | | 4 | place of a counter table |
| 5, 8 | hardware address, BSSID | | 5 | debug text |
| 6 | mode: 1 station, 2 ad hoc or monitor | | 6 | wrong TKIP checksum |
| 7 | channel | | 7 | crashed: registers |
| 9, 10, 11 | slot time, short preamble, CTS protection | | 8 | stopped: line and file |
| 12, 13 | fragment and RTS limits | | 9 | key accepted |
| 14 | queue, cw_min << 16 \| cw_max, aifs << 16 \| txop | | | |
| 15, 20 | antenna choice, sensitivity | | | |
| 16, 17 | beacon, fixed rate | | | |
| 18 | key, in parts of 10 bytes | | | |
| 21 | send power in dBm | | | |

A frame buffer (0x660 bytes, ordinary memory) starts with 8 words: place of the header (32), header length, body length, and then
four times the rate and the power when sending, or signal in dBm, 0, rate and time when receiving. The body starts at the next
multiple of 4 after the header. The firmware does AES itself.

### What is not obvious

- All four rate words must hold the same rate. With falling-back rates there, most frames needed 2 to 4 repeats.
- mac80211 must believe there are four queues. Then it uses QoS frames, and TCP from the speaker is five times as fast.
- Frames sent with another priority than 0 never arrive, probably because the firmware encrypts every frame as priority 0. The driver sends
  all frames as priority 0 and counts them in one sequence.
- After a crash of the radio's firmware the speaker must join the network again: the new firmware counts its encrypted frames from 0, and
  the access point drops them as repeated ones. `ieee80211_hw_restart_disconnect` asks for that and works only from within
  `reconfig_complete`.
- The driver compares the firmware after copying it and prints the file's CRC. `echo 1 > /sys/bus/platform/devices/30000000.wifi/restart` does
  what a crash does, for tests.

### Safety

- Lengths and addresses from the radio are read once and checked before use.
- The radio drops frames that fail the encryption check (tested with a wrong broadcast key).
- Encrypted frames are never sent while the radio has no key: its firmware would send them unencrypted.
- Several packets in one frame (CVE-2020-24588) are dropped; they need 802.11n, which this radio does not have.
- Only WPA2 with AES is accepted; not WPA 1, TKIP or WEP.
- **Not tested**, because it needs a transmitter for forged frames: whether the radio rejects repeated old frames, and how it puts
  fragments together.
- **No WPA3.** It requires protected management frames. The radio passes every protected frame to its own encryption hardware, which is
  older than that standard, so Linux cannot do the work instead.

## Sound driver

[sulu_pcm.c](../kernel/files/sound/arm/sulu_pcm.c) replaces the vendor's two sound drivers and its general DMA code.

| Part | Address | What the driver does |
|---|---|---|
| Clock | `0xE0007140..`, `0xE0007540..` | PLL to 1024 x the rate, 44.1 or 48 kHz (an iPhone sends 48); dividers 16, 64 and 4 for bit, word and master clock |
| AV port 2 | `0xE000A000` | direction out, format `0x00030029` (32-bit samples, I2S), then bit 0 = on |
| Common, FIFOs | `0xE0010000`, `0xE0012018` | bit 2 = port 2 on; the DMA context that feeds the port |
| DMA | `0xB5000000` | contexts 33 to 36 in a ring, each a block of 256 frames to `0xB4000000`; interrupt 12 |
| On-chip memory | `0x00400000`, 64 KB | the whole ALSA buffer: 30 blocks of 8 + 2048 bytes, and one of silence |

- **No copy in between.** The vendor's driver keeps the sound in main memory and has the DMA copy each block to the on-chip memory.
  With the modern kernel nothing else uses that memory, so `write()` puts the samples there directly.
- **A block** starts with `0x26000000 | length + 4` and a time stamp of 0. A context is queued by writing the block's place to +0x0C and
  +0x04, 0 to +0x10 and the flags `0xB8811000 | next context` to +0x24. The DMA sets bit 7 of the flags when it is done with the block.
- **The clock** is 480 MHz / (integer + fraction) / 2. The fraction is counted in taps of a delay line, which the chip first measures
  (+0xF0, +0x844), so the register values differ a little from start to start. One step is 0.7 parts per million: fine enough to follow the
  sender's clock without changing samples; not used yet.
- **The buffer is 30 blocks**, about 0.17 s.
- The S/PDIF port stays off. Volume, amplifier and light belong to the main board.
- The receiver gives itself priority over other programs. Without that, a flood of network traffic causes gaps.

## Interrupts and time

- Interrupts reach the processor only through the controller's eight priority slots. A slot holds one line, or line 1, which stands for all
  lines without a slot of their own. Without line 1 the Wi-Fi interrupt never comes. An emulator does not show this.
- The kernel needs `CONFIG_COMPAT_32BIT_TIME`; without it `sleep` in the programs returns at once.
