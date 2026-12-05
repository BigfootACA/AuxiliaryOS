/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "hinge-fold"
#include <defines.h>
#include <errno.h>
#include <libfdt.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/sections.h>
#include <kernel/core/initdata.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <kernel/core/system-state.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/sensors/sensor.h>
#include <kernel/task/sync.h>
#include <kernel/task/task.h>
#include <kernel/time/timer.h>

typedef struct hinge_snapshot {
	bool available;
	uint64_t revision;
	int64_t angle;
	const char *posture;
} hinge_snapshot;

typedef struct hinge_fold {
	struct sensor_channel *source;
	device *dev;
	struct sensor_device sensor;
	struct sensor_channel_spec channels[1];
	ipcbus_kproperty *state_property;
	ipcbus_kchannel *changed;
	struct sensor_watch *watch;
	void *watch_context;
	task *rebind_worker;
	task *watchdog_worker;
	bool watchdog_started;
	mutex state_lock;
	mutex update_lock;
	bool rebind_started;
	bool stop_rebind;
	bool available;
	bool have_previous;
	bool error_active;
	unsigned int rebind_failures;
	uint64_t rebind_next_ms;
	uint64_t revision;
	uint64_t error_since_ns;
	uint64_t last_valid_ns;
	uint64_t generation;
	int64_t angle;
	int64_t previous;
	uint32_t folded_threshold;
	uint32_t tabletop_low;
	uint32_t tabletop_high;
	uint32_t flat_threshold;
	uint32_t deadband;
	const char *posture;
} hinge_fold;

typedef struct hinge_watch_context {
	hinge_fold *fold;
	uint64_t generation;
} hinge_watch_context;

#define HINGE_ERROR_TIMEOUT_NS UINT64_C(100000000)
#define HINGE_RETRY_INITIAL_MS 20U
#define HINGE_RETRY_MAX_MS 1000U

extern int hinge_fold_provider_probe(device *dev);
extern int hinge_fold_provider_remove(device *dev);
extern int hinge_fold_provider_rebind(device *dev);

#ifdef CONFIG_SELFTEST
static device *hinge_fold_test_fail_start;
static bool hinge_fold_test_start_failed;
static device *hinge_fold_test_update_target;
static void (*hinge_fold_test_update_hook)(void *);
static void *hinge_fold_test_update_data;
static device *hinge_fold_test_event_target;
static void (*hinge_fold_test_event_hook)(void *);
static void *hinge_fold_test_event_data;
static device *hinge_fold_test_expiry_target;
static void (*hinge_fold_test_expiry_hook)(void *);
static void *hinge_fold_test_expiry_data;
static unsigned int hinge_fold_test_stale_events;

void hinge_fold_test_set_update_hook(device *target, void (*hook)(void *),
				     void *data)
{
	if (!hook) {
		__atomic_store_n(&hinge_fold_test_update_hook, NULL, __ATOMIC_RELEASE);
		return;
	}
	__atomic_store_n(&hinge_fold_test_update_target, target, __ATOMIC_RELAXED);
	__atomic_store_n(&hinge_fold_test_update_data, data, __ATOMIC_RELAXED);
	__atomic_store_n(&hinge_fold_test_update_hook, hook, __ATOMIC_RELEASE);
}

void hinge_fold_test_set_fail_start(device *target)
{
	__atomic_store_n(&hinge_fold_test_start_failed, false, __ATOMIC_RELEASE);
	__atomic_store_n(&hinge_fold_test_fail_start, target, __ATOMIC_RELEASE);
}

bool hinge_fold_test_did_fail_start(void)
{
	return __atomic_load_n(&hinge_fold_test_start_failed, __ATOMIC_ACQUIRE);
}

void hinge_fold_test_set_event_hook(device *target, void (*hook)(void *),
					   void *data)
{
	__atomic_store_n(&hinge_fold_test_event_target, target, __ATOMIC_RELAXED);
	__atomic_store_n(&hinge_fold_test_event_data, data, __ATOMIC_RELAXED);
	__atomic_store_n(&hinge_fold_test_event_hook, hook, __ATOMIC_RELEASE);
}

