// SPDX-License-Identifier: LGPL-3.0-or-later
/* A high-speed-only controller skips the nop transceiver padding its USB3 slot. */

#define TAG "hcd-nop-phy-test"
#include <libfdt.h>
#include "../../drivers/usb/host/hcd-platform.h"
#include <kernel/tests/selftest.h>

enum { PH_HS = 1, PH_NOP, PH_SS };

struct nop_fixture {
	uint64_t storage[256];
	fdt tree;
	device owner, hs_only, super, real_ss;
	phy lane;
	phy *lanes[1];
	phy_provider provider;
	usb_hcd_resources resources;
	unsigned int inits;
};

static struct nop_fixture *retained;
static unsigned int passed, failed;
static const char *const names[] = { "usb2-phy", "usb3-phy" };

static void check(bool success, const char *description)
{
	if (success)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", description);
	}
}

static int lane_init(phy *lane)
{
	struct nop_fixture *f = lane->private;

	f->inits++;
	return 0;
}

static int lane_ok(phy *lane)
{
	(void)lane;
	return 0;
}

static const phy_ops lane_ops = {
	.init = lane_init,
	.power_on = lane_ok,
	.exit_checked = lane_ok,
	.power_off_checked = lane_ok,
};

/* usb-phy = <&hs &second>, as downstream DWC3 cores list their legacy PHYs. */
static int controller(struct nop_fixture *f, device *dev, const char *name, uint32_t second, const char *speed)
{
	const fdt32_t phys[] = { cpu_to_fdt32(PH_HS), cpu_to_fdt32(second) };
	int node = fdt_add_subnode(f->tree, 0, name);

	if (node < 0 || fdt_setprop(f->tree, node, "usb-phy", phys, sizeof(phys)) ||
	    fdt_setprop_string(f->tree, node, "maximum-speed", speed))
		return EIO;
	strlcpy(dev->id, name, sizeof(dev->id));
	dev->status = DEVICE_PROBING;
	dev->probe_running = true;
	return 0;
}

static int fixture_init(struct nop_fixture *f)
{
	int node;

	f->tree = f->storage;
	if (fdt_create_empty_tree(f->tree, sizeof(f->storage)))
		return EIO;
	node = fdt_add_subnode(f->tree, 0, "hsphy");
	if (node < 0 || fdt_setprop_u32(f->tree, node, "phandle", PH_HS) ||
	    fdt_setprop_u32(f->tree, node, "#phy-cells", 0))
		return EIO;
	node = fdt_add_subnode(f->tree, 0, "usb-nop");
	if (node < 0 || fdt_setprop_string(f->tree, node, "compatible", "usb-nop-xceiv") ||
	    fdt_setprop_u32(f->tree, node, "phandle", PH_NOP) || fdt_setprop_u32(f->tree, node, "#phy-cells", 0))
		return EIO;
	node = fdt_add_subnode(f->tree, 0, "ssphy");
	if (node < 0 || fdt_setprop_string(f->tree, node, "compatible", "qcom,usb-ssphy-qmp") ||
	    fdt_setprop_u32(f->tree, node, "phandle", PH_SS) || fdt_setprop_u32(f->tree, node, "#phy-cells", 0))
		return EIO;
	if (controller(f, &f->hs_only, "usb-hs", PH_NOP, "high-speed") ||
	    controller(f, &f->super, "usb-ss", PH_NOP, "super-speed") ||
	    controller(f, &f->real_ss, "usb-real", PH_SS, "high-speed"))
		return EIO;
	f->hs_only.of = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(f->tree, "/usb-hs") };
	f->super.of = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(f->tree, "/usb-ss") };
	f->real_ss.of = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(f->tree, "/usb-real") };
	f->owner.of = (of_node) { .fdt = &f->tree, .node = fdt_path_offset(f->tree, "/hsphy") };
	f->owner.status = DEVICE_STARTED;
	f->lane.ops = &lane_ops;
	f->lane.private = f;
	f->lane.of_node_valid = true;
	f->lane.of_node = f->owner.of.node;
	f->lanes[0] = &f->lane;
	f->provider.dev = &f->owner;
	f->provider.phys = f->lanes;
	f->provider.count = 1;
	return phy_provider_register(&f->provider);
}

static void nop_cases(struct nop_fixture *f)
{
	usb_hcd_resources *resources = &f->resources;
	int r;

	r = usb_hcd_resources_prepare(&f->hs_only, resources, names, ARRAY_SIZE(names));
	check(!r && resources->phy_count == 1 && resources->phys[0] == &f->lane && f->lane.get_count == 1 &&
	      f->inits == 1,
	      "a high-speed-only controller takes its USB2 PHY and skips the nop USB3 slot");
	check(!usb_hcd_resources_release_checked(resources) && !f->lane.get_count,
	      "release the high-speed-only controller resources");
	f->hs_only.remove_pending = false;
	r = usb_hcd_resources_prepare(&f->super, resources, names, ARRAY_SIZE(names));
	check(r == EPROBE_DEFER && !resources->dev && !f->lane.get_count,
	      "a SuperSpeed controller still waits for the transceiver in its USB3 slot");
	r = usb_hcd_resources_prepare(&f->real_ss, resources, names, ARRAY_SIZE(names));
	check(r == EPROBE_DEFER && !resources->dev && !f->lane.get_count,
	      "a high-speed-only controller still waits for a real USB3 PHY");
}

static int hcd_nop_phy_selftest(void)
{
	struct nop_fixture *f;
	int r;

	if (retained)
		return EBUSY;
	f = zalloc(sizeof(*f));
	if (!f)
		return ENOMEM;
	passed = failed = 0;
	r = fixture_init(f);
	if (r) {
		free(f);
		return r;
	}
	nop_cases(f);
	r = phy_provider_unregister(&f->provider);
	check(!r, "unregister the USB2 PHY provider");
	if (r)
		retained = f;
	else
		free(f);
	log_info("USB HCD nop PHY self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(usb_hcd_nop_phy, "hcd-nop-phy", "USB HCD high-speed-only nop USB3 PHY",
			 hcd_nop_phy_selftest, SELFTEST_DEFAULT);
