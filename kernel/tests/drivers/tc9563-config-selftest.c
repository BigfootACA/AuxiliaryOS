// SPDX-License-Identifier: GPL-2.0-only
#define TAG "tc9563-config-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/pci/pwrctrl/tc9563.h"

static unsigned int tc9563_checks, tc9563_failed;

static bool check(bool result, const char *message)
{
	tc9563_checks++;
	if (!result) {
		tc9563_failed++;
		log_error("TC9563 config self-test: %s", message);
	}
	return result;
}

static int set_reg(fdt tree, int node, unsigned int devfn, unsigned int bus)
{
	fdt32_t reg[] = {cpu_to_fdt32(bus << 16 | devfn << 8), 0, 0, 0, 0};

	return fdt_setprop(tree, node, "reg", reg, sizeof(reg));
}

static int bridge(fdt tree, int parent, const char *name, unsigned int devfn,
		  unsigned int bus, bool legacy)
{
	int node = fdt_add_subnode(tree, parent, name);

	if (node < 0 || set_reg(tree, node, devfn, bus) ||
	    fdt_setprop_u32(tree, node, "#address-cells", legacy ? 5 : 3) ||
	    fdt_setprop_u32(tree, node, "#size-cells", legacy ? 0 : 2))
		return -1;
	return node;
}

static int make_tree(fdt tree, size_t size, bool legacy, bool reordered)
{
	const char *const names[] = {
		"vddc-supply", "vdd18-supply", "vdd09-supply",
		"vddio1-supply", "vddio2-supply", "vddio18-supply",
	};
	fdt32_t reset[] = {cpu_to_fdt32(1), cpu_to_fdt32(28), cpu_to_fdt32(legacy ? 0 : 1)};
	fdt32_t remote[] = {cpu_to_fdt32(4), cpu_to_fdt32(0x77)};
	int node, host, root, usp;

	if (fdt_create_empty_tree(tree, size))
		return EIO;
	node = fdt_add_subnode(tree, 0, "gpio");
	if (node < 0 || fdt_setprop_u32(tree, node, "phandle", 1) ||
	    fdt_setprop_u32(tree, node, "#gpio-cells", 2))
		return EIO;
	for (unsigned int i = 0; i < 2; i++) {
		node = fdt_add_subnode(tree, 0, i ? "rail-b" : "rail-a");
		if (node < 0 || fdt_setprop_u32(tree, node, "phandle", 2 + i))
			return EIO;
	}
	node = fdt_add_subnode(tree, 0, "i2c");
	if (node < 0 || fdt_setprop_u32(tree, node, "phandle", 4))
		return EIO;
	if (legacy) {
		node = fdt_add_subnode(tree, node, "control@77");
		if (node < 0 || fdt_setprop_string(tree, node, "compatible", "qcom,pcie-i2c-ntn3") ||
		    fdt_setprop_u32(tree, node, "reg", 0x77) ||
		    fdt_setprop_u32(tree, node, "rc-index", 7) ||
		    fdt_setprop_u32(tree, node, "gpio-config-reg", 0x801208) ||
		    fdt_setprop_u32(tree, node, "ep-reset-reg", 0x801210) ||
		    fdt_setprop_u32(tree, node, "ep-reset-gpio-mask", 0xc))
			return EIO;
	}
	host = fdt_add_subnode(tree, 0, "host");
	if (host < 0 || fdt_setprop_u32(tree, host, "#address-cells", 3) ||
	    fdt_setprop_u32(tree, host, "#size-cells", 2))
		return EIO;
	if (legacy && (fdt_setprop_u32(tree, host, "cell-index", 7) ||
	    fdt_setprop_u32(tree, host, "linux,pci-domain", 42) ||
	    fdt_setprop_u32(tree, host, "pcie-i2c-phandle", 4) ||
	    fdt_setprop(tree, host, "qcom,ep-gpio", reset, sizeof(reset))))
		return EIO;
	root = bridge(tree, host, "root", 0, 0, legacy);
	usp = bridge(tree, root, "switch", 0, 1, legacy);
	if (root < 0 || usp < 0)
		return EIO;
	if (!legacy) {
		if (fdt_setprop_string(tree, usp, "compatible", "pci1179,0623") ||
		    fdt_setprop(tree, usp, "i2c-parent", remote, sizeof(remote)) ||
		    fdt_setprop(tree, usp, "resx-gpios", reset, sizeof(reset)))
			return EIO;
		for (unsigned int i = 0; i < TC9563_SUPPLIES; i++)
			if (fdt_setprop_u32(tree, usp, names[i], i == 0 || i == 2 ? 2 : 3))
				return EIO;
	}
	for (unsigned int i = 0; i < 3; i++) {
		const unsigned int order[] = {3, 1, 2};
		unsigned int slot = reordered ? order[i] : i + 1;
		const char *name = slot == 1 ? "port-a" : slot == 2 ? "port-b" : "port-c";

		node = bridge(tree, usp, name, slot << 3, 2, legacy);
		if (node < 0)
			return EIO;
		if (slot == 3) {
			int function = fdt_add_subnode(tree, node, "function-zero");

			if (function < 0 || set_reg(tree, function, 0, 5))
				return EIO;
			function = fdt_add_subnode(tree, node, "function-one");
			if (function < 0 || set_reg(tree, function, 1, 5) ||
			    fdt_setprop_string(tree, function, "status", "disabled"))
				return EIO;
		}
	}
	return 0;
}

