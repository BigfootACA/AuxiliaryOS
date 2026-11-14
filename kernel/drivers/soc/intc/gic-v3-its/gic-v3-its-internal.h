/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _GIC_V3_ITS_INTERNAL_H
#define _GIC_V3_ITS_INTERNAL_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>
#include<kernel/soc/dma.h>
#include<kernel/core/irq.h>
#include<kernel/pci/pci.h>
#include<kernel/core/spinlock.h>
#include<platform.h>
#include"../gic-common.h"
#include"../gic-its.h"
#include"../gic-v3.h"

#define GITS_CTLR                0x0000U
#define GITS_TYPER               0x0008U
#define GITS_CBASER              0x0080U
#define GITS_CWRITER             0x0088U
#define GITS_CREADR              0x0090U
#define GITS_BASER               0x0100U
#define GITS_PIDR2               0xffe8U
#define GITS_TRANSLATER          0x10040U

#define GITS_CTLR_ENABLE         BIT(0)
#define GITS_CTLR_QUIESCENT      BIT(31)
#define GITS_TYPER_PLPIS         BIT(0)
#define GITS_TYPER_PTA           BIT(19)
#define GITS_BASER_COUNT         8U
#define GITS_BASER_VALID         (1ULL<<63)
#define GITS_BASER_TYPE_SHIFT    56U
#define GITS_BASER_ENTRY_SHIFT   48U
#define GITS_BASER_TYPE_DEVICE   1U
#define GITS_BASER_TYPE_COLL     4U
#define GITS_BASER_PAGE_4K       0U
#define GITS_BASER_PAGE_16K      (1ULL<<8)
#define GITS_BASER_PAGE_64K      (2ULL<<8)
#define GITS_BASER_PAGE_MASK     (3ULL<<8)
#define GITS_BASER_PAGES_MASK    0xffULL
#define GITS_BASER_ADDR_MASK     0x000fffffffff000ULL
#define GITS_BASER_SHAREABLE     (1ULL<<10)
#define GITS_BASER_CACHEABLE     (7ULL<<59)
#define GITS_CBASER_ADDR_MASK    0x000fffffffff000ULL
#define GITS_CBASER_SHAREABLE    (1ULL<<10)
#define GITS_CBASER_CACHEABLE    (7ULL<<59)
#define GITS_CMDQ_SIZE           SIZE_64KB
#define GITS_ITT_ALIGN           256U

#define GITS_CMD_MOVI            0x01U
#define GITS_CMD_MAPD            0x08U
#define GITS_CMD_MAPC            0x09U
#define GITS_CMD_MAPTI           0x0aU
#define GITS_CMD_INV             0x0cU
#define GITS_CMD_DISCARD         0x0fU
#define GITS_CMD_SYNC            0x05U

typedef struct its_cmd{
	uint64_t word[4];
}its_cmd;

typedef struct its_table{
	void*cpu;
	dma_addr_t dma;
	size_t size;
}its_table;

typedef struct its_msi_group {
	struct its_msi_group *next;
	uint32_t devid;
	uint32_t events_used[4];
	unsigned int event_order, refs;
	void *itt;
	dma_addr_t itt_dma;
	size_t itt_size;
	bool mapd_started, ready, busy, retiring;
} its_msi_group;

typedef struct its_device{
	struct its_device*next;
	its_msi_group *group;
	uint32_t devid;
	uint32_t event;
	uint32_t lpi;
	unsigned irq;
	unsigned collection;
	bool releasing;
	bool mapti_started;
	unsigned int release_stage;
	void*itt;
	dma_addr_t itt_dma;
	size_t itt_size;
}its_device;

typedef struct gic_its{
	struct gic_its*next;
	device*dev;
	gic_v3*gic;
	void*base;
	uint64_t phys;
	uint64_t typer;
	unsigned device_bits;
	uint64_t device_limit;
	unsigned event_bits;
	unsigned ite_size;
	void*cmdq;
	dma_addr_t cmdq_dma;
	unsigned cmd_write;
	its_table tables[GITS_BASER_COUNT];
	bool*collection_mapped;
	uint64_t*collection_target;
	unsigned collection_count;
	its_device*devices;
	its_msi_group *msi_groups;
	spinlock lock;
	spinlock device_lock;
	spinlock collection_lock;
	irq_chip chip;
	irq_domain*domain;
}gic_its;

extern int its_wait_ctlr(gic_its*its,unsigned mask,bool set);
extern int its_wait_queue(gic_its*its,unsigned from,unsigned target);
extern int its_map_collection(gic_its*its,unsigned index);
extern uint64_t its_ack(irq_chip*chip);
extern void its_eoi(irq_data*data,uint64_t token);
extern void its_enable(irq_data*data);
extern void its_disable(irq_data*data);
extern int its_set_type(irq_data*data,irq_type type);
extern int its_set_affinity(irq_data*data,uint64_t cpu_mask);
extern const irq_domain_ops its_domain_ops;
extern const struct pci_msi_ops its_msi_ops;
extern int its_setup_hardware(gic_its*its);
extern int its_device_table_layout(unsigned bits,unsigned entry,size_t page_size,size_t*size,uint64_t*limit);

#endif
