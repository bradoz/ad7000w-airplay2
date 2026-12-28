// SPDX-License-Identifier: GPL-2.0
/*
 * Wi-Fi ("WILD", 802.11b/g) of the BridgeCo DM860/DM870: a second processor with 128 KB of shared memory and firmware of
 * its own. Written from the behaviour of the vendor's sulu_wlan.ko for Linux 2.6.24.
 *
 * Shared memory, last 16 bytes: a word we clear, the places of the event and the command queue, and the version. A queue
 * is one word, slots << 16 | data words per slot, then the slots: owner << 16 | sequence, message << 16 | length in bytes,
 * data. Owner 0: free, 2: filled. The firmware looks at the command queue by itself; events come with an interrupt.
 *
 * Frames are in ordinary memory. A buffer starts with a descriptor (struct frame), then the 802.11 header, padded to 4
 * bytes, then the body. The firmware puts fragments together and does CCMP completely, packet numbers included.
 */
#include <linux/crc32.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/etherdevice.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of_net.h>
#include <linux/platform_device.h>
#include <linux/unaligned.h>
#include <net/mac80211.h>

#define SRAM_SIZE	0x20000
#define SIGNATURE	0x1fff0
#define VERSION		0xbc0bc002

/* in "mac" */
#define IRQ_CAUSE	0x580
#define IRQ_ENABLE	0x584
#define IRQ_STATUS	0x588
#define IRQ_CAUSE2	0x590
#define  IRQ_HOST	BIT(15)

/* in "clocks", shared with the rest of the chip */
#define RESET_SET	0x20
#define RESET_CLR	0x24
#define  RESET_WILD	BIT(1)
#define GATE_ON		0x28
#define GATE_OFF	0x2c
#define  GATE_WILD	BIT(19)
#define MISC		0x40
#define  MISC_WILD	BIT(15)

/* in "pads" */
#define SWMTX_WILD	0x28

enum {				/* commands; one number each, unless noted */
	CMD_START	= 1,	/* no data */
	CMD_TX		= 3,	/* address, offset of the body's end, queue << 16 | offset of the body */
	CMD_RX_BUFFER	= 4,	/* address */
	CMD_MAC_ADDRESS	= 5,	/* 6 bytes */
	CMD_MODE	= 6,	/* 1: station, 2: ad hoc or monitor */
	CMD_CHANNEL	= 7,
	CMD_BSSID	= 8,	/* 6 bytes */
	CMD_SLOT_TIME	= 9,	/* us */
	CMD_SHORT_PREAMBLE = 10,
	CMD_CTS_PROTECTION = 11,
	CMD_FRAGMENT	= 12,
	CMD_RTS		= 13,
	CMD_QUEUE	= 14,	/* queue, cw_min << 16 | cw_max, aifs << 16 | txop */
	CMD_KEY		= 18,	/* length of the whole, number of this part, up to 10 bytes of struct wild_key */
	CMD_POWER	= 21,	/* dBm */
};

enum {				/* events */
	EV_STARTED	= 1,
	EV_RX		= 2,	/* address */
	EV_TX_DONE	= 3,	/* address, 1 if acknowledged, retries */
	EV_COUNTERS	= 4,
	EV_DEBUG	= 5,
	EV_MIC_FAILURE	= 6,
	EV_ABORT	= 7,	/* registers */
	EV_ASSERT	= 8,	/* two numbers, line, file name */
	EV_KEY		= 9,
};

struct frame {
	__le32 start;		/* of the header, from here */
	__le32 header, body;	/* lengths */
	__le32 word[5];		/* sent: 4 times rate << 16 | rate in 100 kb/s, power. received: signal, ?, rate, time */
};

struct wild_key {
	u8 index, length, cipher, zero;
	u8 address[ETH_ALEN];
	u8 key[16];
};
#define CIPHER_NONE	0xff
#define CIPHER_CCMP	3

#define BUFFER		0x660
#define TX_BUFFERS	4
#define RX_BUFFERS	4
#define EVENTS		32
#define NO_FRAGMENT	2352
#define NO_RTS		2353

struct queue {
	u32 at;
	unsigned int slots, stride;	/* in bytes */
	u16 seq;
};

struct sulu_wlan {
	struct ieee80211_hw *hw;
	struct device *dev;
	void __iomem *sram, *mac, *clocks, *pads;
	int irq;
	spinlock_t lock;		/* the command queue and tx[] */
	struct queue cmd, ev;
	u32 crc;			/* of the firmware file as it was read */
	bool started, dead;
	u8 pair_keys, group_keys;	/* a bit for each key this run of the firmware has */
	struct work_struct restart;
	struct completion up;

