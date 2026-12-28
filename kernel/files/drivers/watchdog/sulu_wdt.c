// SPDX-License-Identifier: GPL-2.0
/*
 * Watchdog and restart of the BridgeCo DM860/DM870 ("Sulu"): timer 0 with "reset on expiry".
 *
 * It reaches 3.3 s at most, so the kernel refreshes it for longer timeouts. Three words that survive the reset, the
 * mailbox, choose what starts next: the maker's updater or the application. While this driver runs they ask for the
 * updater, so a system that dies always comes back somewhere reachable, until the parameter to_updater is cleared. An ordinary restart clears them; "reboot updater"
 * (the restart command string) does not. The boot code has started the watchdog already.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mod_devicetable.h>
#include <linux/platform_device.h>
#include <linux/string.h>
#include <linux/watchdog.h>

#define CFG_SET		0x00
#define CFG_CLR		0x04
#define  RUN		BIT(0)
#define  DIV16		BIT(8)
#define  RESET		BIT(31)
#define COUNT		0x10
#define LIMIT		0x20
#define MAX_COUNT	0xffffffu

static bool to_updater = true;

struct sulu_wdt {
	struct watchdog_device wdd;
	void __iomem *base, *mailbox;
	u32 rate;
};

static void ask_for_updater(struct sulu_wdt *w, bool yes)
{
	writel(yes ? 0xdeadbeef : 0, w->mailbox);
	writel(0, w->mailbox + 4);
	writel(yes ? 0x21524110 : 0, w->mailbox + 8);
}

static struct sulu_wdt *the_wdt;

/* A system that has proven itself may change this while it runs; the boot code asks for the updater again at every start. */
static int set_to_updater(const char *val, const struct kernel_param *kp)
{
	int ret = param_set_bool(val, kp);

	if (!ret && the_wdt)
		ask_for_updater(the_wdt, to_updater);
	return ret;
}

static const struct kernel_param_ops to_updater_ops = {
	.flags	= KERNEL_PARAM_OPS_FL_NOARG,
	.set	= set_to_updater,
	.get	= param_get_bool,
};
module_param_cb(to_updater, &to_updater_ops, &to_updater, 0644);
MODULE_PARM_DESC(to_updater, "a crash starts the updater (default), not the installed application");

static void run(struct sulu_wdt *w, u32 count)
{
	writel(RESET | RUN, w->base + CFG_CLR);
	writel(0, w->base + COUNT);
	writel(DIV16, w->base + CFG_SET);
	writel(count, w->base + LIMIT);
	writel(RESET | RUN, w->base + CFG_SET);
}

static int sulu_wdt_start(struct watchdog_device *wdd)
{
	run(watchdog_get_drvdata(wdd), MAX_COUNT);
	set_bit(WDOG_HW_RUNNING, &wdd->status);
	return 0;
}

static int sulu_wdt_ping(struct watchdog_device *wdd)
{
	struct sulu_wdt *w = watchdog_get_drvdata(wdd);

	writel(0, w->base + COUNT);
	return 0;
}

static int sulu_wdt_restart(struct watchdog_device *wdd, unsigned long action, void *cmd)
{
	struct sulu_wdt *w = watchdog_get_drvdata(wdd);

	ask_for_updater(w, cmd && !strcmp(cmd, "updater"));
	run(w, w->rate / 100);		/* 10 ms */
	mdelay(1000);
	return 0;
}

static const struct watchdog_info sulu_wdt_info = {
	.options	= WDIOF_SETTIMEOUT | WDIOF_KEEPALIVEPING | WDIOF_MAGICCLOSE,
	.identity	= "DM870 watchdog",
};

/* no stop: once running, it stays on */
static const struct watchdog_ops sulu_wdt_ops = {
	.owner		= THIS_MODULE,
	.start		= sulu_wdt_start,
	.ping		= sulu_wdt_ping,
	.restart	= sulu_wdt_restart,
};

static int sulu_wdt_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	struct sulu_wdt *w = devm_kzalloc(dev, sizeof(*w), GFP_KERNEL);
	struct clk *clk = devm_clk_get_enabled(dev, NULL);

	if (!w || !res)
		return -ENOMEM;
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	w->base = devm_ioremap(dev, res->start, resource_size(res));	/* shared with the timer driver */
	w->mailbox = devm_platform_ioremap_resource(pdev, 1);
	if (!w->base)
		return -ENOMEM;
	if (IS_ERR(w->mailbox))
		return PTR_ERR(w->mailbox);
	w->rate = clk_get_rate(clk) / 16;

	w->wdd.parent = dev;
	w->wdd.info = &sulu_wdt_info;
	w->wdd.ops = &sulu_wdt_ops;
	w->wdd.timeout = 45;		/* time for init to take over, see CONFIG_WATCHDOG_OPEN_TIMEOUT */
	w->wdd.min_timeout = 1;
	w->wdd.max_hw_heartbeat_ms = MAX_COUNT / (w->rate / 1000);
	watchdog_set_drvdata(&w->wdd, w);
	watchdog_set_restart_priority(&w->wdd, 192);

	ask_for_updater(w, to_updater);
	the_wdt = w;
	sulu_wdt_start(&w->wdd);
	return devm_watchdog_register_device(dev, &w->wdd);
}

static const struct of_device_id sulu_wdt_ids[] = {
	{ .compatible = "bridgeco,dm870-wdt" },
	{ }
};
MODULE_DEVICE_TABLE(of, sulu_wdt_ids);

static struct platform_driver sulu_wdt_driver = {
	.probe	= sulu_wdt_probe,
	.driver	= { .name = "sulu-wdt", .of_match_table = sulu_wdt_ids },
};
module_platform_driver(sulu_wdt_driver);
MODULE_DESCRIPTION("BridgeCo DM870 watchdog and restart");
MODULE_LICENSE("GPL");
