/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<endian.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/dma/sync-file.h>
#include<kernel/task/poll.h>
#include<kernel/time/timer.h>
#include"camera-internal.h"

#define CAMERA_PERIOD_NS 16666667ULL

typedef struct frame_meta{
	camera_tlv tlv;
	uint64_t gen,sequence,sof;
	uint16_t planes,flags;
	uint32_t reserved;
	uint64_t bytes;
}frame_meta;

typedef struct result_meta{
	camera_tlv tlv;
	uint64_t gen,id,sequence,sof,dropped;
	uint32_t fail_mask,flags;
}result_meta;

typedef struct event_meta{
	camera_tlv tlv;
	uint64_t gen,event_seq,state_seq;
	uint32_t kind,reason,error,reserved;
}event_meta;

typedef struct reject_meta{
	camera_tlv tlv;
	uint64_t gen;
	uint32_t sq_index,reserved;
}reject_meta;

_Static_assert(sizeof(frame_meta)==48&&sizeof(result_meta)==56&&
	sizeof(event_meta)==48&&sizeof(reject_meta)==24,"camera metadata sizes");

static uint64_t monotonic_ns(void){
	timespec now={0};
	kernel_clock_gettime(CLOCK_MONOTONIC,&now);
	return (uint64_t)now.tv_sec*1000000000ULL+now.tv_nsec;
}

static uint32_t counter_load(const uint32_t*p){
	return le32toh(__atomic_load_n(p,__ATOMIC_ACQUIRE));
}

static void counter_store(uint32_t*p,uint32_t v){
	__atomic_store_n(p,htole32(v),__ATOMIC_RELEASE);
}

static camera_tlv tlv(unsigned type,unsigned bytes){
	return (camera_tlv){htole16(type),htole16(1),htole32(bytes)};
}

static unsigned cq_index(uint32_t index){return index&(CAMERA_CQ_ENTRIES-1);}

static void cq_publish(camera_session*s,unsigned kind,uint64_t id,int status,
	uint64_t stamp,uint16_t slot,uint16_t stream,const void*meta,size_t len){
	unsigned index=cq_index(s->cq_tail);
	uint32_t offset=index*CAMERA_META_STRIDE;
	memcpy(s->meta+offset,meta,len);
	s->cq[index]=(camera_cqe){
		.request_id=htole64(id),.status=(int32_t)htole32((uint32_t)status),
		.flags=htole32(kind),.sof_or_event=htole64(stamp),
		.slot=htole16(slot),.stream=htole16(stream),.meta_off=htole32(offset),
	};
	s->cq_kind[index]=kind;
	if(kind==CAMERA_EVENT)s->event_cq++;
	else s->job_cq++;
	counter_store(&s->header->cq_tail,++s->cq_tail);
	wait_queue_wake_all(&s->poll_wait);
}

static unsigned flags(camera_session*s){
	switch(s->phase){
	case CAMERA_STREAMING:return CAMERA_RUNNING;
	case CAMERA_SUSPENDED:case CAMERA_FLUSHING:return CAMERA_PAUSED;
	case CAMERA_CLOSED:return CAMERA_HUP|(s->reason==CAMERA_FAULT?CAMERA_FAILED:0);
	default:return 0;
	}
}

static void publish_event(camera_session*s){
	if(!s->pending_event||s->event_cq>=CAMERA_EVENT_RESERVE||
	   s->cq_tail-s->cq_head>=CAMERA_CQ_ENTRIES)return;
	event_meta meta={
		.tlv=tlv(CAMERA_EVENT_META,sizeof(meta)),.gen=htole64(s->gen),
		.event_seq=htole64(s->pending_event),.state_seq=htole64(s->state_seq),
		.kind=htole32(s->pending_kind),.reason=htole32(s->pending_reason),
		.error=htole32(s->pending_error),
	};
	cq_publish(s,CAMERA_EVENT,0,-(int)s->pending_error,s->pending_event,
		CAMERA_NO_SLOT,CAMERA_NO_SLOT,&meta,sizeof(meta));
	s->pending_event=0;
}

