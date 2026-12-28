# AD7000W hardware

Identified from the FCC internal photos (FCC ID **BOU-AD7000W**, test lab Neutron Engineering, project 1107C101),
cross-checked against the stock firmware and the zd1 project's work on the same chip family. Items marked
*(photo)* are read directly from this model's FCC photos; *(datasheet)* is from the module datasheet via zd1;
*(derived)* is computed from the stock image.

**Provenance:** the board and chip photos are from the public FCC filing for FCC ID **BOU-AD7000W** (test lab
Neutron Engineering Inc., project **1107C101**, filed 2011-08-16). The case was **not opened**: these
are the regulator's internal photos. Anyone can re-fetch them from the FCC filing to verify the chip markings.

## Boards

The speaker is two boards: a **main board** and a **removable network module** that plugs into it through a long
double-row connector, **J2**.

### Network module — `NM-103-BB` (323A70240317) *(photo)*

A self-contained BridgeCo "JukeBlox" card, the same NM-103 / CR870 family that the zd1 project reverse-engineered
on the B&W Zeppelin Air. On it:

| Part | Marking | Identification |
|---|---|---|
| SoC | `bridgeco` | **BridgeCo DM870** — ARM926EJ-S, little-endian, ~240 MHz, little-endian *(datasheet)* |
| NOR flash | `MXIC MX29GL640EHT2I-70G` (U27) | **8 MiB (64 Mbit) parallel NOR**, 70 ns, memory-mapped at 0x40000000 *(photo + derived)* |
| SDRAM | `Hynix H57V1262GTR-60C` (U4) | **16 MiB (128 Mbit)**, 166 MHz *(photo)* |
| Wi-Fi | shielded can + 2 antenna leads | on-chip WILD MAC + Eagle 6201-class RF, 802.11b/g 2.4 GHz *(photo + datasheet)* |

The 8 MiB NOR size is independently confirmed by the stock image's own addresses (`bcdtool info`): the resources
section is mapped to NOR+0x720000 and ends at NOR+0x7585a0, so the device needs ≥ ~7.4 MiB of a 8 MiB part.

### Main board — `AD7000W V01.0` *(photo)*

Carries the USB-A host port (plays/charges iPod/iPhone; also the `file://USB/0/AD7000W_FW.fw` update path), the
3.5 mm AUX line-in, the DC power jack, the audio amplifier (2×2.5" drivers, 10 W RMS), and the J2 socket for the
module. The stock firmware's `MCUPresent = 0` means there is no second application processor whose firmware the
updater has to flash. A controller on the main board handles volume, buttons, light and amplifier.

## J2 connector — serial console and JTAG *(datasheet, same module family)*

The module's J2 edge carries the debug interfaces. These pin numbers are from the CR/NM-103 module datasheet and
were verified on hardware by the zd1 project on the same module family; they should hold for this card but are
**unconfirmed on an AD7000W unit**.

| Interface | J2 pins | Notes |
|---|---|---|
| **UART1 console** | **RXD1 = 35, TXD1 = 37** | 3.3 V, **115200 8N1**. The console for BL1, BL2, the app's shell, and Linux. No RTS/CTS. |
| UART0 | RXD0 = 33, TXD0 = 31 | iPod control on some products; not the console |
| JTAG | TMS 22, TCK 24, TDI 26, TDO 28 | ARM926EJ-S, JTAG IDCODE 0x15900f0f; J-Link + OpenOCD, 3.3 V VTref, 1 MHz works |

**⚠ 3.3 V logic. Use a 3.3 V USB-serial adapter, never a 5 V or true-RS-232 one.**

## Why this matters for recovery

BL1 (the mask/first bootloader) opens a **2-second serial window at power-up on UART1, 115200**: sending `0x01`
or `0x02` during it opens the BL1 menu — download BL2 over XModem, start the app, start BL2, show info. That path
is in ROM/BL1 and runs **even if the application is bricked**, as long as BL1 is intact. So a working UART1 console
is the real recovery backstop, and the single most useful thing to wire up before flashing anything risky.

Because the module is removable and NOR is socketed only electrically (soldered to the module, not the main board),
a last-resort recovery is to read/rewrite the MX29GL640E directly with a parallel-NOR programmer — but the UART
console should make that unnecessary.

## Not known

Where RXD1/TXD1 (J2 35/37) come out on the main board. What the main board's own controller does is in
[main-board.md](main-board.md).