	void *buffers;
	dma_addr_t bus;
	struct sk_buff *tx[TX_BUFFERS];
	bool stopped;
	u16 tx_seq, qos_seq;
	u32 power;

	struct ieee80211_vif *vif;
	struct ieee80211_supported_band band;
};

static bool trace;
module_param(trace, bool, 0644);
MODULE_PARM_DESC(trace, "print what goes to and comes from the radio");

#define CHAN(n, f) { .band = NL80211_BAND_2GHZ, .center_freq = f, .hw_value = n, .max_power = 20 }
static struct ieee80211_channel sulu_channels[] = {
	CHAN(1, 2412), CHAN(2, 2417), CHAN(3, 2422), CHAN(4, 2427), CHAN(5, 2432), CHAN(6, 2437), CHAN(7, 2442),
	CHAN(8, 2447), CHAN(9, 2452), CHAN(10, 2457), CHAN(11, 2462), CHAN(12, 2467), CHAN(13, 2472),
};

static struct ieee80211_rate sulu_rates[] = {
	{ .bitrate = 10 },
	{ .bitrate = 20, .flags = IEEE80211_RATE_SHORT_PREAMBLE },
	{ .bitrate = 55, .flags = IEEE80211_RATE_SHORT_PREAMBLE },
	{ .bitrate = 110, .flags = IEEE80211_RATE_SHORT_PREAMBLE },
	{ .bitrate = 60 }, { .bitrate = 90 }, { .bitrate = 120 }, { .bitrate = 180 },
	{ .bitrate = 240 }, { .bitrate = 360 }, { .bitrate = 480 }, { .bitrate = 540 },
};

static const u32 sulu_ciphers[] = { WLAN_CIPHER_SUITE_CCMP };

/* Shared memory */

static bool sulu_queue_open(struct sulu_wlan *w, struct queue *q, u32 at)
{
	u32 head;

	if (!at || at & 3 || at >= SIGNATURE)
		return false;
	head = readl(w->sram + at);
	q->at = at + 4;
	q->slots = head >> 16;
	q->stride = ((head & 0xffff) + 2) * 4;
	q->seq = 0;
	return q->slots && q->slots <= EVENTS && q->at + q->slots * q->stride <= SIGNATURE;
}

static int __sulu_send(struct sulu_wlan *w, u32 cmd, const void *data, unsigned int len)
{
	void __iomem *slot = w->sram + w->cmd.at;
	u32 word;
	int i, k;

	lockdep_assert_held(&w->lock);
	if (w->dead)
		return -EIO;
	if (WARN_ON(len + 8 > w->cmd.stride))
		return -EINVAL;
	for (i = 0; i < w->cmd.slots; i++, slot += w->cmd.stride)
		if (!(readl(slot) >> 16))
			break;
	if (i == w->cmd.slots)
		return -EBUSY;
	writel(cmd << 16 | len, slot + 4);
	for (k = 0; k < len; k += 4) {
		word = 0;
		memcpy(&word, data + k, min(len - k, 4u));
		writel(word, slot + 8 + k);
	}
	writel(2 << 16 | ++w->cmd.seq, slot);
	return 0;
}

/* For process context: waits for room */
static int sulu_send(struct sulu_wlan *w, u32 cmd, const void *data, unsigned int len)
{
	int ret, tries = 100;

	if (trace)
		dev_info(w->dev, "command %u: %*ph\n", cmd, cmd == CMD_KEY ? 2 : len, data);
	for (;;) {
		spin_lock_bh(&w->lock);
		ret = __sulu_send(w, cmd, data, len);
		spin_unlock_bh(&w->lock);
		if (ret != -EBUSY || !--tries)
			break;
		usleep_range(500, 1000);
	}
	if (ret)
		dev_err(w->dev, "command %u not sent: %d\n", cmd, ret);
	return ret;
}

static int sulu_send_u32(struct sulu_wlan *w, u32 cmd, u32 value)
{
	return sulu_send(w, cmd, &value, 4);
}

/* Frames. Buffers: first those for sending, then those for receiving */

static struct frame *sulu_buffer(struct sulu_wlan *w, unsigned int n)
{
	return w->buffers + n * BUFFER;
}

static int sulu_buffer_number(struct sulu_wlan *w, u32 addr)
{
	u32 at = addr - (u32)w->bus;

	return at < (TX_BUFFERS + RX_BUFFERS) * BUFFER && !(at % BUFFER) ? at / BUFFER : -1;
}

