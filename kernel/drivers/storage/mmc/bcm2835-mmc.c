/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Broadcom BCM2835 SDHOST controller (PIO command/data path). */
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <limits.h>
#include <libfdt.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/mm/mmio.h>
#include <kernel/storage/mmc.h>
#include <kernel/task/task.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/soc/clock.h>
#include <platform.h>

#define SDCMD 0x00
#define SDARG 0x04
#define SDTOUT 0x08
#define SDCDIV 0x0c
#define SDRSP0 0x10
#define SDRSP1 0x14
#define SDRSP2 0x18
#define SDRSP3 0x1c
#define SDHSTS 0x20
#define SDVDD 0x30
#define SDEDM 0x34
#define SDHCFG 0x38
#define SDHBCT 0x3c
#define SDDATA 0x40
#define SDHBLC 0x50

#define SDCMD_NEW_FLAG 0x8000
#define SDCMD_FAIL_FLAG 0x4000
#define SDCMD_BUSYWAIT 0x0800
#define SDCMD_NO_RESPONSE 0x0400
#define SDCMD_LONG_RESPONSE 0x0200
#define SDCMD_WRITE_CMD 0x0080
#define SDCMD_READ_CMD 0x0040
#define SDHSTS_REW_TIME_OUT 0x80
#define SDHSTS_CMD_TIME_OUT 0x40
#define SDHSTS_CRC16_ERROR 0x20
#define SDHSTS_CRC7_ERROR 0x10
#define SDHSTS_FIFO_ERROR 0x08
#define SDHSTS_ERROR_MASK 0xf8
#define SDHSTS_DATA_FLAG 0x01
#define SDEDM_FORCE_DATA_MODE BIT(19)
#define SDEDM_FSM_MASK 0xf
#define SDEDM_FSM_READWAIT 0x4
#define SDEDM_FSM_READDATA 0x2
#define SDEDM_FSM_WRITEDATA 0x3
#define SDEDM_FIFO_COUNT(v) (((v) >> 4) & 0x1f)
#define SDHCFG_WIDE_INT_BUS BIT(1)
#define SDHCFG_WIDE_EXT_BUS BIT(2)
#define SDVDD_POWER_ON 1

struct bcm2835_mmc {
	uintn_t base;
	uint32_t input_hz;
	clk *clock;
	mmc_host host;
};

static inline uint32_t sd_read(struct bcm2835_mmc *d, unsigned off)
{
	return mmio_read32((void *)(d->base + off));
}

static inline void sd_write(struct bcm2835_mmc *d, unsigned off, uint32_t v)
{
	mmio_write32((void *)(d->base + off), v);
}

static int bcm2835_wait_cmd(struct bcm2835_mmc *d, mmc_command *cmd)
{
	unsigned n;
	uint32_t value, status;
	for (n = 0; n < 1000000; n++) {
		value = sd_read(d, SDCMD);
		status = sd_read(d, SDHSTS);
		if (status & SDHSTS_ERROR_MASK)
			break;
		if (!(value & SDCMD_NEW_FLAG))
			break;
		cpu_relax();
	}
	if (n == 1000000) return ETIMEDOUT;
	if ((value & SDCMD_FAIL_FLAG) || (status & SDHSTS_ERROR_MASK)) {
		if (status & SDHSTS_CMD_TIME_OUT) return ETIMEDOUT;
		return EIO;
	}
	if (!(cmd->flags & MMC_RSP_PRESENT)) return 0;
	cmd->resp[0] = sd_read(d, SDRSP0);
	if (cmd->flags & MMC_RSP_136) {
		cmd->resp[1] = sd_read(d, SDRSP1);
		cmd->resp[2] = sd_read(d, SDRSP2);
		cmd->resp[3] = sd_read(d, SDRSP3);
	}
	return 0;
}

static int bcm2835_transfer_data(struct bcm2835_mmc *d, mmc_data *data)
{
	uint64_t total;
	uint8_t *bytes;
	unsigned n, idle = 0;
	bool read;
	if (!data || !data->buf || !data->blocks || !data->blksz ||
		data->blksz > 0xffff || data->blocks > UINT32_MAX)
		return EINVAL;
	if ((uint64_t)data->blocks > UINT64_MAX / data->blksz) return EOVERFLOW;
	total = (uint64_t)data->blocks * data->blksz;
	if (total > SIZE_MAX) return EOVERFLOW;
	read = !!(data->flags & MMC_DATA_READ);
	sd_write(d, SDHBCT, (uint32_t)data->blksz);
	sd_write(d, SDHBLC, (uint32_t)data->blocks);
	bytes = data->buf;
	for (uint64_t done = 0; done < total; ) {
		uint32_t edm, status;
		edm = sd_read(d, SDEDM);
		status = sd_read(d, SDHSTS);
		if (status & SDHSTS_ERROR_MASK) return EIO;
		if (read ? !SDEDM_FIFO_COUNT(edm) : SDEDM_FIFO_COUNT(edm) >= 16) {
			if (++idle == 1000000) return ETIMEDOUT;
			cpu_relax();
			continue;
		}
		idle = 0;
		if (read) {
			uint32_t word = sd_read(d, SDDATA);
			unsigned count = (unsigned)MIN((uint64_t)4, total - done);
			for (n = 0; n < count; n++) bytes[done + n] = (uint8_t)(word >> (8 * n));
			done += count;
		} else {
			uint32_t word = 0;
			unsigned count = (unsigned)MIN((uint64_t)4, total - done);
			for (n = 0; n < count; n++) word |= (uint32_t)bytes[done + n] << (8 * n);
			sd_write(d, SDDATA, word);
			done += count;
		}
	}
	return 0;
}

