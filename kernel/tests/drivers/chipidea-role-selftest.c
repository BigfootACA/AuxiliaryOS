// SPDX-License-Identifier: LGPL-3.0-or-later
/* ChipIdea role transitions, connector follow-up and VBUS ordering. */
#define TAG "chipidea-role-test"
#include "../../drivers/usb/chipidea/ci.h"
#include <kernel/tests/selftest.h>
#include <stdio.h>
#include <libfdt.h>
#include <kernel/core/of.h>

#define ROLE_EVENTS 32
#define FDT_SIZE 4096
#define PROVIDER_PHANDLE 0x20U

enum role_event {
	EV_DEV_START,
	EV_DEV_STOP,
	EV_HOST_START,
	EV_HOST_STOP,
	EV_VBUS_ON,
	EV_VBUS_OFF,
};

struct role_case {
	ci_role role;
	unsigned int events[ROLE_EVENTS];
	unsigned int event_count;
	int fail_host;
	int fail_device;
	int fail_vbus;
	bool defer_device;
	bool host_up;
	bool device_up;
	bool vbus_on;
};

struct role_switch_state {
	usb_role role;
};

static unsigned int passed, failed, case_number;

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: case %u: %s", case_number, message);
	}
}

static void event(struct role_case *c, enum role_event value)
{
	if (c->event_count < ROLE_EVENTS)
		c->events[c->event_count++] = (unsigned int)value;
}

static int case_start_host(void *context)
{
	struct role_case *c = context;

	event(c, EV_HOST_START);
	if (c->fail_host)
		return c->fail_host;
	c->host_up = true;
	return 0;
}

static int case_stop_host(void *context)
{
	struct role_case *c = context;

	event(c, EV_HOST_STOP);
	c->host_up = false;
	return 0;
}

static int case_start_device(void *context)
{
	struct role_case *c = context;

	event(c, EV_DEV_START);
	if (c->defer_device) {
		c->defer_device = false;
		c->role.phy_deferred = true;
		return EPROBE_DEFER;
	}
	if (c->fail_device)
		return c->fail_device;
	c->device_up = true;
	return 0;
}

static int case_stop_device(void *context)
{
	struct role_case *c = context;

	event(c, EV_DEV_STOP);
	c->device_up = false;
	return 0;
}

static int case_set_vbus(void *context, bool on)
{
	struct role_case *c = context;

	event(c, on ? EV_VBUS_ON : EV_VBUS_OFF);
	if (on && c->fail_vbus)
		return c->fail_vbus;
	c->vbus_on = on;
	return 0;
}

static const ci_role_ops case_ops = {
	.start_host = case_start_host,
	.stop_host = case_stop_host,
	.start_device = case_start_device,
	.stop_device = case_stop_device,
	.set_vbus = case_set_vbus,
};

static void case_init(struct role_case *c, struct device *dev)
{
	memzero(c, sizeof(*c));
	ci_role_init(&c->role, dev, c, &case_ops);
}

static bool events_are(const struct role_case *c, const unsigned int *events,
		       unsigned int count)
{
	unsigned int i;

	if (c->event_count != count)
		return false;
	for (i = 0; i < count; i++)
		if (c->events[i] != events[i])
			return false;
	return true;
}

static void expect_events(struct role_case *c, const char *message,
			  const unsigned int *events, unsigned int count)
{
	check(events_are(c, events, count), message);
	c->event_count = 0;
}

