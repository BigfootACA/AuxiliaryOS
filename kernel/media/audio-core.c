// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "audio-core"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/media/audio.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/task/poll.h>
#include<kernel/task/wait-event.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>

#define AUDIO_STREAMS_PER_ENDPOINT 8U
#define AUDIO_MAX_PERIOD_BYTES (4096U*1024U)

extern int audio_alsa_card_add(audio_card*card) __attribute__((weak));
extern void audio_alsa_card_remove(audio_card*card) __attribute__((weak));

static mutex audio_lock=mutex_initiator("audio-core");
static audio_card*cards;
static audio_stream*streams;
static unsigned stream_count;
static bool audio_ready;			/* audio_init_lock */
static mutex audio_init_lock=mutex_initiator("audio-init");
static ipcbus_kproperty*audio_cards_prop,*audio_version_prop;

#ifdef CONFIG_SELFTEST
static void(*audio_card_free_test_hook)(audio_card*card);
/* Selftests: at AUDIO_TEST_* above, to order a racing close there. */
void(*audio_stream_test_hook)(unsigned stage);

void audio_card_test_set_free_hook(void(*hook)(audio_card*card)){
	audio_card_free_test_hook=hook;
}

void audio_card_test_publish(audio_card*card){
	if(!card)return;
	mutex_lock_uninterruptible(&audio_lock);
	card->next=cards;
	cards=card;
	card->registered=true;
	mutex_unlock(&audio_lock);
}
#endif

static int audio_status_close(file*fo);
static uint32_t audio_status_poll(file*fo,poll_table*table);
static int audio_status_map(file*fo,uintptr_t*addr,off_t off,size_t len,
	file_flag flag);
static int audio_status_map_user(file*fo,mm_struct*mm,uintn_t address,
	off_t offset,size_t length,uint32_t prot,uint32_t flags);
static int audio_status_get_size(file*fo,size_t*size);
static file*audio_status_mapped_from(file*fo);
static void audio_stream_put_owner(audio_stream*stream);
static int audio_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv);
static int audio_method_start(ipcbus_kcall*call,void*priv);
static int audio_method_stop(ipcbus_kcall*call,void*priv);
static int audio_method_prepare(ipcbus_kcall*call,void*priv);
static int audio_method_drain(ipcbus_kcall*call,void*priv);
static int audio_method_pause(ipcbus_kcall*call,void*priv);
static int audio_method_suspend(ipcbus_kcall*call,void*priv);
static int audio_method_close(ipcbus_kcall*call,void*priv);

static const file_operations audio_status_ops={
	.close=audio_status_close,
	.poll=audio_status_poll,
	.map=audio_status_map,
	.map_user=audio_status_map_user,
	.get_size=audio_status_get_size,
	.mapped_from=audio_status_mapped_from,
};

