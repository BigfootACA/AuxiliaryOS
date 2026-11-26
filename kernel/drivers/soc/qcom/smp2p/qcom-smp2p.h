/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_QCOM_SMP2P_QCOM_SMP2P_H
#define KERNEL_DRIVERS_SOC_QCOM_SMP2P_QCOM_SMP2P_H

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
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/irq.h>
#include<kernel/connections/gpio.h>
#include<kernel/soc/mailbox.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/device-handoff.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/qcom/smem.h>
#include<kernel/soc/qcom/smem-state.h>
#include<platform.h>

#define SMP2P_MAX_ENTRIES       16U
#define SMP2P_ENTRY_NAME_SIZE   16U
#define SMP2P_ENTRY_SIZE        20U
#define SMP2P_HEADER_SIZE       20U
#define SMP2P_ITEM_SIZE         (SMP2P_HEADER_SIZE+SMP2P_MAX_ENTRIES*SMP2P_ENTRY_SIZE)
#define SMP2P_MAGIC             UINT32_C(0x504d5324)
#define SMP2P_MAX_VERSION       2U
#define SMP2P_FEATURE_SSR_ACK   BIT(0)
#define SMP2P_ALL_FEATURES      SMP2P_FEATURE_SSR_ACK
#define SMP2P_RESTART_DONE_BIT  0U
#define SMP2P_RESTART_ACK_BIT   1U
#define SMP2P_INBOUND           0U
#define SMP2P_OUTBOUND          1U
#define SMP2P_APPS_PID          0U
#define SMP2P_APPS_SMEM_BASE    427U
#define SMP2P_MODEM_SMEM_BASE   435U
#define SMP2P_ADSP_SMEM_BASE    443U
#define SMP2P_WCNSS_SMEM_BASE   451U
#define SMP2P_POWER_SMEM_BASE   459U
#define SMP2P_SLPI_SMEM_BASE    481U
#define SMP2P_TZ_SMEM_BASE      489U
#define SMP2P_CDSP_SMEM_BASE    94U

#define SMP2P_MAGIC_OFFSET          0U
#define SMP2P_VERSION_OFFSET        4U
#define SMP2P_FEATURES_OFFSET       5U
#define SMP2P_LOCAL_PID_OFFSET      8U
#define SMP2P_REMOTE_PID_OFFSET     10U
#define SMP2P_TOTAL_ENTRIES_OFFSET  12U
#define SMP2P_VALID_ENTRIES_OFFSET  14U
#define SMP2P_FLAGS_OFFSET          16U
#define SMP2P_ENTRY_OFFSET(i)       (SMP2P_HEADER_SIZE+(size_t)(i)*SMP2P_ENTRY_SIZE)
#define SMP2P_ENTRY_VALUE_OFFSET(i) (SMP2P_ENTRY_OFFSET(i)+SMP2P_ENTRY_NAME_SIZE)

typedef struct qcom_smp2p qcom_smp2p;

typedef struct smp2p_entry{
	struct smp2p_entry*next;
	qcom_smp2p*smp2p;
	char name[SMP2P_ENTRY_NAME_SIZE];
	char label[128];
	int of_node;
	uint8_t*value;
	uint32_t last_value;
	uint32_t irq_enabled;
	uint32_t irq_rising;
	uint32_t irq_falling;
	spinlock lock;
	irq_chip irqchip;
	irq_domain*domain;
	qcom_smem_state*state;
	gpio_chip gpio;
	bool inbound;
}smp2p_entry;

struct qcom_smp2p{
	device*dev;
	uint8_t*in;
	size_t in_size;
	uint8_t*out;
	size_t out_size;
	unsigned smem_items[2];
	unsigned scanned_entries;
	unsigned local_pid;
	unsigned remote_pid;
	unsigned inbound_count;
	unsigned outbound_count;
	bool ssr_ack_enabled;
	bool ssr_ack;
	bool negotiation_done;
	bool protocol_error_logged;
	bool removing;
	regmap*ipc_regmap;
	uint8_t*ipc_base;
	uint32_t ipc_offset;
	uint32_t ipc_mask;
	unsigned ipc_bit;
	mbox_client mbox_client;
	mbox_chan*mbox_chan;
	unsigned parent_irq;
	irq_type parent_type;
	bool parent_registered;
	bool legacy_binding;
	bool handoff_registered;
	device_handoff_participant handoff;
	smp2p_entry*entries;
};

extern uint16_t smp2p_read_le16(const void*pointer);
extern uint32_t smp2p_read_le24(const void*pointer);
extern uint32_t smp2p_read_le32(const void*pointer);
extern void smp2p_write_le16(void*pointer,uint16_t value);
extern void smp2p_write_le24(void*pointer,uint32_t value);
extern void smp2p_write_le32(void*pointer,uint32_t value);
extern int smp2p_kick(qcom_smp2p*smp2p);
extern int smp2p_acquire_in(qcom_smp2p*smp2p);
extern int smp2p_allocate_out(qcom_smp2p*smp2p);
extern int smp2p_parse_entries(qcom_smp2p*smp2p);
extern void smp2p_probe_cleanup(qcom_smp2p*smp2p);
extern int smp2p_validate_in(qcom_smp2p*smp2p);
extern int smp2p_match_inbound(qcom_smp2p*smp2p,bool initialize);
extern bool smp2p_parent_irq(unsigned irq,void*argument);
extern void smp2p_irq_enable(irq_data*data);
extern void smp2p_irq_disable(irq_data*data);
extern int smp2p_irq_set_type(irq_data*data,irq_type type);
extern int smp2p_irq_get_irqchip_state(
	irq_data*data,irqchip_irq_state which,bool*state
);
extern const irq_domain_ops smp2p_irq_domain_ops;
extern int smp2p_update_entry(smp2p_entry*entry,uint32_t mask,uint32_t value);

#endif