void hinge_fold_test_set_expiry_hook(device *target, void (*hook)(void *),
					     void *data)
{
	__atomic_store_n(&hinge_fold_test_expiry_target, target, __ATOMIC_RELAXED);
	__atomic_store_n(&hinge_fold_test_expiry_data, data, __ATOMIC_RELAXED);
	__atomic_store_n(&hinge_fold_test_expiry_hook, hook, __ATOMIC_RELEASE);
}

void hinge_fold_test_reset_stale_events(void)
{
	__atomic_store_n(&hinge_fold_test_stale_events, 0, __ATOMIC_RELEASE);
}

unsigned int hinge_fold_test_stale_event_count(void)
{
	return __atomic_load_n(&hinge_fold_test_stale_events, __ATOMIC_ACQUIRE);
}

void hinge_fold_test_advance_generation(device *target)
{
	hinge_fold *fold = target ? target->data : NULL;

	if (!fold)
		return;
	mutex_lock_uninterruptible(&fold->state_lock);
	fold->generation++;
	mutex_unlock(&fold->state_lock);
}

void hinge_fold_test_snapshot(device *target, bool *available,
				      int64_t *angle, uint64_t *revision)
{
	hinge_fold *fold = target ? target->data : NULL;

	if (!fold)
		return;
	mutex_lock_uninterruptible(&fold->state_lock);
	if (available)
		*available = fold->available;
	if (angle)
		*angle = fold->angle;
	if (revision)
		*revision = fold->revision;
	mutex_unlock(&fold->state_lock);
}

task *hinge_fold_test_rebind_worker(device *dev)
{
	hinge_fold *fold = dev ? dev->data : NULL;
	return fold ? task_get(fold->rebind_worker) : NULL;
}
#endif

static const char *posture_for_angle(const hinge_fold *fold, int64_t angle)
{
	if (angle <= (int64_t)fold->folded_threshold)
		return "folded";
	if (angle >= (int64_t)fold->flat_threshold)
		return "flat";
	if (angle >= (int64_t)fold->tabletop_low &&
	    angle <= (int64_t)fold->tabletop_high)
		return "tabletop";
	return "book";
}

static hinge_snapshot hinge_snapshot_locked(hinge_fold *fold)
{
	return (hinge_snapshot){
		.available = fold->available,
		.revision = fold->revision,
		.angle = fold->angle,
		.posture = fold->posture,
	};
}

static bool hinge_snapshot_expired_locked(const hinge_fold *fold,
						 uint64_t now)
{
	return fold->available && fold->last_valid_ns &&
		now >= fold->last_valid_ns &&
		now - fold->last_valid_ns >= HINGE_ERROR_TIMEOUT_NS;
}

static bool hinge_generation_current_locked(hinge_fold *fold,
							 uint64_t generation,
							 bool check_generation)
{
	if (!check_generation || generation == fold->generation)
		return true;
#ifdef CONFIG_SELFTEST
	__atomic_fetch_add(&hinge_fold_test_stale_events, 1, __ATOMIC_ACQ_REL);
#endif
	return false;
}

static bool hinge_mark_gone_locked(hinge_fold *fold, uint64_t generation,
					   bool check_generation,
					   hinge_snapshot *snapshot)
{
	if (!hinge_generation_current_locked(fold, generation,
						     check_generation) || !fold->available)
		return false;
	fold->available = false;
	fold->have_previous = false;
	fold->posture = "unknown";
	fold->angle = 0;
	fold->previous = 0;
	fold->error_active = false;
	fold->error_since_ns = 0;
	fold->last_valid_ns = 0;
	fold->revision++;
	*snapshot = hinge_snapshot_locked(fold);
	return true;
}

static void hinge_gone(hinge_fold *fold);
static void hinge_publish(hinge_fold *fold, const hinge_snapshot *snapshot);