static uint64_t audio_now_ns(void){
	timespec ts;
	if(!timer_read_timespec(&ts)||ts.tv_sec<0||ts.tv_nsec<0||
	   ts.tv_nsec>=1000000000LL)return timer_read_milliseconds()*1000000ULL;
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

static uint64_t audio_appl_frames(const audio_stream*stream){
	return __atomic_load_n(&stream->status->appl_frames,__ATOMIC_ACQUIRE);
}

static uint32_t audio_delay_frames(const audio_stream*stream,
	uint64_t appl,uint64_t hw){
	if(stream->endpoint->capture)return hw>appl?(uint32_t)MIN(hw-appl,
		(uint64_t)UINT32_MAX):0;
	return appl>hw?(uint32_t)MIN(appl-hw,(uint64_t)UINT32_MAX):0;
}

static void audio_status_write_at(audio_stream*stream,uint32_t state,
	uint64_t now){
	aux_audio_status*status=stream->status;
	uint64_t appl,hw;
	uint32_t delay;
	uint32_t seq;
	if(!status)return;
	appl=__atomic_load_n(&status->appl_frames,__ATOMIC_ACQUIRE);
	hw=stream->hw_frames;
	delay=audio_delay_frames(stream,appl,hw);
	seq=stream->status_seq+1;
	if(!(seq&1))seq++;
	__atomic_store_n(&status->seq,seq,__ATOMIC_RELEASE);
	__atomic_store_n(&status->state,state,__ATOMIC_RELAXED);
	__atomic_store_n(&status->hw_frames,hw,__ATOMIC_RELAXED);
	__atomic_store_n(&status->hw_mono_ns,now,__ATOMIC_RELAXED);
	__atomic_store_n(&status->link_frames,hw,__ATOMIC_RELAXED);
	__atomic_store_n(&status->link_mono_ns,now,__ATOMIC_RELAXED);
	__atomic_store_n(&status->xruns,stream->xruns,__ATOMIC_RELAXED);
	__atomic_store_n(&status->delay_frames,delay,__ATOMIC_RELAXED);
	__atomic_store_n(&status->seq,seq+1,__ATOMIC_RELEASE);
	stream->status_seq=seq+1;
	stream->state=state;
	stream->delay_frames=delay;
}

static void audio_status_write(audio_stream*stream,uint32_t state){
	audio_status_write_at(stream,state,audio_now_ns());
}

void audio_stream_status_update(audio_stream*stream,uint32_t state){
	unsigned long flags;
	if(!stream)return;
	flags=spinlock_lock_irqsave(&stream->stat_lock);
	audio_status_write(stream,state);
	spinlock_unlock_irqrestore(&stream->stat_lock,flags);
	wait_queue_wake_all(&stream->wait);
}

void audio_stream_advance_at(audio_stream*stream,uint64_t frames,
	uint64_t mono_ns){
	unsigned long flags;
	if(!stream||!frames||stream->closing)return;
	if(frames>stream->buffer_frames)frames=stream->buffer_frames;
	flags=spinlock_lock_irqsave(&stream->stat_lock);
	stream->consumed+=frames;
	stream->hw_frames+=frames;
	audio_status_write_at(stream,
		stream->state==AUX_AUDIO_SETUP?AUX_AUDIO_RUNNING:
		stream->state,mono_ns);
	spinlock_unlock_irqrestore(&stream->stat_lock,flags);
	wait_queue_wake_all(&stream->wait);
}

void audio_stream_advance(audio_stream*stream,uint64_t frames){
	audio_stream_advance_at(stream,frames,audio_now_ns());
}

void audio_stream_xrun(audio_stream*stream){
	unsigned long flags;
	if(!stream||stream->closing)return;
	flags=spinlock_lock_irqsave(&stream->stat_lock);
	stream->xruns++;
	audio_status_write(stream,AUX_AUDIO_XRUN);
	spinlock_unlock_irqrestore(&stream->stat_lock,flags);
	wait_queue_wake_all(&stream->wait);
}

static void audio_ring_copy(uint8_t*dst,uint64_t dst_pos,uint64_t dst_frames,
	const uint8_t*src,uint64_t src_pos,uint64_t src_frames,uint64_t frames,
	uint64_t frame_bytes){
	while(frames){
		uint64_t dleft=dst_frames-(dst_pos%dst_frames);
		uint64_t sleft=src_frames-(src_pos%src_frames);
		uint64_t chunk=MIN(frames,MIN(dleft,sleft));
		memcpy(dst+(dst_pos%dst_frames)*frame_bytes,
			src+(src_pos%src_frames)*frame_bytes,chunk*frame_bytes);
		dst_pos+=chunk;
		src_pos+=chunk;
		frames-=chunk;
	}
}

void audio_stream_copy_in(audio_stream*stream,uint64_t frame,
	const void*data,size_t frames){
	if(!stream||!data||!frames||frames>stream->buffer_frames)return;
	audio_ring_copy(stream->buffer,frame,stream->buffer_frames,data,0,frames,
		frames,stream->frame_bytes);
}

void audio_stream_copy_out(audio_stream*stream,void*data,uint64_t frame,
	size_t frames){
	if(!stream||!data||!frames||frames>stream->buffer_frames)return;
	audio_ring_copy(data,0,frames,stream->buffer,frame,stream->buffer_frames,
		frames,stream->frame_bytes);
}

size_t audio_stream_playback_avail(audio_stream*stream){
	uint64_t hw,appl,used;
	if(!stream||stream->endpoint->capture)return 0;
	hw=__atomic_load_n(&stream->hw_frames,__ATOMIC_ACQUIRE);
	appl=audio_appl_frames(stream);
	if(appl<=hw)return stream->buffer_frames;
	used=MIN(appl-hw,stream->buffer_frames);
	return stream->buffer_frames-used;
}

size_t audio_stream_capture_avail(audio_stream*stream){
	uint64_t hw,appl;
	if(!stream||!stream->endpoint->capture)return 0;
	hw=__atomic_load_n(&stream->hw_frames,__ATOMIC_ACQUIRE);
	appl=audio_appl_frames(stream);
	return hw>appl?(size_t)MIN(hw-appl,stream->buffer_frames):0;
}

static bool audio_frame_bytes(uint32_t format,uint32_t channels,
	uint64_t*out){
	if(format!=AUDIO_FORMAT_S16LE||!channels||
	   channels>AUX_AUDIO_MAX_CHANNELS)return false;
	*out=(uint64_t)channels*sizeof(int16_t);
	return true;
}

static int audio_validate_params(const audio_endpoint*endpoint,
	const audio_params*params){
	uint64_t frame_bytes=0,frames=0,size=0;
	const audio_caps*caps;
	if(!endpoint||!params)return EINVAL;
	caps=&endpoint->caps;
	if(!(caps->formats&params->format))return EINVAL;
	if(params->rate<caps->rate_min||params->rate>caps->rate_max)return EINVAL;
	if(params->rate<AUX_AUDIO_MIN_RATE||params->rate>AUX_AUDIO_MAX_RATE)
		return EINVAL;
	if(params->channels<caps->channels_min||
	   params->channels>caps->channels_max)return EINVAL;
	if(!params->channels||params->channels>AUX_AUDIO_MAX_CHANNELS)
		return EINVAL;
	if(params->period_frames<caps->period_frames_min||
	   params->period_frames>caps->period_frames_max)return EINVAL;
	if(params->periods<caps->periods_min||params->periods>caps->periods_max)
		return EINVAL;
	if(!params->period_frames||
	   params->period_frames>AUX_AUDIO_MAX_PERIOD_FRAMES)return EINVAL;
	if(!params->periods||params->periods>AUX_AUDIO_MAX_PERIODS)return EINVAL;
	if(!audio_frame_bytes(params->format,params->channels,&frame_bytes))
		return EINVAL;
	frames=(uint64_t)params->period_frames*params->periods;
	if(!frames||frames>AUX_AUDIO_MAX_BUFFER_FRAMES)return EINVAL;
	if(frames>UINT64_MAX/frame_bytes)return EOVERFLOW;
	size=frames*frame_bytes;
	if(!size||size>AUX_AUDIO_MAX_RING_BYTES||
	   size>AUDIO_MAX_STREAM_BYTES)return E2BIG;
	if(size>AUDIO_MAX_PERIOD_BYTES*AUX_AUDIO_MAX_PERIODS)return E2BIG;
	return 0;
}

static int audio_status_close(file*fo){
	audio_stream*stream=fo->private;
	fo->private=NULL;
	if(stream){
		audio_stream_close(stream);
		audio_stream_put_owner(stream);
		audio_stream_put(stream);
	}
	return 0;
}

static uint32_t audio_status_poll(file*fo,poll_table*table){
	audio_stream*stream=fo?fo->private:NULL;
	uint32_t mask=0;
	if(!stream||stream->closing)return POLLERR;
	poll_wait_key(fo,&stream->wait,table,POLLIN|POLLOUT|POLLERR|POLLHUP);
	if(stream->endpoint->capture){
		if(audio_stream_capture_avail(stream))mask|=POLLIN;
	}else if(audio_stream_playback_avail(stream))mask|=POLLOUT;
	return mask;
}

static int audio_status_map(file*fo,uintptr_t*addr,off_t off,size_t len,
	file_flag flag){
	audio_stream*stream=fo?fo->private:NULL;
	return stream&&!stream->closing?
		file_map(stream->status_backing,addr,off,len,flag):EINVAL;
}

static int audio_status_map_user(file*fo,mm_struct*mm,uintn_t address,
	off_t offset,size_t length,uint32_t prot,uint32_t flags){
	audio_stream*stream=fo?fo->private:NULL;
	size_t page_len;
	int r;
	if(!stream||stream->closing)return EINVAL;
	if(!(flags&VM_SHARED)||!length)return EINVAL;
	if(offset<0||offset>=PAGE_SIZE||length>PAGE_SIZE-(size_t)offset)
		return EINVAL;
	if((prot&VM_WRITE)&&!has_bit(fo->flags,FILE_WRITE))return EACCES;
	page_len=round_up(length,PAGE_SIZE);
	r=mm_unmap_area(mm,address,page_len);
	if(r&&r!=ENOENT)return r;
	return mm_map_area(mm,address,length,prot,VM_SHARED|(flags&VM_FIXED),
		stream->status_backing,offset);
}

static int audio_status_get_size(file*fo,size_t*size){
	audio_stream*stream=fo?fo->private:NULL;
	if(!stream||stream->closing||!size)return EINVAL;
	*size=PAGE_SIZE;
	return 0;
}

static file*audio_status_mapped_from(file*fo){
	audio_stream*stream=fo?fo->private:NULL;
	return stream&&!stream->closing?stream->status_backing:NULL;
}

static bool audio_caller_owns(ipcbus_kcall*call,audio_stream*stream){
	uint64_t bus=ipcbus_kcall_bus(call);
	pid_t pid=0,tgid=0,sid=0;
	if(!stream->owner_bus)return !bus;
	if(bus!=stream->owner_bus)return false;
	ipcbus_kcall_sender(call,&pid,&tgid,&sid);
	return !stream->owner_pid||pid==stream->owner_pid||
		tgid==stream->owner_tgid;
}

static int audio_empty_reply(ipcbus_kcall*call){
	ipcbus_writer w;
	const void*data;
	size_t len=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r;
}

int audio_stream_start(audio_stream*stream){
	int r=0;
	if(!stream)return EINVAL;
	mutex_lock_uninterruptible(&stream->control);
	if(stream->closing)r=ESHUTDOWN;
	else if(!stream->params.rate)r=EINVAL;
	else if(stream->endpoint->ops&&stream->endpoint->ops->start)
		r=stream->endpoint->ops->start(stream);
	if(!r)stream->state=AUX_AUDIO_RUNNING;
	mutex_unlock(&stream->control);
	if(!r)audio_stream_status_update(stream,AUX_AUDIO_RUNNING);
	return r;
}

int audio_stream_stop(audio_stream*stream){
	int r=0;
	if(!stream)return EINVAL;
	if(!stream->endpoint){
		log_error("audio: stream %p has no endpoint",stream);
		return EINVAL;
	}
	mutex_lock_uninterruptible(&stream->control);
	if(stream->closing)r=ESHUTDOWN;
	else if(stream->endpoint->ops&&stream->endpoint->ops->stop)
		r=stream->endpoint->ops->stop(stream);
	if(!r)stream->state=AUX_AUDIO_PREPARED;
	mutex_unlock(&stream->control);
	if(!r)audio_stream_status_update(stream,AUX_AUDIO_PREPARED);
	return r;
}

int audio_stream_prepare(audio_stream*stream){
	int r=0;
	unsigned long flags;
	if(!stream)return EINVAL;
	mutex_lock_uninterruptible(&stream->control);
	if(stream->closing)r=ESHUTDOWN;
	else if(stream->endpoint->ops&&stream->endpoint->ops->prepare)
		r=stream->endpoint->ops->prepare(stream);
	if(!r){
		flags=spinlock_lock_irqsave(&stream->stat_lock);
		stream->consumed=0;
		stream->hw_frames=0;
		stream->xruns=0;
		stream->state=AUX_AUDIO_PREPARED;
		audio_status_write(stream,AUX_AUDIO_PREPARED);
		spinlock_unlock_irqrestore(&stream->stat_lock,flags);
	}
	mutex_unlock(&stream->control);
	if(!r)wait_queue_wake_all(&stream->wait);
	return r;
}

int audio_stream_suspend(audio_stream*stream){
	int r=0;
	if(!stream)return EINVAL;
	mutex_lock_uninterruptible(&stream->control);
	if(stream->closing)r=ESHUTDOWN;
	else if(stream->endpoint->ops&&stream->endpoint->ops->suspend)
		r=stream->endpoint->ops->suspend(stream);
	else if(stream->endpoint->ops&&stream->endpoint->ops->stop)
		r=stream->endpoint->ops->stop(stream);
	if(!r)stream->state=AUX_AUDIO_SUSPENDED;
	mutex_unlock(&stream->control);
	if(!r)audio_stream_status_update(stream,AUX_AUDIO_SUSPENDED);
	return r;
}

static void audio_stream_release(audio_stream*stream){
	audio_card*card;
	if(!stream)return;
	card=stream->card;
	ipcbus_kproperty_destroy(stream->state_prop);
	ipcbus_kmethod_destroy(stream->start_m);
	ipcbus_kmethod_destroy(stream->stop_m);
	ipcbus_kmethod_destroy(stream->prepare_m);
	ipcbus_kmethod_destroy(stream->drain_m);
	ipcbus_kmethod_destroy(stream->pause_m);
	ipcbus_kmethod_destroy(stream->close_m);
	ipcbus_kmethod_destroy(stream->suspend_m);
	if(stream->status_map)shmem_kunmap(stream->status_map);
	if(stream->buffer_map)shmem_kunmap(stream->buffer_map);
	stream->status_map=stream->buffer_map=NULL;
	file_unref(stream->status_backing);
	file_unref(stream->buffer_file);
	stream->status_backing=stream->buffer_file=NULL;
	mutex_lock_uninterruptible(&audio_lock);
	if(stream->counted){
		stream->counted=false;
		if(stream_count)stream_count--;
		if(stream->endpoint&&stream->endpoint->streams)
			stream->endpoint->streams--;
	}
	mutex_unlock(&audio_lock);
	free(stream);
	audio_card_put(card);
}

void audio_stream_get(audio_stream*stream){
	if(stream)__atomic_add_fetch(&stream->refs,1,__ATOMIC_RELAXED);
}

void audio_stream_put(audio_stream*stream){
	if(!stream)return;
	if(__atomic_sub_fetch(&stream->refs,1,__ATOMIC_ACQ_REL))return;
	audio_stream_release(stream);
}

static void audio_stream_put_owner(audio_stream*stream){
	if(!stream)return;
	if(__atomic_exchange_n(&stream->owner_released,true,__ATOMIC_ACQ_REL))
		return;
#ifdef CONFIG_SELFTEST
	if(audio_stream_test_hook)audio_stream_test_hook(AUDIO_TEST_OWNER_DROP);
#endif
	audio_stream_put(stream);
}

static bool audio_stream_get_unless_zero(audio_stream*stream){
	unsigned refs=__atomic_load_n(&stream->refs,__ATOMIC_RELAXED);
	while(refs)
		if(__atomic_compare_exchange_n(&stream->refs,&refs,refs+1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))return true;
	return false;
}

static void audio_stream_put_work(work_struct*work){
	audio_stream_put(container_of(work,audio_stream,put_work));
}

/* For a handler of the stream's own method: a release there would wait for that handler, so the last goes to a worker. */
static void audio_stream_put_from_method(audio_stream*stream){
	unsigned refs=__atomic_load_n(&stream->refs,__ATOMIC_RELAXED);
	while(refs>1)
		if(__atomic_compare_exchange_n(&stream->refs,&refs,refs-1,false,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))return;
	schedule_work(&stream->put_work);
}

void audio_card_get(audio_card*card){
	if(card)__atomic_add_fetch(&card->refs,1,__ATOMIC_RELAXED);
}

void audio_card_put(audio_card*card){
	if(!card)return;
	if(__atomic_sub_fetch(&card->refs,1,__ATOMIC_ACQ_REL))return;
#ifdef CONFIG_SELFTEST
	if(audio_card_free_test_hook)audio_card_free_test_hook(card);
#endif
	free(card);
}

static void audio_stream_destroy(work_struct*work){
	audio_stream*stream=container_of(work,audio_stream,destroy_work);
	if(stream->opened&&stream->endpoint->ops&&
	   stream->endpoint->ops->close)
		stream->endpoint->ops->close(stream);
	stream->destroyed=true;
	audio_stream_put(stream);
}

static void audio_bus_gone(uint64_t bus,void*priv){
	audio_stream*stream=priv;
	(void)bus;
	/* The watch holds one until its canceller has waited for us, but a close of our own cancels without waiting. */
	audio_stream_get(stream);
	audio_stream_close(stream);
#ifdef CONFIG_SELFTEST
	if(audio_stream_test_hook)audio_stream_test_hook(AUDIO_TEST_BUS_GONE);
#endif
	audio_stream_put_owner(stream);
	audio_stream_put(stream);
}

void audio_stream_close(audio_stream*stream){
	ipcbus_kwatch*watch=NULL;
	bool schedule=false;
	unsigned long flags;
	if(!stream)return;
	mutex_lock_uninterruptible(&stream->control);
	if(!stream->closing){
		stream->closing=true;
		if(stream->opened&&stream->endpoint->ops&&
		   stream->endpoint->ops->stop)
			(void)stream->endpoint->ops->stop(stream);
		watch=stream->watch;
		stream->watch=NULL;
		flags=spinlock_lock_irqsave(&stream->stat_lock);
		stream->state=AUX_AUDIO_CLOSED;
		audio_status_write(stream,AUX_AUDIO_CLOSED);
		spinlock_unlock_irqrestore(&stream->stat_lock,flags);
		mutex_lock_uninterruptible(&audio_lock);
		for(audio_stream**at=&streams;*at;at=&(*at)->next)
			if(*at==stream){*at=stream->next;break;}
		mutex_unlock(&audio_lock);
		audio_stream_get(stream);
		schedule=true;
	}
	mutex_unlock(&stream->control);
	if(watch)ipcbus_kwatch_cancel(watch);
	wait_queue_wake_all(&stream->wait);
	if(schedule)schedule_work(&stream->destroy_work);
	/* The watch's reference, its callback either returned or running with its own. */
	if(watch)audio_stream_put(stream);
}

static int audio_registry_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_array_begin(w);
	mutex_lock_uninterruptible(&audio_lock);
	for(audio_card*card=cards;card;card=card->next)
		ipcbus_write_string(w,card->path);
	mutex_unlock(&audio_lock);
	ipcbus_write_array_end(w);
	return w->error;
}

