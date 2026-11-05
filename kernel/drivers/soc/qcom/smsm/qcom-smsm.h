/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_QCOM_SMSM_QCOM_SMSM_H
#define KERNEL_DRIVERS_SOC_QCOM_SMSM_QCOM_SMSM_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/irq.h>
#include<kernel/soc/mailbox.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/qcom/smem.h>
#include<kernel/soc/qcom/smem-state.h>
#include<platform.h>

#define SMSM_SHARED_STATE_ITEM 85U
#define SMSM_CPU_INTR_MASK_ITEM 333U
#define SMSM_SIZE_INFO_ITEM 419U
#define SMSM_DEFAULT_NUM_ENTRIES 8U
#define SMSM_DEFAULT_NUM_HOSTS 3U
#define SMSM_STATE_BITS 32U

typedef struct qcom_smsm qcom_smsm;
typedef struct smsm_entry smsm_entry;
typedef struct smsm_host smsm_host;

struct smsm_host{
	regmap*ipc_regmap;
	uint32_t ipc_offset;
	unsigned ipc_bit;
	mbox_chan*mbox_chan;
};

struct smsm_entry{
	qcom_smsm*smsm;
	uint8_t*remote_state;
	uint8_t*subscription;
	uint32_t last_value;
	uint32_t irq_enabled;
	uint32_t irq_rising;
	uint32_t irq_falling;
	spinlock lock;
	irq_chip irqchip;
	irq_domain*domain;
	unsigned parent_irq;
	irq_type parent_type;
	int of_node;
	char label[96];
	bool configured;
	bool parent_registered;
};

struct qcom_smsm{
	device*dev;
	uint8_t*states;
	size_t states_size;
	uint8_t*intr_mask;
	size_t intr_mask_size;
	uint8_t*local_state;
	uint8_t*subscription;
	uint32_t local_host;
	uint32_t num_hosts;
	uint32_t num_entries;
	spinlock lock;
	smsm_entry*entries;
	smsm_host*hosts;
	qcom_smem_state*state;
	mbox_client mbox_client;
	fdt tree;
	bool removing;
};

extern const qcom_smem_state_ops smsm_state_ops;
extern uint32_t smsm_read_le32(const void*pointer);
extern void smsm_write_le32(void*pointer,uint32_t value);
extern int smsm_read_layout(qcom_smsm*smsm);
extern int smsm_allocate_context(qcom_smsm*smsm);
extern int smsm_setup_hosts(qcom_smsm*smsm);
extern void smsm_release_hosts(qcom_smsm*smsm);
extern int smsm_acquire_shared_memory(qcom_smsm*smsm);
extern int smsm_create_inbound(qcom_smsm*smsm,smsm_entry*entry,const of_node*node);
extern int smsm_unregister_parent(smsm_entry*entry);
extern int smsm_remove_domain(smsm_entry*entry);
extern int smsm_restore_inbound(smsm_entry*entry);
extern int smsm_irq_get_irqchip_state(
	irq_data*data,irqchip_irq_state which,bool*state
);
extern void smsm_clear_subscription(smsm_entry*entry);

#endif
