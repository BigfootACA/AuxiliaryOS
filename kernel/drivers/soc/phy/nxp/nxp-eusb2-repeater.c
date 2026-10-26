// SPDX-License-Identifier: GPL-2.0-only
/* NXP PTN3222 eUSB2 repeater and legacy vendor binding. */
#define TAG "nxp-eusb2-repeater"
#include "nxp-eusb2-repeater.h"
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/log.h>

static const char *const legacy_supplies[] = { "vdd3", "vdd18" };
static const uint32_t legacy_loads[] = { 3500, 32000 };

static const char *const ptn3222_supplies[] = { "vdd3v3", "vdd1v8" };
static const uint32_t ptn3222_loads[] = { 11000, 55000 };

static const struct nxp_eusb2_cfg legacy_cfg = {
	.supplies = legacy_supplies,
	.loads = legacy_loads,
	.supply_count = ARRAY_SIZE(legacy_supplies),
	.reset_assert = false,
	.reset_deassert = true,
};

static const struct nxp_eusb2_cfg ptn3222_cfg = {
	.supplies = ptn3222_supplies,
	.loads = ptn3222_loads,
	.supply_count = ARRAY_SIZE(ptn3222_supplies),
	.reset_assert = true,
	.reset_deassert = false,
};

static int nxp_eusb2_transfer(struct nxp_eusb2 *repeater, i2c_msg *messages,
			      int count)
{
	struct i2c_client *client = repeater->connection.client;
	int done = 0, r;

	if (!client)
		return ENODEV;
	for (int i = 0; i < count; i++)
		messages[i].addr = client->addr;
	r = i2c_transfer(client->adapter, messages, count, &done);
	if (r)
		return r < 0 ? -r : r;
	return done == count ? 0 : EIO;
}

static int nxp_eusb2_read(void *context, uint32_t reg, uint32_t *value)
{
	uint8_t address, byte;
	i2c_msg messages[2];
	int r;

	if (reg > UINT8_MAX)
		return EINVAL;
	address = reg;
	messages[0] = (i2c_msg) { .len = 1, .buf = &address };
	messages[1] = (i2c_msg) { .flags = I2C_M_RD, .len = 1, .buf = &byte };
	r = nxp_eusb2_transfer(context, messages, ARRAY_SIZE(messages));
	if (r)
		return r;
	*value = byte;
	return 0;
}

static int nxp_eusb2_write(void *context, uint32_t reg, uint32_t value)
{
	uint8_t bytes[2];
	i2c_msg message;

	if (reg > UINT8_MAX || value > UINT8_MAX)
		return EINVAL;
	bytes[0] = reg;
	bytes[1] = value;
	message = (i2c_msg) { .len = sizeof(bytes), .buf = bytes };
	return nxp_eusb2_transfer(context, &message, 1);
}

static const struct regmap_bus nxp_eusb2_bus = {
	.read = nxp_eusb2_read,
	.write = nxp_eusb2_write,
};

static const struct regmap_config nxp_eusb2_regmap_config = {
	.reg_bits = 8, .val_bits = 8, .reg_stride = 1, .max_register = UINT8_MAX,
};

int nxp_eusb2_reset(struct nxp_eusb2 *repeater, bool deassert)
{
	if (!repeater || !repeater->cfg)
		return EINVAL;
	if (!repeater->reset)
		return 0;
	return gpiod_set_value(repeater->reset,
			       deassert ? repeater->cfg->reset_deassert :
					  repeater->cfg->reset_assert);
}

int nxp_eusb2_power_off(struct nxp_eusb2 *repeater)
{
	int r;

	if (!repeater)
		return EINVAL;
	for (unsigned int i = NXP_EUSB2_SUPPLY_COUNT; i-- > 0;) {
		if (repeater->enabled & BIT(i)) {
			r = regulator_disable(repeater->supplies[i]);
			if (r)
				return r;
			repeater->enabled &= ~BIT(i);
		}
		if (repeater->loaded & BIT(i)) {
			r = regulator_set_load(repeater->supplies[i], 0);
			if (r)
				return r;
			repeater->loaded &= ~BIT(i);
		}
	}
	return 0;
}

