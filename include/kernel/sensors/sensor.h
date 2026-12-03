/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SENSORS_SENSOR_H
#define _KERNEL_SENSORS_SENSOR_H

#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/of.h>

struct device;
struct sensor_device;
struct sensor_channel;
struct sensor_watch;

enum sensor_class{
	SENSOR_CLASS_THERMAL,
	SENSOR_CLASS_POWER,
	SENSOR_CLASS_ENVIRONMENT,
	SENSOR_CLASS_ADC,
	SENSOR_CLASS_MOTION,
	SENSOR_CLASS_POSITION,
	SENSOR_CLASS_BIOMETRIC,
};

enum sensor_type{
	SENSOR_TYPE_VOLTAGE,
	SENSOR_TYPE_TEMPERATURE,
	SENSOR_TYPE_CURRENT,
	SENSOR_TYPE_POWER,
	SENSOR_TYPE_ENERGY,
	SENSOR_TYPE_HUMIDITY,
	SENSOR_TYPE_RESISTANCE,
	SENSOR_TYPE_PRESSURE,
	SENSOR_TYPE_FAN_SPEED,
	SENSOR_TYPE_DUTY_CYCLE,
	SENSOR_TYPE_ADC_RAW,
	SENSOR_TYPE_ACCEL,
	SENSOR_TYPE_ANGLVEL,
	SENSOR_TYPE_MAGN,
	SENSOR_TYPE_ORIENTATION_QUAT,
	SENSOR_TYPE_GRAVITY,
	SENSOR_TYPE_LINEAR_ACCEL,
	SENSOR_TYPE_ILLUMINANCE,
	SENSOR_TYPE_INTENSITY,
	SENSOR_TYPE_PROXIMITY,
	SENSOR_TYPE_STEP_COUNT,
	SENSOR_TYPE_STEP_EVENT,
	SENSOR_TYPE_SIGNIFICANT_MOTION,
	SENSOR_TYPE_MOTION_DETECT,
	SENSOR_TYPE_STATIONARY_DETECT,
	SENSOR_TYPE_TILT,
	SENSOR_TYPE_HINGE_ANGLE,
	SENSOR_TYPE_HEART_RATE,
	SENSOR_TYPE_COLOR_TEMP,
	SENSOR_TYPE_CAPACITANCE,
	SENSOR_TYPE_COUNT,
};

struct sensor_type_info{
	const char*name,*unit,*iio,*hwmon,*android,*class_name;
};

extern const struct sensor_type_info sensor_type_table[SENSOR_TYPE_COUNT];
extern int sensor_mount_matrix(struct sensor_device*sensor,int64_t matrix[9]);

enum sensor_modifier{
	SENSOR_MODIFIER_NONE,
	SENSOR_MODIFIER_AXIS_X,
	SENSOR_MODIFIER_AXIS_Y,
	SENSOR_MODIFIER_AXIS_Z,
	SENSOR_MODIFIER_AXIS_W,
	SENSOR_MODIFIER_LIGHT_CLEAR,
	SENSOR_MODIFIER_LIGHT_IR,
	SENSOR_MODIFIER_LIGHT_RED,
	SENSOR_MODIFIER_LIGHT_GREEN,
	SENSOR_MODIFIER_LIGHT_BLUE,
	SENSOR_MODIFIER_LIGHT_UV,
	SENSOR_MODIFIER_ROOT_SUM_SQUARED,
	SENSOR_MODIFIER_DIFFERENTIAL,
};

enum{
	SENSOR_CH_RAW=BIT(0),
	SENSOR_CH_PROCESSED=BIT(1),
	SENSOR_CH_OUTPUT=BIT(2),
	SENSOR_CH_STREAM=BIT(3),
	SENSOR_CH_THRESHOLD=BIT(4),
	SENSOR_CH_AMBIENT=BIT(5),
	SENSOR_CH_WAKEUP=BIT(6),
	SENSOR_CH_CALIBRATED=BIT(7),
	SENSOR_CH_ACCUMULATING=BIT(8),
	SENSOR_CH_EVENT_ONLY=BIT(9),
};

struct sensor_scale{
	int64_t num;
	uint32_t den;
};

struct sensor_channel_spec{
	enum sensor_type type;
	enum sensor_modifier modifier;
	uint16_t index;
	uint16_t index2;
	uint32_t flags;
	struct sensor_scale scale;
	int64_t offset;
	int64_t min,max;
	int64_t resolution;
	uint8_t storage_bits,real_bits,shift;
	bool big_endian,is_signed;
	const char*label;
	uint32_t address;
};

struct sensor_ops{
	int(*read)(struct sensor_device*s,unsigned int channel,int64_t*value);
	int(*write)(struct sensor_device*s,unsigned int channel,int64_t value);
	int(*set_thresholds)(struct sensor_device*s,unsigned int channel,
		int64_t low,int64_t high,int64_t hysteresis);
	int(*of_xlate)(struct sensor_device*s,const of_phandle_args*args,unsigned int*channel);
	int(*configure)(struct sensor_device*s,uint64_t period_ns);
};

