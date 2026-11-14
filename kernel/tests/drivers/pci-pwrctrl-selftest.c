// SPDX-License-Identifier: LGPL-3.0-or-later
/* RAM controls exercise real generic publication, power rollback and PCI gates. */
#define TAG "pci-pwrctrl-test"
#include <defines.h>
#include <errno.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/pci/pwrctrl.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/pci/pci-internal.h"

enum pwrctrl_test_mode {
	PWRCTRL_NONE,
	PWRCTRL_LATE,
	PWRCTRL_ON_FAIL,
	PWRCTRL_ROLLBACK_FAIL,
	PWRCTRL_DIRECT_REMOVE,
	PWRCTRL_REMOVE_FAIL,
	PWRCTRL_BORROWED,
	PWRCTRL_BAD_BINDING,
	PWRCTRL_PREPARE_FAIL,
	PWRCTRL_PREPARE_ONLY,
	PWRCTRL_ADMISSION_FAIL,
	PWRCTRL_TEST_MODES,
};

struct pwrctrl_test_fixture {
	pci_host_bridge host;
	pci_pwrctrl_group *group;
	uint64_t storage[256];
	void *tree;
	uint8_t config[PCI_CFG_SPACE_SIZE];
	device *host_dev, *controls[2];
	pci_pwrctrl_provider *providers[2];
	int nodes[2], host_node;
	enum pwrctrl_test_mode mode;
	unsigned int checks, failures, reads, writes;
	unsigned int probes, removes, on, off, off_failures;
	int events[32];
	unsigned int event_count;
	unsigned int fail_index;
	bool acquired[2], touched[2], registered;
	int remove_error;
};

struct pwrctrl_test_data {
	struct pwrctrl_test_fixture *test;
	unsigned int index;
};

static struct pwrctrl_test_fixture pwrctrl_fixtures[PWRCTRL_TEST_MODES];
static struct pwrctrl_test_fixture *pwrctrl_active;
static const pci_pwrctrl_driver pwrctrl_test_driver;

#define pwrctrl_check(test, condition, message) do { \
	(test)->checks++; \
	if (!(condition)) { \
		(test)->failures++; \
		log_error("PCI power control self-test: %s", message); \
	} \
} while (0)

static int pwrctrl_test_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			     unsigned int where, unsigned int size, uint32_t *value)
{
	struct pwrctrl_test_fixture *test = host->sysdata;

	test->reads++;
	*value = UINT32_MAX;
	if (test->mode == PWRCTRL_DIRECT_REMOVE && !bus && !devfn &&
	    where + size <= sizeof(test->config)) {
		*value = 0;
		memcpy(value, test->config + where, size);
	}
	return 0;
}

static int pwrctrl_test_write(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			      unsigned int where, unsigned int size, uint32_t value)
{
	struct pwrctrl_test_fixture *test = host->sysdata;

	test->writes++;
	if (test->mode == PWRCTRL_DIRECT_REMOVE && !bus && !devfn &&
	    where + size <= sizeof(test->config) &&
	    !(where >= 0x10 && where < 0x28) && where != 0x30)
		memcpy(test->config + where, &value, size);
	return 0;
}

static int pwrctrl_test_on(pci_pwrctrl_provider *provider)
{
	struct pwrctrl_test_data *data = pci_pwrctrl_get_data(provider);
	struct pwrctrl_test_fixture *test = data->test;
	unsigned int index = data->index;

	test->on++;
	if (test->event_count < ARRAY_SIZE(test->events))
		test->events[test->event_count++] = index + 1;
	pwrctrl_check(test, test->acquired[index] && !test->host.root_bus &&
		       test->host_dev->status == DEVICE_PROBING,
		       "power on uses acquired suppliers during the host probe");
	test->touched[index] = true;
	return index == test->fail_index && (test->mode == PWRCTRL_ON_FAIL ||
			       test->mode == PWRCTRL_ROLLBACK_FAIL) ? EIO : 0;
}