static void hinge_expire_if_needed(hinge_fold *fold)
{
	hinge_snapshot snapshot;
	bool expired;
#ifdef CONFIG_SELFTEST
	void (*pause)(void *) = NULL;
	void *pause_data = NULL;
#endif

	if (!fold)
		return;
	mutex_lock_uninterruptible(&fold->update_lock);
	mutex_lock_uninterruptible(&fold->state_lock);
	expired = hinge_snapshot_expired_locked(fold, system_sample_ns());
#ifdef CONFIG_SELFTEST
	if (expired && fold->dev == __atomic_load_n(&hinge_fold_test_expiry_target,
						    __ATOMIC_RELAXED)) {
		pause = __atomic_exchange_n(&hinge_fold_test_expiry_hook, NULL,
						     __ATOMIC_ACQ_REL);
		pause_data = __atomic_load_n(&hinge_fold_test_expiry_data,
						       __ATOMIC_RELAXED);
		if (pause) {
			mutex_unlock(&fold->state_lock);
			pause(pause_data);
			mutex_lock_uninterruptible(&fold->state_lock);
		}
	}
#endif
	expired = expired && hinge_mark_gone_locked(fold, 0, false, &snapshot);
	mutex_unlock(&fold->state_lock);
	if (expired)
		hinge_publish(fold, &snapshot);
	mutex_unlock(&fold->update_lock);
}

static hinge_snapshot hinge_get_snapshot(hinge_fold *fold)
{
	hinge_snapshot snapshot;

	mutex_lock_uninterruptible(&fold->state_lock);
	snapshot = hinge_snapshot_locked(fold);
	if (hinge_snapshot_expired_locked(fold, system_sample_ns())) {
		snapshot.available = false;
		snapshot.angle = 0;
		snapshot.posture = "unknown";
	}
	mutex_unlock(&fold->state_lock);
	return snapshot;
}

static int hinge_read(struct sensor_device *sensor, unsigned channel,
		      int64_t *value)
{
	hinge_fold *fold = sensor ? sensor->private : NULL;
	hinge_snapshot snapshot;
	if (!fold || channel || !value)
		return ENODEV;
	snapshot = hinge_get_snapshot(fold);
	if (!snapshot.available)
		return EAGAIN;
	*value = snapshot.angle * 1000000;
	return 0;
}

static const struct sensor_ops hinge_ops = { .read = hinge_read };

static void hinge_record_error(hinge_fold *fold)
{
	uint64_t now;

	if (!fold)
		return;
	now = system_sample_ns();
	mutex_lock_uninterruptible(&fold->state_lock);
	if (!fold->error_active) {
		fold->error_active = true;
		fold->error_since_ns = now;
	}
	mutex_unlock(&fold->state_lock);
}

static int hinge_state_read(ipcbus_writer *writer, const ipcbus_kread *read,
			    void *priv)
{
	hinge_fold *fold = priv;
	hinge_snapshot snapshot;
	if (sensor_access_check(read))
		return EACCES;
	snapshot = hinge_get_snapshot(fold);
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer, "available");
	ipcbus_write_bool(writer, snapshot.available);
	ipcbus_write_key(writer, "angle");
	if (snapshot.available)
		ipcbus_write_int(writer, snapshot.angle);
	else
		ipcbus_write_null(writer);
	ipcbus_write_key(writer, "posture");
	ipcbus_write_string(writer, snapshot.posture);
	ipcbus_write_key(writer, "revision");
	ipcbus_write_int(writer, snapshot.revision);
	ipcbus_write_map_end(writer);
	return writer->error;
}

static void hinge_publish(hinge_fold *fold, const hinge_snapshot *snapshot)
{
	ipcbus_writer writer;
	const void *data;
	size_t length;
	if (!fold || !fold->changed)
		return;
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "revision");
	ipcbus_write_int(&writer, snapshot->revision);
	ipcbus_write_map_end(&writer);
	if (!ipcbus_writer_finish(&writer, &data, &length))
		(void)ipcbus_kchannel_send_checked(fold->changed, data, length,
						   sensor_access_check);
	ipcbus_writer_fini(&writer);
}

