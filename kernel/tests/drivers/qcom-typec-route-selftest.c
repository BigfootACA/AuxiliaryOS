// SPDX-License-Identifier: GPL-2.0-only
#define TAG "qcom-typec-route-test"
#include "../../drivers/soc/phy/qcom/qcom-qmp-combo/qcom-qmp-combo.h"
#include "../../drivers/soc/qcom/pmic-glink-ucsi/pmic-glink-ucsi.h"
#include "../../drivers/soc/qcom/pmic-glink-altmode/pmic-glink-altmode.h"
#include "../../drivers/usb/dwc3/dwc3-host/dwc3-host.h"

/* The gadget uses unshifted port capabilities. */
#undef DWC3_GCTL_PRTCAP_DEVICE
#undef DWC3_GCTL_PRTCAP_HOST
#undef DWC3_GCTL
#undef DWC3_GHWPARAMS0
#undef DWC3_GHWPARAMS0_MODE_MASK
#undef DWC3_GHWPARAMS3
#undef DWC3_GSNPSID
#undef DWC3_GUCTL1
#undef DWC3_VER_NUMBER
#include "../../drivers/usb/dwc3/dwc3-gadget/gadget-controller.h"
#include <kernel/connections/pinctrl.h>
#include <kernel/core/irq.h>
#include <kernel/power/power_supply.h>
#include <kernel/remoteproc/rpmsg.h>
#include <kernel/tests/selftest.h>

extern int pmic_ucsi_parse_ports(qcom_pmic_glink_ucsi *ucsi);
extern int pmic_ucsi_update_status(qcom_pmic_glink_ucsi *ucsi, unsigned index, const uint8_t *status);
extern int dwc3_start_connector_monitor(dwc3_host *host);
extern int dwc3_stop_connector_monitor(dwc3_host *host);

struct route_fixture {
	uint8_t tree_data[16384];
	fdt tree;
	uint32_t phy_regs[0x3000 / 4], dwc_regs[(DWC3_DEPCMD(1) + 4) / 4];
	device glink, qmp_dev, resources, usb2_dev, dwc_dev, role_dev, switch_dev, role_ucsi_dev;
	device_mem qmp_mem;
	struct qmp_combo qmp;
	qcom_pmic_glink_ucsi ucsi, role_ucsi;
	clk_fixed_rate fixed;
	clk_hw *clock;
	clk_provider clock_provider;
	reset_controller reset;
	regulator_dev *rails[2];
	gpio_chip gpio;
	pinctrl_dev *pinctrl;
	irq_domain *domain;
	phy usb2;
	phy *lanes[2];
	phy_provider usb2_provider;
	usb_role_switch *role_switch;
	typec_switch_dev *orientation_switch;
	dwc3_host host;
	dwc3_gadget gadget;
	dwc3_trb trbs[2];
	usb_ctrlrequest setup;
	completion restarted;
	unsigned int reads, asserts, resets_while_running, starts, soft_reset_writes;
	unsigned int pinctrl_applied;
	int gpio_value, restart_event_error;
	bool inject, role_saw_reverse, clock_registered, soft_reset_healthy;
	bool fail_mode;
	typec_orientation role_orientation;
	uint32_t restart_before, restart_after, lane_at_start;
};

static unsigned int passed, failed;

static void check(bool good, const char *name)
{
	if (good) {
		passed++;
		log_debug("pass: %s", name);
	} else {
		failed++;
		log_error("FAIL: %s", name);
	}
}

static of_node node_at(struct route_fixture *f, const char *path)
{
	return (of_node) { .fdt = &f->tree, .node = fdt_path_offset(f->tree, path) };
}

enum route_case {
	ROUTE_STATUS, ROUTE_COLD, ROUTE_DIRECT, ROUTE_ALTMODE, ROUTE_TIMEOUT,
	ROUTE_UCSI_GPIO, ROUTE_CONN_ORIENT, ROUTE_UCSI_ORIENT, ROUTE_UCSI_REG,
	ROUTE_HW_PORTSELECT, ROUTE_HW_PORTSELECT_NOFUNC, ROUTE_HW_PORTSELECT_UNNAMED
};

static bool route_gpio_case(enum route_case test)
{
	return test == ROUTE_UCSI_GPIO || test == ROUTE_CONN_ORIENT || test == ROUTE_UCSI_ORIENT;
}

static bool route_ps_case(enum route_case test)
{
	return test == ROUTE_HW_PORTSELECT || test == ROUTE_HW_PORTSELECT_NOFUNC ||
	       test == ROUTE_HW_PORTSELECT_UNNAMED;
}

