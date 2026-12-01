// SPDX-License-Identifier: GPL-2.0-only
/* Copyright (c) 2024 Qualcomm Innovation Center, Inc. All rights reserved. */
#define TAG "tc9563-pwrctrl"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <kernel/core/kernel.h>
#include <kernel/core/initdata.h>
#include "tc9563.h"

struct tc9563_setting {
	uint32_t address, value;
};

static const char *const supply_names[TC9563_SUPPLIES] = {
	"vddc", "vdd18", "vdd09", "vddio1", "vddio2", "vddio18",
};

static const struct tc9563_setting common_off[] = {
	{0x82900c, 1}, {0x829010, 1}, {0x829018, 0}, {0x829020, 1},
	{0x82902c, 1}, {0x829030, 1}, {0x82903c, 1}, {0x829058, 0},
	{0x82905c, 1}, {0x829060, 1}, {0x8290cc, 1}, {0x8290d0, 1},
	{0x8290d8, 1}, {0x8290e0, 1}, {0x8290e8, 1}, {0x8290ec, 1},
	{0x8290f4, 1}, {0x82910c, 1}, {0x829110, 1}, {0x829114, 1},
};

void tc9563_encode_write(uint8_t message[7], uint32_t address, uint32_t value)
{
	message[0] = address >> 16;
	message[1] = address >> 8;
	message[2] = address;
	message[3] = value;
	message[4] = value >> 8;
	message[5] = value >> 16;
	message[6] = value >> 24;
}

static int transfer(struct tc9563_control *control, i2c_msg *messages, int count)
{
	int done = 0, r;

	if (control->remote)
		r = i2c_remote_transfer(control->remote, messages, count, &done);
	else if (control->direct.client)
		r = i2c_transfer(control->direct.client->adapter, messages, count, &done);
	else
		return ENODEV;
	if (r)
		return r < 0 ? -r : r;
	return done == count ? 0 : EIO;
}

int tc9563_write(struct tc9563_control *control, uint32_t address, uint32_t value)
{
	uint8_t bytes[7];
	i2c_msg message = {.len = sizeof(bytes), .buf = bytes};

	if (!control || address > 0xffffff)
		return EINVAL;
	message.addr = control->plan.address;
	tc9563_encode_write(bytes, address, value);
	return transfer(control, &message, 1);
}