static int hinge_apply_sample(hinge_fold *fold, int64_t sample,
				      uint64_t generation, bool check_generation)
{
	hinge_snapshot snapshot;
	int64_t angle;
	uint64_t now;
	bool invalidated;

	mutex_lock_uninterruptible(&fold->update_lock);
	mutex_lock_uninterruptible(&fold->state_lock);
	if (!hinge_generation_current_locked(fold, generation,
						     check_generation)) {
		mutex_unlock(&fold->state_lock);
		mutex_unlock(&fold->update_lock);
		return EAGAIN;
	}
	if (sample < 0 || sample > 180000000) {
		invalidated = hinge_mark_gone_locked(fold, generation,
						     check_generation, &snapshot);
		mutex_unlock(&fold->state_lock);
		if (invalidated)
			hinge_publish(fold, &snapshot);
		mutex_unlock(&fold->update_lock);
		return ERANGE;
	}
	angle = (sample + 500000) / 1000000;
	if (angle < 0)
		angle = 0;
	if (angle > 180)
		angle = 180;
	now = system_sample_ns();
	fold->error_active = false;
	fold->error_since_ns = 0;
	if (fold->have_previous) {
		int64_t delta = angle - fold->previous;
		if (delta < 0)
			delta = -delta;
		if (delta < (int64_t)fold->deadband) {
			fold->last_valid_ns = now;
			mutex_unlock(&fold->state_lock);
			mutex_unlock(&fold->update_lock);
			return 0;
		}
	}
	fold->have_previous = true;
	fold->previous = angle;
	if (fold->available && fold->angle == angle) {
		mutex_unlock(&fold->state_lock);
		mutex_unlock(&fold->update_lock);
		return 0;
	}
	fold->available = true;
#ifdef CONFIG_SELFTEST
	if (__atomic_load_n(&hinge_fold_test_update_hook, __ATOMIC_ACQUIRE) &&
	    fold->dev == __atomic_load_n(&hinge_fold_test_update_target,
					 __ATOMIC_RELAXED)) {
		void (*hook)(void *) = __atomic_exchange_n(
			&hinge_fold_test_update_hook, NULL, __ATOMIC_ACQ_REL);
		if (hook)
			hook(__atomic_load_n(&hinge_fold_test_update_data,
					     __ATOMIC_RELAXED));
	}
#endif
	fold->last_valid_ns = system_sample_ns();
	fold->revision++;
	fold->angle = angle;
	fold->posture = posture_for_angle(fold, angle);
	snapshot = hinge_snapshot_locked(fold);
	mutex_unlock(&fold->state_lock);
	hinge_publish(fold, &snapshot);
	mutex_unlock(&fold->update_lock);
	return 0;
}

static int hinge_sample(hinge_fold *fold)
{
	int64_t sample;
	int r;

	if (!fold || !fold->source) {
		hinge_record_error(fold);
		return EAGAIN;
	}
	r = sensor_channel_read(fold->source, &sample);
	if (r == ENODEV)
		hinge_gone(fold);
	else if (r)
		hinge_record_error(fold);
	if (r)
		return r;
	return hinge_apply_sample(fold, sample, 0, false);
}

static void hinge_event(struct sensor_watch *watch,
			const struct sensor_event *event, void *private);

static bool hinge_watch_current(hinge_watch_context *context)
{
	bool current;

	if (!context || !context->fold)
		return false;
	mutex_lock_uninterruptible(&context->fold->state_lock);
	current = context->generation == context->fold->generation;
	mutex_unlock(&context->fold->state_lock);
	return current;
}

static void hinge_cancel_watch(hinge_fold *fold)
{
	struct sensor_watch *watch;
	hinge_watch_context *context;

	if (!fold)
		return;
	watch = fold->watch;
	context = fold->watch_context;
	fold->watch = NULL;
	fold->watch_context = NULL;
	if (watch)
		sensor_watch_cancel(watch);
	free(context);
}

static void hinge_stop_worker(hinge_fold *fold)
{
	task *worker;
	bool started;

	if (!fold)
		return;
	worker = fold->rebind_worker;
	started = fold->rebind_started;
	fold->rebind_worker = NULL;
	fold->rebind_started = false;
	if (!worker)
		return;
	if (started)
		(void)task_join(worker, NULL);
	else
		task_free(worker);
}

