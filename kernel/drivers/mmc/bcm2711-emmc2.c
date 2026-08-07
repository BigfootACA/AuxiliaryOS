/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Broadcom BCM2711 eMMC2 iProc SDHCI host. */
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <limits.h>
#include <libfdt.h>
#include <kernel/fdt.h>
#include <kernel/of.h>
#include <kernel/irq.h>
#include <kernel/log.h>
#include <kernel/mmio.h>
#include <kernel/spinlock.h>
#include <kernel/task.h>
#include <kernel/timer.h>
#include <kernel/sections.h>
#include <kernel/initdata.h>
#include <kernel/driver.h>
#include <kernel/driver/clock.h>
#include <kernel/mmc.h>
#include <platform.h>

#define SDHCI_BLOCK_SIZE          0x04
#define SDHCI_ARGUMENT            0x08
#define SDHCI_TRANSFER_MODE       0x0c
#define SDHCI_RESPONSE            0x10
#define SDHCI_BUFFER              0x20
#define SDHCI_PRESENT_STATE       0x24
#define SDHCI_HOST_CONTROL        0x28
#define SDHCI_CLOCK_CONTROL       0x2c
#define SDHCI_TIMEOUT_CONTROL     0x2e
#define SDHCI_INT_STATUS          0x30
#define SDHCI_INT_ENABLE          0x34
#define SDHCI_SIGNAL_ENABLE       0x38

#define SDHCI_CMD_INHIBIT         BIT(0)
#define SDHCI_DATA_INHIBIT        BIT(1)
#define SDHCI_SPACE_AVAILABLE     BIT(10)
#define SDHCI_DATA_AVAILABLE      BIT(11)
#define SDHCI_CARD_PRESENT        BIT(16)
#define SDHCI_WRITE_PROTECT       BIT(19)

#define SDHCI_CTRL_4BITBUS        0x02
#define SDHCI_CTRL_8BITBUS        0x20
#define SDHCI_POWER_ON            0x01
#define SDHCI_POWER_330           0x0e

#define SDHCI_CLOCK_INT_EN        0x0001
#define SDHCI_CLOCK_INT_STABLE    0x0002
#define SDHCI_CLOCK_CARD_EN       0x0004
#define SDHCI_RESET_ALL           0x01
#define SDHCI_RESET_CMD           0x02
#define SDHCI_RESET_DATA          0x04

#define SDHCI_TRNS_BLK_CNT_EN     0x0002
#define SDHCI_TRNS_READ           0x0010
#define SDHCI_TRNS_MULTI          0x0020

#define SDHCI_CMD_CRC             0x08
#define SDHCI_CMD_INDEX           0x10
#define SDHCI_CMD_DATA            0x20
#define SDHCI_CMD_RESP_NONE       0x00
#define SDHCI_CMD_RESP_LONG       0x01
#define SDHCI_CMD_RESP_SHORT      0x02
#define SDHCI_CMD_RESP_SHORT_BUSY 0x03

#define SDHCI_INT_RESPONSE        BIT(0)
#define SDHCI_INT_DATA_END        BIT(1)
#define SDHCI_INT_SPACE_AVAIL     BIT(4)
#define SDHCI_INT_DATA_AVAIL      BIT(5)
#define SDHCI_INT_ERROR           BIT(15)
#define SDHCI_INT_TIMEOUT         BIT(16)
#define SDHCI_INT_CRC             BIT(17)
#define SDHCI_INT_END_BIT         BIT(18)
#define SDHCI_INT_INDEX           BIT(19)
#define SDHCI_INT_DATA_TIMEOUT    BIT(20)
#define SDHCI_INT_DATA_CRC        BIT(21)
#define SDHCI_INT_DATA_END_BIT    BIT(22)
#define SDHCI_INT_AUTO_CMD_ERR    BIT(24)
#define SDHCI_INT_ERROR_MASK      0x01ff8000U
#define SDHCI_INT_REQUEST_MASK    (SDHCI_INT_RESPONSE | SDHCI_INT_DATA_END | \
	SDHCI_INT_SPACE_AVAIL | SDHCI_INT_DATA_AVAIL | SDHCI_INT_ERROR_MASK)

