// SPDX-License-Identifier: GPL-2.0
/*
 * Sound output of the BridgeCo DM860/DM870 (AV port 2, I2S)
 *
 * Playback only: 44.1 or 48 kHz, stereo, 32-bit samples of which the upper 24 bits go out.
 *
 * The chip's DMA engine reads "packets" (a length word, a time stamp, samples) from the on-chip SRAM and feeds the
 * AV port. A chain of four DMA contexts is kept filled. Nothing else uses the SRAM, so the ALSA buffer itself lives
 * there, one packet per period, and write() copies the samples straight to it. While nothing plays, but the device is
 * open, the chain runs on with a packet of silence, so that the clocks to the main board never stop within a session.
 */
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/uio.h>
#include <linux/wait.h>
#include <sound/core.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>

#define FRAME		8			/* bytes */
#define PERIOD		256			/* frames */
#define PERIOD_BYTES	(PERIOD * FRAME)
#define PACKET		(PERIOD_BYTES + 8)
#define SRAM_SIZE	0x10000
#define PERIODS_MAX	(SRAM_SIZE / PACKET - 1)	/* the last packet is the silence */
#define SILENCE		PERIODS_MAX

/* clocks */
#define GATE_ON		0x28
#define  GATE_AV	BIT(3)
#define CAL_COUNT	0x10
#define CAL_START	0xf0
#define CAL_RESULT	0x844
#define  CAL_DONE	BIT(31)
#define  CAL_AGAIN	BIT(29)
#define  CAL_ERROR	GENMASK(30, 28)
#define PLL_USE		0x110
#define PLL_FRACTION	0x140
#define PLL_CAL		0x144
#define PLL_POST	0x148
#define  PLL_ENABLE	BIT(20)
#define PORT_CLOCK(n)	(0x500 + 0x20 * (n))	/* source, then dividers: bit, word, master */
#define  PORT_CLOCK_ON	BIT(8)
#define PLL_REFERENCE	480000000

/* AV ports */
#define PORT		2
#define AV_CTRL		0x00
#define AV_KIND		0x08
#define  KIND_I2S_S32	0x00030029
#define AV_DIRECTION	0x20
#define AV_ACTIVE	0x00			/* in the common block */
#define PTU_CONTEXT	(0x10 + 4 * PORT)	/* which DMA context feeds the port */
#define AV_FIFO		0xb4000000

/* DMA */
#define CONTEXTS	4
#define FIRST_CONTEXT	33
#define GROUP		2			/* of completion messages: interrupt 10 + group */
#define GROUP_CLEAR	(0x1c04 + 0x10 * GROUP)
#define GROUP_ENABLE	(0x1c08 + 0x10 * GROUP)
#define GROUP_DISABLE	(0x1c0c + 0x10 * GROUP)
#define GROUP_TAG	(0x1c40 + 4 * GROUP)
#define EMPTY_CLEAR(c)	(0x2810 + (c) / 32 * 4)
#define FULL_CLEAR(c)	(0x2830 + (c) / 32 * 4)
#define CONTEXT(c)	(0x4000 + 0x40 * (c))
#define  CTX_READ_OLD	0x04
#define  CTX_WRITE_AT	0x08
#define  CTX_READ_AT	0x0c
#define  CTX_COUNT	0x10
#define  CTX_FLAGS	0x24
#define   FLAGS_PACKET	(GROUP << 30 | 7 << 27 | BIT(23) | BIT(16) | BIT(12))
#define   FLAGS_EMPTY	BIT(7)
#define  CTX_WIDTHS	0x28
#define   WRITE_32BIT	BIT(24)
#define LOOKUP(c)	(0x6000 + 0x40 * (c))
#define PACKET_HEAD	(0x26000000 | (PERIOD_BYTES + 4))

