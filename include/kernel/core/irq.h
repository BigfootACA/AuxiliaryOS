/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux-style interrupt chip and firmware-domain interfaces.
 */

#ifndef _KERNEL_IRQ_H
#define _KERNEL_IRQ_H

#include<defines.h>
#include<stdbool.h>
#include<stdint.h>
#include<limits.h>
#include<kernel/task/cpumask.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct irq_chip irq_chip;
typedef struct irq_data irq_data;
typedef struct irq_domain irq_domain;
typedef struct irq_domain_ops irq_domain_ops;
typedef struct irq_fwspec irq_fwspec;

/*
 * Virtual IRQs are kernel-local identifiers. GIC SGIs, PPIs and SPIs retain
 * identity mappings, while LPIs and child controllers may use the remaining
 * descriptors. Keeping 16K descriptors covers the architected GICv3 LPI base
 * without forcing a large direct map for 24-bit GICv5 interrupt identifiers.
 */
#define IRQ_COUNT          16384U
#define IRQ_SPI_BASE       32U
#define IRQ_PPI_BASE       16U
#define IRQ_LPI_BASE       8192U
#define IRQ_SPURIOUS       1023U
#define IRQ_DOMAIN_BUCKETS 64U
#define IRQ_FWSPEC_CELLS   16U
#define IRQ_STAT_CPU_COUNT 64U

#define IRQ_DOMAIN_IDENTITY BIT(0)
#define IRQ_DOMAIN_MSI      BIT(1)
#define IRQ_DOMAIN_PRIMARY  BIT(2)
#define IRQ_DOMAIN_CASCADE  BIT(3)
/* ACPI domains have no firmware-node anchor and may share NULL/-1. */
#define IRQ_DOMAIN_UNANCHORED BIT(4)
#define IRQ_DATA_PER_CPU    BIT(0)
#define IRQ_DATA_MSI        BIT(1)
#define IRQ_DATA_HAS_CHILD  BIT(2)

#if defined(UINT64_MAX)
typedef enum irq_type{
	IRQ_TYPE_NONE         = 0,
	IRQ_TYPE_EDGE_RISING  = 1,
	IRQ_TYPE_EDGE_FALLING = 2,
	IRQ_TYPE_EDGE_BOTH    = 3,
	IRQ_TYPE_LEVEL_HIGH   = 4,
	IRQ_TYPE_LEVEL_LOW    = 8,
}irq_type;
#define HAVE_irq_type
#endif

typedef enum irqchip_irq_state{
	IRQCHIP_STATE_PENDING,
	IRQCHIP_STATE_ACTIVE,
	IRQCHIP_STATE_MASKED,
	IRQCHIP_STATE_LINE_LEVEL,
	/*
	 * Whether a line's source exists yet: a virtual line (an SMP2P entry)
	 * has none until its remote publishes it, and its level cannot be read
	 * before. Chips whose lines always exist do not answer (ENOTSUP).
	 */
	IRQCHIP_STATE_PUBLISHED,
}irqchip_irq_state;

#if defined(HAVE_bool)
typedef bool(*irq_handler)(unsigned irq,void*arg);
#define HAVE_irq_handler

struct irq_fwspec{
	void*fdt;
	int node;
	unsigned param_count;
	uint32_t param[IRQ_FWSPEC_CELLS];
};

struct irq_data{
	unsigned irq;
	uint64_t hwirq;
	irq_type type;
	irq_chip*chip;
	irq_domain*domain;
	irq_data*parent_data;
	void*chip_data;
	irq_data*revmap_next;
	uint64_t requested_affinity;
	unsigned flags;
	bool allocating;
	bool mapped;
};

struct irq_chip{
	const char*name;
	void*data;
	irq_domain*domain;
	/* Return an implementation token. irq_to_hwirq extracts the hardware id. */
	uint64_t(*ack)(irq_chip*chip);
	uint64_t(*irq_to_hwirq)(irq_chip*chip,uint64_t token);
	/* Clear a latched interrupt before running its handlers. */
	void(*ack_irq)(irq_data*data);
	void(*eoi)(irq_data*data,uint64_t token);
	void(*enable)(irq_data*data);
	void(*disable)(irq_data*data);
	int(*get_state)(irq_data*data,irqchip_irq_state which,bool*state);
	int(*set_state)(irq_data*data,irqchip_irq_state which,bool state);
	int (*set_enabled_checked)(irq_data *data, bool enabled);
	#if defined(HAVE_irq_type)
	int(*set_type)(irq_data*data,irq_type type);
	#endif
	#if defined(HAVE_uint64_t)
	int(*set_affinity)(irq_data*data,uint64_t cpu_mask);
	#endif
	int(*send_ipi)(irq_chip*chip,unsigned sgi,uint64_t cpu_mask);
	void(*init_cpu)(irq_chip*chip);
};
#define HAVE_irq_chip

struct irq_domain_ops{
	int(*translate)(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type);
	int(*get_affinity)(irq_domain*domain,const irq_fwspec*spec,cpumask_t*mask);
	int(*map)(irq_domain*domain,irq_data*data);
	void(*unmap)(irq_domain*domain,irq_data*data);
};

struct irq_domain{
	const char*name;
	void*fdt;
	int node;
	uint64_t hwirq_max;
	unsigned flags;
	unsigned map_count;
	unsigned parent_irq;
	bool registered;
	bool closing;
	const irq_domain_ops*ops;
	irq_chip*chip;
	void*host_data;
	irq_domain*parent;
	irq_domain*next;
	irq_data*revmap[IRQ_DOMAIN_BUCKETS];
};