void camera_ring_event(camera_session*s,unsigned event,unsigned error,unsigned reason){
	if(!s->header)return;
	counter_store(&s->header->flags,flags(s));
	__atomic_store_n(&s->header->state_seq,htole64(s->state_seq),__ATOMIC_RELEASE);
	__atomic_store_n(&s->header->event_seq,htole64(s->event_seq),__ATOMIC_RELEASE);
	if(event){
		s->pending_event=s->event_seq;
		s->pending_kind=event;
		s->pending_error=error;
		s->pending_reason=reason;
		publish_event(s);
	}
	wait_queue_wake_all(&s->poll_wait);
}

static void release_fences(camera_job*job){
	for(unsigned i=0;i<job->count;i++)dma_fence_put(job->release[i]);
	memset(job,0,sizeof(*job));
}

int camera_ring_ack(camera_session*s){
	uint32_t head=counter_load(&s->client->cq_head);
	if(head-s->cq_head>s->cq_tail-s->cq_head)return EPROTO;
	bool advanced=head!=s->cq_head;
	while(s->cq_head!=head){
		unsigned index=cq_index(s->cq_head++);
		switch(s->cq_kind[index]){
		case CAMERA_EVENT:s->event_cq--;break;
		case CAMERA_DONE:release_fences(&s->completed[index]); /* fall through */
		default:s->job_cq--;break;
		}
	}
	publish_event(s);
	if(advanced)wait_queue_wake_all(&s->poll_wait);
	return 0;
}

static int observe_sq(camera_session*s){
	uint32_t tail=counter_load(&s->client->sq_tail);
	if(tail-s->sq_seen>CAMERA_SQ_ENTRIES-(s->sq_seen-s->sq_head))return EPROTO;
	s->sq_seen=tail;
	return 0;
}

static int observe_client(camera_session*s){
	int error=observe_sq(s);
	if(!error)error=camera_ring_ack(s);
	if(error)camera_session_stop(s,error,CAMERA_FAULT);
	return error;
}

static uint64_t sqe_gen(const camera_sqe*sqe){
	return ((uint64_t)le32toh(sqe->gen_hi)<<32)|le32toh(sqe->gen_lo);
}

static void reject(camera_session*s,const camera_sqe*sqe,int error){
	reject_meta meta={
		.tlv=tlv(CAMERA_REJECT_META,sizeof(meta)),
		.gen=htole64(sqe_gen(sqe)),.sq_index=htole32(s->sq_head),
	};
	cq_publish(s,CAMERA_REJECT,le64toh(sqe->request_id),-error,0,
		CAMERA_NO_SLOT,CAMERA_NO_SLOT,&meta,sizeof(meta));
}

static int stream_ordinal(camera_session*s,uint16_t id){
	for(unsigned i=0;i<s->nstreams;i++)if(s->streams[i].id==id)return (int)i;
	return -1;
}