static void sulu_rx(struct sulu_wlan *w, u32 addr)
{
	struct ieee80211_rx_status *st;
	struct ieee80211_hdr *hdr;
	struct sk_buff *skb;
	struct frame *f;
	u32 start, header, body, rate;
	int i, n = sulu_buffer_number(w, addr);

	if (n < TX_BUFFERS) {
		dev_err_ratelimited(w->dev, "received at a wrong place, %08x\n", addr);
		return;
	}
	f = sulu_buffer(w, n);
	start = le32_to_cpu(f->start);
	header = le32_to_cpu(f->header);
	body = le32_to_cpu(f->body);
	rate = le32_to_cpu(f->word[2]) & 0xffff;
	if (trace)
		dev_info(w->dev, "rx start %u header %u body %u words %*ph frame %*ph\n", start, header, body, 20, f->word,
			 24, (u8 *)f + min(start, 64u));
	/* the header must be as long as its first word says, because the checks below look into it */
	if (header < 10 || header > 36 || start > 256 || body > BUFFER || start + ALIGN(header, 4) + body > BUFFER)
		goto done;
	skb = dev_alloc_skb(header + body + 2);
	if (!skb)
		goto done;
	skb_reserve(skb, header & 2);		/* what follows header and LLC, 8 bytes, should be aligned */
	hdr = skb_put_data(skb, (u8 *)f + start, header);
	if (header != ieee80211_hdrlen(hdr->frame_control))
		goto drop;
	skb_put_data(skb, (u8 *)f + start + ALIGN(header, 4), body);

	st = IEEE80211_SKB_RXCB(skb);
	memset(st, 0, sizeof(*st));
	st->band = NL80211_BAND_2GHZ;
	st->freq = w->hw->conf.chandef.chan->center_freq;
	st->signal = (s32)le32_to_cpu(f->word[0]);
	for (i = 0; i < ARRAY_SIZE(sulu_rates); i++)
		if (sulu_rates[i].bitrate == rate)
			st->rate_idx = i;
	/*
	 * Only here may a frame count as decrypted and checked: data, with a key in the radio. mac80211 judges all others, and
	 * drops those that should have been encrypted.
	 */
	if (ieee80211_has_protected(hdr->frame_control)) {
		if (!ieee80211_is_data(hdr->frame_control) ||
		    !(is_multicast_ether_addr(hdr->addr1) ? w->group_keys : w->pair_keys))
			goto drop;
		st->flag |= RX_FLAG_DECRYPTED | RX_FLAG_MMIC_STRIPPED | RX_FLAG_IV_STRIPPED;
	}
	/* several packets in one frame need 802.11n; here they can only be an attack (CVE-2020-24588) */
	if (ieee80211_is_data_qos(hdr->frame_control) && *ieee80211_get_qos_ctl(hdr) & IEEE80211_QOS_CTL_A_MSDU_PRESENT)
		goto drop;
	hdr->frame_control &= ~cpu_to_le16(IEEE80211_FCTL_MOREFRAGS | IEEE80211_FCTL_PM);
	ieee80211_rx_ni(w->hw, skb);
	goto done;
drop:
	dev_kfree_skb(skb);
done:
	sulu_send_u32(w, CMD_RX_BUFFER, addr);
}

static void sulu_tx_done(struct sulu_wlan *w, u32 addr, u32 acked, u32 retries)
{
	struct ieee80211_tx_info *info;
	struct sk_buff *skb = NULL;
	int n = sulu_buffer_number(w, addr);
	bool wake = false;

	if (trace)
		dev_info(w->dev, "tx done %d: acked %u retries %u\n", n, acked, retries);
	spin_lock_bh(&w->lock);
	if (n >= 0 && n < TX_BUFFERS) {
		skb = w->tx[n];
		w->tx[n] = NULL;
		wake = w->stopped;
		w->stopped = false;
	}
	spin_unlock_bh(&w->lock);
	if (!skb) {
		dev_err_ratelimited(w->dev, "unknown frame sent, %08x\n", addr);
		return;
	}
	info = IEEE80211_SKB_CB(skb);
	ieee80211_tx_info_clear_status(info);
	info->status.rates[0].count = retries + 1;
	info->status.rates[1].idx = -1;
	if (acked == 1 && !(info->flags & IEEE80211_TX_CTL_NO_ACK))
		info->flags |= IEEE80211_TX_STAT_ACK;
	ieee80211_tx_status_ni(w->hw, skb);
	if (wake)
		ieee80211_wake_queues(w->hw);
}