static int hinge_rebind_worker(void *data)
{
	hinge_fold *fold = data;
	for (;;) {
		uint64_t now, delay;
		int r;

		task_msleep(20);
		if (__atomic_load_n(&fold->stop_rebind, __ATOMIC_ACQUIRE))
			return 0;
#ifdef CONFIG_SELFTEST
		if (__atomic_load_n(&hinge_fold_test_event_hook, __ATOMIC_ACQUIRE) &&
		    __atomic_load_n(&hinge_fold_test_event_target,
				    __ATOMIC_RELAXED) == fold->dev)
			continue;
#endif
		hinge_expire_if_needed(fold);
		if (fold->watch && sensor_watch_alive(fold->watch) == 0)
			continue;
		now = timer_read_milliseconds();
		if (fold->rebind_next_ms && now < fold->rebind_next_ms)
			continue;
		r = hinge_fold_provider_rebind(fold->dev);
		if (!r) {
			fold->rebind_failures = 0;
			fold->rebind_next_ms = 0;
			continue;
		}
		if (fold->rebind_failures < 6)
			fold->rebind_failures++;
		delay = 20ULL << fold->rebind_failures;
		if (delay > 1000)
			delay = 1000;
		fold->rebind_next_ms = timer_deadline(now, delay);
	}
}

static int hinge_watchdog_worker(void *data)
{
	hinge_fold *fold = data;

	for (;;) {
		task_msleep(20);
		if (__atomic_load_n(&fold->stop_rebind, __ATOMIC_ACQUIRE))
			return 0;
		hinge_expire_if_needed(fold);
	}
}

static void hinge_gone(hinge_fold *fold)
{
	hinge_snapshot snapshot;
	bool changed;

	if (!fold)
		return;
	mutex_lock_uninterruptible(&fold->update_lock);
	mutex_lock_uninterruptible(&fold->state_lock);
	changed = hinge_mark_gone_locked(fold, 0, false, &snapshot);
	mutex_unlock(&fold->state_lock);
	if (changed)
		hinge_publish(fold, &snapshot);
	mutex_unlock(&fold->update_lock);
}

static void hinge_gone_generation(hinge_fold *fold, uint64_t generation)
{
	hinge_snapshot snapshot;
	bool changed;

	if (!fold)
		return;
	mutex_lock_uninterruptible(&fold->update_lock);
	mutex_lock_uninterruptible(&fold->state_lock);
	changed = hinge_mark_gone_locked(fold, generation, true, &snapshot);
	mutex_unlock(&fold->state_lock);
	if (changed)
		hinge_publish(fold, &snapshot);
	mutex_unlock(&fold->update_lock);
}

static int hinge_source_validate(hinge_fold *fold, struct sensor_channel *source)
{
	enum sensor_type type;
	struct sensor_scale scale;
	uint32_t flags;
	int64_t offset;
	struct sensor_device *sensor;
	int r = sensor_channel_get_info(source, &type, &flags);

	if (r)
		return r;
	sensor = sensor_channel_device(source);
	if (!sensor || !sensor->name || !strcmp(sensor->name, "hinge-fold") ||
	    (fold && sensor == &fold->sensor) ||
	    (fold && fold->dev && sensor->dev &&
	     sensor->dev->driver == fold->dev->driver))
		return EINVAL;
	if (type != SENSOR_TYPE_HINGE_ANGLE || !(flags & SENSOR_CH_PROCESSED) ||
	    (flags & SENSOR_CH_OUTPUT))
		return EINVAL;
	r = sensor_channel_get_scale(source, &scale, &offset);
	if (r)
		return r;
	if (scale.num <= 0 || !scale.den ||
	    (!(flags & SENSOR_CH_RAW) &&
	     (scale.num != 1 || scale.den != 1 || offset)))
		return EINVAL;
	return 0;
}

static int hinge_validate_io_channels(device *dev)
{
	int count;

	if (!dev)
		return EINVAL;
	count = of_count_phandle_with_args(&dev->of, "io-channels",
						  "#io-channel-cells");
	return count == 1 ? 0 : EINVAL;
}

