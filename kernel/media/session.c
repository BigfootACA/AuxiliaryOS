/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "media"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/mman.h>
#include<kernel/core/log.h>
#include<kernel/dma/fence.h>
#include<kernel/dma/sync-file.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/task/poll.h>
#include<kernel/task/wait-event.h>
#include"core-internal.h"

static void session_release(media_session*session);
static spinlock media_account_lock=spinlock_initiator;
static unsigned media_account_sessions;
static uint64_t media_account_buffers,media_account_params;
static unsigned media_session_limit=MEDIA_GLOBAL_SESSIONS_MAX;
static uint64_t media_buffer_limit=MEDIA_GLOBAL_BUFFER_BYTES_MAX;
static uint64_t media_param_limit=MEDIA_GLOBAL_PARAM_BYTES_MAX;

#ifdef CONFIG_SELFTEST
void media_test_set_limits(unsigned sessions,uint64_t buffers,uint64_t params){
	media_session_limit=sessions;
	media_buffer_limit=buffers;
	media_param_limit=params;
}

static bool media_objects_fail,media_ring_fail;

void media_test_fail_objects(bool fail){
	media_objects_fail=fail;
}

void media_test_fail_ring(bool fail){
	media_ring_fail=fail;
}
#endif

static bool media_account_session(void){
	uintn_t flags=spinlock_lock_irqsave(&media_account_lock);
	bool ok=media_account_sessions<media_session_limit;
	if(ok)media_account_sessions++;
	spinlock_unlock_irqrestore(&media_account_lock,flags);
	return ok;
}

static void media_unaccount_session(void){
	uintn_t flags=spinlock_lock_irqsave(&media_account_lock);
	if(media_account_sessions)media_account_sessions--;
	spinlock_unlock_irqrestore(&media_account_lock,flags);
}

static bool media_account_bytes(uint64_t*account,uint64_t limit,
	uint64_t size){
	uintn_t flags=spinlock_lock_irqsave(&media_account_lock);
	bool ok=*account<=limit&&size<=limit-*account;
	if(ok)*account+=size;
	spinlock_unlock_irqrestore(&media_account_lock,flags);
	return ok;
}

static void media_unaccount_bytes(uint64_t*account,uint64_t size){
	uintn_t flags=spinlock_lock_irqsave(&media_account_lock);
	*account=size<=*account?*account-size:0;
	spinlock_unlock_irqrestore(&media_account_lock,flags);
}

typedef struct media_timeline_fence{
	dma_fence base;
	spinlock lock;
}media_timeline_fence;

static const char*fence_driver(dma_fence*f){
	(void)f;
	return "aux-media";
}

static const char*fence_timeline(dma_fence*f){
	(void)f;
	return "media-job";
}

static void fence_release(dma_fence*f){
	free(container_of(f,media_timeline_fence,base));
}

static const dma_fence_ops media_fence_ops={
	.get_driver_name=fence_driver,
	.get_timeline_name=fence_timeline,
	.release=fence_release,
};

static dma_fence*media_fence_new(uint64_t context,uint64_t seq){
	media_timeline_fence*f=zalloc(sizeof(*f));
	if(!f)return NULL;
	spinlock_init(&f->lock);
	dma_fence_init(&f->base,&media_fence_ops,&f->lock,context,seq);
	return &f->base;
}

static void job_fence_signal(media_job*job,int result){
	if(!job->out_fence)return;
	if(result<0)dma_fence_set_error(job->out_fence,result);
	dma_fence_signal(job->out_fence);
	dma_fence_put(job->out_fence);
	job->out_fence=NULL;
}

static void session_get(media_session*session){
	__atomic_add_fetch(&session->refs,1,__ATOMIC_RELAXED);
}

bool media_session_get_unless_zero(media_session*session){
	unsigned refs;
	if(!session)return false;
	refs=__atomic_load_n(&session->refs,__ATOMIC_ACQUIRE);
	while(refs){
		if(__atomic_compare_exchange_n(&session->refs,&refs,refs+1,false,
			__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))return true;
	}
	return false;
}

void media_session_get(media_session*session){
	if(session)session_get(session);
}

void media_session_put(media_session*session){
	if(!session)return;
	unsigned refs=__atomic_sub_fetch(&session->refs,1,__ATOMIC_ACQ_REL);
	if(!refs)session_release(session);
}

bool media_session_closing(const media_session*session){
	return !session||__atomic_load_n(&session->closed,__ATOMIC_ACQUIRE);
}

static uint32_t ring_unseen(const media_session*session){
	return (uint32_t)(__atomic_load_n(&session->ring_cq_tail,__ATOMIC_RELAXED)-
		__atomic_load_n(&session->hdr->cq_head,__ATOMIC_ACQUIRE));
}

static unsigned session_reserved(const media_session*session){
	return ring_unseen(session)+session->queued+session->owned+
		session->pending_releases;
}

static void poll_wake(media_session*session){
	wait_queue_wake_all(&session->poll_wait);
}

static const char*session_event_name(uint32_t event){
	switch(event){
		case AUX_MEDIA_EVENT_SOURCE_CHANGE:return "SourceChange";
		case AUX_MEDIA_EVENT_EOS:return "Eos";
		case AUX_MEDIA_EVENT_ERROR:return "Error";
		case AUX_MEDIA_EVENT_SUSPENDED:return "Suspended";
		case AUX_MEDIA_EVENT_RESUMED:return "Resumed";
		case AUX_MEDIA_EVENT_SKIPPED:return "Skipped";
		case AUX_MEDIA_EVENT_FRAME_DROPPED:return "FrameDropped";
		default:return "Unknown";
	}
}

static void session_event_publish(media_session*session,uint32_t event,
	uint32_t payload,int error){
	if(!session->events)return;
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");
	ipcbus_write_string(&w,session_event_name(event));
	ipcbus_write_key(&w,"event");ipcbus_write_int(&w,event);
	ipcbus_write_key(&w,"payload");ipcbus_write_int(&w,payload);
	ipcbus_write_key(&w,"generation");
	ipcbus_write_int(&w,(int64_t)session->generation);
	if(error)ipcbus_write_key(&w,"error"),ipcbus_write_int(&w,-error);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kchannel_send(session->events,data,len);
	ipcbus_writer_fini(&w);
	if(r)log_warn("media: cannot publish session event: %s",strerror(r));
}

static void cqe_write_locked(media_session*session,uint64_t user_data,
	int32_t result,uint32_t flags,uint64_t pts,uint16_t slot,uint16_t aux16,
	uint32_t aux32){
	uint32_t tail=__atomic_load_n(&session->ring_cq_tail,__ATOMIC_RELAXED);
	if(ring_unseen(session)>=session->cq_entries){
		/* The credit rule makes this unreachable; count it loudly. */
		session->hdr->dropped_events++;
		log_error("media: ring completion queue overflow");
		return;
	}
	aux_media_cqe*cqe=session->cq+(uint64_t)(tail&
		(session->cq_entries-1))*AUX_MEDIA_CQE_SIZE;
	*cqe=(aux_media_cqe){.user_data=user_data,.result=result,.flags=flags,
		.pts_or_event=pts,.slot=slot,.aux16=aux16,.aux32=aux32};
	__atomic_store_n(&session->ring_cq_tail,tail+1,__ATOMIC_RELEASE);
	__atomic_store_n(&session->hdr->cq_tail,tail+1,__ATOMIC_RELEASE);
}

static void job_seq_done_locked(media_session*session,uint64_t seq){
	if(seq==session->completed_seq+1){
		session->completed_seq=seq;
		while(session->ndone_seqs&&
		      session->done_seqs[0]==session->completed_seq+1){
			session->completed_seq++;
			session->ndone_seqs--;
			memmove(session->done_seqs,session->done_seqs+1,
				session->ndone_seqs*sizeof(*session->done_seqs));
		}
	}else{
		unsigned at=0;
		while(at<session->ndone_seqs&&session->done_seqs[at]<seq)at++;
		if(at<session->ndone_seqs&&session->done_seqs[at]==seq)
			goto out;
		if(session->ndone_seqs==session->cap_done_seqs){
			unsigned capacity=session->cap_done_seqs?
				session->cap_done_seqs*2:64;
			uint64_t*next=realloc(session->done_seqs,
				capacity*sizeof(*next));
			if(!next){
				session->hdr->dropped_events++;
				log_error("media: no memory for the completion timeline");
				goto out;
			}
			session->done_seqs=next;
			session->cap_done_seqs=capacity;
		}
		memmove(&session->done_seqs[at+1],&session->done_seqs[at],
			(session->ndone_seqs-at)*sizeof(*session->done_seqs));
		session->done_seqs[at]=seq;
		session->ndone_seqs++;
	}
out:
	__atomic_store_n(&session->hdr->completed_seq,session->completed_seq,
		__ATOMIC_RELEASE);
}

