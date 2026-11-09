/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_SPMI_QCOM_SPMI_PMIC_ARB_QCOM_SPMI_PMIC_ARB_H
#define KERNEL_DRIVERS_SOC_SPMI_QCOM_SPMI_PMIC_ARB_QCOM_SPMI_PMIC_ARB_H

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
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/time/timer.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<platform.h>

static inline int pmic_arb_probe_rollback_error(int probe_error,int cleanup_error){
	return cleanup_error?cleanup_error:probe_error;
}

#define PMIC_ARB_VERSION                 0x0000U
#define PMIC_ARB_VERSION_V2_MIN          0x20010000U
#define PMIC_ARB_VERSION_V3_MIN          0x30000000U
#define PMIC_ARB_VERSION_V5_MIN          0x50000000U
#define PMIC_ARB_VERSION_V7_MIN          0x70000000U
#define PMIC_ARB_VERSION_V8_MIN          0x80000000U
#define PMIC_ARB_VERSION_V8P5_MIN        0x80050000U
#define PMIC_ARB_FEATURES                0x0004U
#define PMIC_ARB_FEATURES_PERIPH_MASK    0x7ffU
#define PMIC_ARB_FEATURES_V8_PERIPH_MASK 0x1fffU

#define PMIC_ARB_CMD             0x00U
#define PMIC_ARB_STATUS          0x08U
#define PMIC_ARB_WDATA0          0x10U
#define PMIC_ARB_WDATA1          0x14U
#define PMIC_ARB_RDATA0          0x18U
#define PMIC_ARB_RDATA1          0x1cU
#define PMIC_ARB_STATUS_DONE     BIT(0)
#define PMIC_ARB_STATUS_FAILURE  BIT(1)
#define PMIC_ARB_STATUS_DENIED   BIT(2)
#define PMIC_ARB_STATUS_DROPPED  BIT(3)
#define PMIC_ARB_STATUS_V8P5_CRC     BIT(2)
#define PMIC_ARB_STATUS_V8P5_PARITY  BIT(3)
#define PMIC_ARB_STATUS_V8P5_NACK    BIT(4)
#define PMIC_ARB_STATUS_V8P5_DENIED  BIT(5)
#define PMIC_ARB_STATUS_V8P5_DROPPED BIT(6)
#define PMIC_ARB_MAX_TRANS_BYTES 8U
#define PMIC_ARB_MAX_BUSES       4U
#define PMIC_ARB_MAX_PPID        8192U
#define PMIC_ARB_MAX_PERIPHS_V5  512U
#define PMIC_ARB_MAX_PERIPHS_V7  1024U
#define PMIC_ARB_MAX_PERIPHS_V8  8192U
#define PMIC_ARB_APID_VALID      BIT(15)
#define PMIC_ARB_IRQ_OWNER_V5    BIT(24)
#define PMIC_ARB_IRQ_OWNER_V8    BIT(31)
#define PMIC_ARB_INVALID_EE      UINT8_MAX
#define PMIC_ARB_ACC_ENABLE      BIT(0)

#define QPNPINT_RT_STS        0x10U
#define QPNPINT_SET_TYPE      0x11U
#define QPNPINT_POLARITY_HIGH 0x12U
#define QPNPINT_POLARITY_LOW  0x13U
#define QPNPINT_LATCHED_CLR   0x14U
#define QPNPINT_EN_SET        0x15U
#define QPNPINT_EN_CLR        0x16U

enum pmic_arb_revision{
	PMIC_ARB_V1=1,
	PMIC_ARB_V2=2,
	PMIC_ARB_V3=3,
	PMIC_ARB_V5=5,
	PMIC_ARB_V7=7,
	PMIC_ARB_V8=8,
	PMIC_ARB_V8P5=9,
};

static inline bool pmic_arb_is_v8(enum pmic_arb_revision revision){
	return revision>=PMIC_ARB_V8;
}

static inline enum pmic_arb_revision pmic_arb_version_revision(uint32_t version){
	if(version<PMIC_ARB_VERSION_V2_MIN)return PMIC_ARB_V1;
	if(version<PMIC_ARB_VERSION_V3_MIN)return PMIC_ARB_V2;
	if(version<PMIC_ARB_VERSION_V5_MIN)return PMIC_ARB_V3;
	if(version<PMIC_ARB_VERSION_V7_MIN)return PMIC_ARB_V5;
	if(version<PMIC_ARB_VERSION_V8_MIN)return PMIC_ARB_V7;
	if(version<PMIC_ARB_VERSION_V8P5_MIN)return PMIC_ARB_V8;
	return PMIC_ARB_V8P5;
}