static int route_tree(struct route_fixture *f, enum route_case test)
{
	static const char *const paths[] = {
		"/glink", "/glink/ucsi", "/glink/ucsi/connector", "/glink/ucsi/connector/port",
		"/glink/ucsi/connector/port/endpoint", "/glink/altmode", "/glink/battery",
		"/usb", "/usb/port", "/usb/port/endpoint", "/usb/dwc3", "/usb2", "/phy",
		"/resources", "/resources/rail0", "/resources/rail1", "/resources/usb-ps", "/resources/usb-ps/mux",
		"/role-glink",
		"/role-glink/connector@0", "/role-glink/connector@0/port",
		"/role-glink/connector@0/port/endpoint@0", "/role-glink/connector@0/port/endpoint@1",
		"/role", "/role/port", "/role/port/endpoint", "/switch", "/switch/port",
		"/switch/port/endpoint", "/glink/connector@0", "/glink/connector@0/port",
		"/glink/connector@0/port/endpoint", "/phy/port", "/phy/port/endpoint",
	};
	const fdt32_t phys[] = { cpu_to_fdt32(1), cpu_to_fdt32(2) };
	const fdt32_t gpio[] = { cpu_to_fdt32(3), 0, 0 };
	const fdt32_t gpio_pair[] = { cpu_to_fdt32(3), 0, 0, cpu_to_fdt32(3), cpu_to_fdt32(1), 0 };
	const fdt32_t resets[] = { cpu_to_fdt32(3), 0, cpu_to_fdt32(3), cpu_to_fdt32(1) };
	static const char reset_names[] = "phy_reset\0global_phy_reset";
	int node;

	f->tree = f->tree_data;
	if (fdt_create_empty_tree(f->tree, sizeof(f->tree_data)))
		return EINVAL;
	for (unsigned int i = 0; i < ARRAY_SIZE(paths); i++) {
		const char *name = strrchr(paths[i], '/');
		int length = (int)(name - paths[i]);
		int parent = length ? fdt_path_offset_namelen(f->tree, paths[i], length) : 0;

		if (parent < 0 || fdt_add_subnode(f->tree, parent, name + 1) < 0)
			return EINVAL;
	}
#define PROP(path, call) do { \
	node = fdt_path_offset(f->tree, path); \
	if (node < 0 || (call)) return EINVAL; \
} while (0)
#define STR(path, key, value) PROP(path, fdt_setprop_string(f->tree, node, key, value))
#define NUM(path, key, value) PROP(path, fdt_setprop_u32(f->tree, node, key, value))
#define BUF(path, key, value, length) PROP(path, fdt_setprop(f->tree, node, key, value, length))
	STR("/", "compatible", "qcom,sun");
	STR("/glink", "compatible", "qcom,qti-pmic-glink");
	STR("/glink", "qcom,pmic-glink-channel", "PMIC_RTR_ADSP_APPS");
	STR("/glink/ucsi", "compatible", "qcom,ucsi-glink");
	STR("/glink/altmode", "compatible", "qcom,altmode-glink");
	STR("/glink/battery", "compatible", "qcom,battery-charger");
	NUM("/glink/ucsi/connector/port/endpoint", "phandle", 11);
	NUM("/glink/ucsi/connector/port/endpoint", "remote-endpoint", 12);
	NUM("/usb/port/endpoint", "phandle", 12);
	NUM("/usb/port/endpoint", "remote-endpoint", 11);
	STR("/usb", "compatible", "qcom,dwc-usb3-msm");
	if (test == ROUTE_UCSI_GPIO)
		BUF("/glink/ucsi", "gpios", gpio, sizeof(gpio));
	else if (test == ROUTE_UCSI_REG) {
		BUF("/glink/ucsi", "orientation-gpios", gpio_pair, sizeof(gpio_pair));
		NUM("/glink/ucsi/connector", "reg", 0);
	} else if (test == ROUTE_UCSI_ORIENT)
		BUF("/glink/ucsi", "orientation-gpios", gpio, sizeof(gpio));
	else if (test == ROUTE_CONN_ORIENT)
		BUF("/glink/ucsi/connector", "orientation-gpios", gpio, sizeof(gpio));
	else if (test != ROUTE_ALTMODE && test != ROUTE_DIRECT && !route_ps_case(test))
		BUF("/usb", "gpios", gpio, sizeof(gpio));
	if (route_ps_case(test)) {
		NUM("/resources/usb-ps", "phandle", 17);
		STR("/resources/usb-ps/mux", "pins", "gpio61");
		STR("/resources/usb-ps/mux", "function",
		    test == ROUTE_HW_PORTSELECT_NOFUNC ? "gpio" : "usb_phy");
		/* An unnamed pinctrl-0 is the default state too, as pinctrl core applies it. */
		if (test != ROUTE_HW_PORTSELECT_UNNAMED)
			STR("/phy", "pinctrl-names", "default");
		NUM("/phy", "pinctrl-0", 17);
	}
	if (test == ROUTE_DIRECT) {
		BUF("/glink", "orientation-gpios", gpio, sizeof(gpio));
		STR("/glink/connector@0", "compatible", "usb-c-connector");
		NUM("/glink/connector@0", "reg", 0);
		NUM("/glink/connector@0/port/endpoint", "phandle", 15);
		NUM("/glink/connector@0/port/endpoint", "remote-endpoint", 16);
		NUM("/phy/port/endpoint", "phandle", 16);
		NUM("/phy/port/endpoint", "remote-endpoint", 15);
		BUF("/phy", "orientation-switch", NULL, 0);
	}
	STR("/usb/dwc3", "compatible", "snps,dwc3");
	BUF("/usb/dwc3", "usb-phy", phys, sizeof(phys));
	NUM("/usb/dwc3", "interrupt-parent", 3);
	NUM("/usb/dwc3", "interrupts", 1);
	NUM("/usb2", "phandle", 1);
	NUM("/phy", "phandle", 2);
	STR("/phy", "compatible", "qcom,usb-ssphy-qmp-dp-combo");
	NUM("/phy", "clocks", 3);
	STR("/phy", "clock-names", "pipe_clk");
	BUF("/phy", "resets", resets, sizeof(resets));
	BUF("/phy", "reset-names", reset_names, sizeof(reset_names));
	NUM("/phy", "vdd-supply", 4);
	NUM("/phy", "core-supply", 5);
	NUM("/resources", "phandle", 3);
	NUM("/resources", "#reset-cells", 1);
	NUM("/resources", "#clock-cells", 0);
	NUM("/resources", "#gpio-cells", 2);
	NUM("/resources", "#interrupt-cells", 1);
	BUF("/resources", "interrupt-controller", NULL, 0);
	BUF("/resources", "gpio-controller", NULL, 0);
	NUM("/resources/rail0", "phandle", 4);
	NUM("/resources/rail1", "phandle", 5);
	STR("/role-glink/connector@0", "compatible", "usb-c-connector");
	NUM("/role-glink/connector@0", "reg", 0);
	NUM("/role-glink/connector@0/port/endpoint@0", "remote-endpoint", 13);
	NUM("/role-glink/connector@0/port/endpoint@1", "remote-endpoint", 14);
	NUM("/role/port/endpoint", "phandle", 13);
	NUM("/switch/port/endpoint", "phandle", 14);
	BUF("/role", "usb-role-switch", NULL, 0);
	BUF("/switch", "orientation-switch", NULL, 0);
	if (test == ROUTE_UCSI_REG) {
		/* Added last: libfdt places it first, and "connector" would then match it by prefix. */
		int ucsi = fdt_path_offset(f->tree, "/glink/ucsi");

		if (ucsi < 0 || fdt_add_subnode(f->tree, ucsi, "connector@1") < 0)
			return EINVAL;
		NUM("/glink/ucsi/connector@1", "reg", 1);
	}
#undef BUF
#undef NUM
#undef STR
#undef PROP
	return 0;
}

static void set_dev(struct route_fixture *f, device *dev, const char *path, const char *id)
{
	dev->of = node_at(f, path);
	dev->status = DEVICE_STARTED;
	strlcpy(dev->id, id, sizeof(dev->id));
	spinlock_init(&dev->lock);
}

static uint32_t lane_select(struct route_fixture *f)
{
	return mmio_read32((uint8_t *)f->phy_regs + QPHY_V3_DP_COM_TYPEC_CTRL);
}

static int route_gpio_input(gpio_chip *chip, unsigned int offset)
{
	(void)chip;
	(void)offset;
	return 0;
}

static int route_gpio_get(gpio_chip *chip, unsigned int offset)
{
	struct route_fixture *f = gpiochip_get_data(chip);

	f->reads++;
	return offset ? 1 : f->gpio_value;
}

static int route_gpio_no_output(gpio_chip *chip, unsigned int offset, bool value)
{
	(void)chip;
	(void)offset;
	(void)value;
	return ENOTSUP;
}

static const gpio_ops route_gpio_ops = {
	.direction_input = route_gpio_input,
	.direction_output = route_gpio_no_output,
	.get = route_gpio_get,
	.set = route_gpio_no_output,
};

static int route_assert(reset_controller *reset, uint32_t id)
{
	struct route_fixture *f = reset->private;

	if (id == 0) {
		f->asserts++;
		if (f->dwc_regs[DWC3_DCTL / 4] & DWC3_DCTL_RUN_STOP)
			f->resets_while_running++;
	}
	return 0;
}

static int route_deassert(reset_controller *reset, uint32_t id)
{
	(void)reset;
	(void)id;
	return 0;
}

static const reset_controller_ops route_reset_ops = {
	.assert_reset = route_assert,
	.deassert_reset = route_deassert,
};

static int route_rail_toggle(regulator_dev *rdev)
{
	(void)rdev;
	return 0;
}

static int route_rail_set_load(regulator_dev *rdev, int load)
{
	(void)rdev;
	(void)load;
	return 0;
}

static const regulator_ops route_rail_ops = {
	.enable = route_rail_toggle,
	.disable = route_rail_toggle,
	.set_load = route_rail_set_load,
};

static const regulator_desc route_rails[] = {
	{ .name = "route-fixture-phy", .ops = &route_rail_ops },
	{ .name = "route-fixture-pll", .ops = &route_rail_ops },
};

static int route_irq_translate(irq_domain *domain, const irq_fwspec *spec,
			       uint64_t *hwirq, irq_type *type)
{
	if (spec->param_count != 1 || spec->param[0] >= domain->hwirq_max)
		return EINVAL;
	*hwirq = spec->param[0];
	*type = IRQ_TYPE_NONE;
	return 0;
}

static irq_chip route_irq_chip = { .name = "route-fixture" };
static const irq_domain_ops route_irq_ops = { .translate = route_irq_translate };

static int route_pinctrl_apply(pinctrl_dev *pctldev, of_node *node)
{
	struct route_fixture *f = pinctrl_get_drvdata(pctldev);

	(void)node;
	f->pinctrl_applied++;
	return 0;
}

static const pinctrl_ops route_pinctrl_ops = {
	.dt_node_apply = route_pinctrl_apply,
};

static const pinctrl_desc route_pinctrl_desc = {
	.name = "route-fixture-pinctrl",
	.ops = &route_pinctrl_ops,
};

