// SPDX-License-Identifier: GPL-2.0
/*
 * Interrupt controller of the BridgeCo DM860/DM870 ("Sulu").
 *
 * 128 lines. Reading ACK gives the pending line with the highest priority and puts it in service; writing its number to
 * EOI ends that. Line 0 means "nothing". The registers share a page with the timers and the GPIO block.
 *
 * Interrupts reach the processor through eight priority slots, each with an enable bit. A slot holds one line, or line 1,
 * which stands for all lines without a slot of their own. Without line 1 in a slot those stay pending for ever
 * (measured on the AD7000W).
 */
#include <linux/bits.h>
#include <linux/io.h>
#include <linux/irq.h>
#include <linux/irqchip.h>
#include <linux/irqdomain.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/unaligned.h>
#include <asm/exception.h>

#define CFG_SET		0x080	/* bit 0: hold interrupts back during set-up */
#define CFG_CLR		0x084
#define SLOT_SET	0x088	/* the same for the slots */
#define SLOT_CLR	0x08c
#define ACK		0x090
#define EOI		0x098
#define SLOTS		0x100	/* one line number per byte */
#define  EMPTY		0x7f
#define  ORDINARY	1	/* all lines that have no slot */
#define PEND_CLR	0x140
#define MASK_SET	0x180	/* 1 = enabled */
#define MASK_CLR	0x190
#define LINES		128

static void __iomem *base;
static struct irq_domain *domain;
static u8 slots[8] = { [0 ... 5] = EMPTY, ORDINARY, EMPTY };

static int slot_of(irq_hw_number_t line)
{
	int i;

	for (i = 0; i < 8; i++)
		if (slots[i] == line)
			return i;
	return -1;
}

static void enable(struct irq_data *d, bool on)
{
	int slot = slot_of(d->hwirq);

	if (slot >= 0)
		writel_relaxed(BIT(slot), base + (on ? SLOT_SET : SLOT_CLR));
	else
		writel_relaxed(BIT(d->hwirq % 32), base + (on ? MASK_SET : MASK_CLR) + d->hwirq / 32 * 4);
}

static void sulu_irq_mask(struct irq_data *d)
{
	enable(d, false);
}

static void sulu_irq_unmask(struct irq_data *d)
{
	enable(d, true);
}

static void sulu_irq_eoi(struct irq_data *d)
{
	writel_relaxed(d->hwirq, base + EOI);
}

static struct irq_chip sulu_irq_chip = {
	.name		= "sulu",
	.irq_mask	= sulu_irq_mask,
	.irq_unmask	= sulu_irq_unmask,
	.irq_eoi	= sulu_irq_eoi,
};

static int sulu_irq_map(struct irq_domain *d, unsigned int virq, irq_hw_number_t hw)
{
	irq_set_chip_and_handler(virq, &sulu_irq_chip, handle_fasteoi_irq);
	irq_set_probe(virq);
	return 0;
}

static const struct irq_domain_ops sulu_irq_ops = {
	.map	= sulu_irq_map,
	.xlate	= irq_domain_xlate_onecell,
};

static void __exception_irq_entry sulu_handle_irq(struct pt_regs *regs)
{
	u32 hw = readl_relaxed(base + ACK);

	if (hw && hw < LINES)
		generic_handle_domain_irq(domain, hw);
}

static int __init sulu_irq_init(struct device_node *node, struct device_node *parent)
{
	int i;

	base = of_iomap(node, 0);
	if (!base)
		return -ENXIO;

	writel_relaxed(1, base + CFG_SET);
	for (i = 0; i < LINES / 32; i++) {
		writel_relaxed(~0, base + MASK_CLR + i * 4);
		writel_relaxed(~0, base + PEND_CLR + i * 4);	/* what an earlier system left behind */
	}
	writel_relaxed(0xff, base + SLOT_CLR);
	of_property_read_u8_array(node, "bridgeco,slots", slots, 8);
	writel_relaxed(get_unaligned_le32(slots), base + SLOTS);
	writel_relaxed(get_unaligned_le32(slots + 4), base + SLOTS + 4);

	domain = irq_domain_create_linear(of_fwnode_handle(node), LINES, &sulu_irq_ops, NULL);
	if (!domain)
		return -ENOMEM;
	set_handle_irq(sulu_handle_irq);

	i = slot_of(ORDINARY);
	if (i >= 0)
		writel_relaxed(BIT(i), base + SLOT_SET);
	writel_relaxed(2, base + CFG_CLR);
	writel_relaxed(1, base + CFG_CLR);
	return 0;
}
IRQCHIP_DECLARE(sulu, "bridgeco,dm870-intc", sulu_irq_init);