static int audio_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	audio_card*card=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"driver");ipcbus_write_string(w,card->driver);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,card->model);
	ipcbus_write_key(w,"components");
	ipcbus_write_array_begin(w);
	for(unsigned i=0;i<card->nendpoints;i++)
		ipcbus_write_string(w,card->endpoints[i].name);
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int audio_caps_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	audio_endpoint*endpoint=priv;
	const audio_caps*caps=&endpoint->caps;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"formats");
	ipcbus_write_array_begin(w);
	if(caps->formats&AUDIO_FORMAT_S16LE)ipcbus_write_string(w,"s16le");
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"rate_min");ipcbus_write_int(w,caps->rate_min);
	ipcbus_write_key(w,"rate_max");ipcbus_write_int(w,caps->rate_max);
	ipcbus_write_key(w,"channels_min");
	ipcbus_write_int(w,caps->channels_min);
	ipcbus_write_key(w,"channels_max");
	ipcbus_write_int(w,caps->channels_max);
	ipcbus_write_key(w,"period_frames_min");
	ipcbus_write_int(w,caps->period_frames_min);
	ipcbus_write_key(w,"period_frames_max");
	ipcbus_write_int(w,caps->period_frames_max);
	ipcbus_write_key(w,"periods_min");ipcbus_write_int(w,caps->periods_min);
	ipcbus_write_key(w,"periods_max");ipcbus_write_int(w,caps->periods_max);
	ipcbus_write_key(w,"fifo_frames");ipcbus_write_int(w,caps->fifo_frames);
	ipcbus_write_key(w,"mmap");ipcbus_write_bool(w,caps->mmap);
	ipcbus_write_key(w,"direction");
	ipcbus_write_string(w,endpoint->capture?"capture":"playback");
	ipcbus_write_map_end(w);
	return w->error;
}

