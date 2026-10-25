/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MMC_H
#define _KERNEL_MMC_H
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>

typedef struct device device;
typedef struct mmc_host mmc_host;
typedef struct mmc_card mmc_card;
typedef struct mmc_request mmc_request;
typedef struct mmc_command mmc_command;
typedef struct mmc_data mmc_data;
typedef struct mmc_host_ops mmc_host_ops;
typedef struct mmc_pwrseq mmc_pwrseq;
typedef struct mmc_pwrseq_ops mmc_pwrseq_ops;
typedef void(*mmc_sdio_irq_handler)(mmc_host*host,void*arg);

typedef enum mmc_signal_voltage{
	MMC_SIGNAL_VOLTAGE_330,
	MMC_SIGNAL_VOLTAGE_180,
	MMC_SIGNAL_VOLTAGE_120,
}mmc_signal_voltage;

#define MMC_DATA_READ  BIT(0)
#define MMC_DATA_WRITE BIT(1)
#define MMC_RSP_PRESENT BIT(0)
#define MMC_RSP_136 BIT(1)
#define MMC_RSP_CRC BIT(2)
#define MMC_RSP_BUSY BIT(3)
#define MMC_RSP_OPCODE BIT(4)

struct mmc_command{
	uint32_t opcode;
	uint32_t arg;
	uint32_t resp[4];
	uint32_t flags;
	int error;
};
struct mmc_data{
	void*buf;
	size_t blocks;
	size_t blksz;
	uint32_t flags;
	int error;
};
struct mmc_request{
	mmc_command*cmd;
	mmc_data*data;
	mmc_command*stop;
	void(*done)(mmc_request*mrq);
	void*private;
	/* MMC core-owned state while an asynchronous request is in flight. */
	mmc_host*core_host;
	void(*core_done)(mmc_request*mrq);
	void*core_private;
	bool core_active;
};
struct mmc_host_ops{
	int(*request)(mmc_host*host,mmc_request*mrq);
	int(*set_ios)(mmc_host*host,unsigned clock,unsigned bus_width,bool power);
	int(*get_cd)(mmc_host*host);
	int(*get_ro)(mmc_host*host);
	int(*card_busy)(mmc_host*host);
	int(*hw_reset)(mmc_host*host);
	int(*enable_sdio_irq)(mmc_host*host,bool enable);
	int(*set_signal_voltage)(mmc_host*host,mmc_signal_voltage voltage);
};
struct mmc_pwrseq_ops{
	int(*pre_power_on)(mmc_pwrseq*pwrseq,mmc_host*host);
	int(*post_power_on)(mmc_pwrseq*pwrseq,mmc_host*host);
	int(*power_off)(mmc_pwrseq*pwrseq,mmc_host*host);
};
struct mmc_pwrseq{
	device*dev;
	const mmc_pwrseq_ops*ops;
	void*private;
	mmc_pwrseq*next;
	unsigned users;
	bool registered;
};
struct mmc_host{
	const char*name;
	device*dev;
	const mmc_host_ops*ops;
	unsigned f_min;
	unsigned f_max;
	unsigned max_req_size;
	unsigned max_blk_size;
	unsigned max_blk_count;
	unsigned bus_width;
	spinlock lock;
	mmc_card*card;
	mmc_pwrseq*pwrseq;
	mmc_sdio_irq_handler sdio_irq_handler;
	void*sdio_irq_arg;
	unsigned ios_clock;
	unsigned ios_bus_width;
	mmc_signal_voltage signal_voltage;
	unsigned active_requests;
	unsigned sdio_irq_readers;
	bool registered;
	bool powered;
	bool removing;
	bool ios_busy;
	bool resetting;
	bool sdio_irq_enabled;
};
struct mmc_card{
	mmc_host*host;
	uint64_t capacity;
	unsigned block_size;
	uint32_t rca;
	bool read_only;
	bool byte_addressed;
	void*priv;
};

extern int mmc_add_host(mmc_host*host);
extern int mmc_remove_host(mmc_host*host);
extern int mmc_submit_request(mmc_host*host,mmc_request*mrq);
extern int mmc_set_ios(mmc_host*host,unsigned clock,unsigned bus_width,bool power);
extern int mmc_get_cd(mmc_host*host);
extern int mmc_get_ro(mmc_host*host);
extern int mmc_card_busy(mmc_host*host);
extern int mmc_hw_reset(mmc_host*host);
extern int mmc_set_signal_voltage(mmc_host*host,mmc_signal_voltage voltage);
extern int mmc_claim_sdio_irq(mmc_host*host,mmc_sdio_irq_handler handler,void*arg);
extern int mmc_release_sdio_irq(mmc_host*host,mmc_sdio_irq_handler handler,void*arg);
extern void mmc_signal_sdio_irq(mmc_host*host);
extern mmc_card*mmc_alloc_card(mmc_host*host);
extern void mmc_free_card(mmc_card*card);
extern int mmc_read_blocks(mmc_card*card,uint64_t start,unsigned blocks,void*buf);
extern int mmc_write_blocks(mmc_card*card,uint64_t start,unsigned blocks,const void*buf);
extern int mmc_sd_attach(mmc_host*host);
extern int mmc_sd_detach(mmc_host*host);
extern int mmc_pwrseq_register(mmc_pwrseq*pwrseq);
extern int mmc_pwrseq_unregister(mmc_pwrseq*pwrseq);

#endif
