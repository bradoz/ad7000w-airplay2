# AirPlay receiver

AirPlay 1 and 2 for the speaker. It is built on [shairplay-rust](https://github.com/pawlowskialex/shairplay-rust)
(LGPL-3.0-or-later). The output timing and the AAC decoder come from [zd1](https://github.com/pawlowskialex/zd1) (MIT, `LICENSE-zd1`).

Our own parts: `device.rs` (the sound driver without alsa-lib), `speaker.rs` (volume and play state for the main board), `guard.rs` (the
system calls it may use), `main.rs`. `shairplay-relay.patch` adds the Home app's display and controls to the library (below);
`library.sh` puts the changed library beside this folder. The patch is under the library's licence.

## Build

On Ubuntu 24.04 or in WSL, from a folder on Linux's own disk: `setup.sh` once, as root, then `./build.sh airplay.out`. `linux/make.py` does
the build by itself. Tests: `cargo test`. Windows with Smart App Control blocks cargo's build scripts, so it does not build there directly.

`ap2send-linux.patch` makes zd1's test sender `ap2send` build on Linux. When testing from WSL, use `CLOCK_MONOTONIC_RAW`: the usual clock can run
too fast there, which looks like a fault in the receiver.

## Results on the speaker

An iPhone sends AAC at 48 kHz: within 0.5 ms of the phone's clock once settled, about 11 % processor and 3.3 MB of memory. The first ten
seconds of a stream may be off by up to 0.2 s. Changing songs leaves about half a second of silence.

Not tested: Mac and Apple TV as senders, lossless audio.

## Apple Home controls

Artwork and controls in the Home app need three things, as in Shairport Sync 5.9 (`mrp/mrp_relay.c`):

1. **The pairing service identifier in capitals.** `psi` in the `_airplay._tcp` record and in `GET /info` must be an uppercase UUID. `pi`
   stays in lowercase.
2. **The relay.** A controller (home hub, iPhone) opens a remote-control-only connection with a type 130 stream and sends MediaRemote
   messages as `POST /command` with `X-Apple-StreamID`. The receiver opens a session with the device that plays (`remoteConrolSessionCreate`,
   spelled so, on its event channel), passes messages both ways without understanding them, and closes the controllers when the
   player leaves. On an event channel, the next request waits for the answer to the one before, or 2 s.
3. **Status flag bit 11** in the record while a player that supports relays is connected.

After a change of `psi` the speaker must be removed from the home and added again. Whoever may play may also see and control what plays.
A message may have 2 MB; at most 1 MB waits for a controller, then it is closed.

**Limitation:** the Home app's front screen says "None Playing" while the speaker plays. Status flag bits 17 and 19 did not change that.

## Open points

- The receiver keeps to the sender's clock by dropping or repeating samples. The sound clock could follow it instead, in steps of 0.7 ppm.
- An iPhone once refused four relay messages just after the session opened. Music was not affected, and it did not happen again.