static void sulu_op_tx(struct ieee80211_hw *hw, struct ieee80211_tx_control *control, struct sk_buff *skb)
{
	struct sulu_wlan *w = hw->priv;
	struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
	struct ieee80211_hdr *hdr = (void *)skb->data;
	unsigned int header = ieee80211_hdrlen(hdr->frame_control), body = skb->len - header, i, n;
	struct ieee80211_rate *rate = &sulu_rates[0];
	struct frame *f;
	u32 cmd[3], at = sizeof(struct frame) + ALIGN(header, 4);

	if (at + body + 16 > BUFFER || skb_linearize(skb)) {
		ieee80211_free_txskb(hw, skb);
		return;
	}
	hdr = (void *)skb->data;
	if (info->flags & IEEE80211_TX_CTL_ASSIGN_SEQ) {
		if (info->flags & IEEE80211_TX_CTL_FIRST_FRAGMENT)
			w->tx_seq += 0x10;
		hdr->seq_ctrl &= cpu_to_le16(IEEE80211_SCTL_FRAG);
		hdr->seq_ctrl |= cpu_to_le16(w->tx_seq);
	}
	/*
	 * Frames of another priority than 0 never got through: it looks as if the firmware encrypts them as priority 0. There
	 * is one queue anyway. The numbers were counted per priority, so count them again.
	 */
	if (ieee80211_is_data_qos(hdr->frame_control) && !is_multicast_ether_addr(hdr->addr1)) {
		*ieee80211_get_qos_ctl(hdr) &= ~IEEE80211_QOS_CTL_TID_MASK;
		if (!(hdr->seq_ctrl & cpu_to_le16(IEEE80211_SCTL_FRAG)))
			w->qos_seq += 0x10;
		hdr->seq_ctrl &= cpu_to_le16(IEEE80211_SCTL_FRAG);
		hdr->seq_ctrl |= cpu_to_le16(w->qos_seq);
	}

	spin_lock_bh(&w->lock);
	/* without its key the radio might send it in the clear */
	if (ieee80211_has_protected(hdr->frame_control) &&
	    !(is_multicast_ether_addr(hdr->addr1) ? w->group_keys : w->pair_keys))
		goto drop;
	for (n = 0; n < TX_BUFFERS && w->tx[n]; n++)
		;
	if (n == TX_BUFFERS)
		goto drop;
	f = sulu_buffer(w, n);
	f->start = cpu_to_le32(sizeof(*f));
	f->header = cpu_to_le32(header);
	f->body = cpu_to_le32(body);
	if (info->control.rates[0].idx >= 0 && info->control.rates[0].idx < ARRAY_SIZE(sulu_rates))
		rate = &sulu_rates[info->control.rates[0].idx];
	for (i = 0; i < 4; i++)			/* different rates here make most frames fail */
		f->word[i] = cpu_to_le32(rate->bitrate << 16 | rate->bitrate);
	f->word[4] = cpu_to_le32(w->power);
	memcpy(f + 1, skb->data, header);
	memcpy((void *)f + at, skb->data + header, body);

	cmd[0] = (u32)w->bus + n * BUFFER;
	cmd[1] = at + body;
	cmd[2] = at;				/* queue 0 */
	if (__sulu_send(w, CMD_TX, cmd, 12))
		goto drop;
	w->tx[n] = skb;
	for (n = 0; n < TX_BUFFERS && w->tx[n]; n++)
		;
	if (n == TX_BUFFERS) {
		w->stopped = true;
		ieee80211_stop_queues(hw);
	}
	spin_unlock_bh(&w->lock);
	return;
drop:
	spin_unlock_bh(&w->lock);
	ieee80211_free_txskb(hw, skb);
}

/* Events */

static void sulu_started(struct sulu_wlan *w, const u32 *d)
{
	u32 version = readl(w->sram + SIGNATURE + 12);
	int i;

	dev_info(w->dev, "firmware started: version %08x, abilities %x, file %08x\n", version, d[2], w->crc);
	if (version != VERSION || w->started)
		return;
	w->started = true;
	sulu_send(w, CMD_START, NULL, 0);
	sulu_send(w, CMD_MAC_ADDRESS, w->hw->wiphy->perm_addr, ETH_ALEN);
	sulu_send_u32(w, CMD_SLOT_TIME, 20);
	/* the same for all four of mac80211's queues, so there is no conf_tx */
	sulu_send(w, CMD_QUEUE, (u32[]){ 0, 15 << 16 | 1023, 2 << 16 }, 12);
	sulu_send_u32(w, CMD_FRAGMENT, NO_FRAGMENT);
	sulu_send_u32(w, CMD_RTS, NO_RTS);
	for (i = 0; i < RX_BUFFERS; i++)
		sulu_send_u32(w, CMD_RX_BUFFER, (u32)w->bus + (TX_BUFFERS + i) * BUFFER);
	complete(&w->up);
}

