// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include "qcom-wcn.h"

static bool enabled(fdt tree, int node)
{
	for (; node >= 0; node = fdt_parent_offset(tree, node))
		if (!fdt_is_enabled(tree, node))
			return false;
	return true;
}

static bool compatible(fdt tree, int node, const char *name)
{
	return !fdt_node_check_compatible(tree, node, name);
}

static bool wlan(fdt tree, int node)
{
	return compatible(tree, node, "pci17cb,1107") ||
		compatible(tree, node, "pci17cb,110e");
}

/* Vendor WLAN nodes that are their own power sequencer, found by qcom,wlan-rc-num. */
static bool legacy(fdt tree, int node)
{
	return compatible(tree, node, "qcom,cnss-peach") ||
		compatible(tree, node, "qcom,cnss-kiwi");
}

static int read_index(fdt tree, int node, const char *name, uint32_t *index)
{
	int length;
	const fdt32_t *value = fdt_getprop(tree, node, name, &length);

	if (!value || length != sizeof(*value))
		return EINVAL;
	*index = fdt32_to_cpu(*value);
	return 0;
}

static int mainline_pmu(fdt tree, int node)
{
	const fdt32_t *supply;
	int length, pmu;

	supply = fdt_getprop(tree, node, "vddaon-supply", &length);
	if (!supply)
		return length == -FDT_ERR_NOTFOUND ? -ENOENT : -EINVAL;
	if (length != sizeof(*supply))
		return -EINVAL;
	pmu = fdt_node_offset_by_phandle(tree, fdt32_to_cpu(*supply));
	if (pmu < 0)
		return -EINVAL;
	pmu = fdt_parent_offset(tree, pmu);
	if (pmu >= 0)
		pmu = fdt_parent_offset(tree, pmu);
	if (pmu < 0 || (!compatible(tree, pmu, "qcom,wcn7850-pmu") &&
			!compatible(tree, pmu, "qcom,wcn7860-pmu")))
		return -ENOENT;
	return pmu;
}

int qcom_wcn_pmu_for_target(const of_node *target, of_node *pmu)
{
	of_node source = target ? *target : (of_node) {0};
	fdt tree = of_node_get_fdt(&source);
	uint32_t index, root;
	int found = -1, r;

	if (!tree || !pmu || source.node < 0 || fdt_check_header(tree))
		return EINVAL;
	if (!enabled(tree, source.node))
		return ENOENT;
	if (wlan(tree, source.node)) {
		found = mainline_pmu(tree, source.node);
		if (found < 0)
			return -found;
		if (!enabled(tree, found))
			return ENODEV;
	} else if (compatible(tree, source.node, "qcom,pci-msm")) {
		r = read_index(tree, source.node, "cell-index", &index);
		if (r)
			return r;
		for (int node = fdt_next_node(tree, -1, NULL); node >= 0;
		     node = fdt_next_node(tree, node, NULL)) {
			if (!legacy(tree, node) || !enabled(tree, node))
				continue;
			r = read_index(tree, node, "qcom,wlan-rc-num", &root);
			if (r)
				return r;
			if (root != index)
				continue;
			if (found >= 0)
				return EEXIST;
			found = node;
		}
	}
	if (found < 0)
		return ENOENT;
	*pmu = (of_node) {.fdt = source.fdt, .node = found};
	return 0;
}

int qcom_wcn_pmu_target(const of_node *pmu, of_node *target)
{
	of_node source = pmu ? *pmu : (of_node) {0};
	fdt tree = of_node_get_fdt(&source);
	uint32_t index;
	int found = -1, r;

	if (!tree || !target || source.node < 0 || fdt_check_header(tree))
		return EINVAL;
	if (!enabled(tree, source.node))
		return ENODEV;
	if (legacy(tree, source.node)) {
		uint32_t root;

		r = read_index(tree, source.node, "qcom,wlan-rc-num", &root);
		if (r)
			return r;
		for (int node = fdt_next_node(tree, -1, NULL); node >= 0;
		     node = fdt_next_node(tree, node, NULL)) {
			if (!compatible(tree, node, "qcom,pci-msm") || !enabled(tree, node))
				continue;
			r = read_index(tree, node, "cell-index", &index);
			if (r)
				return r;
			if (index != root)
				continue;
			if (found >= 0)
				return EEXIST;
			found = node;
		}
	} else if (compatible(tree, source.node, "qcom,wcn7850-pmu") ||
		   compatible(tree, source.node, "qcom,wcn7860-pmu")) {
		for (int node = fdt_next_node(tree, -1, NULL); node >= 0;
		     node = fdt_next_node(tree, node, NULL)) {
			if (!wlan(tree, node) || !enabled(tree, node) ||
			    mainline_pmu(tree, node) != source.node)
				continue;
			if (found >= 0)
				return EEXIST;
			found = node;
		}
	} else {
		return ENOENT;
	}
	if (found < 0)
		return ENOENT;
	*target = (of_node) {.fdt = source.fdt, .node = found};
	return 0;
}
