// SPDX-License-Identifier: GPL-2.0-only
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include "tc9563.h"

static const char *const supply_names[TC9563_SUPPLIES] = {
	"vddc-supply", "vdd18-supply", "vdd09-supply",
	"vddio1-supply", "vddio2-supply", "vddio18-supply",
};

static int word(fdt tree, int node, const char *name, uint32_t *out, bool required)
{
	const fdt32_t *value;
	int length;

	value = fdt_getprop(tree, node, name, &length);
	if (!value)
		return required ? EINVAL : 0;
	if (length != sizeof(*value))
		return EINVAL;
	*out = fdt32_to_cpu(*value);
	return 0;
}

static int available(fdt tree, int node, bool *out)
{
	const char *status;
	int length;

	status = fdt_getprop(tree, node, "status", &length);
	if (!status) {
		*out = true;
		return 0;
	}
	if (length <= 0 || status[length - 1] ||
	    memchr(status, 0, length - 1))
		return EINVAL;
	*out = !strcmp(status, "okay") || !strcmp(status, "ok");
	if (*out || !strcmp(status, "disabled") || !strcmp(status, "reserved") ||
	    !strcmp(status, "fail") || !strncmp(status, "fail-", 5))
		return 0;
	return EINVAL;
}

static int flag(fdt tree, int node, const char *name, bool *out)
{
	int length;
	const void *value = fdt_getprop(tree, node, name, &length);

	*out = value != NULL;
	return value && length ? EINVAL : 0;
}

static int devfn(fdt tree, int node, unsigned int *out)
{
	const fdt32_t *reg;
	uint32_t high, address_cells = 0, size_cells = 0;
	int length, parent, r;

	reg = fdt_getprop(tree, node, "reg", &length);
	if (!reg)
		return ENOENT;
	parent = of_parent_offset(tree, node);
	if (parent < 0)
		return EINVAL;
	r = word(tree, parent, "#address-cells", &address_cells, true);
	if (!r)
		r = word(tree, parent, "#size-cells", &size_cells, true);
	if (r)
		return r;
	if (!((address_cells == 3 && size_cells == 2) ||
	      (address_cells == 5 && size_cells == 0)))
		return EINVAL;
	if (length != 5 * sizeof(*reg))
		return EINVAL;
	high = fdt32_to_cpu(reg[0]);
	if (high & ~0x00ffff00U)
		return EINVAL;
	for (unsigned int i = 1; i < 5; i++)
		if (reg[i])
			return EINVAL;
	*out = (high >> 8) & 255;
	return 0;
}

static bool hardware_config(fdt tree, int node)
{
	static const char *const names[] = {
		"aspm-l0s-entry-delay-ns", "aspm-l1-entry-delay-ns", "n-fts",
		"toshiba,tx-amplitude-microvolt", "toshiba,no-dfe-support",
	};

	for (unsigned int i = 0; i < ARRAY_SIZE(names); i++)
		if (fdt_getprop(tree, node, names[i], NULL))
			return true;
	int property;

	fdt_for_each_property_offset(property, tree, node) {
		const struct fdt_property *prop = fdt_get_property_by_offset(tree, property, NULL);
		const char *name = prop ? fdt_string(tree, fdt32_to_cpu(prop->nameoff)) : NULL;

		if (name && !strncmp(name, "toshiba,", 8))
			return true;
	}
	return false;
}

static int child(fdt tree, int parent, unsigned int match, int *out)
{
	unsigned int value;
	int node, r;

	*out = -1;
	fdt_for_each_subnode(node, tree, parent) {
		r = devfn(tree, node, &value);
		if (r == ENOENT)
			continue;
		if (r)
			return r;
		if (value != match)
			continue;
		if (*out >= 0)
			return EEXIST;
		*out = node;
	}
	return *out >= 0 ? 0 : ENOENT;
}

