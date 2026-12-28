// SPDX-License-Identifier: GPL-2.0
/*
 * Console on the DM870's second serial port, polled, without its interrupt or line settings. The speaker does not bring
 * the port out; this is for the emulator, where it shows the kernel's messages from the first line on (earlycon).
 */
#include <linux/console.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/serial_core.h>
#include "hvc_console.h"

#define RX	0xe00
#define TX	0xe80
#define RXFILL	0xf18
#define TXFREE	0xf1c

static void __iomem *port;

static ssize_t sulu_get(uint32_t vt, u8 *buf, size_t n)
{
	size_t i;

	for (i = 0; i < n && readl_relaxed(port + RXFILL); i++)
		buf[i] = readb_relaxed(port + RX);
	return i;
}

static ssize_t sulu_put(uint32_t vt, const u8 *buf, size_t n)
{
	size_t i;

	for (i = 0; i < n && readl_relaxed(port + TXFREE); i++)
		writeb_relaxed(buf[i], port + TX);
	return i;
}

static const struct hv_ops sulu_ops = { .get_chars = sulu_get, .put_chars = sulu_put };

static int __init hvc_sulu_console_init(void)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "bridgeco,dm870-uart");

	if (!np || !of_device_is_available(np))
		return -ENODEV;
	port = of_iomap(np, 0);
	return port ? hvc_instantiate(0, 0, &sulu_ops) : -ENXIO;
}
console_initcall(hvc_sulu_console_init);

static int __init hvc_sulu_init(void)
{
	return port ? PTR_ERR_OR_ZERO(hvc_alloc(0, 0, &sulu_ops, 16)) : -ENODEV;
}
device_initcall(hvc_sulu_init);

static void early_putc(struct uart_port *p, unsigned char c)
{
	int n = 100000;

	while (!readl_relaxed(p->membase + TXFREE) && --n)
		cpu_relax();
	writeb_relaxed(c, p->membase + TX);
}

static void early_write(struct console *con, const char *s, unsigned int n)
{
	struct earlycon_device *dev = con->data;

	uart_console_write(&dev->port, s, n, early_putc);
}

static int __init early_setup(struct earlycon_device *dev, const char *options)
{
	if (!dev->port.membase)
		return -ENODEV;
	dev->con->write = early_write;
	return 0;
}
EARLYCON_DECLARE(sulu, early_setup);
OF_EARLYCON_DECLARE(sulu, "bridgeco,dm870-uart", early_setup);

/*
 * "earlycon=memlog,ADDRESS": the last 4 KB of messages in one page of reserved memory, from the first message on. The
 * speaker has no reachable port; the page survives a restart and the next system reads it. Word 0: "SLOG", word 1: the
 * number of characters written so far, then the ring.
 */
#define MEMLOG_SIZE 4088

static void memlog_write(struct console *con, const char *s, unsigned int n)
{
	struct earlycon_device *dev = con->data;
	void __iomem *m = dev->port.membase;
	u32 pos = readl(m + 4);

	while (n--)
		writeb(*s++, m + 8 + pos++ % MEMLOG_SIZE);
	writel(pos, m + 4);
}

static int __init memlog_setup(struct earlycon_device *dev, const char *options)
{
	if (!dev->port.membase)
		return -ENODEV;
	writel(0, dev->port.membase + 4);
	writel(0x474f4c53, dev->port.membase);
	dev->con->write = memlog_write;
	return 0;
}
EARLYCON_DECLARE(memlog, memlog_setup);
