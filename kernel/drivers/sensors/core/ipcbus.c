// SPDX-License-Identifier: LGPL-3.0-or-later
/* Native sensor objects on ipcbus. */

#define TAG "sensor-ipcbus"
#include <defines.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <kernel/core/driver.h>
#include <kernel/core/of-tree.h>
#include <kernel/core/system-state.h>
#include <kernel/core/log.h>
#include <kernel/ipc/ipcbus.h>
#include <kernel/ipc/ipcbus-collection.h>
#include <kernel/ipc/kobject-bus.h>
#include <kernel/ipc/uevent.h>
#include <kernel/sensors/sensor.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>

#define SENSOR_BUS_PATH "/kernel/sensor"
#define SENSOR_PATH_MAX 192U

typedef struct sensor_bus_object {
	struct sensor_device *sensor;
	unsigned index;
	char path[SENSOR_PATH_MAX];
	ipcbus_kproperty *info;
	ipcbus_kproperty *channels;
	ipcbus_kproperty *modes;
	ipcbus_kproperty *mount_matrix;
	ipcbus_kproperty *state;
	ipcbus_kproperty *outputs;
	ipcbus_kmethod *read;
} sensor_bus_object;

typedef struct sensor_name_counter {
	struct sensor_name_counter *next;
	unsigned next_index;
	char name[SENSOR_PATH_MAX];
} sensor_name_counter;

static mutex sensor_bus_lock = mutex_initiator("sensor-ipcbus");
static ipcbus_collection sensor_root;
static bool sensor_root_ready;
static sensor_name_counter *sensor_name_counters;
static ipcbus_kproperty *sensor_list;
static ipcbus_kproperty *sensor_version;
static ipcbus_kproperty *sensor_types;

int sensor_access_check(const ipcbus_kread *read)
{
	return read && (read->kernel || read->uid == 0) ? 0 : EACCES;
}

static void sensor_bus_uevent(sensor_bus_object *object, const char *action)
{
	static const char *const classes[] = {
		[SENSOR_CLASS_THERMAL] = "thermal",
		[SENSOR_CLASS_POWER] = "power",
		[SENSOR_CLASS_ENVIRONMENT] = "environment",
		[SENSOR_CLASS_ADC] = "adc",
		[SENSOR_CLASS_MOTION] = "motion",
		[SENSOR_CLASS_POSITION] = "position",
		[SENSOR_CLASS_BIOMETRIC] = "biometric",
	};
	struct sensor_device *sensor = object->sensor;
	const char *id = strrchr(object->path, '/');
	char sensor_env[SENSOR_PATH_MAX], class_env[64];
	const char *env[] = { sensor_env, class_env };
	if (!id || (unsigned)sensor->class >= ARRAYLEN(classes) ||
	    !classes[sensor->class])
		return;
	if (snprintf(sensor_env, sizeof(sensor_env), "SENSOR=%s", id + 1) >=
		    (int)sizeof(sensor_env) ||
	    snprintf(class_env, sizeof(class_env), "CLASS=%s",
		     classes[sensor->class]) >= (int)sizeof(class_env))
		return;
	(void)kernel_uevent(action, object->path, "sensor", id + 1,
			    sensor->dev->id, object->index, env, ARRAYLEN(env));
}

static int sensor_version_read(ipcbus_writer *w, const ipcbus_kread *read,
			       void *priv)
{
	(void)priv;
	if (sensor_access_check(read))
		return EACCES;
	ipcbus_write_int(w, 1);
	return w->error;
}

