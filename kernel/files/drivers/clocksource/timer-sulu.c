// SPDX-License-Identifier: GPL-2.0
/*
 * Timers of the BridgeCo DM860/DM870 ("Sulu"): a free running 32-bit counter as the clock, and timer 2 for events.
 * Timer 0 is the watchdog (sulu_wdt.c). The timers are 24 bits wide, so at 80 MHz an event is at most 0.2 s away.
 */
#include <linux/clk.h>
#include <linux/clockchips.h>
#include <linux/clocksource.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/sched_clock.h>

#define CFG_SET		0x00
#define CFG_CLR		0x04
#define  RUN(n)		BIT(n)
#define  ONESHOT(n)	BIT(4 + (n))
#define  DIV16(n)	BIT(8 + (n))
#define  STAMP_RUN	BIT(12)
#define COUNT(n)	(0x10 + 4 * (n))
#define LIMIT(n)	(0x20 + 4 * (n))
#define STAMP		0x30
#define EV		2

static void __iomem *base;
static u32 per_tick;

static u64 notrace sulu_sched_read(void)
{
	return readl_relaxed(base + STAMP);
}

static void start(u32 ticks)
{
	writel_relaxed(RUN(EV), base + CFG_CLR);
	writel_relaxed(ticks, base + LIMIT(EV));
	writel_relaxed(0, base + COUNT(EV));
	writel_relaxed(RUN(EV), base + CFG_SET);
}

static int sulu_next_event(unsigned long ticks, struct clock_event_device *ce)
{
	start(ticks);
	return 0;
}

static int sulu_shutdown(struct clock_event_device *ce)
{
	writel_relaxed(RUN(EV), base + CFG_CLR);
	return 0;
}

static int sulu_periodic(struct clock_event_device *ce)
{
	start(per_tick);
	return 0;
}

static struct clock_event_device sulu_ce = {
	.name			= "sulu",
	.rating			= 300,
	.features		= CLOCK_EVT_FEAT_PERIODIC | CLOCK_EVT_FEAT_ONESHOT,
	.set_next_event		= sulu_next_event,
	.set_state_shutdown	= sulu_shutdown,
	.set_state_oneshot	= sulu_shutdown,
	.set_state_periodic	= sulu_periodic,
	.tick_resume		= sulu_shutdown,
};

static irqreturn_t sulu_timer_irq(int irq, void *data)
{
	struct clock_event_device *ce = data;

	/* the timer starts over by itself; the vendor kernel never uses the one-shot bit, so neither do we */
	if (clockevent_state_oneshot(ce))
		sulu_shutdown(ce);
	ce->event_handler(ce);
	return IRQ_HANDLED;
}

static int __init sulu_timer_init(struct device_node *node)
{
	unsigned long rate;
	struct clk *clk;
	int irq, ret;

	base = of_iomap(node, 0);
	irq = irq_of_parse_and_map(node, 0);
	clk = of_clk_get(node, 0);
	if (!base || !irq || IS_ERR(clk))
		return -ENXIO;
	clk_prepare_enable(clk);
	rate = clk_get_rate(clk);
	per_tick = DIV_ROUND_CLOSEST(rate, HZ);

	writel_relaxed(STAMP_RUN | RUN(EV) | ONESHOT(EV) | DIV16(EV), base + CFG_CLR);
	writel_relaxed(0, base + STAMP);
	writel_relaxed(STAMP_RUN, base + CFG_SET);
	sched_clock_register(sulu_sched_read, 32, rate);
	ret = clocksource_mmio_init(base + STAMP, "sulu", rate, 400, 32, clocksource_mmio_readl_up);
	if (ret)
		return ret;

	ret = request_irq(irq, sulu_timer_irq, IRQF_TIMER | IRQF_IRQPOLL, "sulu-timer", &sulu_ce);
	if (ret)
		return ret;
	sulu_ce.cpumask = cpu_possible_mask;
	sulu_ce.irq = irq;
	clockevents_config_and_register(&sulu_ce, rate, 0x100, 0xffffff);
	return 0;
}
TIMER_OF_DECLARE(sulu, "bridgeco,dm870-timer", sulu_timer_init);