static media_job*job_new(media_session*session,const aux_media_sqe*sqe){
	media_job*job=zalloc(sizeof(*job));
	if(!job)return NULL;
	job->session=session;
	job->sqe=*sqe;
	if(sqe->param_size){
		if(!media_account_bytes(&media_account_params,
			media_param_limit,sqe->param_size)){
			free(job);
			return NULL;
		}
		job->param_accounted=true;
		job->param=malloc(sqe->param_size);
		if(!job->param){
			media_unaccount_bytes(&media_account_params,
				sqe->param_size);
			free(job);
			return NULL;
		}
		memcpy(job->param,(uint8_t*)session->param+sqe->param_offset,
			sqe->param_size);
		job->param_len=sqe->param_size;
	}
	uint64_t seq=session->accepted_seq+1;
	dma_fence*fence=media_fence_new(session->fence_context,seq);
	if(!fence){
		if(job->param_accounted)media_unaccount_bytes(
			&media_account_params,job->param_len);
		free(job->param);
		free(job);
		return NULL;
	}
	job->seq=++session->accepted_seq;
	job->out_fence=fence;
	unsigned slot=seq%AUX_MEDIA_FENCE_SLOTS;
	if(session->timeline[slot])dma_fence_put(session->timeline[slot]);
	session->timeline[slot]=dma_fence_get(fence);
	__atomic_add_fetch(&session->active_jobs,1,__ATOMIC_RELEASE);
	session_get(session);
	return job;
}

static void job_queue_locked(media_session*session,media_job*job){
	job->next=NULL;
	if(session->queue_tail)session->queue_tail->next=job;
	else session->queue_head=job;
	session->queue_tail=job;
	session->queued++;
}

static void job_fail_locked(media_session*session,const aux_media_sqe*sqe,
	int error){
	++session->accepted_seq;
	cqe_write_locked(session,sqe->user_data,-error,0,sqe->pts,
		AUX_MEDIA_SLOT_NONE,0,0);
	job_seq_done_locked(session,session->accepted_seq);
}

static void job_reject_locked(media_session*session,media_job*job,int error){
	cqe_write_locked(session,job->sqe.user_data,-error,0,job->sqe.pts,
		AUX_MEDIA_SLOT_NONE,0,0);
	job_seq_done_locked(session,job->seq);
	unsigned active=__atomic_load_n(&session->active_jobs,__ATOMIC_ACQUIRE);
	if(active)__atomic_sub_fetch(&session->active_jobs,1,__ATOMIC_ACQ_REL);
	free(job->param);
	if(job->param_accounted)
		media_unaccount_bytes(&media_account_params,job->param_len);
	job_fence_signal(job,error);
	free(job);
	media_session_put(session);
}

static bool slot_index_valid(const media_session*session,uint16_t index){
	if(index>=AUX_MEDIA_SLOT_MAX)return false;
	const media_slot*slot=&session->slots[index];
	return slot->registered&&!slot->pending;
}

static bool slot_role_valid(const media_session*session,uint8_t opcode,
	uint16_t index,unsigned position){
	if(index==AUX_MEDIA_SLOT_NONE)return position!=0||
		opcode==AUX_MEDIA_OP_NOP||opcode==AUX_MEDIA_OP_DRAIN||
		opcode==AUX_MEDIA_OP_SET_PARAMS;
	media_slot_role role=session->slots[index].role;
	switch(opcode){
		case AUX_MEDIA_OP_DECODE:
			return position==0?role==MEDIA_SLOT_BITSTREAM:
				role==MEDIA_SLOT_FRAME||role==MEDIA_SLOT_REFERENCE;
		case AUX_MEDIA_OP_ENCODE:
			return position==0?role==MEDIA_SLOT_FRAME:
				position==1&&role==MEDIA_SLOT_BITSTREAM;
		case AUX_MEDIA_OP_GIVE_FRAME:
			return position==0&&role==MEDIA_SLOT_FRAME;
		case AUX_MEDIA_OP_GIVE_BITSTREAM:
			return position==0&&role==MEDIA_SLOT_BITSTREAM;
		case AUX_MEDIA_OP_CAPTURE:
			return role==MEDIA_SLOT_FRAME||role==MEDIA_SLOT_STATS||
				role==MEDIA_SLOT_METADATA;
		default:return false;
	}
}

static void job_accept_locked(media_session*session,
	const aux_media_sqe*sqe){
	int error=0;
	if(sqe->opcode>AUX_MEDIA_OP_SET_PARAMS)error=EINVAL;
	if(!error&&sqe->nr_slots>AUX_MEDIA_SQE_MAX_SLOTS)error=EINVAL;
	if(!error&&sqe->param_size){
		if(sqe->param_size>AUX_MEDIA_PARAM_MAX)error=E2BIG;
		else if((uint64_t)sqe->param_offset+sqe->param_size>
			session->param_size)error=EINVAL;
	}
	for(unsigned i=0;!error&&i<sqe->nr_slots;i++)
		if(sqe->slots[i]!=AUX_MEDIA_SLOT_NONE&&
		   !slot_index_valid(session,sqe->slots[i]))error=EINVAL;
	for(unsigned i=0;!error&&i<sqe->nr_slots;i++)
		if(!slot_role_valid(session,sqe->opcode,sqe->slots[i],i))error=EINVAL;
	for(unsigned i=0;!error&&i<sqe->nr_slots;i++)
		for(unsigned j=i+1;j<sqe->nr_slots;j++)
			if(sqe->slots[i]!=AUX_MEDIA_SLOT_NONE&&
			   sqe->slots[i]==sqe->slots[j])error=EINVAL;
	if(!error&&sqe->generation!=(uint32_t)session->generation)error=ESTALE;
	if(!error&&sqe->opcode!=AUX_MEDIA_OP_NOP&&
	   session->state!=MEDIA_SESSION_RUNNING&&
	   session->state!=MEDIA_SESSION_DRAINING)error=EINVAL;
	if(error){
		job_fail_locked(session,sqe,error);
		return;
	}
	if(sqe->opcode==AUX_MEDIA_OP_NOP){
		++session->accepted_seq;
		cqe_write_locked(session,sqe->user_data,0,0,sqe->pts,
			AUX_MEDIA_SLOT_NONE,0,0);
		job_seq_done_locked(session,session->accepted_seq);
		return;
	}
	media_job*job=job_new(session,sqe);
	if(!job){
		job_fail_locked(session,sqe,ENOMEM);
		return;
	}
	if(sqe->flags&AUX_SQE_OUT_FENCE){
		file*out=sync_file_create(job->out_fence);
		int fd=out?fd_install(out,0,FD_CLOEXEC):-ENOMEM;
		if(fd<0){
			if(out)file_unref(out);
			job_reject_locked(session,job,fd?:ENOMEM);
			return;
		}
		job->out_fd=fd;
		if((uint64_t)AUX_MEDIA_FENCE_OFFSET(job->seq)+sizeof(fd)<=
		   session->meta_size)
			memcpy((uint8_t*)session->meta+AUX_MEDIA_FENCE_OFFSET(
				job->seq),&fd,sizeof(fd));
	}
	for(unsigned i=0;i<sqe->nr_slots;i++){
		uint16_t index=sqe->slots[i];
		if(index!=AUX_MEDIA_SLOT_NONE)session->slots[index].inflight++;
	}
	job_queue_locked(session,job);
	wait_queue_wake_all(&session->queue_wait);
}

