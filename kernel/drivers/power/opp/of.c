// SPDX-License-Identifier: LGPL-3.0-or-later
#include <defines.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include "opp-private.h"

static int properties(fdt tree, int node, const char *const *allowed,
		      size_t count)
{
	int offset;

	fdt_for_each_property_offset(offset, tree, node) {
		const char *name;
		size_t i;

		if (!fdt_getprop_by_offset(tree, offset, &name, NULL))
			return EINVAL;
		for (i = 0; i < count; i++)
			if (!strcmp(name, allowed[i]))
				break;
		if (i == count)
			return ENOTSUP;
	}
	return offset == -FDT_ERR_NOTFOUND ? 0 : EINVAL;
}

static int table_validate(fdt tree, int node)
{
	static const char *const allowed[] = {
		"compatible", "phandle", "linux,phandle", "status",
	};

	if (!fdt_is_enabled(tree, node))
		return ENODEV;
	if (fdt_stringlist_count(tree, node, "compatible") != 1 ||
	    fdt_node_check_compatible(tree, node, "operating-points-v2"))
		return ENOTSUP;
	return properties(tree, node, allowed, ARRAY_SIZE(allowed));
}

static int required_level(device *dev, of_node *node, unsigned int index,
			  uint32_t *level, int *required_table)
{
	static const char *const allowed[] = {
		"opp-level", "phandle", "linux,phandle", "status",
	};
	of_phandle_args required, domain, table;
	fdt tree = of_node_get_fdt(node);
	const fdt32_t *value;
	int length, parent, r;

	r = of_parse_phandle_with_fixed_args(node, "required-opps", 0,
					   (int)index, &required);
	if (r)
		return r;
	parent = of_parent_offset(tree, required.node.node);
	if (parent < 0 || !fdt_is_enabled(tree, required.node.node))
		return EINVAL;
	r = table_validate(tree, parent);
	if (r)
		return r;
	r = properties(tree, required.node.node, allowed, ARRAY_SIZE(allowed));
	if (r)
		return r;
	r = fdt_first_subnode(tree, required.node.node);
	if (r != -FDT_ERR_NOTFOUND)
		return r >= 0 ? ENOTSUP : EINVAL;
	value = fdt_getprop(tree, required.node.node, "opp-level", &length);
	if (!value || length != sizeof(*value) || !fdt32_to_cpu(*value))
		return EINVAL;
	*level = fdt32_to_cpu(*value);
	r = of_parse_phandle_with_args(&dev->of, "power-domains",
				       "#power-domain-cells", (int)index, &domain);
	if (r)
		return r;
	if (!of_is_enabled(&domain.node))
		return ENODEV;
	if (of_count_u32(&domain.node, "operating-points-v2") != 1)
		return ENOTSUP;
	r = of_parse_phandle_with_fixed_args(&domain.node, "operating-points-v2",
					   0, 0, &table);
	if (r)
		return r;
	if (table.node.node != parent)
		return EINVAL;
	*required_table = parent;
	return 0;
}

/* Per-path interconnect votes: the consumer owns the paths and the votes. */
static int entry_bandwidth(fdt tree, int node, const char *name, int *paths)
{
	const fdt32_t *value;
	int length;

	*paths = 0;
	value = fdt_getprop(tree, node, name, &length);
	if (!value)
		return length == -FDT_ERR_NOTFOUND ? 0 : EINVAL;
	if (length <= 0 || length % sizeof(*value))
		return EINVAL;
	*paths = length / sizeof(*value);
	return 0;
}