int nxp_eusb2_power_on(struct nxp_eusb2 *repeater)
{
	int r;

	if (!repeater || !repeater->cfg ||
	    repeater->cfg->supply_count > NXP_EUSB2_SUPPLY_COUNT)
		return EINVAL;
	for (unsigned int i = 0; i < repeater->cfg->supply_count; i++) {
		if (!(repeater->loaded & BIT(i))) {
			r = regulator_set_load(repeater->supplies[i], repeater->cfg->loads[i]);
			if (r && r != ENOTSUP)
				goto fail;
			if (!r)
				repeater->loaded |= BIT(i);
		}
		if (repeater->enabled & BIT(i))
			continue;
		r = regulator_enable(repeater->supplies[i]);
		if (r)
			goto fail;
		repeater->enabled |= BIT(i);
	}
	return 0;
fail:
	(void)nxp_eusb2_power_off(repeater);
	return r;
}

int nxp_eusb2_write_overrides(struct nxp_eusb2 *repeater)
{
	int r;

	if (!repeater || !repeater->map || (repeater->override_count & 1))
		return EINVAL;
	for (unsigned int i = 0; i < repeater->override_count; i += 2) {
		r = regmap_write(repeater->map, repeater->overrides[i + 1],
				 repeater->overrides[i]);
		if (r)
			return r;
	}
	return 0;
}

static int nxp_eusb2_find_overrides(struct nxp_eusb2 *repeater, const char **name)
{
	/* No source assigns mode semantics to the c2 sequence. */
	static const char *const properties[] = {
		"qcom,param-override-seq-c1",
		"qcom,param-override-seq",
	};

	for (unsigned int i = 0; i < ARRAY_SIZE(properties); i++) {
		int count = of_count_u32(&repeater->dev->of, properties[i]);

		if (count == -FDT_ERR_NOTFOUND)
			continue;
		if (count < 0)
			return EINVAL;
		*name = properties[i];
		return count;
	}
	return 0;
}

int nxp_eusb2_parse_overrides(struct nxp_eusb2 *repeater)
{
	const char *name = NULL;
	uint32_t value, reg;
	int count;

	if (!repeater || !repeater->dev)
		return EINVAL;
	free(repeater->overrides);
	repeater->overrides = NULL;
	repeater->override_count = 0;
	count = nxp_eusb2_find_overrides(repeater, &name);
	if (!name)
		return count;
	if (count <= 0 || (count & 1) || count > NXP_EUSB2_MAX_OVERRIDES)
		return EINVAL;
	repeater->overrides = zalloc(count * sizeof(*repeater->overrides));
	if (!repeater->overrides)
		return ENOMEM;
	for (int i = 0; i < count; i += 2) {
		if (of_read_u32_index(&repeater->dev->of, name, i, &value) ||
		    of_read_u32_index(&repeater->dev->of, name, i + 1, &reg) ||
		    value > UINT8_MAX || reg > UINT8_MAX) {
			free(repeater->overrides);
			repeater->overrides = NULL;
			return EINVAL;
		}
		repeater->overrides[i] = value;
		repeater->overrides[i + 1] = reg;
	}
	repeater->override_count = count;
	return 0;
}

int nxp_eusb2_init(struct phy *lane)
{
	struct nxp_eusb2 *repeater = lane ? lane->private : NULL;
	int cleanup, r;

	if (!repeater)
		return EINVAL;
	if (repeater->initialized)
		return 0;
	r = nxp_eusb2_power_on(repeater);
	if (r)
		goto fail;
	r = nxp_eusb2_reset(repeater, true);
	if (r)
		goto fail;
	usleep(NXP_EUSB2_STARTUP_US);
	r = nxp_eusb2_write_overrides(repeater);
	if (!r) {
		repeater->initialized = true;
		return 0;
	}
fail:
	cleanup = nxp_eusb2_reset(repeater, false);
	if (!cleanup)
		cleanup = nxp_eusb2_power_off(repeater);
	if (cleanup) {
		(void)phy_mark_cleanup_pending(lane, PHY_CLEANUP_INIT);
		return cleanup;
	}
	return r;
}

int nxp_eusb2_exit(struct phy *lane)
{
	struct nxp_eusb2 *repeater = lane ? lane->private : NULL;
	int r;

	if (!repeater)
		return EINVAL;
	r = nxp_eusb2_reset(repeater, false);
	if (r)
		return r;
	r = nxp_eusb2_power_off(repeater);
	if (r)
		return r;
	repeater->initialized = false;
	return 0;
}

static const struct phy_ops nxp_eusb2_ops = {
	.init = nxp_eusb2_init,
	.exit_checked = nxp_eusb2_exit,
};