static int route_register_resources(struct route_fixture *f)
{
	static const char *const rail_paths[] = { "/resources/rail0", "/resources/rail1" };
	int r;

	f->pinctrl = pinctrl_register(&route_pinctrl_desc, &f->resources, f);
	if (!f->pinctrl)
		return errno ?: EIO;

	f->gpio = (gpio_chip) {
		.dev = &f->resources, .label = "route-fixture-cc", .of_fdt = f->tree,
		.of_node = f->resources.of.node, .of_node_valid = true, .base = -1,
		.ops = &route_gpio_ops, .driver_data = f, .ngpio = 2,
	};
	if ((r = gpiochip_add(&f->gpio)) != 0)
		return r;
	f->clock = clk_fixed_rate_init(&f->fixed, "route-fixture-pipe", 125000000);
	if ((r = clk_hw_register(f->clock)) != 0)
		return r;
	f->clock_registered = true;
	f->clock_provider = (clk_provider) {
		.dev = &f->resources, .of_fdt = f->tree, .of_node = f->resources.of.node,
		.of_node_valid = true, .clocks = &f->clock, .num_clocks = 1,
	};
	if ((r = clk_provider_register(&f->clock_provider)) != 0)
		return r;
	f->reset = (reset_controller) {
		.dev = &f->resources, .of_fdt = f->tree, .of_node = f->resources.of.node,
		.of_node_valid = true, .ops = &route_reset_ops, .count = 2, .private = f,
	};
	if ((r = reset_controller_register(&f->reset)) != 0)
		return r;
	for (unsigned int i = 0; i < ARRAY_SIZE(f->rails); i++) {
		of_node node = node_at(f, rail_paths[i]);
		regulator_config config = { .dev = &f->resources, .of_node = &node };

		f->rails[i] = regulator_register(&route_rails[i], &config);
		if (!f->rails[i])
			return errno ?: EIO;
	}
	f->domain = irq_domain_create("route-fixture", f->tree, f->resources.of.node, 8,
				      &route_irq_chip, &route_irq_ops, NULL, NULL, 0);
	return f->domain ? 0 : errno ?: EIO;
}

static int send_status(struct route_fixture *f, int value)
{
	/* UCSI 1.10 CONNECTED, USB data, DFP partner; no orientation bit. */
	const uint8_t status[19] = { 0, 0, 0x28, 0x20 };

	f->gpio_value = value;
	return pmic_ucsi_update_status(&f->ucsi, 0, status);
}

static int route_usb2_set_mode(phy *lane, phy_mode mode, unsigned int submode)
{
	struct route_fixture *f = lane->private;

	(void)mode;
	(void)submode;
	if (f->fail_mode) {
		f->fail_mode = false;
		return EIO;
	}
	if (f->inject) {
		f->inject = false;
		f->restart_before = lane_select(f);
		f->restart_event_error = send_status(f, 0);
		f->restart_after = lane_select(f);
	}
	return 0;
}

static const phy_ops route_usb2_ops = { .set_mode = route_usb2_set_mode };

static void route_gadget_write(dwc3_gadget *g, unsigned int offset, uint32_t value)
{
	struct route_fixture *f = container_of(g, struct route_fixture, gadget);

	if (offset == DWC3_DEPCMD(0) || offset == DWC3_DEPCMD(1) ||
	    offset == DWC3_DEPCMD(2))
		value = (value & ~DWC3_DEPCMD_CMDACT) | DWC3_DEPCMD_PARAM(1);
	if (offset == DWC3_DCTL) {
		if (value & DWC3_DCTL_CSFTRST) {
			f->soft_reset_writes++;
			if (f->soft_reset_healthy)
				value &= ~DWC3_DCTL_CSFTRST;
		}
		if (value & DWC3_DCTL_RUN_STOP) {
			f->dwc_regs[DWC3_DSTS / 4] &= ~DWC3_DSTS_DEVCTRLHLT;
			if (!(f->dwc_regs[DWC3_DCTL / 4] & DWC3_DCTL_RUN_STOP)) {
				f->starts++;
				f->lane_at_start = lane_select(f);
				__atomic_store_n(&f->host.role_stopping, true, __ATOMIC_RELEASE);
				complete(&f->restarted);
			}
		} else {
			f->dwc_regs[DWC3_DSTS / 4] |= DWC3_DSTS_DEVCTRLHLT;
		}
	}
	mmio_write32(g->base + offset, value);
}

static int prepare_controller(struct route_fixture *f)
{
	dwc3_gadget *g = &f->gadget;
	dwc3_host *host = &f->host;
	int r;

	f->usb2 = (phy) { .ops = &route_usb2_ops, .private = f };
	f->lanes[0] = &f->usb2;
	f->lanes[1] = &f->qmp.usb_lane;
	f->usb2_provider = (phy_provider) {
		.dev = &f->usb2_dev, .phys = f->lanes, .count = 1,
	};
	if ((r = phy_provider_register(&f->usb2_provider)) != 0)
		return r;
	/* State of a peripheral already running at the High-Speed fallback. */
	g->dev = g->dma_dev = &f->dwc_dev;
	g->base = (uint8_t *)f->dwc_regs;
	g->length = sizeof(f->dwc_regs);
	g->write_reg = route_gadget_write;
	g->ep0_trbs = f->trbs;
	g->control = &f->setup;
	g->num_eps = 2;
	g->active = g->running = g->bound = g->pullup_wanted = true;
	g->ss_fallback = true;
	g->gadget.max_speed = g->hardware_max_speed = USB_SPEED_SUPER_PLUS;
	spinlock_init(&g->lock);
	spinlock_init(&g->event_lock);
	spinlock_init(&g->gadget.state_lock);
	g->gadget.callback_wait = (wait_queue)wait_queue_initiator("route-fixture-callbacks");
	completion_init(&g->event_ready, "route-fixture-events");
	completion_init(&f->restarted, "route-fixture-restarted");
	for (unsigned int i = 0; i < g->num_eps; i++) {
		g->eps[i].gadget = g;
		g->eps[i].physical = i;
		g->eps[i].direction_in = i == 1;
	}
	f->dwc_regs[DWC3_DCTL / 4] = DWC3_DCTL_RUN_STOP;
	f->soft_reset_healthy = true;
	host->dev = &f->dwc_dev;
	host->base = g->base;
	host->length = g->length;
	host->gadget = g;
	host->gadget_active = true;
	host->resources = (usb_hcd_resources) {
		.dev = &f->dwc_dev, .phys = f->lanes, .phy_count = 2,
	};
	host->resources_ready = true;
	host->core_role = host->current_role = USB_ROLE_DEVICE;
	host->current_orientation = -1;
	mutex_init(&host->role_lock, "route-fixture-role");
	host->role_wait = (wait_queue)wait_queue_initiator("route-fixture-role");
	return 0;
}

static int route_record_orientation(typec_switch_dev *sw, typec_orientation orientation)
{
	struct route_fixture *f = typec_switch_get_drvdata(sw);

	f->role_orientation = orientation;
	return 0;
}

static int route_record_role(usb_role_switch *sw, usb_role role)
{
	struct route_fixture *f = usb_role_switch_get_drvdata(sw);

	if (role == USB_ROLE_DEVICE)
		f->role_saw_reverse = f->role_orientation == TYPEC_ORIENTATION_REVERSE;
	return 0;
}

static bool route_role_order(struct route_fixture *f)
{
	const usb_role_switch_desc role = { .set = route_record_role, .driver_data = f };
	const typec_switch_desc orientation = { .set = route_record_orientation, .driver_data = f };
	uint8_t status[19] = { 0, 0, 0x28, 0x20, [10] = BIT(6) };
	int r;

	r = usb_role_switch_register(&f->role_dev, &role, &f->role_switch);
	f->orientation_switch = typec_switch_register(&f->switch_dev, &orientation);
	if (r || !f->role_switch || !f->orientation_switch)
		return false;
	f->role_ucsi.dev = &f->role_ucsi_dev;
	f->role_ucsi.version = UCSI_VERSION_2_0;
	return !pmic_ucsi_parse_ports(&f->role_ucsi) &&
		!pmic_ucsi_update_status(&f->role_ucsi, 0, status) &&
		f->role_saw_reverse && f->role_ucsi.ports[0].role == USB_ROLE_DEVICE;
}

struct route_firmware_reply {
	size_t length;
	uint8_t data[sizeof(qcom_pmic_glink_header) + UCSI_BUFFER_V1_SIZE + sizeof(uint32_t)];
};