static int sqe_wait_fence(media_session*session,const aux_media_sqe*sqe){
	const uint8_t known=AUX_SQE_IN_FENCE|AUX_SQE_OUT_FENCE|
		AUX_SQE_LINK_PRESENT|AUX_SQE_CONTINUE|AUX_SQE_EOS|
		AUX_SQE_KEYFRAME|AUX_SQE_DISCARD;
	if(sqe->flags&~known)return EINVAL;
	if(!(sqe->flags&AUX_SQE_IN_FENCE))return 0;
	if(sqe->in_fence_fd<0)return EINVAL;
	file*fence=fd_get(sqe->in_fence_fd);
	if(!fence)return EBADF;
	if(!sync_file_is_file(fence)){
		file_unref(fence);
		return EINVAL;
	}
	int r=sync_file_wait(fence,session->in_fence_timeout_ms);
	file_unref(fence);
	return r<0?-r:r;
}

static int ring_doorbell(media_session*session,mm_struct*mm,uintn_t buff,
	size_t to_write,size_t*writes){
	uint32_t count;
	if(to_write!=sizeof(count))return EINVAL;
	if(mm_copy_from_user(mm,&count,buff,sizeof(count)))return EFAULT;
	mutex_lock_uninterruptible(&session->lock);
	if(session->closed||session->state==MEDIA_SESSION_FAILED){
		mutex_unlock(&session->lock);
		return EPIPE;
	}
	uint32_t tail=__atomic_load_n(&session->hdr->sq_tail,__ATOMIC_ACQUIRE);
	uint32_t head=session->ring_sq_head;
	uint32_t entries=session->sq_entries;
	if((uint32_t)(tail-head)>entries-1){
		mutex_unlock(&session->lock);
		return EPROTO;
	}
	unsigned processed=0;
	int result=0;
	while(processed<count&&head!=tail){
		aux_media_sqe sqe;
		memcpy(&sqe,(const uint8_t*)session->sq+(uint64_t)(head&
			(entries-1))*AUX_MEDIA_SQE_SIZE,sizeof(sqe));
		unsigned extra=sqe.opcode==AUX_MEDIA_OP_CAPTURE&&sqe.nr_slots?
			sqe.nr_slots-1:0;
		if(session_reserved(session)+AUX_MEDIA_RING_RESERVED_EVENTS+1+
		   extra>session->cq_entries){result=EBUSY;break;}
		head++;
		session->ring_sq_head=head;
		__atomic_store_n(&session->hdr->sq_head,head,__ATOMIC_RELEASE);
		mutex_unlock(&session->lock);
		int fence_error=sqe_wait_fence(session,&sqe);
		mutex_lock_uninterruptible(&session->lock);
		if(session->closed)break;
		if(fence_error)job_fail_locked(session,&sqe,fence_error);
		else job_accept_locked(session,&sqe);
		processed++;
	}
	mutex_unlock(&session->lock);
	if(processed)poll_wake(session);
	if(!processed)return result?:0;
	*writes=to_write;
	return 0;
}

static int ring_close(file*fo){
	media_session*session=fo->private;
	fo->private=NULL;
	media_session_close(session);
	media_session_put(session);
	return 0;
}

static uint32_t ring_poll(file*fo,poll_table*table){
	media_session*session=fo->private;
	if(!session)return POLLERR;
	poll_wait_key(fo,&session->poll_wait,table,POLLIN);
	uint32_t mask=ring_unseen(session)?POLLIN:0;
	if(__atomic_load_n(&session->closed,__ATOMIC_ACQUIRE))mask|=POLLERR;
	return mask;
}

static int ring_write_user(file*fo,mm_struct*mm,uintn_t buff,
	size_t to_write,size_t*writes){
	media_session*session=fo->private;
	if(!session)return EPIPE;
	if(session->owner_mm&&mm!=session->owner_mm)return EPERM;
	return ring_doorbell(session,mm,buff,to_write,writes);
}

static int ring_map_common(file*fo,uintptr_t*addr,off_t off,size_t len,
	file_flag flag,struct page**held){
	media_session*session=fo->private;
	if(!session||off<0||(uint64_t)off>=session->ring_size||
	   len>session->ring_size-(uint64_t)off)return EINVAL;
	if(held)return file_map_ref(session->backing,addr,off,len,flag,held);
	return file_map(session->backing,addr,off,len,flag);
}

static int ring_map(file*fo,uintptr_t*addr,off_t off,size_t len,
	file_flag flag){
	return ring_map_common(fo,addr,off,len,flag,NULL);
}

static int ring_map_ref(file*fo,uintptr_t*addr,off_t off,size_t len,
	file_flag flag,struct page**held){
	if(!held)return EINVAL;
	*held=NULL;
	return ring_map_common(fo,addr,off,len,flag,held);
}

static int ring_map_user(file*fo,mm_struct*mm,uintn_t address,off_t offset,
	size_t length,uint32_t prot,uint32_t flags){
	media_session*session=fo->private;
	if(!session)return EBADF;
	if(session->owner_mm&&mm!=session->owner_mm)return EPERM;
	if(!(flags&VM_SHARED)||!length)return EINVAL;
	if(offset<0||(uint64_t)offset>=session->ring_size||
	   length>session->ring_size-(uint64_t)offset)return EINVAL;
	if((prot&VM_WRITE)&&!has_bit(fo->flags,FILE_WRITE))return EACCES;
	size_t page_len=round_up(length,PAGE_SIZE);
	int r=mm_unmap_area(mm,address,page_len);
	if(r&&r!=ENOENT)return r;
	return mm_map_area(mm,address,length,prot,VM_SHARED|(flags&VM_FIXED),
		session->backing,offset);
}

static int ring_get_size(file*fo,size_t*size){
	media_session*session=fo->private;
	if(!session||!size)return EINVAL;
	*size=(size_t)session->ring_size;
	return 0;
}

static file*ring_mapped_from(file*fo){
	media_session*session=fo->private;
	return session?session->backing:NULL;
}

static const file_operations media_ring_ops={
	.close=ring_close,
	.poll=ring_poll,
	.write_user=ring_write_user,
	.map=ring_map,
	.map_ref=ring_map_ref,
	.map_user=ring_map_user,
	.get_size=ring_get_size,
	.mapped_from=ring_mapped_from,
};

static int media_worker(void*arg){
	media_session*session=arg;
	for(;;){
		mutex_lock_uninterruptible(&session->lock);
		while(!session->queue_head&&!session->worker_exit){
			mutex_unlock(&session->lock);
			wait_event(&session->queue_wait,
				session->queue_head||session->worker_exit);
			mutex_lock_uninterruptible(&session->lock);
		}
		if(!session->queue_head&&session->worker_exit){
			mutex_unlock(&session->lock);
			break;
		}
		media_job*job=session->queue_head;
		session->queue_head=job->next;
		if(!session->queue_head)session->queue_tail=NULL;
		session->queued--,session->owned++;
		job->owned=true;
		mutex_unlock(&session->lock);
		int error=0;
		const media_device_ops*ops=session->device->desc.ops;
		if(job->sqe.opcode==AUX_MEDIA_OP_DRAIN&&ops&&ops->drain){
			error=ops->drain(session,job);
			if(error)media_job_complete(job,-error,0,job->sqe.pts,
				AUX_MEDIA_SLOT_NONE,0,0);
		}else if(job->sqe.opcode==AUX_MEDIA_OP_DRAIN){
			/* Earlier work done, the session closing, or failed. */
			for(;;){
				mutex_lock_uninterruptible(&session->lock);
				bool ready=session->active_jobs<=1||session->worker_exit||
					session->state==MEDIA_SESSION_FAILED;
				mutex_unlock(&session->lock);
				if(ready)break;
				wait_event(&session->queue_wait,
					__atomic_load_n(&session->active_jobs,
						__ATOMIC_ACQUIRE)<=1||
					__atomic_load_n(&session->worker_exit,
						__ATOMIC_ACQUIRE)||
					__atomic_load_n(&session->state,
						__ATOMIC_ACQUIRE)==MEDIA_SESSION_FAILED);
			}
			mutex_lock_uninterruptible(&session->lock);
			bool closed=session->worker_exit;
			bool failed=session->state==MEDIA_SESSION_FAILED;
			mutex_unlock(&session->lock);
			if(closed||failed)
				media_job_complete(job,-ECANCELED,0,
					job->sqe.pts,AUX_MEDIA_SLOT_NONE,0,0);
			else
				media_job_complete(job,0,AUX_CQE_EOS,job->sqe.pts,
					AUX_MEDIA_SLOT_NONE,0,0);
		}else{
			error=ops&&ops->submit?ops->submit(session,job):ENOSYS;
			if(error)media_job_complete(job,-error,0,job->sqe.pts,
				AUX_MEDIA_SLOT_NONE,0,0);
		}
	}
	media_session_put(session);
	return 0;
}