static int bcm2835_mmc_request(mmc_host *host, mmc_request *mrq)
{
	struct bcm2835_mmc *d;
	mmc_command *cmd;
	uint32_t flags, status;
	int r;
	if (!host || !(d = host->dev ? host->dev->data : NULL) || !mrq || !(cmd = mrq->cmd))
		return EINVAL;
	if (cmd->opcode > 63) return EINVAL;
	sd_write(d, SDHSTS, 0x7f8);
	sd_write(d, SDARG, cmd->arg);
	if (mrq->data) {
		if (!mrq->data->buf || !mrq->data->blocks || !mrq->data->blksz)
			return EINVAL;
		sd_write(d, SDHBCT, (uint32_t)mrq->data->blksz);
		sd_write(d, SDHBLC, (uint32_t)mrq->data->blocks);
	}
	flags = SDCMD_NEW_FLAG | (cmd->opcode & 0x3f);
	if (!(cmd->flags & MMC_RSP_PRESENT)) flags |= SDCMD_NO_RESPONSE;
	else if (cmd->flags & MMC_RSP_136) flags |= SDCMD_LONG_RESPONSE;
	if (cmd->flags & MMC_RSP_BUSY) flags |= SDCMD_BUSYWAIT;
	if (mrq->data) flags |= (mrq->data->flags & MMC_DATA_READ) ? SDCMD_READ_CMD : SDCMD_WRITE_CMD;
	sd_write(d, SDCMD, flags);
	r = bcm2835_wait_cmd(d, cmd);
	cmd->error = r;
	if (!r && mrq->data) {
		r = bcm2835_transfer_data(d, mrq->data);
		mrq->data->error = r;
		status = sd_read(d, SDHSTS);
		sd_write(d, SDHSTS, status);
	}
	if (!r && mrq->stop) {
		sd_write(d, SDARG, mrq->stop->arg);
		sd_write(
			d, SDCMD,
			SDCMD_NEW_FLAG | (mrq->stop->opcode & 0x3f) | ((mrq->stop->flags & MMC_RSP_PRESENT) ? 0 : SDCMD_NO_RESPONSE)
		);
		r = bcm2835_wait_cmd(d, mrq->stop);
		mrq->stop->error = r;
	}
	if (mrq->done) mrq->done(mrq);
	return 0;
}

static int bcm2835_mmc_set_ios(
	mmc_host *host, unsigned clock,unsigned width, bool power
)
{
	struct bcm2835_mmc *d;
	uint32_t div, cfg;
	if (!host || !(d = host->dev ? host->dev->data : NULL)) return EINVAL;
	if (!power) {
		sd_write(d, SDVDD, 0);
		return 0;
	}
	sd_write(d, SDVDD, SDVDD_POWER_ON);
	if (clock) {
		div = d->input_hz / clock;
		if (div > 1) div = (div - 2) / 2;
		if (div > 0x7ff) div = 0x7ff;
		sd_write(d, SDCDIV, div);
	}
	cfg = sd_read(d, SDHCFG);
	cfg &= ~(SDHCFG_WIDE_INT_BUS | SDHCFG_WIDE_EXT_BUS);
	if (width >= 4) cfg |= SDHCFG_WIDE_INT_BUS;
	if (width >= 8) cfg |= SDHCFG_WIDE_EXT_BUS;
	sd_write(d, SDHCFG, cfg);
	return 0;
}

static const mmc_host_ops bcm2835_mmc_ops = {
	.request = bcm2835_mmc_request,
	.set_ios = bcm2835_mmc_set_ios,
};

static int bcm2835_mmc_probe(device *dev)
{
	struct bcm2835_mmc *d;
	uint32_t hz = 100000000;
	int r;
	if (!dev || !(d = dev->data) || !dev->res || dev->res->length < 0x54) return EINVAL;
	d->base = dev->res->base;
	if (of_read_u32(&dev->of, "clock-frequency", &hz)) hz = 100000000;
	d->clock = clk_get_optional(dev, NULL);
	if (d->clock && !clk_prepare_enable(d->clock) && clk_get_rate(d->clock)) hz = (uint32_t)clk_get_rate(d->clock);
	d->input_hz = hz;
	sd_write(d, SDHSTS, 0x7f8);
	sd_write(d, SDTOUT, 0xf00000);
	d->host = (mmc_host){
		.name = dev->id,
		.dev = dev,
		.ops = &bcm2835_mmc_ops,
		.f_min = 400000,
		.f_max = 50000000,
		.max_blk_size = 512,
		.max_blk_count = 65535,
		.bus_width = 4,
	};
	r = mmc_add_host(&d->host);
	if (r && d->clock) clk_disable_unprepare(d->clock), clk_put(d->clock);
	if (!r) dev_info(dev, "Broadcom BCM2835 SDHOST at 0x%" FMT_HN, (uintn_t)d->base);
	return r;
}

static of_match bcm2835_mmc_of_match[] = {
	{"brcm,bcm2835-sdhost", NULL},
	{NULL, NULL},
};

static driver bcm2835_mmc_driver = {
	.id = "bcm2835-sdhost",
	.name = "Broadcom BCM2835 SDHOST",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct bcm2835_mmc),
	.probe = bcm2835_mmc_probe,
	.of = bcm2835_mmc_of_match,
	.features = {
		.mmio = true,
		.translatable = true,
	},
};

REGISTER_DRIVER(bcm2835_mmc_driver);