static inline const char*pmic_arb_revision_name(enum pmic_arb_revision revision){
	switch(revision){
		case PMIC_ARB_V1:return "v1";
		case PMIC_ARB_V2:return "v2";
		case PMIC_ARB_V3:return "v3";
		case PMIC_ARB_V5:return "v5";
		case PMIC_ARB_V7:return "v7";
		case PMIC_ARB_V8:return "v8";
		case PMIC_ARB_V8P5:return "v8.5";
		default:return "unknown";
	}
}

enum pmic_arb_channel{
	PMIC_ARB_CHANNEL_RW,
	PMIC_ARB_CHANNEL_OBSERVER,
};

enum pmic_arb_opcode{
	PMIC_ARB_OP_EXT_WRITEL=0,
	PMIC_ARB_OP_EXT_READL=1,
	PMIC_ARB_OP_EXT_WRITE=2,
	PMIC_ARB_OP_RESET=3,
	PMIC_ARB_OP_SLEEP=4,
	PMIC_ARB_OP_SHUTDOWN=5,
	PMIC_ARB_OP_WAKEUP=6,
	PMIC_ARB_OP_EXT_READ=13,
	PMIC_ARB_OP_WRITE=14,
	PMIC_ARB_OP_READ=15,
	PMIC_ARB_OP_ZERO_WRITE=16,
};

typedef struct pmic_arb pmic_arb;
typedef struct pmic_arb_bus pmic_arb_bus;

struct pmic_arb_apid{
	uint16_t ppid;
	uint8_t write_ee;
	uint8_t irq_ee;
	bool valid;
	bool warned;
	bool transfer_warned;
};

struct pmic_arb_bus{
	pmic_arb*arb;
	spmi_controller controller;
	of_node node;
	uint8_t*intr;
	uint8_t*cnfg;
	uint8_t*apid_owner;
	size_t intr_size;
	size_t cnfg_size;
	size_t apid_owner_size;
	uint16_t*ppid_to_apid;
	struct pmic_arb_apid*apids;
	uint16_t base_apid;
	uint16_t apid_count;
	uint16_t last_apid;
	uint16_t min_apid;
	uint16_t max_apid;
	uint8_t id;
	spinlock hw_lock;
	irq_chip chip;
	irq_domain*domain;
	unsigned parent_irq;
	bool parent_irq_registered;
	bool cleanup_pending;
};

struct pmic_arb{
	device*dev;
	uint8_t*core;
	uint8_t*rd_base;
	uint8_t*wr_base;
	uint8_t*apid_map;
	size_t core_size;
	size_t rd_size;
	size_t wr_size;
	size_t apid_map_size;
	enum pmic_arb_revision revision;
	uint64_t core_phys;
	uint32_t version;
	uint32_t features;
	uint8_t channel;
	uint8_t ee;
	uint16_t max_periphs;
	pmic_arb_bus buses[PMIC_ARB_MAX_BUSES];
	unsigned bus_count;
};

static inline uint32_t arb_read(const uint8_t*base,size_t offset){
	return mmio_read32((void*)(base+offset));
}

static inline void arb_write(uint8_t*base,size_t offset,uint32_t value){
	mmio_write32(base+offset,value);
}

extern int pmic_arb_ppid_to_apid(pmic_arb_bus*bus,uint16_t ppid,uint16_t*out);
extern int pmic_arb_check_write(pmic_arb_bus*bus,uint16_t apid,uint8_t sid,uint16_t address);
extern int pmic_arb_check_irq(pmic_arb_bus*bus,uint16_t apid,uint8_t sid,uint16_t address);
extern int pmic_arb_init_mapping(pmic_arb_bus*bus);
extern int pmic_arb_controller_read(spmi_controller*controller,uint8_t opcode,uint8_t sid,uint16_t address,uint8_t*buffer,size_t length);
extern int pmic_arb_controller_write(spmi_controller*controller,uint8_t opcode,uint8_t sid,uint16_t address,const uint8_t*buffer,size_t length);
extern int pmic_arb_controller_masked_write(spmi_controller*controller,uint8_t sid,uint16_t address,const uint8_t*value,const uint8_t*mask,size_t length);
extern const spmi_controller_ops pmic_arb_controller_ops;
extern void pmic_arb_irq_enable(irq_data*data);
extern void pmic_arb_irq_disable(irq_data*data);
extern void pmic_arb_irq_ack(irq_data*data);
extern void pmic_arb_irq_eoi(irq_data*data,uint64_t token);
extern int pmic_arb_irq_set_type(irq_data*data,irq_type type);
extern const irq_domain_ops pmic_arb_domain_ops;
extern bool pmic_arb_irq_handler(unsigned parent_irq,void*arg);

#endif
