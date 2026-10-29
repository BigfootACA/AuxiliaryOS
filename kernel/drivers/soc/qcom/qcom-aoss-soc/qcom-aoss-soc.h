/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_QCOM_QCOM_AOSS_SOC_QCOM_AOSS_SOC_H
#define KERNEL_DRIVERS_SOC_QCOM_QCOM_AOSS_SOC_QCOM_AOSS_SOC_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdarg.h>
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
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/task/sync.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/mailbox.h>
#include<kernel/soc/qcom/aoss.h>
#include<kernel/sensors/thermal.h>
#include<platform.h>

/* The SMEM item downstream msm_qmp finds a remote's message RAM in. */
#define QMP_SMEM_ITEM                     629U
#define QMP_DESC_MAGIC                    0x00U
#define QMP_DESC_VERSION                  0x04U
#define QMP_DESC_UCORE_LINK_STATE         0x0cU
#define QMP_DESC_UCORE_LINK_STATE_ACK     0x10U
#define QMP_DESC_UCORE_CH_STATE           0x14U
#define QMP_DESC_UCORE_CH_STATE_ACK       0x18U
#define QMP_DESC_MCORE_LINK_STATE         0x24U
#define QMP_DESC_MCORE_LINK_STATE_ACK     0x28U
#define QMP_DESC_MCORE_CH_STATE           0x2cU
#define QMP_DESC_MCORE_CH_STATE_ACK       0x30U
#define QMP_DESC_MCORE_MBOX_SIZE          0x34U
#define QMP_DESC_MCORE_MBOX_OFFSET        0x38U
#define QMP_DESC_SIZE                     0x3cU

#define QMP_STATE_UP                      UINT32_C(0x0000ffff)
#define QMP_STATE_DOWN                    UINT32_C(0xffff0000)
#define QMP_MAGIC                         UINT32_C(0x4d41494c)
#define QMP_VERSION                       1U
#define QMP_MSG_LEN                       96U
#define QMP_TIMEOUT_MS                    1000U
#define QMP_FALLBACK_SPINS                1000000U
#define QMP_MAX_COOLING_RESOURCES         3U

typedef bool(*qmp_condition)(qmp*handle);
typedef struct qmp_cooling_resource qmp_cooling_resource;
struct qmp_mailbox;

struct qmp_cooling_resource{
	qmp*handle;
	device child;
	thermal_cooling_device cooling;
	const char*resource;
	bool state;
};

struct qmp{
	device*dev;
	qmp*forward;
	struct qmp_mailbox*mailbox;
	uint8_t*msgram;
	uint8_t*irq_reg;
	size_t msgram_size;
	size_t desc_offset;
	uint32_t irq_mask;
	mbox_client mbox_client;
	mbox_chan*mbox_chan;
	unsigned irq;
	irq_type irq_type;
	size_t offset;
	size_t size;
	completion event;
	mutex tx_lock;
	spinlock state_lock;
	unsigned users;
	unsigned active_calls;
	clk_hw qdss_hw;
	clk_hw*clock_hws[1];
	clk_provider clock_provider;
	char clock_name[96];
	qmp_cooling_resource cooling[QMP_MAX_COOLING_RESOURCES];
	unsigned cooling_count;
	bool irq_registered;
	bool opened;
	bool qdss_registered;
	bool clock_provider_registered;
	bool ready;
	bool removing;
	bool direct_kick;
};

extern driver qcom_aoss_driver;
extern int qmp_clock_register(qmp*handle);
extern int qmp_clock_unregister(qmp*handle);
extern int qmp_cooling_register(qmp*handle);
extern int qmp_cooling_unregister(qmp*handle);
extern void qmp_probe_cleanup(qmp*handle);
extern int qmp_probe(device*dev);
extern int qmp_mailbox_probe(qmp*handle);
extern int qmp_mailbox_remove(qmp*handle);
extern int qmp_mailbox_register(qmp*handle,qmp*target,unsigned channels,int(*send)(qmp*,const char*));

#endif