int tc9563_read(struct tc9563_control *control, uint32_t address, uint32_t *value)
{
	uint8_t prefix[] = {address >> 16, address >> 8, address}, bytes[4];
	i2c_msg messages[] = {
		{.len = sizeof(prefix), .buf = prefix},
		{.flags = I2C_M_RD, .len = sizeof(bytes), .buf = bytes},
	};
	int r;

	if (!control || !value || address > 0xffffff)
		return EINVAL;
	messages[0].addr = control->plan.address;
	messages[1].addr = control->plan.address;
	r = transfer(control, messages, ARRAY_SIZE(messages));
	if (!r)
		*value = (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
			 (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
	return r;
}

static int write_sequence(struct tc9563_control *control,
			  const struct tc9563_setting *sequence, unsigned int count)
{
	int r;

	for (unsigned int i = 0; i < count; i++) {
		r = tc9563_write(control, sequence[i].address, sequence[i].value);
		if (r)
			return r;
	}
	return 0;
}

static int update_bits(struct tc9563_control *control, uint32_t address,
		       uint32_t mask, uint32_t bits)
{
	uint32_t value, check;
	int r;

	r = tc9563_read(control, address, &value);
	if (r)
		return r;
	value = (value & ~mask) | (bits & mask);
	r = tc9563_write(control, address, value);
	if (!r)
		r = tc9563_read(control, address, &check);
	if (r)
		return r;
	return (check & mask) == (value & mask) ? 0 : EIO;
}

static int endpoint_reset(struct tc9563_control *control, bool deassert)
{
	int r;

	if (control->plan.legacy) {
		r = update_bits(control, 0x801208, 0xc, 0);
		if (r)
			return r;
		return update_bits(control, 0x801210, 0xc, deassert ? 0xc : 0);
	}
	r = tc9563_write(control, 0x801208, 0xfffffff3);
	if (r)
		return r;
	return tc9563_write(control, 0x801210, deassert ? 0xc : 0);
}

static int port_off(struct tc9563_control *control, enum tc9563_port port)
{
	struct tc9563_setting sequence[] = {
		{0x82c030, port == TC9563_DSP1 ? 2 : 8},
		{0x828000, port == TC9563_DSP1 ? 3 : 1},
		{0x82b09c, 0x014f4804}, {0x82b2c8, 1},
		{0x82c030, port == TC9563_DSP1 ? 4 : 8},
	};
	int r;

	if (port != TC9563_DSP1 && port != TC9563_DSP2)
		return ENOTSUP;
	r = write_sequence(control, sequence, ARRAY_SIZE(sequence));
	if (r)
		return r;
	return write_sequence(control, common_off, ARRAY_SIZE(common_off));
}

static int delay_entry(struct tc9563_control *control, enum tc9563_port port,
			bool l1, uint32_t ns)
{
	uint32_t units = ns / 256;
	int r;

	if (!units)
		return 0;
	if (port == TC9563_ETH) {
		unsigned int shift = l1 ? 18 : 13;
		uint32_t mask = (l1 ? 0x3ffU : 0x1fU) << shift;

		return update_bits(control, 0x8200d8, mask, units << shift);
	}
	r = tc9563_write(control, 0x82c02c, 1U << port);
	if (r)
		return r;
	return tc9563_write(control, l1 ? 0x824970 : 0x82496c, units);
}

static int configure_port(struct tc9563_control *control, enum tc9563_port port)
{
	struct tc9563_cfg *cfg = &control->plan.cfg[port];
	int access = port == TC9563_USP ? 1 : port == TC9563_DSP1 ? 2 : 8;
	int r;

	if (cfg->disabled)
		return port_off(control, port);
	r = delay_entry(control, port, false, cfg->l0s);
	if (!r)
		r = delay_entry(control, port, true, cfg->l1);
	if (r)
		return r;
	if (cfg->amp) {
		struct tc9563_setting sequence[] = {
			{0x82c030, access}, {0x828000, 3}, {0x828234, (cfg->amp - 400000) / 3125},
		};

		r = write_sequence(control, sequence, ARRAY_SIZE(sequence));
		if (r)
			return r;
	}
	if (cfg->nfts[0]) {
		struct tc9563_setting sequence[] = {
			{0x82c02c, 1U << port}, {0x824978, cfg->nfts[0]}, {0x82497c, cfg->nfts[1]},
		};

		r = write_sequence(control, sequence, ARRAY_SIZE(sequence));
		if (r)
			return r;
	}
	if (cfg->no_dfe) {
		struct tc9563_setting sequence[] = {
			{0x82c030, access}, {0x828000, port == TC9563_DSP2 ? 1 : 3},
			{0x828a04, 0}, {0x828a08, 0x411}, {0x828a0c, 0x11},
			{0x828a14, 0x11}, {0x828254, 7}, {0x828040, 0x10},
			{0x828050, port == TC9563_USP ? 1 : 0x21},
			{0x828050, 0}, {0x828040, 0},
		};

		return write_sequence(control, sequence, ARRAY_SIZE(sequence));
	}
	return 0;
}

static int assert_reset(struct tc9563_control *control)
{
	bool value = !control->plan.legacy;
	int r;

	if (!control->reset)
		return 0;
	if (!control->reset_requested) {
		r = gpiod_request(control->reset, "tc9563-control");
		if (r)
			return r;
		control->reset_requested = true;
	}
	if (!control->reset_direction) {
		r = gpiod_direction_output(control->reset, value);
		if (r)
			return r;
		control->reset_direction = true;
	} else if (!control->reset_asserted) {
		r = gpiod_set_value(control->reset, value);
		if (r)
			return r;
	}
	control->reset_asserted = true;
	return 0;
}

static int power_on(pci_pwrctrl_provider *provider)
{
	struct tc9563_control *control = pci_pwrctrl_get_data(provider);
	int r;

	r = mutex_lock(&control->lock);
	if (r)
		return r;
	if (control->powered) {
		r = 0;
		goto out;
	}
	if (!control->resources || control->attempted) {
		r = EBUSY;
		goto out;
	}
	control->attempted = true;
	log_debug("TC9563 control power-on begin: profile=%s",
		 control->plan.owns_supplies ? "owned-supplies" : "external-power");
	r = assert_reset(control);
	if (r)
		goto out;
	for (unsigned int i = 0; i < TC9563_SUPPLIES; i++) {
		if (!control->supplies[i])
			continue;
		r = regulator_enable(control->supplies[i]);
		if (r)
			goto out;
		control->votes[i] = true;
	}
	if (control->reset) {
		control->reset_asserted = false;
		r = gpiod_set_value(control->reset, control->plan.legacy);
		if (r)
			goto out;
	}
	msleep(10);
	r = endpoint_reset(control, false);
	if (r)
		goto out;
	if (control->plan.axi_half) {
		r = tc9563_write(control, 0x801014, 1U << 16);
		if (r)
			goto out;
	}
	for (unsigned int port = 0; port < TC9563_PORTS; port++) {
		r = configure_port(control, port);
		if (r)
			goto out;
	}
	r = endpoint_reset(control, true);
	if (!r) {
		control->powered = true;
		log_debug("TC9563 control power-on complete: profile=%s",
			 control->plan.owns_supplies ? "owned-supplies" : "external-power");
	}
out:
	mutex_unlock(&control->lock);
	return r;
}

static int power_off(pci_pwrctrl_provider *provider)
{
	struct tc9563_control *control = pci_pwrctrl_get_data(provider);
	int r;

	r = mutex_lock(&control->lock);
	if (r)
		return r;
	if (!control->attempted) {
		r = 0;
		goto out;
	}
	control->powered = false;
	r = assert_reset(control);
	if (r)
		goto out;
	for (unsigned int i = TC9563_SUPPLIES; i > 0; i--) {
		if (!control->votes[i - 1])
			continue;
		r = regulator_disable(control->supplies[i - 1]);
		if (r)
			goto out;
		control->votes[i - 1] = false;
	}
	control->powered = false;
	control->attempted = false;
	log_debug("TC9563 control inactive: profile=%s",
		 control->plan.owns_supplies ? "owned-supplies" : "external-power");
	r = 0;
out:
	mutex_unlock(&control->lock);
	return r;
}

static const struct pci_pwrctrl_ops tc9563_ops = {.power_on = power_on, .power_off = power_off};

static int release_resources(struct tc9563_control *control)
{
	int r;

	if (control->attempted)
		return EBUSY;
	if (control->remote) {
		r = i2c_remote_connection_release(control->remote);
		if (r)
			return r;
		control->remote = NULL;
	}
	r = i2c_device_release(&control->direct);
	if (r)
		return r;
	if (control->reset) {
		gpiod_put(control->reset);
		control->reset = NULL;
		control->reset_requested = false;
		control->reset_direction = false;
		control->reset_asserted = false;
	}
	for (unsigned int i = TC9563_SUPPLIES; i > 0; i--)
		if (control->supplies[i - 1]) {
			regulator_put(control->supplies[i - 1]);
			control->supplies[i - 1] = NULL;
		}
	control->resources = false;
	return 0;
}

static int tc9563_probe(device *dev)
{
	struct tc9563_control *control = dev->data;
	of_node target, binding;
	int r, cleanup;

	if (!control->initialized) {
		mutex_init(&control->lock, "tc9563-control");
		control->initialized = true;
	}
	if (control->resources || control->provider || control->remote || control->direct.dev)
		return EBUSY;
	control->dev = dev;
	r = pci_pwrctrl_control_target(dev, &target);
	if (!r)
		r = tc9563_parse(&target, &control->plan);
	if (r)
		return r;
	if (of_node_get_fdt(&dev->of) != control->plan.tree ||
	    dev->of.node != control->plan.control)
		return EINVAL;
	binding = (of_node) {.fdt = &control->plan.tree, .node = control->plan.control};
	if (control->plan.owns_supplies)
		for (unsigned int i = 0; i < TC9563_SUPPLIES; i++) {
			control->supplies[i] = regulator_get_from_node(dev, &binding, supply_names[i]);
			if (!control->supplies[i]) {
				r = errno ? errno : EPROBE_DEFER;
				goto fail;
			}
		}
	if (control->plan.has_reset) {
		binding.node = control->plan.reset_node;
		control->reset = gpiod_get_from_node(dev, &binding,
			control->plan.legacy ? "qcom,ep-gpio" : "resx", 0);
		if (!control->reset) {
			r = errno ? errno : EPROBE_DEFER;
			goto fail;
		}
		if (control->plan.legacy && gpiod_get_flags(control->reset) != GPIO_ACTIVE_HIGH) {
			r = ENOTSUP;
			goto fail;
		}
	}
	if (control->plan.legacy) {
		r = i2c_device_init(dev, &control->direct);
	} else {
		binding.node = control->plan.adapter;
		r = i2c_remote_connection_acquire(dev, &binding, control->plan.address, &control->remote);
	}
	if (r)
		goto fail;
	control->resources = true;
	r = pci_pwrctrl_register(dev, &target, &tc9563_ops, control, &control->provider);
	if (!r) {
		log_debug("TC9563 control resources prepared: profile=%s address=%#x",
			 control->plan.owns_supplies ? "owned-supplies" : "external-power",
			 control->plan.address);
		return 0;
	}
fail:
	cleanup = release_resources(control);
	if (cleanup) {
		dev->remove_pending = true;
		dev->remove_detach_only = false;
		return cleanup;
	}
	return r;
}

static int tc9563_remove(device *dev)
{
	struct tc9563_control *control = dev->data;
	int r;

	r = mutex_lock(&control->lock);
	if (r)
		return r;
	if (control->attempted) {
		r = EBUSY;
		goto out;
	}
	if (control->provider) {
		r = pci_pwrctrl_unregister(control->provider);
		if (r)
			goto out;
		control->provider = NULL;
	}
	r = release_resources(control);
out:
	mutex_unlock(&control->lock);
	return r;
}

static const driver tc9563_control_driver = {
	.id = "tc9563-pwrctrl", .name = "TC9563 power control",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct tc9563_control),
	.probe = tc9563_probe, .remove = tc9563_remove,
};

static int tc9563_resolve(pci_host_bridge *host, const of_node *target,
			 of_node *control, device **parent)
{
	struct tc9563_plan plan;
	int r = tc9563_parse(target, &plan);

	if (r)
		return r;
	*control = (of_node) {.fdt = target->fdt, .node = plan.control};
	if (plan.legacy)
		*parent = device_find_by_node(plan.tree, plan.adapter);
	else
		*parent = host->dev ? host->dev->parent : NULL;
	if (!*parent || !(*parent)->driver || (*parent)->status != DEVICE_STARTED)
		return EPROBE_DEFER;
	if (plan.legacy && (*parent)->driver->type != DRIVER_I2C_BUS)
		return EINVAL;
	return 0;
}

const pci_pwrctrl_driver tc9563_pwrctrl_driver = {
	.control_driver = &tc9563_control_driver, .resolve = tc9563_resolve,
};

static void tc9563_pwrctrl_init(void)
{
	(void)pci_pwrctrl_driver_register(&tc9563_pwrctrl_driver);
}
KERNEL_CONSTRUCTOR(tc9563_pwrctrl_init);