static int config(fdt tree, int node, enum tc9563_port port, struct tc9563_cfg *cfg,
		  bool function)
{
	static const char *const names[] = {
		"aspm-l0s-entry-delay-ns", "aspm-l1-entry-delay-ns",
		"toshiba,tx-amplitude-microvolt",
	};
	uint32_t *values[] = {&cfg->l0s, &cfg->l1, &cfg->amp};
	const uint8_t *nfts;
	bool enabled;
	int length, r, property;

	fdt_for_each_property_offset(property, tree, node) {
		const struct fdt_property *prop = fdt_get_property_by_offset(tree, property, NULL);
		const char *name = prop ? fdt_string(tree, fdt32_to_cpu(prop->nameoff)) : NULL;

		if (!name)
			return EINVAL;
		if (port != TC9563_USP && !strcmp(name, "toshiba,axi-bus-frequency-half"))
			return EINVAL;
		if (!strncmp(name, "toshiba,", 8) &&
		    strcmp(name, "toshiba,tx-amplitude-microvolt") &&
		    strcmp(name, "toshiba,no-dfe-support") &&
		    strcmp(name, "toshiba,axi-bus-frequency-half"))
			return ENOTSUP;
	}

	r = available(tree, node, &enabled);
	if (r)
		return r;
	cfg->disabled = !function && !enabled;
	if (cfg->disabled && port != TC9563_DSP1 && port != TC9563_DSP2)
		return ENOTSUP;
	for (unsigned int i = 0; i < ARRAY_SIZE(names); i++) {
		if (!fdt_getprop(tree, node, names[i], NULL))
			continue;
		cfg->present |= 1U << i;
		r = word(tree, node, names[i], values[i], true);
		if (r)
			return r;
	}
	nfts = fdt_getprop(tree, node, "n-fts", &length);
	if (nfts) {
		if (length != sizeof(cfg->nfts) || (!nfts[0] && nfts[1]))
			return EINVAL;
		memcpy(cfg->nfts, nfts, sizeof(cfg->nfts));
		cfg->present |= TC9563_CFG_NFTS;
	}
	r = flag(tree, node, "toshiba,no-dfe-support", &cfg->no_dfe);
	if (r)
		return r;
	if (cfg->no_dfe)
		cfg->present |= TC9563_CFG_DFE;
	if (cfg->disabled && cfg->present)
		return EINVAL;
	if (cfg->amp && (cfg->amp < 400000 || port > TC9563_DSP2))
		return ERANGE;
	if (cfg->no_dfe && port > TC9563_DSP2)
		return ENOTSUP;
	if (port == TC9563_ETH && (cfg->amp || cfg->no_dfe || cfg->nfts[0]))
		return ENOTSUP;
	if (port == TC9563_ETH && (cfg->l0s / 256 > 31 || cfg->l1 / 256 > 1023))
		return ERANGE;
	return 0;
}

static int merge(struct tc9563_cfg *into, const struct tc9563_cfg *from)
{
	uint32_t common = into->present & from->present;

	if (((common & TC9563_CFG_L0S) && into->l0s != from->l0s) ||
	    ((common & TC9563_CFG_L1) && into->l1 != from->l1) ||
	    ((common & TC9563_CFG_AMP) && into->amp != from->amp) ||
	    ((common & TC9563_CFG_NFTS) && memcmp(into->nfts, from->nfts, 2)) ||
	    ((common & TC9563_CFG_DFE) && into->no_dfe != from->no_dfe))
		return EINVAL;
	if (from->present & TC9563_CFG_L0S)
		into->l0s = from->l0s;
	if (from->present & TC9563_CFG_L1)
		into->l1 = from->l1;
	if (from->present & TC9563_CFG_AMP)
		into->amp = from->amp;
	if (from->present & TC9563_CFG_NFTS)
		memcpy(into->nfts, from->nfts, 2);
	if (from->present & TC9563_CFG_DFE)
		into->no_dfe = from->no_dfe;
	into->present |= from->present;
	return 0;
}

