# Drivers for a modern Linux kernel

For Linux 6.18 on the BridgeCo DM870 in the AD7000W. `sh apply.sh LINUX_SOURCE` copies `files/` into a kernel tree and adds the
menu entries. Enable `ARCH_SULU`, `SULU_WATCHDOG`, `HVC_SULU`, `SULU_WLAN`, `SND_ARM`, `SND_SULU` and `COMPAT_32BIT_TIME`,
and for the file system in the flash `CRAMFS_MTD` and `MTD_PHYSMAP_OF`. `config` is the complete configuration in use;
`python ../linux/make.py --only Image` does all of it.

| File | For |
|---|---|
| `drivers/irqchip/irq-sulu.c` | interrupt controller |
| `drivers/clocksource/timer-sulu.c` | clock and timer |
| `drivers/watchdog/sulu_wdt.c` | watchdog, restart, choice of what starts next |
| `drivers/tty/hvc/hvc_sulu.c` | console for the emulator; early messages kept in memory |
| `drivers/net/wireless/sulu/` | Wi-Fi (802.11b/g, WPA2); needs the vendor's firmware file |
| `sound/arm/sulu_pcm.c` | sound output: 44.1 or 48 kHz stereo to the main board |
| `arch/arm/boot/dts/bridgeco/` | description of the chip and the speaker |

How it is started and tested: [../docs/modern-kernel.md](../docs/modern-kernel.md).