struct route_firmware {
	struct route_fixture *fixture;
	rpmsg_device rpdev;
	rpmsg_endpoint endpoint;
	spinlock lock;
	completion event;
	completion connector_acked;
	completion status_seen;
	completion pan_enabled;
	task *worker;
	struct route_firmware_reply replies[4];
	unsigned int read, write, count;
	unsigned int queries, pan_enables, notifications, connector_acks;
	unsigned int stale_queries;
	uint32_t cci;
	bool enabled, plugged, connector_pending, hide_cci_connector, stopping;
};

static uint32_t route_get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void route_put_le32(uint8_t *p, uint32_t value)
{
	for (unsigned int i = 0; i < 4; i++)
		p[i] = (uint8_t)(value >> (8U * i));
}

static int route_firmware_send(rpmsg_endpoint *endpoint, const void *data, size_t length)
{
	struct route_firmware *fw = endpoint->rpdev->transport_private;
	const qcom_pmic_glink_header *header = data;
	uint32_t owner, opcode;
	uintn_t flags;
	struct route_firmware_reply reply = { 0 };
	bool acked = false, status_seen = false, pan_enabled = false;

	if (length < sizeof(*header))
		return EPROTO;
	owner = qcom_pmic_glink_le32_to_cpu(header->owner);
	opcode = qcom_pmic_glink_le32_to_cpu(header->opcode);
	if (owner != PMIC_GLINK_OWNER_USBC && owner != PMIC_GLINK_OWNER_USBC_PAN)
		return ENOTSUP;
	memcpy(reply.data, header, sizeof(*header));
	reply.length = sizeof(*header) + sizeof(uint32_t);
	flags = spinlock_lock_irqsave(&fw->lock);
	if (fw->count == ARRAY_SIZE(fw->replies))
		goto invalid;
	if (owner == PMIC_GLINK_OWNER_USBC_PAN) {
		if (opcode != USBC_CMD_WRITE_REQ || length != sizeof(usbc_write_request))
			goto invalid;
		if (route_get_le32((const uint8_t *)data + sizeof(*header)) == ALTMODE_PAN_EN) {
			fw->pan_enables++;
			pan_enabled = true;
		}
	} else if (opcode == UC_UCSI_READ_BUF_REQ) {
		uint8_t *buffer = reply.data + sizeof(*header);
		uint32_t cci = fw->cci | (fw->connector_pending && !fw->hide_cci_connector ? BIT(1) : 0);

		reply.length += UCSI_BUFFER_V1_SIZE;
		buffer[0] = 0x10;
		buffer[1] = 0x01;
		route_put_le32(buffer + UCSI_CCI_OFFSET, cci);
		if (UCSI_CCI_LENGTH(cci) && fw->queries > fw->stale_queries && fw->plugged)
			route_put_le32(buffer + UCSI_MESSAGE_IN_OFFSET,
				      UCSI_STATUS_CONNECTED | UCSI_STATUS_PARTNER_USB |
				      (UCSI_PARTNER_DFP << UCSI_STATUS_PARTNER_SHIFT));
	} else if (opcode == UC_UCSI_WRITE_BUF_REQ) {
		uint32_t control;
		if (length != sizeof(*header) + UCSI_BUFFER_V1_SIZE + sizeof(uint32_t))
			goto invalid;
		control = route_get_le32((const uint8_t *)data + sizeof(*header) + UCSI_CONTROL_OFFSET);
		switch (control & 0xffU) {
		case UCSI_PPM_RESET:
			fw->cci = UCSI_CCI_RESET_COMPLETE;
			break;
		case UCSI_SET_NOTIFICATION_ENABLE:
			fw->enabled = !!(control & UCSI_ENABLE_NTFY_CONNECTOR_CHANGE);
			fw->cci = UCSI_CCI_COMMAND_COMPLETE;
			break;
		case UCSI_GET_CONNECTOR_STATUS:
			if (((control >> 16) & 0x7fU) != 1)
				goto invalid;
			fw->queries++;
			fw->cci = UCSI_CCI_COMMAND_COMPLETE | (9U << 8);
			break;
		case UCSI_ACK_CC_CI:
			status_seen = UCSI_CCI_LENGTH(fw->cci) &&
				      (fw->queries > fw->stale_queries || fw->stale_queries == UINT_MAX);
			if (control & UCSI_ACK_CONNECTOR_CHANGE) {
				fw->connector_pending = false;
				fw->connector_acks++;
				acked = true;
			}
			fw->cci = UCSI_CCI_ACK_COMPLETE;
			break;
		default:
			goto invalid;
		}
	} else {
		goto invalid;
	}
	fw->replies[fw->write] = reply;
	fw->write = (fw->write + 1) % ARRAY_SIZE(fw->replies);
	fw->count++;
	spinlock_unlock_irqrestore(&fw->lock, flags);
	complete(&fw->event);
	if (acked)
		complete(&fw->connector_acked);
	if (status_seen)
		complete(&fw->status_seen);
	if (pan_enabled)
		complete(&fw->pan_enabled);
	return 0;
invalid:
	spinlock_unlock_irqrestore(&fw->lock, flags);
	return EPROTO;
}

static int route_firmware_worker(void *arg)
{
	struct route_firmware *fw = arg;

	for (;;) {
		struct route_firmware_reply reply;
		uintn_t flags;
		int r = wait_for_completion_handoff_timeout(&fw->event, 1);
		if (r && r != EINTR && r != ETIMEDOUT)
			return r;
		for (;;) {
			flags = spinlock_lock_irqsave(&fw->lock);
			if (fw->stopping || !fw->count) {
				bool stopping = fw->stopping;
				spinlock_unlock_irqrestore(&fw->lock, flags);
				if (stopping)
					return 0;
				break;
			}
			reply = fw->replies[fw->read];
			fw->read = (fw->read + 1) % ARRAY_SIZE(fw->replies);
			fw->count--;
			spinlock_unlock_irqrestore(&fw->lock, flags);
			fw->endpoint.callback(&fw->rpdev, reply.data, reply.length, fw->endpoint.private, 1);
		}
	}
}

static const rpmsg_endpoint_ops route_firmware_ept_ops = { .send = route_firmware_send };

static rpmsg_endpoint *route_firmware_create(rpmsg_device *rpdev, rpmsg_rx_callback callback,
					    void *private, const rpmsg_channel_info *channel)
{
	struct route_firmware *fw = rpdev->transport_private;

	fw->endpoint = (rpmsg_endpoint) {
		.rpdev = rpdev, .callback = callback, .private = private,
		.address = channel->src, .ops = &route_firmware_ept_ops,
	};
	return &fw->endpoint;
}

static const rpmsg_device_ops route_firmware_ops = { .create_ept = route_firmware_create };

static void route_altmode_notify(struct route_firmware *fw, uint8_t mux)
{
	usbc_notify notice = {
		.header = {
			.owner = qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_USBC_PAN),
			.type = qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_NOTIFY),
			.opcode = qcom_pmic_glink_cpu_to_le32(USBC_NOTIFY_IND),
		},
		.port = 0, .orientation = 1, .mux_ctrl = mux,
	};

	fw->endpoint.callback(&fw->rpdev, &notice, sizeof(notice), fw->endpoint.private, 1);
}

