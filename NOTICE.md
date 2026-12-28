# Licences

Our own code is under the MIT licence ([LICENSE](LICENSE)). These parts have other terms or come from others:

| Part | Licence | From |
|---|---|---|
| `kernel/files`, `kernel/apply.sh`, `kernel/config` | GPL-2.0 (the device tree: GPL-2.0 or MIT) | for the Linux kernel |
| `airplay/shairplay-relay.patch` | LGPL-3.0-or-later | a change to [shairplay-rust](https://github.com/pawlowskialex/shairplay-rust); the notices inside the patch stay in force |
| parts of `airplay/src`, `airplay/ap2send-linux.patch`, `linux/tools/link.c` | MIT, © 2026 Alex Pawlowski ([text](airplay/LICENSE-zd1)) | [zd1](https://github.com/pawlowskialex/zd1) |
| `linux/tinflate.c`, `linux/tinf.h` | zlib ([text](linux/tinf-LICENSE)) | Joergen Ibsen |

Programs that `install.py` puts on the speaker:

| Program | Licence | Source and how it is built |
|---|---|---|
| Linux | GPL-2.0 | `linux/versions.json`, `kernel/` |
| BusyBox | GPL-2.0 | `linux/versions.json`, `linux/busybox.sh` |
| Dropbear | MIT-style, see its LICENSE file | `linux/versions.json`, `linux/dropbear.sh` |
| wpa_supplicant 2.11 | BSD, © Jouni Malinen and contributors | <https://w1.fi/releases/>, `linux/tools/make_wpa_supplicant.py` |
| airplay | our code MIT, with shairplay-rust LGPL-3.0-or-later linked in, and the Rust libraries in `airplay/Cargo.lock` | `airplay/build.sh`; you can change the library and build again |
| AAC decoder and helpers in airplay | MIT and LGPL-2.1-or-later | zd1, see above |
| musl, linked into the programs | MIT | <https://musl.libc.org> |

The licence texts are in [LICENSES/](LICENSES/); those of all libraries in [third-party.txt](LICENSES/third-party.txt).

**Source code:** every release has the complete sources of these programs beside the ready-made package: Linux, BusyBox, Dropbear,
wpa_supplicant, musl, the changed AirPlay library and the zd1 parts. Our drivers, changes and build scripts are in this repository.

**Not included, and not ours to license:** Philips' firmware and the radio's firmware (`sulu-wlan.fw`). The installer downloads them from
where others published them. The installed image keeps a few parts of Philips' firmware: its start-up code, settings and web pages.

This project has no connection with Philips, Apple, BridgeCo or their successors. Philips and Fidelio are trademarks of Philips; AirPlay,
Apple Home and iPhone are trademarks of Apple. The receiver is not certified by Apple.