struct sulu_pcm {
	void __iomem *port, *common, *ptu, *clocks, *dma;
	void __iomem *sram;
	struct snd_pcm_substream *substream;
	wait_queue_head_t wait;
	spinlock_t lock;		/* everything below */
	bool running, closing;
	unsigned int next;		/* period to queue */
	unsigned int done;		/* period being played */
	unsigned int head;		/* the oldest context in the chain */
	int slot[CONTEXTS];		/* the period each context plays; -1: silence, -2: nothing */
	unsigned long late, played;
	unsigned int rate;		/* the port runs at; 0: off */
};

static void __iomem *samples(struct sulu_pcm *s, unsigned int packet)
{
	return s->sram + packet * PACKET + 8;
}

static unsigned int context(unsigned int slot)
{
	return FIRST_CONTEXT + slot % CONTEXTS;
}

/* ---- DMA ---- */

static void queue_slot(struct sulu_pcm *s, unsigned int n)
{
	void __iomem *c = s->dma + CONTEXT(context(n));
	unsigned int packet = SILENCE;

	s->slot[n] = -1;
	if (s->running) {
		packet = s->next;
		s->slot[n] = packet;
		s->next = (packet + 1) % s->substream->runtime->periods;
	}
	writel(packet * PACKET, c + CTX_READ_AT);
	writel(packet * PACKET, c + CTX_READ_OLD);
	writel(0, c + CTX_COUNT);
	writel(FLAGS_PACKET | context(n + 1), c + CTX_FLAGS);	/* no longer empty */
}

static irqreturn_t sulu_pcm_irq(int irq, void *data)
{
	struct sulu_pcm *s = data;
	bool elapsed = false;
	unsigned int n;

	writel(readl(s->dma + GROUP_TAG), s->dma + GROUP_TAG);
	spin_lock(&s->lock);
	for (n = 0; n < CONTEXTS; n++) {
		if (s->slot[s->head] == -2 || !(readl(s->dma + CONTEXT(context(s->head)) + CTX_FLAGS) & FLAGS_EMPTY))
			break;
		if (s->slot[s->head] >= 0 && s->running) {
			s->done = (s->slot[s->head] + 1) % s->substream->runtime->periods;
			elapsed = true;
		}
		s->played++;
		if (s->closing)
			s->slot[s->head] = -2;
		else
			queue_slot(s, s->head);
		s->head = (s->head + 1) % CONTEXTS;
	}
	if (n == CONTEXTS && !s->closing)
		s->late++;
	spin_unlock(&s->lock);
	wake_up(&s->wait);
	if (elapsed)
		snd_pcm_period_elapsed(s->substream);
	return IRQ_HANDLED;
}

static void dma_start(struct sulu_pcm *s)
{
	unsigned int n, c;

	for (n = 0; n < CONTEXTS; n++) {
		c = context(n);
		writel(AV_FIFO, s->dma + CONTEXT(c) + CTX_WRITE_AT);
		writel(WRITE_32BIT, s->dma + CONTEXT(c) + CTX_WIDTHS);
		writel(c | c << 16, s->dma + LOOKUP(c));
	}
	s->head = 0;
	s->running = false;
	s->closing = false;
	for (n = 0; n < CONTEXTS; n++)
		queue_slot(s, n);
	writel(~0, s->dma + GROUP_CLEAR);
	writel(1, s->dma + GROUP_ENABLE);
	c = context(0);
	writel(BIT(c % 32), s->dma + EMPTY_CLEAR(c));
	writel(BIT(c % 32), s->dma + FULL_CLEAR(c));
}

static bool holds(struct sulu_pcm *s, int least)	/* does any context hold a slot value >= least? */
{
	unsigned long flags;
	bool yes = false;
	int n;

	spin_lock_irqsave(&s->lock, flags);
	for (n = 0; n < CONTEXTS; n++)
		yes |= s->slot[n] >= least;
	spin_unlock_irqrestore(&s->lock, flags);
	return yes;
}

/* ---- clocks and port ---- */