#define BCM2711_EMMC2_TIMEOUT     1000000U
#define BCM2711_EMMC2_MIN_CLOCK   200000U
#define BCM2711_EMMC2_DEFAULT_HZ  100000000U

struct bcm2711_emmc2 {
	uint8_t *base;
	clk *clock;
	uint32_t input_hz;
	uint32_t sd_clock_hz;
	mmc_host host;
	spinlock state_lock;
	mmc_request *mrq;
	mmc_command *cmd;
	uint8_t *buffer;
	size_t total;
	size_t position;
	unsigned irq;
	bool active;
	bool stop_command;
	bool wait_busy;
	bool broken_cd;
};

static inline uint32_t emmc2_read(struct bcm2711_emmc2 *d, unsigned reg)
{
	return mmio_read32(d->base + reg);
}

static inline void emmc2_write(struct bcm2711_emmc2 *d, unsigned reg,
	uint32_t value)
{
	uint64_t start, ticks, freq;
	unsigned delay_us;
	mmio_write32(d->base + reg, value);
	/* The data register is exempt from the iProc clock-domain crossing bug. */
	if (reg == SDHCI_BUFFER || d->sd_clock_hz > 400000U) return;
	delay_us = d->sd_clock_hz ?
		(unsigned)((4000000ULL + d->sd_clock_hz - 1) / d->sd_clock_hz) : 10U;
	if (!(freq = timer_read_freq())) {
		for (unsigned n = 0; n < delay_us * 32U; n++) cpu_relax();
		return;
	}
	ticks = (freq * delay_us + 999999U) / 1000000U;
	start = timer_read_tick();
	while (timer_read_tick() - start < ticks) cpu_relax();
}

static uint32_t emmc2_read_field(struct bcm2711_emmc2 *d, unsigned reg,
	unsigned width)
{
	unsigned shift = (reg & 3U) * 8U;
	uint32_t value = emmc2_read(d, reg & ~3U);
	return width == 8 ? (value >> shift) & 0xffU : (value >> shift) & 0xffffU;
}

static void emmc2_write_field(struct bcm2711_emmc2 *d, unsigned reg,
	unsigned width, uint32_t value)
{
	unsigned shift = (reg & 3U) * 8U;
	uint32_t mask = (width == 8 ? 0xffU : 0xffffU) << shift;
	uint32_t old = emmc2_read(d, reg & ~3U);
	emmc2_write(d, reg & ~3U, (old & ~mask) | ((value << shift) & mask));
}

