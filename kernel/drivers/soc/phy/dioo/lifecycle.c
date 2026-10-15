// SPDX-License-Identifier: GPL-2.0-only
/* DIO36600 eUSB2 repeater lifetime and native I2C transport. */
#define TAG "dio36600"
#include "dio36600.h"
#include <kernel/core/initdata.h>
#include <kernel/core/sections.h>
#include <kernel/core/log.h>

static const char *const supply_names[] = { "vdd1v8", "vdd3v3" };

static int dio36600_transfer(struct dio36600 *dio, i2c_msg *messages, int count)
{
	struct i2c_client *client = dio->connection.client;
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

static int dio36600_read(void *context, uint32_t reg, uint32_t *value)
{
	uint8_t address = reg, byte;
	i2c_msg messages[] = {
		{ .len = 1, .buf = &address },
		{ .flags = I2C_M_RD, .len = 1, .buf = &byte },
	};
	int r = dio36600_transfer(context, messages, ARRAY_SIZE(messages));

	if (!r)
		*value = byte;
	return r;
}

static int dio36600_write(void *context, uint32_t reg, uint32_t value)
{
	uint8_t bytes[] = { reg, value };
	i2c_msg message = { .len = sizeof(bytes), .buf = bytes };

	/* Status and identification registers are read-only. */
	if (!((reg >= 1 && reg <= 0x0a) || reg == 0x0d || reg == 0x0e))
		return EACCES;
	return dio36600_transfer(context, &message, 1);
}

static const struct regmap_bus dio36600_bus = {
	.read = dio36600_read,
	.write = dio36600_write,
};

static const struct regmap_config dio36600_regmap_config = {
	.reg_bits = 8, .val_bits = 8, .reg_stride = 1,
	.max_register = DIO36600_REG_CHIP_ID_2,
};

static int dio36600_reset(struct dio36600 *dio, bool asserted)
{
	return dio->reset ? gpiod_direction_output(dio->reset, asserted) : 0;
}

int dio36600_acquire_reset(struct dio36600 *dio)
{
	int r;

	dio->reset = gpiod_get_optional(dio->dev, "reset", 0);
	if (!dio->reset)
		return errno == ENODEV ? 0 : errno;
	r = gpiod_request(dio->reset, "dio36600-reset");
	if (r)
		return r;
	dio->reset_requested = true;
	return dio36600_reset(dio, true);
}

static int dio36600_disable(struct dio36600 *dio)
{
	int r;

	if (dio->reset_requested) {
		r = dio36600_reset(dio, true);
		if (r)
			return r;
	}
	for (unsigned int i = ARRAY_SIZE(dio->supplies); i-- > 0;) {
		if (dio->enabled & BIT(i)) {
			r = regulator_disable(dio->supplies[i]);
			if (r)
				return r;
			dio->enabled &= ~BIT(i);
		}
		if (dio->loaded & BIT(i)) {
			r = regulator_set_load(dio->supplies[i], 0);
			if (r)
				return r;
			dio->loaded &= ~BIT(i);
		}
	}
	return 0;
}

static int dio36600_enable(struct dio36600 *dio)
{
	int r;

	for (unsigned int i = 0; i < ARRAY_SIZE(dio->supplies); i++) {
		if (!(dio->loaded & BIT(i))) {
			r = regulator_set_load(dio->supplies[i], i ? 5000 : 44000);
			if (r && r != ENOTSUP)
				return r;
			if (!r)
				dio->loaded |= BIT(i);
		}
		if (dio->enabled & BIT(i))
			continue;
		r = regulator_enable(dio->supplies[i]);
		if (r)
			return r;
		dio->enabled |= BIT(i);
	}
	return 0;
}

static int dio36600_init(struct phy *lane)
{
	struct dio36600 *dio = lane->private;
	int r, cleanup;

	r = dio36600_enable(dio);
	if (r)
		goto fail;
	r = dio36600_reset(dio, true);
	if (r)
		goto fail;
	usleep(10);
	r = dio36600_reset(dio, false);
	if (r)
		goto fail;
	usleep(DIO36600_STARTUP_US);
	r = dio36600_configure(dio);
	if (!r)
		return 0;
fail:
	cleanup = dio36600_disable(dio);
	if (cleanup) {
		(void)phy_mark_cleanup_pending(lane, PHY_CLEANUP_INIT);
		return cleanup;
	}
	return r;
}

static int dio36600_exit(struct phy *lane)
{
	return dio36600_disable(lane->private);
}

static const struct phy_ops dio36600_ops = {
	.init = dio36600_init,
	.exit_checked = dio36600_exit,
};

static int dio36600_release(struct dio36600 *dio)
{
	int r;

	if (dio->provider.registered) {
		r = phy_provider_unregister(&dio->provider);
		if (r)
			return r;
	}
	r = dio36600_disable(dio);
	if (r)
		return r;
	if (dio->map) {
		r = regmap_exit(dio->map);
		if (r)
			return r;
		dio->map = NULL;
	}
	gpiod_put(dio->reset);
	dio->reset = NULL;
	dio->reset_requested = false;
	for (unsigned int i = 0; i < ARRAY_SIZE(dio->supplies); i++) {
		r = regulator_put_checked(dio->supplies[i]);
		if (r)
			return r;
		dio->supplies[i] = NULL;
	}
	return i2c_device_release(&dio->connection);
}

static int dio36600_probe(struct device *dev)
{
	struct dio36600 *dio = dev->data;
	int r, cleanup;

	if (dio->connection.dev)
		return EBUSY;
	dio->dev = dev;
	r = i2c_device_init(dev, &dio->connection);
	if (r)
		return r;
	for (unsigned int i = 0; i < ARRAY_SIZE(dio->supplies); i++) {
		dio->supplies[i] = regulator_get(dev, supply_names[i]);
		if (!dio->supplies[i]) {
			r = errno ? errno : EPROBE_DEFER;
			goto fail;
		}
	}
	r = dio36600_acquire_reset(dio);
	if (r)
		goto fail;
	dio->map = regmap_init(dev, &dio36600_bus, dio, &dio36600_regmap_config);
	if (!dio->map) {
		r = errno ? errno : ENOMEM;
		goto fail;
	}
	r = dio36600_parse_tuning(dio);
	if (r)
		goto fail;
	r = dio36600_enable(dio);
	if (!r)
		r = dio36600_reset(dio, false);
	if (r)
		goto fail;
	usleep(DIO36600_STARTUP_US);
	r = dio36600_validate_id(dio);
	if (r)
		goto fail;
	r = dio36600_disable(dio);
	if (r)
		goto fail;
	dio->lane = (struct phy) { .dev = dev, .ops = &dio36600_ops, .private = dio };
	dio->lanes[0] = &dio->lane;
	dio->provider = (struct phy_provider) { .dev = dev, .phys = dio->lanes, .count = 1 };
	r = phy_provider_register(&dio->provider);
	if (!r) {
		dev_info(dev, "DIO36600 eUSB2 repeater registered");
		return 0;
	}
fail:
	cleanup = dio36600_release(dio);
	if (cleanup) {
		dev->remove_pending = true;
		return cleanup;
	}
	return r;
}

static int dio36600_remove(struct device *dev)
{
	return dio36600_release(dev->data);
}

static const struct of_match dio36600_match[] = {
	{ "dioo,dio36600", NULL },
	{ NULL, NULL },
};

static const struct driver dio36600_driver = {
	.id = "dio36600", .name = "DIO36600 eUSB2 repeater",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct dio36600),
	.probe = dio36600_probe, .remove = dio36600_remove,
	.of = (struct of_match *)dio36600_match,
};
REGISTER_DRIVER(dio36600_driver);