static void sulu_dead(struct sulu_wlan *w, u32 event, const u32 *d)
{
	if (event == EV_ASSERT)
		dev_err(w->dev, "firmware stopped: %d, %d, line %d of %.100s\n", d[0], d[1], d[2], (char *)(d + 3));
	else
		print_hex_dump(KERN_ERR, "sulu-wlan: firmware crashed ", DUMP_PREFIX_OFFSET, 32, 4, d, 128, false);
	spin_lock_bh(&w->lock);
	w->dead = true;
	spin_unlock_bh(&w->lock);
	schedule_work(&w->restart);
}

static irqreturn_t sulu_events(int irq, void *data)
{
	struct sulu_wlan *w = data;
	u32 d[33], head, word;
	void __iomem *slot;
	int i, k, best;
	u16 seq = 0;

	if (!w->ev.slots) {
		if (!sulu_queue_open(w, &w->ev, readl(w->sram + SIGNATURE + 4)) ||
		    !sulu_queue_open(w, &w->cmd, readl(w->sram + SIGNATURE + 8))) {
			w->ev.slots = 0;
			return IRQ_HANDLED;
		}
	}
	for (;;) {
		best = -1;		/* oldest first; the numbers wrap */
		for (i = 0; i < w->ev.slots; i++) {
			word = readl(w->sram + w->ev.at + i * w->ev.stride);
			if (word >> 16 == 2 && (best < 0 || (s16)((u16)word - seq) < 0)) {
				best = i;
				seq = word;
			}
		}
		if (best < 0)
			return IRQ_HANDLED;
		slot = w->sram + w->ev.at + best * w->ev.stride;
		head = readl(slot + 4);
		memset(d, 0, sizeof(d));
		for (k = 0; k < 32 && k * 4 < min(head & 0xffff, w->ev.stride - 8); k++)
			d[k] = readl(slot + 8 + k * 4);
		writel(0, slot);

		switch (head >> 16) {
		case EV_STARTED:
			sulu_started(w, d);
			break;
		case EV_RX:
			sulu_rx(w, d[0]);
			break;
		case EV_TX_DONE:
			sulu_tx_done(w, d[0], d[1], d[2]);
			break;
		case EV_ABORT:
		case EV_ASSERT:
			sulu_dead(w, head >> 16, d);
			break;
		case EV_COUNTERS:
		case EV_KEY:
			break;
		default:
			dev_info_ratelimited(w->dev, "event %u: %*ph\n", head >> 16, min(head & 0xffff, 64u), d);
		}
	}
}

static irqreturn_t sulu_irq(int irq, void *data)
{
	struct sulu_wlan *w = data;
	u32 status = readl(w->mac + IRQ_STATUS), cause = readl(w->mac + IRQ_CAUSE), reg = IRQ_CAUSE;

	if ((status & (IRQ_HOST | 0xe)) != (IRQ_HOST | 0xe) && !(cause & IRQ_HOST))
		return IRQ_NONE;
	if (!(cause & IRQ_HOST)) {
		reg = IRQ_CAUSE2;
		cause = readl(w->mac + reg);
	}
	writel(cause & ~IRQ_HOST, w->mac + reg);
	return IRQ_WAKE_THREAD;
}

/* mac80211 */

static int sulu_bring_up(struct sulu_wlan *w);

/* The first time, and after a restart that failed. The firmware file may not be there yet when the driver is probed */
static int sulu_op_start(struct ieee80211_hw *hw)
{
	struct sulu_wlan *w = hw->priv;

	return w->started && !w->dead ? 0 : sulu_bring_up(w);
}

static void sulu_op_stop(struct ieee80211_hw *hw, bool suspend)
{
}

static int sulu_op_add_interface(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct sulu_wlan *w = hw->priv;

	if (w->vif)
		return -EBUSY;
	w->vif = vif;
	sulu_send(w, CMD_MAC_ADDRESS, vif->addr, ETH_ALEN);
	return sulu_send_u32(w, CMD_MODE, 1);
}

static void sulu_op_remove_interface(struct ieee80211_hw *hw, struct ieee80211_vif *vif)
{
	struct sulu_wlan *w = hw->priv;

	w->vif = NULL;
}