static int audio_parse_int(ipcbus_view map,const char*name,int64_t*value,
	int64_t fallback){
	ipcbus_view view=ipcbus_view_get(map,name);
	if(!view.at)return *value=fallback,0;
	return ipcbus_view_int(view,value)?0:EINVAL;
}

static int audio_open_stream(ipcbus_kcall*call,void*priv){
	audio_endpoint*endpoint=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	audio_stream*stream=NULL;
	file*status_file=NULL;
	audio_params params={
		.format=AUDIO_FORMAT_S16LE,
		.rate=48000,
		.channels=2,
		.period_frames=1024,
		.periods=4,
	};
	int64_t rate=params.rate,channels=params.channels;
	int64_t period=params.period_frames,periods=params.periods;
	uint64_t owner_bus=ipcbus_kcall_bus(call);
	pid_t owner_pid=0,owner_tgid=0,owner_sid=0;
	uint64_t frame_bytes=0,frames=0,size=0;
	const char*format=NULL;
	int r=0;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	format=ipcbus_view_string(ipcbus_view_get(request,"format"),NULL);
	if(format&&strcmp(format,"s16le"))return -EINVAL;
	r=audio_parse_int(request,"rate",&rate,48000);
	if(!r)r=audio_parse_int(request,"channels",&channels,2);
	if(!r)r=audio_parse_int(request,"period_frames",&period,1024);
	if(!r)r=audio_parse_int(request,"periods",&periods,4);
	if(r)return -r;
	if(rate<0||channels<0||period<0||periods<0)return -EINVAL;
	params.rate=(uint32_t)rate;
	params.channels=(uint32_t)channels;
	params.period_frames=(uint32_t)period;
	params.periods=(uint32_t)periods;
	ipcbus_view_bool(ipcbus_view_get(request,"exclusive"),&params.exclusive);
	r=audio_validate_params(endpoint,&params);
	if(r)return -r;
	if(!audio_frame_bytes(params.format,params.channels,&frame_bytes))
		return -EINVAL;
	frames=(uint64_t)params.period_frames*params.periods;
	size=frames*frame_bytes;
	ipcbus_kcall_sender(call,&owner_pid,&owner_tgid,&owner_sid);
	mutex_lock_uninterruptible(&audio_lock);
	if(endpoint->card->removing)r=ENODEV;
	else if(stream_count>=AUDIO_MAX_STREAMS||
	   endpoint->streams>=AUDIO_STREAMS_PER_ENDPOINT)r=EBUSY;
	else{
		stream_count++;
		endpoint->streams++;
	}
	mutex_unlock(&audio_lock);
	if(r)return -r;
	stream=zalloc(sizeof(*stream));
	if(!stream){
		mutex_lock_uninterruptible(&audio_lock);
		if(stream_count)stream_count--;
		if(endpoint->streams)endpoint->streams--;
		mutex_unlock(&audio_lock);
		return -ENOMEM;
	}
	stream->refs=1;
	stream->endpoint=endpoint;
	stream->card=endpoint->card;
	audio_card_get(endpoint->card);
	stream->params=params;
	stream->frame_bytes=frame_bytes;
	stream->buffer_frames=frames;
	stream->buffer_size=size;
	stream->owner_bus=owner_bus;
	stream->owner_pid=owner_pid;
	stream->owner_tgid=owner_tgid;
	stream->counted=true;
	stream->state=AUX_AUDIO_SETUP;
	stream->stat_lock=spinlock_initiator;
	stream->wait=(wait_queue)wait_queue_initiator("audio-stream");
	mutex_init(&stream->control,"audio-stream");
	INIT_WORK(&stream->destroy_work,audio_stream_destroy);
	INIT_WORK(&stream->put_work,audio_stream_put_work);
	r=shmem_file_create(endpoint->capture?"audio-capture":"audio-playback",
		size,FILE_READ|FILE_WRITE,&stream->buffer_file);
	if(!r)r=shmem_file_create("audio-status",PAGE_SIZE,
		FILE_READ|FILE_WRITE,&stream->status_backing);
	if(!r)r=shmem_kmap(stream->buffer_file,0,size,true,
		&stream->buffer_map,(void**)&stream->buffer);
	if(!r)r=shmem_kmap(stream->status_backing,0,PAGE_SIZE,true,
		&stream->status_map,(void**)&stream->status);
	if(r)goto fail;
	stream->status->appl_frames=0;
	stream->status->avail_min=1;
	audio_status_write(stream,AUX_AUDIO_SETUP);
	if(endpoint->ops&&endpoint->ops->open){
		r=endpoint->ops->open(stream);
		if(r)goto fail;
	}
	stream->opened=true;
	status_file=file_new();
	if(!status_file){r=ENOMEM;goto fail;}
	status_file->ops=&audio_status_ops;
	status_file->private=stream;
	status_file->type=FILE_NORMAL;
	status_file->mode=0600;
	status_file->flags=FILE_READ|FILE_WRITE;
	strlcpy(status_file->name,"audio-status",sizeof(status_file->name));
	audio_stream_get(stream);
	mutex_lock_uninterruptible(&audio_lock);
	stream->id=++endpoint->next_stream;
	mutex_unlock(&audio_lock);
	snprintf(stream->path,sizeof(stream->path),
		"/kernel/audio/%s/%s/streams/%llu",endpoint->card->id,
		endpoint->name,(unsigned long long)stream->id);
	r=ipcbus_kproperty_create_lazy_bus(stream->path,"State",
		IPCBUS_PROP_READONLY,0444,owner_bus,NULL,audio_state_read,stream,
		&stream->state_prop);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"Start",0,0,0700,
		owner_bus,audio_method_start,stream,&stream->start_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"Stop",0,0,0700,
		owner_bus,audio_method_stop,stream,&stream->stop_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"Prepare",0,0,0700,
		owner_bus,audio_method_prepare,stream,&stream->prepare_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"Drain",0,0,0700,
		owner_bus,audio_method_drain,stream,&stream->drain_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"Pause",0,0,0700,
		owner_bus,audio_method_pause,stream,&stream->pause_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"Suspend",0,0,0700,
		owner_bus,audio_method_suspend,stream,&stream->suspend_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"CloseStream",0,0,
		0700,owner_bus,audio_method_close,stream,&stream->close_m);
	if(r)goto fail;
	/* Listed before the watch, which can close it and take it off the list. */
	mutex_lock_uninterruptible(&audio_lock);
	stream->next=streams;
	streams=stream;
	mutex_unlock(&audio_lock);
	if(owner_bus){
		ipcbus_kwatch*watch=NULL;
		audio_stream_get(stream);       /* the watch's */
		r=ipcbus_kcall_watch_bus(call,audio_bus_gone,stream,&watch);
		if(r){
			audio_stream_put(stream);
			goto fail;
		}
		/* A close takes the watch it finds under the lock: one that ran already leaves it to us. */
		mutex_lock_uninterruptible(&stream->control);
		if(!stream->closing){
			stream->watch=watch;
			watch=NULL;
		}
		mutex_unlock(&stream->control);
		if(watch){
			ipcbus_kwatch_cancel(watch);
			audio_stream_put(stream);
		}
	}
	ipcbus_writer w;
	const void*data;
	size_t len=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,stream->path);
	ipcbus_write_key(&w,"buffer");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"status");ipcbus_write_fd(&w,1);
	ipcbus_write_key(&w,"buffer_size");ipcbus_write_int(&w,(int64_t)size);
	ipcbus_write_key(&w,"buffer_frames");ipcbus_write_int(&w,(int64_t)frames);
	ipcbus_write_key(&w,"frame_bytes");ipcbus_write_int(&w,
		(int64_t)frame_bytes);
	ipcbus_write_key(&w,"rate");ipcbus_write_int(&w,params.rate);
	ipcbus_write_key(&w,"channels");ipcbus_write_int(&w,params.channels);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	file*files[2]={stream->buffer_file,status_file};
	if(!r)r=ipcbus_kcall_reply_stage(call,data,len,files,2);
	ipcbus_writer_fini(&w);
	if(r)goto fail;
	stream->published=true;
	ipcbus_kcall_reply_commit(call);
	/* From the commit on the caller may close it, and the stream go. */
	file_unref(status_file);
	return 0;