static int request_tlv(camera_session*s,const camera_sqe*sqe,camera_job*job,
	unsigned*token_index){
	uint32_t offset=le32toh(sqe->param_off),length=le32toh(sqe->param_len);
	if(length>CAMERA_MAX_PARAM)return E2BIG;
	if(offset<8||(offset&7)||!length||offset>CAMERA_PARAM_BYTES||
	   length>CAMERA_PARAM_BYTES-offset)return EINVAL;
	memcpy(s->param_copy,s->param+offset,length);
	uint64_t token=0;
	bool request=false,settings=false;
	unsigned count=0;
	for(uint32_t at=0;at<length;){
		camera_tlv h;
		if(length-at<sizeof(h))return EINVAL;
		memcpy(&h,s->param_copy+at,sizeof(h));
		unsigned type=le16toh(h.type);
		uint32_t size=le32toh(h.size);
		if(++count>64)return E2BIG;
		if(size<sizeof(h)||size>length-at||round_up(size,8)>length-at)return EINVAL;
		if(le16toh(h.version)!=1)return EPROTO;
		for(uint32_t i=size;i<round_up(size,8);i++)if(s->param_copy[at+i])return EINVAL;
		const uint8_t*p=s->param_copy+at+sizeof(h);
		if(type==CAMERA_REQUEST){
			if(request||size!=sizeof(h)+sizeof(token)+job->count*sizeof(camera_target))return EINVAL;
			request=true;
			memcpy(&token,p,sizeof(token));token=le64toh(token);
			p+=sizeof(token);
			int previous=-1;
			for(unsigned i=0;i<job->count;i++){
				camera_target target;
				memcpy(&target,p+i*sizeof(target),sizeof(target));
				uint16_t slot=le16toh(target.slot),stream=le16toh(target.stream);
				int ordinal=stream_ordinal(s,stream);
				if(target.reserved||slot>=CAMERA_SLOTS||slot!=le16toh(sqe->slots[i])||
				   ordinal<=previous)return EINVAL;
				camera_slot*b=&s->slots[slot];
				if(!b->buffer||b->retiring||b->cookie!=le64toh(target.cookie))return ESTALE;
				if(b->stream!=stream)return EINVAL;
				if(b->busy)return EBUSY;
				job->slots[i]=slot;
				job->streams[i]=stream;
				previous=ordinal;
			}
		}else if(type==CAMERA_SETTINGS){
			if(settings)return EINVAL;
			settings=true;
			if(size!=sizeof(h))return ENOTSUP; /* No controls advertised by this sensor. */
		}else if(type&0x8000)return ENOTSUP;
		at+=round_up(size,8);
	}
	if(!request)return EINVAL;
	if(token){
		for(unsigned i=0;i<CAMERA_SQ_ENTRIES;i++)if(s->fences[i].token==token){
			*token_index=i;
			return 0;
		}
		return ESTALE;
	}
	return 0;
}

static int parse_sqe(camera_session*s,const camera_sqe*sqe,camera_job*job,
	unsigned*token_index,uint64_t now){
	job->id=le64toh(sqe->request_id);
	if(!job->id||job->id<=s->last_request)return EINVAL;
	if(sqe->flags||sqe->reserved||sqe->reserved_end)return EINVAL;
	if(sqe_gen(sqe)!=s->gen)return ESTALE;
	job->count=le16toh(sqe->nr_slots);
	if(sqe->opcode==CAMERA_CAPTURE){
		if(!job->count||job->count>s->nstreams)return EINVAL;
	}else if(sqe->opcode==CAMERA_NOP){
		if(job->count||sqe->param_off||sqe->param_len)return EINVAL;
	}else return ENOTSUP;
	for(unsigned i=job->count;i<CAMERA_MAX_STREAMS;i++)
		if(le16toh(sqe->slots[i])!=CAMERA_NO_SLOT)return EINVAL;
	job->deadline=le64toh(sqe->deadline_ns);
	if(job->deadline){
		if(job->deadline<=now)return ETIMEDOUT;
		if(job->deadline-now>CAMERA_MAX_NS)return ERANGE;
	}else job->deadline=now+CAMERA_DEFAULT_NS;
	unsigned frames=le32toh(sqe->max_queue_frames);
	if(frames>CAMERA_MAX_QUEUE)return ERANGE;
	job->frame_limit=s->sequence+(frames?:8);
	return job->count?request_tlv(s,sqe,job,token_index):0;
}

static int credit(camera_session*s,unsigned needed){
	if(s->job_cq+s->reserved+needed>CAMERA_CQ_ENTRIES-CAMERA_EVENT_RESERVE||
	   s->cq_tail-s->cq_head+s->reserved+needed>CAMERA_CQ_ENTRIES)return EBUSY;
	return 0;
}

