# The main board: light, buttons, volume, amplifier

The Wi-Fi module does not drive the light, buttons, volume or amplifier. A controller on the main board does, and asks
the module for its state over a serial link (SPI: the controller is master, the module answers). Everything marked
"seen" was read from one speaker, mostly with the stock firmware's debug shell. The meaning of the messages comes from the
[zd1](https://github.com/pawlowskialex/zd1) notes about a sister module (MIT licence); they fit what was seen so far.

## The link

SPI slave at 0xB1002000, configuration 0x005EF101 (seen; the same as zd1). GPIO 6 is the "I have something for you"
line. Messages are `type register data`; type 0/1 = write/read of two bytes, 2/3 = write/read of any length. Data bytes
0x27 and 0xFF are escaped (`27 27`, `27 01`).

Unlike zd1's controller, ours reads **register 0** to take the next queued message, and the module answers with that
message's own type and register (seen). When nothing is queued it asks for registers 17, 56 and 50, about five times a second.

| Register | Content (seen) | Meaning |
|---|---|---|
| 17 | `21 00` | module state; 0x21 = ready, 0x23 = updater running (zd1) |
| 50 | `"02"` while joining, `"22"` when joined | network state; both not `0` = connected |
| 56 | IP address as text, zero-terminated | |
| 55, 59, 61 | `"1"`, `"0"`, `"0"` | DHCP, proxy, proxy port |
| 64 | `03 03 01 b4` | volume: last byte is the attenuation, 0 loudest, 0xF0 quietest, above = mute. AirPlay 25 % gave 0xB4 = 180/240 |
| 71 | XML, at most 256 bytes per message | `<view id="status">` with `<icon id="play">play</icon>` or `empty`; `<update id="play">` with buffer level, `timet` (length), `timep` (position) |
| 227 | `02 ..` when AirPlay starts, `03 ..` when it stops | |

Start of an AirPlay stream (seen): several exchanges on register 64 in both directions, 227 = 2, XML with
`busy` = 1, then XML with `play`, then the position once a second. End: 227 = 3, XML with `empty`.

**The light** follows these answers: with Linux reporting `21 00` in register 17 and `"22"` in register 50 it is solid
green, as with stock.

## Sound output

The module sends I2S from AV port 2 all the time, silence when nothing plays (seen: registers identical idle and
playing). 44.1 kHz, 24-bit, left-justified, port kind 0x22. The master clock is **256 x the sample rate**: the stock
settings say `MCLK_32_44_48` = 2, the third entry of 128/192/256/384/512FS, and the shell shows 11.29 MHz. zd1
uses 512. The volume is applied on the main board: samples go out at full scale.

Our driver uses the same clock (divider 0xE000754C = 4, which reads back as 0).

## Pins (stock, seen)

- Pad matrix 0xE0013000: `102 703 F01 706 103 207`, +0x20 = 0x20, +0x24 = 1, the rest 0. zd1 has 307 instead of 207.
- GPIO 0xFFFF0400: outputs 6, 8, 10, 11, 12; levels register 0x1D00 (6 low, the others high).
- Clock gates as Linux leaves them (0x00FFFFED); 0xE0007040 = 0x00200000, 0xE0007050 = 0x3F.

## Volume

- **Changed at the speaker:** the controller writes register 64 with `03 03 01 vv`, the same form we send, in steps of 7. The receiver
  sends the value back and tells the phone, so the buttons and the phone's slider work together.
- **Scale**, as in the stock firmware: the phone's 25 % is 0xB4, 100 % is 0 (loudest). The menu can set a limit; there is none by default.
- **At the start of a stream,** a volume sent within 0.1 s of "playing" has no effect. The receiver sends it again after 0.7 s and 2.2 s.

## Buttons and light

A blue light on the front. On the back: power on/off, volume up, volume down, and a button with a light in it.

- **Flashing red: waiting.** After hours without music the light in the back button flashes red. Every message to the board makes it solid red
  for about 5 s. As soon as music plays, it goes green. It looks like the main board's power saving.
- **The button with the light sends nothing on a short press,** so it cannot be given another function. A long press starts the Wi-Fi setup
  in the stock firmware; under our system it is not tested.