void media_job_complete(media_job*job,int result,uint32_t flags,
	uint64_t pts,uint16_t slot,uint16_t aux16,uint32_t aux32){
	if(!job)return;
	media_session*session=job->session;
	for(unsigned i=0;i<job->nmaps;i++){
		if(job->maps[i].map)shmem_kunmap(job->maps[i].map);
		media_session_put(session);
	}
	job->nmaps=0;
	free(job->param),job->param=NULL;
	if(job->param_accounted){
		media_unaccount_bytes(&media_account_params,job->param_len);
		job->param_accounted=false;
	}
	mutex_lock_uninterruptible(&session->lock);
	cqe_write_locked(session,job->sqe.user_data,
		result<0?result:-result,flags,pts,slot,aux16,
		job->out_fd?(uint32_t)job->out_fd:aux32);
	job_seq_done_locked(session,job->seq);
	if(job->owned)session->owned--;
	unsigned active=__atomic_load_n(&session->active_jobs,__ATOMIC_ACQUIRE);
	if(active)__atomic_sub_fetch(&session->active_jobs,1,__ATOMIC_ACQ_REL);
	for(unsigned i=0;i<job->sqe.nr_slots;i++){
		uint16_t index=job->sqe.slots[i];
		if(index==AUX_MEDIA_SLOT_NONE)continue;
		media_slot*mslot=&session->slots[index];
		if(mslot->inflight)mslot->inflight--;
		if(mslot->pending&&!mslot->inflight){
				if(mslot->accounted)
					media_unaccount_bytes(&media_account_buffers,
						mslot->size);
			file_unref(mslot->file);
			*mslot=(media_slot){0};
			session->pending_releases--;
			cqe_write_locked(session,0,0,AUX_CQE_SLOT_RELEASED,0,
				index,0,0);
		}
	}
	mutex_unlock(&session->lock);
	job_fence_signal(job,result);
	wait_queue_wake_all(&session->queue_wait);
	poll_wake(session);
	free(job);
	media_session_put(session);
}

void media_job_cqe(media_job*job,int result,uint32_t flags,uint64_t pts,
	uint16_t slot,uint16_t aux16,uint32_t aux32){
	if(!job)return;
	media_session*session=job->session;
	mutex_lock_uninterruptible(&session->lock);
	if(!session->closed)
		cqe_write_locked(session,job->sqe.user_data,result,flags,pts,slot,
			aux16,aux32);
	mutex_unlock(&session->lock);
	poll_wake(session);
}

int media_job_slot_map(media_job*job,uint16_t slot,bool writable,
	void**addr){
	if(!job||!addr||job->nmaps>=ARRAY_SIZE(job->maps))return EINVAL;
	bool used=false;
	for(unsigned i=0;i<job->sqe.nr_slots;i++)
		if(job->sqe.slots[i]==slot)used=true;
	if(!used)return EINVAL;
	media_session*session=job->session;
	mutex_lock_uninterruptible(&session->lock);
	media_slot*mslot=slot<AUX_MEDIA_SLOT_MAX?&session->slots[slot]:NULL;
	if(!mslot||!mslot->registered||!mslot->file){
		mutex_unlock(&session->lock);
		return EINVAL;
	}
	if(writable&&!has_bit(mslot->file->flags,FILE_WRITE)){
		mutex_unlock(&session->lock);
		return EACCES;
	}
	shmem_kmapping*map=NULL;
	int r=shmem_kmap(mslot->file,0,(size_t)mslot->size,writable,&map,addr);
	if(!r){
		job->maps[job->nmaps++].map=map;
		session_get(session);
	}
	mutex_unlock(&session->lock);
	return r;
}

int media_job_slot_size(media_job*job,uint16_t slot,uint64_t*size){
	if(!job||!size||!job->session)return EINVAL;
	media_session*session=job->session;
	bool used=false;
	for(unsigned i=0;i<job->sqe.nr_slots;i++)
		if(job->sqe.slots[i]==slot)used=true;
	if(!used||slot>=AUX_MEDIA_SLOT_MAX)return EINVAL;
	mutex_lock_uninterruptible(&session->lock);
	media_slot*mslot=&session->slots[slot];
	int r=mslot->registered&&mslot->file?0:EINVAL;
	if(!r)*size=mslot->size;
	mutex_unlock(&session->lock);
	return r;
}

media_session*media_job_session(media_job*job){return job?job->session:NULL;}
const aux_media_sqe*media_job_sqe(media_job*job){return job?&job->sqe:NULL;}
const void*media_job_param(media_job*job,size_t*size){
	if(size)*size=job?job->param_len:0;
	return job?job->param:NULL;
}

static int writer_bytes(ipcbus_writer*w,const void**data,size_t*len,
	void*buffer,size_t cap){
	int r=w->error?:ipcbus_writer_finish(w,data,len);
	if(!r&&*len<=cap){
		memcpy(buffer,*data,*len);
		*data=buffer;
	}
	ipcbus_writer_fini(w);
	return r;
}

static int format_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	media_session*session=priv;
	(void)read;
	mutex_lock_uninterruptible(&session->lock);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"generation");
	ipcbus_write_int(w,(int64_t)session->generation);
	ipcbus_write_key(w,"width");ipcbus_write_int(w,session->format.width);
	ipcbus_write_key(w,"height");ipcbus_write_int(w,session->format.height);
	ipcbus_write_key(w,"min_buffers");
	ipcbus_write_int(w,session->format.raw_min_buffers);
	if(session->format.coded_format){
		ipcbus_write_key(w,"coded_format");
		ipcbus_write_string(w,session->format.coded_format);
	}
	if(session->format.raw_fourcc){
		ipcbus_write_key(w,"raw_fourcc");
		ipcbus_write_string(w,session->format.raw_fourcc);
	}
	ipcbus_write_map_end(w);
	int r=w->error;
	mutex_unlock(&session->lock);
	return r;
}

static const char*session_state_name(const media_session*session){
	switch(session->state){
		case MEDIA_SESSION_CREATED:return "created";
		case MEDIA_SESSION_RUNNING:return "running";
		case MEDIA_SESSION_RECONFIG:return "reconfig";
		case MEDIA_SESSION_DRAINING:return "draining";
		case MEDIA_SESSION_STOPPED:return "stopped";
		case MEDIA_SESSION_FAILED:return "failed";
		case MEDIA_SESSION_SUSPENDED:return "suspended";
		default:return "closed";
	}
}

static int state_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	media_session*session=priv;
	(void)read;
	mutex_lock_uninterruptible(&session->lock);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"state");
	ipcbus_write_string(w,session_state_name(session));
	ipcbus_write_key(w,"generation");
	ipcbus_write_int(w,(int64_t)session->generation);
	ipcbus_write_key(w,"inflight");ipcbus_write_int(w,session->owned);
	ipcbus_write_key(w,"queued");ipcbus_write_int(w,session->queued);
	ipcbus_write_key(w,"error");ipcbus_write_int(w,session->error);
	ipcbus_write_key(w,"completed_seq");
	ipcbus_write_int(w,(int64_t)session->completed_seq);
	ipcbus_write_map_end(w);
	int r=w->error;
	mutex_unlock(&session->lock);
	return r;
}

static int config_review(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,
	void*priv){
	media_session*session=priv;
	(void)prop;
	if(sender&&sender->bus&&sender->pid!=session->owner_pid&&
	   sender->tgid!=session->owner_tgid)
		return -EPERM;
	mutex_lock_uninterruptible(&session->lock);
	int r=session->closed||(session->state!=MEDIA_SESSION_CREATED&&
		session->state!=MEDIA_SESSION_RECONFIG&&
		session->state!=MEDIA_SESSION_STOPPED&&
		session->state!=MEDIA_SESSION_FAILED)?EINVAL:0;
	if(!r&&(!value.at||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP))r=EINVAL;
	if(!r){
		void*copy=malloc(ipcbus_view_size(value));
		if(!copy)r=ENOMEM;
		else{
			memcpy(copy,value.at,ipcbus_view_size(value));
			free(session->config);
			session->config=copy;
			session->config_len=ipcbus_view_size(value);
		}
	}
	mutex_unlock(&session->lock);
	return r?-r:0;
}

