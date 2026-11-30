// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "hinge-fold-test"
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <libfdt.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/tests/ipcbus-wait.h>
#include <kernel/tests/selftest.h>
#include <kernel/sensors/sensor.h>
#include <kernel/soc/cpu.h>
#include <kernel/task/handoff.h>
#include <kernel/task/task.h>
#include "../../ipc/ipcbus/ipcbus-private.h"
#include "../../drivers/base/bus-private.h"
#include "../fixtures/sensor-sim.h"
extern int hinge_fold_provider_probe(device *dev);
extern int hinge_fold_provider_remove(device *dev);
extern int hinge_fold_provider_rebind(device *dev);
extern task *hinge_fold_test_rebind_worker(device *dev);
extern void hinge_fold_test_set_fail_start(device *target);
extern bool hinge_fold_test_did_fail_start(void);
extern void hinge_fold_test_set_update_hook(device *target, void (*hook)(void *),
					    void *data);
extern void hinge_fold_test_set_event_hook(device *target,
						   void (*hook)(void *), void *data);
extern void hinge_fold_test_reset_stale_events(void);
extern unsigned int hinge_fold_test_stale_event_count(void);
extern void hinge_fold_test_advance_generation(device *target);
typedef struct {
	struct sensor_channel *source;
	device *dev;
	struct sensor_device sensor;
} hinge_fold_test_state;

static unsigned passed, failed;

static void check(bool ok, const char *what)
{
	if (ok) {
		passed++;
		log_debug("PASS: %s", what);
		return;
	}
	failed++;
	log_error("FAIL: %s", what);
}

static const char *hinge_path(device *dev)
{
	struct sensor_device *sensor;
	if (!dev || !dev->data)
		return "/kernel/sensor/hinge-fold";
	sensor = &((hinge_fold_test_state *)dev->data)->sensor;
	return sensor_ipcbus_path(sensor) ?: "/kernel/sensor/hinge-fold";
}

static int property(device *dev, const char *name, ipcbus_view *out)
{
	static uint8_t data[8][512];
	size_t length = 0;
	static uint64_t next_slot;
	unsigned slot = __atomic_fetch_add(&next_slot, 1, __ATOMIC_RELAXED) %
			ARRAY_SIZE(data);
	int r = ipcbus_kproperty_get(hinge_path(dev), name, data[slot],
				     sizeof(data[slot]), &length, NULL);
	if (!r)
		*out = ipcbus_view_root(data[slot], length, NULL);
	return r;
}

static bool denied_getter(device *dev, const char *name)
{
	ipcbus_kread read = { .uid = 1234, .gid = 1234, .pid = 42, .tgid = 42 };
	ipcbus_property *prop = NULL;
	ipcbus_pvalue *value = NULL;
	int r = ipcbus_property_lookup(hinge_path(dev), name, NULL, 0, &prop,
				       NULL);
	if (!r)
		r = ipcbus_property_refresh(prop, &value, &read);
	if (value)
		ipcbus_pvalue_put(value);
	if (prop)
		ipcbus_property_put(prop);
	return r == -EACCES || r == EACCES;
}

struct hinge_snapshot_test {
	device *consumer;
	completion entered;
	completion release;
	completion reader_started;
	completion reader_done;
	bool coherent;
};

struct hinge_watch_test {
	bool recovered;
	unsigned int gone;
};

static void hinge_downstream_event(struct sensor_watch *watch,
				   const struct sensor_event *event, void *private)
{
	struct hinge_watch_test *test = private;
	(void)watch;
	if (!event || !test)
		return;
	if (event->kind == SENSOR_EVENT_SAMPLE && event->value == 12000000)
		__atomic_store_n(&test->recovered, true, __ATOMIC_RELEASE);
	else if (event->kind == SENSOR_EVENT_GONE)
		__atomic_add_fetch(&test->gone, 1, __ATOMIC_RELAXED);
}

static bool wait_hinge_posture(device *consumer, int64_t angle,
				       const char *posture)
{
	ipcbus_view state;
	int64_t observed;
	bool available;
	const char *observed_posture;

	for (unsigned int attempt = 0; attempt < 100; attempt++) {
		if (!property(consumer, "HingeState", &state) &&
		    ipcbus_view_bool(ipcbus_view_get(state, "available"),
				     &available) && available &&
		    ipcbus_view_int(ipcbus_view_get(state, "angle"), &observed) &&
		    observed == angle) {
			observed_posture = ipcbus_view_string(
				ipcbus_view_get(state, "posture"), NULL);
			if (observed_posture && !strcmp(observed_posture, posture))
				return true;
		}
		task_msleep(10);
	}
	return false;
}

static void hinge_snapshot_pause(void *data)
{
	struct hinge_snapshot_test *test = data;
	complete(&test->entered);
	(void)selftest_wait_completion(&test->release);
}

static int hinge_snapshot_reader(void *data)
{
	struct hinge_snapshot_test *test = data;
	ipcbus_view state;
	int64_t angle;
	bool available;
	const char *posture;

	complete(&test->reader_started);
	if (!property(test->consumer, "HingeState", &state) &&
	    ipcbus_view_bool(ipcbus_view_get(state, "available"), &available) &&
	    ipcbus_view_int(ipcbus_view_get(state, "angle"), &angle)) {
		posture = ipcbus_view_string(ipcbus_view_get(state, "posture"), NULL);
		test->coherent = available && angle == 45 && posture &&
				 !strcmp(posture, "tabletop");
	}
	complete(&test->reader_done);
	return 0;
}

struct hinge_getter_test {
	device *consumer;
	int64_t angle;
	const char *posture;
	bool ok;
};

static int hinge_getter_worker(void *data)
{
	struct hinge_getter_test *test = data;
	ipcbus_view state;
	bool available;
	int64_t angle;
	const char *posture;

	test->ok = !property(test->consumer, "HingeState", &state) &&
		ipcbus_view_bool(ipcbus_view_get(state, "available"), &available) &&
		available && ipcbus_view_int(ipcbus_view_get(state, "angle"), &angle) &&
		angle == test->angle &&
		(posture = ipcbus_view_string(ipcbus_view_get(state, "posture"),
							NULL)) &&
		!strcmp(posture, test->posture);
	return 0;
}