static void transitions_case(void)
{
	static const unsigned int device_start[] = {EV_DEV_START};
	static const unsigned int device_stop[] = {EV_DEV_STOP};
	static const unsigned int host_start[] = {EV_VBUS_ON, EV_HOST_START};
	static const unsigned int host_stop[] = {EV_HOST_STOP, EV_VBUS_OFF};
	static const unsigned int to_device[] = {
		EV_HOST_STOP, EV_VBUS_OFF, EV_DEV_START,
	};
	static const unsigned int to_host[] = {
		EV_DEV_STOP, EV_VBUS_ON, EV_HOST_START,
	};
	struct role_case c;

	case_number++;
	case_init(&c, NULL);
	check(ci_role_apply(&c.role, USB_ROLE_DEVICE) == 0 &&
	      ci_role_active(&c.role) == USB_ROLE_DEVICE && c.device_up,
	      "start the device role from none");
	expect_events(&c, "none to device ordering", device_start,
		      ARRAY_SIZE(device_start));
	check(ci_role_apply(&c.role, USB_ROLE_NONE) == 0 &&
	      ci_role_active(&c.role) == USB_ROLE_NONE && !c.device_up,
	      "tear the device role down to none");
	expect_events(&c, "device to none ordering", device_stop,
		      ARRAY_SIZE(device_stop));
	check(ci_role_apply(&c.role, USB_ROLE_HOST) == 0 &&
	      ci_role_active(&c.role) == USB_ROLE_HOST &&
	      c.host_up && !c.device_up && c.vbus_on,
	      "start host with VBUS before EHCI");
	expect_events(&c, "host start ordering", host_start, ARRAY_SIZE(host_start));
	check(ci_role_apply(&c.role, USB_ROLE_DEVICE) == 0 &&
	      ci_role_active(&c.role) == USB_ROLE_DEVICE &&
	      !c.host_up && c.device_up && !c.vbus_on,
	      "retire host and VBUS before starting the gadget");
	expect_events(&c, "host to device ordering", to_device,
		      ARRAY_SIZE(to_device));
	check(ci_role_apply(&c.role, USB_ROLE_HOST) == 0 &&
	      ci_role_active(&c.role) == USB_ROLE_HOST,
	      "return from device to host");
	expect_events(&c, "device to host ordering", to_host,
		      ARRAY_SIZE(to_host));
	check(ci_role_apply(&c.role, USB_ROLE_NONE) == 0 &&
	      ci_role_active(&c.role) == USB_ROLE_NONE &&
	      !c.host_up && !c.vbus_on,
	      "tear the host role down to none");
	expect_events(&c, "host to none ordering", host_stop,
		      ARRAY_SIZE(host_stop));
}

static void idempotent_case(void)
{
	struct role_case c;

	case_number++;
	case_init(&c, NULL);
	check(ci_role_apply(&c.role, USB_ROLE_DEVICE) == 0,
	      "start the device role");
	c.event_count = 0;
	check(ci_role_apply(&c.role, USB_ROLE_DEVICE) == 0 &&
	      c.event_count == 0 && c.device_up,
	      "repeat an active device request without touching hardware");
	check(ci_role_apply(&c.role, USB_ROLE_HOST) == 0,
	      "start the host role");
	c.event_count = 0;
	check(ci_role_apply(&c.role, USB_ROLE_HOST) == 0 &&
	      c.event_count == 0 && c.host_up && c.vbus_on,
	      "repeat an active host request without touching hardware");
	check(ci_role_apply(&c.role, USB_ROLE_NONE) == 0,
	      "clear the host role");
	c.event_count = 0;
	check(ci_role_apply(&c.role, USB_ROLE_NONE) == 0 &&
	      c.event_count == 0,
	      "repeat an idle request without touching hardware");
}

static int set_extcon(fdt tree, int consumer)
{
	return fdt_setprop_u32(tree, consumer, "extcon", PROVIDER_PHANDLE);
}

static int build_fdt(void *storage, size_t size, int *consumer, int *provider)
{
	fdt tree = storage;
	int root;

	if (fdt_create_empty_tree(tree, (int)size) < 0)
		return EIO;
	root = of_path_offset(tree, "/");
	if (root < 0)
		return EIO;
	if (fdt_add_subnode(tree, root, "usb@1000") < 0)
		return EIO;
	if (fdt_add_subnode(tree, root, "connector") < 0)
		return EIO;
	*provider = of_path_offset(tree, "/connector");
	if (*provider < 0)
		return EIO;
	if (fdt_setprop_u32(tree, *provider, "phandle",
			    PROVIDER_PHANDLE) < 0)
		return EIO;
	*consumer = of_path_offset(tree, "/usb@1000");
	if (*consumer < 0)
		return EIO;
	if (fdt_setprop_string(tree, *consumer, "compatible",
			       "qcom,ci-hdrc") < 0)
		return EIO;
	return set_extcon(tree, *consumer);
}

static void remove_prop(fdt tree, int node, const char *name)
{
	if (fdt_getprop(tree, node, name, NULL))
		(void)fdt_delprop(tree, node, name);
}