/*
 * The PLL makes 1024 x the sample rate: 480 MHz / (integer + 4 + fraction) / 2. The fraction counts in taps of a delay
 * line, whose length the chip measures first. One step is 0.7 ppm.
 */
static int clock_start(struct sulu_pcm *s, unsigned int rate)
{
	const u32 vco = 2 * 1024 * rate;
	u32 count = readl(s->clocks + CAL_COUNT), cal, coarse, fine, turns, steps, unit, v;
	int ret, try;

	if (!count)
		return -EIO;
	count = (count > 6 ? count : roundup(7, count)) - 6;
	for (try = 0; try < 4; try++) {
		writel(CAL_DONE | try << 8 | count, s->clocks + CAL_START);
		ret = readl_poll_timeout(s->clocks + CAL_RESULT, cal, cal & CAL_DONE, 10, 10000);
		if (ret)
			return ret;
		if (!(cal & CAL_AGAIN))
			break;
	}
	turns = FIELD_GET(GENMASK(22, 16), cal);
	coarse = FIELD_GET(GENMASK(11, 8), cal);
	fine = cal & 0xf;
	if (cal & CAL_ERROR || !coarse)
		return -EIO;
	writel((readl(s->clocks + CAL_START) << 20 & GENMASK(29, 28)) | turns << 16 | coarse << 8 | fine,
	       s->clocks + PLL_CAL);

	steps = div_u64((u64)(PLL_REFERENCE % vco) * (coarse * turns + fine) * 2048, vco);
	unit = coarse * 2048;
	v = steps % unit;
	writel(1 << 16 | 2, s->clocks + PLL_POST);
	writel(BIT(31) | (PLL_REFERENCE / vco - 4) << 21 | (steps / unit) << 15 | v, s->clocks + PLL_FRACTION);
	writel(BIT(31), s->clocks + PLL_USE);

	/* 64 bit clocks and 256 master clocks per frame, as the stock firmware */
	writel(16, s->clocks + PORT_CLOCK(PORT) + 0x4);
	writel(64, s->clocks + PORT_CLOCK(PORT) + 0x8);
	writel(4, s->clocks + PORT_CLOCK(PORT) + 0xc);
	writel(0, s->clocks + PORT_CLOCK(PORT) + 0x10);
	writel(PORT_CLOCK_ON, s->clocks + PORT_CLOCK(PORT));
	writel(1 << 16 | 2 | PLL_ENABLE, s->clocks + PLL_POST);
	return 0;
}

static void port_stop(struct sulu_pcm *s)
{
	unsigned long flags;

	spin_lock_irqsave(&s->lock, flags);
	s->closing = true;
	spin_unlock_irqrestore(&s->lock, flags);
	if (!wait_event_timeout(s->wait, !holds(s, -1), HZ / 5))
		pr_warn("sulu-pcm: the output did not finish\n");
	writel(readl(s->port + AV_CTRL) & ~1, s->port + AV_CTRL);
	writel(readl(s->common + AV_ACTIVE) & ~BIT(PORT), s->common + AV_ACTIVE);
	writel(1, s->dma + GROUP_DISABLE);
	s->rate = 0;
}

/* ---- ALSA ---- */

static const struct snd_pcm_hardware sulu_pcm_hw = {
	.info			= SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER,
	.formats		= SNDRV_PCM_FMTBIT_S32_LE,
	.rates			= SNDRV_PCM_RATE_44100 | SNDRV_PCM_RATE_48000,
	.rate_min		= 44100,
	.rate_max		= 48000,
	.channels_min		= 2,
	.channels_max		= 2,
	.buffer_bytes_max	= PERIODS_MAX * PERIOD_BYTES,
	.period_bytes_min	= PERIOD_BYTES,
	.period_bytes_max	= PERIOD_BYTES,
	.periods_min		= 2,
	.periods_max		= PERIODS_MAX,
};