static int sulu_op_config(struct ieee80211_hw *hw, int radio, u32 changed)
{
	struct sulu_wlan *w = hw->priv;

	if (changed & IEEE80211_CONF_CHANGE_POWER) {
		w->power = hw->conf.power_level;
		sulu_send_u32(w, CMD_POWER, w->power);
	}
	if (changed & IEEE80211_CONF_CHANGE_CHANNEL)
		return sulu_send_u32(w, CMD_CHANNEL, hw->conf.chandef.chan->hw_value);
	return 0;
}

static void sulu_op_bss_info_changed(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *info,
				     u64 changed)
{
	struct sulu_wlan *w = hw->priv;

	if (changed & BSS_CHANGED_BSSID && is_valid_ether_addr(info->bssid))
		sulu_send(w, CMD_BSSID, info->bssid, ETH_ALEN);
	if (changed & BSS_CHANGED_ERP_SLOT)
		sulu_send_u32(w, CMD_SLOT_TIME, info->use_short_slot ? 9 : 20);
	if (changed & BSS_CHANGED_ERP_PREAMBLE)
		sulu_send_u32(w, CMD_SHORT_PREAMBLE, info->use_short_preamble);
	if (changed & BSS_CHANGED_ERP_CTS_PROT)
		sulu_send_u32(w, CMD_CTS_PROTECTION, info->use_cts_prot);
}

static void sulu_op_configure_filter(struct ieee80211_hw *hw, unsigned int changed, unsigned int *total, u64 multicast)
{
	*total &= FIF_ALLMULTI | FIF_BCN_PRBRESP_PROMISC;
}

static int sulu_op_set_key(struct ieee80211_hw *hw, enum set_key_cmd cmd, struct ieee80211_vif *vif,
			   struct ieee80211_sta *sta, struct ieee80211_key_conf *key)
{
	struct sulu_wlan *w = hw->priv;
	struct wild_key k = { .index = key->keyidx, .cipher = CIPHER_NONE };
	unsigned int len = offsetof(struct wild_key, key), at, n;
	u8 part[12], *keys = sta ? &w->pair_keys : &w->group_keys;
	int ret = 0;

	if (key->cipher != WLAN_CIPHER_SUITE_CCMP || key->keylen != sizeof(k.key))
		return -EOPNOTSUPP;
	if (sta)
		memcpy(k.address, sta->addr, ETH_ALEN);
	else
		eth_broadcast_addr(k.address);
	if (cmd == SET_KEY) {
		k.length = key->keylen;
		k.cipher = CIPHER_CCMP;
		memcpy(k.key, key->key, key->keylen);
		len += key->keylen;
	}
	if (cmd != SET_KEY)
		*keys &= ~BIT(key->keyidx & 7);
	for (at = 0; at < len && !ret; at += 10) {
		n = min(len - at, 10u);
		part[0] = len;
		part[1] = at / 10;
		memcpy(part + 2, (u8 *)&k + at, n);
		ret = sulu_send(w, CMD_KEY, part, n + 2);
	}
	if (cmd == SET_KEY && !ret)
		*keys |= BIT(key->keyidx & 7);
	memzero_explicit(&k, sizeof(k));
	memzero_explicit(part, sizeof(part));
	return ret;
}

/* mac80211 calls it before it takes the keys away: what still waits must not go out without one */
static void sulu_op_flush(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u32 queues, bool drop)
{
	struct sulu_wlan *w = hw->priv;
	int i, n, tries = 100;

	do {
		spin_lock_bh(&w->lock);
		for (i = n = 0; i < TX_BUFFERS; i++)
			n += !!w->tx[i];
		n = w->dead ? 0 : n;
		spin_unlock_bh(&w->lock);
		if (n)
			usleep_range(1000, 2000);
	} while (n && --tries);
}

static int sulu_op_set_rts_threshold(struct ieee80211_hw *hw, int radio, u32 value)
{
	return sulu_send_u32(hw->priv, CMD_RTS, min_t(u32, value, NO_RTS));
}

static int sulu_op_set_frag_threshold(struct ieee80211_hw *hw, int radio, u32 value)
{
	return sulu_send_u32(hw->priv, CMD_FRAGMENT, min_t(u32, value, NO_FRAGMENT));
}

static void sulu_op_reconfig_complete(struct ieee80211_hw *hw, enum ieee80211_reconfig_type type)
{
	struct sulu_wlan *w = hw->priv;

	/* the new firmware counts its encrypted frames from 0, which the access point rejects: join again, with new keys */
	if (type == IEEE80211_RECONFIG_TYPE_RESTART && w->vif)
		ieee80211_hw_restart_disconnect(w->vif);
	ieee80211_wake_queues(hw);		/* sulu_restart stopped them */
}

