/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_IOMMU_QCOM_IOMMU_H
#define KERNEL_DRIVERS_SOC_IOMMU_QCOM_IOMMU_H

#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/iommu.h>
#include<kernel/task/sync.h>

#define QCOM_IOMMU_MAX_ASID 256U
#define QCOM_IOMMU_CTX_STRIDE 0x1000U
#define QCOM_IOMMU_CTX_FSR 0x058U

typedef struct qcom_iommu_hw qcom_iommu_hw;
typedef struct qcom_iommu_ctx qcom_iommu_ctx;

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
	bool has_secure_context;
	bool secure_ready;
	bool contexts_ready;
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
extern int qcom_iommu_secure_init(device*dev);
extern int qcom_iommu_publish_provider(qcom_iommu_hw*hw);

#endif