static bool caller_owns(ipcbus_kcall*call,media_session*session){
	uint64_t bus=ipcbus_kcall_bus(call);
	if(!bus||!session->owner_bus)return !bus&&!session->owner_bus;
	if(bus!=session->owner_bus)return false;
	pid_t pid=0,tgid=0,sid=0;
	ipcbus_kcall_sender(call,&pid,&tgid,&sid);
	return !session->owner_pid||pid==session->owner_pid||
		tgid==session->owner_tgid;
}

static int configure_call(ipcbus_kcall*call,void*priv){
	media_session*session=priv;
	if(!caller_owns(call,session))return -EACCES;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)
		return -EINVAL;
	int64_t generation=0;
	ipcbus_view gen=ipcbus_view_get(request,"generation");
	if(!gen.at||!ipcbus_view_int(gen,&generation))return -EINVAL;
	mutex_lock_uninterruptible(&session->lock);
	int r=session->closed||(uint32_t)generation!=(uint32_t)session->generation?
		EINVAL:session->state==MEDIA_SESSION_CLOSED?EINVAL:0;
	if(!r){
		const media_device_ops*ops=session->device->desc.ops;
		media_format format={0};
		ipcbus_view config=ipcbus_view_root(session->config,
			session->config_len,NULL);
		r=!ops||!ops->configure?ENOSYS:ops->configure(session,config,
			&format);
		if(!r){
			session->format=format;
			session->state=MEDIA_SESSION_RUNNING;
			session->error=0;
			__atomic_and_fetch(&session->hdr->flags,
				~(AUX_RING_FAILED|AUX_RING_RECONFIG),__ATOMIC_RELEASE);
			__atomic_store_n(&session->hdr->generation,
				session->generation,__ATOMIC_RELEASE);
		}
	}
	mutex_unlock(&session->lock);
	if(r)return -r;
	ipcbus_writer w;
	const void*data;
	size_t len;
	uint8_t buffer[256];
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,generation);
	ipcbus_write_map_end(&w);
	r=writer_bytes(&w,&data,&len,buffer,sizeof(buffer));
	return r?r:ipcbus_kcall_reply(call,data,len);
}

static bool role_for_index(const char*name,uint16_t index,
	media_slot_role*role){
	static const struct{const char*name;media_slot_role role;}roles[]={
		{"bitstream",MEDIA_SLOT_BITSTREAM},
		{"frame",MEDIA_SLOT_FRAME},
		{"reference",MEDIA_SLOT_REFERENCE},
		{"stats",MEDIA_SLOT_STATS},
		{"metadata",MEDIA_SLOT_METADATA},
	};
	for(size_t i=0;i<ARRAY_SIZE(roles);i++)
		if(!strcmp(name,roles[i].name)){
			*role=roles[i].role;
			return (*role==MEDIA_SLOT_BITSTREAM)?
				index<AUX_MEDIA_BITSTREAM_SLOTS:
				index>=AUX_MEDIA_BITSTREAM_SLOTS;
		}
	return false;
}

typedef struct slot_request{
	uint16_t index;
	media_slot_role role;
	file*file;
	uint64_t size;
	uint32_t width,height,stride;
}slot_request;

static int register_call(ipcbus_kcall*call,void*priv){
	media_session*session=priv;
	if(!caller_owns(call,session))return -EACCES;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view slots=ipcbus_view_get(request,"slots");
	if(!slots.at||ipcbus_view_type(slots)!=IPCBUS_TYPE_ARRAY)
		return -EINVAL;
	size_t count=ipcbus_view_count(slots);
	if(!count||count>AUX_MEDIA_SLOT_MAX)return -EINVAL;
	slot_request*parsed=zalloc(count*sizeof(*parsed));
	if(!parsed)return -ENOMEM;
	int r=0;
	mutex_lock_uninterruptible(&session->lock);
	if(session->closed)r=EPIPE;
	for(size_t i=0;!r&&i<count;i++){
		ipcbus_view entry=ipcbus_view_at(slots,(uint32_t)i);
		ipcbus_view role,index,fd,size;
		int64_t index_value,size_value;
		if(!entry.at||ipcbus_view_type(entry)!=IPCBUS_TYPE_MAP){r=EINVAL;break;}
		role=ipcbus_view_get(entry,"role");
		index=ipcbus_view_get(entry,"index");
		fd=ipcbus_view_get(entry,"fd");
		size=ipcbus_view_get(entry,"size");
		if(!role.at||!ipcbus_view_string(role,NULL)||
		   !index.at||!ipcbus_view_int(index,&index_value)||index_value<0||
		   index_value>=AUX_MEDIA_SLOT_MAX||
		   !fd.at||ipcbus_view_type(fd)!=IPCBUS_TYPE_FD||
		   !size.at||!ipcbus_view_int(size,&size_value)||size_value<=0){
			r=EINVAL;break;
		}
		parsed[i].index=(uint16_t)index_value;
		parsed[i].size=(uint64_t)size_value;
		if(!role_for_index(ipcbus_view_string(role,NULL),parsed[i].index,
			&parsed[i].role)){r=EINVAL;break;}
		size_t object=0;
		parsed[i].file=ipcbus_kcall_file(call,fd);
		if(!parsed[i].file||!shmem_file_is(parsed[i].file)||
		   file_get_size(parsed[i].file,&object)||object<parsed[i].size){
			r=EINVAL;break;
		}
		for(size_t j=0;j<i;j++)
			if(parsed[j].index==parsed[i].index){r=EEXIST;break;}
		if(r)break;
		ipcbus_view layout=ipcbus_view_get(entry,"layout");
		if(layout.at){
			ipcbus_view w=ipcbus_view_get(layout,"width");
			ipcbus_view h=ipcbus_view_get(layout,"height");
			ipcbus_view s=ipcbus_view_get(layout,"stride");
			int64_t width,height,stride;
			if(ipcbus_view_type(layout)!=IPCBUS_TYPE_MAP||!w.at||
			   !ipcbus_view_int(w,&width)||width<=0||width>UINT32_MAX||
			   !h.at||!ipcbus_view_int(h,&height)||height<=0||
			   height>UINT32_MAX||!s.at||!ipcbus_view_int(s,&stride)||
			   stride<=0||stride>UINT32_MAX){
				r=EINVAL;break;
			}
			parsed[i].width=(uint32_t)width;
			parsed[i].height=(uint32_t)height;
			parsed[i].stride=(uint32_t)stride;
			if((uint64_t)parsed[i].height*parsed[i].stride>
			   parsed[i].size){r=EINVAL;break;}
		}
		if(session->slots[parsed[i].index].registered)r=EEXIST;
	}
	if(r)goto out;
	uint64_t total=0;
	for(size_t i=0;i<count;i++){
		if(parsed[i].size>UINT64_MAX-total){r=E2BIG;break;}
		total+=parsed[i].size;
	}
	if(!r&&!media_account_bytes(&media_account_buffers,
		media_buffer_limit,total))r=ENOSPC;
	if(r)goto out;
	for(size_t i=0;i<count;i++){
		media_slot*slot=&session->slots[parsed[i].index];
		*slot=(media_slot){.file=parsed[i].file,.size=parsed[i].size,
			.role=parsed[i].role,.width=parsed[i].width,
			.height=parsed[i].height,.stride=parsed[i].stride,
			.registered=true,.accounted=true};
	}
out:
	if(r)for(size_t i=0;i<count;i++)file_unref(parsed[i].file);
	mutex_unlock(&session->lock);
	free(parsed);
	if(r)return -r;
	ipcbus_writer w;
	const void*data;
	size_t len;
	uint8_t buffer[64];
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"registered");ipcbus_write_int(&w,(int64_t)count);
	ipcbus_write_map_end(&w);
	r=writer_bytes(&w,&data,&len,buffer,sizeof(buffer));
	return r?r:ipcbus_kcall_reply(call,data,len);
}