static int sensor_types_read(ipcbus_writer *w, const ipcbus_kread *read,
			     void *priv)
{
	(void)priv;
	if (sensor_access_check(read))
		return EACCES;
	ipcbus_write_array_begin(w);
	for (unsigned i = 0; i < ARRAYLEN(sensor_type_table); i++) {
		const struct sensor_type_info *info = &sensor_type_table[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w, "type");
		ipcbus_write_int(w, i);
		ipcbus_write_key(w, "name");
		ipcbus_write_string(w, info->name);
		ipcbus_write_key(w, "unit");
		ipcbus_write_string(w, info->unit);
		ipcbus_write_key(w, "iio");
		ipcbus_write_string(w, info->iio);
		ipcbus_write_key(w, "hwmon");
		ipcbus_write_string(w, info->hwmon);
		ipcbus_write_key(w, "android");
		ipcbus_write_string(w, info->android);
		ipcbus_write_key(w, "class");
		ipcbus_write_string(w, info->class_name);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

static int sensor_list_read(ipcbus_writer *w, const ipcbus_kread *read,
			    void *priv)
{
	struct ipcbus_collection_entry *entry;
	(void)priv;
	if (sensor_access_check(read))
		return EACCES;
	mutex_lock_uninterruptible(&sensor_root.lock);
	ipcbus_write_array_begin(w);
	for (entry = sensor_root.entries; entry; entry = entry->next)
		ipcbus_write_string(w, entry->path);
	ipcbus_write_array_end(w);
	mutex_unlock(&sensor_root.lock);
	return w->error;
}

static int sensor_bus_root_prepare(void)
{
	int r = 0;
	mutex_lock_uninterruptible(&sensor_bus_lock);
	if (!sensor_root_ready) {
		r = ipcbus_collection_init_checked(&sensor_root, SENSOR_BUS_PATH,
						   0400, 0100, sensor_access_check);
		if (!r) {
			r = ipcbus_kproperty_create_lazy_per_caller(
				SENSOR_BUS_PATH, "Version",
				IPCBUS_PROP_READONLY, 0400, NULL,
				sensor_version_read, NULL, &sensor_version);
			if (!r)
				r = ipcbus_kproperty_create_lazy_per_caller(
					SENSOR_BUS_PATH, "Types",
					IPCBUS_PROP_READONLY, 0400, NULL,
					sensor_types_read, NULL, &sensor_types);
			if (!r)
				r = ipcbus_kproperty_create_lazy_per_caller(
					SENSOR_BUS_PATH, "Sensors",
					IPCBUS_PROP_READONLY, 0400, NULL,
					sensor_list_read, NULL, &sensor_list);
			if (r) {
				ipcbus_kproperty_destroy(sensor_types);
				ipcbus_kproperty_destroy(sensor_version);
				sensor_types = NULL;
				sensor_version = NULL;
				ipcbus_collection_destroy(&sensor_root);
			} else
				sensor_root_ready = true;
		}
	}
	mutex_unlock(&sensor_bus_lock);
	return r;
}

static int sensor_info_read(ipcbus_writer *w, const ipcbus_kread *read,
			    void *priv)
{
	sensor_bus_object *object = priv;
	struct sensor_device *sensor = object ? object->sensor : NULL;
	char *node_path = NULL;
	const char *label = NULL;

	if (sensor_access_check(read))
		return EACCES;
	if (!sensor)
		return ENODEV;
	if (of_node_is_valid(&sensor->dev->of)) {
		node_path = of_get_path(&sensor->dev->of, NULL);
		if (!node_path)
			return EIO;
		label = of_property_string(&sensor->dev->of, "label", 0, NULL);
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w, "name");
	ipcbus_write_string(w, sensor->name ?: "sensor");
	ipcbus_write_key(w, "class");
	ipcbus_write_int(w, sensor->class);
	ipcbus_write_key(w, "channels");
	ipcbus_write_int(w, sensor->nchannels);
	ipcbus_write_key(w, "driver");
	if (sensor->dev->driver && sensor->dev->driver->id[0])
		ipcbus_write_string(w, sensor->dev->driver->id);
	else
		ipcbus_write_null(w);
	ipcbus_write_key(w, "of_node");
	if (node_path)
		ipcbus_write_string(w, node_path);
	else
		ipcbus_write_null(w);
	ipcbus_write_key(w, "label");
	if (label)
		ipcbus_write_string(w, label);
	else
		ipcbus_write_null(w);
	ipcbus_write_key(w, "vendor");
	ipcbus_write_null(w);
	ipcbus_write_key(w, "model");
	ipcbus_write_null(w);
	ipcbus_write_key(w, "linux");
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w, "iio");
	ipcbus_write_int(w, -1);
	ipcbus_write_key(w, "hwmon");
	ipcbus_write_int(w, -1);
	ipcbus_write_map_end(w);
	ipcbus_write_key(w, "fifo_group");
	ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	free(node_path);
	return w->error;
}

static int sensor_channels_read(ipcbus_writer *w, const ipcbus_kread *read,
				void *priv)
{
	sensor_bus_object *object = priv;
	struct sensor_device *sensor = object ? object->sensor : NULL;
	struct sensor_scale *scales;
	uint64_t generation;
	int r;
	if (sensor_access_check(read))
		return EACCES;
	if (!sensor)
		return ENODEV;
	scales = calloc(sensor->nchannels, sizeof(*scales));
	if (!scales)
		return ENOMEM;
	r = sensor_device_snapshot_scales(sensor, scales, sensor->nchannels,
					  &generation);
	if (r) {
		free(scales);
		return r;
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w, "generation");
	ipcbus_write_int(w, generation);
	ipcbus_write_key(w, "channels");
	ipcbus_write_array_begin(w);
	for (unsigned i = 0; i < sensor->nchannels; i++) {
		const struct sensor_channel_spec *spec = &sensor->channels[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w, "index");
		ipcbus_write_int(w, spec->index);
		ipcbus_write_key(w, "type");
		ipcbus_write_int(w, spec->type);
		ipcbus_write_key(w, "modifier");
		ipcbus_write_int(w, spec->modifier);
		ipcbus_write_key(w, "flags");
		ipcbus_write_int(w, spec->flags);
		ipcbus_write_key(w, "scale");
		ipcbus_write_array_begin(w);
		ipcbus_write_int(w, scales[i].num);
		ipcbus_write_int(w, scales[i].den);
		ipcbus_write_array_end(w);
		ipcbus_write_key(w, "offset");
		ipcbus_write_int(w, spec->offset);
		ipcbus_write_key(w, "min");
		ipcbus_write_int(w, spec->min);
		ipcbus_write_key(w, "max");
		ipcbus_write_int(w, spec->max);
		ipcbus_write_key(w, "resolution");
		ipcbus_write_int(w, spec->resolution);
		ipcbus_write_key(w, "storage");
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w, "bits");
		ipcbus_write_int(w, spec->storage_bits);
		ipcbus_write_key(w, "real");
		ipcbus_write_int(w, spec->real_bits);
		ipcbus_write_key(w, "shift");
		ipcbus_write_int(w, spec->shift);
		ipcbus_write_key(w, "signed");
		ipcbus_write_bool(w, spec->is_signed);
		ipcbus_write_key(w, "be");
		ipcbus_write_bool(w, spec->big_endian);
		ipcbus_write_map_end(w);
		if (spec->label) {
			ipcbus_write_key(w, "label");
			ipcbus_write_string(w, spec->label);
		}
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	free(scales);
	return w->error;
}

static int sensor_modes_read(ipcbus_writer *w, const ipcbus_kread *read,
			     void *priv)
{
	sensor_bus_object *object = priv;
	struct sensor_device *sensor = object ? object->sensor : NULL;
	bool threshold = false;
	if (sensor_access_check(read))
		return EACCES;
	if (!sensor)
		return ENODEV;
	for (unsigned i = 0; i < sensor->nchannels; i++)
		threshold |=
			!!(sensor->channels[i].flags & SENSOR_CH_THRESHOLD);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w, "oneshot");
	ipcbus_write_bool(w, true);
	ipcbus_write_key(w, "thresholds");
	ipcbus_write_string(w, threshold ? "hw" : "none");
	ipcbus_write_map_end(w);
	return w->error;
}