static void hinge_cross_cpu_getter_test(device *consumer, int64_t angle,
						const char *posture)
{
	struct hinge_getter_test test = {
		.consumer = consumer, .angle = angle, .posture = posture,
	};
	task *worker = task_create_kernel_ex("hinge-cross-cpu-getter",
					     hinge_getter_worker, &test,
					     TASK_PRIORITY_DEFAULT, false);
		bool second_cpu = cpus_virt_map[1] &&
			cpus_virt_map[1]->status == CPU_RUNNING;
		int bind = second_cpu && worker ? task_bind_cpu(worker, 1) : 0;
		int start = worker ? task_start(worker) : ENOMEM;

		check(worker && (!second_cpu || !bind) && !start,
		      "start the hinge getter on a second CPU when available");
		if (worker)
			(void)task_join(worker, NULL);
		check(test.ok, second_cpu ?
		      "cross-CPU getter observes one coherent hinge snapshot" :
		      "single-CPU getter observes one coherent hinge snapshot");
}

static void hinge_old_callback_pause(void *data)
{
	struct hinge_snapshot_test *test = data;
	complete(&test->entered);
	(void)selftest_wait_completion(&test->release);
}

static void hinge_initial_error_test(const driver *driver, bool out_of_range)
{
	static struct sensor_sim source;
	static struct sensor_sim_dt fixture;
	static const struct sensor_channel_spec channel = {
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_PROCESSED,
		.scale = { 1, 1 },
	};
	device *consumer = NULL;
	ipcbus_view state;
	bool available = true;
	int result = ENOMEM;

	if (sensor_sim_init(&source, &channel, 1) ||
	    sensor_sim_dt_init(&fixture, &source, false))
		goto out;
	source.error = out_of_range ? 0 : EIO;
	source.raw[0] = out_of_range ? 190000000 : 45000000;
	if (device_register(drv_system, source.dev) ||
	    sensor_sim_register(&source))
		goto out;
	consumer = device_create_by_driver(driver);
	if (!consumer)
		goto out;
	consumer->of = fixture.consumer;
	result = hinge_fold_provider_probe(consumer);
	check(!result, out_of_range ?
	      "initial ERANGE leaves an unavailable provider online" :
	      "initial source EIO leaves an unavailable provider online");
	if (result)
		goto out;
	check(!property(consumer, "HingeState", &state) &&
	      ipcbus_view_bool(ipcbus_view_get(state, "available"), &available) &&
	      !available && ipcbus_view_is_null(ipcbus_view_get(state, "angle")) &&
	      !strcmp(ipcbus_view_string(ipcbus_view_get(state, "posture"), NULL),
		      "unknown"),
	      out_of_range ?
	      "initial ERANGE publishes unknown instead of failing probe" :
	      "initial source EIO publishes unknown instead of failing probe");
	source.error = 0;
	source.raw[0] = 45000000;
	for (unsigned int attempt = 0; attempt < 30; attempt++) {
		if (!property(consumer, "HingeState", &state) &&
		    ipcbus_view_bool(ipcbus_view_get(state, "available"), &available) &&
		    available)
			break;
		task_msleep(20);
	}
	check(available && ipcbus_view_int(ipcbus_view_get(state, "angle"),
					       &(int64_t){ 0 }),
	      out_of_range ? "initial ERANGE source recovers after a bad sample" :
	      "initial source recovers after a transient read error");
	hinge_fold_provider_remove(consumer);
out:
	if (consumer) {
		device_mem_free_all(consumer);
		free(consumer->data);
		free(consumer);
	}
	sensor_sim_destroy(&source, &fixture);
}

static void hinge_dt_config_test(const driver *driver)
{
	static struct sensor_sim source;
	static struct sensor_sim_dt fixture;
	static const struct sensor_channel_spec channel = {
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_PROCESSED,
		.scale = { 1, 1 },
	};
	device *consumer = NULL;
	ipcbus_view state;
	fdt32_t thresholds[] = {
		cpu_to_fdt32(20), cpu_to_fdt32(50),
		cpu_to_fdt32(100), cpu_to_fdt32(160),
	};
	fdt32_t deadband = cpu_to_fdt32(5);
	int result = ENOMEM;
	int device_result, sensor_result;
	int64_t angle = -1, initial_revision = -1, current_revision = -1;

	if (sensor_sim_init(&source, &channel, 1) ||
	    sensor_sim_dt_init(&fixture, &source, false))
		goto out;
	if (fdt_setprop(fixture.tree, fixture.consumer.node,
			"fold-angle-thresholds-deg", thresholds, sizeof(thresholds)) ||
	    fdt_setprop(fixture.tree, fixture.consumer.node,
			"fold-deadband-deg", &deadband, sizeof(deadband)))
		goto out;
	source.raw[0] = 25000000;
	device_result = device_register(drv_system, source.dev);
	sensor_result = device_result ? device_result : sensor_sim_register(&source);
	if (device_result || sensor_result) {
		log_error("DT positive fixture registration device=%d sensor=%d",
			   device_result, sensor_result);
		goto out;
	}
	consumer = device_create_by_driver(driver);
	if (!consumer)
		goto out;
	consumer->of = fixture.consumer;
	if (device_register(drv_system, consumer))
		goto out;
	result = hinge_fold_provider_probe(consumer);
	if (result)
		log_error("DT positive fixture probe result=%d io_channels=%d", result,
			   of_count_phandle_with_args(&fixture.consumer, "io-channels",
							      "#io-channel-cells"));
	check(!result, "DT positive fixture setup and probe succeeds");
	if (!result) {
		result = property(consumer, "HingeState", &state);
		if (!result && (!ipcbus_view_int(ipcbus_view_get(state, "angle"),
						  &angle) ||
					 !ipcbus_view_int(ipcbus_view_get(state, "revision"),
						  &initial_revision)))
			result = EINVAL;
		check(!result && angle == 25 &&
		      !strcmp(ipcbus_view_string(ipcbus_view_get(state, "posture"),
						      NULL), "book"),
		      "DT thresholds drive the initial posture");
		source.raw[0] = 28000000;
		task_msleep(100);
		check(!property(consumer, "HingeState", &state) &&
		      ipcbus_view_int(ipcbus_view_get(state, "revision"),
					      &current_revision) &&
		      ipcbus_view_int(ipcbus_view_get(state, "angle"), &angle) &&
		      current_revision == initial_revision && angle == 25,
		      "DT deadband suppresses a small movement");
		source.raw[0] = 56000000;
		task_msleep(100);
		check(!property(consumer, "HingeState", &state) &&
		      ipcbus_view_int(ipcbus_view_get(state, "angle"), &angle) &&
		      angle == 56 &&
		      !strcmp(ipcbus_view_string(ipcbus_view_get(state, "posture"),
						      NULL), "tabletop"),
		      "DT deadband accepts a larger movement");
		hinge_fold_provider_remove(consumer);
	}
out:
	if (consumer) {
		if (consumer->bus_registered)
			device_unregister(consumer);
		device_mem_free_all(consumer);
		free(consumer->data);
		free(consumer);
	}
	sensor_sim_destroy(&source, &fixture);
}