static int pwrctrl_test_off(pci_pwrctrl_provider *provider)
{
	struct pwrctrl_test_data *data = pci_pwrctrl_get_data(provider);
	struct pwrctrl_test_fixture *test = data->test;
	unsigned int index = data->index;

	test->off++;
	if (test->event_count < ARRAY_SIZE(test->events))
		test->events[test->event_count++] = -(int)(index + 1);
	pwrctrl_check(test, test->acquired[index] && !test->host.root_bus,
		       "held supplier leases permit final power off after PCI cleanup");
	if (index == test->fail_index && test->off_failures) {
		test->off_failures--;
		return EBUSY;
	}
	test->touched[index] = false;
	return 0;
}

static const struct pci_pwrctrl_ops pwrctrl_test_ops = {
	.power_on = pwrctrl_test_on,
	.power_off = pwrctrl_test_off,
};

static int pwrctrl_test_control_probe(device *dev)
{
	struct pwrctrl_test_fixture *test = pwrctrl_active;
	struct pwrctrl_test_data *data = dev->data;
	of_node target;
	int r;
	unsigned int index;

	r = pci_pwrctrl_control_target(dev, &target);
	if (r && test->mode == PWRCTRL_BORROWED)
		target = dev->of;
	else if (r)
		return r;
	for (index = 0; index < 2 && target.node != test->nodes[index]; index++)
		;
	if (index == 2)
		return EINVAL;
	data->test = test;
	data->index = index;
	test->controls[index] = dev;
	test->acquired[index] = true;
	test->probes++;
	pwrctrl_check(test, dev->status == DEVICE_PROBING &&
		       dev->parent == test->host_dev->parent &&
		       dev->parent->status == DEVICE_STARTED &&
		       !dev->res && !test->on && !test->off,
		       "platform control uses a real started parent without hardware access");
	return pci_pwrctrl_register(dev, &target, &pwrctrl_test_ops, data,
				    &test->providers[index]);
}

static int pwrctrl_test_control_remove(device *dev)
{
	struct pwrctrl_test_data *data = dev->data;
	struct pwrctrl_test_fixture *test = data->test;
	unsigned int index = data->index;
	int r;

	test->removes++;
	pwrctrl_check(test, !test->touched[index],
		       "backend resources remain until checked power off completes");
	r = pci_pwrctrl_unregister(test->providers[index]);
	if (r)
		return r;
	if (test->remove_error)
		return test->remove_error;
	test->acquired[index] = false;
	return 0;
}

static const driver pwrctrl_test_control_driver = {
	.id = "pci-pwrctrl-test-control",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(struct pwrctrl_test_data),
	.probe = pwrctrl_test_control_probe,
	.remove = pwrctrl_test_control_remove,
};

static int pwrctrl_test_resolve(pci_host_bridge *host, const of_node *requirement,
				of_node *control, device **parent)
{
	of_node copy = *requirement;

	if (pwrctrl_active->mode == PWRCTRL_PREPARE_FAIL &&
	    requirement->node == pwrctrl_active->nodes[pwrctrl_active->fail_index])
		return EPROBE_DEFER;
	if (fdt_node_check_compatible(of_node_get_fdt(&copy), requirement->node,
				      "pci1,1"))
		return ENOENT;
	*control = *requirement;
	*parent = host->dev->parent;
	return 0;
}

static const pci_pwrctrl_driver pwrctrl_test_driver = {
	.control_driver = &pwrctrl_test_control_driver,
	.resolve = pwrctrl_test_resolve,
};

static int pwrctrl_test_release(struct pwrctrl_test_fixture *test)
{
	int r;

	if (test->registered || pci_host_registration_pending(&test->host)) {
		r = pci_unregister_host_bridge(&test->host);
		if (r)
			return r;
		test->registered = false;
	}
	if (test->group) {
		enum pci_pwrctrl_state state = pci_pwrctrl_get_state(test->group);

		if (state == PCI_PWRCTRL_ACTIVE || state == PCI_PWRCTRL_ROLLBACK_PENDING) {
			r = pci_pwrctrl_power_off(test->group);
			if (r)
				return r;
		}
		r = pci_pwrctrl_destroy(test->group);
		if (r)
			return r;
		test->group = NULL;
	}
	return 0;
}