static void advance_sq(camera_session*s,uint64_t id){
	if(id>s->last_request)s->last_request=id;
	counter_store(&s->header->sq_head,++s->sq_head);
}

static int admit(camera_session*s,unsigned count,uint64_t now){
	unsigned advanced=0;
	while(advanced<count&&s->sq_head!=s->sq_seen){
		camera_sqe sqe;
		memcpy(&sqe,&s->sq[s->sq_head&(CAMERA_SQ_ENTRIES-1)],sizeof(sqe));
		if(s->phase==CAMERA_FLUSHING&&s->sq_head==s->flush_tail)break;
		unsigned token=CAMERA_SQ_ENTRIES;
		camera_job job={.id=le64toh(sqe.request_id)};
		int error=s->phase==CAMERA_FLUSHING?ECANCELED:parse_sqe(s,&sqe,&job,&token,now);
		if(credit(s,error?1:job.count+1)||(!error&&s->njobs==CAMERA_INFLIGHT))
			return advanced?0:EBUSY;
		if(!error)for(unsigned i=0;i<job.count;i++){
			job.release[i]=camera_fake_fence(s->fence_context+stream_ordinal(s,job.streams[i]),job.id);
			if(!job.release[i]){
				for(unsigned j=0;j<i;j++)dma_fence_put(job.release[j]);
				error=ENOMEM;
				break;
			}
		}
		if(error)reject(s,&sqe,error);
		else{
			if(token<CAMERA_SQ_ENTRIES){
				job.acquire=s->fences[token].file;
				s->fences[token]=(camera_fence){0};
			}
			for(unsigned i=0;i<job.count;i++)s->slots[job.slots[i]].busy=true;
			s->reserved+=job.count+1;
			s->jobs[(s->first_job+s->njobs++)%CAMERA_INFLIGHT]=job;
			camera_notify(s,0,0,0);
		}
		advance_sq(s,job.id);
		advanced++;
	}
	return 0;
}

static void finish(camera_session*s,int status,uint64_t sof,uint64_t sequence){
	camera_job*job=&s->jobs[s->first_job];
	uint32_t fail_mask=0;
	for(unsigned i=0;i<job->count;i++){
		unsigned index=job->slots[i];
		camera_slot*slot=&s->slots[index];
		int ordinal=stream_ordinal(s,job->streams[i]);
		if(status)fail_mask|=1U<<ordinal;
		else for(size_t j=0;j<slot->size;j++)
			slot->data[j]=(uint8_t)(3*(j%64)+5*(j/64)+7*sequence+i);
		if(status)dma_fence_set_error(job->release[i],status);
		dma_fence_signal(job->release[i]);
		frame_meta meta={
			.tlv=tlv(CAMERA_FRAME_META,status?40:sizeof(meta)),.gen=htole64(s->gen),
			.sequence=htole64(sequence),.sof=htole64(sof),
			.planes=htole16(status?0:1),.flags=htole16(sof?1:0),
			.bytes=htole64(status?0:slot->size),
		};
		s->reserved--;
		cq_publish(s,CAMERA_FRAME,job->id,status,sof,index,job->streams[i],&meta,status?40:sizeof(meta));
		slot->busy=false;
		if(slot->retiring)camera_release_slot(s,index);
	}
	result_meta meta={
		.tlv=tlv(CAMERA_RESULT,sizeof(meta)),.gen=htole64(s->gen),
		.id=htole64(job->id),.sequence=htole64(sequence),.sof=htole64(sof),
		.dropped=htole64(s->dropped_total),.fail_mask=htole32(fail_mask),.flags=htole32(sof?1:0),
	};
	if(job->acquire)file_unref(job->acquire);
	job->acquire=NULL;
	s->completed[cq_index(s->cq_tail)]=*job;
	memset(job,0,sizeof(*job));
	s->reserved--;
	s->njobs--;
	s->first_job=(s->first_job+1)%CAMERA_INFLIGHT;
	cq_publish(s,CAMERA_DONE,le64toh(meta.id),status,sof,CAMERA_NO_SLOT,CAMERA_NO_SLOT,&meta,sizeof(meta));
	camera_notify(s,0,0,0);
}