static int route_altmode_firmware(struct route_fixture *f, struct route_firmware *fw)
{
	int r;
	bool started;

	if ((r = wait_for_completion_timeout(&fw->pan_enabled, 1500)) != 0)
		return r;
	check(!f->starts && lane_select(f) == SW_PORTSELECT_MUX && !f->reads,
	      "UCSI 1.10 nine-byte connected status alone leaves the default lane");
	route_altmode_notify(fw, MUX_CTRL_STATE_USB3_ONLY);
	started = !wait_for_completion_timeout(&f->restarted, 900);
	if ((r = dwc3_stop_connector_monitor(&f->host)) != 0)
		return r;
	check(started && f->lane_at_start == (SW_PORTSELECT_MUX | SW_PORTSELECT_VAL) &&
	      !f->gadget.ss_fallback && !f->reads,
	      "altmode reverse notification routes lane B with UCSI 1.10 and no GPIO");

	f->gadget.ss_fallback = true;
	dwc3_program_dcfg_locked(&f->gadget);
	completion_reinit(&f->restarted);
	if ((r = dwc3_start_connector_monitor(&f->host)) != 0)
		return r;
	/* A detached packet can carry the old polarity in its orientation byte. */
	route_altmode_notify(fw, MUX_CTRL_STATE_NO_CONN);
	started = !wait_for_completion_timeout(&f->restarted, 900);
	if ((r = dwc3_stop_connector_monitor(&f->host)) != 0)
		return r;
	check(f->soft_reset_writes > 0 &&
	      !(f->dwc_regs[DWC3_DCTL / 4] & DWC3_DCTL_CSFTRST),
	      "DWC3 fixture clears CSFTRST synchronously on the register write");
	check(started && f->starts == 2 && !f->gadget.ss_fallback &&
	      f->gadget.gadget.max_speed == USB_SPEED_SUPER_PLUS &&
	      f->lane_at_start == (SW_PORTSELECT_MUX | SW_PORTSELECT_VAL) &&
	      f->qmp.requested_orientation == TYPEC_ORIENTATION_NONE &&
	      !f->resets_while_running,
	      "altmode NO_CONN rearms SSP despite stale polarity and no UCSI detach");
	return 0;
}

static int route_cold_firmware(struct route_fixture *f, enum route_case test)
{
	struct route_firmware *fw = zalloc(sizeof(*fw));
	ucsi_notify_indication indication = { 0 };
	uintn_t flags;
	int r, stop;
	bool enabled, silent, attached, acknowledged;
	unsigned int queries, acks;

	if (!fw)
		return ENOMEM;
	fw->fixture = f;
	fw->plugged = true;
	fw->stale_queries = test == ROUTE_DIRECT ? UINT_MAX : test == ROUTE_COLD ? 1U : 0U;
	spinlock_init(&fw->lock);
	completion_init(&fw->event, "route-firmware-reply");
	completion_init(&fw->connector_acked, "route-firmware-acked");
	completion_init(&fw->status_seen, "route-firmware-status");
	completion_init(&fw->pan_enabled, "route-firmware-pan");
	fw->rpdev = (rpmsg_device) {
		.parent = &f->glink, .id = { "PMIC_RTR_ADSP_APPS" }, .src = 16,
		.dst = 1, .ops = &route_firmware_ops, .transport_private = fw,
	};
	fw->worker = task_create_kernel_ex("route-firmware", route_firmware_worker,
					   fw, TASK_PRIORITY_DEFAULT, false);
	if (!fw->worker) {
		r = errno ?: ENOMEM;
		goto free;
	}
	if ((r = task_start(fw->worker)) != 0) {
		task_free(fw->worker);
		goto free;
	}
	if ((r = dwc3_start_connector_monitor(&f->host)) != 0)
		goto stop_worker;
	if ((r = rpmsg_device_register(&fw->rpdev)) != 0)
		goto stop_monitor;
	if ((r = wait_for_completion_timeout(&fw->status_seen, 1500)) != 0)
		goto unbind;
	if (test == ROUTE_ALTMODE) {
		r = route_altmode_firmware(f, fw);
		goto unbind;
	}
	if (test == ROUTE_DIRECT) {
		task_msleep(1050);
		if ((r = dwc3_stop_connector_monitor(&f->host)) != 0)
			goto unbind;
		flags = spinlock_lock_irqsave(&fw->lock);
		check(fw->queries >= 4 && !fw->notifications && f->reads &&
		      lane_select(f) == (SW_PORTSELECT_MUX | SW_PORTSELECT_VAL),
		      "direct connector primes reverse GPIO through stale PPM startup without notification");
		spinlock_unlock_irqrestore(&fw->lock, flags);
		goto unbind;
	}
	attached = !wait_for_completion_timeout(&f->restarted, 850);
	if ((r = dwc3_stop_connector_monitor(&f->host)) != 0)
		goto unbind;
	flags = spinlock_lock_irqsave(&fw->lock);
	enabled = fw->enabled && fw->pan_enables == 1;
	silent = fw->notifications == 0;
	queries = fw->queries;
	spinlock_unlock_irqrestore(&fw->lock, flags);
	check(enabled, "UCSI enables connector changes and altmode requests startup notifications");
	check(queries >= 1, "UCSI sends an initial GET_CONNECTOR_STATUS without a change event");
	check(attached && silent && queries >= 2 &&
	      f->lane_at_start == (SW_PORTSELECT_MUX | SW_PORTSELECT_VAL),
	      "pre-attached reverse cable selects lane B after stale startup status without a change event");
	if (!fw->rpdev.endpoint) {
		r = ENODEV;
		goto unbind;
	}
	f->gadget.ss_fallback = true;
	dwc3_program_dcfg_locked(&f->gadget);
	completion_reinit(&f->restarted);
	if ((r = dwc3_start_connector_monitor(&f->host)) != 0)
		goto unbind;
	f->gpio_value = 0;
	flags = spinlock_lock_irqsave(&fw->lock);
	fw->connector_pending = true;
	fw->hide_cci_connector = true;
	fw->notifications++;
	spinlock_unlock_irqrestore(&fw->lock, flags);
	indication.header.owner = qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_OWNER_USBC);
	indication.header.type = qcom_pmic_glink_cpu_to_le32(PMIC_GLINK_NOTIFY);
	indication.header.opcode = qcom_pmic_glink_cpu_to_le32(UC_UCSI_USBC_NOTIFY_IND);
	indication.notification = qcom_pmic_glink_cpu_to_le32(BIT(1));
	indication.receiver = qcom_pmic_glink_cpu_to_le32(1);
	fw->endpoint.callback(&fw->rpdev, &indication, sizeof(indication), fw->endpoint.private, 1);
	acknowledged = !wait_for_completion_timeout(&fw->connector_acked, 450);
	attached = !wait_for_completion_timeout(&f->restarted, 650);
	if ((r = dwc3_stop_connector_monitor(&f->host)) != 0)
		goto unbind;
	flags = spinlock_lock_irqsave(&fw->lock);
	acks = fw->connector_acks;
	check(acknowledged && fw->queries > queries && acks == 1,
	      "payload-only GLINK connector hint reaches GET_CONNECTOR_STATUS and ACKs the change");
	spinlock_unlock_irqrestore(&fw->lock, flags);
	if (attached) {
		f->dwc_regs[DWC3_DSTS / 4] = DWC3_DSTS_SUPERSPEED_PLUS;
		dwc3_device_event(&f->gadget, DWC3_DEVICE_EVENT_CONNECT_DONE, 0);
	}
	check(attached && f->lane_at_start == SW_PORTSELECT_MUX && !f->gadget.ss_fallback &&
	      f->gadget.gadget.speed == USB_SPEED_SUPER_PLUS &&
	      (f->dwc_regs[DWC3_DCFG / 4] & DWC3_DCFG_SPEED_MASK) == DWC3_DCFG_SUPERSPEED_PLUS,
	      "hot flip to normal retries SSP without a DWC3 disconnect event");

	f->gadget.ss_fallback = true;
	dwc3_program_dcfg_locked(&f->gadget);
	completion_reinit(&f->restarted);
	if ((r = dwc3_start_connector_monitor(&f->host)) != 0)
		goto unbind;
	flags = spinlock_lock_irqsave(&fw->lock);
	fw->plugged = false;
	fw->connector_pending = true;
	fw->hide_cci_connector = false;
	spinlock_unlock_irqrestore(&fw->lock, flags);
	attached = !wait_for_completion_timeout(&f->restarted, 1500);
	if ((r = dwc3_stop_connector_monitor(&f->host)) != 0)
		goto unbind;
	check(attached && !f->gadget.ss_fallback && f->gadget.gadget.max_speed == USB_SPEED_SUPER_PLUS,
	      "silent UCSI detach clears DWC3 fallback without a device event");
	flags = spinlock_lock_irqsave(&fw->lock);
	check(fw->connector_acks == acks + 1, "legacy status scan acknowledges a missed connector change");
	spinlock_unlock_irqrestore(&fw->lock, flags);