fail:
	/* The file has a reference to the stream, and closes it with its last. */
	if(status_file){
		file_unref(status_file);
		return -r;
	}
	audio_stream_close(stream);
	audio_stream_put_owner(stream);
	return -r;
}

static int audio_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	audio_stream*stream=priv;
	const char*name="setup";
	(void)read;
	mutex_lock_uninterruptible(&stream->control);
	switch(stream->state){
		case AUX_AUDIO_PREPARED:name="prepared";break;
		case AUX_AUDIO_RUNNING:name="running";break;
		case AUX_AUDIO_XRUN:name="xrun";break;
		case AUX_AUDIO_DRAINING:name="draining";break;
		case AUX_AUDIO_PAUSED:name="paused";break;
		case AUX_AUDIO_SUSPENDED:name="suspended";break;
		case AUX_AUDIO_FAILED:name="failed";break;
		case AUX_AUDIO_CLOSED:name="closed";break;
		default:break;
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"state");ipcbus_write_string(w,name);
	ipcbus_write_key(w,"error");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
	mutex_unlock(&stream->control);
	return w->error;
}

static int audio_method_start(ipcbus_kcall*call,void*priv){
	audio_stream*stream=priv;
	if(!audio_caller_owns(call,stream))return -EACCES;
	int r=audio_stream_start(stream);
	return r?-r:audio_empty_reply(call);
}