static int hinge_parse_config(hinge_fold *fold, device *dev)
{
	uint32_t values[4];
	int count;

	fold->folded_threshold = 15;
	fold->tabletop_low = 30;
	fold->tabletop_high = 155;
	fold->flat_threshold = 170;
	fold->deadband = 3;
	count = of_count_u32(&dev->of, "fold-angle-thresholds-deg");
	if (count >= 0) {
		if (count != 4)
			return EINVAL;
		for (unsigned int i = 0; i < ARRAY_SIZE(values); i++)
			if (of_read_u32_index(&dev->of, "fold-angle-thresholds-deg",
					      (int)i, &values[i]))
				return EINVAL;
		fold->folded_threshold = values[0];
		fold->tabletop_low = values[1];
		fold->tabletop_high = values[2];
		fold->flat_threshold = values[3];
	} else if (count != -FDT_ERR_NOTFOUND) {
		return EINVAL;
	}
	count = of_count_u32(&dev->of, "fold-deadband-deg");
	if (count >= 0) {
		if (count != 1 || of_read_u32_index(&dev->of,
						   "fold-deadband-deg", 0,
						   &fold->deadband))
			return EINVAL;
	} else if (count != -FDT_ERR_NOTFOUND) {
		return EINVAL;
	}
	if (fold->folded_threshold > 180 || fold->tabletop_low > 180 ||
	    fold->tabletop_high > 180 || fold->flat_threshold > 180 ||
	    fold->folded_threshold >= fold->tabletop_low ||
	    fold->tabletop_low > fold->tabletop_high ||
	    fold->tabletop_high >= fold->flat_threshold ||
	    fold->deadband < 1 || fold->deadband > 10 ||
	    fold->tabletop_low - fold->folded_threshold < fold->deadband ||
	    fold->tabletop_high - fold->tabletop_low < fold->deadband ||
	    fold->flat_threshold - fold->tabletop_high < fold->deadband)
		return EINVAL;
	return 0;
}

static int hinge_rebind_source(hinge_fold *fold, struct sensor_channel *source)
{
	struct sensor_watch *watch = NULL;
	hinge_watch_context *context;
	hinge_snapshot snapshot;
	struct sensor_channel *old_source;
	bool changed;
	int r;

	if (!fold || !source)
		return EINVAL;
	hinge_cancel_watch(fold);
	old_source = fold->source;
	fold->source = NULL;
	if (old_source)
		sensor_channel_put(old_source);
	mutex_lock_uninterruptible(&fold->update_lock);
	mutex_lock_uninterruptible(&fold->state_lock);
	changed = fold->available;
	fold->source = source;
	fold->generation++;
	context = malloc(sizeof(*context));
	if (!context) {
		mutex_unlock(&fold->state_lock);
		mutex_unlock(&fold->update_lock);
		sensor_channel_put(source);
		fold->source = NULL;
		return ENOMEM;
	}
	context->fold = fold;
	context->generation = fold->generation;
	fold->available = false;
	fold->have_previous = false;
	fold->error_active = false;
	fold->error_since_ns = 0;
	fold->last_valid_ns = 0;
	fold->angle = 0;
	fold->previous = 0;
	fold->posture = "unknown";
	if (changed) {
		fold->revision++;
		snapshot = hinge_snapshot_locked(fold);
	}
	mutex_unlock(&fold->state_lock);
	if (changed)
		hinge_publish(fold, &snapshot);
	mutex_unlock(&fold->update_lock);
	r = sensor_channel_watch(source,
				 &(struct sensor_watch_config){
					 .kind = SENSOR_WATCH_PERIODIC,
					 .period_ns = 20000000ULL,
				 },
					 hinge_event, context, &watch);
	if (r) {
		mutex_lock_uninterruptible(&fold->update_lock);
		if (fold->source == source)
			fold->source = NULL;
		mutex_unlock(&fold->update_lock);
		sensor_channel_put(source);
		free(context);
		return r;
	}
	mutex_lock_uninterruptible(&fold->update_lock);
	fold->watch = watch;
	fold->watch_context = context;
	mutex_unlock(&fold->update_lock);
	return 0;
}