static int unregister_call(ipcbus_kcall*call,void*priv){
	media_session*session=priv;
	if(!caller_owns(call,session))return -EACCES;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view indices=ipcbus_view_get(request,"indices");
	if(!indices.at||ipcbus_view_type(indices)!=IPCBUS_TYPE_ARRAY)
		return -EINVAL;
	size_t count=ipcbus_view_count(indices);
	if(count>AUX_MEDIA_SLOT_MAX)return -EINVAL;
	ipcbus_writer w;
	const void*data;
	size_t len;
	uint8_t buffer[2048];
	uint16_t applied[AUX_MEDIA_SLOT_MAX];
	uint16_t selected[AUX_MEDIA_SLOT_MAX];
	size_t napplied=0;
	size_t nselected=0;
	int r=0;
	mutex_lock_uninterruptible(&session->lock);
	if(session->closed)r=EPIPE;
	for(size_t i=0;!r&&i<count;i++){
		ipcbus_view entry=ipcbus_view_at(indices,(uint32_t)i);
		int64_t value;
		if(!ipcbus_view_int(entry,&value)||value<0||
		   value>=AUX_MEDIA_SLOT_MAX||
		   !session->slots[value].registered){r=EINVAL;break;}
		for(size_t j=0;j<nselected;j++)
			if(selected[j]==value){r=EEXIST;break;}
		if(r)break;
		selected[nselected++]=(uint16_t)value;
		media_slot*slot=&session->slots[value];
		if(slot->pending){r=EALREADY;break;}
		if(slot->inflight){
			if(session_reserved(session)+AUX_MEDIA_RING_RESERVED_EVENTS>
			   session->cq_entries){r=EBUSY;break;}
			slot->pending=true;
			session->pending_releases++;
			applied[napplied++]=(uint16_t)value;
		}
	}
	if(r)for(size_t i=0;i<napplied;i++){
		session->slots[applied[i]].pending=false;
		session->pending_releases--;
	}
	if(!r){
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"pending");
		ipcbus_write_array_begin(&w);
		for(size_t i=0;i<count;i++){
			uint16_t value=selected[i];
			media_slot*slot=&session->slots[value];
			if(!slot->pending){
					if(slot->accounted)
						media_unaccount_bytes(&media_account_buffers,
							slot->size);
				file_unref(slot->file);
				*slot=(media_slot){0};
			}else ipcbus_write_int(&w,value);
		}
		ipcbus_write_array_end(&w);
		ipcbus_write_map_end(&w);
		r=w.error;
	}
	mutex_unlock(&session->lock);
	if(r)return -r;
	r=writer_bytes(&w,&data,&len,buffer,sizeof(buffer));
	return r?r:ipcbus_kcall_reply(call,data,len);
}

static int flush_call(ipcbus_kcall*call,void*priv){
	media_session*session=priv;
	if(!caller_owns(call,session))return -EACCES;
	mutex_lock_uninterruptible(&session->lock);
	int r=session->closed?EPIPE:0;
	media_job*queue=session->queue_head;
	session->queue_head=session->queue_tail=NULL;
	session->queued=0;
	if(!r)__atomic_add_fetch(&session->flushing,1,__ATOMIC_ACQ_REL);
	mutex_unlock(&session->lock);
	while(queue){
		media_job*next=queue->next;
		media_job_complete(queue,-ECANCELED,0,queue->sqe.pts,
			AUX_MEDIA_SLOT_NONE,0,0);
		queue=next;
	}
	if(r)return -r;
	const media_device_ops*ops=session->device->desc.ops;
	if(ops&&ops->flush)ops->flush(session);
	__atomic_sub_fetch(&session->flushing,1,__ATOMIC_ACQ_REL);
	wait_queue_wake_all(&session->queue_wait);
	ipcbus_writer w;
	const void*data;
	size_t len;
	uint8_t buffer[32];
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	r=writer_bytes(&w,&data,&len,buffer,sizeof(buffer));
	return r?r:ipcbus_kcall_reply(call,data,len);
}

static void session_put_work(work_struct*work){
	media_session_put(container_of(work,media_session,put_work));
}

/* For a handler of the session's own method: a release there would wait for that handler, so the last goes to a worker. */
static void session_put_from_method(media_session*session){
	unsigned refs=__atomic_load_n(&session->refs,__ATOMIC_RELAXED);
	while(refs>1)
		if(__atomic_compare_exchange_n(&session->refs,&refs,refs-1,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))return;
	(void)queue_work(media_release_wq,&session->put_work);
}

static int close_call(ipcbus_kcall*call,void*priv){
	media_session*session=priv;
	if(!caller_owns(call,session))return -EACCES;
	media_device*device=session->device;
	mutex_lock_uninterruptible(&device->lock);
	device->closing++;
	mutex_unlock(&device->lock);
	/* None left: it is closed, and its release waits for this call. */
	if(media_session_get_unless_zero(session)){
		media_session_close(session);
		session_put_from_method(session);
	}
	mutex_lock_uninterruptible(&device->lock);
	device->closing--;
	wait_queue_wake_all(&device->sessions_wait);
	mutex_unlock(&device->lock);
	ipcbus_writer w;
	const void*data;
	size_t len;
	uint8_t buffer[32];
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	int r=writer_bytes(&w,&data,&len,buffer,sizeof(buffer));
	return r?r:ipcbus_kcall_reply(call,data,len);
}

static int export_fence_call(ipcbus_kcall*call,void*priv){
	media_session*session=priv;
	if(!caller_owns(call,session))return -EACCES;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t seq=0;
	if(!ipcbus_view_int(ipcbus_view_get(request,"seq"),&seq)||seq<=0)
		return -EINVAL;
	mutex_lock_uninterruptible(&session->lock);
	unsigned slot=(unsigned)seq%AUX_MEDIA_FENCE_SLOTS;
	dma_fence*fence=session->timeline[slot];
	bool found=fence&&fence->seqno==(uint64_t)seq;
	if(found)dma_fence_get(fence);
	mutex_unlock(&session->lock);
	if(!found)return -ENOENT;
	file*out=sync_file_create(fence);
	dma_fence_put(fence);
	if(!out)return -ENOMEM;
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"fence");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"seq");ipcbus_write_int(&w,seq);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply_stage(call,data,len,&out,1);
	ipcbus_writer_fini(&w);
	if(!r)ipcbus_kcall_reply_commit(call);
	else file_unref(out);
	return r;
}

static void session_objects_destroy(media_session*session){
	ipcbus_kmethod_destroy(session->export_m),session->export_m=NULL;
	ipcbus_kmethod_destroy(session->close_m),session->close_m=NULL;
	ipcbus_kmethod_destroy(session->flush_m),session->flush_m=NULL;
	ipcbus_kmethod_destroy(session->unregister_m),session->unregister_m=NULL;
	ipcbus_kmethod_destroy(session->register_m),session->register_m=NULL;
	ipcbus_kmethod_destroy(session->configure_m),session->configure_m=NULL;
	ipcbus_kproperty_destroy(session->state_prop),session->state_prop=NULL;
	ipcbus_kproperty_destroy(session->format_prop),session->format_prop=NULL;
	ipcbus_kproperty_destroy(session->config_prop),session->config_prop=NULL;
	ipcbus_kchannel_destroy(session->events),session->events=NULL;
}