extern irq_domain*irq_domain_create(
	const char*name,void*fdt,int node,uint64_t hwirq_max,
	irq_chip*chip,const irq_domain_ops*ops,void*host_data,
	irq_domain*parent,unsigned flags
);
/* Explicit dispatch retains the parent mapping without a parent_data route. */
extern irq_domain *irq_domain_create_cascade(
	const char *name, uint64_t hwirq_max, irq_chip *chip,
	const irq_domain_ops *ops, void *host_data, unsigned int parent_irq
);
/* Close mapping and action admission before provider quiescence. */
extern int irq_domain_close(irq_domain *domain);
extern int irq_domain_remove(irq_domain*domain);
extern irq_domain*irq_domain_find(void*fdt,int node);
extern unsigned irq_find_mapping(irq_domain*domain,uint64_t hwirq);
extern unsigned irq_find_mapping_hierarchy(irq_domain*root,uint64_t hwirq);
extern int irq_domain_create_mapping(
	irq_domain*domain,uint64_t hwirq,irq_type type,unsigned*irq
);
extern int irq_domain_create_mapping_owned(
	irq_domain*domain,uint64_t hwirq,irq_type type,unsigned*irq,bool*created
);
extern int irq_domain_create_mappings(
	irq_domain*domain,uint64_t first,uint64_t count
);
extern int irq_domain_dispose_mapping(unsigned irq);
/* Quiesce runs without IRQ locks; an error preserves the reserved mapping. */
extern int irq_domain_dispose_mapping_checked(
	unsigned int irq, int (*quiesce)(void *context), void *context
);
extern int irq_domain_dispose_mappings(irq_domain*domain);
extern int irq_domain_translate(
	irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
);
extern int irq_domain_resolve(const irq_fwspec*spec,unsigned*irq,irq_type*type);
extern int irq_domain_get_affinity(const irq_fwspec*spec,cpumask_t*mask);
extern bool irq_dispatch_domain(irq_domain*domain,uint64_t hwirq,uint64_t token);
extern int irq_set_primary_domain(irq_domain*domain);
extern irq_domain*irq_get_primary_domain(void);
extern irq_data*irq_get_data(unsigned irq);

/* Compatibility entry point for controller drivers without a domain. */
extern void irq_set_chip(irq_chip*chip);
extern bool irq_is_ready(void);
/* Before a CPU is started, from a context that may allocate; one caller at a time. */
extern void irq_prepare_cpu(unsigned index);
extern void irq_init_cpu(void);
extern int irq_send_ipi(unsigned sgi,uint64_t cpu_mask);

extern int irq_register(unsigned irq,irq_handler fn,void*arg,const char*name);
extern int irq_register_exclusive(unsigned irq,irq_handler fn,void*arg,const char*name);
extern int irq_unregister_handler(unsigned irq,irq_handler fn,void*arg);
extern int irq_unregister(unsigned irq);
extern void irq_enable(unsigned irq);
extern void irq_disable(unsigned irq);
/* Per-CPU hardware state refers to the calling CPU; callers must prevent
 * migration across a save/change/restore sequence. Software enable state
 * and interrupt-handler registration are unaffected. */
extern int irq_get_irqchip_state(unsigned irq,irqchip_irq_state which,bool*state);
extern int irq_set_irqchip_state(unsigned irq,irqchip_irq_state which,bool state);
extern int irq_set_enabled_checked(unsigned int irq, bool enabled);
#if defined(HAVE_irq_type)
extern int irq_set_type(unsigned irq,irq_type type);
#endif
#if defined(HAVE_uint64_t)
extern int irq_set_affinity(unsigned irq,uint64_t cpu_mask);
/* Routes shared interrupts to cpu_mask and applies that route to new IRQs. */
extern unsigned irq_route_all(uint64_t cpu_mask);
/* Restores requested affinities (or fallback_mask) and clears the route. */
extern unsigned irq_route_restore(uint64_t fallback_mask);
extern uint64_t irq_route_current(void);
extern void irq_route_new(unsigned irq);
#if defined(CONFIG_FULL_SELFTEST)
typedef void(*irq_domain_dispose_test_hook)(unsigned irq,void*context);
extern void irq_domain_set_dispose_test_hook(
	irq_domain_dispose_test_hook hook,void*context
);
#endif
#endif

extern void irq_dump(void);

typedef struct irq_stat {
	unsigned int irq;
	uint64_t hwirq;
	uint64_t count;
	bool enabled;
	const char *name;
	const char *chip;
	irq_type type;
	uint64_t cpu_count[IRQ_STAT_CPU_COUNT];
} irq_stat;

/* Iterate IRQs with handlers; start with *cursor=0. */
extern bool irq_stat_next(unsigned int *cursor, irq_stat *out);
#endif

#if defined(HAVE_uint64_t)
extern uint64_t irq_count(void);
extern void irq_account_local(void);
#endif

#if defined(HAVE_cpu_context)
extern void irq_handle(cpu_context*ctx);
#endif

#if defined(HAVE_uintn_t)
extern uintn_t irq_save(void);
extern void irq_restore(uintn_t flags);
extern bool irq_enabled(void);
#endif

#ifdef __cplusplus
}
#endif
#endif
