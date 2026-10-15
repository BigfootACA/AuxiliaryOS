// SPDX-License-Identifier: GPL-2.0-only
#define TAG "dio36600-test"
#include "../../drivers/soc/phy/dioo/dio36600.h"
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>

struct dio_fixture {
	struct dio36600 dio;
	struct device dev;
	uint64_t storage[512];
	fdt tree;
	uint8_t registers[0x17];
	unsigned int reads, writes;
	int reset_error, read_error, write_error;
};

static unsigned int passed, failed;

static void check(bool success, const char *description)
{
	if (success)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", description);
	}
}

static int fixture_read(void *context, uint32_t reg, uint32_t *value)
{
	struct dio_fixture *fixture = context;

	fixture->reads++;
	if (fixture->read_error)
		return fixture->read_error;
	*value = fixture->registers[reg];
	return 0;
}

static int fixture_write(void *context, uint32_t reg, uint32_t value)
{
	struct dio_fixture *fixture = context;

	fixture->writes++;
	if (reg == DIO36600_REG_RESET_CTRL) {
		if (!fixture->reset_error || fixture->reset_error == EIO)
			memset(fixture->registers + 2, 0x88, 9);
		return fixture->reset_error;
	}
	if (fixture->write_error)
		return fixture->write_error;
	fixture->registers[reg] = value;
	return 0;
}

static const struct regmap_bus ram_bus = {
	.read = fixture_read, .write = fixture_write,
};

static const struct {
	const char *property;
	uint32_t value;
} tuning[] = {
	{ "dioo,eusb2-rx-squelch-threshold-microvolt", 65000 },
	{ "dioo,eusb2-rx-equalization-db", 4 },
	{ "dioo,eusb2-tx-swing-microvolt", 240000 },
	{ "dioo,eusb2-tx-de-emphasis-db", 2 },
	{ "dioo,usb2-rx-squelch-threshold-microvolt", 155000 },
	{ "dioo,usb2-rx-equalization-db", 3 },
	{ "dioo,usb2-tx-de-emphasis-width-percent", 80 },
	{ "dioo,usb2-tx-de-emphasis-db", 6 },
	{ "dioo,usb2-fs-rise-fall-time-ns", 14 },
	{ "dioo,usb2-hs-rise-fall-time-ps", 760 },
	{ "dioo,usb2-tx-swing-microvolt", 650000 },
	{ "dioo,usb2-hs-termination-ohms", 80 },
	{ "dioo,usb2-hs-disconnect-threshold-microvolt", 875000 },
};

static int dio36600_selftest(void)
{
	const struct regmap_config config = {
		.reg_bits = 8, .val_bits = 8, .reg_stride = 1, .max_register = 0x16,
	};
	struct dio_fixture *fixture = zalloc(sizeof(*fixture));
	unsigned int reads, writes;
	int r;

	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	fixture->tree = fixture->storage;
	fixture->dev.of.fdt = &fixture->tree;
	fixture->dev.of.node = 0;
	fixture->dio.dev = &fixture->dev;
	r = fdt_create_empty_tree(fixture->tree, sizeof(fixture->storage));
	if (r)
		goto out;
	check(!dio36600_acquire_reset(&fixture->dio) && !fixture->dio.reset &&
	      !fixture->dio.reset_requested,
	      "native optional GPIO absence permits a repeater without a reset line");
	fixture->dio.map = regmap_init(&fixture->dev, &ram_bus, fixture, &config);
	if (!fixture->dio.map) {
		r = errno ? errno : ENOMEM;
		goto out;
	}
	fixture->registers[0x14] = 0x60;
	fixture->registers[0x15] = 0x36;
	check(!dio36600_parse_tuning(&fixture->dio), "absent tuning preserves hardware defaults");
	check(!dio36600_configure(&fixture->dio) && fixture->reads == 4 && fixture->writes == 1,
	      "default setup validates the silicon ID without changing tuning");
	for (unsigned int i = 0; i < ARRAY_SIZE(tuning); i++) {
		r = fdt_setprop_u32(fixture->tree, 0, tuning[i].property, tuning[i].value);
		if (r)
			goto out;
	}
	r = fdt_setprop(fixture->tree, 0, "dioo,auto-resume", NULL, 0);
	if (r)
		goto out;
	check(!dio36600_parse_tuning(&fixture->dio), "parse all supported tuning fields together");
	memset(fixture->registers + 3, 0x88, 8);
	fixture->reset_error = EIO;
	check(!dio36600_configure(&fixture->dio), "a reset data NAK is followed by ID validation");
	check(fixture->registers[3] == 0x8a && fixture->registers[4] == 0x9c &&
	      fixture->registers[5] == 0xba && fixture->registers[6] == 0xfb &&
	      fixture->registers[7] == 0xae && fixture->registers[8] == 0xee &&
	      fixture->registers[9] == 0x8c && fixture->registers[10] == 0x8b,
	      "golden tuning bytes preserve every unrelated hardware bit");
	reads = fixture->reads;
	fixture->reset_error = ETIMEDOUT;
	check(dio36600_configure(&fixture->dio) == ETIMEDOUT && fixture->reads == reads,
	      "reset timeouts propagate without further bus access");
	fixture->reset_error = EIO;
	fixture->registers[0x15] = 0;
	writes = fixture->writes;
	check(dio36600_configure(&fixture->dio) == ENODEV && fixture->writes == writes + 1,
	      "a reset NAK cannot hide absent or incorrect silicon");
	fixture->registers[0x15] = 0x36;
	fixture->read_error = EREMOTEIO;
	check(dio36600_configure(&fixture->dio) == EREMOTEIO,
	      "ID read errors remain visible to the PHY consumer");
	fixture->read_error = 0;
	fixture->write_error = EBUSY;
	check(dio36600_configure(&fixture->dio) == EBUSY,
	      "tuning write failures abort initialization");
	fixture->write_error = 0;
	r = fdt_setprop_u32(fixture->tree, 0, tuning[4].property, UINT32_MAX);
	if (r)
		goto out;
	check(dio36600_parse_tuning(&fixture->dio) == EINVAL,
	      "reserved tuning encodings are rejected");
	r = fdt_setprop(fixture->tree, 0, tuning[4].property, NULL, 0);
	if (r)
		goto out;
	check(dio36600_parse_tuning(&fixture->dio) == EINVAL,
	      "malformed tuning cells are rejected");
	r = regmap_exit(fixture->dio.map);
	fixture->dio.map = NULL;
	check(!r, "release the RAM register map");
out:
	if (fixture->dio.map)
		(void)regmap_exit(fixture->dio.map);
	free(fixture);
	log_info("DIO36600 register self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(dio36600, "dio36600", "DIO36600 register self test",
			 dio36600_selftest, SELFTEST_DEFAULT);
