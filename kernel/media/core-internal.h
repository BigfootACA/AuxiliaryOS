/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MEDIA_CORE_INTERNAL_H
#define _KERNEL_MEDIA_CORE_INTERNAL_H
#include<defines.h>
#include<errno.h>
#include<stdbool.h>
#include<stdint.h>
#include<sys/types.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/media/core.h>
#include<kernel/mm/shmem.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>

typedef struct media_device media_device;
typedef struct media_session media_session;
struct mm_struct;

typedef struct media_slot_map{
	shmem_kmapping*map;
}media_slot_map;

typedef struct media_slot{
	file*file;
	uint64_t size;
	media_slot_role role;
	uint32_t width,height,stride;
	bool registered,pending,accounted;
	unsigned inflight;
}media_slot;

struct media_job{
	media_session*session;
	aux_media_sqe sqe;
	uint64_t seq;
	bool owned;                    /* a worker handed it to the device */
	void*param;
	size_t param_len;
	struct dma_fence*out_fence;
	int out_fd;
	media_slot_map maps[8];
	unsigned nmaps;
	bool param_accounted;
	struct media_job*next;
};

#define MEDIA_GLOBAL_SESSIONS_MAX 32U
#define MEDIA_GLOBAL_BUFFER_BYTES_MAX (256ULL*1024*1024)
#define MEDIA_GLOBAL_PARAM_BYTES_MAX (16ULL*1024*1024)

typedef enum media_session_state{
	MEDIA_SESSION_CREATED,
	MEDIA_SESSION_RUNNING,
	MEDIA_SESSION_RECONFIG,
	MEDIA_SESSION_DRAINING,
	MEDIA_SESSION_STOPPED,
	MEDIA_SESSION_FAILED,
	MEDIA_SESSION_SUSPENDED,
	MEDIA_SESSION_CLOSED,
}media_session_state;

struct media_session{
	media_device*device;
	uint64_t id;
	char path[192];
	unsigned refs;
	mutex lock;
	wait_queue queue_wait,poll_wait;

	file*backing;
	file*ring;
	bool ring_ref_held;
	shmem_kmapping*ring_map;
	aux_media_ring_hdr*hdr;
	void *sq,*cq,*param,*meta;
	uint64_t ring_size;
	uint32_t sq_entries,cq_entries;
	uint64_t param_offset,param_size,meta_offset,meta_size;
	uint32_t ring_sq_head,ring_cq_tail;

	media_session_state state;
	bool closed;
	int error;
	uint64_t generation;
	uint64_t fence_context;
	uint64_t accepted_seq,completed_seq;
	uint64_t*done_seqs;           /* completed, out of timeline order */
	unsigned ndone_seqs,cap_done_seqs;
	unsigned reserved;           /* unseen + owned jobs + pending releases */

	void*config;
	size_t config_len;
	char codec[32],direction[16];
	void*priv;
	media_format format;
	bool global_accounted;
	bool detached;
	unsigned flushing;            /* Flush calls in the driver */

	uint64_t owner_bus;
	pid_t owner_pid,owner_tgid;
	struct mm_struct*owner_mm;
	ipcbus_kwatch*bus_watch;

	media_slot slots[AUX_MEDIA_SLOT_MAX];
	unsigned pending_releases;

	struct media_job*queue_head,*queue_tail;
	unsigned queued;              /* accepted jobs not yet owned */
	unsigned owned;               /* jobs a device or the worker owns */
	unsigned active_jobs;         /* accepted media jobs not completed */
	uint32_t in_fence_timeout_ms;
	struct dma_fence*timeline[AUX_MEDIA_FENCE_SLOTS];
	bool worker_exit;
	task*worker;
	bool worker_started;          /* joined only then (lock) */

	ipcbus_kproperty *config_prop,*format_prop,*state_prop;
	ipcbus_kmethod *configure_m,*register_m,*unregister_m,*flush_m,*close_m;
	ipcbus_kmethod*export_m;
	ipcbus_kchannel*events;
	media_session*next,*prev;
	work_struct put_work;         /* a last reference a method handler could not drop */
};

struct media_device{
	media_device_desc desc;
	char path[128];
	mutex lock;
	wait_queue sessions_wait;
	uint64_t next_id;
	unsigned nsessions;           /* until the driver has closed each */
	unsigned closing;             /* Close calls that have not handed their reference on */
	unsigned refs;
	bool removing;
	int error;
	const char*power;
	media_session*sessions;
	ipcbus_kproperty *info_prop,*caps_prop,*state_prop;
	ipcbus_kmethod*create_m;
	ipcbus_kchannel*events;
	media_device*next;
};

/* session.c */
/* *out holds a reference of the caller's, to drop with media_session_put(): anyone may close the session meanwhile. */
extern int media_session_create(media_device*dev,const char*codec,
	const char*direction,const void*config,size_t config_len,
	uint64_t owner_bus,pid_t owner_pid,pid_t owner_tgid,
	struct mm_struct*owner_mm,media_session**out);
extern void media_session_close(media_session*session);
extern bool media_session_get_unless_zero(media_session*session);
extern void media_session_put(media_session*session);
extern void media_session_bus_gone(uint64_t bus,void*priv);
extern bool media_session_closing(const media_session*session);
/* core.c */
extern workqueue*media_release_wq;
extern int media_root_prepare(void);
extern void media_device_sessions_stop(media_device*dev);
extern void media_device_get(media_device*dev);
extern void media_device_put(media_device*dev);

#endif
