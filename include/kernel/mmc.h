/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MMC_H
#define _KERNEL_MMC_H
#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/spinlock.h>

typedef struct device device;
typedef struct mmc_host mmc_host;
typedef struct mmc_card mmc_card;
typedef struct mmc_request mmc_request;
typedef struct mmc_command mmc_command;
typedef struct mmc_data mmc_data;
typedef struct mmc_host_ops mmc_host_ops;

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
};
struct mmc_host_ops{
	int(*request)(mmc_host*host,mmc_request*mrq);
	int(*set_ios)(mmc_host*host,unsigned clock,unsigned bus_width,bool power);
	int(*get_cd)(mmc_host*host);
	int(*get_ro)(mmc_host*host);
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
	bool registered;
};
struct mmc_card{
	mmc_host*host;
	uint64_t capacity;
	unsigned block_size;
	uint32_t rca;
	bool read_only;
	void*priv;
};

int mmc_add_host(mmc_host*host);
int mmc_remove_host(mmc_host*host);
int mmc_submit_request(mmc_host*host,mmc_request*mrq);
int mmc_set_ios(mmc_host*host,unsigned clock,unsigned bus_width,bool power);
int mmc_get_cd(mmc_host*host);
int mmc_get_ro(mmc_host*host);
mmc_card*mmc_alloc_card(mmc_host*host);
void mmc_free_card(mmc_card*card);
int mmc_read_blocks(mmc_card*card,uint64_t start,unsigned blocks,void*buf);
int mmc_write_blocks(mmc_card*card,uint64_t start,unsigned blocks,const void*buf);

#endif
