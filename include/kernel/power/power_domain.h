/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic device-tree power-domain framework.
 */

#ifndef _KERNEL_POWER_DOMAIN_H
#define _KERNEL_POWER_DOMAIN_H
#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct device device;
typedef struct power_domain power_domain;
typedef struct power_domain_ops power_domain_ops;
typedef struct power_domain_provider power_domain_provider;
typedef struct power_domain_handle power_domain_handle;
typedef struct device_sync_provider device_sync_provider;
typedef union of_node of_node;

#define POWER_DOMAIN_MAX_PARENTS 4U
#define POWER_DOMAIN_ALWAYS_ON BIT(0)
/* Cycling the domain off and on discards the state a previous system left in its devices. */
#define POWER_DOMAIN_CYCLE_DISCARDS_STATE BIT(1)
#define POWER_DOMAIN_PERFORMANCE_MAX UINT32_MAX

struct power_domain_ops{
	int(*power_on)(power_domain*domain);
	int(*power_off)(power_domain*domain);
	int(*set_performance_state)(power_domain*domain,uint32_t state);
	int (*validate_performance_state)(power_domain *domain, uint32_t state);
	/* Take a provider vote without cycling a firmware-enabled domain. */
	int(*adopt)(power_domain*domain);
	int(*sync_state)(power_domain*domain);
};

struct power_domain{
	const char*name;
	uint32_t id;
	const power_domain_ops*ops;
	power_domain_provider*provider;
	power_domain*parent;
	power_domain*additional_parents[POWER_DOMAIN_MAX_PARENTS-1U];
	unsigned num_additional_parents;
	void*private;
	unsigned use_count;
	uint32_t performance_state;
	bool powered;
	unsigned int flags;
	unsigned int parents_held;
	bool parents_pinned;
	bool boot_hold;
	bool state_synced;
	unsigned sync_index;
};

typedef power_domain*(*power_domain_xlate_fn)(
	power_domain_provider*provider,const uint32_t*args,unsigned count
);

struct power_domain_provider{
	device*dev;
	power_domain**domains;
	unsigned num_domains;
	unsigned power_domain_cells;
	power_domain_xlate_fn xlate;
	void*private;
	void*of_fdt;
	int of_node;
	power_domain_provider*next;
	bool registered;
	bool of_node_valid;
	device_sync_provider*sync;
};

struct power_domain_handle{
	power_domain*domain;
	device*consumer;
	unsigned enable_count;
	uint32_t performance_state;
	bool automatic;
	power_domain_handle*next;
};

extern int power_domain_provider_register(power_domain_provider*provider);
extern int power_domain_provider_unregister(power_domain_provider*provider);
extern int power_domain_add_parent(power_domain*domain,power_domain*parent);
extern power_domain*power_domain_simple_xlate(
	power_domain_provider*provider,const uint32_t*args,unsigned count
);
extern power_domain_handle*power_domain_get(device*consumer,const char*name);
extern power_domain_handle*power_domain_get_index(device*consumer,unsigned index);
extern power_domain_handle*power_domain_get_index_from_node(device*consumer,of_node*node,unsigned index);
extern power_domain_handle*power_domain_get_optional(device*consumer,const char*name);
extern void power_domain_put(power_domain_handle*handle);
extern int power_domain_power_on(power_domain_handle*handle);
extern int power_domain_power_off(power_domain_handle*handle);
extern int power_domain_set_performance_state(
	power_domain_handle*handle,uint32_t state
);
extern int power_domain_attach_all(device*consumer);
extern int power_domain_detach_all(device *consumer);
extern void power_domain_boot_handoff_complete(device *consumer);

#ifdef __cplusplus
}
#endif
#endif