static const struct ieee80211_ops sulu_ops = {
	.tx			= sulu_op_tx,
	.wake_tx_queue		= ieee80211_handle_wake_tx_queue,
	.start			= sulu_op_start,
	.stop			= sulu_op_stop,
	.add_interface		= sulu_op_add_interface,
	.remove_interface	= sulu_op_remove_interface,
	.config			= sulu_op_config,
	.bss_info_changed	= sulu_op_bss_info_changed,
	.configure_filter	= sulu_op_configure_filter,
	.set_key		= sulu_op_set_key,
	.flush			= sulu_op_flush,
	.reconfig_complete	= sulu_op_reconfig_complete,
	.set_rts_threshold	= sulu_op_set_rts_threshold,
	.set_frag_threshold	= sulu_op_set_frag_threshold,
	.add_chanctx		= ieee80211_emulate_add_chanctx,
	.remove_chanctx		= ieee80211_emulate_remove_chanctx,
	.change_chanctx		= ieee80211_emulate_change_chanctx,
	.switch_vif_chanctx	= ieee80211_emulate_switch_vif_chanctx,
};

/* Start */

static int sulu_boot(struct sulu_wlan *w)
{
	const struct firmware *fw;
	size_t i;
	int ret = request_firmware(&fw, "sulu-wlan.fw", w->dev);

	if (ret)
		return ret;
	if (fw->size > SIGNATURE) {
		release_firmware(fw);
		return -EINVAL;
	}
	writel(GATE_WILD, w->clocks + GATE_OFF);
	msleep(100);
	writel(GATE_WILD, w->clocks + GATE_ON);
	msleep(100);
	writel(readl(w->clocks + MISC) & ~MISC_WILD, w->clocks + MISC);
	writel(readl(w->pads + SWMTX_WILD) & ~1, w->pads + SWMTX_WILD);
	writel(RESET_WILD, w->clocks + RESET_SET);
	memset_io(w->sram, 0, SRAM_SIZE);
	memcpy_toio(w->sram, fw->data, fw->size);
	/* once in many starts it crashed at once, twice at the same place: tell a damaged file from a bad copy */
	w->crc = crc32_le(~0, fw->data, fw->size);
	for (i = 0; i + 4 <= fw->size; i += 4)
		if (readl(w->sram + i) != get_unaligned_le32(fw->data + i))
			break;
	if (i + 4 <= fw->size)
		dev_err(w->dev, "firmware differs in the radio's memory at %#x\n", i);
	release_firmware(fw);
	if (i + 4 <= fw->size)
		return -EIO;
	writel(readl(w->mac + IRQ_ENABLE) | IRQ_HOST, w->mac + IRQ_ENABLE);
	writel(RESET_WILD, w->clocks + RESET_CLR);
	return 0;
}

static void sulu_halt(void *data)
{
	struct sulu_wlan *w = data;

	writel(RESET_WILD, w->clocks + RESET_SET);
}

/* Load and start the firmware, whatever it does now */
static int sulu_bring_up(struct sulu_wlan *w)
{
	int i, ret;

	spin_lock_bh(&w->lock);
	w->dead = true;
	spin_unlock_bh(&w->lock);
	disable_irq(w->irq);			/* the handler must not touch the core while its clock is off */
	sulu_halt(w);
	for (i = 0; i < TX_BUFFERS; i++)
		if (w->tx[i])
			ieee80211_free_txskb(w->hw, w->tx[i]);
	memset(w->tx, 0, sizeof(w->tx));
	w->ev.slots = 0;
	w->cmd.slots = 0;			/* nobody writes there before the new firmware is up */
	w->started = false;
	w->pair_keys = 0;
	w->group_keys = 0;
	w->stopped = false;
	w->vif = NULL;
	reinit_completion(&w->up);
	w->dead = false;
	ret = sulu_boot(w);
	enable_irq(w->irq);
	if (!ret && !wait_for_completion_timeout(&w->up, HZ))
		ret = -ETIMEDOUT;
	if (ret) {
		dev_err(w->dev, "not started: %d, firmware file %08x\n", ret, w->crc);
		w->dead = true;
	}
	return ret;
}

/* After a crash, or for testing: echo 1 > /sys/devices/platform/.../restart */
static void sulu_restart(struct work_struct *work)
{
	struct sulu_wlan *w = container_of(work, struct sulu_wlan, restart);
	bool again = false;

	wiphy_lock(w->hw->wiphy);		/* as mac80211 does around all of our operations */
	if (w->dead && w->vif) {		/* otherwise it is running again, or switched off until the next start */
		dev_warn(w->dev, "starting the firmware again\n");
		ieee80211_stop_queues(w->hw);
		again = !sulu_bring_up(w);
	}
	wiphy_unlock(w->hw->wiphy);
	if (again)
		ieee80211_restart_hw(w->hw);
}