static void retire_late(camera_session*s,uint64_t now){
	while(s->njobs){
		camera_job*job=&s->jobs[s->first_job];
		int status=job->acquire?sync_file_status(job->acquire):1;
		if(now>=job->deadline||s->sequence>=job->frame_limit)status=-ETIMEDOUT;
		if(status<0)finish(s,status,0,0);
		else if(!job->count)finish(s,0,0,0);
		else break;
	}
}

static void frame(camera_session*s,uint64_t now){
	retire_late(s,now);
	s->sequence++;
	if(s->njobs){
		camera_job*job=&s->jobs[s->first_job];
		if(!job->acquire||sync_file_status(job->acquire)>0){
			finish(s,0,now,s->sequence);
			return;
		}
	}
	unsigned reason=s->njobs||s->sq_seen!=s->sq_head?CAMERA_BLOCKED:CAMERA_NO_REQUEST;
	s->dropped[reason-1]++;
	s->dropped_total++;
	/* Coalesce the channel notification, while keeping each count in State. */
	camera_notify(s,s->dropped_total%8==1?CAMERA_DROPPED:0,0,reason);
}

static void drain_flush(camera_session*s,uint64_t now){
	admit(s,CAMERA_SQ_ENTRIES,now);
	if(s->sq_head!=s->flush_tail)return;
	s->phase=s->flush_to_suspend?CAMERA_SUSPENDED:
		s->flushing_to_running?CAMERA_STREAMING:CAMERA_CONFIGURED;
	camera_notify(s,s->flush_to_suspend?CAMERA_SUSPEND_EVENT:CAMERA_FLUSHED,0,0);
}

static int ring_worker(void*arg){
	camera_session*s=arg;
	for(;;){
		mutex_lock_uninterruptible(&s->lock);
		bool exit=s->exit;
		if(!exit&&!observe_client(s)){
			uint64_t now=monotonic_ns();
			if(s->phase==CAMERA_FLUSHING)drain_flush(s,now);
			if(s->phase==CAMERA_STREAMING){
				retire_late(s,now);
				if(now>=s->next_sof){
					frame(s,now);
					s->next_sof=now+CAMERA_PERIOD_NS;
				}
			}
		}
		mutex_unlock(&s->lock);
		if(exit)break;
		task_msleep(2);
	}
	camera_session_put(s);
	return 0;
}

int camera_ring_run(camera_session*s){
	if(s->phase==CAMERA_STREAMING)return 0;
	if(s->phase!=CAMERA_CONFIGURED)return EINVAL;
	for(unsigned i=0;i<s->nstreams;i++){
		bool found=false;
		for(unsigned j=0;j<CAMERA_SLOTS;j++)if(s->slots[j].buffer&&
		   !s->slots[j].retiring&&s->slots[j].stream==s->streams[i].id)found=true;
		if(!found)return ENOBUFS;
	}
	if(!s->worker_started){
		task*worker=task_create_kernel("camera-ring",ring_worker,s);
		if(!worker)return ENOMEM;
		camera_session_get(s);
		int error=task_start(worker);
		if(error){task_free(worker);camera_session_put(s);return error;}
		s->worker_started=true;
	}
	s->next_sof=monotonic_ns()+CAMERA_PERIOD_NS;
	s->phase=CAMERA_STREAMING;
	camera_notify(s,0,0,0);
	return 0;
}

