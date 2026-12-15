/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_THERMAL_PROTOCOL_H
#define AUXILIARYOS_USER_THERMAL_PROTOCOL_H

#include<ipcbus.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdint.h>

#define THERMAL_BUS_PATH "/system/power/thermal"
#define THERMAL_STATUS_MAX 64U
#define THERMAL_TOTAL_MAX 1024U
#define THERMAL_PATH_MAX 192U
#define THERMAL_LEVEL_NONE 0U
#define THERMAL_LEVEL_WARNING 1U
#define THERMAL_LEVEL_THROTTLED 2U
#define THERMAL_LEVEL_CRITICAL 3U

typedef struct thermal_status thermal_status;
typedef struct thermal_snapshot thermal_snapshot;

struct thermal_status{
	char path[THERMAL_PATH_MAX];
	char zone[64];
	char trip[32];
	int64_t temperature_mc;
	uint64_t sequence;
	uint64_t monotonic_ns;
	uint32_t trip_index;
	uint32_t level;
	bool available;
	bool throttled;
};

struct thermal_snapshot{
	thermal_status zones[THERMAL_STATUS_MAX];
	size_t count;
	uint32_t total;
	uint32_t level;
	uint64_t revision;
	bool truncated;
};

extern const char*thermal_level_name(uint32_t level);
extern uint32_t thermal_level_from_trip(const char*type);
extern int thermal_status_write(ipcbus_writer*writer,const thermal_status*status);
extern int thermal_status_read(ipcbus_view value,thermal_status*status);
extern int thermal_snapshot_write(ipcbus_writer*writer,const thermal_snapshot*snapshot);
extern int thermal_snapshot_read(ipcbus_view value,thermal_snapshot*snapshot);
extern int thermal_event_read(ipcbus_view value,thermal_status*status);
extern int thermal_client_status(int bus,const char*path,thermal_snapshot*snapshot);
extern int thermal_client_subscribe(int bus,const char*path,ipcbus_event_cb callback,void*userdata);

#endif