static int pwrctrl_test_host_probe(device *dev)
{
	struct pwrctrl_test_fixture *test = pwrctrl_active;
	int r;

	if (dev != test->host_dev)
		return EINVAL;
	r = pci_pwrctrl_prepare(&test->host, &test->group);
	if (!r && test->mode == PWRCTRL_PREPARE_ONLY) {
		pwrctrl_check(test, !pci_pwrctrl_power_off(test->group) && !test->on &&
			       !test->off &&
			       pci_pwrctrl_get_state(test->group) == PCI_PWRCTRL_UNKNOWN,
			       "resource-ready power-off leaves unknown hardware untouched");
		return pwrctrl_test_release(test);
	}
	if (!r && test->mode == PWRCTRL_ADMISSION_FAIL)
		pwrctrl_check(test,
			       device_unregister(test->controls[1 - test->fail_index]) == EBUSY &&
			       !test->on && !test->off,
			       "supplier removal closes admission after pure prepare");
	if (!r)
		r = pci_pwrctrl_power_on(test->group);
	if (!r) {
		r = pci_register_host_bridge(&test->host);
		test->registered = !r;
	}
	if (r) {
		int cleanup = pwrctrl_test_release(test);

		if (cleanup) {
			dev->remove_pending = true;
			dev->remove_detach_only = false;
		}
		return cleanup ? cleanup : r;
	}
	return 0;
}

static int pwrctrl_test_host_remove(device *dev)
{
	if (dev != pwrctrl_active->host_dev)
		return EINVAL;
	return pwrctrl_test_release(pwrctrl_active);
}

static const driver pwrctrl_test_host_driver = {
	.id = "pci-pwrctrl-test-host",
	.type = DRIVER_BUS,
	.probe = pwrctrl_test_host_probe,
	.remove = pwrctrl_test_host_remove,
};

static int pwrctrl_test_create(struct pwrctrl_test_fixture *test)
{
	int node, supply, r;
	uint32_t identity = 0x7401fffe, class = 0xff000001;

	memcpy(test->config, &identity, sizeof(identity));
	memcpy(test->config + 8, &class, sizeof(class));
	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)))
		return EIO;
	supply = fdt_add_subnode(test->tree, 0, "supply");
	if (supply < 0 || fdt_setprop_u32(test->tree, supply, "phandle", 1))
		return EIO;
	node = fdt_add_subnode(test->tree, 0, "host");
	if (node < 0 || fdt_setprop_u32(test->tree, node, "#address-cells", 3) ||
	    fdt_setprop_u32(test->tree, node, "#size-cells", 2))
		return EIO;
	if (test->mode != PWRCTRL_NONE) {
		for (unsigned int i = 0; i < (test->mode == PWRCTRL_BORROWED ? 1U : 2U); i++) {
			char name[16];
			fdt32_t reg[5] = {cpu_to_fdt32(i << 11), 0, 0, 0, 0};

			snprintf(name, sizeof(name), "control@%u", i);
			node = fdt_add_subnode(test->tree,
					       of_path_offset(test->tree, "/host"), name);
			if (node < 0 ||
			    fdt_setprop_string(test->tree, node, "compatible", "pci1,1") ||
			    fdt_setprop(test->tree, node, "reg", reg, sizeof(reg)) ||
			    fdt_setprop_u32(test->tree, node, "vdd-supply", 1))
				return EIO;
		}
	}
	test->nodes[0] = of_path_offset(test->tree, "/host/control@0");
	test->nodes[1] = of_path_offset(test->tree, "/host/control@1");
	test->host_node = of_path_offset(test->tree, "/host");
	test->fail_index = fdt_first_subnode(test->tree, test->host_node) == test->nodes[0] ? 1 : 0;
	if (test->mode == PWRCTRL_BAD_BINDING &&
	    fdt_setprop_u32(test->tree, test->nodes[0], "vdd-supply", 99))
		return EIO;
	test->host_node = of_path_offset(test->tree, "/host");
	test->host_dev = device_create_by_driver(&pwrctrl_test_host_driver);
	if (!test->host_dev)
		return ENOMEM;
	snprintf(test->host_dev->id, sizeof(test->host_dev->id), "pci-pwrctrl-test-%u", test->mode);
	test->host_dev->of = (of_node) {.fdt = &test->tree, .node = test->host_node};
	test->host.dev = test->host_dev;
	test->host.sysdata = test;
	test->host.of_fdt = test->tree;
	test->host.of_node = test->host_node;
	test->host.domain.number = 0xff80 + test->mode;
	test->host.ops = (struct pci_ops) {.read = pwrctrl_test_read, .write = pwrctrl_test_write};
	r = device_register(drv_system, test->host_dev);
	return r;
}