static int audio_method_stop(ipcbus_kcall*call,void*priv){
	audio_stream*stream=priv;
	if(!audio_caller_owns(call,stream))return -EACCES;
	int r=audio_stream_stop(stream);
	return r?-r:audio_empty_reply(call);
}

static int audio_method_prepare(ipcbus_kcall*call,void*priv){
	audio_stream*stream=priv;
	if(!audio_caller_owns(call,stream))return -EACCES;
	int r=audio_stream_prepare(stream);
	return r?-r:audio_empty_reply(call);
}

static int audio_method_drain(ipcbus_kcall*call,void*priv){
	audio_stream*stream=priv;
	int r=0;
	if(!audio_caller_owns(call,stream))return -EACCES;
	mutex_lock_uninterruptible(&stream->control);
	if(stream->closing)r=ESHUTDOWN;
	else if(stream->endpoint->ops&&stream->endpoint->ops->drain)
		r=stream->endpoint->ops->drain(stream);
	mutex_unlock(&stream->control);
	if(r)return -r;
	audio_stream_status_update(stream,AUX_AUDIO_DRAINING);
	return audio_empty_reply(call);
}

static int audio_method_pause(ipcbus_kcall*call,void*priv){
	audio_stream*stream=priv;
	bool pause=true;
	int r=0;
	if(!audio_caller_owns(call,stream))return -EACCES;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(request.at)ipcbus_view_bool(request,&pause);
	mutex_lock_uninterruptible(&stream->control);
	if(stream->closing)r=ESHUTDOWN;
	mutex_unlock(&stream->control);
	if(r)return -r;
	audio_stream_status_update(stream,pause?AUX_AUDIO_PAUSED:
		AUX_AUDIO_RUNNING);
	return audio_empty_reply(call);
}

static int audio_method_suspend(ipcbus_kcall*call,void*priv){
	audio_stream*stream=priv;
	if(!audio_caller_owns(call,stream))return -EACCES;
	int r=audio_stream_suspend(stream);
	return r?-r:audio_empty_reply(call);
}

static int audio_method_close(ipcbus_kcall*call,void*priv){
	audio_stream*stream=priv;
	if(!audio_caller_owns(call,stream))return -EACCES;
	/* None left: it is closed, and its release waits for this call. */
	if(audio_stream_get_unless_zero(stream)){
		audio_stream_close(stream);
		audio_stream_put_owner(stream);
		audio_stream_put_from_method(stream);
	}
	return audio_empty_reply(call);
}

static int audio_controls_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	audio_card*card=priv;
	(void)read;
	ipcbus_write_array_begin(w);
	for(unsigned i=0;i<card->ncontrols;i++){
		const audio_control_desc*control=&card->controls[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"id");ipcbus_write_int(w,i);
		ipcbus_write_key(w,"name");ipcbus_write_string(w,control->name);
		ipcbus_write_key(w,"type");ipcbus_write_string(w,"int");
		ipcbus_write_key(w,"min");ipcbus_write_int(w,control->min);
		ipcbus_write_key(w,"max");ipcbus_write_int(w,control->max);
		ipcbus_write_key(w,"step");ipcbus_write_int(w,control->step);
		ipcbus_write_key(w,"default");ipcbus_write_int(w,control->value);
		ipcbus_write_key(w,"access");
		ipcbus_write_string(w,control->writable?"rw":"ro");
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

static int audio_control_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	audio_control_desc*control=priv;
	(void)read;
	return ipcbus_write_int(w,control->value);
}

static int audio_control_review(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,void*priv){
	audio_control_desc*control=priv;
	int64_t number;
	(void)prop;(void)sender;
	if(!ipcbus_view_int(value,&number))return EINVAL;
	if(number<control->min||number>control->max)return EINVAL;
	if(control->step>1&&(number-control->min)%control->step)return EINVAL;
	control->value=(int32_t)number;
	return 1;
}

static int audio_jacks_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	audio_card*card=priv;
	(void)read;
	mutex_lock_uninterruptible(&card->lock);
	ipcbus_write_map_begin(w);
	for(unsigned i=0;i<card->njacks;i++){
		audio_jack*jack=&card->jacks[i];
		ipcbus_write_key(w,jack->name);
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"type");ipcbus_write_string(w,jack->type);
		ipcbus_write_key(w,"endpoint");
		if(jack->endpoint[0])ipcbus_write_string(w,jack->endpoint);
		else ipcbus_write_null(w);
		ipcbus_write_key(w,"connected");
		ipcbus_write_bool(w,jack->connected);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_map_end(w);
	mutex_unlock(&card->lock);
	return w->error;
}

static void audio_card_event(audio_card*card,const char*type){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!card->events)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,type);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kchannel_send(card->events,data,len);
	ipcbus_writer_fini(&w);
}

int audio_card_jack_set(audio_card*card,unsigned index,bool connected){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r=0;
	if(!card||index>=card->njacks)return EINVAL;
	mutex_lock_uninterruptible(&card->lock);
	if(card->removing){r=ENODEV;goto out;}
	if(card->jacks[index].connected==connected)goto out;
	card->jacks[index].connected=connected;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,"JackChanged");
	ipcbus_write_key(&w,"jack");
	ipcbus_write_string(&w,card->jacks[index].name);
	ipcbus_write_key(&w,"connected");ipcbus_write_bool(&w,connected);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kchannel_send(card->events,data,len);
	ipcbus_writer_fini(&w);
out:
	mutex_unlock(&card->lock);
	return r;
}

static int audio_topology_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	audio_card*card=priv;
	(void)read;
	ipcbus_write_array_begin(w);
	for(unsigned i=0;i<card->nendpoints;i++){
		audio_endpoint*endpoint=&card->endpoints[i];
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"name");ipcbus_write_string(w,endpoint->name);
		ipcbus_write_key(w,"direction");
		ipcbus_write_string(w,endpoint->capture?"capture":"playback");
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