int camera_ring_flush(camera_session*s,bool suspend){
	if(s->phase==CAMERA_FLUSHING)return EALREADY;
	if(s->phase!=CAMERA_STREAMING&&s->phase!=CAMERA_CONFIGURED)return EINVAL;
	int error=observe_client(s);
	if(error)return error;
	s->flushing_to_running=s->phase==CAMERA_STREAMING;
	s->flush_to_suspend=suspend;
	s->flush_tail=s->sq_seen;
	s->phase=CAMERA_FLUSHING;
	while(s->njobs)finish(s,-ECANCELED,0,0);
	camera_purge_tokens(s);
	drain_flush(s,monotonic_ns());
	if(s->phase==CAMERA_FLUSHING)camera_notify(s,0,0,0);
	return 0;
}

void camera_ring_cancel(camera_session*s,int error){
	while(s->njobs)finish(s,error,0,0);
	for(unsigned i=0;i<CAMERA_CQ_ENTRIES;i++)release_fences(&s->completed[i]);
	camera_purge_tokens(s);
}

int camera_ring_kick(camera_session*s,uint32_t count){
	mutex_lock_uninterruptible(&s->lock);
	int error=s->phase==CAMERA_CLOSED?EPIPE:observe_client(s);
	if(!error){
		if(s->phase==CAMERA_STREAMING)error=admit(s,count,monotonic_ns());
		else if(s->phase==CAMERA_FLUSHING){
			uint32_t head=s->sq_head;
			drain_flush(s,monotonic_ns());
			if(head==s->sq_head)error=EAGAIN;
		}
		else error=EAGAIN;
	}
	mutex_unlock(&s->lock);
	return error;
}

static int ring_release(file*ring){
	camera_session*s=ring->private;
	ipcbus_kwatch_cancel(s->watch);
	mutex_lock_uninterruptible(&s->lock);
	camera_session_stop(s,ECANCELED,CAMERA_CLIENT_CLOSE);
	mutex_unlock(&s->lock);
	camera_session_put(s);
	return 0;
}

static int ring_write(file*ring,mm_struct*mm,uintn_t addr,size_t len,size_t*written){
	camera_session*s=ring->private;
	if(!mm||s->owner_mm!=mm)return EACCES;
	if(len!=4)return EINVAL;
	uint32_t hint;
	int error=mm_copy_from_user(mm,&hint,addr,sizeof(hint));
	if(!error)error=camera_ring_kick(s,le32toh(hint));
	if(!error)*written=4;
	return error;
}

static uint32_t ring_poll(file*ring,poll_table*table){
	camera_session*s=ring->private;
	task*caller=task_current();
	if(s->owner_mm&&(!caller||s->owner_mm!=caller->mm))return POLLERR;
	poll_wait_key(ring,&s->poll_wait,table,POLLIN|POLLOUT|POLLPRI|POLLHUP|POLLERR);
	mutex_lock_uninterruptible(&s->lock);
	if(s->phase!=CAMERA_CLOSED)observe_client(s);
	else camera_ring_ack(s);
	uint32_t mask=s->cq_tail!=s->cq_head?POLLIN:0;
	if(s->phase==CAMERA_STREAMING&&!credit(s,1)&&s->njobs<CAMERA_INFLIGHT)mask|=POLLOUT;
	if(s->phase==CAMERA_CLOSED)mask|=POLLHUP|(s->reason==CAMERA_FAULT?POLLERR:0);
	if(s->poll_seen!=s->event_seq){mask|=POLLPRI;s->poll_seen=s->event_seq;}
	mutex_unlock(&s->lock);
	return mask;
}

static int ring_map_user(file*ring,mm_struct*mm,uintn_t addr,off_t offset,
	size_t length,uint32_t prot,uint32_t map_flags){
	camera_session*s=ring->private;
	if(!mm||s->owner_mm!=mm)return EACCES;
	if(!(map_flags&VM_SHARED)||!(prot&VM_READ)||prot&~(VM_READ|VM_WRITE))return EINVAL;
	for(unsigned i=0;i<CAMERA_REGION_COUNT;i++){
		camera_region*r=&s->regions[i];
		if(offset<0||(uint64_t)offset!=r->offset||length!=round_up(r->length,PAGE_SIZE))continue;
		if((prot&VM_WRITE)&&!r->writable)return EACCES;
		uint32_t flags=VM_SHARED|VM_NOEXEC|VM_DONTFORK_LOCKED|VM_NOEXPAND|
			(map_flags&VM_FIXED);
		if(!r->writable)flags|=VM_NOWRITE;
		int error=mm_unmap_area(mm,addr,length);
		if(error&&error!=ENOENT)return error;
		return mm_map_area(mm,addr,length,prot,flags,s->backing,offset);
	}
	return EINVAL;
}