static int sensor_mount_matrix_read(ipcbus_writer *w, const ipcbus_kread *read,
				    void *priv)
{
	sensor_bus_object *object = priv;
	int64_t matrix[9];
	int r;
	if (sensor_access_check(read))
		return EACCES;
	if (!object || !object->sensor)
		return ENODEV;
	r = sensor_mount_matrix(object->sensor, matrix);
	if (r)
		return r;
	ipcbus_write_array_begin(w);
	for (unsigned index = 0; index < ARRAYLEN(matrix); index++)
		ipcbus_write_int(w, matrix[index]);
	ipcbus_write_array_end(w);
	return w->error;
}

static int sensor_state_read(ipcbus_writer *w, const ipcbus_kread *read,
			     void *priv)
{
	sensor_bus_object *object = priv;
	if (sensor_access_check(read))
		return EACCES;
	if (!object || !object->sensor)
		return ENODEV;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w, "registered");
	ipcbus_write_bool(w, object->sensor->core != NULL);
	ipcbus_write_key(w, "sample_ns");
	ipcbus_write_int(w, MIN(system_sample_ns(), (uint64_t)INT64_MAX));
	ipcbus_write_map_end(w);
	return w->error;
}

static int sensor_outputs_read(ipcbus_writer *w, const ipcbus_kread *read,
			       void *priv)
{
	sensor_bus_object *object = priv;
	struct sensor_device *sensor = object ? object->sensor : NULL;
	if (sensor_access_check(read))
		return EACCES;
	if (!sensor)
		return ENODEV;
	ipcbus_write_map_begin(w);
	for (unsigned index = 0; index < sensor->nchannels; index++) {
		const struct sensor_channel_spec *spec =
			&sensor->channels[index];
		struct sensor_channel *channel;
		int64_t value;
		if (!(spec->flags & SENSOR_CH_OUTPUT))
			continue;
		channel = sensor_channel_get_device(sensor, index);
		if (!channel)
			return errno ?: ENODEV;
		int r = sensor_channel_read(channel, &value);
		sensor_channel_put(channel);
		if (r)
			return r;
		char key[16];
		if (snprintf(key, sizeof(key), "%u", index) >= sizeof(key))
			continue;
		ipcbus_write_key(w, key);
		ipcbus_write_int(w, value);
	}
	ipcbus_write_map_end(w);
	return w->error;
}