static int parse_entry(device *dev, struct device_opp *opp, int node,
		       struct device_opp_entry *entry, bool first,
		       int *required_tables)
{
	static const char *const allowed[] = {
		"opp-hz", "required-opps", "clock-latency-ns",
		"opp-peak-kBps", "opp-avg-kBps",
		"phandle", "linux,phandle", "status",
	};
	fdt tree = of_node_get_fdt(&dev->of);
	of_node from = { .fdt = dev->of.fdt, .node = node };
	const fdt64_t *hz;
	const void *value;
	int length, peak_paths, avg_paths, r;
	unsigned int domains;

	r = properties(tree, node, allowed, ARRAY_SIZE(allowed));
	if (r)
		return r;
	r = fdt_first_subnode(tree, node);
	if (r != -FDT_ERR_NOTFOUND)
		return r >= 0 ? ENOTSUP : EINVAL;
	hz = fdt_getprop(tree, node, "opp-hz", &length);
	if (!hz || length != sizeof(*hz))
		return EINVAL;
	entry->rate = fdt64_ld(hz);
	if (!entry->rate || entry->rate > INT64_MAX)
		return ERANGE;
	value = fdt_getprop(tree, node, "clock-latency-ns", &length);
	if ((value && length != sizeof(fdt32_t)) ||
	    (!value && length != -FDT_ERR_NOTFOUND))
		return EINVAL;
	value = fdt_getprop(tree, node, "required-opps", &length);
	if (!value && length != -FDT_ERR_NOTFOUND)
		return EINVAL;
	if (value && (length <= 0 || length % sizeof(fdt32_t)))
		return EINVAL;
	r = entry_bandwidth(tree, node, "opp-peak-kBps", &peak_paths);
	if (r)
		return r;
	r = entry_bandwidth(tree, node, "opp-avg-kBps", &avg_paths);
	if (r)
		return r;
	if (peak_paths && avg_paths && peak_paths != avg_paths)
		return EINVAL;
	domains = value ? (unsigned int)length / sizeof(fdt32_t) : 0;
	if (domains > DEVICE_OPP_MAX_DOMAINS)
		return E2BIG;
	if (first)
		opp->domains = domains;
	else if (opp->domains != domains)
		return EINVAL;
	for (unsigned int i = 0; i < domains; i++) {
		int table;

		r = required_level(dev, &from, i, &entry->level[i], &table);
		if (r)
			return r;
		if (first)
			required_tables[i] = table;
		else if (required_tables[i] != table)
			return EINVAL;
		for (unsigned int j = 0; j < i; j++)
			if (required_tables[j] == table)
				return EINVAL;
	}
	return 0;
}

int device_opp_parse(device *dev, struct device_opp *opp)
{
	of_phandle_args table;
	fdt tree = of_node_get_fdt(&dev->of);
	int required_tables[DEVICE_OPP_MAX_DOMAINS];
	int node, r;
	size_t count = 0;

	if (!tree)
		return ENODEV;
	r = of_count_u32(&dev->of, "operating-points-v2");
	if (r == -FDT_ERR_NOTFOUND)
		return ENOENT;
	if (r != 1)
		return EINVAL;
	r = of_parse_phandle_with_fixed_args(&dev->of, "operating-points-v2",
					   0, 0, &table);
	if (r)
		return r;
	r = table_validate(tree, table.node.node);
	if (r)
		return r;
	fdt_for_each_subnode(node, tree, table.node.node) {
		if (!fdt_is_enabled(tree, node))
			continue;
		if (++count > DEVICE_OPP_MAX_ENTRIES)
			return E2BIG;
	}
	if (node != -FDT_ERR_NOTFOUND)
		return EINVAL;
	if (!count)
		return ENODEV;
	opp->entries = zalloc(count * sizeof(*opp->entries));
	if (!opp->entries)
		return ENOMEM;
	fdt_for_each_subnode(node, tree, table.node.node) {
		if (!fdt_is_enabled(tree, node))
			continue;
		r = parse_entry(dev, opp, node, &opp->entries[opp->count],
				!opp->count, required_tables);
		if (r)
			return r;
		opp->count++;
	}
	if (opp->domains) {
		r = of_count_phandle_with_args(&dev->of, "power-domains",
					      "#power-domain-cells");
		if (r < 0)
			return -r;
		if ((unsigned int)r != opp->domains)
			return EINVAL;
	}
	for (size_t i = 1; i < opp->count; i++) {
		struct device_opp_entry value = opp->entries[i];
		size_t j = i;

		while (j && opp->entries[j - 1].rate > value.rate) {
			opp->entries[j] = opp->entries[j - 1];
			j--;
		}
		opp->entries[j] = value;
	}
	for (size_t i = 1; i < opp->count; i++) {
		if (opp->entries[i - 1].rate == opp->entries[i].rate)
			return EEXIST;
		for (unsigned int j = 0; j < opp->domains; j++)
			if (opp->entries[i - 1].level[j] > opp->entries[i].level[j])
				return ENOTSUP;
	}
	return 0;
}
