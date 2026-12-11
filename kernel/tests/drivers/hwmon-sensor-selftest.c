// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "hwmon-sensor-test"

#include <defines.h>
#include <errno.h>
#include <string.h>
#include <kernel/core/driver.h>
#include <kernel/connections/i2c.h>
#include <kernel/fs/sysfs.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/sensors/hwmon.h>
#include <kernel/sensors/sensor.h>
#include <kernel/tests/selftest.h>
#include "../../fs/sysfs/sysfs-private.h"
#include "../fixtures/sensor-sim.h"
#include <stdio.h>

#define DPS310_MEAS_CFG 0x08U
#define DPS310_PRS_RDY BIT(4)
#define DPS310_TMP_RDY BIT(5)
#define DPS310_COEF_RDY BIT(7)

static unsigned passed, failed;

static bool check(bool success, const char *description)
{
	if (success)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", description);
	}
	return success;
}

static bool sysfs_present(const char *path)
{
	sysfs_attribute_entry *entry = NULL;
	int r = sysfs_attribute_acquire(path, &entry);
	if (!r)
		sysfs_attribute_release(entry);
	return !r;
}

static int hwmon_fixture_read(hwmon_device *hwmon, unsigned channel, int64_t *value)
{
	if (!hwmon || !value || channel >= hwmon->channel_count)
		return EINVAL;
	*value = (int64_t)(channel + 1) * 100;
	return 0;
}

static const hwmon_ops hwmon_fixture_ops = {
	.read = hwmon_fixture_read,
};

static bool native_channels_present(const char *path)
{
	static uint64_t buffer[2048];
	size_t length;
	ipcbus_view root, channels;
	bool found[4] = { false, false, false, false };
	int r;
	if (!path)
		return false;
	r = ipcbus_kproperty_get(path, "Channels", buffer, sizeof(buffer),
				 &length, NULL);
	if (r) {
		log_error("native sensor Channels read failed: %s", strerror(r));
		return false;
	}
	root = ipcbus_view_root(buffer, length, NULL);
	channels = ipcbus_view_get(root, "channels");
	if (ipcbus_view_type(channels) != IPCBUS_TYPE_ARRAY)
		return false;
	for (size_t index = 0; index < ipcbus_view_count(channels); index++) {
		ipcbus_view channel = ipcbus_view_at(channels, index);
		ipcbus_view type_view = ipcbus_view_get(channel, "type");
		int64_t type;
		if (!ipcbus_view_int(type_view, &type))
			continue;
		if (type == SENSOR_TYPE_TEMPERATURE)
			found[0] = true;
		if (type == SENSOR_TYPE_PRESSURE)
			found[1] = true;
		if (type == SENSOR_TYPE_RESISTANCE)
			found[2] = true;
		if (type == SENSOR_TYPE_DUTY_CYCLE)
			found[3] = true;
	}
	return found[0] && found[1] && found[2] && found[3];
}

typedef struct dps310_fixture {
	uint8_t registers[256];
	i2c_adapter adapter;
	i2c_client client;
} dps310_fixture;

static int dps310_fixture_transfer(i2c_adapter *adapter, i2c_msg *messages,
	int count, int *done)
{
	dps310_fixture *fixture = adapter ? adapter->algo_data : NULL;
	uint8_t reg;
	if (!fixture || !messages || !done || count <= 0 || !messages[0].len ||
		!messages[0].buf)
		return EINVAL;
	reg = messages[0].buf[0];
	if (count == 1) {
		if (messages[0].len < 2)
			return EINVAL;
		for (unsigned index = 1; index < messages[0].len; index++)
			fixture->registers[(uint8_t)(reg + index - 1)] =
				messages[0].buf[index];
	} else if (count == 2 && messages[1].flags & I2C_M_RD) {
		if (!messages[1].buf)
			return EINVAL;
		for (unsigned index = 0; index < messages[1].len; index++) {
			uint8_t value = fixture->registers[(uint8_t)(reg + index)];
			if ((uint8_t)(reg + index) == DPS310_MEAS_CFG)
				value |= DPS310_COEF_RDY | DPS310_PRS_RDY | DPS310_TMP_RDY;
			messages[1].buf[index] = value;
		}
	} else
		return EINVAL;
	*done = count;
	return 0;
}

