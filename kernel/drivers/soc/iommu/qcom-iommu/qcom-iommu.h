/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_IOMMU_QCOM_IOMMU_H
#define KERNEL_DRIVERS_SOC_IOMMU_QCOM_IOMMU_H

#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/iommu.h>
#include<kernel/task/sync.h>
#include"../arm-smmu-pgtable.h"

#define QCOM_IOMMU_MAX_ASID 256U
#define QCOM_IOMMU_CTX_STRIDE 0x1000U
#define QCOM_IOMMU_CTX_SCTLR 0x000U
#define QCOM_IOMMU_CTX_RESUME 0x008U
#define QCOM_IOMMU_CTX_TCR2 0x010U
#define QCOM_IOMMU_CTX_TTBR0 0x020U
#define QCOM_IOMMU_CTX_TTBR1 0x028U
#define QCOM_IOMMU_CTX_TCR 0x030U
#define QCOM_IOMMU_CTX_MAIR0 0x038U
#define QCOM_IOMMU_CTX_MAIR1 0x03cU
#define QCOM_IOMMU_CTX_FSR 0x058U
#define QCOM_IOMMU_CTX_FAR 0x060U
#define QCOM_IOMMU_CTX_FSYNR0 0x068U
#define QCOM_IOMMU_CTX_TLBIVA 0x600U
#define QCOM_IOMMU_CTX_TLBIASID 0x610U
#define QCOM_IOMMU_CTX_TLBIVAL 0x620U
#define QCOM_IOMMU_CTX_TLBSYNC 0x7f0U
#define QCOM_IOMMU_CTX_TLBSTATUS 0x7f4U
#define QCOM_IOMMU_TLB_ACTIVE BIT(0)
#define QCOM_IOMMU_RESUME_TERMINATE BIT(0)
#define QCOM_IOMMU_FSR_SS BIT(30)
#define QCOM_IOMMU_FSR_FAULT (BIT(31)|BIT(30)|BIT(8)|BIT(7)|BIT(6)|\
	BIT(5)|BIT(4)|BIT(3)|BIT(2)|BIT(1))
#define QCOM_IOMMU_TCR_EAE BIT(31)
#define QCOM_IOMMU_TCR_EPD1 BIT(23)
#define QCOM_IOMMU_TCR_SH_OUTER (2U<<12)
#define QCOM_IOMMU_TCR2_SEP_UPSTREAM (7U<<15)
#define QCOM_IOMMU_TCR2_PASIZE_40 2U
#define QCOM_IOMMU_SCTLR_S1_ASIDPNE BIT(12)
#define QCOM_IOMMU_SCTLR_CFCFG BIT(7)
#define QCOM_IOMMU_SCTLR_CFIE BIT(6)
#define QCOM_IOMMU_SCTLR_CFRE BIT(5)
#define QCOM_IOMMU_SCTLR_AFE BIT(2)
#define QCOM_IOMMU_SCTLR_TRE BIT(1)
#define QCOM_IOMMU_SCTLR_M BIT(0)
#define QCOM_IOMMU_TLB_SYNC_POLLS 100000U

typedef struct qcom_iommu_hw qcom_iommu_hw;
typedef struct qcom_iommu_ctx qcom_iommu_ctx;
typedef struct qcom_iommu_domain qcom_iommu_domain;
typedef struct qcom_iommu_attachment qcom_iommu_attachment;
typedef int(*qcom_iommu_restore_sec_cfg_fn)(void*arg,uint32_t secure_id,uint32_t asid);

typedef struct qcom_iommu_s1_regs{
	uint64_t ttbr0;
	uint64_t mair;
	uint32_t tcr;
	uint32_t tcr2;
	uint32_t sctlr;
}qcom_iommu_s1_regs;

struct qcom_iommu_ctx{
	qcom_iommu_hw*hw;
	device resource;
	of_node node;
	uint8_t*base;
	size_t size;
	uint32_t asid;
	unsigned irq;
	irq_type irq_type;
	iommu_domain*domain;
	unsigned references;
	bool needs_secure_setup;
	bool secure_init;
	bool secured_context;
	bool irq_registered;
};