unbind:
	stop = rpmsg_device_unregister(&fw->rpdev);
	if (!r)
		r = stop;
stop_monitor:
	stop = dwc3_stop_connector_monitor(&f->host);
	if (!r)
		r = stop;
stop_worker:
	flags = spinlock_lock_irqsave(&fw->lock);
	fw->stopping = true;
	spinlock_unlock_irqrestore(&fw->lock, flags);
	complete_all(&fw->event);
	do {
		stop = task_join(fw->worker, NULL);
	} while (stop == EINTR);
	if (stop)
		return stop;
free:
	free(fw);
	return r;
}

static int route_reset_timeout(struct route_fixture *f)
{
	u64 start = timer_read_milliseconds();
	int r;

	f->soft_reset_healthy = false;
	f->dwc_regs[DWC3_DCTL / 4] = DWC3_DCTL_RUN_STOP;
	r = dwc3_device_soft_reset(&f->dwc_dev, f->gadget.base, f->gadget.length,
				   &f->gadget);
	check(r == ETIMEDOUT, "DWC3 reset reports ETIMEDOUT when the core stays set");
	check(f->soft_reset_writes == 1 &&
	      (f->dwc_regs[DWC3_DCTL / 4] & DWC3_DCTL_CSFTRST),
	      "DWC3 reset timeout leaves CSFTRST asserted");
	check(timer_read_milliseconds() - start >= 180,
	      "DWC3 reset timeout uses the normal poll budget");
	f->soft_reset_healthy = true;
	return r == ETIMEDOUT ? 0 : r;
}

static void route_transfer_done(usb_ep *ep, usb_request *request)
{
	dwc3_ep *dep = dwc3_ep_from_usb(ep);
	unsigned int *status = request->context;

	*status = request->status;
	if ((dwc3_readl(dep->gadget, DWC3_DCFG) & DWC3_DCFG_SPEED_MASK) !=
	    DWC3_DCFG_HIGHSPEED)
		*status = EPROTO;
}

static void route_replug(struct route_fixture *f)
{
	dwc3_gadget *g = &f->gadget;
	dwc3_ep *ep = &g->eps[2];
	unsigned int completion_status = 0;
	dwc3_request request = {
		.request = {
			.ep = &ep->ep, .complete = route_transfer_done,
			.context = &completion_status, .allocated = true, .queued = true,
		},
	};
	unsigned int starts = f->starts;

	g->ss_fallback = true;
	g->connected = false;
	dwc3_program_dcfg_locked(g);
	dwc3_device_event(g, DWC3_DEVICE_EVENT_DISCONNECT, 0);
	check(!g->ss_fallback && f->starts == starts + 1 &&
	      (dwc3_readl(g, DWC3_DCFG) & DWC3_DCFG_SPEED_MASK) == DWC3_DCFG_SUPERSPEED_PLUS,
	      "detach before enumeration restores the configured speed");
	starts = f->starts;
	g->ss_fallback = true;
	dwc3_program_dcfg_locked(g);
	for (unsigned int i = 0; i < 3; i++) {
		dwc3_device_event(g, DWC3_DEVICE_EVENT_RESET, 0);
		f->dwc_regs[DWC3_DSTS / 4] = DWC3_DSTS_HIGHSPEED;
		dwc3_device_event(g, DWC3_DEVICE_EVENT_CONNECT_DONE, 0);
	}
	check(g->ss_fallback && g->gadget.max_speed == USB_SPEED_SUPER_PLUS && f->starts == starts &&
	      (f->dwc_regs[DWC3_DCFG / 4] & DWC3_DCFG_SPEED_MASK) == DWC3_DCFG_HIGHSPEED,
	      "HS-only cable keeps one fallback through repeated bus resets");

	g->num_eps = 3;
	ep->gadget = g;
	ep->physical = 2;
	ep->ep.gadget = &g->gadget;
	ep->active = &request;
	ep->transfer_started = true;
	ep->resource_index = 1;
	dwc3_device_event(g, DWC3_DEVICE_EVENT_RESET, 0);
	check(completion_status == ECONNRESET && g->ss_fallback && f->starts == starts,
	      "bus reset retires active data without changing the fallback speed");
	ep->active = &request;
	request.request.queued = true;
	completion_status = 0;
	g->gadget.controller_data = g;
	dwc3_gadget_ops.vbus_session(&g->gadget, true);
	dwc3_gadget_ops.vbus_session(&g->gadget, false);
	check(g->ss_fallback && f->starts == starts && !completion_status,
	      "VBUS low cannot re-arm SuperSpeed before disconnect retires data");
	dwc3_device_event(g, DWC3_DEVICE_EVENT_DISCONNECT, 0);
	check(completion_status == ESHUTDOWN && !g->ss_fallback && f->starts == starts + 1,
	      "disconnect re-arms SuperSpeed after request giveback");
	dwc3_gadget_ops.vbus_session(&g->gadget, true);
	f->dwc_regs[DWC3_DSTS / 4] = DWC3_DSTS_SUPERSPEED_PLUS;
	dwc3_device_event(g, DWC3_DEVICE_EVENT_CONNECT_DONE, 0);
	check(g->connected && !g->ss_fallback && g->gadget.max_speed == USB_SPEED_SUPER_PLUS &&
	      g->gadget.speed == USB_SPEED_SUPER_PLUS && f->starts == starts + 1 &&
	      (f->dwc_regs[DWC3_DCFG / 4] & DWC3_DCFG_SPEED_MASK) == DWC3_DCFG_SUPERSPEED_PLUS,
	      "physical replug restores SSP DCFG once after an enumerated HS fallback");
	g->ss_fallback = true;
	dwc3_program_dcfg_locked(g);
	ep->active = &request;
	request.request.queued = true;
	completion_status = 0;
	dwc3_device_event(g, DWC3_DEVICE_EVENT_DISCONNECT, 0);
	dwc3_gadget_ops.vbus_session(&g->gadget, false);
	check(completion_status == ESHUTDOWN && !g->ss_fallback && f->starts == starts + 2,
	      "disconnect before VBUS low retires data and re-arms SuperSpeed once");
}

static void route_failed_transition(struct route_fixture *f)
{
	unsigned int generation = f->host.orientation_generations[1];
	int r;

	f->host.resources.mode_set = false;
	f->fail_mode = true;
	r = dwc3_refresh_orientation(&f->host);
	check(r == EIO && f->host.gadget_active && f->gadget.running &&
	      lane_select(f) == (SW_PORTSELECT_MUX | SW_PORTSELECT_VAL) &&
	      f->host.orientation_generations[1] == generation,
	      "failed role entry restarts the gadget on the old PHY lanes");
	r = dwc3_refresh_orientation(&f->host);
	check(!r && f->host.gadget_active && lane_select(f) == SW_PORTSELECT_MUX &&
	      f->host.orientation_generations[1] != generation,
	      "role retry applies the uncommitted orientation");
}

