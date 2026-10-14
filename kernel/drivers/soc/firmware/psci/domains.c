// SPDX-License-Identifier: LGPL-3.0-or-later
/* Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn> */

#include "psci-firmware.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <kernel/power/power_domain.h>

#define PSCI_MAX_DOMAINS 4096U
/* Match the power-domain core's parent traversal limit. */
#define PSCI_MAX_DOMAIN_DEPTH 16U

struct psci_pc_domain {
	device owner;
	of_node node;
	power_domain domain;
	power_domain *slot;
	power_domain_provider provider;
	unsigned int parents[POWER_DOMAIN_MAX_PARENTS];
	unsigned int num_parents;
	unsigned int depth;
	bool ordered;
	bool removed;
};

struct psci_pc_domains {
	device *psci;
	struct psci_pc_domain *domains;
	unsigned int *order;
	unsigned int count;
};

static void psci_domains_pending(device *dev)
{
	struct psci_pc_domains *set = dev->data;
	unsigned int i;

	dev->remove_pending = true;
	for (i = 0; i < set->count; i++)
		set->domains[i].owner.remove_pending = true;
}

static void psci_domains_free(struct psci_pc_domains *set)
{
	free(set->order);
	free(set->domains);
	set->order = NULL;
	set->domains = NULL;
	set->count = 0;
}

static int psci_domain_index(struct psci_pc_domains *set, int node)
{
	unsigned int i;

	for (i = 0; i < set->count; i++)
		if (set->domains[i].node.node == node)
			return (int)i;
	return -1;
}

static int psci_domains_parse(struct psci_pc_domains *set)
{
	of_node *psci = &set->psci->of;
	fdt tree = of_node_get_fdt(psci);
	unsigned int count = 0, i = 0, next, j, k;
	int child, r;

	if (!tree)
		return ENODEV;
	for (child = fdt_first_subnode(tree, psci->node); child >= 0;
	     child = fdt_next_subnode(tree, child)) {
		if (fdt_is_enabled(tree, child) &&
		    fdt_getprop(tree, child, "#power-domain-cells", NULL))
			count++;
	}
	if (!count)
		return 0;
	if (count > PSCI_MAX_DOMAINS)
		return E2BIG;
	set->domains = zalloc(count * sizeof(*set->domains));
	set->order = zalloc(count * sizeof(*set->order));
	if (!set->domains || !set->order)
		return ENOMEM;
	set->count = count;
	for (child = fdt_first_subnode(tree, psci->node); child >= 0;
	     child = fdt_next_subnode(tree, child)) {
		struct psci_pc_domain *pd;
		uint32_t cells;

		if (!fdt_is_enabled(tree, child) ||
		    !fdt_getprop(tree, child, "#power-domain-cells", NULL))
			continue;
		pd = &set->domains[i++];
		pd->node = (of_node){ .fdt = psci->fdt, .node = child };
		if (of_count_u32(&pd->node, "#power-domain-cells") != 1 ||
		    of_read_u32(&pd->node, "#power-domain-cells", &cells) || cells)
			return EINVAL;
	}
	for (i = 0; i < count; i++) {
		struct psci_pc_domain *pd = &set->domains[i];
		int parents = of_count_phandle_with_args(&pd->node, "power-domains",
						    "#power-domain-cells");

		if (parents == -ENOENT)
			parents = 0;
		if (parents < 0)
			return -parents;
		if (parents > POWER_DOMAIN_MAX_PARENTS)
			return E2BIG;
		for (j = 0; j < (unsigned int)parents; j++) {
			of_phandle_args args;
			int parent;

			r = of_parse_phandle_with_args(&pd->node, "power-domains",
						      "#power-domain-cells", (int)j, &args);
			if (r)
				return r;
			parent = psci_domain_index(set, args.node.node);
			if (parent < 0 || args.args_count ||
			    of_node_get_fdt(&args.node) != tree)
				return EINVAL;
			if ((unsigned int)parent == i)
				return ELOOP;
			for (k = 0; k < j; k++)
				if (pd->parents[k] == (unsigned int)parent)
					return EEXIST;
			pd->parents[j] = (unsigned int)parent;
		}
		pd->num_parents = (unsigned int)parents;
	}
	for (next = 0; next < count;) {
		bool progress = false;

		for (i = 0; i < count; i++) {
			struct psci_pc_domain *pd = &set->domains[i];
			unsigned int depth = 0;

			if (pd->ordered)
				continue;
			for (j = 0; j < pd->num_parents; j++) {
				struct psci_pc_domain *parent = &set->domains[pd->parents[j]];

				if (!parent->ordered)
					break;
				depth = MAX(depth, parent->depth + 1U);
			}
			if (j != pd->num_parents)
				continue;
			if (depth >= PSCI_MAX_DOMAIN_DEPTH)
				return E2BIG;
			pd->ordered = true;
			pd->depth = depth;
			set->order[next++] = i;
			progress = true;
		}
		if (!progress)
			return ELOOP;
	}
	return 0;
}

