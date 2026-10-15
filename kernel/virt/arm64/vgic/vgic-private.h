/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef VIRT_ARM64_VGIC_PRIVATE_H
#define VIRT_ARM64_VGIC_PRIVATE_H

#include<arch/arm64/virt-gic.h>
#include<kernel/core/spinlock.h>
#include<errno.h>
#include<limits.h>

#define VGIC_NO_CPU UINT_MAX
#define VGIC_PRIVATE_IRQS 32U
#define VGIC_PRIORITY_MASK 0xf8U
#define VGIC_IIDR UINT32_C(0x4b00043b)
#define VGIC_CPU_IIDR_VALUE UINT32_C(0x0002043b)
#define VGIC_CPU_IIDR_KVM_VALUE UINT32_C(0x04b2043b)
#define VGIC_REDIST_SIZE UINT64_C(0x20000)
#define VGIC_SGI_FRAME 0x10000U
#define VGIC_CTLR_ARE (1U<<4)
#define VGIC_CTLR_DS (1U<<6)
#define VGIC_CPU_CTLR_RO ((4U<<8)|(1U<<15)|(1U<<18))

typedef enum vgic_register_offset{
	VGIC_CTLR=0x0000,
	VGIC_TYPER=0x0004,
	VGIC_IIDR_REG=0x0008,
	VGIC_STATUSR=0x0010,
	VGIC_WAKER=0x0014,
	VGIC_IGROUPR=0x0080,
	VGIC_ISENABLER=0x0100,
	VGIC_ICENABLER=0x0180,
	VGIC_ISPENDR=0x0200,
	VGIC_ICPENDR=0x0280,
	VGIC_ISACTIVER=0x0300,
	VGIC_ICACTIVER=0x0380,
	VGIC_IPRIORITYR=0x0400,
	VGIC_ITARGETSR=0x0800,
	VGIC_ICFGR=0x0c00,
	VGIC_SGIR=0x0f00,
	VGIC_CPENDSGIR=0x0f10,
	VGIC_SPENDSGIR=0x0f20,
	VGIC_PIDR2_V2=0x0fe8,
	VGIC_IROUTER=0x6000,
	VGIC_PIDR2=0xffe8,
}vgic_register_offset;

typedef enum vgic_cpu_offset{
	VGIC_CPU_CONTROL=0x000,
	VGIC_CPU_PRIORITY_MASK=0x004,
	VGIC_CPU_BINARY_POINT=0x008,
	VGIC_CPU_ACKNOWLEDGE=0x00c,
	VGIC_CPU_END_INTERRUPT=0x010,
	VGIC_CPU_RUNNING_PRIORITY=0x014,
	VGIC_CPU_HIGHEST_PENDING=0x018,
	VGIC_CPU_ALIAS_BINARY_POINT=0x01c,
	VGIC_CPU_ALIAS_ACKNOWLEDGE=0x020,
	VGIC_CPU_ALIAS_END_INTERRUPT=0x024,
	VGIC_CPU_ALIAS_HIGHEST_PENDING=0x028,
	VGIC_CPU_ACTIVE_PRIORITIES=0x0d0,
	VGIC_CPU_IIDR=0x0fc,
	VGIC_CPU_DEACTIVATE=0x1000,
}vgic_cpu_offset;

typedef struct vgic_irq{
	uint64_t route;
	unsigned target;
	unsigned active_cpu;
	uint8_t priority;
	uint8_t targets;
	uint8_t sources;
	uint8_t active_source;
	uint8_t active_priority;
	bool enabled;
	bool group1;
	bool edge;
	bool pending;
	bool line;
	bool active;
	bool active_group;
	bool dropped;
}vgic_irq;

typedef struct vgic_cpu{
	unsigned id;
	unsigned ordinal;
	uint64_t mpidr;
	vgic_irq local[VGIC_PRIVATE_IRQS];
	uint64_t candidates[ARM_VGIC_MAX_IRQS/64];
	uint32_t apr[2];
	uint8_t pmr;
	uint8_t bpr[2];
	uint32_t control;
	bool group_enabled[2];
	bool common_bpr;
	bool asleep;
	bool irq_output;
	bool fiq_output;
}vgic_cpu;

typedef struct vgic_region{
	uint64_t base;
	unsigned count;
	unsigned index;
	struct vgic_region*next;
}vgic_region;

struct arm_vgic{
	arm_vgic_kind kind;
	uint64_t limit;
	spinlock lock;
	arm_vgic_output output;
	void*owner;
	unsigned nr_irqs;
	bool nr_configured;
	bool initialized;
	bool iidr_ack;
	uint32_t control;
	unsigned cpu_count;
	vgic_cpu*cpus[ARM_VGIC_MAX_CPUS];
	vgic_cpu*order[ARM_VGIC_MAX_CPUS];
	vgic_irq shared[ARM_VGIC_MAX_IRQS-VGIC_PRIVATE_IRQS];
	uint64_t dist;
	uint64_t cpu_base;
	uint64_t redist;
	vgic_region*regions;
	unsigned region_count;
	int error;
};

extern vgic_irq*vgic_get_irq(arm_vgic*gic,vgic_cpu*cpu,unsigned intid);
extern bool vgic_pending(const vgic_irq*irq);
extern void vgic_queue(arm_vgic*gic,vgic_cpu*cpu,vgic_irq*irq,unsigned intid);
extern int vgic_sync(arm_vgic*gic);
extern unsigned vgic_pick(arm_vgic*gic,vgic_cpu*cpu,unsigned group);
extern uint32_t vgic_ack(arm_vgic*gic,vgic_cpu*cpu,unsigned group);
extern void vgic_eoi(arm_vgic*gic,vgic_cpu*cpu,uint32_t token,bool deactivate_only);
extern void vgic_sgi(arm_vgic*gic,vgic_cpu*source,uint64_t value,unsigned group,bool legacy);
extern uint8_t vgic_running_priority(const vgic_cpu*cpu);
extern uint8_t vgic_preemption(const vgic_cpu*cpu,uint8_t priority,unsigned group);
extern int vgic_reg_access(arm_vgic*gic,vgic_cpu*cpu,arm_vgic_space space,unsigned offset,unsigned width,uint64_t*value,bool write,bool user);
extern int vgic_cpu_access(arm_vgic*gic,vgic_cpu*cpu,unsigned offset,uint64_t*value,bool write,bool user);
extern int vgic_sys_access(arm_vgic*gic,vgic_cpu*cpu,uint16_t reg,uint64_t*value,bool write,bool user);
extern bool vgic_region_overlap_locked(arm_vgic*gic,uint64_t start,uint64_t size);
extern bool vgic_decode_region(arm_vgic*gic,uint64_t address,vgic_cpu**cpu,arm_vgic_space*space,unsigned*offset);

#endif