static int nxp_eusb2_acquire_reset(struct nxp_eusb2 *repeater)
{
	struct gpio_desc *reset;
	int r;

	reset = gpiod_get_optional(repeater->dev, "reset", 0);
	if (!reset)
		return errno == ENODEV ? 0 : errno;
	r = gpiod_request(reset, "nxp-eusb2-repeater");
	if (!r)
		r = gpiod_direction_output(reset, repeater->cfg->reset_assert);
	if (r) {
		gpiod_put(reset);
		return r;
	}
	repeater->reset = reset;
	return 0;
}

int nxp_eusb2_release(struct nxp_eusb2 *repeater)
{
	int r, cleanup = 0;

	if (!repeater)
		return EINVAL;
	if (repeater->provider.registered) {
		r = phy_provider_unregister(&repeater->provider);
		if (r)
			return r;
	}
	r = nxp_eusb2_reset(repeater, false);
	if (r)
		return r;
	r = nxp_eusb2_power_off(repeater);
	if (r)
		return r;
	if (repeater->map) {
		r = regmap_exit(repeater->map);
		if (r)
			return r;
		repeater->map = NULL;
	}
	gpiod_put(repeater->reset);
	repeater->reset = NULL;
	for (unsigned int i = 0; i < ARRAY_SIZE(repeater->supplies); i++) {
		r = regulator_put_checked(repeater->supplies[i]);
		if (r && !cleanup)
			cleanup = r;
		if (!r)
			repeater->supplies[i] = NULL;
	}
	if (cleanup)
		return cleanup;
	free(repeater->overrides);
	repeater->overrides = NULL;
	repeater->override_count = 0;
	return i2c_device_release(&repeater->connection);
}

static int nxp_eusb2_probe(struct device *dev)
{
	struct nxp_eusb2 *repeater = dev ? dev->data : NULL;
	int r, cleanup;

	if (!repeater || !dev->of.match || !dev->of.match->data)
		return EINVAL;
	if (repeater->connection.dev)
		return EBUSY;
	repeater->dev = dev;
	repeater->cfg = dev->of.match->data;
	if (repeater->cfg->supply_count > NXP_EUSB2_SUPPLY_COUNT)
		return EOVERFLOW;
	r = i2c_device_init(dev, &repeater->connection);
	if (r)
		return r;
	for (unsigned int i = 0; i < repeater->cfg->supply_count; i++) {
		repeater->supplies[i] = regulator_get(dev, repeater->cfg->supplies[i]);
		if (!repeater->supplies[i]) {
			r = errno ? errno : EPROBE_DEFER;
			goto fail;
		}
	}
	r = nxp_eusb2_acquire_reset(repeater);
	if (r)
		goto fail;
	r = nxp_eusb2_parse_overrides(repeater);
	if (r)
		goto fail;
	repeater->map = regmap_init(dev, &nxp_eusb2_bus, repeater,
				    &nxp_eusb2_regmap_config);
	if (!repeater->map) {
		r = errno ? errno : ENOMEM;
		goto fail;
	}
	repeater->lane = (struct phy) { .dev = dev, .ops = &nxp_eusb2_ops,
					.private = repeater };
	repeater->lanes[0] = &repeater->lane;
	repeater->provider = (struct phy_provider) { .dev = dev,
						    .phys = repeater->lanes, .count = 1 };
	r = phy_provider_register(&repeater->provider);
	if (!r) {
		dev_info(dev, "NXP eUSB2 repeater registered");
		return 0;
	}
fail:
	cleanup = nxp_eusb2_release(repeater);
	if (cleanup) {
		dev->remove_pending = true;
		return cleanup;
	}
	return r;
}

static int nxp_eusb2_remove(struct device *dev)
{
	return nxp_eusb2_release(dev ? dev->data : NULL);
}

static const struct of_match nxp_eusb2_match[] = {
	{ "nxp,eusb2-repeater", &legacy_cfg },
	{ "nxp,ptn3222", &ptn3222_cfg },
	{ NULL, NULL },
};

static const struct driver nxp_eusb2_driver = {
	.id = "nxp-eusb2-repeater", .name = "NXP eUSB2 repeater",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct nxp_eusb2),
	.probe = nxp_eusb2_probe, .remove = nxp_eusb2_remove,
	.of = (struct of_match *)nxp_eusb2_match,
};
REGISTER_DRIVER(nxp_eusb2_driver);
