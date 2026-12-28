#!/bin/sh
# apply.sh LINUX_SOURCE: add the speaker's drivers to an unpacked Linux 6.18 tree. Can be repeated.
set -e
T=$1; H=$(dirname "$(realpath "$0")")
[ -f "$T/Kbuild" ] || { echo "not a kernel source tree: $T"; exit 1; }
cp -r "$H/files/." "$T/"
line() { grep -qF "$2" "$T/$1" || printf '%s\n' "$2" >> "$T/$1"; }
line drivers/irqchip/Makefile 'obj-$(CONFIG_ARCH_SULU) += irq-sulu.o'
line drivers/clocksource/Makefile 'obj-$(CONFIG_ARCH_SULU) += timer-sulu.o'
line drivers/watchdog/Makefile 'obj-$(CONFIG_SULU_WATCHDOG) += sulu_wdt.o'
line drivers/tty/hvc/Makefile 'obj-$(CONFIG_HVC_SULU) += hvc_sulu.o'
line drivers/net/wireless/Makefile 'obj-$(CONFIG_SULU_WLAN) += sulu/'
grep -q sulu "$T/drivers/net/wireless/Kconfig" || sed -i 's#^source "drivers/net/wireless/ti/Kconfig"#source "drivers/net/wireless/sulu/Kconfig"\n&#' "$T/drivers/net/wireless/Kconfig"
line sound/arm/Makefile 'obj-$(CONFIG_SND_SULU) += sulu_pcm.o'
grep -q SND_SULU "$T/sound/arm/Kconfig" || sed -i '0,/^if SND_ARM$/s##&\n\nconfig SND_SULU\n\tbool "BridgeCo DM870 sound output"\n\tdepends on ARCH_SULU\n\tselect SND_PCM\n\thelp\n\t  44.1 or 48 kHz stereo to the main board.\n#' "$T/sound/arm/Kconfig"
line arch/arm/boot/dts/Makefile 'subdir-y += bridgeco'
grep -q mach-sulu "$T/arch/arm/Kconfig" || sed -i 's#^source "arch/arm/mach-versatile/Kconfig"#source "arch/arm/mach-sulu/Kconfig"\n\n&#' "$T/arch/arm/Kconfig"
grep -q SULU_WATCHDOG "$T/drivers/watchdog/Kconfig" || sed -i '0,/^config SOFT_WATCHDOG$/s##config SULU_WATCHDOG\n\tbool "BridgeCo DM870 watchdog"\n\tdepends on ARCH_SULU\n\tselect WATCHDOG_CORE\n\thelp\n\t  Watchdog, restart and the choice between updater and application.\n\n&#' "$T/drivers/watchdog/Kconfig"
grep -q HVC_SULU "$T/drivers/tty/hvc/Kconfig" || sed -i '0,/^config HVC_DCC$/s##config HVC_SULU\n\tbool "BridgeCo DM870 serial console, polled"\n\tdepends on ARCH_SULU\n\tselect HVC_DRIVER\n\tselect SERIAL_CORE\n\tselect SERIAL_CORE_CONSOLE\n\tselect SERIAL_EARLYCON\n\thelp\n\t  For the emulator.\n\n&#' "$T/drivers/tty/hvc/Kconfig"
grep -q "mach-sulu" "$T/arch/arm/Kconfig" && grep -q SULU_WATCHDOG "$T/drivers/watchdog/Kconfig" && grep -q HVC_SULU "$T/drivers/tty/hvc/Kconfig" && echo applied