static int session_objects_create(media_session*session){
	static const uint8_t empty_map[]={};
#ifdef CONFIG_SELFTEST
	if(media_objects_fail)return ENOMEM;
#endif
	int r=ipcbus_kproperty_create_mode(session->path,"Config",
		IPCBUS_PROP_REVIEW,0644,session->config?session->config:empty_map,
		session->config_len,config_review,session,&session->config_prop);
	if(!r)r=ipcbus_kproperty_set_owner_bus(session->config_prop,
		session->owner_bus);
	if(!r)r=ipcbus_kproperty_create_lazy(session->path,"Format",
		IPCBUS_PROP_READONLY,0444,NULL,format_read,session,
		&session->format_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(session->path,"State",
		IPCBUS_PROP_READONLY,0444,NULL,state_read,session,
		&session->state_prop);
	if(!r)r=ipcbus_kchannel_create_mode(session->path,"Events",0444,
		&session->events);
	if(!r)r=ipcbus_kmethod_create_group_bus(session->path,"Configure",0,0,0700,
		session->owner_bus,configure_call,session,&session->configure_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(session->path,"RegisterBuffers",
		0,0,0700,session->owner_bus,register_call,session,
		&session->register_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(session->path,"UnregisterBuffers",
		0,0,0700,session->owner_bus,unregister_call,session,
		&session->unregister_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(session->path,"Flush",0,0,0700,
		session->owner_bus,flush_call,session,&session->flush_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(session->path,"Close",0,0,0700,
		session->owner_bus,close_call,session,&session->close_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(session->path,"ExportFence",0,0,
		0700,session->owner_bus,export_fence_call,session,
		&session->export_m);
	if(r)session_objects_destroy(session);
	return r;
}

void media_session_close(media_session*session){
	if(!session)return;
	session_get(session);
	mm_struct*owner_mm=NULL;
	mutex_lock_uninterruptible(&session->lock);
	if(session->closed){
		mutex_unlock(&session->lock);
		media_session_put(session);
		return;
	}
	session->closed=true;
	session->state=MEDIA_SESSION_CLOSED;
	if(session->global_accounted){
		session->global_accounted=false;
		media_unaccount_session();
	}
	owner_mm=session->owner_mm;
	session->owner_mm=NULL;
	media_job*queue=session->queue_head;
	session->queue_head=session->queue_tail=NULL;
	session->queued=0;
	session->worker_exit=true;
	ipcbus_kwatch*watch=session->bus_watch;
	session->bus_watch=NULL;
	task*worker=session->worker;
	bool started=session->worker_started;
	session->worker=NULL;
	mutex_unlock(&session->lock);
	if(owner_mm)mm_unref(owner_mm);
	mutex_lock_uninterruptible(&session->device->lock);
	if(!session->detached){
		if(session->prev)session->prev->next=session->next;
		else if(session->device->sessions==session)
			session->device->sessions=session->next;
		if(session->next)session->next->prev=session->prev;
		session->prev=session->next=NULL;
		session->detached=true;
	}
	mutex_unlock(&session->device->lock);
	wait_queue_wake_all(&session->queue_wait);
	poll_wake(session);
	if(watch)ipcbus_kwatch_cancel(watch);
	if(worker&&!started){
		/* Never run: nothing to join, and its reference is dropped here. */
		task_free(worker);
		media_session_put(session);
	}else if(worker&&worker!=task_current()){
		int code=0;
		(void)task_join(worker,&code);
	}
	while(queue){
		media_job*next=queue->next;
		media_job_complete(queue,-ECANCELED,0,queue->sqe.pts,
			AUX_MEDIA_SLOT_NONE,0,0);
		queue=next;
	}
	/* A Flush that saw the session open may still be in the driver. */
	(void)wait_event_uninterruptible(&session->queue_wait,
		!__atomic_load_n(&session->flushing,__ATOMIC_ACQUIRE));
	const media_device_ops*ops=session->device->desc.ops;
	if(ops&&ops->close)ops->close(session);
	/* Only now may the device's driver go: it is not called again. */
	mutex_lock_uninterruptible(&session->device->lock);
	__atomic_sub_fetch(&session->device->nsessions,1,__ATOMIC_ACQ_REL);
	wait_queue_wake_all(&session->device->sessions_wait);
	mutex_unlock(&session->device->lock);
	if(session->ring_ref_held){
		session->ring_ref_held=false;
		file_unref(session->ring);
	}
	/* The session's own lifetime reference, dropped exactly once here. */
	media_session_put(session);
	/* The temporary reference held across this close. */
	media_session_put(session);
}

void media_session_bus_gone(uint64_t bus,void*priv){
	(void)bus;
	media_session_close(priv);
}

uint32_t media_session_generation(media_session*session){
	if(!session)return 0;
	return __atomic_load_n(&session->generation,__ATOMIC_ACQUIRE);
}

void media_session_event(media_session*session,media_event event,
	uint32_t payload){
	if(!session||session->closed)return;
	mutex_lock_uninterruptible(&session->lock);
	if(!session->closed)
		cqe_write_locked(session,0,0,AUX_CQE_EVENT,
			AUX_MEDIA_EVENT_VALUE(event,payload),AUX_MEDIA_SLOT_NONE,0,0);
	mutex_unlock(&session->lock);
	session_event_publish(session,event,payload,0);
	poll_wake(session);
}

int media_session_source_change(media_session*session,uint32_t width,
	uint32_t height,uint32_t min_buffers){
	if(!session||!width||!height)return EINVAL;
	uint32_t generation;
	mutex_lock_uninterruptible(&session->lock);
	if(session->closed||session->state!=MEDIA_SESSION_RUNNING){
		mutex_unlock(&session->lock);
		return EINVAL;
	}
	session->format.width=width;
	session->format.height=height;
	session->format.raw_min_buffers=min_buffers?:1;
	generation=++session->generation;
	session->state=MEDIA_SESSION_RECONFIG;
	__atomic_store_n(&session->hdr->generation,generation,__ATOMIC_RELEASE);
	__atomic_or_fetch(&session->hdr->flags,AUX_RING_RECONFIG,
		__ATOMIC_RELEASE);
	cqe_write_locked(session,0,0,AUX_CQE_EVENT,
		AUX_MEDIA_EVENT_VALUE(AUX_MEDIA_EVENT_SOURCE_CHANGE,generation),
		AUX_MEDIA_SLOT_NONE,0,0);
	mutex_unlock(&session->lock);
	session_event_publish(session,AUX_MEDIA_EVENT_SOURCE_CHANGE,generation,0);
	poll_wake(session);
	return 0;
}

void media_session_fail_if(media_session*session,int error,
	bool(*pending)(void*),void*data){
	if(!session||!error)return;
	error=error<0?-error:error;
	mutex_lock_uninterruptible(&session->lock);
	if(session->closed||(pending&&!pending(data))){
		mutex_unlock(&session->lock);
		return;
	}
	session->state=MEDIA_SESSION_FAILED;
	session->error=error;
	__atomic_or_fetch(&session->hdr->flags,AUX_RING_FAILED,__ATOMIC_RELEASE);
	cqe_write_locked(session,0,0,AUX_CQE_EVENT,
		AUX_MEDIA_EVENT_VALUE(AUX_MEDIA_EVENT_ERROR,error),
		AUX_MEDIA_SLOT_NONE,0,0);
	media_job*queue=session->queue_head;
	session->queue_head=session->queue_tail=NULL;
	session->queued=0;
	mutex_unlock(&session->lock);
	session_event_publish(session,AUX_MEDIA_EVENT_ERROR,(uint32_t)error,
		error);
	/* A DRAIN the core holds ends with the failure. */
	wait_queue_wake_all(&session->queue_wait);
	while(queue){
		media_job*next=queue->next;
		/* A DRAIN is cancelled; work fails with the session's error. */
		media_job_complete(queue,queue->sqe.opcode==AUX_MEDIA_OP_DRAIN?
			-ECANCELED:-error,0,queue->sqe.pts,
			AUX_MEDIA_SLOT_NONE,0,0);
		queue=next;
	}
	poll_wake(session);
}

void media_session_fail(media_session*session,int error){
	media_session_fail_if(session,error,NULL,NULL);
}

static void session_release(media_session*session){
	media_device*device=session->device;
	session_objects_destroy(session);
	for(unsigned i=0;i<AUX_MEDIA_FENCE_SLOTS;i++)
		if(session->timeline[i])dma_fence_put(session->timeline[i]);
	for(unsigned i=0;i<AUX_MEDIA_SLOT_MAX;i++)
		if(session->slots[i].registered||session->slots[i].pending){
			if(session->slots[i].accounted)
				media_unaccount_bytes(&media_account_buffers,
					session->slots[i].size);
			file_unref(session->slots[i].file);
		}
	if(session->global_accounted){
		session->global_accounted=false;
		media_unaccount_session();
	}
	free(session->config);
	if(session->ring_map)shmem_kunmap(session->ring_map);
	if(session->backing)file_unref(session->backing);
	if(session->owner_mm)mm_unref(session->owner_mm);
	media_device_put(device);
	free(session->done_seqs);
	free(session);
}

/* A create that cannot finish, session->lock held: closes it and drops the caller's reference. */
static int create_failed(media_session*session,int error){
	mutex_unlock(&session->lock);
	media_session_close(session);
	media_session_put(session);
	return error;
}

int media_session_create(media_device*device,const char*codec,
	const char*direction,const void*config,size_t config_len,
	uint64_t owner_bus,pid_t owner_pid,pid_t owner_tgid,
	mm_struct*owner_mm,media_session**out){
	if(!device||!codec||!direction||!out)return EINVAL;
	*out=NULL;
	/* It is published as the Config property, so it must fit one. */
	if(!config||!config_len)return EINVAL;
	if(config_len>IPCBUS_PROPERTY_MAX)return E2BIG;
	media_session*session=zalloc(sizeof(*session));
	if(!session)return ENOMEM;
	if(!media_account_session()){
		free(session);
		return EBUSY;
	}
	session->device = device;
	session->refs = 1;
	session->generation = 1;
	session->fence_context = dma_fence_context_alloc(1);
	session->owner_bus = owner_bus;
	session->owner_pid = owner_pid;
	session->owner_tgid = owner_tgid;
	session->in_fence_timeout_ms = 2000;
	session->global_accounted = true;
	mutex_init(&session->lock,"media-session");
	INIT_WORK(&session->put_work,session_put_work);
	/* The caller's reference, taken before a removal can find the session. */
	session_get(session);
	session->queue_wait=(wait_queue)wait_queue_initiator("media-sq");
	session->poll_wait=(wait_queue)wait_queue_initiator("media-poll");
	strlcpy(session->codec,codec,sizeof(session->codec));
	strlcpy(session->direction,direction,sizeof(session->direction));
	ipcbus_view config_view=ipcbus_view_root(config,config_len,NULL);
	ipcbus_view timeout=ipcbus_view_get(config_view,"in_fence_timeout_ms");
	int64_t timeout_ms=0;
	if(timeout.at&&ipcbus_view_int(timeout,&timeout_ms)){
		if(timeout_ms<0)timeout_ms=0;
		if(timeout_ms>10000)timeout_ms=10000;
		session->in_fence_timeout_ms=(uint32_t)timeout_ms;
	}
	/* Once listed, a removal's Close waits for what it closes to be there. */
	mutex_lock_uninterruptible(&session->lock);
	mutex_lock_uninterruptible(&device->lock);
	int r=device->removing?EPIPE:device->nsessions>=
		(device->desc.max_sessions?:1)?EBUSY:0;
	if(!r){
		session->id=++device->next_id;
		snprintf(session->path,sizeof(session->path),"%s/sessions/%llu",
			device->path,(unsigned long long)session->id);
		if(session->path[strlen(device->path)]!='/')r=ENAMETOOLONG;
	}
	if(!r){
		if(!device->refs)r=EPIPE;
		else device->refs++;
	}
	if(!r){
		session->next=device->sessions;
		if(session->next)session->next->prev=session;
		device->sessions=session;
		device->nsessions++;
	}
	mutex_unlock(&device->lock);
	if(r){
		mutex_unlock(&session->lock);
		media_unaccount_session();
		free(session);
		return r;
	}
	session->config=malloc(config_len);
	if(!session->config)return create_failed(session,ENOMEM);
	memcpy(session->config,config,config_len);
	session->config_len=config_len;
	uint32_t sq_entries=AUX_MEDIA_SQ_ENTRIES_DEFAULT;
	uint32_t cq_entries=AUX_MEDIA_CQ_ENTRIES_DEFAULT;
	if(sq_entries<2||(sq_entries&(sq_entries-1))||
	   cq_entries<2||(cq_entries&(cq_entries-1)))return create_failed(session,EINVAL);
	uint64_t cq_off=PAGE_SIZE+(uint64_t)sq_entries*AUX_MEDIA_SQE_SIZE;
	uint64_t param_off=round_up(cq_off+(uint64_t)cq_entries*
		AUX_MEDIA_CQE_SIZE,PAGE_SIZE);
	uint64_t meta_off=param_off+AUX_MEDIA_PARAM_SIZE_DEFAULT;
	session->sq_entries=sq_entries;
	session->cq_entries=cq_entries;
	session->param_offset=param_off;
	session->param_size=AUX_MEDIA_PARAM_SIZE_DEFAULT;
	session->meta_offset=meta_off;
	session->meta_size=AUX_MEDIA_META_SIZE_DEFAULT;
	session->ring_size=meta_off+AUX_MEDIA_META_SIZE_DEFAULT;
#ifdef CONFIG_SELFTEST
	if(media_ring_fail)r=ENOMEM;
#endif
	if(!r)r=shmem_file_create("media-ring",session->ring_size,
		FILE_READ|FILE_WRITE,&session->backing);
	if(!r&&owner_mm)session->owner_mm=mm_ref(owner_mm);
	if(!r)r=shmem_kmap(session->backing,0,session->ring_size,true,
		&session->ring_map,(void**)&session->hdr);
	if(r)return create_failed(session,r);
	*session->hdr=(aux_media_ring_hdr){
		.magic=AUX_MEDIA_RING_MAGIC,.abi_version=AUX_MEDIA_ABI_VERSION,
		.hdr_size=AUX_MEDIA_HDR_SIZE,.sqe_size=AUX_MEDIA_SQE_SIZE,
		.cqe_size=AUX_MEDIA_CQE_SIZE,.sq_entries=sq_entries,
		.cq_entries=cq_entries,.param_offset=param_off,
		.param_size=AUX_MEDIA_PARAM_SIZE_DEFAULT,.meta_offset=meta_off,
		.meta_size=AUX_MEDIA_META_SIZE_DEFAULT};
	__atomic_store_n(&session->hdr->generation,1,__ATOMIC_RELEASE);
	session->sq=(uint8_t*)session->hdr+PAGE_SIZE;
	session->cq=(uint8_t*)session->sq+(uint64_t)sq_entries*
		AUX_MEDIA_SQE_SIZE;
	session->param=(uint8_t*)session->hdr+param_off;
	session->meta=(uint8_t*)session->hdr+meta_off;
	session->ring=file_new();
	if(!session->ring)return create_failed(session,ENOMEM);
	session->ring->ops=&media_ring_ops;
	session->ring->private=session;
	session->ring->type=FILE_NORMAL;
	session->ring->mode=S_IRUSR|S_IWUSR;
	session->ring->flags=FILE_READ|FILE_WRITE;
	session->ring_ref_held=true;
	session_get(session);   /* the ring's reference */
	snprintf(session->ring->name,sizeof(session->ring->name),
		"media-ring:%s/%llu",device->desc.name,
		(unsigned long long)session->id);
	session_get(session);   /* the worker's reference */
	session->worker=task_create_kernel_ex("media-sq",media_worker,session,
		TASK_PRIORITY_DEFAULT,false);
	if(!session->worker){
		media_session_put(session);
		return create_failed(session,ENOMEM);
	}
	mutex_unlock(&session->lock);
	r=session_objects_create(session);
	if(!r){
		/* A Close may have found the published methods or the listed session. */
		mutex_lock_uninterruptible(&session->lock);
		r=session->closed?ECANCELED:task_start(session->worker);
		session->worker_started=!r;
		mutex_unlock(&session->lock);
	}
	if(r){
		media_session_close(session);
		media_session_put(session);
		return r;
	}
	*out=session;
	return 0;
}

void*media_session_priv(media_session*session){
	return session?session->priv:NULL;
}

void media_session_set_priv(media_session*session,void*priv){
	if(session)session->priv=priv;
}

media_device*media_session_device(media_session*session){
	return session?session->device:NULL;
}

const char*media_session_codec(media_session*session){
	return session?session->codec:NULL;
}

const char*media_session_direction(media_session*session){
	return session?session->direction:NULL;
}

bool media_session_reconfiguring(media_session*session){
	return session&&session->state==MEDIA_SESSION_RECONFIG;
}

ipcbus_view media_session_config(media_session*session){
	return session?ipcbus_view_root(session->config,session->config_len,
		NULL):(ipcbus_view){0};
}
