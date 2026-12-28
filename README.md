# Modern Linux for the Philips Fidelio AD7000W

A complete new operating system for the discontinued Philips Fidelio SoundAvia AD7000W speaker (2012). Philips' system makes way
for a **current Linux kernel (6.18)**, new drivers and an AirPlay 2 receiver. It is installed over Wi-Fi; the case stays closed.

| | Philips' firmware | This system |
|---|---|---|
| Operating system | KnOS, last updated in April 2012 | Linux 6.18, a long-term kernel from 2025 that still gets security fixes |
| Drivers for Wi-Fi, sound, interrupts, timers, watchdog | closed | new, open source, written for this chip (BridgeCo DM870) |
| AirPlay | 1 | 2, with Apple Home, controls, artwork, and a PIN if you want one |
| Settings | web page without a password | menu over SSH (Dropbear 2026) |
| Structure | one large program | separate programs on a read-only file system; the AirPlay receiver and the Wi-Fi login run without root rights |

What stays from Philips: the start-up code and the updater, which is the safety net if an installation fails. The radio chip also still needs
its maker's own firmware.

All of it runs in 16 MB of memory and 8 MB of flash, with about 5 MB free. As far as we know it is the first port of a current kernel to this chip
family. How it works: [docs/modern-kernel.md](docs/modern-kernel.md).

It does one thing: play what an iPhone, iPad, Mac or Apple TV sends.

> **Experimental, and it can break the speaker for good.** Tested on **one** speaker. Use at your own risk.
> Not affiliated with Philips or Apple, and not certified by Apple.

**[How to install it, step by step](docs/install.md)**: about ten minutes, with any computer that has Python. The same installer can put
Philips' firmware back.

**Known limits:** WPA2 on 2.4 GHz only; no multiroom sync; no internet radio; the front page of the Home app shows "None Playing" while
music plays; the receiver's code for Apple's protocol comes from reverse engineering, so an update from Apple could stop it working. Forged
Wi-Fi packets were not tested against the new Wi-Fi driver.

**Licences:** our code is MIT; other parts have other terms, see [NOTICE.md](NOTICE.md).

## For developers

| | |
|---|---|
| [docs/modern-kernel.md](docs/modern-kernel.md) | how the system works: start, drivers, security, building |
| [kernel/](kernel/README.md) | the kernel drivers |
| [airplay/](airplay/README.md) | the AirPlay receiver |
| [docs/update-recovery.md](docs/update-recovery.md) | how images get onto the speaker, and what happens when something fails |
| [docs/hardware.md](docs/hardware.md), [docs/main-board.md](docs/main-board.md) | chips and connectors; volume, buttons and light |
| [docs/device.md](docs/device.md), [docs/format.md](docs/format.md), [docs/cne-format.md](docs/cne-format.md) | Philips' firmware: network services, image format and a tool for it, settings |

Tests: `python -m unittest discover -s tests`. Set `BCD_IMAGE` to the path of a real image to include it in the round-trip test.

## Related work

[zd1](https://github.com/pawlowskialex/zd1) is replacement firmware for the B&W Zeppelin Air, on the same chip family. This project owes much
to its hardware notes and audio code. Its images are **not** compatible with this speaker.
