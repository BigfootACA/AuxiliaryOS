/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef AUXILIARYOS_USER_ALARMD_H
#define AUXILIARYOS_USER_ALARMD_H

#include<ipcbus.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdint.h>
#include<time.h>
#include<sys/types.h>

#define ALARMD_BUS_PATH "/system/alarm"
#define ALARMD_RTC_BUS_PATH "/kernel/rtc"
#define ALARMD_STATE_MOUNT "/data"
#define ALARMD_STATE_PARENT ALARMD_STATE_MOUNT "/auxiliaryos"
#define ALARMD_STATE_PATH ALARMD_STATE_PARENT "/alarmd/state"
#define ALARMD_ERROR "org.auxiliaryos.alarmd.Error."
#define ALARMD_NAME_MAX 64U
#define ALARMD_LABEL_MAX 128U
#define ALARMD_ALARMS 8U
#define ALARMD_RTC_MAX_SEC ((int64_t)UINT32_MAX)

typedef struct alarmd_alarm{
	char name[ALARMD_NAME_MAX+1];
	char label[ALARMD_LABEL_MAX+1];
	uint64_t owner_uid;
	uint64_t id;
	int64_t unix_sec;
	int64_t created_unix_sec;
	uint64_t sequence;
	/* Service only: the event went out but the state did not commit. */
	bool sent;
	/* Service only: failed deliveries in a row, and when to try again. */
	unsigned retry_count;
	uint32_t retry_delay_ms;
	uint64_t retry_ms;
	/* The same moment on the wall clock, rounded up to a second for the RTC. */
	int64_t retry_unix_sec;
}alarmd_alarm;

typedef struct alarmd_backend{
	int(*set_alarm)(void*opaque,bool enabled,int64_t unix_sec,
		uint64_t generation,uint64_t*applied);
	int(*read_alarm)(void*opaque,bool*enabled,bool*pending,int64_t*unix_sec);
	int(*read_time)(void*opaque,int64_t*unix_sec);
	int(*fd)(void*opaque);
	int(*poll)(void*opaque);
	int(*recover)(void*opaque);
	void*opaque;
}alarmd_backend;

typedef struct alarmd_service_config{
	const char*path;
	const alarmd_backend*backend;
	void*backend_opaque;
	const char*state_path;
}alarmd_service_config;

typedef struct alarmd_service{
	const char*path;
	const alarmd_backend*backend;
	void*backend_opaque;
	alarmd_alarm*alarms;
	size_t count;
	int bus;
	int events;
	int set_method;
	int cancel_method;
	int alarms_property;
	int capabilities_property;
	int timer_fd;
	int pending_error;
	/* The backoff of the RTC; each alarm has its own for its delivery. */
	uint64_t retry_ms;
	uint32_t retry_delay_ms;
	int last_log_error;
	bool rtc_permanent;
	bool rtc_disarm_tried;
	bool rtc_armed;
	bool rtc_need_reprogram;
	bool rtc_hw_unknown;
	bool rtc_need_recover;
	int64_t rtc_deadline;
	int64_t rtc_hw_deadline;
	int64_t rtc_software_deadline;
	int64_t rtc_horizon_wake_deadline;
	int64_t rtc_due_deadline;
	int64_t rtc_offset;
	bool rtc_offset_valid;
	uint64_t rtc_generation;
	uint64_t arm_generation;
	uint32_t rtc_granularity_sec;
	int64_t rtc_range_min_sec;
	int64_t rtc_range_max_sec;
	uint32_t rtc_horizon_sec;
	const char*state_path;
	bool storage_error;
	uint64_t next_id;
	uint64_t sequence;
	bool running;
}alarmd_service;

/*
 * Set, Cancel, Alarms, and Events are root-only; owner metadata is retained
 * for future non-root management, but current IPC callers are root only.
 * Times are rejected when already elapsed or outside the 32-bit RTC range.
 * All alarms are sorted; only the next wake is programmed: the earliest alarm
 * still to come, or the end of the backoff of a failed delivery before it.
 * A delivery that keeps failing stops waking the system, and is then tried
 * again only while something else keeps it awake.
 * Accepted alarms are saved under /data/auxiliaryos/alarmd on the existing
 * persistent /data volume, after the storage-ready gate opens.
 * On startup the service reconciles the RTC with the restored queue, dropping
 * any deadlines already passed. Without the mount the service stays unavailable.
 */
extern int alarmd_alarm_validate(const alarmd_alarm*alarm);
extern void alarmd_alarm_write(ipcbus_writer*writer,const alarmd_alarm*alarm);
extern int alarmd_alarm_read(ipcbus_view value,alarmd_alarm*alarm);
extern int alarmd_service_init(alarmd_service*service,const alarmd_service_config*config);
extern int alarmd_service_open(alarmd_service*service);
extern int alarmd_service_open_rtc(alarmd_service*service,const char*rtc_path);
extern int alarmd_service_ready(void);
extern int alarmd_service_refresh_capabilities(alarmd_service*service);
extern int alarmd_service_step(alarmd_service*service,int timeout_ms);
extern int alarmd_service_destroy(alarmd_service*service);
extern int alarmd_service_list(alarmd_service*service,alarmd_alarm*alarms,size_t capacity,size_t*count);
extern int alarmd_service_cancel(alarmd_service*service,uint64_t id);
extern int alarmd_service_set(alarmd_service*service,const alarmd_alarm*alarm);
extern int alarmd_service_poll(alarmd_service*service);
extern int alarmd_service_tick(alarmd_service*service);
extern int alarmd_service_clock_changed(alarmd_service*service);
extern int alarmd_service_alarm_event(alarmd_service*service,int64_t unix_sec,
	uint64_t generation);
extern int alarmd_service_report_error(alarmd_service*service,int error);
extern void alarmd_service_note_transient(alarmd_service*service,int error);
extern void alarmd_service_request_recover(alarmd_service*service);
extern int alarmd_service_consume_error(alarmd_service*service);
extern int alarmd_service_load_state(alarmd_service*service,const char*path);
extern int alarmd_service_save_state(alarmd_service*service,const char*path);
extern int alarmd_service_clear_state(const char*path);
extern int alarmd_client_set(int bus,const char*path,const alarmd_alarm*alarm,uint64_t*id);
extern int alarmd_client_cancel(int bus,const char*path,uint64_t id);
extern int alarmd_client_list(int bus,const char*path,alarmd_alarm*alarms,size_t capacity,size_t*count);
extern int alarmd_client_watch(int bus,const char*path,ipcbus_event_cb callback,void*userdata);
extern int alarmd_client_set_async(int bus,const char*path,const alarmd_alarm*alarm,uint64_t*id);
extern int alarmd_client_cancel_async(int bus,const char*path,uint64_t id);
extern int alarmd_backend_rtc_set(void*opaque,bool enabled,int64_t unix_sec,
	uint64_t generation,uint64_t*applied);
extern int alarmd_backend_rtc_read(void*opaque,bool*enabled,bool*pending,int64_t*unix_sec);
extern int alarmd_backend_rtc_time(void*opaque,int64_t*unix_sec);
extern int alarmd_backend_rtc_fd(void*opaque);
extern int alarmd_backend_rtc_poll(void*opaque);
extern int alarmd_rtc_open(alarmd_service*service,const char*path);
extern void alarmd_rtc_close(alarmd_service*service);

#endif