static void hinge_invalid_dt_test(const driver *driver, bool invalid_deadband)
{
	static struct sensor_sim source;
	static struct sensor_sim_dt fixture;
	static const struct sensor_channel_spec channel = {
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_PROCESSED,
		.scale = { 1, 1 },
	};
	fdt32_t thresholds[] = {
		cpu_to_fdt32(20), cpu_to_fdt32(50), cpu_to_fdt32(100),
	};
	fdt32_t deadband = cpu_to_fdt32(0);
	device *consumer = NULL;
	int result = ENOMEM;
	bool unpublished = false;

	if (sensor_sim_init(&source, &channel, 1) ||
	    sensor_sim_dt_init(&fixture, &source, false))
		goto out;
	if (invalid_deadband ?
	    fdt_setprop(fixture.tree, fixture.consumer.node,
			"fold-deadband-deg", &deadband, sizeof(deadband)) :
	    fdt_setprop(fixture.tree, fixture.consumer.node,
			"fold-angle-thresholds-deg", thresholds, sizeof(thresholds)))
		goto out;
	source.raw[0] = 45000000;
	if (device_register(drv_system, source.dev) || sensor_sim_register(&source))
		goto out;
	consumer = device_create_by_driver(driver);
	if (!consumer)
		goto out;
	consumer->of = fixture.consumer;
	result = hinge_fold_provider_probe(consumer);
	unpublished = !sensor_ipcbus_path(
		&((hinge_fold_test_state *)consumer->data)->sensor);
out:
	check(result == EINVAL && unpublished,
	      invalid_deadband ? "reject malformed DT deadband" :
				 "reject malformed DT angle thresholds");
	if (consumer) {
		if (!result)
			hinge_fold_provider_remove(consumer);
		device_mem_free_all(consumer);
		free(consumer->data);
		free(consumer);
	}
	sensor_sim_destroy(&source, &fixture);
}

static void invalid_scale_test(const driver *driver)
{
	static struct sensor_sim source;
	static struct sensor_sim_dt fixture;
	const struct sensor_channel_spec channel = {
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_RAW | SENSOR_CH_PROCESSED,
		.scale = { -1, 1 },
	};
	device *consumer = NULL;
	int registration = ENOMEM, probe = ENOMEM;
	bool unpublished = false;

	if (sensor_sim_init(&source, &channel, 1) ||
	    sensor_sim_dt_init(&fixture, &source, false))
		goto out;
	strcpy(source.dev->id, "hinge-invalid-direction");
	source.raw[0] = 45000000;
	if (device_register(drv_system, source.dev) ||
	    (registration = sensor_sim_register(&source)))
		goto out;
	consumer = device_create_by_driver(driver);
	if (!consumer)
		goto out;
	strcpy(consumer->id, "hinge-invalid-direction-consumer");
	consumer->of = fixture.consumer;
	probe = hinge_fold_provider_probe(consumer);
	unpublished = !sensor_ipcbus_path(
		&((hinge_fold_test_state *)consumer->data)->sensor);
out:
	check(registration == 0 && probe == EINVAL && unpublished,
		  "reject a hinge source with a reversing scale");
	if (consumer) {
		if (!probe)
			hinge_fold_provider_remove(consumer);
		device_mem_free_all(consumer);
		free(consumer->data);
		free(consumer);
	}
	sensor_sim_destroy(&source, &fixture);
}

static void invalid_source_test(const driver *driver,
				const struct sensor_channel_spec *channel,
				const char *description)
{
	static struct sensor_sim source;
	static struct sensor_sim_dt fixture;
	device *consumer = NULL;
	int result = ENOMEM;
	bool unpublished = false;

	if (sensor_sim_init(&source, channel, 1))
		goto out;
	if (sensor_sim_dt_init(&fixture, &source, false))
		goto out;
	strcpy(source.dev->id, "hinge-invalid-source");
	source.raw[0] = 45000000;
	if (device_register(drv_system, source.dev) || sensor_sim_register(&source))
		goto out;
	consumer = device_create_by_driver(driver);
	if (!consumer)
		goto out;
	strcpy(consumer->id, "hinge-invalid-consumer");
	consumer->of = fixture.consumer;
	result = hinge_fold_provider_probe(consumer);
	unpublished = !sensor_ipcbus_path(
		&((hinge_fold_test_state *)consumer->data)->sensor);
	if (!result)
		hinge_fold_provider_remove(consumer);
out:
	check(result == EINVAL && unpublished, description);
	if (consumer) {
		device_mem_free_all(consumer);
		free(consumer->data);
		free(consumer);
	}
	sensor_sim_destroy(&source, &fixture);
}

static void invalid_io_channels_test(const driver *driver)
{
	static struct sensor_sim source;
	static struct sensor_sim_dt fixture;
	static const struct sensor_channel_spec channel = {
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_PROCESSED,
		.scale = { 1, 1 },
	};
	fdt32_t channels[] = {
		cpu_to_fdt32(1), cpu_to_fdt32(0),
		cpu_to_fdt32(1), cpu_to_fdt32(0),
	};
	device *consumer = NULL;
	int result = ENOMEM;

	if (sensor_sim_init(&source, &channel, 1) ||
	    sensor_sim_dt_init(&fixture, &source, false) ||
	    fdt_setprop(fixture.tree, fixture.consumer.node, "io-channels",
			channels, sizeof(channels)))
		goto out;
	source.raw[0] = 45000000;
	if (device_register(drv_system, source.dev) ||
	    sensor_sim_register(&source))
		goto out;
	consumer = device_create_by_driver(driver);
	if (!consumer)
		goto out;
	consumer->of = fixture.consumer;
	result = hinge_fold_provider_probe(consumer);
	check(result == EINVAL,
	      "reject an io-channels list with more than one source");
	if (!result)
		hinge_fold_provider_remove(consumer);
out:
	if (consumer) {
		device_mem_free_all(consumer);
		free(consumer->data);
		free(consumer);
	}
	sensor_sim_destroy(&source, &fixture);
}