static int ring_size(file*ring,size_t*size){
	camera_session*s=ring->private;
	*size=s->ring_size;
	return 0;
}

static const file_operations ops={
	.close=ring_release,.write_user=ring_write,.poll=ring_poll,
	.map_user=ring_map_user,.get_size=ring_size,
};

file*camera_ring_create(camera_session*s,int*error){
	const size_t lengths[]={CAMERA_HDR_SIZE,sizeof(camera_client),
		CAMERA_SQ_ENTRIES*CAMERA_SQE_SIZE,CAMERA_CQ_ENTRIES*CAMERA_CQE_SIZE,
		CAMERA_PARAM_BYTES,CAMERA_CQ_ENTRIES*CAMERA_META_STRIDE};
	const size_t strides[]={0,0,CAMERA_SQE_SIZE,CAMERA_CQE_SIZE,0,CAMERA_META_STRIDE};
	for(unsigned i=0;i<CAMERA_REGION_COUNT;i++){
		s->regions[i]=(camera_region){
			.offset=s->ring_size,.length=lengths[i],.stride=strides[i],
			.writable=i==CAMERA_CLIENT||i==CAMERA_SQ||i==CAMERA_PARAM,
		};
		s->ring_size+=round_up(lengths[i],PAGE_SIZE);
	}
	s->param_copy=malloc(CAMERA_MAX_PARAM);
	if(!s->param_copy){*error=ENOMEM;return NULL;}
	*error=shmem_file_create("camera-ring",s->ring_size,FILE_READ|FILE_WRITE,&s->backing);
	if(*error)return NULL;
	shmem_allow_sealing(s->backing);
	*error=shmem_add_seals(s->backing,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW|SHMEM_SEAL_SEAL);
	if(*error)return NULL;
	void*map=NULL;
	*error=shmem_kmap(s->backing,0,s->ring_size,true,&s->map,&map);
	if(*error)return NULL;
	uint8_t*base=map;
	s->header=map;
	s->client=(void*)(base+s->regions[CAMERA_CLIENT].offset);
	s->sq=(void*)(base+s->regions[CAMERA_SQ].offset);
	s->cq=(void*)(base+s->regions[CAMERA_CQ].offset);
	s->param=base+s->regions[CAMERA_PARAM].offset;
	s->meta=base+s->regions[CAMERA_META].offset;
	*s->header=(camera_header){
		.magic=htole32(CAMERA_MAGIC),.abi=htole32(CAMERA_ABI),.hdr_size=htole32(CAMERA_HDR_SIZE),
		.sqe_size=htole32(CAMERA_SQE_SIZE),.cqe_size=htole32(CAMERA_CQE_SIZE),
		.sq_entries=htole32(CAMERA_SQ_ENTRIES),.cq_entries=htole32(CAMERA_CQ_ENTRIES),
		.gen=htole64(s->gen),.state_seq=htole64(s->state_seq),
	};
	s->fence_context=dma_fence_context_alloc(CAMERA_MAX_STREAMS);
	file*ring=file_new();
	if(!ring){*error=ENOMEM;return NULL;}
	camera_session_get(s);
	ring->ops=&ops;
	ring->private=s;
	ring->type=FILE_NORMAL;
	ring->mode=S_IRUSR|S_IWUSR;
	ring->flags=FILE_READ|FILE_WRITE;
	return ring;
}