static void initial_role_case(void)
{
	usb_role role;
	bool dynamic, legacy;
	fdt holder;
	fdt tree;
	void *storage;
	struct device dev = {.status = DEVICE_STARTED};
	int consumer, provider;

	case_number++;
	storage = zalloc(FDT_SIZE);
	if (!storage) {
		check(false, "allocate role FDT storage");
		return;
	}
	tree = storage;
	if (build_fdt(storage, FDT_SIZE, &consumer, &provider)) {
		check(false, "build the role FDT");
		goto out;
	}
	holder = tree;
	dev.of = (of_node) { .fdt = &holder, .node = consumer };
	remove_prop(tree, consumer, "extcon");
	check(ci_role_initial(&dev, &role, &dynamic, &legacy) == 0 &&
	      role == USB_ROLE_DEVICE && !dynamic && !legacy,
	      "default an unconfigured controller to device without a connector");
	if (fdt_setprop_string(tree, consumer, "dr_mode", "host") < 0)
		goto malformed;
	check(ci_role_initial(&dev, &role, &dynamic, &legacy) == 0 &&
	      role == USB_ROLE_HOST && !dynamic && !legacy,
	      "honor a fixed host dr_mode");
	check(fdt_setprop_string(tree, consumer, "dr_mode", "peripheral") == 0 &&
	      ci_role_initial(&dev, &role, &dynamic, &legacy) == 0 &&
	      role == USB_ROLE_DEVICE && !dynamic && !legacy,
	      "honor a fixed peripheral dr_mode");
	check(fdt_setprop_string(tree, consumer, "dr_mode", "otg") == 0 &&
	      ci_role_initial(&dev, &role, &dynamic, &legacy) == 0 &&
	      role == USB_ROLE_DEVICE && !dynamic && !legacy,
	      "keep a connector-less OTG port in device mode");
	remove_prop(tree, consumer, "dr_mode");
	if (fdt_setprop(tree, consumer, "usb-role-switch", NULL, 0) < 0)
		goto malformed;
	check(ci_role_initial(&dev, &role, &dynamic, &legacy) == 0 &&
	      role == USB_ROLE_DEVICE && dynamic && !legacy,
	      "expose a usb-role-switch provider with its device default");
	check(fdt_setprop_string(tree, consumer, "role-switch-default-mode",
				 "host") == 0 &&
	      ci_role_initial(&dev, &role, &dynamic, &legacy) == 0 &&
	      role == USB_ROLE_HOST && dynamic && !legacy,
	      "honor role-switch-default-mode host");
	if (fdt_setprop_string(tree, consumer, "role-switch-default-mode",
			       "bogus") < 0)
		goto malformed;
	check(ci_role_initial(&dev, &role, &dynamic, &legacy) == EINVAL,
	      "reject an unknown role-switch default mode");
	remove_prop(tree, consumer, "usb-role-switch");
	remove_prop(tree, consumer, "role-switch-default-mode");
	if (set_extcon(tree, consumer) < 0)
		goto malformed;
	check(ci_role_initial(&dev, &role, &dynamic, &legacy) == 0 &&
	      role == USB_ROLE_DEVICE && dynamic && legacy,
	      "treat an extcon phandle as a legacy dynamic connector");
	{
		struct role_case c;

		case_init(&c, &dev);
		check(ci_role_attach_connector(&c.role) == EPROBE_DEFER &&
		      !c.role.connector,
		      "keep the default role when a connector is absent");
		c.event_count = 0;
		check(ci_role_poll(&c.role) == EPROBE_DEFER &&
		      c.event_count == 0 && ci_role_active(&c.role) == USB_ROLE_NONE,
		      "do not change hardware while the connector is absent");
	}
	goto out;
malformed:
	check(false, "update role properties in the synthetic FDT");
out:
	free(storage);
}

static int provider_set(usb_role_switch *sw, usb_role role)
{
	struct role_switch_state *state = usb_role_switch_get_drvdata(sw);

	if (!state)
		return EINVAL;
	state->role = role;
	return 0;
}

static usb_role provider_get(usb_role_switch *sw)
{
	struct role_switch_state *state = usb_role_switch_get_drvdata(sw);

	return state ? state->role : USB_ROLE_NONE;
}

