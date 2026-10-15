/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ARCH_ARM64_VIRT_GIC_H
#define ARCH_ARM64_VIRT_GIC_H

#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>

#define ARM_VGIC_MAX_CPUS 512U
#define ARM_VGIC_MAX_IRQS 1024U
#define ARM_VGIC_SPURIOUS 1023U
#define ARM_VGIC_MPIDR_MASK UINT64_C(0xff00ffffff)
#define ARM_VGIC_SYSREG(_op0,_op1,_crn,_crm,_op2) \
	(((_op0)<<14)|((_op1)<<11)|((_crn)<<7)|((_crm)<<3)|(_op2))

typedef struct arm_vgic arm_vgic;

typedef enum arm_vgic_kind{
	ARM_VGIC_V2=2,
	ARM_VGIC_V3=3,
}arm_vgic_kind;

typedef enum arm_vgic_space{
	ARM_VGIC_DISTRIBUTOR,
	ARM_VGIC_REDISTRIBUTOR,
	ARM_VGIC_CPU_INTERFACE,
}arm_vgic_space;

typedef enum arm_vgic_region_kind{
	ARM_VGIC_DIST_REGION,
	ARM_VGIC_CPU_REGION,
	ARM_VGIC_REDIST_REGION,
	ARM_VGIC_REDIST_REGIONS,
}arm_vgic_region_kind;

/* Invoked under the controller's spinlock. Output callbacks are nonblocking
 * and must not call back into this controller. Clients retain its lifetime. */
typedef int(*arm_vgic_output)(void*owner,unsigned cpu,bool irq,bool fiq);

extern arm_vgic*arm_vgic_create(arm_vgic_kind kind,unsigned ipa_bits,arm_vgic_output output,void*owner);
extern void arm_vgic_destroy(arm_vgic*gic);
extern arm_vgic_kind arm_vgic_type(const arm_vgic*gic);
extern bool arm_vgic_initialized(arm_vgic*gic);
extern int arm_vgic_attach_cpu(arm_vgic*gic,unsigned id,uint64_t mpidr);
extern int arm_vgic_detach_cpu(arm_vgic*gic,unsigned id);
extern int arm_vgic_set_mpidr(arm_vgic*gic,unsigned id,uint64_t mpidr);
extern int arm_vgic_find_cpu(arm_vgic*gic,uint64_t mpidr,unsigned*id);
extern int arm_vgic_nr_irqs(arm_vgic*gic,unsigned*count,bool write);
extern int arm_vgic_region(arm_vgic*gic,arm_vgic_region_kind region,uint64_t*value,bool write);
extern bool arm_vgic_overlaps(arm_vgic*gic,uint64_t start,uint64_t size);
extern int arm_vgic_initialize(arm_vgic*gic);
extern int arm_vgic_set_level(arm_vgic*gic,unsigned cpu,unsigned intid,bool asserted);
extern int arm_vgic_line_info(arm_vgic*gic,unsigned cpu,unsigned intid,uint32_t*value,bool write);
extern int arm_vgic_mmio(arm_vgic*gic,unsigned cpu,uint64_t address,unsigned width,uint64_t*value,bool write);
extern int arm_vgic_register(arm_vgic*gic,unsigned cpu,arm_vgic_space space,unsigned offset,uint32_t*value,bool write);
extern bool arm_vgic_has_sysreg(uint16_t reg,bool user);
extern int arm_vgic_sysreg(arm_vgic*gic,unsigned cpu,uint16_t reg,uint64_t*value,bool write,bool user);

#endif