static void invalid_virtual_source_test(const driver *driver)
{
	static struct sensor_sim source;
	static struct sensor_sim_dt fixture;
	static const struct sensor_channel_spec channel = {
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_PROCESSED,
		.scale = { 1, 1 },
	};
	device *consumer = NULL;
	int result = ENOMEM;

	if (sensor_sim_init(&source, &channel, 1) ||
	    sensor_sim_dt_init(&fixture, &source, false))
		goto out;
	source.sensor.name = "hinge-fold";
	source.raw[0] = 45000000;
	if (device_register(drv_system, source.dev) ||
	    sensor_sim_register(&source))
		goto out;
	consumer = device_create_by_driver(driver);
	if (!consumer)
		goto out;
	consumer->of = fixture.consumer;
	result = hinge_fold_provider_probe(consumer);
	check(result == EINVAL,
	      "reject a virtual hinge provider as a chained source");
	if (!result)
		hinge_fold_provider_remove(consumer);
out:
	if (consumer) {
		device_mem_free_all(consumer);
		free(consumer->data);
		free(consumer);
	}
	sensor_sim_destroy(&source, &fixture);
}

static void invalid_processed_scale_test(const driver *driver)
{
	static struct sensor_sim source;
	static struct sensor_sim_dt fixture;
	const struct sensor_channel_spec channel = {
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_PROCESSED,
		.scale = { 2, 1 },
	};
	device *consumer = NULL;
	int registration = 0, probe = 0;
	bool unpublished = false;

	if (sensor_sim_init(&source, &channel, 1) ||
	    sensor_sim_dt_init(&fixture, &source, false))
		goto out;
	strcpy(source.dev->id, "hinge-invalid-scale");
	if (device_register(drv_system, source.dev))
		goto out;
	consumer = device_create_by_driver(driver);
	if (!consumer)
		goto out;
	strcpy(consumer->id, "hinge-invalid-scale-consumer");
	consumer->of = fixture.consumer;
	registration = sensor_sim_register(&source);
	probe = hinge_fold_provider_probe(consumer);
	unpublished = !sensor_ipcbus_path(
		&((hinge_fold_test_state *)consumer->data)->sensor);
	if (!probe)
		hinge_fold_provider_remove(consumer);
out:
	check(registration == EINVAL && probe == EPROBE_DEFER && unpublished,
	      "reject a processed source with a non-unit scale");
	if (consumer) {
		device_mem_free_all(consumer);
		free(consumer->data);
		free(consumer);
	}
	sensor_sim_destroy(&source, &fixture);
}

static void converted_source_test(const driver *driver)
{
	static struct sensor_sim source;
	static struct sensor_sim_dt fixture;
	const struct sensor_channel_spec channel = {
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_RAW | SENSOR_CH_PROCESSED,
		.scale = { 1000000, 1 },
		.offset = 1,
	};
	device *consumer = NULL;
	struct sensor_channel *output = NULL;
	ipcbus_view angle_view;
	int result = ENOMEM;
	int64_t angle = -1;
	int scaled = -1;

	if (sensor_sim_init(&source, &channel, 1) ||
	    sensor_sim_dt_init(&fixture, &source, false))
		goto out;
	strcpy(source.dev->id, "hinge-converted-source");
	source.raw[0] = 45;
	if (device_register(drv_system, source.dev) || sensor_sim_register(&source))
		goto out;
	consumer = device_create_by_driver(driver);
	if (!consumer)
		goto out;
	strcpy(consumer->id, "hinge-converted-consumer");
	consumer->of = fixture.consumer;
	result = hinge_fold_provider_probe(consumer);
	if (!result) {
		result = property(consumer, "Angle", &angle_view);
		if (!result && !ipcbus_view_int(angle_view, &angle))
			result = EINVAL;
		output = sensor_channel_get_device(
			&((hinge_fold_test_state *)consumer->data)->sensor, 0);
		if (!result && (!output || sensor_channel_read_scaled(output, 0,
							 &scaled) || scaled != 46))
			result = EINVAL;
		if (output) {
			sensor_channel_put(output);
			output = NULL;
		}
		hinge_fold_provider_remove(consumer);
	}
out:
	check(!result && angle == 46 && scaled == 46,
	      "apply scale and offset through the standard scaled read");
	if (consumer) {
		device_mem_free_all(consumer);
		free(consumer->data);
		free(consumer);
	}
	sensor_sim_destroy(&source, &fixture);
}

static void hinge_event_sequence_test(ipcbus_kconn *events)
{
	struct ipcbus_recv_ent event;
	int64_t last_revision = -1;
	bool ordered = true, saw_gone = false, saw_rebind = false;
	size_t count;

	if (!events) {
		check(false, "hinge events retain ordered coherent snapshots");
		return;
	}
	while (!ipcbus_kconn_recv(events, NULL, 0, &event, 1, 0, &count) && count) {
		ipcbus_view value = ipcbus_kconn_value(events, &event);
		int64_t revision, angle;
		bool available;
		const char *posture = ipcbus_view_string(
			ipcbus_view_get(value, "posture"), NULL);
		bool valid = event.type == IPCBUS_MSG_EVENT && posture &&
			ipcbus_view_bool(ipcbus_view_get(value, "available"), &available) &&
			ipcbus_view_int(ipcbus_view_get(value, "revision"), &revision) &&
			revision > last_revision;

		if (valid && available) {
			valid = ipcbus_view_int(ipcbus_view_get(value, "angle"), &angle) &&
				angle >= 0 && angle <= 180;
			if (valid && saw_gone)
				saw_rebind = true;
			if (valid) {
				const char *expected = angle <= 15 ? "folded" :
					angle >= 170 ? "flat" :
					angle >= 30 && angle <= 155 ? "tabletop" : "book";
				valid = !strcmp(posture, expected);
			}
		} else if (valid) {
			valid = !strcmp(posture, "unknown");
			saw_gone = true;
		}
		if (!valid)
			ordered = false;
		else
			last_revision = revision;
		if (event.off != IPCBUS_OFF_NONE)
			(void)ipcbus_kconn_recv(events, &event.handle, 1, NULL,
						0, 0, &count);
	}
	check(ordered && saw_gone && saw_rebind,
	      "hinge events retain ordered coherent snapshots");
}

static int unregister_source(void *data)
{
	sensor_sim_unregister(data);
	return 0;
}