static int sulu_pcm_open(struct snd_pcm_substream *substream)
{
	struct sulu_pcm *s = snd_pcm_substream_chip(substream);

	substream->runtime->hw = sulu_pcm_hw;
	s->substream = substream;
	return snd_pcm_hw_constraint_integer(substream->runtime, SNDRV_PCM_HW_PARAM_PERIODS);
}

/* the port starts here, with silence, and stops when the device is closed or gets another rate */
static int sulu_pcm_hw_params(struct snd_pcm_substream *substream, struct snd_pcm_hw_params *params)
{
	struct sulu_pcm *s = snd_pcm_substream_chip(substream);
	int ret;

	if (s->rate == params_rate(params))
		return 0;
	if (s->rate)
		port_stop(s);
	ret = clock_start(s, params_rate(params));
	if (ret)
		return ret;
	writel(FIRST_CONTEXT, s->ptu + PTU_CONTEXT);
	writel(readl(s->common + AV_ACTIVE) | BIT(PORT), s->common + AV_ACTIVE);
	writel(1, s->port + AV_DIRECTION);
	writel(KIND_I2S_S32, s->port + AV_KIND);
	writel(readl(s->port + AV_CTRL) | 1, s->port + AV_CTRL);
	dma_start(s);
	s->rate = params_rate(params);
	return 0;
}

static int sulu_pcm_close(struct snd_pcm_substream *substream)
{
	struct sulu_pcm *s = snd_pcm_substream_chip(substream);

	if (s->rate)
		port_stop(s);
	return 0;
}

static int sulu_pcm_prepare(struct snd_pcm_substream *substream)
{
	struct sulu_pcm *s = snd_pcm_substream_chip(substream);

	s->next = 0;
	s->done = 0;
	return 0;
}

static int sulu_pcm_trigger(struct snd_pcm_substream *substream, int cmd)
{
	struct sulu_pcm *s = snd_pcm_substream_chip(substream);
	int n;

	guard(spinlock_irqsave)(&s->lock);
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		s->running = true;
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
		s->running = false;
		for (n = 0; n < CONTEXTS; n++)		/* what is queued already becomes silence */
			if (s->slot[n] >= 0)
				memset_io(samples(s, s->slot[n]), 0, PERIOD_BYTES);
		return 0;
	}
	return -EINVAL;
}

/* before the buffer is filled again: wait until no context reads it */
static int sulu_pcm_sync_stop(struct snd_pcm_substream *substream)
{
	struct sulu_pcm *s = snd_pcm_substream_chip(substream);

	return wait_event_timeout(s->wait, !holds(s, 0), HZ / 5) ? 0 : -EIO;
}

static snd_pcm_uframes_t sulu_pcm_pointer(struct snd_pcm_substream *substream)
{
	struct sulu_pcm *s = snd_pcm_substream_chip(substream);
	int n, wait = 0;

	guard(spinlock_irqsave)(&s->lock);
	for (n = 0; n < CONTEXTS; n++)			/* silence still ahead of the first period */
		wait += s->running && s->slot[n] == -1;
	substream->runtime->delay = wait * PERIOD;
	return s->done * PERIOD;
}

static int sulu_pcm_copy(struct snd_pcm_substream *substream, int channel, unsigned long pos,
			 struct iov_iter *iter, unsigned long bytes)
{
	struct sulu_pcm *s = snd_pcm_substream_chip(substream);

	while (bytes) {
		unsigned long at = pos % PERIOD_BYTES, n = min(bytes, PERIOD_BYTES - at);

		if (copy_from_iter((void __force *)samples(s, pos / PERIOD_BYTES) + at, n, iter) != n)
			return -EFAULT;
		pos += n;
		bytes -= n;
	}
	return 0;
}

static int sulu_pcm_fill_silence(struct snd_pcm_substream *substream, int channel, unsigned long pos,
				 unsigned long bytes)
{
	struct sulu_pcm *s = snd_pcm_substream_chip(substream);

	while (bytes) {
		unsigned long at = pos % PERIOD_BYTES, n = min(bytes, PERIOD_BYTES - at);

		memset_io(samples(s, pos / PERIOD_BYTES) + at, 0, n);
		pos += n;
		bytes -= n;
	}
	return 0;
}