struct qcom_iommu_hw{
	device*dev;
	uint8_t*base;
	size_t size;
	uint32_t secure_id;
	uint32_t max_asid;
	clk*clocks[3];
	unsigned clock_count;
	qcom_iommu_ctx*contexts[QCOM_IOMMU_MAX_ASID];
	unsigned context_count;
	iommu_provider provider;
	mutex lock;
	qcom_iommu_restore_sec_cfg_fn restore_sec_cfg;
	void*restore_sec_cfg_arg;
	bool has_secure_context;
	bool secure_ready;
	bool secure_table_user;
	bool contexts_ready;
};

struct qcom_iommu_attachment{
	device*consumer;
	qcom_iommu_ctx**contexts;
	unsigned count;
	qcom_iommu_attachment*next;
};

struct qcom_iommu_domain{
	iommu_domain core;
	qcom_iommu_hw*hw;
	arm_lpae_pgtable table;
	qcom_iommu_attachment*attachments;
	uint64_t unmap_iova;
	size_t unmap_size;
	size_t unmap_done;
	bool table_ready;
};

typedef struct qcom_iommu_clock_ops{
	int(*get)(void*arg,device*dev,const char*name,bool required,clk**out);
	int(*enable)(void*arg,clk*clock);
	void(*disable)(void*arg,clk*clock);
	void(*put)(void*arg,clk*clock);
}qcom_iommu_clock_ops;

typedef struct qcom_iommu_secure_table{
	mutex lock;
	void*memory;
	uint64_t physical;
	size_t size;
	unsigned users;
	bool initialized;
	bool allocation_valid;
}qcom_iommu_secure_table;

typedef struct qcom_iommu_secure_ops{
	int(*size)(void*arg,uint32_t spare,size_t*out);
	int(*allocate)(void*arg,device*dev,size_t size,void**memory,uint64_t*physical);
	int(*initialize)(void*arg,uint64_t physical,uint32_t size,uint32_t spare);
	int(*release)(void*arg,device*dev,size_t size,void*memory,uint64_t physical);
}qcom_iommu_secure_ops;

extern int qcom_iommu_asid_from_reg(
	uint32_t offset,bool has_override,uint32_t override,uint32_t*asid
);
extern int qcom_iommu_context_asid(of_node*node,uint32_t*asid);
extern int qcom_iommu_context_resource(
	of_node*node,uint32_t*asid,uint64_t*base,uint64_t*size
);
extern int qcom_iommu_context_security(
	const char*compatible,bool*needs_secure_setup,bool*secured_context
);
extern int qcom_iommu_context_slot_add(qcom_iommu_hw*hw,qcom_iommu_ctx*ctx);
extern int qcom_iommu_validate_shared_irq(
	const qcom_iommu_hw*hw,unsigned irq,irq_type type
);
extern int qcom_iommu_prepare_clocks(
	qcom_iommu_hw*hw,device*dev,const qcom_iommu_clock_ops*ops,void*arg
);
extern void qcom_iommu_release_clocks(
	qcom_iommu_hw*hw,const qcom_iommu_clock_ops*ops,void*arg
);
extern int qcom_iommu_secure_table_setup(
	qcom_iommu_secure_table*table,device*dev,
	const qcom_iommu_secure_ops*ops,void*arg
);
extern int qcom_iommu_secure_table_teardown(
	qcom_iommu_secure_table*table,device*dev,
	const qcom_iommu_secure_ops*ops,void*arg
);
extern int qcom_iommu_secure_init(device*dev);
extern int qcom_iommu_secure_teardown(device*dev);
extern int qcom_iommu_publish_provider(qcom_iommu_hw*hw);
extern int qcom_iommu_context_registers(
	const arm_lpae_pgtable*table,unsigned asid,qcom_iommu_s1_regs*regs
);
extern int qcom_iommu_context_program(
	qcom_iommu_ctx*ctx,const arm_lpae_pgtable*table
);
extern int qcom_iommu_tlb_sync_context(qcom_iommu_ctx*ctx);
extern int qcom_iommu_complete_fault(qcom_iommu_ctx*ctx,uint32_t status,int result);
extern bool qcom_iommu_fault_irq(unsigned irq,void*arg);
extern const iommu_ops qcom_iommu_ops;

#endif