static int qcom_typec_route_run(enum route_case test)
{
	struct route_fixture *f = zalloc(sizeof(*f));
	const driver *glink_driver = NULL, *qmp_driver = NULL;
	phy *usb3;
	int r, stop;
	bool probed = false, qmp_ready = false;

	if (!f)
		return ENOMEM;
	passed = failed = 0;
	if ((r = route_tree(f, test)) != 0)
		goto out;
	if (test == ROUTE_COLD || test == ROUTE_DIRECT)
		f->gpio_value = 1;
	set_dev(f, &f->glink, "/glink", "route-fixture-glink");
	set_dev(f, &f->qmp_dev, "/phy", "route-fixture-qmp");
	set_dev(f, &f->resources, "/resources", "route-fixture-resources");
	set_dev(f, &f->usb2_dev, "/usb2", "route-fixture-usb2");
	set_dev(f, &f->dwc_dev, "/usb/dwc3", "route-fixture-dwc3");
	set_dev(f, &f->role_dev, "/role", "route-fixture-role");
	set_dev(f, &f->switch_dev, "/switch", "route-fixture-switch");
	set_dev(f, &f->role_ucsi_dev, "/role-glink", "route-fixture-role-ucsi");
	if (test == ROUTE_UCSI_REG) {
		if ((r = route_register_resources(f)) != 0)
			goto out;
		f->ucsi.dev = &f->glink;
		r = pmic_ucsi_parse_ports(&f->ucsi);
		check(!r && f->ucsi.ports[0].active && f->ucsi.ports[1].active,
		      "two connectors with reg 0 and 1 are both parsed");
		if (!r && f->ucsi.ports[0].active && f->ucsi.ports[1].active) {
			f->gpio_value = 0;
			r = pmic_ucsi_get_orientation_gpio(&f->ucsi, &f->ucsi.ports[0]);
			if (!r)
				r = pmic_ucsi_get_orientation_gpio(&f->ucsi, &f->ucsi.ports[1]);
			check(!r && f->ucsi.ports[0].orientation_gpio &&
			      f->ucsi.ports[1].orientation_gpio,
			      "shared orientation-gpios array resolves for both connectors");
			if (!r && f->ucsi.ports[0].orientation_gpio && f->ucsi.ports[1].orientation_gpio)
				check(gpiod_get_value(f->ucsi.ports[0].orientation_gpio) == 0 &&
				      gpiod_get_value(f->ucsi.ports[1].orientation_gpio) == 1,
				      "shared array is indexed by connector reg (entry 0 and entry 1)");
		}
		goto out;
	}
	glink_driver = driver_find_by_node(f->tree, f->glink.of.node, &f->glink.of.match);
	qmp_driver = driver_find_by_node(f->tree, f->qmp_dev.of.node, &f->qmp_dev.of.match);
	if (!glink_driver || !qmp_driver || !(f->glink.data = zalloc(glink_driver->data_size))) {
		r = ENODEV;
		goto out;
	}
	r = glink_driver->probe(&f->glink);
	probed = !r;
	check(probed && power_supply_find_by_name("qcom-battmgr-bat"),
	      "PMIC GLINK keeps UCSI and battery available without a QMP supplier");
	check(route_role_order(f), "UCSI applies known status orientation before the data role");
	if (test == ROUTE_STATUS && probed) {
		r = glink_driver->remove(&f->glink);
		if (r)
			goto out;
		probed = false;
	}
	if ((r = route_register_resources(f)) != 0)
		goto out;
	f->qmp_mem = (device_mem) {
		.base = (uintptr_t)f->phy_regs, .length = sizeof(f->phy_regs),
	};
	f->qmp_dev.res = &f->qmp_mem;
	f->qmp_dev.data = &f->qmp;
	r = qmp_driver->probe(&f->qmp_dev);
	check(!r && f->qmp.usb_lane.usb_orientation_events,
	      "downstream QMP probe registers its actual orientation provider");
	if (r)
		goto out;
	qmp_ready = true;
	usb3 = &f->qmp.usb_lane;
	if (route_gpio_case(test) || route_ps_case(test)) {
		f->ucsi.dev = &f->glink;
		f->ucsi.version = 0x0110;
		if ((r = pmic_ucsi_parse_ports(&f->ucsi)) != 0 ||
		    (r = phy_init(usb3)) != 0 || (r = phy_power_on(usb3)) != 0 ||
		    (r = prepare_controller(f)) != 0)
			goto out;
		if (route_gpio_case(test)) {
			r = send_status(f, 0);
			check(!r && !dwc3_refresh_orientation(&f->host) &&
			      f->reads == 1 && lane_select(f) == SW_PORTSELECT_MUX &&
			      !f->gadget.ss_fallback &&
			      (f->dwc_regs[DWC3_DCFG / 4] & DWC3_DCFG_SPEED_MASK) == DWC3_DCFG_SUPERSPEED_PLUS,
			      "qcom,ucsi gpios normal polarity selects lane A at SuperSpeed+");
			r = send_status(f, 1);
			check(!r && !dwc3_refresh_orientation(&f->host) &&
			      lane_select(f) == (SW_PORTSELECT_MUX | SW_PORTSELECT_VAL) &&
			      !f->gadget.ss_fallback &&
			      (f->dwc_regs[DWC3_DCFG / 4] & DWC3_DCFG_SPEED_MASK) == DWC3_DCFG_SUPERSPEED_PLUS,
			      "qcom,ucsi gpios reverse polarity selects lane B at SuperSpeed+");
			r = send_status(f, 0);
			check(!r && !dwc3_refresh_orientation(&f->host) &&
			      lane_select(f) == SW_PORTSELECT_MUX &&
			      !f->gadget.ss_fallback &&
			      (f->dwc_regs[DWC3_DCFG / 4] & DWC3_DCFG_SPEED_MASK) == DWC3_DCFG_SUPERSPEED_PLUS,
			      "qcom,ucsi gpios flip back restores lane A at SuperSpeed+");
		} else {
			check(f->pinctrl_applied == 1,
			      "QMP default pinctrl state is applied at probe");
			if (test == ROUTE_HW_PORTSELECT_NOFUNC) {
				check(lane_select(f) == SW_PORTSELECT_MUX,
				      "default pinctrl state without a port-select function keeps software lane select");
				r = send_status(f, 0);
				check(!r && !dwc3_refresh_orientation(&f->host) &&
				      lane_select(f) == SW_PORTSELECT_MUX,
				      "UCSI 1.10 without GPIO keeps software lane select when pinctrl lacks port-select");
				goto out;
			}
			check(lane_select(f) == 0,
			      "default pinctrl state muxing usb_phy keeps hardware portselect when orientation is unknown");
			r = send_status(f, 0);
			check(!r && !dwc3_refresh_orientation(&f->host) &&
			      lane_select(f) == 0 && !f->reads,
			      "UCSI 1.10 without GPIO preserves hardware portselect");
			check(!qmp_combo_typec_switch_set_port(f->qmp.typec_sw, true, TYPEC_ORIENTATION_NORMAL) &&
			      !dwc3_refresh_orientation(&f->host) &&
			      lane_select(f) == SW_PORTSELECT_MUX,
			      "explicit normal orientation overrides hardware portselect to lane A");
			check(!qmp_combo_typec_switch_set_port(f->qmp.typec_sw, true, TYPEC_ORIENTATION_REVERSE) &&
			      !dwc3_refresh_orientation(&f->host) &&
			      lane_select(f) == (SW_PORTSELECT_MUX | SW_PORTSELECT_VAL),
			      "explicit reverse orientation overrides hardware portselect to lane B");
			check(!qmp_combo_typec_switch_set_port(f->qmp.typec_sw, false, TYPEC_ORIENTATION_NONE) &&
			      !dwc3_refresh_orientation(&f->host) &&
			      lane_select(f) == 0,
			      "detach restores hardware portselect on pinctrl-backed QMP PHY");
		}
		goto out;
	}
	if (test != ROUTE_STATUS) {
		if ((r = phy_init(usb3)) != 0 || (r = phy_power_on(usb3)) != 0 ||
		    (r = prepare_controller(f)) != 0)
			goto out;
		if (test == ROUTE_TIMEOUT)
			r = route_reset_timeout(f);
		else
			r = route_cold_firmware(f, test);
		if (!r && test == ROUTE_COLD)
			route_replug(f);
		goto out;
	}
	f->ucsi.dev = &f->glink;
	f->ucsi.version = 0x0110;
	if ((r = pmic_ucsi_parse_ports(&f->ucsi)) != 0 ||
	    (r = send_status(f, 0)) != 0 ||
	    (r = phy_init(usb3)) != 0 || (r = phy_power_on(usb3)) != 0 ||
	    (r = prepare_controller(f)) != 0)
		goto out;
	check(f->reads == 1 && lane_select(f) == SW_PORTSELECT_MUX,
	      "UCSI 1.10 reads the vendor GPIO and retains normal lane A");

	f->asserts = 0;
	r = send_status(f, 1) ?: send_status(f, 0) ?: send_status(f, 1);
	check(!r && lane_select(f) == SW_PORTSELECT_MUX && !f->asserts && !f->resets_while_running,
	      "orientation burst cannot reset a running DWC3 before quiesce");
	if (r)
		goto out;
	f->inject = true;
	if ((r = dwc3_start_connector_monitor(&f->host)) != 0)
		goto out;
	r = wait_for_completion_timeout(&f->restarted, 3000);
	stop = dwc3_stop_connector_monitor(&f->host);
	if (stop)
		return stop;
	check(!r && f->starts == 1 && f->asserts == 2 && !f->resets_while_running &&
	      f->lane_at_start == (SW_PORTSELECT_MUX | SW_PORTSELECT_VAL),
	      "DWC3 monitor quiesces then applies only the latest lane and reconnects once");
	check(!r && !f->inject && !f->restart_event_error &&
	      f->restart_before == (SW_PORTSELECT_MUX | SW_PORTSELECT_VAL) &&
	      f->restart_after == f->restart_before && f->reads == 5 &&
	      !f->gadget.ss_fallback && f->gadget.running &&
	      (f->dwc_regs[DWC3_DCFG / 4] & DWC3_DCFG_SPEED_MASK) == DWC3_DCFG_SUPERSPEED_PLUS,
	      "UCSI 1.10 GPIO flip during DWC3 restart stays queued while SuperSpeed reconnects");
	if (!r && test == ROUTE_STATUS) {
		route_failed_transition(f);
		f->gadget.ss_fallback = true;
		dwc3_program_dcfg_locked(&f->gadget);
		pmic_ucsi_disconnect_all(&f->ucsi);
		check(!dwc3_refresh_orientation(&f->host) && !f->gadget.ss_fallback,
		      "late UCSI detach without orientation re-arms SuperSpeed");
	}
out:
	if (f->gadget.active) {
		stop = dwc3_gadget_deactivate(&f->gadget);
		if (stop)
			return stop;
	}
	if (f->usb2_provider.registered)
		(void)phy_provider_unregister(&f->usb2_provider);
	pmic_ucsi_put_ports(&f->ucsi);
	pmic_ucsi_put_ports(&f->role_ucsi);
	if (f->orientation_switch)
		typec_switch_unregister(f->orientation_switch);
	if (f->role_switch)
		usb_role_switch_unregister(f->role_switch);
	if (probed)
		(void)glink_driver->remove(&f->glink);
	if (qmp_ready) {
		phy_power_off(&f->qmp.usb_lane);
		phy_exit(&f->qmp.usb_lane);
		(void)qmp_driver->remove(&f->qmp_dev);
	}
	if (f->domain) {
		(void)irq_domain_dispose_mappings(f->domain);
		(void)irq_domain_remove(f->domain);
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(f->rails); i++)
		if (f->rails[i])
			(void)regulator_unregister(f->rails[i]);
	if (f->reset.registered)
		(void)reset_controller_unregister(&f->reset);
	if (f->clock_provider.registered)
		(void)clk_provider_unregister(&f->clock_provider);
	if (f->clock_registered)
		(void)clk_hw_unregister(f->clock);
	if (f->gpio.registered)
		(void)gpiochip_remove(&f->gpio);
	if (f->pinctrl)
		(void)pinctrl_unregister(f->pinctrl);
	free(f->glink.data);
	free(f);
	if (r)
		log_error("route fixture failed: %s", strerror(r));
	log_info("Qualcomm Type-C %s self test: %u passed, %u failed",
		 test == ROUTE_DIRECT ? "direct GPIO startup" :
		 test == ROUTE_ALTMODE ? "altmode fallback" :
		 test == ROUTE_UCSI_GPIO ? "UCSI child GPIO" :
		 test == ROUTE_UCSI_REG ? "UCSI reg-indexed GPIO" :
		 test == ROUTE_CONN_ORIENT ? "connector orientation GPIO" :
		 test == ROUTE_UCSI_ORIENT ? "UCSI child orientation GPIO" :
		 test == ROUTE_HW_PORTSELECT_NOFUNC ? "pinctrl without portselect" :
		 test == ROUTE_HW_PORTSELECT ? "hardware portselect" :
		 test == ROUTE_HW_PORTSELECT_UNNAMED ? "unnamed pinctrl portselect" :
		 test == ROUTE_COLD ? "cold attach and replug" : "route", passed, failed);
	return r ?: (failed ? EIO : 0);
}