static int topology(struct tc9563_plan *plan, int usp)
{
	unsigned int address;
	int node, r;

	plan->nodes[TC9563_USP] = usp;
	plan->port_mask = 1;
	r = devfn(plan->tree, usp, &address);
	if (r || address)
		return r ? r : EINVAL;
	r = config(plan->tree, usp, TC9563_USP, &plan->cfg[0], false);
	if (r)
		return r;
	fdt_for_each_subnode(node, plan->tree, usp) {
		r = devfn(plan->tree, node, &address);
		if (r == ENOENT && hardware_config(plan->tree, node))
			return EINVAL;
		if (r == ENOENT)
			continue;
		if (r)
			return r;
		unsigned int slot = address >> 3;

		if ((address & 7) || slot < 1 || slot > 3)
			return ENOTSUP;
		if (plan->port_mask & (1U << slot))
			return EEXIST;
		plan->port_mask |= 1U << slot;
		plan->nodes[slot] = node;
		r = config(plan->tree, node, slot, &plan->cfg[slot], false);
		if (r)
			return r;
		if (slot != TC9563_DSP3)
			continue;
		int function;

		fdt_for_each_subnode(function, plan->tree, node) {
			struct tc9563_cfg cfg = {0};
			bool enabled;

			r = devfn(plan->tree, function, &address);
			if (r == ENOENT && hardware_config(plan->tree, function))
				return EINVAL;
			if (r == ENOENT)
				continue;
			if (r)
				return r;
			if (address > 1)
				return ENOTSUP;
			if (plan->function_mask & (1U << address))
				return EEXIST;
			plan->function_mask |= 1U << address;
			r = available(plan->tree, function, &enabled);
			if (r)
				return r;
			if (enabled)
				plan->available_functions |= 1U << address;
			r = config(plan->tree, function, TC9563_ETH, &cfg, true);
			if (!r)
				r = merge(&plan->cfg[TC9563_ETH], &cfg);
			if (r)
				return r;
			if (!address || plan->nodes[TC9563_ETH] < 0)
				plan->nodes[TC9563_ETH] = function;
		}
	}
	return 0;
}

static int supplies(struct tc9563_plan *plan)
{
	uint32_t handle;
	unsigned int count = 0;
	int r;

	for (unsigned int i = 0; i < TC9563_SUPPLIES; i++) {
		if (!fdt_getprop(plan->tree, plan->control, supply_names[i], NULL))
			continue;
		r = word(plan->tree, plan->control, supply_names[i], &handle, true);
		if (r)
			return r;
		plan->supply_nodes[i] = of_node_offset_by_phandle(plan->tree, handle);
		if (!handle || plan->supply_nodes[i] < 0)
			return EINVAL;
		count++;
	}
	if (count != TC9563_SUPPLIES && (count || !plan->legacy))
		return ENOTSUP;
	plan->owns_supplies = count == TC9563_SUPPLIES;
	return 0;
}