static void late_provider_case(void)
{
	struct role_switch_state state = {.role = USB_ROLE_HOST};
	usb_role_switch_desc desc = {
		.name = "chipidea-role-provider",
		.set = provider_set,
		.get = provider_get,
		.driver_data = &state,
	};
	struct role_case c;
	struct device provider = {.status = DEVICE_STARTED};
	struct device consumer = {.status = DEVICE_STARTED};
	usb_role_switch *sw = NULL;
	fdt holder;
	fdt tree;
	void *storage;
	int consumer_node, provider_node;

	case_number++;
	storage = zalloc(FDT_SIZE);
	if (!storage) {
		check(false, "allocate late-provider FDT storage");
		return;
	}
	tree = storage;
	if (build_fdt(storage, FDT_SIZE, &consumer_node, &provider_node)) {
		check(false, "build the late-provider FDT");
		goto out;
	}
	holder = tree;
	consumer.of = (of_node) { .fdt = &holder, .node = consumer_node };
	provider.of = (of_node) { .fdt = &holder, .node = provider_node };
	consumer.id[0] = 'r';
	snprintf(provider.id, sizeof(provider.id), "chipidea-role-provider");
	case_init(&c, &consumer);
	c.role.dynamic = true;
	check(ci_role_attach_connector(&c.role) == EPROBE_DEFER,
	      "defer a connector whose provider has not registered yet");
	check(!usb_role_switch_register(&provider, &desc, &sw), "register the late role provider");
	if (!sw)
		goto out;
	check(ci_role_poll(&c.role) == 0 &&
	      ci_role_active(&c.role) == USB_ROLE_HOST && c.host_up && c.vbus_on,
	      "follow a provider that appears after the first poll");
	c.event_count = 0;
	state.role = USB_ROLE_DEVICE;
	check(ci_role_poll(&c.role) == 0 &&
	      ci_role_active(&c.role) == USB_ROLE_DEVICE && c.device_up,
	      "follow a live connector role change");
	expect_events(&c, "provider device transition ordering",
		      (const unsigned int []) {
			      EV_HOST_STOP, EV_VBUS_OFF, EV_DEV_START,
		      }, 3);
	check(ci_role_poll(&c.role) == 0 && c.event_count == 0,
	      "keep a stable connector role without redundant transitions");
	usb_role_switch_put(c.role.connector);
	c.role.connector = NULL;
	usb_role_switch_unregister(sw);
out:
	free(storage);
}

static void deferred_phy_case(void)
{
	static const unsigned int device_start[] = {EV_DEV_START};
	struct role_case c;

	case_number++;
	case_init(&c, NULL);
	c.defer_device = true;
	check(ci_role_apply(&c.role, USB_ROLE_DEVICE) == 0 &&
	      ci_role_active(&c.role) == USB_ROLE_DEVICE &&
	      !c.device_up && c.role.phy_deferred,
	      "keep the device role while its child PHY is deferred");
	expect_events(&c, "deferred device start ordering", device_start,
		      ARRAY_SIZE(device_start));
	check(ci_role_retry_phy(&c.role) == 0 && c.device_up &&
	      !c.role.phy_deferred,
	      "start the gadget once the child PHY has probed");
	expect_events(&c, "retried device start ordering", device_start,
		      ARRAY_SIZE(device_start));
	check(ci_role_retry_phy(&c.role) == 0 && c.event_count == 0 &&
	      c.device_up,
	      "leave a started gadget alone on later retries");
}

static void failed_host_case(void)
{
	static const unsigned int from_none[] = {
		EV_VBUS_ON, EV_HOST_START, EV_HOST_STOP, EV_VBUS_OFF,
	};
	static const unsigned int from_device[] = {
		EV_DEV_STOP, EV_VBUS_ON, EV_HOST_START, EV_HOST_STOP,
		EV_VBUS_OFF, EV_DEV_START,
	};
	struct role_case c;

	case_number++;
	case_init(&c, NULL);
	c.fail_host = EIO;
	check(ci_role_apply(&c.role, USB_ROLE_HOST) == EIO &&
	      ci_role_active(&c.role) == USB_ROLE_NONE &&
	      !c.host_up && !c.vbus_on,
	      "leave none coherent after a failed host start");
	expect_events(&c, "failed host start cleanup", from_none,
		      ARRAY_SIZE(from_none));
	c.fail_host = 0;
	check(ci_role_apply(&c.role, USB_ROLE_DEVICE) == 0,
	      "start device before the rollback test");
	c.event_count = 0;
	c.fail_host = EIO;
	check(ci_role_apply(&c.role, USB_ROLE_HOST) == EIO &&
	      ci_role_active(&c.role) == USB_ROLE_DEVICE &&
	      c.device_up && !c.host_up && !c.vbus_on,
	      "restore the saved device role after a failed host start");
	expect_events(&c, "saved role rollback ordering", from_device,
		      ARRAY_SIZE(from_device));
}

static void failed_device_case(void)
{
	static const unsigned int restore_host[] = {
		EV_HOST_STOP, EV_VBUS_OFF, EV_DEV_START, EV_DEV_STOP,
		EV_VBUS_ON, EV_HOST_START,
	};
	struct role_case c;

	case_number++;
	case_init(&c, NULL);
	check(ci_role_apply(&c.role, USB_ROLE_HOST) == 0,
	      "start host before the gadget failure test");
	c.event_count = 0;
	c.fail_device = EIO;
	check(ci_role_apply(&c.role, USB_ROLE_DEVICE) == EIO &&
	      ci_role_active(&c.role) == USB_ROLE_HOST &&
	      c.host_up && !c.device_up && c.vbus_on,
	      "restore the saved host role after a failed gadget connect");
	expect_events(&c, "failed gadget rollback ordering", restore_host,
		      ARRAY_SIZE(restore_host));
}