static int psci_domains_publish(device *dev)
{
	struct psci_pc_domains *set = dev->data;
	unsigned int i, j;
	int r;

	for (i = 0; i < set->count; i++) {
		struct psci_pc_domain *pd = &set->domains[i];
		const char *name = fdt_get_name(of_node_get_fdt(&pd->node), pd->node.node, NULL);

		pd->owner.parent = dev;
		pd->owner.of = pd->node;
		pd->owner.status = DEVICE_PROBING;
		snprintf(pd->owner.id, sizeof(pd->owner.id), "psci-domain-%u", i);
		pd->domain = (power_domain){
			.name = name,
			.id = i,
			.powered = true,
			.flags = POWER_DOMAIN_ALWAYS_ON,
		};
		pd->slot = &pd->domain;
		pd->provider = (power_domain_provider){
			.dev = &pd->owner,
			.domains = &pd->slot,
			.num_domains = 1,
			.power_domain_cells = 0,
			.of_fdt = of_node_get_fdt(&pd->node),
			.of_node = pd->node.node,
			.of_node_valid = true,
		};
	}
	for (i = 0; i < set->count; i++) {
		struct psci_pc_domain *pd = &set->domains[i];

		for (j = 0; j < pd->num_parents; j++) {
			r = power_domain_add_parent(&pd->domain,
						    &set->domains[pd->parents[j]].domain);
			if (r)
				return r;
		}
	}
	for (i = 0; i < set->count; i++) {
		struct psci_pc_domain *pd = &set->domains[set->order[i]];

		r = power_domain_provider_register(&pd->provider);
		if (r)
			return r;
	}
	for (i = 0; i < set->count; i++)
		set->domains[i].owner.status = DEVICE_STARTED;
	return 0;
}

static int psci_domains_rollback(device *dev)
{
	struct psci_pc_domains *set = dev->data;
	unsigned int i;
	int r;

	for (i = set->count; i > 0; i--) {
		struct psci_pc_domain *pd = &set->domains[set->order[i - 1U]];

		if (!pd->provider.registered)
			continue;
		r = power_domain_provider_unregister(&pd->provider);
		if (r) {
			psci_domains_pending(dev);
			return r;
		}
	}
	psci_domains_free(set);
	return 0;
}

static int psci_domains_probe(device *dev)
{
	struct psci_pc_domains *set = dev->data;
	int r, cleanup;

	r = psci_domains_parse(set);
	if (!r)
		r = psci_domains_publish(dev);
	if (!r) {
		dev_info(dev, "registered %u PSCI PC power domains", set->count);
		return 0;
	}
	if (set->order && set->count && set->domains[set->order[0]].provider.registered) {
		cleanup = psci_domains_rollback(dev);
		if (cleanup)
			return cleanup;
	} else {
		psci_domains_free(set);
	}
	return r;
}

static int psci_domains_remove(device *dev)
{
	struct psci_pc_domains *set = dev->data;
	unsigned int i, j;
	int r, restore;

	for (i = 0; i < set->count; i++)
		set->domains[i].removed = false;
	for (i = set->count; i > 0; i--) {
		struct psci_pc_domain *pd = &set->domains[set->order[i - 1U]];

		if (!pd->provider.registered)
			continue;
		r = power_domain_provider_unregister(&pd->provider);
		if (r)
			goto rollback;
		pd->removed = true;
	}
	psci_domains_free(set);
	return 0;
rollback:
	psci_domains_pending(dev);
	for (j = 0; j < set->count; j++) {
		struct psci_pc_domain *pd = &set->domains[set->order[j]];

		if (!pd->removed)
			continue;
		restore = power_domain_provider_register(&pd->provider);
		if (restore) {
			psci_domains_pending(dev);
			return restore;
		}
		pd->removed = false;
	}
	return r;
}

static const driver psci_domains_driver = {
	.id = "psci-pc-domains",
	.name = "PSCI platform-coordinated power domains",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct psci_pc_domains),
	.probe = psci_domains_probe,
	.remove = psci_domains_remove,
};

int psci_domains_create(psci_ctx *ctx)
{
	struct psci_pc_domains *set;
	device *dev;
	fdt tree;
	int child, r;
	bool found = false;

	if (ctx->domain_device)
		return 0;
	tree = of_node_get_fdt(&ctx->dev->of);
	if (!tree)
		return 0;
	for (child = fdt_first_subnode(tree, ctx->dev->of.node); child >= 0;
	     child = fdt_next_subnode(tree, child))
		if (fdt_is_enabled(tree, child) &&
		    fdt_getprop(tree, child, "#power-domain-cells", NULL)) {
			found = true;
			break;
		}
	if (!found)
		return 0;
	dev = device_create_by_driver(&psci_domains_driver);
	if (!dev)
		return errno ? errno : ENOMEM;
	set = dev->data;
	set->psci = ctx->dev;
	snprintf(dev->id, sizeof(dev->id), "psci-pc-domains");
	r = device_register(ctx->dev, dev);
	if (r) {
		free(dev->data);
		free(dev);
		return r;
	}
	ctx->domain_device = dev;
	return 0;
}