static int pwrctrl_test_run(enum pwrctrl_test_mode mode)
{
	struct pwrctrl_test_fixture *test = &pwrctrl_fixtures[mode];
	bool driver_registered = false;
	int r;

	if (test->host_dev)
		return EBUSY;
	pwrctrl_active = test;
	test->mode = mode;
	test->off_failures = mode == PWRCTRL_ROLLBACK_FAIL ? 3 : 0;
	r = pwrctrl_test_create(test);
	if (r)
		return r;
	if (mode != PWRCTRL_NONE) {
		int expected = mode == PWRCTRL_BAD_BINDING ? EINVAL : EPROBE_DEFER;

		pwrctrl_check(test, pci_register_host_bridge(&test->host) == expected &&
			       pci_scan_host(&test->host) == expected &&
			       pci_scan_late_endpoints(&test->host) == expected &&
			       !test->reads && !test->writes && !test->host.root_bus,
			       "all scan entries gate an absent required plan before config access");
	}
	if (mode == PWRCTRL_BAD_BINDING)
		goto cleanup;
	if (mode == PWRCTRL_LATE) {
		r = driver_call_probe(test->host_dev);
		pwrctrl_check(test, r == EPROBE_DEFER && !test->group && !test->reads &&
			       test->host_dev->status == DEVICE_DEFERRED &&
			       !test->host_dev->remove_pending,
			       "missing factory cleanly defers and can retry the real host probe");
	}
	if (mode != PWRCTRL_NONE && mode != PWRCTRL_BORROWED) {
		r = pci_pwrctrl_driver_register(&pwrctrl_test_driver);
		if (r)
			goto cleanup;
		driver_registered = true;
	}
	if (mode == PWRCTRL_BORROWED) {
		device *control = device_create_by_driver(&pwrctrl_test_control_driver);

		if (!control) {
			r = ENOMEM;
			goto cleanup;
		}
		snprintf(control->id, sizeof(control->id), "pci-pwrctrl-test-borrowed");
		control->of = (of_node) {.fdt = &test->tree, .node = test->nodes[0]};
		r = device_register(test->host_dev->parent, control);
		if (!r)
			r = driver_call_probe(control);
		if (r)
			goto cleanup;
	}
	r = driver_call_probe(test->host_dev);
	if (mode == PWRCTRL_ON_FAIL) {
		pwrctrl_check(test, r == EIO && !test->group && !test->reads && test->on == 2 &&
			       test->off == 2 && test->events[2] == -test->events[1] &&
			       test->events[3] == -test->events[0] &&
			       !test->acquired[0] && !test->acquired[1],
			       "the failed power-on joins reverse rollback before resource release");
	} else if (mode == PWRCTRL_ROLLBACK_FAIL) {
		pwrctrl_check(test, r == EBUSY && test->group && !test->reads &&
			       test->host_dev->remove_pending &&
			       !test->host_dev->remove_detach_only &&
			       test->acquired[0] && test->acquired[1] &&
			       test->touched[0] && test->touched[1] &&
			       pci_pwrctrl_get_state(test->group) == PCI_PWRCTRL_ROLLBACK_PENDING,
			       "rollback failure retains original suppliers and host ownership");
		pwrctrl_check(test, driver_call_remove(test->host_dev) == EBUSY &&
			       test->group && !test->removes && test->acquired[0],
			       "rollback refusal preserves prerequisite provider ownership");
		test->off_failures = 0;
	} else if (mode == PWRCTRL_PREPARE_FAIL || mode == PWRCTRL_PREPARE_ONLY ||
		   mode == PWRCTRL_ADMISSION_FAIL) {
		int expected = mode == PWRCTRL_PREPARE_FAIL ? EPROBE_DEFER :
			(mode == PWRCTRL_ADMISSION_FAIL ? EBUSY : 0);

		pwrctrl_check(test, r == expected &&
			       !test->group && !test->reads && !test->on && !test->off &&
			       !test->acquired[0] && !test->acquired[1],
			       "pure prepare cleanup releases suppliers without hardware callbacks");
	} else {
		pwrctrl_check(test, !r && test->registered && test->reads &&
			       test->host_dev->status == DEVICE_STARTED &&
			       !pci_pwrctrl_check_ready(&test->host),
			       "controls become active before the first configuration scan");
		if (mode != PWRCTRL_NONE) {
			pwrctrl_check(test, pci_pwrctrl_power_off(test->group) == EBUSY &&
				       pci_pwrctrl_destroy(test->group) == EBUSY && !test->off,
				       "active PCI topology prevents power-off and lease release");
			if (driver_registered)
				pwrctrl_check(test,
					       pci_pwrctrl_driver_unregister(&pwrctrl_test_driver) == EBUSY,
					       "live explicit controls pin their factory");
		}
		if (mode == PWRCTRL_DIRECT_REMOVE) {
			device *saved = test->controls[0];
			pci_dev *endpoint = test->host.root_bus->devices;
			int enable = endpoint ? pci_set_master_checked(endpoint) : ENODEV;
			unsigned int writes = test->writes;

			pwrctrl_check(test, !enable &&
				       (test->config[PCI_COMMAND] & PCI_COMMAND_MASTER) &&
				       device_unregister(saved) == EBUSY &&
				       test->acquired[0] &&
				       saved->remove_pending && saved->unregistering &&
				       !device_find_by_id(saved->id) && !test->removes &&
				       pci_pwrctrl_check_ready(&test->host) == EPROBE_DEFER,
				       "control unregister closes scans and retains active suppliers");
			pwrctrl_check(test, !pci_unregister_host_bridge(&test->host) &&
				       !test->host.root_bus && test->writes > writes &&
				       !(test->config[PCI_COMMAND] & PCI_COMMAND_MASTER) &&
				       test->acquired[0],
				       "the retained active lease permits PCI cleanup config writes");
			test->registered = false;
		}
		if (mode == PWRCTRL_REMOVE_FAIL)
			test->remove_error = EIO;
	}
cleanup:
	if (mode == PWRCTRL_REMOVE_FAIL) {
		pwrctrl_check(test, device_unregister(test->host_dev) == EIO && test->group &&
			       !test->host.root_bus && test->acquired[0] && test->acquired[1],
			       "failed control removal retains unpublished pointers");
		test->remove_error = 0;
	}
	{
		int cleanup = pwrctrl_test_release(test);

		pwrctrl_check(test, !cleanup && !test->group && !test->host.root_bus,
			       "checked cleanup eventually drains the same group");
		if (cleanup)
			return cleanup;
	}
	if (mode == PWRCTRL_BORROWED) {
		pwrctrl_check(test, test->acquired[0] && !test->removes &&
			       device_find_by_id(test->controls[0]->id) == test->controls[0],
			       "destroy drops borrowed refs without unregistering the provider");
		r = device_unregister(test->controls[0]);
		if (r)
			return r;
	}
	if (driver_registered) {
		r = pci_pwrctrl_driver_unregister(&pwrctrl_test_driver);
		if (r)
			return r;
	}
	r = device_unregister(test->host_dev);
	if (r)
		return r;
	pwrctrl_check(test, !test->acquired[0] && !test->acquired[1] &&
		       !test->touched[0] && !test->touched[1],
		       "all backend acquisition and hardware votes are balanced");
	log_debug("PCI power control RAM mode %u: %u checks, %u failures", mode, test->checks,
		 test->failures);
	return test->failures ? EIO : 0;
}

static int pci_pwrctrl_selftest(void)
{
	int r;

	for (unsigned int i = 0; i < PWRCTRL_TEST_MODES; i++) {
		r = pwrctrl_test_run(i);
		if (r)
			return r;
	}
	return 0;
}

REGISTER_DRIVER_SELFTEST(pci_pwrctrl, "pci-pwrctrl",
			 "PCI power control ownership and rollback", pci_pwrctrl_selftest,
			 SELFTEST_DEFAULT);