int hinge_fold_provider_rebind(device *dev)
{
	hinge_fold *fold = dev ? dev->data : NULL;
	struct sensor_channel *source;
	int r;
	if (!fold)
		return EINVAL;
	source = sensor_channel_get_index(dev, 0);
	if (!source)
		return errno ?: EPROBE_DEFER;
	r = hinge_source_validate(fold, source);
	if (r) {
		sensor_channel_put(source);
		return r;
	}
	return hinge_rebind_source(fold, source);
}

static void hinge_event(struct sensor_watch *watch,
			const struct sensor_event *event, void *private)
{
	hinge_watch_context *context = private;
	hinge_fold *fold = context ? context->fold : NULL;
	bool current;
	(void)watch;
	current = hinge_watch_current(context);
#ifdef CONFIG_SELFTEST
	if (current && fold && fold->dev == __atomic_load_n(&hinge_fold_test_event_target,
						 __ATOMIC_RELAXED) &&
	    __atomic_load_n(&hinge_fold_test_event_hook, __ATOMIC_ACQUIRE)) {
		void (*hook)(void *) = __atomic_exchange_n(
			&hinge_fold_test_event_hook, NULL, __ATOMIC_ACQ_REL);
		if (hook)
			hook(__atomic_load_n(&hinge_fold_test_event_data,
					     __ATOMIC_RELAXED));
	}
#endif
	if (!current) {
#ifdef CONFIG_SELFTEST
		if (fold && __atomic_load_n(&hinge_fold_test_event_target,
					    __ATOMIC_RELAXED) == fold->dev)
			__atomic_fetch_add(&hinge_fold_test_stale_events, 1,
					   __ATOMIC_ACQ_REL);
#endif
		return;
	}
	if (event && event->kind == SENSOR_EVENT_GONE) {
		hinge_gone_generation(fold, context->generation);
	} else if (event && event->kind == SENSOR_EVENT_SAMPLE) {
		(void)hinge_apply_sample(fold, event->value, context->generation, true);
	}
}

static void hinge_cleanup(hinge_fold *fold)
{
	if (!fold)
		return;
	__atomic_store_n(&fold->stop_rebind, true, __ATOMIC_RELEASE);
	hinge_stop_worker(fold);
	if (fold->watchdog_worker) {
		if (fold->watchdog_started)
			(void)task_join(fold->watchdog_worker, NULL);
		else
			task_free(fold->watchdog_worker);
		fold->watchdog_worker = NULL;
		fold->watchdog_started = false;
	}
	hinge_cancel_watch(fold);
	if (fold->state_property)
		ipcbus_kproperty_destroy(fold->state_property);
	fold->state_property = NULL;
	mutex_lock_uninterruptible(&fold->update_lock);
	if (fold->changed)
		ipcbus_kchannel_destroy(fold->changed);
	fold->changed = NULL;
	mutex_unlock(&fold->update_lock);
	sensor_device_unregister(&fold->sensor);
	if (fold->source)
		sensor_channel_put(fold->source);
	fold->source = NULL;
}

