/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The media core publishes codec engines under /kernel/media and hands
 * each session a job ring. Drivers describe themselves with data tables
 * and keep all chip differences behind a small set of callbacks.
 */
#ifndef _KERNEL_MEDIA_CORE_H
#define _KERNEL_MEDIA_CORE_H

#include<stddef.h>
#include<stdint.h>
#include<sys/types.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/media/ring.h>

#ifdef __cplusplus
extern "C"{
#endif

struct media_session;
struct media_device;
typedef struct media_session media_session;
typedef struct media_device media_device;
typedef struct media_job media_job;

typedef enum media_slot_role{
	MEDIA_SLOT_BITSTREAM,
	MEDIA_SLOT_FRAME,
	MEDIA_SLOT_REFERENCE,
	MEDIA_SLOT_STATS,
	MEDIA_SLOT_METADATA,
}media_slot_role;

typedef struct media_range{uint32_t min,max,step;}media_range;
typedef struct media_align{uint32_t width,height,plane;}media_align;
typedef struct media_caps_raw{
	const char*fourcc;
	const char*const*modifiers;
}media_caps_raw;

typedef struct media_caps{
	const char*codec,*direction,*model;
	const char*const*profiles;
	const char*const*coded_formats;
	uint32_t max_bitstream_size;
	const media_caps_raw*raw;
	uint32_t nraw;
	media_range width,height;
	uint64_t max_mbps;
	uint32_t max_sessions;
	media_range frame_slots;
	uint32_t bitstream_slots;
	media_align align;
	const char*const*features;
	const char*const*stateless_decode_modes;
	const char*const*stateless_start_codes;
	const char*const*stateless_params;
}media_caps;

typedef struct media_device_info{
	const char*driver,*bus_info,*model,*firmware;
	uint32_t version,flags;
}media_device_info;

typedef struct media_format{
	uint32_t width,height;
	uint32_t coded_min_buffers,raw_min_buffers;
	const char*coded_format,*raw_fourcc;
}media_format;

typedef enum media_event{
	MEDIA_EVENT_SOURCE_CHANGE=AUX_MEDIA_EVENT_SOURCE_CHANGE,
	MEDIA_EVENT_EOS=AUX_MEDIA_EVENT_EOS,
	MEDIA_EVENT_ERROR=AUX_MEDIA_EVENT_ERROR,
	MEDIA_EVENT_SUSPENDED=AUX_MEDIA_EVENT_SUSPENDED,
	MEDIA_EVENT_RESUMED=AUX_MEDIA_EVENT_RESUMED,
	MEDIA_EVENT_SKIPPED=AUX_MEDIA_EVENT_SKIPPED,
	MEDIA_EVENT_FRAME_DROPPED=AUX_MEDIA_EVENT_FRAME_DROPPED,
}media_event;

/*
 * Configure validates the session's Config value and fills the format
 * the core publishes. Submit takes a job: 0 means the device owns it and
 * will complete it, a positive errno means the core completes it with
 * that error right away. Drain is optional and takes DRAIN jobs the same
 * way, for a device whose pipeline holds frames back until told to empty
 * it; it completes them with AUX_CQE_EOS, or with an error from flush,
 * close or a failure, exactly once. Without it the core completes a DRAIN
 * once every earlier job has completed, or with ECANCELED as soon as the
 * session fails or closes.
 */
typedef struct media_device_ops{
	int(*configure)(struct media_session*,ipcbus_view config,media_format*out);
	int(*submit)(struct media_session*,media_job*);
	void(*flush)(struct media_session*);
	void(*close)(struct media_session*);
	int(*drain)(struct media_session*,media_job*);
}media_device_ops;

typedef struct media_device_desc{
	const char*name;
	const media_device_info*info;
	const media_caps*caps;
	size_t ncaps;
	const media_device_ops*ops;
	void*priv;
	uint32_t max_sessions;
	/* CreateSession access; zero mode selects a direction-based default. */
	uint32_t create_mode;
	gid_t create_gid;
}media_device_desc;

extern int media_device_register(const media_device_desc*desc,
	struct media_device**out);
extern void media_device_unregister(struct media_device*dev);
extern struct media_device*media_device_find(const char*name);
/* The priv its descriptor registered, for callbacks that start from a session. */
extern void*media_device_priv(struct media_device*dev);
extern int media_device_create_session(struct media_device*dev,
	ipcbus_kcall*call);

/* Device helpers, valid from the callbacks above. */
extern void*media_session_priv(struct media_session*session);
extern void media_session_set_priv(struct media_session*session,void*priv);
extern void media_session_get(struct media_session*session);
extern void media_session_put(struct media_session*session);
extern struct media_device*media_session_device(struct media_session*session);
extern void*media_device_priv(struct media_device*dev);
extern const char*media_session_codec(struct media_session*session);
extern const char*media_session_direction(struct media_session*session);
extern ipcbus_view media_session_config(struct media_session*session);
extern bool media_session_reconfiguring(struct media_session*session);
extern struct media_session*media_job_session(media_job*job);
extern const aux_media_sqe*media_job_sqe(media_job*job);
extern const void*media_job_param(media_job*job,size_t*size);
/*
 * Map a registered slot for the lifetime of the job; the core unmaps
 * everything a job still holds when it completes. Virtual devices use
 * this the way hardware drivers will use their IOMMU mappings.
 */
extern int media_job_slot_map(media_job*job,uint16_t slot,bool writable,
	void**addr);
extern int media_job_slot_size(media_job*job,uint16_t slot,uint64_t*size);
extern void media_job_complete(media_job*job,int result,uint32_t flags,
	uint64_t pts,uint16_t slot,uint16_t aux16,uint32_t aux32);
/* Extra stream/request CQEs before the final media_job_complete(). */
extern void media_job_cqe(media_job*job,int result,uint32_t flags,
	uint64_t pts,uint16_t slot,uint16_t aux16,uint32_t aux32);

/* Device-originated state transitions, valid from submit/flush/close. */
extern void media_session_event(struct media_session*session,
	media_event event,uint32_t payload);
extern bool media_session_closing(const struct media_session*session);
extern int media_session_source_change(struct media_session*session,
	uint32_t width,uint32_t height,uint32_t min_buffers);
extern void media_session_fail(struct media_session*session,int error);
/* The predicate runs under the same session lock as Configure. */
extern void media_session_fail_if(struct media_session*session,int error,
	bool(*pending)(void*),void*data);
extern uint32_t media_session_generation(struct media_session*session);
/*
 * Device power state (media design §6.1, State.power and Events):
 * fail: "failed" with the error, until a recover;
 * recovering: its firmware crashed and the device brings it back:
 * "recovering" with the error (a positive errno; 0 or less is reported as
 * EIO, with a warning), FirmwareCrashed with that error on Events;
 * recover: "on" again, Recovered on Events when it was not on.
 * Each event goes out with its State change, in the same order.
 */
extern void media_device_fail(struct media_device*dev,int error);
extern void media_device_recovering(struct media_device*dev,int error);
extern void media_device_recover(struct media_device*dev);

/* Built-in QEMU media devices; media core calls these once. */
extern int mtcodec_media_init(void);

#ifdef __cplusplus
}
#endif
#endif
