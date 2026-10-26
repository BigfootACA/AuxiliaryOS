/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QCOM_CRM_INTERNAL_H
#define QCOM_CRM_INTERNAL_H
#include <errno.h>
#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/initdata.h>
#include <kernel/core/kernel.h>
#include <kernel/mm/mmio.h>
#include <kernel/mm/memory.h>
#include <kernel/soc/clock.h>
#include <kernel/soc/qcom/crm.h>
#include <kernel/task/sync.h>
#include <stdio.h>
#include <platform.h>

#define QCOM_CRM_MAX_DRVS 16U

struct qcom_crm_layout{
	unsigned drv_stride,busy,update,perf,bw,resource_stride,channel_stride;
};

struct qcom_crm_io{
	uint32_t(*read)(void*data,bool common,unsigned offset);
	void(*write)(void*data,unsigned offset,uint32_t value);
	uintn_t(*map)(void*data,uint64_t base,size_t size);
	int(*unmap)(void*data,uintn_t address,size_t size);
	void*data;
};

struct qcom_crm_drv{
	spinlock lock;
	uint32_t*perf,*bw;
	bool available,pending,touched;
	unsigned channel;
};

struct qcom_cesta;
struct qcom_crm{
	device*dev;
	const struct qcom_crm_layout*layout;
	struct qcom_crm_io io;
	uint8_t*base,*common;
	size_t base_size,common_size;
	unsigned num_hw,num_perf,num_bw,num_states;
	struct qcom_crm_drv drvs[QCOM_CRM_MAX_DRVS];
	char name[32];
	unsigned users;
	bool registered,draining;
	clk*xo;
	clk_provider clocks;
	clk_hw**clock_slots;
	struct qcom_cesta*cesta;
	struct qcom_crm*next;
};

struct qcom_crm_client{
	struct qcom_crm*crm;
	unsigned drv;
};

extern const struct qcom_crm_layout qcom_crm_pcie_v2;
extern int qcom_crm_init(struct qcom_crm*crm,uint32_t mask);
extern void qcom_crm_destroy(struct qcom_crm*crm);
extern int qcom_crm_publish(struct qcom_crm*crm);
extern int qcom_crm_unpublish(struct qcom_crm*crm);
extern int qcom_crm_perf(struct qcom_crm*crm,unsigned drv,unsigned resource,unsigned level);
extern int qcom_crm_vote(struct qcom_crm*crm,unsigned drv,bool perf,unsigned resource,
	const uint32_t*votes,unsigned count);
extern int qcom_cesta_register(struct qcom_crm*crm);
extern int qcom_cesta_unregister(struct qcom_crm*crm);
extern int qcom_crm_find(of_node*source,const char*name,of_node*target);
extern bool qcom_crm_pending(struct qcom_crm*crm,unsigned drv);
extern int qcom_crm_quiesce(struct qcom_crm*crm);
#endif