static int emmc2_reset_mask(struct bcm2711_emmc2 *d, uint8_t mask)
{
	unsigned n;
	emmc2_write_field(d, SDHCI_CLOCK_CONTROL + 3, 8, mask);
	for (n = 0; n < BCM2711_EMMC2_TIMEOUT; n++) {
		if (!(emmc2_read_field(d, SDHCI_CLOCK_CONTROL + 3, 8) & mask))
			return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static int emmc2_reset(struct bcm2711_emmc2 *d)
{
	return emmc2_reset_mask(d, SDHCI_RESET_ALL);
}

static int emmc2_wait_idle(struct bcm2711_emmc2 *d, bool data)
{
	uint32_t mask = SDHCI_CMD_INHIBIT | (data ? SDHCI_DATA_INHIBIT : 0);
	for (unsigned n = 0; n < BCM2711_EMMC2_TIMEOUT; n++) {
		if (!(emmc2_read(d, SDHCI_PRESENT_STATE) & mask)) return 0;
		cpu_relax();
	}
	return ETIMEDOUT;
}

static uint16_t emmc2_command_value(const mmc_command *cmd, bool data)
{
	uint16_t value = (uint16_t)(cmd->opcode << 8);
	if (!(cmd->flags & MMC_RSP_PRESENT)) value |= SDHCI_CMD_RESP_NONE;
	else if (cmd->flags & MMC_RSP_136) value |= SDHCI_CMD_RESP_LONG;
	else if (cmd->flags & MMC_RSP_BUSY) value |= SDHCI_CMD_RESP_SHORT_BUSY;
	else value |= SDHCI_CMD_RESP_SHORT;
	if (cmd->flags & MMC_RSP_CRC) value |= SDHCI_CMD_CRC;
	if (cmd->flags & MMC_RSP_OPCODE) value |= SDHCI_CMD_INDEX;
	if (data) value |= SDHCI_CMD_DATA;
	return value;
}

/* BCM2711's iProc wrapper only supports 32-bit accesses. The paired writes
 * also avoid its clock-domain crossing bug for adjacent 16-bit registers. */
static void emmc2_start_command_locked(struct bcm2711_emmc2 *d,
	mmc_command *cmd, mmc_data *data, bool stop)
{
	uint16_t transfer = 0;
	uint16_t command = emmc2_command_value(cmd, data != NULL);
	d->cmd = cmd;
	d->stop_command = stop;
	d->wait_busy = !!(cmd->flags & MMC_RSP_BUSY);
	if (data) {
		uint32_t block = ((uint32_t)data->blocks << 16) |
			((uint32_t)data->blksz & 0x0fffU);
		emmc2_write(d, SDHCI_BLOCK_SIZE, block);
		transfer = SDHCI_TRNS_BLK_CNT_EN;
		if (data->flags & MMC_DATA_READ) transfer |= SDHCI_TRNS_READ;
		if (data->blocks > 1) transfer |= SDHCI_TRNS_MULTI;
	}
	emmc2_write(d, SDHCI_ARGUMENT, cmd->arg);
	emmc2_write(d, SDHCI_INT_STATUS, 0xffffffffU);
	emmc2_write(d, SDHCI_SIGNAL_ENABLE, SDHCI_INT_REQUEST_MASK);
	emmc2_write(d, SDHCI_TRANSFER_MODE,
		(uint32_t)transfer | ((uint32_t)command << 16));
}

static void emmc2_read_response(struct bcm2711_emmc2 *d, mmc_command *cmd)
{
	if (!(cmd->flags & MMC_RSP_PRESENT)) return;
	if (cmd->flags & MMC_RSP_136) {
		uint32_t r0 = emmc2_read(d, SDHCI_RESPONSE + 0);
		uint32_t r1 = emmc2_read(d, SDHCI_RESPONSE + 4);
		uint32_t r2 = emmc2_read(d, SDHCI_RESPONSE + 8);
		uint32_t r3 = emmc2_read(d, SDHCI_RESPONSE + 12);
		cmd->resp[0] = (r3 << 8) | (r2 >> 24);
		cmd->resp[1] = (r2 << 8) | (r1 >> 24);
		cmd->resp[2] = (r1 << 8) | (r0 >> 24);
		cmd->resp[3] = r0 << 8;
	} else {
		cmd->resp[0] = emmc2_read(d, SDHCI_RESPONSE);
	}
}

static void emmc2_pio_block(struct bcm2711_emmc2 *d, mmc_data *data)
{
	size_t remaining = d->total - d->position;
	size_t count = MIN(remaining, data->blksz);
	bool read = !!(data->flags & MMC_DATA_READ);
	while (count) {
		unsigned bytes = (unsigned)MIN(count, (size_t)4);
		uint32_t word = 0;
		if (read) word = emmc2_read(d, SDHCI_BUFFER);
		for (unsigned i = 0; i < bytes; i++) {
			if (read) d->buffer[d->position + i] = (uint8_t)(word >> (i * 8));
			else word |= (uint32_t)d->buffer[d->position + i] << (i * 8);
		}
		if (!read) emmc2_write(d, SDHCI_BUFFER, word);
		d->position += bytes;
		count -= bytes;
	}
}

static int emmc2_irq_error(uint32_t status)
{
	if (status & (SDHCI_INT_TIMEOUT | SDHCI_INT_DATA_TIMEOUT)) return ETIMEDOUT;
	if (status & (SDHCI_INT_CRC | SDHCI_INT_DATA_CRC |
		SDHCI_INT_END_BIT | SDHCI_INT_DATA_END_BIT | SDHCI_INT_INDEX)) return EILSEQ;
	return EIO;
}

static bool bcm2711_emmc2_irq(unsigned irq, void *arg)
{
	struct bcm2711_emmc2 *d = arg;
	mmc_request *done = NULL;
	uint32_t status;
	uintn_t flags;
	(void)irq;
	if (!d || !d->base) return false;
	flags = spinlock_lock_irqsave(&d->state_lock);
	status = emmc2_read(d, SDHCI_INT_STATUS);
	if (!d->active || !(status & SDHCI_INT_REQUEST_MASK)) {
		spinlock_unlock_irqrestore(&d->state_lock, flags);
		return false;
	}
	emmc2_write(d, SDHCI_INT_STATUS, status & SDHCI_INT_REQUEST_MASK);
	if (status & SDHCI_INT_ERROR_MASK) {
		int error = emmc2_irq_error(status);
		if (d->cmd) d->cmd->error = error;
		if (d->mrq && d->mrq->data &&
			(status & (SDHCI_INT_DATA_TIMEOUT | SDHCI_INT_DATA_CRC |
			SDHCI_INT_DATA_END_BIT | SDHCI_INT_AUTO_CMD_ERR)))
			d->mrq->data->error = error;
		done = d->mrq;
		d->active = false;
		d->mrq = NULL;
		emmc2_write(d, SDHCI_SIGNAL_ENABLE, 0);
		(void)emmc2_reset_mask(d, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
		goto out;
	}
	if (status & SDHCI_INT_RESPONSE) {
		emmc2_read_response(d, d->cmd);
		if ((d->stop_command || !d->mrq->data) && !d->wait_busy) {
			done = d->mrq;
			d->active = false;
			d->mrq = NULL;
			emmc2_write(d, SDHCI_SIGNAL_ENABLE, 0);
			goto out;
		}
	}
	if (d->mrq->data) {
		bool read = !!(d->mrq->data->flags & MMC_DATA_READ);
		if ((read && (status & SDHCI_INT_DATA_AVAIL)) ||
			(!read && (status & SDHCI_INT_SPACE_AVAIL)))
			emmc2_pio_block(d, d->mrq->data);
	}
	if (status & SDHCI_INT_DATA_END) {
		if (d->mrq->data && d->position != d->total) {
			d->mrq->data->error = EIO;
			done = d->mrq;
			d->active = false;
			d->mrq = NULL;
			emmc2_write(d, SDHCI_SIGNAL_ENABLE, 0);
		} else if (!d->stop_command && d->mrq->stop) {
			emmc2_start_command_locked(d, d->mrq->stop, NULL, true);
		} else {
			done = d->mrq;
			d->active = false;
			d->mrq = NULL;
			emmc2_write(d, SDHCI_SIGNAL_ENABLE, 0);
		}
	}
out:
	spinlock_unlock_irqrestore(&d->state_lock, flags);
	if (done && done->done) done->done(done);
	return true;
}

static int bcm2711_emmc2_request(mmc_host *host, mmc_request *mrq)
{
	struct bcm2711_emmc2 *d;
	uint64_t total = 0;
	uintn_t flags;
	int r;
	if (!host || !host->dev || !(d = host->dev->data) || !mrq || !mrq->cmd)
		return EINVAL;
	if (mrq->cmd->opcode > 63) return EINVAL;
	if (mrq->data) {
		if (!mrq->data->buf || !mrq->data->blocks || !mrq->data->blksz ||
			mrq->data->blksz > host->max_blk_size ||
			mrq->data->blocks > host->max_blk_count ||
			!(mrq->data->flags & (MMC_DATA_READ | MMC_DATA_WRITE)) ||
			(mrq->data->flags & (MMC_DATA_READ | MMC_DATA_WRITE)) ==
				(MMC_DATA_READ | MMC_DATA_WRITE))
			return EINVAL;
		if ((uint64_t)mrq->data->blocks > UINT64_MAX / mrq->data->blksz)
			return EOVERFLOW;
		total = (uint64_t)mrq->data->blocks * mrq->data->blksz;
		if (total > SIZE_MAX) return EOVERFLOW;
	}
	flags = spinlock_lock_irqsave(&d->state_lock);
	if (d->active) {
		spinlock_unlock_irqrestore(&d->state_lock, flags);
		return EBUSY;
	}
	d->active = true;
	d->mrq = mrq;
	spinlock_unlock_irqrestore(&d->state_lock, flags);
	if ((r = emmc2_wait_idle(d, mrq->data != NULL)) != 0) {
		flags = spinlock_lock_irqsave(&d->state_lock);
		d->active = false;
		d->mrq = NULL;
		spinlock_unlock_irqrestore(&d->state_lock, flags);
		return r;
	}
	mrq->cmd->error = 0;
	if (mrq->data) mrq->data->error = 0;
	if (mrq->stop) mrq->stop->error = 0;
	flags = spinlock_lock_irqsave(&d->state_lock);
	d->buffer = mrq->data ? mrq->data->buf : NULL;
	d->total = (size_t)total;
	d->position = 0;
	emmc2_start_command_locked(d, mrq->cmd, mrq->data, false);
	spinlock_unlock_irqrestore(&d->state_lock, flags);
	return 0;
}

static int bcm2711_emmc2_set_ios(mmc_host *host, unsigned target,
	unsigned width, bool power)
{
	struct bcm2711_emmc2 *d;
	uint32_t word, control, div = 0;
	uint16_t clock;
	unsigned n;
	if (!host || !host->dev || !(d = host->dev->data)) return EINVAL;
	if (target && target < BCM2711_EMMC2_MIN_CLOCK)
		target = BCM2711_EMMC2_MIN_CLOCK;
	d->sd_clock_hz = target;
	if (target && target < d->input_hz) {
		uint64_t denominator = (uint64_t)target * 2;
		div = (uint32_t)(((uint64_t)d->input_hz + denominator - 1) / denominator);
		if (div > 0x3ff) div = 0x3ff;
	}
	clock = (uint16_t)(((div & 0xffU) << 8) | ((div & 0x300U) >> 2));
	clock |= SDHCI_CLOCK_INT_EN;
	emmc2_write_field(d, SDHCI_CLOCK_CONTROL, 16, 0);
	if (target) {
		emmc2_write_field(d, SDHCI_CLOCK_CONTROL, 16, clock);
		for (n = 0; n < BCM2711_EMMC2_TIMEOUT; n++) {
			if (emmc2_read_field(d, SDHCI_CLOCK_CONTROL, 16) &
				SDHCI_CLOCK_INT_STABLE) break;
			cpu_relax();
		}
		if (n == BCM2711_EMMC2_TIMEOUT) return ETIMEDOUT;
		emmc2_write_field(d, SDHCI_CLOCK_CONTROL, 16,
			clock | SDHCI_CLOCK_CARD_EN);
	}
	word = emmc2_read(d, SDHCI_HOST_CONTROL);
	control = word & 0xffU;
	control &= ~(SDHCI_CTRL_4BITBUS | SDHCI_CTRL_8BITBUS);
	if (width == 4) control |= SDHCI_CTRL_4BITBUS;
	else if (width == 8) control |= SDHCI_CTRL_8BITBUS;
	word = (word & ~0xffffU) | control |
		((power ? SDHCI_POWER_ON | SDHCI_POWER_330 : 0U) << 8);
	emmc2_write(d, SDHCI_HOST_CONTROL, word);
	return 0;
}

static int bcm2711_emmc2_get_cd(mmc_host *host)
{
	struct bcm2711_emmc2 *d;
	if (!host || !host->dev || !(d = host->dev->data)) return -EINVAL;
	return d->broken_cd || !!(emmc2_read(d, SDHCI_PRESENT_STATE) & SDHCI_CARD_PRESENT);
}

static int bcm2711_emmc2_get_ro(mmc_host *host)
{
	struct bcm2711_emmc2 *d;
	if (!host || !host->dev || !(d = host->dev->data)) return -EINVAL;
	return !(emmc2_read(d, SDHCI_PRESENT_STATE) & SDHCI_WRITE_PROTECT);
}

static const mmc_host_ops bcm2711_emmc2_ops = {
	.request = bcm2711_emmc2_request,
	.set_ios = bcm2711_emmc2_set_ios,
	.get_cd = bcm2711_emmc2_get_cd,
	.get_ro = bcm2711_emmc2_get_ro,
};

static int bcm2711_emmc2_probe(device *dev)
{
	struct bcm2711_emmc2 *d;
	fdt tree;
	int len;
	uint64_t rate;
	uint32_t dt_hz, hz = BCM2711_EMMC2_DEFAULT_HZ;
	unsigned irq;
	irq_type type;
	int r;
	if (!dev || !(d = dev->data) || !dev->res || dev->res->next ||
		dev->res->length < 0x100) return EINVAL;
	d->base = (uint8_t *)(uintptr_t)dev->res->base;
	errno = 0;
	d->clock = clk_get_optional(dev, NULL);
	if (errno) return errno;
	if (d->clock && (r = clk_prepare_enable(d->clock)) != 0) {
		clk_put(d->clock);
		d->clock = NULL;
		return r;
	}
	if (d->clock && (rate = clk_get_rate(d->clock)) != 0 && rate <= UINT32_MAX)
		hz = (uint32_t)rate;
	if (of_read_u32(&dev->of, "clock-frequency", &dt_hz) == 0 && dt_hz)
		hz = dt_hz;
	d->input_hz = hz;
	tree = of_node_get_fdt(&dev->of);
	d->broken_cd = tree && fdt_getprop(tree, dev->of.node, "broken-cd", &len);
	spinlock_init(&d->state_lock);
	if ((r = of_irq_get(&dev->of, 0, &irq, &type)) != 0) goto fail_clock;
	if ((r = irq_register(irq, bcm2711_emmc2_irq, d, "bcm2711-emmc2")) != 0)
		goto fail_clock;
	d->irq = irq;
	if (type != IRQ_TYPE_NONE && (r = irq_set_type(irq, type)) != 0)
		goto fail_irq;
	if ((r = emmc2_reset(d)) != 0) goto fail_irq;
	emmc2_write_field(d, SDHCI_TIMEOUT_CONTROL, 8, 0x0e);
	emmc2_write(d, SDHCI_INT_STATUS, 0xffffffffU);
	emmc2_write(d, SDHCI_INT_ENABLE, SDHCI_INT_REQUEST_MASK);
	emmc2_write(d, SDHCI_SIGNAL_ENABLE, 0);
	d->host = (mmc_host){
		.name = dev->id, .dev = dev, .ops = &bcm2711_emmc2_ops,
		.f_min = BCM2711_EMMC2_MIN_CLOCK, .f_max = hz,
		.max_req_size = 512U * 0xffffU,
		.max_blk_size = 512U, .max_blk_count = 0xffffU,
		.bus_width = 4,
	};
	if ((r = mmc_add_host(&d->host)) != 0) goto fail_irq;
	irq_enable(d->irq);
	dev_info(dev, "Broadcom BCM2711 eMMC2 at 0x%" FMT_H64
		" (%u Hz, IRQ %u, PIO)", dev->res->real, hz, irq);
	return 0;
fail_irq:
	irq_unregister_handler(d->irq, bcm2711_emmc2_irq, d);
fail_clock:
	if (d->clock) clk_disable_unprepare(d->clock), clk_put(d->clock);
	return r;
}

static of_match bcm2711_emmc2_of_match[] = {
	{"brcm,bcm2711-emmc2", NULL},
	{NULL, NULL},
};

static driver bcm2711_emmc2_driver = {
	.id = "bcm2711-emmc2",
	.name = "Broadcom BCM2711 eMMC2",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct bcm2711_emmc2),
	.probe = bcm2711_emmc2_probe,
	.of = bcm2711_emmc2_of_match,
	.features = {.mmio = true, .translatable = true, .irq = true},
};

REGISTER_DRIVER(bcm2711_emmc2_driver);