static const struct snd_pcm_ops sulu_pcm_ops = {
	.open		= sulu_pcm_open,
	.close		= sulu_pcm_close,
	.hw_params	= sulu_pcm_hw_params,
	.prepare	= sulu_pcm_prepare,
	.trigger	= sulu_pcm_trigger,
	.sync_stop	= sulu_pcm_sync_stop,
	.pointer	= sulu_pcm_pointer,
	.copy		= sulu_pcm_copy,
	.fill_silence	= sulu_pcm_fill_silence,
};

static ssize_t late_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct snd_card *card = dev_get_drvdata(dev);
	struct sulu_pcm *s = card->private_data;

	return sysfs_emit(buf, "%lu of %lu\n", s->late, s->played);
}
static DEVICE_ATTR_RO(late);

static struct attribute *sulu_pcm_attrs[] = { &dev_attr_late.attr, NULL };
ATTRIBUTE_GROUPS(sulu_pcm);

static int sulu_pcm_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct snd_card *card;
	struct sulu_pcm *s;
	struct snd_pcm *pcm;
	void __iomem **map;
	int ret, irq, i;

	ret = snd_devm_card_new(dev, 0, "AD7000W", THIS_MODULE, sizeof(*s), &card);
	if (ret)
		return ret;
	s = card->private_data;
	spin_lock_init(&s->lock);
	init_waitqueue_head(&s->wait);
	for (i = 0; i < CONTEXTS; i++)
		s->slot[i] = -2;

	/* not claimed: the Wi-Fi driver uses the clock registers too */
	map = &s->port;
	for (i = 0; i < 6; i++) {
		struct resource *r = platform_get_resource(pdev, IORESOURCE_MEM, i);

		if (!r)
			return -EINVAL;
		map[i] = i == 5 ? devm_ioremap_wc(dev, r->start, resource_size(r))
				: devm_ioremap(dev, r->start, resource_size(r));
		if (!map[i])
			return -ENOMEM;
	}
	irq = platform_get_irq(pdev, 0);
	if (irq < 0)
		return irq;

	writel(GATE_AV, s->clocks + GATE_ON);
	for (i = 0; i <= PERIODS_MAX; i++) {
		memset_io(s->sram + i * PACKET, 0, PACKET);
		writel(PACKET_HEAD, s->sram + i * PACKET);
	}
	writel(1, s->dma + GROUP_DISABLE);
	ret = devm_request_irq(dev, irq, sulu_pcm_irq, 0, "sound", s);
	if (ret)
		return ret;

	ret = snd_pcm_new(card, "I2S", 0, 1, 0, &pcm);
	if (ret)
		return ret;
	pcm->private_data = s;
	strscpy(pcm->name, "I2S");
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &sulu_pcm_ops);
	strscpy(card->driver, "sulu-pcm");
	strscpy(card->shortname, "AD7000W");
	strscpy(card->longname, "BridgeCo DM870 I2S output");
	platform_set_drvdata(pdev, card);
	return snd_card_register(card);
}

static const struct of_device_id sulu_pcm_match[] = {
	{ .compatible = "bridgeco,dm870-i2s-out" },
	{ }
};
MODULE_DEVICE_TABLE(of, sulu_pcm_match);

static struct platform_driver sulu_pcm_driver = {
	.probe	= sulu_pcm_probe,
	.driver	= {
		.name		= "sulu-pcm",
		.of_match_table	= sulu_pcm_match,
		.dev_groups	= sulu_pcm_groups,
		.suppress_bind_attrs = true,
	},
};
builtin_platform_driver(sulu_pcm_driver);

MODULE_DESCRIPTION("BridgeCo DM860/DM870 sound output");
MODULE_LICENSE("GPL");
