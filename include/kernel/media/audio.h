/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Kernel side of the audio core. Cards and endpoints are discovered through
 * /kernel/audio; each endpoint opens a bounded shared PCM ring and a status
 * page. The hardware driver only moves frames and maintains its clock.
 */
#ifndef _KERNEL_MEDIA_AUDIO_H
#define _KERNEL_MEDIA_AUDIO_H

#include<defines.h>
#include<auxaudio.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/shmem.h>
#include<kernel/task/sync.h>
#include<kernel/task/wait-event.h>
#include<kernel/task/workqueue.h>

typedef struct audio_card audio_card;
typedef struct audio_endpoint audio_endpoint;
typedef struct audio_stream audio_stream;

#define AUDIO_FORMAT_S16LE BIT(0)
#define AUDIO_MAX_CONTROLS 8U
#define AUDIO_MAX_ENDPOINTS 8U
#define AUDIO_MAX_JACKS 32U
#define AUDIO_MAX_CARDS 8U
#define AUDIO_MAX_STREAMS 64U
#define AUDIO_MAX_STREAM_BYTES (4U*1024U*1024U)

typedef struct audio_caps{
	uint32_t formats;
	uint32_t rate_min,rate_max;
	uint32_t channels_min,channels_max;
	uint32_t period_frames_min,period_frames_max;
	uint32_t periods_min,periods_max;
	uint32_t fifo_frames;
	bool mmap;
}audio_caps;

typedef struct audio_params{
	uint32_t format,rate,channels;
	uint32_t period_frames,periods;
	bool exclusive;
}audio_params;

typedef struct audio_control_desc{
	const char*name;
	int32_t min,max,step,value;
	bool writable;
}audio_control_desc;

typedef struct audio_jack_desc{
	const char*name,*type,*endpoint;
	bool connected;
}audio_jack_desc;

typedef struct audio_jack{
	char name[32],type[32],endpoint[32];
	bool connected;
}audio_jack;

struct audio_endpoint_ops{
	int(*open)(audio_stream*stream);
	int(*start)(audio_stream*stream);
	int(*stop)(audio_stream*stream);
	int(*prepare)(audio_stream*stream);
	int(*drain)(audio_stream*stream);
	int(*suspend)(audio_stream*stream);
	void(*close)(audio_stream*stream);
};

typedef struct audio_endpoint_desc{
	const char*name;
	bool capture;
	audio_caps caps;
	const struct audio_endpoint_ops*ops;
	void*priv;
}audio_endpoint_desc;

typedef struct audio_card_desc{
	const char*name,*driver,*model,*components;
	const audio_control_desc*controls;
	unsigned ncontrols;
	const audio_endpoint_desc*endpoints;
	unsigned nendpoints;
	const audio_jack_desc*jacks;
	unsigned njacks;
}audio_card_desc;

struct audio_endpoint{
	audio_card*card;
	char name[32];
	char path[160];
	bool capture;
	audio_caps caps;
	const struct audio_endpoint_ops*ops;
	void*priv;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*open_m;
	unsigned streams;
	uint64_t next_stream;
	audio_endpoint*next;
};

struct audio_card{
	char path[128];
	char id[32];
	char driver[32];
	char model[64];
	char components[160];
	audio_endpoint endpoints[AUDIO_MAX_ENDPOINTS];
	unsigned nendpoints;
	audio_control_desc controls[AUDIO_MAX_CONTROLS];
	unsigned ncontrols;
	audio_jack jacks[AUDIO_MAX_JACKS];
	unsigned njacks;
	int32_t control_values[AUDIO_MAX_CONTROLS];
	ipcbus_kproperty*control_props[AUDIO_MAX_CONTROLS];
	ipcbus_kproperty *info_prop,*caps_prop,*controls_prop,*jacks_prop;
	ipcbus_kproperty*topology_prop;
	ipcbus_kchannel*events;
	mutex lock;
	unsigned refs;
	bool registered,removing,props_freed;
	audio_card*next;
};

struct audio_stream{
	audio_endpoint*endpoint;
	audio_stream*next;
	audio_card*card;
	void*priv;
	uint64_t id;
	char path[192];
	unsigned refs;
	mutex control;
	spinlock stat_lock;
	wait_queue wait;
	file *buffer_file,*status_backing;
	shmem_kmapping*buffer_map,*status_map;
	uint8_t*buffer;
	size_t buffer_size;
	uint64_t buffer_frames,frame_bytes;
	aux_audio_status*status;
	uint64_t consumed,hw_frames;
	uint32_t state,status_seq,xruns,delay_frames;
	audio_params params;
	uint64_t owner_bus;
	pid_t owner_pid,owner_tgid;
	ipcbus_kproperty*state_prop;
	ipcbus_kmethod *start_m,*stop_m,*prepare_m,*drain_m,*pause_m;
	ipcbus_kmethod *close_m,*suspend_m;
	ipcbus_kwatch*watch;
	work_struct destroy_work;
	work_struct put_work;          /* a last reference a method handler could not drop */
	bool closing,destroyed,published,counted,opened,owner_released;
};

extern int audio_core_init(void);
extern int audio_card_register(const audio_card_desc*desc,audio_card**out);
extern void audio_card_unregister(audio_card*card);
extern void audio_card_get(audio_card*card);
extern void audio_card_put(audio_card*card);
extern int audio_card_jack_set(audio_card*card,unsigned index,bool connected);
extern audio_card*audio_card_find(const char*name);
extern audio_endpoint*audio_endpoint_find(const char*card,const char*direction);
#ifdef CONFIG_SELFTEST
#define AUDIO_TEST_BUS_GONE 0          /* the owner's bus gone and the stream closed, its reference still held */
#define AUDIO_TEST_OWNER_DROP 1        /* the owner's reference claimed, not yet dropped */
extern void(*audio_stream_test_hook)(unsigned stage);
extern void audio_card_test_publish(audio_card*card);
extern void audio_card_test_set_free_hook(void(*hook)(audio_card*card));
#endif
extern int audio_card_control_get(audio_card*card,unsigned id,int32_t*value);
extern int audio_card_control_set(audio_card*card,unsigned id,int32_t value);
extern int audio_open_kernel(audio_endpoint*endpoint,const audio_params*params,
	audio_stream**out);
extern void audio_stream_get(audio_stream*stream);
extern void audio_stream_put(audio_stream*stream);
extern int audio_stream_start(audio_stream*stream);
extern int audio_stream_stop(audio_stream*stream);
extern int audio_stream_prepare(audio_stream*stream);
extern int audio_stream_suspend(audio_stream*stream);
extern void audio_stream_close(audio_stream*stream);
extern void audio_stream_advance(audio_stream*stream,uint64_t frames);
extern void audio_stream_advance_at(audio_stream*stream,uint64_t frames,
	uint64_t mono_ns);
extern void audio_stream_xrun(audio_stream*stream);
extern void audio_stream_copy_in(audio_stream*stream,uint64_t frame,
	const void*data,size_t frames);
extern void audio_stream_copy_out(audio_stream*stream,void*data,
	uint64_t frame,size_t frames);
extern size_t audio_stream_playback_avail(audio_stream*stream);
extern size_t audio_stream_capture_avail(audio_stream*stream);
extern void audio_stream_status_update(audio_stream*stream,uint32_t state);

#endif
