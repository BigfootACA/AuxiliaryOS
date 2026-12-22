/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _AUDIOD_H
#define _AUDIOD_H

#include<auxaudio.h>
#include<ipcbus.h>
#include<stdbool.h>
#include<stdint.h>

#define AUDIOD_PATH "/system/audio"
#define AUDIOD_STREAM_PREFIX AUDIOD_PATH "/streams/"
#define AUDIOD_PERIOD_MS 10U
#define AUDIOD_MAX_CLIENTS_PER_UID 8U
#define AUDIOD_HW_PERIOD_FRAMES 480U
#define AUDIOD_HW_PERIODS 4U
#define AUDIOD_HW_RATE 48000U
#define AUDIOD_HW_CHANNELS 2U
#define AUDIOD_PAGE_SIZE 4096U
#define AUDIOD_MAX_CLASSES 16U
#define AUDIOD_MAX_ROUTES 16U
#define AUDIOD_ROUTE_RETRY_MS 100U
#define AUDIOD_ROUTE_RETRY_MAX_MS 30000U

enum audiod_focus_mode{
	AUDIOD_FOCUS_PERMANENT,
	AUDIOD_FOCUS_TRANSIENT,
	AUDIOD_FOCUS_DUCK,
};

enum audiod_focus_state{
	AUDIOD_FOCUS_INACTIVE,
	AUDIOD_FOCUS_ACTIVE,
	AUDIOD_FOCUS_DUCKED,
	AUDIOD_FOCUS_SUSPENDED,
};

typedef struct audiod_class{
	char name[16];
	unsigned priority;
	enum audiod_focus_mode mode;
	bool privileged;
}audiod_class;

typedef struct audiod_policy{
	int master,duck_percent;
	audiod_class classes[AUDIOD_MAX_CLASSES];
	unsigned nclasses;
	char routes[AUDIOD_MAX_ROUTES][32];
	unsigned nroutes;
}audiod_policy;

typedef struct audiod_hw audiod_hw;
typedef struct audiod_client audiod_client;
typedef struct audiod audiod;

struct audiod_hw{
	bool open,running;
	char card[32];
	char endpoint[32];
	char path[192];
	int buffer_fd,status_fd;
	void*buffer;
	aux_audio_status*status;
	size_t buffer_size;
	uint64_t frames;
	uint32_t rate,channels,frame_bytes;
	uint64_t appl;
	uint64_t started_ns;
};

struct audiod_client{
	bool used,closing,started,paused,exclusive,kernel,capture;
	uint64_t id;
	char path[192];
	char usage[16],content[32],state[16];
	uint64_t owner_bus;
	uint32_t owner_uid;
	int owner_pid;
	int lease_fd;
	int ring_fd,status_fd;
	void*ring_map,*status_map;
	size_t ring_size;
	aux_audio_ring*ring;
	aux_audio_status*status;
	uint8_t*data;
	uint64_t capacity,frame_bytes;
	uint32_t rate,channels;
	/* Frames since Prepare, of which the ring keeps the low 32 bits. */
	uint64_t mix_pos,captured_frames;
	uint64_t cap_pos;
	uint32_t mix_frac,cap_frac;
	uint64_t published;
	int event_fd;
	uint32_t status_seq;
	int volume;
	int state_prop,volume_prop,focus_prop,owner_uid_prop,owner_bus_prop;
	int methods[8];
	bool focus_requested;
	enum audiod_focus_state focus;
};

struct audiod{
	int bus,kbus,events;
	int state_prop,policy_prop,master_prop;
	int methods[5];
	int master;
	uint32_t duck_percent;
	audiod_policy policy;
	int device_events,device_names;
	bool route_dirty;
	uint32_t route_retry_ms;
	uint64_t route_retry_ns;
	char route_type[32];
	audiod_hw sink,source;
	audiod_client clients[AUX_AUDIO_MAX_CLIENTS];
	bool exclusive_active;
	uint64_t next_id;
	uint64_t sink_mixed;
	uint64_t source_read;
	uint64_t next_tick_ns;
};

extern audiod audio;
extern int audiod_open_sink(audiod*audio,const char*card,
	const char*endpoint);
extern void audiod_close_sink(audiod*audio);
extern int audiod_hw_start(audiod_hw*hw);
extern int audiod_hw_stop(audiod_hw*hw);
extern int audiod_hw_prepare(audiod_hw*hw);
extern int audiod_hw_suspend(audiod_hw*hw);
extern void audiod_client_close(audiod*audio,audiod_client*client);
extern void audiod_client_state(audiod*audio,audiod_client*client,
	const char*state);
extern void audiod_reclaim(audiod*audio,audiod_client*client);
extern void audiod_event(audiod*audio,const char*name,const char*text);
extern void audiod_focus_update(audiod*audio);
extern void audiod_focus_claim(audiod*audio,audiod_client*client);

#endif