static int qcom_typec_route_selftest(void)
{
	return qcom_typec_route_run(ROUTE_STATUS);
}

static int qcom_typec_cold_selftest(void)
{
	return qcom_typec_route_run(ROUTE_COLD);
}

static int qcom_typec_direct_selftest(void)
{
	return qcom_typec_route_run(ROUTE_DIRECT);
}

static int qcom_typec_altmode_selftest(void)
{
	return qcom_typec_route_run(ROUTE_ALTMODE);
}

static int qcom_typec_reset_timeout_selftest(void)
{
	return qcom_typec_route_run(ROUTE_TIMEOUT);
}

static int qcom_typec_ucsi_gpio_selftest(void)
{
	return qcom_typec_route_run(ROUTE_UCSI_GPIO);
}

static int qcom_typec_hw_portselect_selftest(void)
{
	return qcom_typec_route_run(ROUTE_HW_PORTSELECT);
}

static int qcom_typec_ucsi_reg_selftest(void)
{
	return qcom_typec_route_run(ROUTE_UCSI_REG);
}

static int qcom_typec_conn_orient_selftest(void)
{
	return qcom_typec_route_run(ROUTE_CONN_ORIENT);
}

static int qcom_typec_ucsi_orient_selftest(void)
{
	return qcom_typec_route_run(ROUTE_UCSI_ORIENT);
}

static int qcom_typec_hw_portselect_unnamed_selftest(void)
{
	return qcom_typec_route_run(ROUTE_HW_PORTSELECT_UNNAMED);
}

static int qcom_typec_hw_portselect_nofunc_selftest(void)
{
	return qcom_typec_route_run(ROUTE_HW_PORTSELECT_NOFUNC);
}

REGISTER_DRIVER_SELFTEST(qcom_typec_route, "qcom-typec-route", "Qualcomm Type-C route self test",
			 qcom_typec_route_selftest, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_cold, "qcom-typec-cold", "Qualcomm Type-C cold attach and replug",
			 qcom_typec_cold_selftest, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_direct, "qcom-typec-direct", "Qualcomm Type-C direct GPIO startup",
			 qcom_typec_direct_selftest, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_altmode, "qcom-typec-altmode", "Qualcomm Type-C altmode fallback",
			 qcom_typec_altmode_selftest, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_reset_timeout, "qcom-typec-reset-timeout",
			 "Qualcomm Type-C DWC3 reset timeout", qcom_typec_reset_timeout_selftest,
			 SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_ucsi_gpio, "qcom-typec-ucsi-gpio",
			 "Qualcomm Type-C UCSI child GPIO orientation",
			 qcom_typec_ucsi_gpio_selftest, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_hw_portselect, "qcom-typec-hw-portselect",
			 "Qualcomm Type-C hardware portselect fallback",
			 qcom_typec_hw_portselect_selftest, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_conn_orient, "qcom-typec-conn-orient",
			 "Qualcomm Type-C connector node orientation GPIO",
			 qcom_typec_conn_orient_selftest, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_ucsi_orient, "qcom-typec-ucsi-orient",
			 "Qualcomm Type-C UCSI child orientation-gpios",
			 qcom_typec_ucsi_orient_selftest, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_hw_portselect_nofunc, "qcom-typec-hw-portselect-nofunc",
			 "Qualcomm Type-C default pinctrl without portselect function",
			 qcom_typec_hw_portselect_nofunc_selftest, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_ucsi_reg, "qcom-typec-ucsi-reg",
			 "Qualcomm Type-C shared orientation array indexed by connector reg",
			 qcom_typec_ucsi_reg_selftest, SELFTEST_DEFAULT);
REGISTER_DRIVER_SELFTEST(qcom_typec_hw_portselect_unnamed, "qcom-typec-hw-portselect-unnamed",
			 "Qualcomm Type-C hardware portselect from an unnamed pinctrl-0",
			 qcom_typec_hw_portselect_unnamed_selftest, SELFTEST_DEFAULT);