int audio_core_init(void){
	static const int64_t version=AUX_AUDIO_ABI_VERSION;
	ipcbus_writer value;
	const void*data;
	size_t len=0;
	int r;
	/* A second caller waits: returning before the names exist would report them absent. */
	mutex_lock_uninterruptible(&audio_init_lock);
	if(audio_ready){
		mutex_unlock(&audio_init_lock);
		return 0;
	}
	r=ipcbus_kproperty_create_lazy("/kernel/audio","Cards",
		IPCBUS_PROP_READONLY,0444,NULL,audio_registry_read,NULL,
		&audio_cards_prop);
	ipcbus_writer_init(&value,NULL,0);
	ipcbus_write_int(&value,version);
	if(!r){
		r=ipcbus_writer_finish(&value,&data,&len);
		if(!r)r=ipcbus_kproperty_create("/kernel/audio","Version",
			IPCBUS_PROP_READONLY,data,len,NULL,NULL,
			&audio_version_prop);
	}
	ipcbus_writer_fini(&value);
	if(!r)audio_ready=true;
	else{
		/* Left published, its name would fail every later attempt. */
		ipcbus_kproperty_destroy(audio_cards_prop);
		audio_cards_prop=NULL;
		log_error("audio: core init failed: %d",r);
	}
	mutex_unlock(&audio_init_lock);
	return r;
}

