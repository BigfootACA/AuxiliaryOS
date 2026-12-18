/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MEDIA_CAMERA_INTERNAL_H
#define _KERNEL_MEDIA_CAMERA_INTERNAL_H

#include<kernel/ipc/ipcbus.h>
#include<kernel/dma/fence.h>
#include<kernel/media/camera-wire.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>

#define CAMERA_SQ_ENTRIES 16
#define CAMERA_CQ_ENTRIES 32
#define CAMERA_INFLIGHT 8
#define CAMERA_SLOTS 64
#define CAMERA_BODY_LIMIT (60*1024)
#define CAMERA_DEFAULT_NS 2000000000ULL
#define CAMERA_MAX_NS 10000000000ULL
#define CAMERA_MAX_QUEUE 64
#define CAMERA_FOURCC 0x59455247U /* GREY */

enum camera_phase{
	CAMERA_CREATED, CAMERA_CONFIGURED, CAMERA_STREAMING, CAMERA_FLUSHING,
	CAMERA_SUSPENDED, CAMERA_CLOSED,
};

enum camera_reason{
	CAMERA_REASON_NONE, CAMERA_NO_REQUEST, CAMERA_BLOCKED, CAMERA_CONTROL_LATE,
	CAMERA_CLIENT_CLOSE, CAMERA_BUS_GONE, CAMERA_GRANT_REVOKED,
	CAMERA_POLICY_PAUSE, CAMERA_REMOVED, CAMERA_FAULT,
};

enum camera_event_kind{
	CAMERA_DROPPED=5, CAMERA_SLOT_RELEASED=6, CAMERA_FLUSHED=7,
	CAMERA_SUSPEND_EVENT=8, CAMERA_RESUME_EVENT=9, CAMERA_ERROR=10,
	CAMERA_REVOKED=12, CAMERA_CLOSED_EVENT=13,
};

typedef struct camera_region{
	size_t offset,length,stride;
	bool writable;
}camera_region;

typedef struct camera_stream{
	uint16_t id;
	uint32_t width,height;
	const char*source;
	const char*usage;
}camera_stream;

typedef struct camera_slot{
	file*buffer;
	shmem_kmapping*map;
	uint8_t*data;
	size_t size;
	uint64_t cookie;
	uint16_t stream;
	bool busy,retiring;
}camera_slot;

typedef struct camera_fence{
	uint64_t token;
	file*file;
}camera_fence;

typedef struct camera_job{
	uint64_t id,deadline,frame_limit;
	file*acquire;
	uint16_t count;
	uint16_t slots[CAMERA_MAX_STREAMS];
	uint16_t streams[CAMERA_MAX_STREAMS];
	dma_fence*release[CAMERA_MAX_STREAMS];
}camera_job;

typedef struct camera_device{
	const char*path;
	bool sensor;
	uint64_t graph_gen;
	struct camera_session*active;
	void(*before_publish)(ipcbus_kcall*call,void*data);
	void(*test_after_create)(void*data);
	void*test_data;
}camera_device;

typedef struct camera_session{
	mutex lock;
	wait_queue poll_wait;
	camera_device*device;
	uint64_t gen,owner_bus;
	mm_struct*owner_mm;
	ipcbus_kwatch*watch;
	ipcbus_kpublication*publication;
	ipcbus_kproperty*state,*format;
	ipcbus_kchannel*events;
	ipcbus_kmethod*methods[12];
	char path[256];
	enum camera_phase phase;
	unsigned error,reason;
	bool committed,exit,worker_started,flushing_to_running,flush_to_suspend;
	uint32_t flush_tail;
	uint64_t state_seq,event_seq,sequence,dropped[3],dropped_total,next_cookie;
	uint64_t pending_event,poll_seen,next_sof,fence_context;
	unsigned pending_kind;
	unsigned pending_error,pending_reason;
	unsigned refs,nstreams;
	camera_stream streams[CAMERA_MAX_STREAMS];
	camera_region regions[CAMERA_REGION_COUNT];
	size_t ring_size;
	file*backing;
	shmem_kmapping*map;
	camera_header*header;
	camera_client*client;
	camera_sqe*sq;
	camera_cqe*cq;
	uint8_t*param,*meta,*param_copy;
	uint32_t sq_head,sq_seen,cq_head,cq_tail;
	unsigned job_cq,event_cq,reserved;
	uint32_t cq_kind[CAMERA_CQ_ENTRIES];
	camera_job completed[CAMERA_CQ_ENTRIES];
	uint64_t last_request;
	unsigned first_job,njobs;
	camera_job jobs[CAMERA_INFLIGHT];
	camera_slot slots[CAMERA_SLOTS];
	camera_fence fences[CAMERA_SQ_ENTRIES];
	uint64_t next_token;
}camera_session;

int camera_device_publish(camera_device*device);
int camera_read_request(ipcbus_kcall*call,uint64_t gen,ipcbus_view*body);
int camera_envelope(ipcbus_writer*out,uint64_t gen,ipcbus_writer*body);
int camera_get_int(ipcbus_view map,const char*key,int64_t*value);
int camera_reply(ipcbus_kcall*call,uint64_t gen,ipcbus_writer*body,file*fd);
void camera_int(ipcbus_writer*w,const char*key,int64_t val);
void camera_string(ipcbus_writer*w,const char*key,const char*val);
void camera_notify(camera_session*s,unsigned event,unsigned error,unsigned reason);
void camera_session_stop(camera_session*s,unsigned error,unsigned reason);
void camera_session_get(camera_session*s);
void camera_session_put(camera_session*s);
file*camera_ring_create(camera_session*s,int*err);
int camera_ring_run(camera_session*s);
int camera_ring_flush(camera_session*s,bool suspend);
void camera_ring_cancel(camera_session*s,int error);
void camera_ring_event(camera_session*s,unsigned event,unsigned error,unsigned reason);
void camera_drop_bindings(camera_session*s);
int camera_register_buffers(camera_session*s,ipcbus_kcall*call,ipcbus_view body);
int camera_unregister_buffers(camera_session*s,ipcbus_kcall*call,ipcbus_view body);
int camera_bind_acquire(camera_session*s,ipcbus_kcall*call,ipcbus_view body);
int camera_unbind_acquire(camera_session*s,ipcbus_kcall*call,ipcbus_view body);
int camera_export_fence(camera_session*s,ipcbus_kcall*call,ipcbus_view body);
void camera_release_slot(camera_session*s,unsigned index);
void camera_purge_tokens(camera_session*s);
int camera_ring_kick(camera_session*s,uint32_t count);
int camera_ring_ack(camera_session*s);
dma_fence*camera_fake_fence(uint64_t context,uint64_t seqno);

#endif