static int sensor_outputs_review(ipcbus_kproperty *prop, ipcbus_view value,
					 const ipcbus_sender *sender, void *priv)
{
	sensor_bus_object *object = priv;
	struct sensor_device *sensor = object ? object->sensor : NULL;
	task *caller = task_current();
	ipcbus_kread read = { .kernel = !sender || !sender->bus };
	(void)prop;
	if (sender && sender->bus) {
		if (!caller || caller->pid != sender->pid)
			return -EACCES;
		read.uid = sender->uid;
		read.gid = sender->gid;
		read.pid = sender->pid;
		read.tgid = sender->tgid;
	}
	if (sensor_access_check(&read))
		return -EACCES;
	if (!sensor || !value.at || ipcbus_view_type(value) != IPCBUS_TYPE_MAP)
		return -EINVAL;
	for (size_t index = 0; index < ipcbus_view_count(value); index++) {
		const char *key = ipcbus_view_key_at(value, index, NULL);
		char *end;
		unsigned long channel_number;
		int64_t output;
		if (!key || !*key || (key[0] == '0' && key[1]))
			return -EINVAL;
		for (const char *digit = key; *digit; digit++)
			if (*digit < '0' || *digit > '9')
				return -EINVAL;
		errno = 0;
		channel_number = strtoul(key, &end, 10);
		if (errno || *end || channel_number >= sensor->nchannels ||
		    !(sensor->channels[channel_number].flags &
		      SENSOR_CH_OUTPUT) ||
		    !ipcbus_view_int(ipcbus_view_get(value, key), &output))
			return -EINVAL;
	}
	for (size_t index = 0; index < ipcbus_view_count(value); index++) {
		const char *key = ipcbus_view_key_at(value, index, NULL);
		unsigned channel_number = (unsigned)strtoul(key, NULL, 10);
		int64_t output;
		struct sensor_channel *channel =
			sensor_channel_get_device(sensor, channel_number);
		if (!channel ||
		    !ipcbus_view_int(ipcbus_view_get(value, key), &output)) {
			if (channel)
				sensor_channel_put(channel);
			return -ENODEV;
		}
		int r = sensor_channel_write(channel, output);
		sensor_channel_put(channel);
		if (r)
			return -r;
	}
	return 0;
}