int hinge_fold_provider_probe(device *dev)
{
	hinge_fold *fold;
	hinge_watch_context *context;
	hinge_snapshot snapshot;
	int r;
	if (!dev || !dev->data)
		return EINVAL;
	fold = dev->data;
	fold->dev = dev;
	mutex_init(&fold->state_lock, "hinge-state");
	mutex_init(&fold->update_lock, "hinge-update");
	__atomic_store_n(&fold->stop_rebind, false, __ATOMIC_RELEASE);
	fold->available = false;
	fold->have_previous = false;
	fold->revision = 0;
	fold->angle = 0;
	fold->previous = 0;
	fold->posture = "unknown";
	fold->error_active = false;
	fold->error_since_ns = 0;
	fold->last_valid_ns = 0;
	fold->generation = 0;
	fold->rebind_failures = 0;
	fold->rebind_next_ms = 0;
	fold->folded_threshold = 15;
	fold->tabletop_low = 30;
	fold->tabletop_high = 155;
	fold->flat_threshold = 170;
	fold->deadband = 3;
	r = hinge_parse_config(fold, dev);
	if (r)
		return r;
	r = hinge_validate_io_channels(dev);
	if (r)
		return r;
	fold->channels[0] = (struct sensor_channel_spec){
		.type = SENSOR_TYPE_HINGE_ANGLE,
		.flags = SENSOR_CH_PROCESSED,
		.scale = { 1, 1 },
		.min = 0,
		.max = 180000000,
		.label = "hinge-angle",
	};
	fold->sensor = (struct sensor_device){
		.name = "hinge-fold",
		.dev = dev,
		.ops = &hinge_ops,
		.private = fold,
		.channels = fold->channels,
		.nchannels = 1,
		.class = SENSOR_CLASS_POSITION,
	};
	fold->source = sensor_channel_get_index(dev, 0);
	if (!fold->source)
		return errno ?: EPROBE_DEFER;
	r = hinge_source_validate(fold, fold->source);
	if (r)
		goto fail;
	(void)hinge_sample(fold);
	/* A source may be registered before its first sample is ready. */
	context = malloc(sizeof(*context));
	if (!context) {
		r = ENOMEM;
		goto fail;
	}
	context->fold = fold;
	context->generation = fold->generation;
	r = sensor_channel_watch(fold->source,
				 &(struct sensor_watch_config){
					 .kind = SENSOR_WATCH_PERIODIC,
					 .period_ns = 20000000ULL,
				 },
				 hinge_event, context, &fold->watch);
	if (r) {
		free(context);
		goto fail;
	}
	fold->watch_context = context;
	r = sensor_device_register(&fold->sensor);
	if (r)
		goto fail;
	r = sensor_ipcbus_publish(&fold->sensor, "HingeState", hinge_state_read,
				   fold, &fold->state_property);
	if (r)
		goto fail;
	mutex_lock_uninterruptible(&fold->update_lock);
	r = ipcbus_kchannel_create_mode(sensor_ipcbus_path(&fold->sensor),
					"Changed", 0400, &fold->changed);
	if (r) {
		mutex_unlock(&fold->update_lock);
		goto fail;
	}
	mutex_unlock(&fold->update_lock);
	mutex_lock_uninterruptible(&fold->update_lock);
	snapshot = hinge_get_snapshot(fold);
	hinge_publish(fold, &snapshot);
	mutex_unlock(&fold->update_lock);
	fold->rebind_worker =
		task_create_kernel_ex("hinge-rebind", hinge_rebind_worker, fold,
				      TASK_PRIORITY_DEFAULT, false);
	if (!fold->rebind_worker) {
		r = ENOMEM;
		goto fail;
	}
#ifdef CONFIG_SELFTEST
	if (__atomic_load_n(&hinge_fold_test_fail_start, __ATOMIC_ACQUIRE) == dev) {
		__atomic_store_n(&hinge_fold_test_start_failed, true, __ATOMIC_RELEASE);
		log_debug("selftest: injecting rebind worker start failure");
		r = EBUSY;
	} else
#endif
		r = task_start(fold->rebind_worker);
	if (r)
		goto fail;
	fold->rebind_started = true;
	fold->watchdog_worker = task_create_kernel_ex("hinge-watchdog",
			hinge_watchdog_worker, fold, TASK_PRIORITY_DEFAULT, false);
	if (!fold->watchdog_worker) {
		r = ENOMEM;
		goto fail;
	}
	r = task_start(fold->watchdog_worker);
	if (r)
		goto fail;
	fold->watchdog_started = true;
	return 0;
fail:
	hinge_cleanup(fold);
	return r;
}

int hinge_fold_provider_remove(device *dev)
{
	hinge_fold *fold = dev ? dev->data : NULL;
	hinge_cleanup(fold);
	return 0;
}

static of_match hinge_matches[] = {
	{ "hinge-angle-provider", NULL },
	{ NULL, NULL },
};

static driver hinge_driver = {
	.id = "hinge-fold",
	.name = "Hinge angle fold provider",
	.type = DRIVER_GENERIC,
	.data_size = sizeof(hinge_fold),
	.probe = hinge_fold_provider_probe,
	.remove = hinge_fold_provider_remove,
	.of = hinge_matches,
};
REGISTER_DRIVER(hinge_driver);
