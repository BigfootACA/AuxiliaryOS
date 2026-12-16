// SPDX-License-Identifier: LGPL-3.0-or-later
/* A high-speed-only MSM DWC3 wrapper clocks PIPE from UTMI without the explicit property. */
#define TAG "dwc3-qcom-utmi-test"
#include "../../drivers/usb/dwc3/dwc3-qcom.h"
#include <defines.h>
#include <errno.h>
#include <libfdt.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/driver.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/mm/mmio.h>
#include <kernel/tests/selftest.h>

#define UTMI_GENERAL_CFG 0x08U
#define UTMI_CLK_SEL     BIT(0)
#define UTMI_PHYSTATUS   BIT(3)
#define UTMI_CLK_DIS     BIT(8)
#define UTMI_WINDOW      0x100000U

struct utmi_fixture {
	uint64_t storage[256];
	fdt tree;
	irq_chip chip;
	irq_domain *domain;
};

static unsigned int passed, failed;

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static int wrapper_node(fdt tree, const char *name, const char *compatible, size_t compatible_size,
			const char *speed, uint32_t irq)
{
	const fdt32_t cells[] = { cpu_to_fdt32(1), cpu_to_fdt32(irq) };
	int node = fdt_add_subnode(tree, 0, name), child;

	if (node < 0 || fdt_setprop(tree, node, "compatible", compatible, (int)compatible_size) ||
	    fdt_setprop_string(tree, node, "reg-names", "core_base"))
		return EIO;
	child = fdt_add_subnode(tree, node, "dwc3");
	if (child < 0 || fdt_setprop_string(tree, child, "compatible", "snps,dwc3") ||
	    fdt_setprop(tree, child, "interrupts-extended", cells, sizeof(cells)) ||
	    fdt_setprop_string(tree, child, "dr_mode", "peripheral") ||
	    fdt_setprop_string(tree, child, "maximum-speed", speed))
		return EIO;
	return 0;
}

static int fixture_init(struct utmi_fixture *f)
{
	static const char msm[] = "qcom,dwc-usb3-msm";
	static const char legacy[] = "qcom,sm8750-dwc3\0qcom,dwc3";
	int intc;

	f->tree = f->storage;
	if (fdt_create_empty_tree(f->tree, sizeof(f->storage)))
		return EIO;
	intc = fdt_add_subnode(f->tree, 0, "intc");
	if (intc < 0 || fdt_setprop_u32(f->tree, intc, "#interrupt-cells", 1) ||
	    fdt_setprop_u32(f->tree, intc, "phandle", 1))
		return EIO;
	if (wrapper_node(f->tree, "msm-hs", msm, sizeof(msm), "high-speed", 3) ||
	    wrapper_node(f->tree, "msm-ss", msm, sizeof(msm), "super-speed", 4) ||
	    wrapper_node(f->tree, "legacy-hs", legacy, sizeof(legacy), "high-speed", 5))
		return EIO;
	f->chip = (irq_chip) { .name = "dwc3-qcom-utmi-test" };
	f->domain = irq_domain_create("dwc3-qcom-utmi-test", f->tree, fdt_path_offset(f->tree, "/intc"), 16,
				      &f->chip, NULL, f, NULL, 0);
	return f->domain ? 0 : (errno ?: ENOMEM);
}

/*
 * Probes the real wrapper driver on RAM registers; returns its probe result
 * and the QSCRATCH GENERAL_CFG the probe left.
 */
static int probe_wrapper(struct utmi_fixture *f, const char *path, uint32_t *general)
{
	const driver *drv = driver_find_by_id("qcom-dwc3");
	device_mem mem = { 0 };
	uint8_t *window = zalloc(UTMI_WINDOW);
	device *dev = drv ? device_create_by_driver(drv) : NULL;
	int r = ENOMEM;

	*general = UINT32_MAX;
	if (!window || !dev)
		goto out;
	strlcpy(dev->id, path + 1, sizeof(dev->id));
	dev->of = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(f->tree, path) };
	/* the MSM layout finds QSCRATCH inside core_base; the legacy one at its start */
	mem = (device_mem) { .base = (uintptr_t)window, .length = UTMI_WINDOW };
	dev->res = &mem;
	r = drv->probe(dev);
	*general = mmio_read32(window + (of_is_compatible(&dev->of, "qcom,dwc-usb3-msm") ?
					 QCOM_DWC3_QSCRATCH_OFFSET : 0) + UTMI_GENERAL_CFG);
	if (!r && drv->remove && drv->remove(dev))
		check(false, "remove the probed DWC3 wrapper");
out:
	if (dev) {
		free(dev->data);
		free(dev);
	}
	free(window);
	return r;
}

static int dwc3_qcom_utmi_selftest(void)
{
	struct utmi_fixture *f = zalloc(sizeof(*f));
	uint32_t general;
	int r;

	if (!f)
		return ENOMEM;
	passed = failed = 0;
	r = fixture_init(f);
	if (r)
		goto out;
	r = probe_wrapper(f, "/msm-hs", &general);
	check(!r && (general & (UTMI_CLK_SEL | UTMI_PHYSTATUS)) == (UTMI_CLK_SEL | UTMI_PHYSTATUS) &&
	      !(general & UTMI_CLK_DIS),
	      "a high-speed-only MSM wrapper takes its PIPE clock from UTMI");
	r = probe_wrapper(f, "/msm-ss", &general);
	check(!r && !(general & (UTMI_CLK_SEL | UTMI_PHYSTATUS | UTMI_CLK_DIS)),
	      "a SuperSpeed MSM wrapper keeps its PIPE clock");
	r = probe_wrapper(f, "/legacy-hs", &general);
	check(!r && !(general & (UTMI_CLK_SEL | UTMI_PHYSTATUS | UTMI_CLK_DIS)),
	      "a high-speed-only wrapper of another binding still needs the explicit property");
	r = 0;
out:
	if (f->domain) {
		int cleanup = irq_domain_dispose_mappings(f->domain);

		if (!cleanup)
			cleanup = irq_domain_remove(f->domain);
		if (cleanup) {
			/* the tree stays reachable from the domain */
			log_info("Qualcomm DWC3 UTMI self test: %u passed, %u failed", passed, failed);
			return cleanup;
		}
	}
	free(f);
	log_info("Qualcomm DWC3 UTMI self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(dwc3_qcom_utmi, "dwc3-qcom-utmi", "Qualcomm DWC3 UTMI as PIPE clock",
			 dwc3_qcom_utmi_selftest, SELFTEST_DEFAULT);