static int sensor_read_call(ipcbus_kcall *call, void *priv)
{
	typedef struct sensor_sample {
		unsigned channel;
		int64_t value, raw;
	} sensor_sample;
	sensor_bus_object *object = priv;
	struct sensor_device *sensor = object ? object->sensor : NULL;
	ipcbus_view request, channel_view = { 0 };
	sensor_sample *samples = NULL;
	int64_t channel_number;
	size_t count;
	ipcbus_writer writer;
	const void *data;
	size_t length;
	struct sensor_channel *channel_handle = NULL;
	ipcbus_kread caller;
	int r;
	ipcbus_kcall_read(call, &caller);
	if (sensor_access_check(&caller))
		return -EACCES;
	if (!sensor)
		return -ENODEV;
	request = ipcbus_kcall_request(call);
	if (ipcbus_view_type(request) == IPCBUS_TYPE_MAP) {
		for (size_t i = 0; i < ipcbus_view_count(request); i++) {
			const char *key = ipcbus_view_key_at(request, i, NULL);
			if (!key || strcmp(key, "channels"))
				return -EINVAL;
		}
		channel_view = ipcbus_view_get(request, "channels");
		if (channel_view.at &&
		    ipcbus_view_type(channel_view) != IPCBUS_TYPE_ARRAY)
			return -EINVAL;
	} else if (ipcbus_view_type(request) != IPCBUS_TYPE_NULL)
		return -EINVAL;
	count = channel_view.at ? ipcbus_view_count(channel_view) :
				  sensor->nchannels;
	if (!count || count > sensor->nchannels)
		return -EINVAL;
	if (count > (IPCBUS_PAYLOAD_MAX - 256U) / 32U)
		return -EMSGSIZE;
	samples = zalloc(count * sizeof(*samples));
	if (!samples)
		return -ENOMEM;
	for (size_t i = 0; i < count; i++) {
		channel_number = (int64_t)i;
		if (channel_view.at &&
		    !ipcbus_view_int(ipcbus_view_at(channel_view, i),
				     &channel_number)) {
			r = EINVAL;
			goto out;
		}
		if (channel_number < 0 || channel_number >= sensor->nchannels) {
			r = ERANGE;
			goto out;
		}
		samples[i].channel = (unsigned)channel_number;
	}
	for (size_t i = 0; i < count; i++) {
		channel_handle =
			sensor_channel_get_device(sensor, samples[i].channel);
		if (!channel_handle) {
			r = errno ?: ENODEV;
			goto out;
		}
		r = sensor_channel_read_sample(channel_handle, &samples[i].raw,
					       &samples[i].value);
		sensor_channel_put(channel_handle);
		channel_handle = NULL;
		if (r)
			goto out;
	}
	ipcbus_writer_init(&writer, NULL, 0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer, "timestamp_ns");
	ipcbus_write_int(&writer, MIN(system_sample_ns(), (uint64_t)INT64_MAX));
	ipcbus_write_key(&writer, "values");
	ipcbus_write_array_begin(&writer);
	for (size_t i = 0; i < count; i++)
		ipcbus_write_int(&writer, samples[i].value);
	ipcbus_write_array_end(&writer);
	ipcbus_write_key(&writer, "raw");
	ipcbus_write_array_begin(&writer);
	for (size_t i = 0; i < count; i++)
		ipcbus_write_int(&writer, samples[i].raw);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	if (!writer.error && !ipcbus_writer_finish(&writer, &data, &length))
		r = ipcbus_kcall_reply(call, data, length);
	else
		r = writer.error ?: EIO;
	ipcbus_writer_fini(&writer);
out:
	if (channel_handle)
		sensor_channel_put(channel_handle);
	free(samples);
	return r ? -r : 0;
}

static void sensor_bus_destroy(sensor_bus_object *object)
{
	if (!object)
		return;
	ipcbus_kmethod_destroy(object->read);
	ipcbus_kproperty_destroy(object->outputs);
	ipcbus_kproperty_destroy(object->state);
	ipcbus_kproperty_destroy(object->mount_matrix);
	ipcbus_kproperty_destroy(object->modes);
	ipcbus_kproperty_destroy(object->channels);
	ipcbus_kproperty_destroy(object->info);
	free(object);
}

