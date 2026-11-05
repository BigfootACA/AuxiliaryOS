/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef _KERNEL_DRIVERS_SOC_CPU_QCOM_SMP_H
#define _KERNEL_DRIVERS_SOC_CPU_QCOM_SMP_H

#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/of.h>

#define QCOM_SMP_ACC_CPU_PWR_CTL  0x04U
#define QCOM_SMP_ACC_PWR_GATE_CTL 0x14U

#define QCOM_SMP_PLL_CLAMP        BIT(8)
#define QCOM_SMP_CORE_PWRD_UP     BIT(7)
#define QCOM_SMP_COREPOR_RST      BIT(5)
#define QCOM_SMP_CORE_RST         BIT(4)
#define QCOM_SMP_L2DT_SLP         BIT(3)
#define QCOM_SMP_CORE_MEM_CLAMP   BIT(1)
#define QCOM_SMP_CLAMP            BIT(0)

#define QCOM_SMP_BHS_CNT_SHIFT    24U
#define QCOM_SMP_BHS_EN           BIT(0)

typedef struct qcom_smp_mmio_ops{
	void*context;
	void(*write)(void*context,uint32_t offset,uint32_t value);
	void(*delay)(void*context,unsigned microseconds);
	int(*wake)(void*context,uint64_t cpu_id);
}qcom_smp_mmio_ops;

typedef void(*qcom_smp_send_event_fn)(void);

extern int qcom_smp_resolve_acc(const of_node*node,uint64_t*base,uint64_t*size);
extern int qcom_smp_wake_cpu(uint64_t cpu_id,qcom_smp_send_event_fn send_event);
extern int qcom_smp_prepare_cold_boot(
	bool*ready,uint64_t entry,int(*set_addr)(uint64_t)
);
extern int qcom_cortex_a7_release(
	const qcom_smp_mmio_ops*ops,uint64_t cpu_id
);

#endif