static void watch_setup_loss_test(device *consumer, struct sensor_sim *source)
{
	completion entered, release;
	ipcbus_view state;
	int64_t before = 0, after = 0;
	bool available = true, ready = false, recovered = false;
	task *remover = NULL;

	sensor_sim_unregister(source);
	for (unsigned int i = 0; i < 100; i++) {
		if (!property(consumer, "HingeState", &state) &&
		    ipcbus_view_bool(ipcbus_view_get(state, "available"), &available) &&
		    !available &&
		    ipcbus_view_int(ipcbus_view_get(state, "revision"), &before))
			break;
		task_msleep(10);
	}
	completion_init(&entered, "hinge-source-read");
	completion_init(&release, "hinge-source-release");
	source->block_entered = &entered;
	source->block_release = &release;
	source->block_read = true;
	if (before && !sensor_sim_register(source) &&
	    !wait_for_completion_timeout(&entered, 2000)) {
		remover = task_create_kernel_ex("hinge-source-remove",
			unregister_source, source, TASK_PRIORITY_DEFAULT, false);
		if (remover && task_start(remover)) {
			task_free(remover);
			remover = NULL;
		}
		for (unsigned int i = 0; remover && i < 100; i++) {
			if (!sensor_device_generation(&source->sensor)) {
				ready = true;
				break;
			}
			task_msleep(10);
		}
	}
	complete_all(&release);
	if (remover)
		(void)task_join(remover, NULL);
	sensor_sim_unregister(source);
	source->block_read = false;
	source->block_entered = NULL;
	source->block_release = NULL;
	/* A recovered source makes the retry worker finish the failed attempt. */
	if (!sensor_sim_register(source)) {
		for (unsigned int i = 0; i < 200; i++) {
			if (!property(consumer, "HingeState", &state) &&
			    ipcbus_view_bool(ipcbus_view_get(state, "available"), &available) &&
			    available &&
			    ipcbus_view_int(ipcbus_view_get(state, "revision"), &after)) {
				recovered = true;
				break;
			}
			task_msleep(10);
		}
	}
	check(ready && recovered && after == before + 1,
	      "watch setup loss publishes only the lasting recovery");
}