enum sensor_watch_kind{
	SENSOR_WATCH_PERIODIC,
	SENSOR_WATCH_THRESHOLD,
};

enum sensor_event_kind{
	SENSOR_EVENT_SAMPLE,
	SENSOR_EVENT_THRESHOLD,
	SENSOR_EVENT_GONE,
	/* A read failed, but the provider is still registered. */
	SENSOR_EVENT_ERROR,
};

struct sensor_watch_config{
	enum sensor_watch_kind kind;
	uint64_t period_ns;
	int64_t low;
	int64_t high;
	int64_t hysteresis;
};

struct sensor_event{
	enum sensor_event_kind kind;
	int64_t value;
	uint64_t timestamp_ns;
	bool rising;
};

typedef void(*sensor_watch_callback)(
	struct sensor_watch*watch,const struct sensor_event*event,void*private
);

struct sensor_device{
	const char*name;
	struct device*dev;
	const struct sensor_ops*ops;
	const struct sensor_channel_spec*channels;
	unsigned int nchannels;
	enum sensor_class class;
	void*private;
	void*core;
	void*ipcbus;
	bool thermal_bridge;
};

struct ipcbus_kread;
struct ipcbus_writer;
typedef struct ipcbus_property ipcbus_kproperty;
extern int sensor_access_check(const struct ipcbus_kread*read);

extern int sensor_device_register(struct sensor_device*sensor);
extern void sensor_device_unregister(struct sensor_device*sensor);
extern void sensor_ipcbus_register(struct sensor_device*sensor);
extern void sensor_ipcbus_unregister(struct sensor_device*sensor);
extern void sensor_ipcbus_scale_changed(struct sensor_device*sensor);
extern const char *sensor_ipcbus_path(struct sensor_device *sensor);
extern int sensor_ipcbus_publish(struct sensor_device *sensor, const char *name,
				 int (*read)(struct ipcbus_writer *,
					     const struct ipcbus_kread *,
					     void *),
				 void *priv, ipcbus_kproperty **out);
extern uint64_t sensor_device_generation(struct sensor_device*sensor);
extern int sensor_device_snapshot_scales(struct sensor_device*sensor,
	struct sensor_scale*scales,unsigned int count,uint64_t*generation);
extern void sensor_scale_changed(struct sensor_device*sensor,unsigned int channel,struct sensor_scale scale);
extern struct sensor_channel*sensor_channel_get(struct device*consumer,const char*name);
extern struct sensor_channel*sensor_channel_get_index(struct device*consumer,unsigned int index);
extern struct sensor_channel*sensor_channel_get_args(struct device*consumer,const of_phandle_args*args);
extern struct sensor_channel*sensor_channel_get_of(const of_phandle_args*args);
extern struct sensor_channel*sensor_channel_get_device(struct sensor_device*sensor,
	unsigned int index);
extern struct sensor_channel*sensor_channel_get_prop(struct device*consumer,const char*property,unsigned int channel);
extern struct sensor_channel*sensor_channel_get_of_registered(const struct of_phandle_args*args);
extern void sensor_channel_put(struct sensor_channel*channel);
extern int sensor_channel_get_info(struct sensor_channel*channel,enum sensor_type*type,uint32_t*flags);
extern int sensor_channel_get_scale(struct sensor_channel*channel,
	struct sensor_scale*scale,int64_t*offset);
extern int sensor_channel_read(struct sensor_channel*channel,int64_t*micro);
extern int sensor_channel_read_sample(struct sensor_channel*channel,int64_t*raw,int64_t*micro);
extern struct sensor_device*sensor_channel_device(struct sensor_channel*channel);
/* Combined channels return the raw sample here and transformed micro-SI from
 * read(); standalone raw channels expose the provider value from both. */
extern int sensor_channel_read_raw(struct sensor_channel*channel,int64_t*raw);
extern int sensor_channel_write(struct sensor_channel*channel,int64_t value);
extern int sensor_channel_set_thresholds(struct sensor_channel*channel,
	int64_t low,int64_t high,int64_t hysteresis);
extern int sensor_channel_watch(struct sensor_channel*channel,
	const struct sensor_watch_config*config,sensor_watch_callback callback,
	void*private,struct sensor_watch**out);
extern int sensor_watch_update(struct sensor_watch*watch,
	const struct sensor_watch_config*config);
extern void sensor_watch_cancel(struct sensor_watch*watch);
extern int sensor_watch_alive(struct sensor_watch *watch);
/* Conversion truncates toward zero, matching integer division. */
extern int sensor_channel_read_scaled(struct sensor_channel*channel,int exp10,int*value);

#endif