int audio_card_register(const audio_card_desc*desc,audio_card**out){
	audio_card*card;
	int r=0;
	if(out)*out=NULL;
	if(!desc||!desc->name||!desc->driver||!desc->model||
	   !desc->nendpoints||desc->nendpoints>AUDIO_MAX_ENDPOINTS||
	   desc->ncontrols>AUDIO_MAX_CONTROLS||!desc->endpoints||
	   desc->njacks>AUDIO_MAX_JACKS||(desc->njacks&&!desc->jacks))return EINVAL;
	if(strlen(desc->name)>=sizeof(card->id))return ENAMETOOLONG;
	r=audio_core_init();
	if(r)return r;
	if(!(card=zalloc(sizeof(*card))))return ENOMEM;
	card->refs=1;
	strlcpy(card->id,desc->name,sizeof(card->id));
	strlcpy(card->driver,desc->driver,sizeof(card->driver));
	strlcpy(card->model,desc->model,sizeof(card->model));
	strlcpy(card->components,desc->components?:"",
		sizeof(card->components));
	snprintf(card->path,sizeof(card->path),"/kernel/audio/%s",card->id);
	card->lock=(mutex)mutex_initiator("audio-card");
	for(unsigned i=0;i<desc->njacks;i++){
		const audio_jack_desc*source=&desc->jacks[i];
		audio_jack*jack=&card->jacks[i];
		if(!source->name||!source->name[0]||!source->type||
		   !source->type[0]||strlen(source->name)>=sizeof(jack->name)||
		   strlen(source->type)>=sizeof(jack->type)||
		   (source->endpoint&&strlen(source->endpoint)>=
		    sizeof(jack->endpoint))){r=EINVAL;goto fail;}
		for(unsigned j=0;j<i;j++)
			if(!strcmp(card->jacks[j].name,source->name)){
				r=EINVAL;goto fail;
			}
		strlcpy(jack->name,source->name,sizeof(jack->name));
		strlcpy(jack->type,source->type,sizeof(jack->type));
		if(source->endpoint)strlcpy(jack->endpoint,source->endpoint,
			sizeof(jack->endpoint));
		jack->connected=source->connected;
	}
	card->njacks=desc->njacks;
	for(unsigned i=0;i<desc->nendpoints;i++){
		const audio_endpoint_desc*source=&desc->endpoints[i];
		audio_endpoint*endpoint=&card->endpoints[i];
		if(!source->name||strlen(source->name)>=sizeof(endpoint->name)){
			r=EINVAL;
			goto fail;
		}
		endpoint->card=card;
		endpoint->capture=source->capture;
		endpoint->caps=source->caps;
		endpoint->ops=source->ops;
		endpoint->priv=source->priv;
		strlcpy(endpoint->name,source->name,sizeof(endpoint->name));
		snprintf(endpoint->path,sizeof(endpoint->path),"%s/%s",card->path,
			endpoint->name);
		if(i)card->endpoints[i-1].next=endpoint;
	}
	card->nendpoints=desc->nendpoints;
	card->ncontrols=desc->ncontrols;
	for(unsigned i=0;i<desc->ncontrols;i++){
		card->controls[i]=desc->controls[i];
		if(!card->controls[i].name||
		   strlen(card->controls[i].name)>44)r=EINVAL;
		card->control_values[i]=card->controls[i].value;
	}
	if(r)goto fail;
	r=ipcbus_kproperty_create_lazy(card->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,audio_info_read,card,
		&card->info_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(card->path,"Controls",
		IPCBUS_PROP_READONLY,0444,NULL,audio_controls_read,card,
		&card->controls_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(card->path,"Jacks",
		IPCBUS_PROP_READONLY,0444,NULL,audio_jacks_read,card,
		&card->jacks_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(card->path,"Topology",
		IPCBUS_PROP_READONLY,0444,NULL,audio_topology_read,card,
		&card->topology_prop);
	if(!r)r=ipcbus_kchannel_create(card->path,"Events",&card->events);
	for(unsigned i=0;i<card->ncontrols&&!r;i++){
		char path[192],name[32];
		snprintf(path,sizeof(path),"%s/Control",card->path);
		snprintf(name,sizeof(name),"%u",i);
		r=ipcbus_kproperty_create_lazy(path,name,
			card->controls[i].writable?IPCBUS_PROP_REVIEW:
			IPCBUS_PROP_READONLY,card->controls[i].writable?0664:0444,
			card->controls[i].writable?audio_control_review:NULL,
			audio_control_read,&card->controls[i],
			&card->control_props[i]);
	}
	for(unsigned i=0;i<card->nendpoints&&!r;i++){
		audio_endpoint*endpoint=&card->endpoints[i];
		r=ipcbus_kproperty_create_lazy(endpoint->path,"Capabilities",
			IPCBUS_PROP_READONLY,0444,NULL,audio_caps_read,endpoint,
			&endpoint->capabilities);
		if(!r)r=ipcbus_kmethod_create_group(endpoint->path,"OpenStream",0,0,
			0700,audio_open_stream,endpoint,&endpoint->open_m);
	}
	if(r)goto fail;
	mutex_lock_uninterruptible(&audio_lock);
	card->next=cards;
	cards=card;
	card->registered=true;
	mutex_unlock(&audio_lock);
	audio_card_event(card,"CardAdded");
	if(audio_alsa_card_add)audio_alsa_card_add(card);
	if(out)*out=card;
	return 0;
fail:
	audio_card_unregister(card);
	return r;
}

static void audio_card_free_props(audio_card*card){
	if(!card||card->props_freed)return;
	card->props_freed=true;
	ipcbus_kproperty_destroy(card->info_prop);
	ipcbus_kproperty_destroy(card->caps_prop);
	ipcbus_kproperty_destroy(card->controls_prop);
	ipcbus_kproperty_destroy(card->jacks_prop);
	ipcbus_kproperty_destroy(card->topology_prop);
	ipcbus_kchannel_destroy(card->events);
	card->info_prop=card->caps_prop=card->controls_prop=NULL;
	card->jacks_prop=card->topology_prop=NULL;
	card->events=NULL;
	for(unsigned i=0;i<card->ncontrols;i++){
		ipcbus_kproperty_destroy(card->control_props[i]);
		card->control_props[i]=NULL;
	}
	for(unsigned i=0;i<card->nendpoints;i++){
		ipcbus_kproperty_destroy(card->endpoints[i].capabilities);
		ipcbus_kmethod_destroy(card->endpoints[i].open_m);
		card->endpoints[i].capabilities=NULL;
		card->endpoints[i].open_m=NULL;
	}
}

void audio_card_unregister(audio_card*card){
	bool registered;
	if(!card)return;
	if(audio_alsa_card_remove)audio_alsa_card_remove(card);
	mutex_lock_uninterruptible(&audio_lock);
	for(audio_card**at=&cards;*at;at=&(*at)->next)
		if(*at==card){*at=card->next;break;}
	registered=card->registered;
	card->registered=false;
	mutex_lock_uninterruptible(&card->lock);
	card->removing=true;
	mutex_unlock(&card->lock);
	mutex_unlock(&audio_lock);
	if(registered)audio_card_event(card,"CardRemoved");
	audio_card_free_props(card);
	audio_card_put(card);
}

audio_card*audio_card_find(const char*name){
	audio_card*found=NULL;
	if(!name)return NULL;
	mutex_lock_uninterruptible(&audio_lock);
	for(audio_card*card=cards;card;card=card->next)
		if(!strcmp(card->id,name)){found=card;break;}
	mutex_unlock(&audio_lock);
	return found;
}

audio_endpoint*audio_endpoint_find(const char*card_name,const char*direction){
	audio_card*card=audio_card_find(card_name);
	bool capture;
	if(!card||!direction)return NULL;
	if(!strcmp(direction,"capture"))capture=true;
	else if(!strcmp(direction,"playback"))capture=false;
	else return NULL;
	for(unsigned i=0;i<card->nendpoints;i++)
		if(card->endpoints[i].capture==capture)return &card->endpoints[i];
	return NULL;
}

int audio_card_control_get(audio_card*card,unsigned id,int32_t*value){
	if(!card||!value||id>=card->ncontrols)return EINVAL;
	mutex_lock_uninterruptible(&card->lock);
	if(card->removing){
		mutex_unlock(&card->lock);
		return ENODEV;
	}
	*value=card->controls[id].value;
	mutex_unlock(&card->lock);
	return 0;
}

int audio_card_control_set(audio_card*card,unsigned id,int32_t value){
	ipcbus_writer w;
	const void*data;
	size_t len=0;
	int r=0;
	if(!card||id>=card->ncontrols)return EINVAL;
	mutex_lock_uninterruptible(&card->lock);
	if(card->removing){
		mutex_unlock(&card->lock);
		return ENODEV;
	}
	const audio_control_desc*control=&card->controls[id];
	if(value<control->min||value>control->max||
	   (control->step>1&&(value-control->min)%control->step)){
		mutex_unlock(&card->lock);
		return EINVAL;
	}
	card->controls[id].value=value;
	if(card->control_props[id]){
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_int(&w,value);
		r=ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=ipcbus_kproperty_set(card->control_props[id],data,len);
		ipcbus_writer_fini(&w);
	}
	mutex_unlock(&card->lock);
	return r;
}

static audio_stream*audio_stream_alloc(audio_endpoint*endpoint,
	const audio_params*params){
	audio_stream*stream;
	uint64_t frame_bytes=0,frames=0,size=0;
	int r=audio_validate_params(endpoint,params);
	if(r){
		errno=r;
		return NULL;
	}
	audio_frame_bytes(params->format,params->channels,&frame_bytes);
	frames=(uint64_t)params->period_frames*params->periods;
	size=frames*frame_bytes;
	stream=zalloc(sizeof(*stream));
	if(!stream){
		errno=ENOMEM;
		return NULL;
	}
	stream->refs=1;
	stream->endpoint=endpoint;
	stream->card=endpoint->card;
	audio_card_get(endpoint->card);
	stream->params=*params;
	stream->frame_bytes=frame_bytes;
	stream->buffer_frames=frames;
	stream->buffer_size=size;
	stream->state=AUX_AUDIO_SETUP;
	stream->stat_lock=spinlock_initiator;
	stream->wait=(wait_queue)wait_queue_initiator("audio-kernel-stream");
	mutex_init(&stream->control,"audio-kernel-stream");
	INIT_WORK(&stream->destroy_work,audio_stream_destroy);
	r=shmem_file_create(endpoint->capture?"audio-kernel-capture":
		"audio-kernel-playback",size,FILE_READ|FILE_WRITE,
		&stream->buffer_file);
	if(!r)r=shmem_file_create("audio-kernel-status",PAGE_SIZE,
		FILE_READ|FILE_WRITE,&stream->status_backing);
	if(!r)r=shmem_kmap(stream->buffer_file,0,size,true,
		&stream->buffer_map,(void**)&stream->buffer);
	if(!r)r=shmem_kmap(stream->status_backing,0,PAGE_SIZE,true,
		&stream->status_map,(void**)&stream->status);
	if(r){
		errno=r;
		audio_stream_put(stream);
		return NULL;
	}
	stream->status->appl_frames=0;
	stream->status->avail_min=1;
	audio_status_write(stream,AUX_AUDIO_SETUP);
	if(endpoint->ops&&endpoint->ops->open&&(r=endpoint->ops->open(stream))){
		audio_stream_put(stream);
		errno=r;
		return NULL;
	}
	stream->opened=true;
	return stream;
}

int audio_open_kernel(audio_endpoint*endpoint,const audio_params*params,
	audio_stream**out){
	audio_stream*stream;
	if(out)*out=NULL;
	if(!endpoint||!params||!out)return EINVAL;
	mutex_lock_uninterruptible(&audio_lock);
	if(stream_count>=AUDIO_MAX_STREAMS||
	   endpoint->streams>=AUDIO_STREAMS_PER_ENDPOINT){
		mutex_unlock(&audio_lock);
		return EBUSY;
	}
	stream_count++;
	endpoint->streams++;
	mutex_unlock(&audio_lock);
	stream=audio_stream_alloc(endpoint,params);
	if(!stream){
		mutex_lock_uninterruptible(&audio_lock);
		if(stream_count)stream_count--;
		if(endpoint->streams)endpoint->streams--;
		mutex_unlock(&audio_lock);
		return errno?:ENOMEM;
	}
	stream->counted=true;
	mutex_lock_uninterruptible(&audio_lock);
	stream->next=streams;
	streams=stream;
	mutex_unlock(&audio_lock);
	*out=stream;
	return 0;
}

REGISTER_IPCBUS_NAMESPACE(audio,"/kernel/audio",audio_core_init);