static int hinge_fold_selftest(void)
{
	const driver *driver = driver_find_by_id("hinge-fold");
	static struct sensor_sim source = { 0 };
	static struct sensor_sim_dt fixture = { 0 };
	static struct hinge_snapshot_test snapshot;
	static struct sensor_channel_spec channels[] = {
		{ .type = SENSOR_TYPE_HINGE_ANGLE,
		  .flags = SENSOR_CH_PROCESSED,
		  .scale = { 1, 1 } },
	};
	device *consumer = NULL, *consumer2 = NULL;
	ipcbus_kconn *events = NULL;
	ipcbus_ksub *subscription = NULL;
	ipcbus_view state, posture;
	struct sensor_channel *hinge_channel = NULL;
	struct sensor_watch *hinge_watch = NULL;
	struct hinge_watch_test hinge_watch_state = { 0 };
	int64_t angle = 0, revision = 0;
	int64_t before, after;
	bool available;
	passed = failed = 0;
	check(!!driver, "locate the hinge fold provider");
	if (!driver)
		goto out;
	if (sensor_sim_init(&source, channels, 1)) {
		check(false, "construct the hinge source fixture");
		goto out;
	}
	source.dev->of = fixture.provider;
	if (sensor_sim_dt_init(&fixture, &source, false)) {
		check(false, "construct the hinge source fixture");
		goto out;
	}
	source.raw[0] = 45000000;
	strcpy(source.dev->id, "hinge-source-fixture");
	consumer = device_create_by_driver(driver);
	check(!!consumer, "allocate the hinge consumer device");
	if (!consumer)
		goto out;
	strcpy(consumer->id, "hinge-fold-fixture");
	consumer->of = fixture.consumer;
	check(!device_register(drv_system, consumer) &&
		      driver_call_probe(consumer) == EPROBE_DEFER,
	      "defer the DT-described hinge provider");
	check(!sensor_sim_register(&source) &&
		      !device_register(drv_system, source.dev) &&
		      device_probe_all() > 0,
	      "register the source and retry deferred providers");
	{
		struct sensor_channel *resolved =
			sensor_channel_get_index(consumer, 0);
		check(!!resolved, "resolve the DT-described source channel");
		sensor_channel_put(resolved);
	}
	task_msleep(30);
	check(!property(consumer, "HingeState", &state) &&
		      !property(consumer, "Posture", &posture) &&
		      ipcbus_view_int(ipcbus_view_get(state, "revision"),
				      &revision) &&
		      ipcbus_view_int(ipcbus_view_get(state, "angle"),
				      &angle) &&
		      angle == 45,
	      "hinge provider publishes the initial state");
	hinge_channel = sensor_channel_get_device(
		&((hinge_fold_test_state *)consumer->data)->sensor, 0);
	check(hinge_channel && !sensor_channel_watch(hinge_channel,
			&(struct sensor_watch_config){
				.kind = SENSOR_WATCH_PERIODIC,
				.period_ns = 20000000ULL,
			}, hinge_downstream_event, &hinge_watch_state, &hinge_watch),
		  "watch the hinge output channel");
	if (hinge_channel)
		sensor_channel_put(hinge_channel);
	hinge_channel = NULL;
	check(denied_getter(consumer, "HingeState") &&
		      denied_getter(consumer, "Posture") &&
		      denied_getter(consumer, "Angle"),
	      "hinge outputs deny non-root reads");
	{
		completion blocked_entered, blocked_release;
		completion_init(&blocked_entered, "hinge-blocked-read-entered");
		completion_init(&blocked_release, "hinge-blocked-read-release");
		source.block_read = true;
		source.block_entered = &blocked_entered;
		source.block_release = &blocked_release;
		check(!wait_for_completion_timeout(&blocked_entered, 1000),
		      "source watch reaches the blocked read fixture");
		task_msleep(140);
		check(!property(consumer, "HingeState", &state) &&
		      ipcbus_view_bool(ipcbus_view_get(state, "available"),
					       &available) && !available,
		      "watchdog expires a silent source without a read error");
		complete_all(&blocked_release);
		source.block_read = false;
		source.block_entered = NULL;
		source.block_release = NULL;
	}
	source.raw[0] = 14500000;
	task_msleep(120);
	check(!property(consumer, "HingeState", &state) &&
	      ipcbus_view_int(ipcbus_view_get(state, "angle"), &angle) &&
	      angle == 15 &&
	      !strcmp(ipcbus_view_string(ipcbus_view_get(state, "posture"), NULL),
		      "folded"),
	      "half-up rounding maps 14.5 degrees to the 15-degree boundary");
	source.raw[0] = 15000000;
	task_msleep(100);
	check(!property(consumer, "HingeState", &state) &&
	      ipcbus_view_int(ipcbus_view_get(state, "angle"), &angle) && angle == 15 &&
	      !strcmp(ipcbus_view_string(ipcbus_view_get(state, "posture"), NULL),
		      "folded"),
	      "exact 15-degree boundary is folded");
	source.raw[0] = 30000000;
	task_msleep(100);
	check(!property(consumer, "HingeState", &state) &&
	      ipcbus_view_int(ipcbus_view_get(state, "angle"), &angle) && angle == 30 &&
	      !strcmp(ipcbus_view_string(ipcbus_view_get(state, "posture"), NULL),
		      "tabletop"),
	      "exact 30-degree boundary is tabletop");
	source.raw[0] = 155000000;
	task_msleep(100);
	check(!property(consumer, "HingeState", &state) &&
	      ipcbus_view_int(ipcbus_view_get(state, "angle"), &angle) && angle == 155 &&
	      !strcmp(ipcbus_view_string(ipcbus_view_get(state, "posture"), NULL),
		      "tabletop"),
	      "exact 155-degree boundary is tabletop");
	source.raw[0] = 170000000;
	task_msleep(100);
	check(!property(consumer, "HingeState", &state) &&
	      ipcbus_view_int(ipcbus_view_get(state, "angle"), &angle) && angle == 170 &&
	      !strcmp(ipcbus_view_string(ipcbus_view_get(state, "posture"), NULL),
		      "flat"),
	      "exact 170-degree boundary is flat");
	hinge_cross_cpu_getter_test(consumer, 170, "flat");
	{
		uint8_t data[2048];
		size_t length = 0;
		ipcbus_view channels;
		check(!ipcbus_kproperty_get(hinge_path(consumer), "Channels", data,
					     sizeof(data), &length, NULL) &&
			      (channels = ipcbus_view_get(
				      ipcbus_view_root(data, length, NULL), "channels"),
			      ipcbus_view_count(channels) == 1) &&
			      ipcbus_view_int(ipcbus_view_get(
				      ipcbus_view_at(channels, 0), "max"), &angle) &&
			      angle == 180000000,
		      "hinge output metadata uses microdegree bounds");
	}
	source.error = EIO;
	available = true;
	for (unsigned int attempt = 0; attempt < 50; attempt++) {
		task_msleep(20);
		if (!property(consumer, "HingeState", &state) &&
		    ipcbus_view_bool(ipcbus_view_get(state, "available"), &available) &&
		    !available)
			break;
	}
	check(!property(consumer, "HingeState", &state) &&
	      ipcbus_view_bool(ipcbus_view_get(state, "available"), &available) &&
	      !available && ipcbus_view_is_null(ipcbus_view_get(state, "angle")) &&
	      !strcmp(ipcbus_view_string(ipcbus_view_get(state, "posture"), NULL),
		      "unknown"),
	      "sustained EIO expires the valid hinge snapshot");
	check(ipcbus_view_int(ipcbus_view_get(state, "revision"), &before),
	      "EIO expiry publishes a revision");
	task_msleep(140);
	check(!property(consumer, "HingeState", &state) &&
	      ipcbus_view_int(ipcbus_view_get(state, "revision"), &after) &&
	      after == before && sensor_watch_alive(hinge_watch) == 0,
	      "EIO does not churn revisions or kill downstream watches");
	source.error = 0;
	source.raw[0] = 45000000;
	for (unsigned int attempt = 0; attempt < 20; attempt++) {
		if (!property(consumer, "HingeState", &state) &&
		    ipcbus_view_bool(ipcbus_view_get(state, "available"), &available) &&
		    available)
			break;
		task_msleep(20);
	}
	check(available && sensor_watch_alive(hinge_watch) == 0,
	      "a fresh valid sample restores the existing watch");
	check(!property(consumer, "HingeState", &state) &&
	      ipcbus_view_int(ipcbus_view_get(state, "revision"), &revision),
	      "read the new revision after source recovery");
	consumer2 = device_create_by_driver(driver);
	check(!!consumer2, "allocate a second hinge consumer");
	if (consumer2) {
		ipcbus_view second_angle;
		strcpy(consumer2->id, "hinge-fold-fixture-2");
		consumer2->of = fixture.consumer;
		check(!device_register(drv_system, consumer2) &&
			      driver_call_probe(consumer2) == 0 &&
			      !property(consumer2, "Angle", &second_angle) &&
			      ipcbus_view_int(second_angle, &angle) &&
			      angle == 45,
		      "a second hinge provider has an independent output");
		if (consumer2->bus_registered) {
			device_unregister(consumer2);
			device_bus_flush();
		}
	}
	before = revision;
	source.raw[0] = 47000000;
	task_msleep(120);
	check(!property(consumer, "HingeState", &state) &&
		      ipcbus_view_int(ipcbus_view_get(state, "revision"),
				      &after) &&
		      after == before,
	      "noise below the angle threshold is filtered");
	source.raw[0] = 42000000;
	task_msleep(120);
	check(!property(consumer, "HingeState", &state) &&
		      ipcbus_view_int(ipcbus_view_get(state, "revision"),
				      &after) &&
		      after == before + 1,
	      "a real angle change commits one revision");
	check(!ipcbus_kconn_create(0, &events) &&
		      !ipcbus_kconn_subscribe(events, hinge_path(consumer),
					      "Changed", 0, &subscription),
	      "subscribe to hinge state changes");
	if (events) {
		struct ipcbus_recv_ent event;
		size_t count = 0;
		if (!ipcbus_kconn_recv(events, NULL, 0, &event, 1, 0, &count) &&
		    count)
			(void)ipcbus_kconn_recv(events, &event.handle, 1, NULL,
						0, 0, &count);
	}
	source.raw[0] = 180000000;
	task_msleep(120);
	check(!property(consumer, "HingeState", &state) &&
		      ipcbus_view_int(ipcbus_view_get(state, "angle"),
				      &angle) &&
		      angle == 180 &&
		      ipcbus_view_int(ipcbus_view_get(state, "revision"),
				      &before) &&
		      !strcmp(ipcbus_view_string(
				      ipcbus_view_get(state, "posture"), NULL),
			      "flat"),
	      "the upper hinge boundary is published");
	if (events) {
		struct ipcbus_recv_ent event;
		size_t count = 0;
		int result = ipcbus_kconn_recv(events, NULL, 0, &event, 1, 200,
					       &count);
		bool matches = false;
		if (!result && count == 1) {
			ipcbus_view value = ipcbus_kconn_value(events, &event);
			const char *event_posture = ipcbus_view_string(
				ipcbus_view_get(value, "posture"), NULL);
			int64_t event_revision, event_angle;
			bool event_available;
			matches = ipcbus_view_bool(ipcbus_view_get(value, "available"),
						   &event_available) && event_available &&
				  ipcbus_view_int(ipcbus_view_get(value, "angle"),
						  &event_angle) && event_angle == 180 &&
				  ipcbus_view_int(ipcbus_view_get(value, "revision"),
						  &event_revision) && event_revision == before &&
				  event_posture && !strcmp(event_posture, "flat");
		}
		check(matches, "change event matches the published state revision");
		if (!result && count)
			(void)ipcbus_kconn_recv(events, &event.handle, 1, NULL,
						0, 0, &count);
	}
	for (unsigned int attempt = 0; attempt < 4; attempt++) {
		source.raw[0] = attempt % 2 ? 180000000 : 179000000;
		task_msleep(80);
	}
	check(!property(consumer, "HingeState", &state) &&
		      ipcbus_view_int(ipcbus_view_get(state, "revision"),
				      &after) &&
		      after == before,
	      "upper endpoint jitter does not change the revision");
	if (events) {
		struct ipcbus_recv_ent event;
		size_t count = 0;
		int result = ipcbus_kconn_recv(events, NULL, 0, &event, 1, 0,
					       &count);
		check((!result && !count) || result == ETIMEDOUT ||
			      result == EAGAIN,
		      "upper endpoint jitter emits no event");
		if (!result && count)
			(void)ipcbus_kconn_recv(events, &event.handle, 1, NULL,
						0, 0, &count);
	}
	source.raw[0] = -1;
	task_msleep(40);
	check(!property(consumer, "HingeState", &state) &&
		      ipcbus_view_int(ipcbus_view_get(state, "revision"),
				      &after) &&
		      after == before + 1 &&
		      ipcbus_view_bool(ipcbus_view_get(state, "available"),
				       &available) && !available &&
		      ipcbus_view_is_null(ipcbus_view_get(state, "angle")) &&
		      !strcmp(ipcbus_view_string(ipcbus_view_get(state, "posture"),
					       NULL), "unknown"),
		      "out-of-range readings immediately invalidate the snapshot");
	source.raw[0] = 0;
	task_msleep(120);
	check(!property(consumer, "HingeState", &state) &&
		      ipcbus_view_int(ipcbus_view_get(state, "angle"),
				      &angle) &&
		      angle == 0 &&
		      ipcbus_view_int(ipcbus_view_get(state, "revision"),
				      &before),
	      "the lower hinge boundary is published");
	for (unsigned int attempt = 0; attempt < 4; attempt++) {
		source.raw[0] = attempt % 2 ? 0 : 1000000;
		task_msleep(80);
	}
	check(!property(consumer, "HingeState", &state) &&
		      ipcbus_view_int(ipcbus_view_get(state, "revision"),
				      &after) &&
		      after == before,
	      "lower endpoint jitter does not change the revision");
	{
		static const struct {
			int64_t angle;
			const char *posture;
		} boundaries[] = {
			{ 15, "folded" },
			{ 30, "tabletop" },
			{ 155, "tabletop" },
			{ 170, "flat" },
		};

		for (unsigned int i = 0; i < ARRAYLEN(boundaries); i++) {
			source.raw[0] = boundaries[i].angle * 1000000;
			check(wait_hinge_posture(consumer, boundaries[i].angle,
						 boundaries[i].posture),
			      "posture uses the exact boundary threshold");
		}
	}
	source.raw[0] = 180000000;
	task_msleep(120);
	{
		struct sensor_channel *channel =
			sensor_channel_get_index(consumer, 0);
		int64_t raw = 0;
		check(channel && !sensor_channel_read_raw(channel, &raw) &&
			      raw == 180000000,
		      "hinge output uses micro degree units");
		if (channel)
			sensor_channel_put(channel);
	}
	{
		int64_t eio_before = 0, eio_after = 0;
		bool eio_available = true;
		bool state_valid = false;
		const char *eio_posture = NULL;

		if (!property(consumer, "HingeState", &state)) {
			state_valid = true;
			(void)ipcbus_view_int(ipcbus_view_get(state, "revision"),
					     &eio_before);
		}
		source.error = EIO;
		for (unsigned int attempt = 0; attempt < 100; attempt++) {
			if (!property(consumer, "HingeState", &state) &&
			    ipcbus_view_bool(ipcbus_view_get(state, "available"),
					     &eio_available) && !eio_available)
				break;
			task_msleep(10);
		}
		if (!property(consumer, "HingeState", &state)) {
			state_valid = true;
			(void)ipcbus_view_int(ipcbus_view_get(state, "revision"),
					     &eio_after);
			eio_posture = ipcbus_view_string(
				ipcbus_view_get(state, "posture"), NULL);
		}
		check(!eio_available && eio_after == eio_before + 1 &&
			      state_valid &&
			      ipcbus_view_is_null(ipcbus_view_get(state, "angle")) &&
			      eio_posture && !strcmp(eio_posture, "unknown"),
			      "a persistent source error clears the hinge snapshot");
		source.error = 0;
		check(wait_hinge_posture(consumer, 180, "flat"),
		      "the hinge snapshot recovers after a source error");
	}
	for (unsigned int cycle = 0; cycle < 2; cycle++) {
		task *reader = NULL;
		bool blocked = false;

		sensor_sim_unregister(&source);
		available = true;
		for (unsigned int attempt = 0; attempt < 100; attempt++) {
			if (!property(consumer, "HingeState", &state) &&
			    ipcbus_view_bool(ipcbus_view_get(state,
							     "available"),
					     &available) &&
			    !available)
				break;
			task_msleep(10);
		}
		check(!available,
		      "source disappearance clears the hinge state");
		source.raw[0] = cycle ? 12000000 : 45000000;
		if (cycle)
			source.error = EIO;
		if (!cycle) {
			snapshot = (struct hinge_snapshot_test){ .consumer = consumer };
			completion_init(&snapshot.entered, "hinge-update-entered");
			completion_init(&snapshot.release, "hinge-update-release");
			completion_init(&snapshot.reader_started, "hinge-reader-started");
			completion_init(&snapshot.reader_done, "hinge-reader-done");
			hinge_fold_test_set_update_hook(consumer, hinge_snapshot_pause,
							&snapshot);
		}
		check(!sensor_sim_register(&source),
		      "register the source again");
		if (cycle) {
			int64_t retry_revision = 0, retry_after = 0;
			(void)property(consumer, "HingeState", &state);
			(void)ipcbus_view_int(ipcbus_view_get(state, "revision"),
					     &retry_revision);
			task_msleep(150);
			(void)property(consumer, "HingeState", &state);
			(void)ipcbus_view_int(ipcbus_view_get(state, "revision"),
					     &retry_after);
			check(retry_after == retry_revision,
			      "failed rebind does not publish repeated revisions");
			source.error = 0;
		}
		if (!cycle) {
			if (wait_for_completion_timeout(&snapshot.entered, 2000) == 0) {
				reader = task_create_kernel_ex("hinge-state-reader",
					hinge_snapshot_reader, &snapshot,
					TASK_PRIORITY_DEFAULT, false);
				if (reader && task_start(reader)) {
					task_free(reader);
					reader = NULL;
				}
			}
			if (reader && !wait_for_completion_timeout(
					&snapshot.reader_started, 1000))
				blocked = wait_for_completion_timeout(
					&snapshot.reader_done, 100) == ETIMEDOUT;
			hinge_fold_test_set_update_hook(NULL, NULL, NULL);
			complete_all(&snapshot.release);
			if (reader)
				(void)task_join(reader, NULL);
			check(!reader || (blocked && snapshot.coherent),
			      "state readers see a complete rebind snapshot when paused");
		}
		available = false;
		for (unsigned int attempt = 0; attempt < 100; attempt++) {
			if (!property(consumer, "HingeState", &state) &&
			    ipcbus_view_bool(ipcbus_view_get(state,
							     "available"),
					     &available) &&
			    available &&
			    ipcbus_view_int(ipcbus_view_get(state, "angle"),
					    &angle) &&
			    angle == (cycle ? 12 : 45))
				break;
			task_msleep(10);
		}
		check(available && angle == (cycle ? 12 : 45),
		      "source reappearance restores hinge state");
	}
	for (unsigned int i = 0; i < 100 &&
	     !__atomic_load_n(&hinge_watch_state.recovered, __ATOMIC_ACQUIRE); i++)
		task_msleep(10);
	check(__atomic_load_n(&hinge_watch_state.recovered, __ATOMIC_ACQUIRE) &&
	      !__atomic_load_n(&hinge_watch_state.gone, __ATOMIC_RELAXED),
	      "downstream hinge watch survives temporary source unavailability");
	{
		struct hinge_snapshot_test pause = { .consumer = consumer };
		int rebind_result;

		completion_init(&pause.entered, "hinge-old-event-entered");
		completion_init(&pause.release, "hinge-old-event-release");
		hinge_fold_test_reset_stale_events();
		hinge_fold_test_set_event_hook(consumer, hinge_old_callback_pause,
						&pause);
		source.raw[0] = 90000000;
		check(!wait_for_completion_timeout(&pause.entered, 1000),
		      "pause an old-generation hinge callback after its check");
		hinge_fold_test_advance_generation(consumer);
		complete_all(&pause.release);
		task_msleep(40);
		hinge_fold_test_set_event_hook(NULL, NULL, NULL);
		check(hinge_fold_test_stale_event_count() > 0,
		      "old-generation callback is rejected after rebind generation changes");
		rebind_result = hinge_fold_provider_rebind(consumer);
		check(!rebind_result, "rebind completes after the old callback drains");
		source.raw[0] = 12000000;
		available = false;
		for (unsigned int attempt = 0; attempt < 30; attempt++) {
			if (!property(consumer, "HingeState", &state) &&
			    ipcbus_view_bool(ipcbus_view_get(state, "available"),
						     &available) && available &&
			    ipcbus_view_int(ipcbus_view_get(state, "angle"), &angle) &&
			    angle == 12)
				break;
			task_msleep(20);
		}
		check(available && angle == 12,
		      "rebound generation requires a fresh valid hinge sample");
	}
	hinge_event_sequence_test(events);
	watch_setup_loss_test(consumer, &source);
	invalid_source_test(driver, &(struct sensor_channel_spec){
		.type = SENSOR_TYPE_TEMPERATURE,
		.flags = SENSOR_CH_PROCESSED,
		.scale = { 1, 1 },
	}, "reject a non-hinge source without publishing a provider");
	invalid_source_test(driver, &(struct sensor_channel_spec){
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_RAW,
		.scale = { 1, 1 },
	}, "reject a raw-only hinge source without publishing a provider");
	invalid_source_test(driver, &(struct sensor_channel_spec){
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_PROCESSED | SENSOR_CH_OUTPUT,
		.scale = { 1, 1 },
	}, "reject an output hinge source without publishing a provider");
	invalid_io_channels_test(driver);
	invalid_virtual_source_test(driver);
	invalid_processed_scale_test(driver);
	invalid_scale_test(driver);
	converted_source_test(driver);
	hinge_initial_error_test(driver, false);
	hinge_initial_error_test(driver, true);
	hinge_dt_config_test(driver);
	hinge_invalid_dt_test(driver, false);
	hinge_invalid_dt_test(driver, true);
	{
		device *failure = device_create_by_driver(driver);
		int result = ENOMEM;
		bool injected = false;

		if (failure) {
			strcpy(failure->id, "hinge-fold-start-failure");
			failure->of = fixture.consumer;
			if (!device_register(drv_system, failure)) {
				log_info("testing injected hinge worker start failure");
				hinge_fold_test_set_fail_start(failure);
				result = driver_call_probe(failure);
				injected = hinge_fold_test_did_fail_start();
				hinge_fold_test_set_fail_start(NULL);
				device_unregister(failure);
				device_bus_flush();
			}
			device_mem_free_all(failure);
			free(failure->data);
			free(failure);
		}
		check(injected && result == EBUSY,
		      "failed worker start unwinds without joining");
	}
out:
	if (hinge_watch)
		sensor_watch_cancel(hinge_watch);
	if (subscription)
		ipcbus_ksub_destroy(subscription);
	if (events)
		ipcbus_kconn_destroy(events);
	if (consumer && consumer->bus_registered) {
		task *worker = hinge_fold_test_rebind_worker(consumer);
		task *second_ref = task_get(worker);
		int refs = 0;
		hinge_fold_provider_remove(consumer);
		if (worker && second_ref)
			refs = __atomic_load_n(&worker->refs, __ATOMIC_RELAXED);
		check(refs == 2, "removing a hinge preserves both held worker references");
		if (refs > 0)
			task_put(worker);
		if (refs > 1)
			task_put(second_ref);
	}
	if (consumer && !consumer->bus_registered)
		hinge_fold_provider_remove(consumer);
	if (consumer && consumer->bus_registered)
		device_unregister(consumer);
	if (consumer2 && consumer2->bus_registered)
		device_unregister(consumer2);
	device_bus_flush();
	if (consumer) {
		device_mem_free_all(consumer);
		free(consumer->data);
		free(consumer);
	}
	if (consumer2) {
		device_mem_free_all(consumer2);
		free(consumer2->data);
		free(consumer2);
	}
	sensor_sim_unregister(&source);
	sensor_sim_destroy(&source, &fixture);
	log_info("hinge fold self test done: %u passed, %u failed", passed,
		 failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(hinge_fold, "hinge-fold",
			 "Hinge fold posture provider", hinge_fold_selftest,
			 SELFTEST_DEFAULT);