static uint32_t dps310_fixture_functionality(i2c_adapter *adapter)
{
	(void)adapter;
	return I2C_FUNC_I2C;
}

static bool dps310_native_channels(char *path, size_t size)
{
	static uint64_t buffer[2048];
	size_t length;
	ipcbus_view root;
	bool found = false, temperature = false, pressure = false;
	if (!path || !size || ipcbus_kproperty_get("/kernel/sensor", "Sensors",
					 buffer, sizeof(buffer), &length, NULL))
		return false;
	root = ipcbus_view_root(buffer, length, NULL);
	for (size_t index = 0; index < ipcbus_view_count(root); index++) {
		const char *candidate = ipcbus_view_string(ipcbus_view_at(root, index), NULL);
		if (!candidate || !strstr(candidate, "dps310-"))
			continue;
		if (strlcpy(path, candidate, size) >= size)
			return false;
		found = true;
		break;
	}
	if (!found || ipcbus_kproperty_get(path, "Channels", buffer,
					 sizeof(buffer), &length, NULL))
		return false;
	root = ipcbus_view_get(ipcbus_view_root(buffer, length, NULL), "channels");
	if (ipcbus_view_type(root) != IPCBUS_TYPE_ARRAY)
		return false;
	for (size_t index = 0; index < ipcbus_view_count(root); index++) {
		int64_t type;
		if (!ipcbus_view_int(ipcbus_view_get(
			ipcbus_view_at(root, index), "type"), &type))
			continue;
		if (type == SENSOR_TYPE_TEMPERATURE)
			temperature = true;
		if (type == SENSOR_TYPE_PRESSURE)
			pressure = true;
	}
	return temperature && pressure;
}

static void dps310_checks(void)
{
	static const i2c_algorithm algorithm = {
		.master_xfer = dps310_fixture_transfer,
		.functionality = dps310_fixture_functionality,
	};
	static dps310_fixture fixture;
	hwmon_device *hwmon = NULL;
	char name[64], sensor_path[192], file[256];
	bool adapter_registered = false, client_registered = false;
	int r;

	memzero(&fixture, sizeof(fixture));
	fixture.adapter = (i2c_adapter){
		.nr = -1,
		.algo = &algorithm,
		.algo_data = &fixture,
	};
	strlcpy(fixture.adapter.name, "dps310-selftest", sizeof(fixture.adapter.name));
	fixture.registers[DPS310_MEAS_CFG] = DPS310_COEF_RDY |
		DPS310_PRS_RDY | DPS310_TMP_RDY;
	r = i2c_add_adapter(&fixture.adapter);
	check(!r, "register the DPS310 I2C fixture");
	if (r)
		return;
	adapter_registered = true;
	fixture.client = (i2c_client){
		.addr = 0x76,
		.adapter = &fixture.adapter,
	};
	strlcpy(fixture.client.name, "dps310", sizeof(fixture.client.name));
	r = i2c_register_client(&fixture.client);
	if (r || !fixture.client.data)
		log_error("DPS310 fixture probe failed: %s", strerror(r));
	check(!r && fixture.client.data, "probe the DPS310 fixture");
	if (r || !fixture.client.data)
		goto done;
	client_registered = true;
	snprintf(name, sizeof(name), "dps310-%d-%02x", fixture.adapter.nr,
		 fixture.client.addr);
	hwmon = hwmon_device_get(name);
	check(hwmon != NULL, "publish the DPS310 hwmon device");
	if (hwmon) {
		snprintf(file, sizeof(file), "/class/hwmon/hwmon%u/temp1_input",
			 hwmon->id);
		check(sysfs_present(file), "publish the DPS310 temperature input");
		snprintf(file, sizeof(file), "/class/hwmon/hwmon%u/pressure1_input",
			 hwmon->id);
		check(!sysfs_present(file), "omit the DPS310 pressure hwmon input");
		(void)hwmon_device_put(hwmon);
		hwmon = NULL;
	}
	sensor_path[0] = 0;
	check(dps310_native_channels(sensor_path, sizeof(sensor_path)),
		"publish DPS310 temperature and pressure as native sensor channels");
done:
	if (hwmon)
		(void)hwmon_device_put(hwmon);
	if (client_registered)
		(void)i2c_unregister_client(&fixture.client);
	if (adapter_registered)
		(void)i2c_del_adapter(&fixture.adapter);
}