static void vbus_failure_case(void)
{
	static const unsigned int only_vbus[] = {EV_VBUS_ON};
	struct role_case c;

	case_number++;
	case_init(&c, NULL);
	c.fail_vbus = EIO;
	check(ci_role_apply(&c.role, USB_ROLE_HOST) == EIO &&
	      ci_role_active(&c.role) == USB_ROLE_NONE &&
	      !c.host_up && !c.vbus_on,
	      "do not start EHCI when VBUS cannot be enabled");
	expect_events(&c, "VBUS failure ordering", only_vbus,
		      ARRAY_SIZE(only_vbus));
}

static void removal_case(void)
{
	static const unsigned int stop_host[] = {EV_HOST_STOP, EV_VBUS_OFF};
	struct role_case c;

	case_number++;
	case_init(&c, NULL);
	check(ci_role_apply(&c.role, USB_ROLE_HOST) == 0,
	      "start host before removal");
	c.event_count = 0;
	check(ci_role_shutdown(&c.role) == 0 &&
	      ci_role_active(&c.role) == USB_ROLE_NONE &&
	      !c.host_up && !c.vbus_on,
	      "shutdown retires the active host and VBUS");
	expect_events(&c, "shutdown ordering", stop_host, ARRAY_SIZE(stop_host));
	c.event_count = 0;
	check(ci_role_apply(&c.role, USB_ROLE_DEVICE) == ESHUTDOWN &&
	      c.event_count == 0 && !c.device_up,
	      "reject a role change racing with removal");
	check(ci_role_shutdown(&c.role) == 0 && c.event_count == 0,
	      "keep removal shutdown idempotent");
}

static void provider_case(void)
{
	struct role_case c;
	struct device dev = {.status = DEVICE_STARTED};
	fdt holder;
	fdt tree;
	void *storage;
	int consumer, provider;

	case_number++;
	storage = zalloc(FDT_SIZE);
	if (!storage) {
		check(false, "allocate provider FDT storage");
		return;
	}
	tree = storage;
	if (build_fdt(storage, FDT_SIZE, &consumer, &provider)) {
		check(false, "build the provider FDT");
		goto out;
	}
	holder = tree;
	snprintf(dev.id, sizeof(dev.id), "chipidea-role-provider");
	dev.of = (of_node) { .fdt = &holder, .node = consumer };
	case_init(&c, &dev);
	check(ci_role_apply(&c.role, USB_ROLE_DEVICE) == 0,
	      "start device before publishing the role switch");
	check(ci_role_register_provider(&c.role) == 0 &&
	      usb_role_switch_get_role(c.role.provider) == USB_ROLE_DEVICE,
	      "publish the active device role");
	c.event_count = 0;
	c.fail_host = EIO;
	check(usb_role_switch_set_role(c.role.provider, USB_ROLE_HOST) == EIO &&
	      usb_role_switch_get_role(c.role.provider) == USB_ROLE_DEVICE &&
	      ci_role_active(&c.role) == USB_ROLE_DEVICE && c.device_up,
	      "publish the saved role instead of a failed request");
	c.fail_host = 0;
	check(usb_role_switch_set_role(c.role.provider, USB_ROLE_HOST) == 0 &&
	      usb_role_switch_get_role(c.role.provider) == USB_ROLE_HOST &&
	      ci_role_active(&c.role) == USB_ROLE_HOST,
	      "publish a successfully activated host role");
	ci_role_unregister_provider(&c.role);
	(void)ci_role_shutdown(&c.role);
out:
	free(storage);
}

static int chipidea_role_selftest(void)
{
	passed = failed = 0;
	case_number = 0;
	transitions_case();
	idempotent_case();
	initial_role_case();
	late_provider_case();
	deferred_phy_case();
	failed_host_case();
	failed_device_case();
	vbus_failure_case();
	removal_case();
	provider_case();
	log_info("ChipIdea role self test done: %u passed, %u failed",
		 passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(chipidea_role, "chipidea-role",
			 "ChipIdea role transitions and VBUS ordering",
			 chipidea_role_selftest, SELFTEST_DEFAULT);