static ssize_t restart_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t n)
{
	struct sulu_wlan *w = dev_get_drvdata(dev);

	spin_lock_bh(&w->lock);
	w->dead = true;
	spin_unlock_bh(&w->lock);
	schedule_work(&w->restart);
	return n;
}
static DEVICE_ATTR_WO(restart);

static int sulu_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct ieee80211_hw *hw;
	struct sulu_wlan *w;
	struct resource *r;
	void __iomem *map[4] = {};
	u8 mac[ETH_ALEN];
	int i, ret;

	hw = ieee80211_alloc_hw(sizeof(*w), &sulu_ops);
	if (!hw)
		return -ENOMEM;
	w = hw->priv;
	w->hw = hw;
	w->dev = dev;
	w->power = 20;
	spin_lock_init(&w->lock);
	init_completion(&w->up);
	INIT_WORK(&w->restart, sulu_restart);
	platform_set_drvdata(pdev, w);
	SET_IEEE80211_DEV(hw, dev);

	for (i = 0; i < 4; i++) {	/* not reserved: clocks and pads belong to everybody */
		ret = -EINVAL;
		r = platform_get_resource(pdev, IORESOURCE_MEM, i);
		if (r)
			map[i] = devm_ioremap(dev, r->start, resource_size(r));
		if (!map[i])
			goto free;
	}
	w->sram = map[0];
	w->mac = map[1];
	w->clocks = map[2];
	w->pads = map[3];
	w->buffers = dmam_alloc_coherent(dev, (TX_BUFFERS + RX_BUFFERS) * BUFFER, &w->bus, GFP_KERNEL);
	ret = -ENOMEM;
	if (!w->buffers)
		goto free;

	if (of_get_mac_address(dev->of_node, mac))
		eth_random_addr(mac);
	SET_IEEE80211_PERM_ADDR(hw, mac);
	w->band.channels = sulu_channels;
	w->band.n_channels = ARRAY_SIZE(sulu_channels);
	w->band.bitrates = sulu_rates;
	w->band.n_bitrates = ARRAY_SIZE(sulu_rates);
	hw->wiphy->bands[NL80211_BAND_2GHZ] = &w->band;
	hw->wiphy->interface_modes = BIT(NL80211_IFTYPE_STATION);
	hw->wiphy->cipher_suites = sulu_ciphers;	/* the older ones are broken anyway */
	hw->wiphy->n_cipher_suites = ARRAY_SIZE(sulu_ciphers);
	/*
	 * The radio has one queue, but only with four does mac80211 use QoS frames. With others TCP from here reached 1
	 * instead of 5 Mbit/s; the vendor's driver used them too.
	 */
	hw->queues = IEEE80211_NUM_ACS;
	hw->max_rates = 1;		/* the firmware repeats a frame at the same rate */
	hw->max_rate_tries = 5;
	ieee80211_hw_set(hw, SIGNAL_DBM);
	ieee80211_hw_set(hw, REPORTS_TX_ACK_STATUS);

	ret = w->irq = platform_get_irq(pdev, 0);
	if (ret < 0)
		goto free;
	sulu_halt(w);
	ret = devm_add_action_or_reset(dev, sulu_halt, w);
	if (!ret)
		ret = devm_request_threaded_irq(dev, w->irq, sulu_irq, sulu_events, IRQF_ONESHOT, "sulu-wlan", w);
	if (!ret)
		ret = ieee80211_register_hw(hw);
	if (!ret)
		return device_create_file(dev, &dev_attr_restart);
	devm_free_irq(dev, w->irq, w);
free:
	ieee80211_free_hw(hw);
	return dev_err_probe(dev, ret, "not started\n");
}

static const struct of_device_id sulu_wlan_ids[] = {
	{ .compatible = "bridgeco,dm870-wild" },
	{ }
};
MODULE_DEVICE_TABLE(of, sulu_wlan_ids);

static struct platform_driver sulu_wlan_driver = {
	.probe	= sulu_probe,
	.driver	= { .name = "sulu-wlan", .of_match_table = sulu_wlan_ids, .suppress_bind_attrs = true },
};
builtin_platform_driver(sulu_wlan_driver);
MODULE_DESCRIPTION("BridgeCo DM870 Wi-Fi");
MODULE_LICENSE("GPL");
MODULE_FIRMWARE("sulu-wlan.fw");