int tc9563_parse(const of_node *target, struct tc9563_plan *plan)
{
	const fdt32_t *parent;
	uint32_t handle = 0, address = 0, rc = 0, value;
	bool enabled;
	int node, root, usp, length, r;

	if (!target || !plan || !of_node_get_fdt((of_node *)target))
		return EINVAL;
	memzero(plan, sizeof(*plan));
	for (unsigned int i = 0; i < TC9563_PORTS; i++)
		plan->nodes[i] = -1;
	for (unsigned int i = 0; i < TC9563_SUPPLIES; i++)
		plan->supply_nodes[i] = -1;
	plan->tree = of_node_get_fdt((of_node *)target);
	plan->target = target->node;
	plan->control = -1;
	if (fdt_check_header(plan->tree) || target->node < 0)
		return EINVAL;
	r = available(plan->tree, target->node, &enabled);
	if (r)
		return r;
	if (!enabled)
		return ENODEV;
	for (node = of_parent_offset(plan->tree, target->node); node >= 0;
	     node = of_parent_offset(plan->tree, node)) {
		r = available(plan->tree, node, &enabled);
		if (r)
			return r;
		if (!enabled)
			return ENODEV;
	}
	if (!fdt_node_check_compatible(plan->tree, target->node, "pci1179,0623")) {
		plan->control = target->node;
		parent = fdt_getprop(plan->tree, target->node, "i2c-parent", &length);
		if (!parent || length != 2 * sizeof(*parent))
			return EINVAL;
		handle = fdt32_to_cpu(parent[0]);
		address = fdt32_to_cpu(parent[1]);
		usp = target->node;
		plan->reset_node = target->node;
		plan->has_reset = fdt_getprop(plan->tree, target->node, "resx-gpios", NULL) != NULL;
	} else if (fdt_getprop(plan->tree, target->node, "pcie-i2c-phandle", NULL)) {
		plan->legacy = true;
		r = word(plan->tree, target->node, "pcie-i2c-phandle", &handle, true);
		if (!r)
			r = word(plan->tree, target->node, "cell-index", &plan->rc_index, true);
		if (r)
			return r;
		int adapter = of_node_offset_by_phandle(plan->tree, handle);

		if (adapter < 0)
			return EINVAL;
		fdt_for_each_subnode(node, plan->tree, adapter) {
			if (fdt_node_check_compatible(plan->tree, node, "qcom,pcie-i2c-ntn3"))
				continue;
			r = available(plan->tree, node, &enabled);
			if (r)
				return r;
			if (!enabled)
				continue;
			r = word(plan->tree, node, "rc-index", &rc, true);
			if (r)
				return r;
			if (rc != plan->rc_index)
				continue;
			if (plan->control >= 0)
				return EEXIST;
			plan->control = node;
		}
		if (plan->control < 0)
			return ENODEV;
		r = word(plan->tree, plan->control, "reg", &address, true);
		if (r)
			return r;
		static const char *const registers[] = {
			"gpio-config-reg", "ep-reset-reg", "ep-reset-gpio-mask",
		};
		static const uint32_t expected[] = {0x801208, 0x801210, 0xc};

		for (unsigned int i = 0; i < ARRAY_SIZE(registers); i++) {
			r = word(plan->tree, plan->control, registers[i], &value, true);
			if (r)
				return r;
			if (value != expected[i])
				return ENOTSUP;
		}
		static const char *const unsupported[] = {
			"reg_update", "switch_reg_update", "force-i2c-setting", "ep_reset_postlinkup",
		};

		for (unsigned int i = 0; i < ARRAY_SIZE(unsupported); i++)
			if (fdt_getprop(plan->tree, plan->control, unsupported[i], NULL))
				return ENOTSUP;
		r = child(plan->tree, target->node, 0, &root);
		if (!r)
			r = child(plan->tree, root, 0, &usp);
		if (r)
			return r == ENOENT ? EINVAL : r;
		plan->reset_node = target->node;
		plan->has_reset = fdt_getprop(plan->tree, target->node, "qcom,ep-gpio", NULL) != NULL;
		if (!plan->has_reset)
			return ENOTSUP;
	} else {
		return ENOENT;
	}
	plan->adapter = of_node_offset_by_phandle(plan->tree, handle);
	if (!handle || plan->adapter < 0 || address < 8 || address > 0x77)
		return EINVAL;
	r = available(plan->tree, plan->adapter, &enabled);
	if (r)
		return r;
	if (!enabled)
		return ENODEV;
	plan->address = address;
	if (plan->has_reset) {
		of_node reset = {.fdt = &plan->tree, .node = plan->reset_node};
		of_phandle_args args;
		const char *property = plan->legacy ? "qcom,ep-gpio" : "resx-gpios";

		r = of_count_phandle_with_args(&reset, property, "#gpio-cells");
		if (r != 1)
			return r < 0 ? -r : EINVAL;
		r = of_parse_phandle_with_args(&reset, property, "#gpio-cells", 0, &args);
		if (r)
			return r;
		plan->reset_provider = args.node.node;
		plan->reset_args_count = args.args_count;
		memcpy(plan->reset_args, args.args, args.args_count * sizeof(args.args[0]));
	}
	r = supplies(plan);
	if (!r)
		r = topology(plan, usp);
	if (!r)
		r = flag(plan->tree, usp, "toshiba,axi-bus-frequency-half", &plan->axi_half);
	if (r)
		return r;
	return 0;
}