static int parse(fdt tree, bool legacy, struct tc9563_plan *plan)
{
	of_node node = {.fdt = &tree,
		.node = of_path_offset(tree, legacy ? "/host" : "/host/root/switch")};

	return tc9563_parse(&node, plan);
}

int tc9563_config_selftest(void)
{
	void *tree = zalloc(8192);
	struct {struct tc9563_plan plan; uint64_t guard; } output;
	struct tc9563_plan *plan = &output.plan;
	uint8_t bytes[7];
	const uint8_t expected[] = {0x80, 0x12, 0x10, 0x78, 0x56, 0x34, 0x12};
	int node, other;

	tc9563_checks = tc9563_failed = 0;
	if (!tree)
		return ENOMEM;
	for (unsigned int legacy = 0; legacy < 2; legacy++) {
		for (unsigned int reordered = 0; reordered < 2; reordered++) {
			if (!check(!make_tree(tree, 8192, legacy, reordered), "build private configuration"))
				goto out;
			output.guard = 0x12345678abcdefULL;
			check(!parse(tree, legacy, plan) && plan->legacy == !!legacy &&
			      plan->owns_supplies == !legacy && plan->address == 0x77 &&
			      plan->port_mask == 15 && plan->function_mask == 3 &&
			      plan->available_functions == 1 && output.guard == 0x12345678abcdefULL,
			      "reg slots and shared fn0/fn1 remain bounded under reordered children");
			check(!plan->cfg[TC9563_DSP3].disabled && !plan->cfg[TC9563_ETH].disabled,
			      "disabled function one does not disable a shared physical port");
			check(plan->reset_args_count == 2 && plan->reset_args[0] == 28 &&
			      plan->reset_args[1] == (legacy ? 0 : 1), "reset binding polarity stays explicit");
			if (legacy)
				check(plan->rc_index == 7, "legacy host index is independent of domain 42");
			else
				check(plan->supply_nodes[0] == plan->supply_nodes[2] &&
				      plan->supply_nodes[1] == plan->supply_nodes[3] &&
				      plan->supply_nodes[1] == plan->supply_nodes[4] &&
				      plan->supply_nodes[1] == plan->supply_nodes[5],
				      "six handles preserve the two shared supply identities");
		}
	}
	if (!check(!make_tree(tree, 8192, false, false), "rebuild mainline parser input"))
		goto out;
	node = of_path_offset(tree, "/host/root/switch/port-c/function-zero");
	check(!fdt_setprop_u32(tree, node, "aspm-l0s-entry-delay-ns", 512), "set shared tuning");
	node = of_path_offset(tree, "/host/root/switch/port-c/function-one");
	check(!fdt_setprop_u32(tree, node, "aspm-l0s-entry-delay-ns", 1024) &&
	      parse(tree, false, plan) == EINVAL, "conflicting shared function parameters are rejected");
	check(!fdt_setprop_u32(tree, node, "aspm-l0s-entry-delay-ns", 512) &&
	      !parse(tree, false, plan) && plan->cfg[TC9563_ETH].l0s == 512,
	      "equal shared function parameters merge into one hardware domain");
	if (!check(!make_tree(tree, 8192, false, false), "rebuild mainline parser input"))
		goto out;
	node = of_path_offset(tree, "/host/root/switch");
	other = bridge(tree, node, "unknown-port", 4 << 3, 2, false);
	check(other >= 0 && parse(tree, false, plan) == ENOTSUP, "unknown physical slot is unsupported");
	if (!check(!make_tree(tree, 8192, false, false), "rebuild mainline parser input"))
		goto out;
	node = of_path_offset(tree, "/host/root/switch");
	other = bridge(tree, node, "duplicate-port", 1 << 3, 99, false);
	check(other >= 0 && parse(tree, false, plan) == EEXIST,
	      "duplicate devfn stays duplicate despite encoded bus differences");
	if (!check(!make_tree(tree, 8192, false, false), "rebuild mainline parser input"))
		goto out;
	node = of_path_offset(tree, "/host/root/switch/port-a");
	check(!fdt_setprop_string(tree, node, "status", "disabled") &&
	      !parse(tree, false, plan) && plan->cfg[TC9563_DSP1].disabled,
	      "only an explicit supported physical port disable is recorded");
	node = of_path_offset(tree, "/host/root/switch/port-b");
	check(!fdt_del_node(tree, node) && !parse(tree, false, plan) &&
	      !(plan->port_mask & (1U << TC9563_DSP2)) && !plan->cfg[TC9563_DSP2].disabled,
	      "missing physical ports are not automatically shut down");
	if (!check(!make_tree(tree, 8192, false, false), "rebuild mainline parser input"))
		goto out;
	node = of_path_offset(tree, "/host/root/switch/port-c");
	check(!fdt_setprop_string(tree, node, "status", "disabled") &&
	      parse(tree, false, plan) == ENOTSUP, "unsupported shared-port shutdown is rejected");
	if (!check(!make_tree(tree, 8192, false, false), "rebuild mainline parser input"))
		goto out;
	node = of_path_offset(tree, "/host/root/switch");
	check(!fdt_delprop(tree, node, "resx-gpios") && !parse(tree, false, plan) &&
	      !plan->has_reset, "mainline RESX is optional without changing the binding");
	check(!fdt_delprop(tree, node, "vddc-supply") &&
	      parse(tree, false, plan) == ENOTSUP, "mainline missing supply is not an empty successful profile");
	if (!check(!make_tree(tree, 8192, true, false), "rebuild legacy parser input"))
		goto out;
	node = of_path_offset(tree, "/host");
	check(!fdt_setprop_u32(tree, node, "cell-index", 42) &&
	      parse(tree, true, plan) == ENODEV, "domain equality cannot replace the real host index");
	if (!check(!make_tree(tree, 8192, true, false), "rebuild legacy parser input"))
		goto out;
	node = of_path_offset(tree, "/i2c/control@77");
	check(!fdt_setprop_u32(tree, node, "ep-reset-gpio-mask", 3) &&
	      parse(tree, true, plan) == ENOTSUP, "unreviewed legacy register profile is rejected");
	if (!check(!make_tree(tree, 8192, true, false), "rebuild legacy parser input"))
		goto out;
	node = of_path_offset(tree, "/i2c/control@77");
	check(!fdt_setprop_u32(tree, node, "vddc-supply", 2) &&
	      parse(tree, true, plan) == ENOTSUP, "partial legacy supplies are not guessed");
	tc9563_encode_write(bytes, 0x801210, 0x12345678);
	check(!memcmp(bytes, expected, sizeof(expected)), "write codec is exact BE24 address plus LE32 value");
out:
	free(tree);
	log_info("TC9563 configuration self-test: %u checks, %u failures", tc9563_checks, tc9563_failed);
	return tc9563_failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(tc9563_config, "tc9563-config", "TC9563 topology and control codec",
			 tc9563_config_selftest, SELFTEST_DEFAULT);