void sensor_ipcbus_register(struct sensor_device *sensor)
{
	sensor_bus_object *object = NULL;
	sensor_name_counter *counter;
	char base[SENSOR_PATH_MAX];
	int r;
	if (!sensor || !sensor->name || !sensor->name[0])
		return;
	if (sensor_bus_root_prepare())
		return;
	object = zalloc(sizeof(*object));
	if (!object)
		return;
	object->sensor = sensor;
	mutex_lock_uninterruptible(&sensor_bus_lock);
	for (counter = sensor_name_counters; counter; counter = counter->next)
		if (!strcmp(counter->name, sensor->name))
			break;
	if (!counter) {
		counter = zalloc(sizeof(*counter));
		if (!counter ||
		    strlcpy(counter->name, sensor->name,
			    sizeof(counter->name)) >= sizeof(counter->name)) {
			free(counter);
			mutex_unlock(&sensor_bus_lock);
			free(object);
			return;
		}
		counter->next = sensor_name_counters;
		sensor_name_counters = counter;
	}
	object->index = counter->next_index++;
	mutex_unlock(&sensor_bus_lock);
	/* Device ids carry '@' and ',', which an ipcbus path component cannot. */
	r = kobject_bus_path(base, sizeof(base), SENSOR_BUS_PATH, sensor->name);
	if (r)
		goto fail;
	if (snprintf(object->path, sizeof(object->path), "%s.%u", base,
		     object->index) >= (int)sizeof(object->path)) {
		r = ENAMETOOLONG;
		goto fail;
	}
	r = ipcbus_kproperty_create_lazy_per_caller(
		object->path, "Info", IPCBUS_PROP_READONLY, 0400, NULL,
		sensor_info_read, object, &object->info);
	if (r)
		goto fail;
	r = ipcbus_kproperty_create_lazy_per_caller(
		object->path, "Channels", IPCBUS_PROP_READONLY, 0400, NULL,
		sensor_channels_read, object, &object->channels);
	if (r)
		goto fail;
	r = ipcbus_kproperty_create_lazy_per_caller(
		object->path, "Modes", IPCBUS_PROP_READONLY, 0400, NULL,
		sensor_modes_read, object, &object->modes);
	if (r)
		goto fail;
	r = ipcbus_kproperty_create_lazy_per_caller(
		object->path, "MountMatrix", IPCBUS_PROP_READONLY, 0400, NULL,
		sensor_mount_matrix_read, object, &object->mount_matrix);
	if (r)
		goto fail;
	r = ipcbus_kproperty_create_lazy_per_caller(
		object->path, "State", IPCBUS_PROP_READONLY, 0400, NULL,
		sensor_state_read, object, &object->state);
	if (r)
		goto fail;
	for (unsigned index = 0; index < sensor->nchannels; index++)
		if (sensor->channels[index].flags & SENSOR_CH_OUTPUT) {
			r = ipcbus_kproperty_create_lazy_per_caller(
				object->path, "Outputs", IPCBUS_PROP_REVIEW,
				0600, sensor_outputs_review,
				sensor_outputs_read, object, &object->outputs);
			break;
		}
	if (r)
		goto fail;
	r = ipcbus_kmethod_create_group(object->path, "Read", 0, 0, 0100,
				       sensor_read_call, object, &object->read);
	if (r)
		goto fail;
	r = ipcbus_collection_add(&sensor_root, object->path, object->index);
	if (r)
		goto fail;
	sensor_bus_uevent(object, "add");
	__atomic_store_n((sensor_bus_object **)&sensor->ipcbus, object,
			 __ATOMIC_RELEASE);
	return;
fail:
	if (object->path[0])
		ipcbus_collection_remove(&sensor_root, object->path);
	sensor_bus_destroy(object);
	log_warn("sensor ipcbus: cannot publish %s: %s", sensor->name,
		 strerror(r));
}

void sensor_ipcbus_scale_changed(struct sensor_device *sensor)
{
	sensor_bus_object *object;
	if (!sensor)
		return;
	object = __atomic_load_n((sensor_bus_object **)&sensor->ipcbus,
				 __ATOMIC_ACQUIRE);
	if (object)
		sensor_bus_uevent(object, "change");
}

void sensor_ipcbus_unregister(struct sensor_device *sensor)
{
	sensor_bus_object *object;
	if (!sensor)
		return;
	object = __atomic_exchange_n((sensor_bus_object **)&sensor->ipcbus,
				     NULL, __ATOMIC_ACQ_REL);
	if (!object)
		return;
	sensor_bus_uevent(object, "remove");
	ipcbus_collection_remove(&sensor_root, object->path);
	sensor_bus_destroy(object);
}

const char *sensor_ipcbus_path(struct sensor_device *sensor)
{
	sensor_bus_object *object = sensor ? sensor->ipcbus : NULL;
	return object ? object->path : NULL;
}

int sensor_ipcbus_publish(struct sensor_device *sensor, const char *name,
			  int (*read)(struct ipcbus_writer *,
				      const struct ipcbus_kread *, void *),
			  void *priv, ipcbus_kproperty **out)
{
	sensor_bus_object *object = sensor ? sensor->ipcbus : NULL;
	if (!object || !name || !read || !priv || !out)
		return EINVAL;
	return ipcbus_kproperty_create_lazy_per_caller(
		object->path, name, IPCBUS_PROP_READONLY, 0400,
		NULL, read, priv, out);
}

REGISTER_IPCBUS_NAMESPACE(sensor, SENSOR_BUS_PATH, sensor_bus_root_prepare);
