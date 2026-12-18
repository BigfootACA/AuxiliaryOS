/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_THERMAL_H
#define AUXILIARYOS_USER_THERMAL_H

#include"protocol.h"
#include<errno.h>

typedef struct thermal_service thermal_service;
typedef struct thermal_trip_info thermal_trip_info;
struct thermal_zone_log_state;
struct thermal_notify_state{
	char path[THERMAL_PATH_MAX];
	uint32_t level;
	bool pending;
};

struct thermal_trip_info{
	char type[32];
	int64_t temperature_mc;
	bool tripped;
};

struct thermal_service{
	thermal_snapshot* snapshot;
	char path[THERMAL_PATH_MAX];
	char source[THERMAL_PATH_MAX];
	int bus;
	int events;
	int names;
	int changed;
	int status;
	int notification_state;
	bool active;
	bool status_dirty;
	bool notification_pending;
	bool notification_reconcile_all;
	bool notification_state_rebuilt;
	bool poll_refreshed;
	uint64_t notification_retry_at_ms;
	uint64_t notification_retry_delay_ms;
	unsigned notification_hangup_count;
	char (*notification_hangup_paths)[THERMAL_PATH_MAX];
	struct thermal_notify_state*notified;
	struct thermal_zone_log_state *zone_logs;
	size_t zone_log_count;
	size_t zone_log_capacity;
	uint64_t zone_log_emitted;
	int (*notification_state_write)(thermal_service*service,ipcbus_writer*writer);
};

extern int thermal_service_open(thermal_service*service,const char*path);
extern int thermal_service_open_source(thermal_service*service,const char*path,
	const char*source);
extern void thermal_service_kernel_event(thermal_service*service,const ipcbus_message*message);
extern int thermal_service_poll(thermal_service*service,int timeout_ms);
extern int thermal_service_refresh(thermal_service*service);
extern int thermal_service_close(thermal_service*service);

#endif