static int hwmon_sensor_selftest(void)
{
	static const hwmon_channel_info hwmon_channels[] = {
		{ .type = HWMON_SENSOR_TEMPERATURE, .number = 1, .label = "temp1" },
		{ .type = HWMON_SENSOR_PRESSURE, .number = 1, .label = "pressure1" },
		{ .type = HWMON_SENSOR_RESISTANCE, .number = 1, .label = "resistance1" },
		{ .type = HWMON_SENSOR_PWM, .number = 1, .label = "pwm1" },
	};
	static const struct sensor_channel_spec sensor_channels[] = {
		{ .type = SENSOR_TYPE_TEMPERATURE, .flags = SENSOR_CH_PROCESSED,
		  .scale = { 1, 1 }, .label = "temperature" },
		{ .type = SENSOR_TYPE_PRESSURE, .flags = SENSOR_CH_PROCESSED,
		  .scale = { 1, 1 }, .label = "pressure" },
		{ .type = SENSOR_TYPE_RESISTANCE, .flags = SENSOR_CH_PROCESSED,
		  .scale = { 1, 1 }, .label = "resistance" },
		{ .type = SENSOR_TYPE_DUTY_CYCLE, .flags = SENSOR_CH_PROCESSED,
		  .scale = { 1, 1 }, .label = "pwm" },
	};
	static struct sensor_sim sim;
	static device dev = {
		.id = "hwmon-sensor-test",
		.status = DEVICE_STARTED,
	};
	hwmon_device hwmon = {
		.name = "hwmon-sensor-test",
		.dev = &dev,
		.ops = &hwmon_fixture_ops,
		.channel_info = hwmon_channels,
		.channel_count = ARRAYLEN(hwmon_channels),
	};
	char path[128];
	bool registered = false;
	int r;

	passed = failed = 0;
	r = hwmon_device_register(&hwmon);
	check(!r, "register the hwmon fixture");
	if (r)
		goto done;
	registered = true;
	snprintf(path, sizeof(path), "/class/hwmon/hwmon%u/", hwmon.id);
	{
		char file[sizeof(path) + 32];
		snprintf(file, sizeof(file), "%s%s", path, "temp1_input");
		check(sysfs_present(file), "publish the Linux temperature input file");
		snprintf(file, sizeof(file), "%s%s", path, "temp1_label");
		check(sysfs_present(file), "publish the Linux temperature label file");
		snprintf(file, sizeof(file), "%s%s", path, "pressure1_input");
		check(!sysfs_present(file), "omit the non-Linux pressure input file");
		snprintf(file, sizeof(file), "%s%s", path, "pressure1_label");
		check(!sysfs_present(file), "omit the non-Linux pressure label file");
		snprintf(file, sizeof(file), "%s%s", path, "resistance1_input");
		check(!sysfs_present(file), "omit the non-Linux resistance input file");
		snprintf(file, sizeof(file), "%s%s", path, "resistance1_label");
		check(!sysfs_present(file), "omit the non-Linux resistance label file");
		snprintf(file, sizeof(file), "%s%s", path, "pwm1_input");
		check(!sysfs_present(file), "omit the non-Linux PWM input file");
		snprintf(file, sizeof(file), "%s%s", path, "pwm1_label");
		check(!sysfs_present(file), "omit the non-Linux PWM label file");
	}
	check(!sensor_sim_init(&sim, sensor_channels, ARRAYLEN(sensor_channels)),
		"create native pressure, resistance and PWM channels");
	if (!sim.dev)
		goto done;
	sim.sensor.name = "hwmon-native-sensor";
	r = sensor_sim_register(&sim);
	check(!r, "register the native sensor object");
	if (!r)
		check(sensor_ipcbus_path(&sim.sensor) &&
			native_channels_present(sensor_ipcbus_path(&sim.sensor)),
			"keep filtered hwmon channels in the native sensor IPCBus object");
	dps310_checks();
done:
	if (sim.dev)
		sensor_sim_destroy(&sim, NULL);
	if (registered)
		(void)hwmon_device_unregister(&hwmon);
	log_info("hwmon sensor self test done: %u passed, %u failed", passed,
		 failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(hwmon_sensor, "hwmon-sensor",
	"Linux hwmon filtering keeps native sensor channels", hwmon_sensor_selftest,
	SELFTEST_DEFAULT);
