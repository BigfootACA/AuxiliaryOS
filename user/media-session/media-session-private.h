/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _MEDIA_SESSION_PRIVATE_H
#define _MEDIA_SESSION_PRIVATE_H

#include<auxmediasession.h>
#include<ipcbus.h>
#include<signal.h>
#include<stdbool.h>
#include<sys/types.h>

#define MEDIA_SESSION_MAX 32U
#define MEDIA_SESSION_PER_UID 8U
#define MEDIA_SESSION_INPUT_MAX 16U
#define MEDIA_SESSION_INPUT_OBJECT_MAX 64U
#define MEDIA_SESSION_INPUT_PATH_MAX 192U
#define MEDIA_SESSION_METHODS 5U
#define MEDIA_SESSION_INPUT_RETRY_MS 100U
#define MEDIA_SESSION_INPUT_RETRY_MAX_MS 30000U

typedef struct media_session_owner media_session_owner;
typedef struct media_session media_session;
typedef struct media_session_input media_session_input;

struct media_session_input{
	bool used,removed,lost;
	char object[MEDIA_SESSION_INPUT_OBJECT_MAX];
	char path[MEDIA_SESSION_INPUT_PATH_MAX];
	int subscription;
	media_session*service;
};

struct media_session_owner{
	bool used,closing;
	uint64_t id,last_active;
	char path[AUX_MEDIASESSION_PATH_MAX];
	char audio[AUX_MEDIASESSION_AUDIO_MAX];
	media_session*service;
	uint64_t owner_bus;
	uid_t owner_uid;
	pid_t owner_pid;
	aux_mediasession_info info;
	bool audio_focus;
	int lease_fd,state_prop,events,focus_watch;
	int methods[MEDIA_SESSION_METHODS+1U];
};

struct media_session{
	int bus,changed,current_prop,input_watch;
	int methods[4];
	unsigned test_fail;
	const sigset_t*wait_mask;  // the signals held off while it waits, NULL for its own
	media_session_owner sessions[MEDIA_SESSION_MAX];
	media_session_owner*current;
	size_t count;
	uint64_t next_id,next_active;
	uint64_t next_input_scan;  // on the monotonic clock in ns: 0 now, UINT64_MAX not until a change
	unsigned input_retry_ms,input_scans;
	media_session_input inputs[MEDIA_SESSION_INPUT_MAX];
};

extern int media_session_info_validate(const aux_mediasession_info*info);
extern int media_session_info_read(ipcbus_view value,
	aux_mediasession_info*info);
extern void media_session_info_write(ipcbus_writer*writer,
	const aux_mediasession_info*info);
extern const char*media_session_state_name(uint32_t state);
extern uint32_t media_session_state_value(const char*name,size_t length);
extern const char*media_session_action_name(uint32_t action);
extern uint32_t media_session_action_value(const char*name,size_t length);
extern void media_session_current_write(ipcbus_writer*writer,
	const media_session_owner*owner);
extern int media_session_current_read(ipcbus_view value,
	aux_mediasession_current*current);

extern int media_session_init(media_session*service);
extern int media_session_poll(media_session*service,int timeout_ms);
extern void media_session_fini(media_session*service);
extern void media_session_key(media_session*service,uint16_t code);
extern int media_session_inputs_scan(media_session*service);
extern void media_session_input_scanned(media_session*service,bool failed,
	uint64_t now);
extern void media_session_inputs_reap(media_session*service);
extern void media_session_inputs_close(media_session*service);
extern int media_session_input_object_find(int bus,char*object,size_t size);
extern void media_session_input_collection_event(int bus,int subscription,
	const ipcbus_message*msg,void*private);

#endif
