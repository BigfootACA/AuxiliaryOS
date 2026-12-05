/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "mtaudio"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<stdio.h>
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
#include<kernel/tests/selftest.h>

#define MTAUDIO_RATE 48000U
#define MTAUDIO_LOOP_FRAMES 65536U
#define MTAUDIO_TICK_MS 5U
#define MTAUDIO_MAX_PERIOD_FRAMES 65536U
#define MTAUDIO_MAX_PERIODS 64U
#define MTAUDIO_MAX_STREAMS 8U
#define MTAUDIO_MAX_TICK_MS 1000U

typedef struct mtaudio_card mtaudio_card;
typedef struct mtaudio_stream mtaudio_stream;

struct mtaudio_stream{
	mtaudio_card*card;
	mtaudio_stream*next;
	bool capture,running,prepared;
	bool closing,destroyed,fd_counted;
	unsigned refs;
	uint64_t id;
	char path[192];
	file*buffer_file,*status_file,*status_backing;
	shmem_kmapping*buffer_map,*status_map;
	uint8_t*buffer;
	size_t buffer_size,buffer_frames;
	aux_audio_status*status;
	uint64_t consumed;
	uint64_t clock_ns,clock_frames,clock_rem,mono_ns;
	uint64_t last_tick_ns;
	uint32_t status_seq;
	uint32_t rate,channels;
	uint64_t owner_bus;
	pid_t owner_pid,owner_tgid;
	wait_queue wait;
	ipcbus_kproperty*state_prop;
	ipcbus_kmethod*start_m,*stop_m,*prepare_m,*drain_m,*close_m;
	work_struct destroy_work;
};

struct mtaudio_card{
	mutex lock;
	int32_t ppm;
	uint64_t next_stream;
	unsigned streams_count;
	uint8_t loop[MTAUDIO_LOOP_FRAMES*2*sizeof(int16_t)];
	uint64_t loop_write,loop_read;
	mtaudio_stream*streams;
	delayed_work tick;
	bool ticking;
	ipcbus_kproperty*ppm_prop;
};

typedef struct mtaudio_endpoint{
	mtaudio_card*card;
	bool capture;
	const char*name;
	ipcbus_kproperty*capabilities;
	ipcbus_kmethod*open_m;
}mtaudio_endpoint;

static mtaudio_card mtcard={
	.lock=mutex_initiator("mtaudio-card"),
};
static mtaudio_endpoint playback_endpoint={.card=&mtcard,.name="playback0"};
static mtaudio_endpoint capture_endpoint={.card=&mtcard,.capture=true,
	.name="capture0"};
static bool mtaudio_ready;
static ipcbus_kproperty*mtaudio_cards_property;
static ipcbus_kproperty*mtaudio_info_property,*mtaudio_version_property;

static int mtaudio_status_close(file*fo);
static uint32_t mtaudio_status_poll(file*fo,poll_table*table);
static int mtaudio_status_map(file*fo,uintptr_t*addr,off_t off,size_t len,
	file_flag flag);
static int mtaudio_status_map_user(file*fo,mm_struct*mm,uintn_t address,
	off_t offset,size_t length,uint32_t prot,uint32_t flags);
static int mtaudio_status_get_size(file*fo,size_t*size);
static file*mtaudio_status_mapped_from(file*fo);
static void mtaudio_stream_get(mtaudio_stream*stream);
static void mtaudio_stream_put(mtaudio_stream*stream);
static void mtaudio_stream_close(mtaudio_stream*stream);

static const file_operations mtaudio_status_ops={
	.close=mtaudio_status_close,.poll=mtaudio_status_poll,
	.map=mtaudio_status_map,.map_user=mtaudio_status_map_user,
	.get_size=mtaudio_status_get_size,
	.mapped_from=mtaudio_status_mapped_from,
};

static uint64_t mtaudio_frame_bytes(const mtaudio_stream*stream){
	return (uint64_t)stream->channels*sizeof(int16_t);
}

static void mtaudio_stream_get(mtaudio_stream*stream){
	if(stream)__atomic_add_fetch(&stream->refs,1,__ATOMIC_RELAXED);
}

static void mtaudio_stream_release(mtaudio_stream*stream){
	ipcbus_kproperty_destroy(stream->state_prop);
	ipcbus_kmethod_destroy(stream->start_m);
	ipcbus_kmethod_destroy(stream->stop_m);
	ipcbus_kmethod_destroy(stream->prepare_m);
	ipcbus_kmethod_destroy(stream->drain_m);
	ipcbus_kmethod_destroy(stream->close_m);
	stream->state_prop=NULL;
	stream->start_m=stream->stop_m=stream->prepare_m=NULL;
	stream->drain_m=stream->close_m=NULL;
	if(stream->status_map)shmem_kunmap(stream->status_map);
	if(stream->buffer_map)shmem_kunmap(stream->buffer_map);
	stream->status_map=stream->buffer_map=NULL;
	file_unref(stream->status_backing);
	file_unref(stream->buffer_file);
	stream->status_backing=stream->buffer_file=NULL;
}

static void mtaudio_stream_put(mtaudio_stream*stream){
	if(!stream)return;
	if(__atomic_sub_fetch(&stream->refs,1,__ATOMIC_ACQ_REL))return;
	mtaudio_stream_release(stream);
	free(stream);
}

static void mtaudio_stream_destroy(work_struct*work){
	mtaudio_stream*stream=container_of(work,mtaudio_stream,destroy_work);
	mtaudio_stream_release(stream);
	stream->destroyed=true;
	mtaudio_stream_put(stream);
}

static void mtaudio_stream_close(mtaudio_stream*stream){
	bool schedule=false,drop=false;
	if(!stream)return;
	mutex_lock_uninterruptible(&mtcard.lock);
	if(!stream->closing){
		stream->closing=true;
		for(mtaudio_stream**at=&mtcard.streams;*at;at=&(*at)->next)
			if(*at==stream){*at=stream->next;break;}
		if(stream->fd_counted){
			stream->fd_counted=false;
			if(mtcard.streams_count)mtcard.streams_count--;
		}
		mtaudio_stream_get(stream);
		schedule=true;
		drop=true;
	}
	mutex_unlock(&mtcard.lock);
	if(schedule)schedule_work(&stream->destroy_work);
	if(drop)mtaudio_stream_put(stream);
}

static void mtaudio_status_write(mtaudio_stream*stream,uint32_t state,
	uint64_t frames,uint64_t now){
	aux_audio_status*status=stream->status;
	uint32_t seq=stream->status_seq+1;
	__atomic_store_n(&status->seq,seq,__ATOMIC_RELEASE);
	__atomic_store_n(&status->state,state,__ATOMIC_RELAXED);
	__atomic_store_n(&status->hw_frames,frames,__ATOMIC_RELAXED);
	__atomic_store_n(&status->hw_mono_ns,now,__ATOMIC_RELAXED);
	__atomic_store_n(&status->link_frames,frames,__ATOMIC_RELAXED);
	__atomic_store_n(&status->link_mono_ns,now,__ATOMIC_RELAXED);
	__atomic_store_n(&status->delay_frames,0,__ATOMIC_RELAXED);
	__atomic_store_n(&status->seq,seq+1,__ATOMIC_RELEASE);
	stream->status_seq=seq+1;
}

static void mtaudio_ring_copy(uint8_t*dst,uint64_t dst_pos,
	uint64_t dst_frames,const uint8_t*src,uint64_t src_pos,
	uint64_t src_frames,uint64_t frames,uint64_t frame_bytes){
	while(frames){
		uint64_t dleft=dst_frames-(dst_pos%dst_frames);
		uint64_t sleft=src_frames-(src_pos%src_frames);
		uint64_t chunk=frames;
		if(chunk>dleft)chunk=dleft;
		if(chunk>sleft)chunk=sleft;
		memcpy(dst+(dst_pos%dst_frames)*frame_bytes,
			src+(src_pos%src_frames)*frame_bytes,chunk*frame_bytes);
		dst_pos+=chunk;
		src_pos+=chunk;
		frames-=chunk;
	}
}

static void mtaudio_loop_write(mtaudio_stream*stream,uint64_t frames){
	uint64_t frame_bytes=mtaudio_frame_bytes(stream);
	uint64_t capacity=MTAUDIO_LOOP_FRAMES;
	uint64_t appl=__atomic_load_n(&stream->status->appl_frames,
		__ATOMIC_ACQUIRE);
	uint64_t consumed=stream->consumed;
	if(appl<=consumed)return;
	uint64_t available=appl-consumed;
	if(available>stream->buffer_frames)available=stream->buffer_frames;
	uint64_t used=mtcard.loop_write-mtcard.loop_read;
	if(used>=capacity)return;
	uint64_t room=capacity-used;
	if(available>room)available=room;
	if(!available)return;
	uint64_t chunk=available<frames?available:frames;
	if(chunk>stream->buffer_frames)chunk=stream->buffer_frames;
	if(!chunk)return;
	mtaudio_ring_copy(mtcard.loop,mtcard.loop_write,capacity,stream->buffer,
		consumed,stream->buffer_frames,chunk,frame_bytes);
	stream->consumed+=chunk;
	mtcard.loop_write+=chunk;
}

static void mtaudio_loop_read(mtaudio_stream*stream,uint64_t frames){
	uint64_t frame_bytes=mtaudio_frame_bytes(stream);
	uint64_t capacity=MTAUDIO_LOOP_FRAMES;
	uint64_t available=mtcard.loop_write-mtcard.loop_read;
	uint64_t chunk=available<frames?available:frames;
	if(chunk>stream->buffer_frames)chunk=stream->buffer_frames;
	if(!chunk)return;
	mtaudio_ring_copy(stream->buffer,stream->consumed,stream->buffer_frames,
		mtcard.loop,mtcard.loop_read,capacity,chunk,frame_bytes);
	stream->consumed+=chunk;
	mtcard.loop_read+=chunk;
}

static uint64_t mtaudio_clock_advance(mtaudio_stream*stream,
	uint64_t elapsed_ms){
	if(elapsed_ms>MTAUDIO_MAX_TICK_MS)elapsed_ms=MTAUDIO_MAX_TICK_MS;
	uint64_t factor=1000000ULL+(uint64_t)(int64_t)mtcard.ppm;
	uint64_t elapsed_ns=elapsed_ms*factor;
	uint64_t number=elapsed_ns*stream->rate+stream->clock_rem;
	uint64_t frames=number/1000000000ULL;
	stream->clock_rem=number%1000000000ULL;
	stream->clock_ns+=elapsed_ns;
	stream->clock_frames+=frames;
	stream->mono_ns+=elapsed_ms*1000000ULL;
	return frames;
}

static bool mtaudio_any_running_locked(void){
	for(mtaudio_stream*stream=mtcard.streams;stream;stream=stream->next)
		if(stream->running)return true;
	return false;
}

static void mtaudio_schedule(mtaudio_card*card){
	if(!card->ticking){
		card->ticking=true;
		schedule_delayed_work(&card->tick,MTAUDIO_TICK_MS);
	}
}

static void mtaudio_tick(work_struct*work){
	delayed_work*dw=to_delayed_work(work);
	mtaudio_card*card=container_of(dw,mtaudio_card,tick);
	uint64_t now=timer_read_milliseconds();
	mutex_lock_uninterruptible(&card->lock);
	mtaudio_stream*stream=card->streams;
	while(stream){
		if(stream->running&&!stream->closing&&!stream->capture){
			uint64_t elapsed=now-stream->last_tick_ns;
			stream->last_tick_ns=now;
			uint64_t due=mtaudio_clock_advance(stream,elapsed);
			mtaudio_loop_write(stream,due);
			mtaudio_status_write(stream,AUX_AUDIO_RUNNING,
				stream->clock_frames,stream->mono_ns);
		}
		stream=stream->next;
	}
	stream=card->streams;
	while(stream){
		if(stream->running&&!stream->closing&&stream->capture){
			uint64_t elapsed=now-stream->last_tick_ns;
			stream->last_tick_ns=now;
			uint64_t due=mtaudio_clock_advance(stream,elapsed);
			mtaudio_loop_read(stream,due);
			mtaudio_status_write(stream,AUX_AUDIO_RUNNING,
				stream->clock_frames,stream->mono_ns);
		}
		stream=stream->next;
	}
	bool running=mtaudio_any_running_locked();
	card->ticking=running;
	for(stream=card->streams;stream;stream=stream->next)
		wait_queue_wake_all(&stream->wait);
	mutex_unlock(&card->lock);
	if(running)schedule_delayed_work(&card->tick,MTAUDIO_TICK_MS);
}

static int mtaudio_empty_reply(ipcbus_kcall*call){
	ipcbus_writer w;
	const void*data;
	size_t len;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	return r;
}

static bool mtaudio_caller_owns(ipcbus_kcall*call,mtaudio_stream*stream){
	uint64_t bus=ipcbus_kcall_bus(call);
	if(!stream->owner_bus)return !bus;
	if(bus!=stream->owner_bus)return false;
	pid_t pid=0,tgid=0,sid=0;
	ipcbus_kcall_sender(call,&pid,&tgid,&sid);
	return !stream->owner_pid||pid==stream->owner_pid||
		tgid==stream->owner_tgid;
}

static int mtaudio_state_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	mtaudio_stream*stream=priv;
	(void)read;
	mutex_lock_uninterruptible(&stream->card->lock);
	const char*name="setup";
	if(stream->running)name="running";
	else if(stream->prepared)name="prepared";
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"state");ipcbus_write_string(w,name);
	ipcbus_write_key(w,"error");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
	mutex_unlock(&stream->card->lock);
	return w->error;
}

static int mtaudio_start(ipcbus_kcall*call,void*priv){
	mtaudio_stream*stream=priv;
	if(!mtaudio_caller_owns(call,stream))return -EACCES;
	uint64_t now=timer_read_milliseconds();
	mutex_lock_uninterruptible(&stream->card->lock);
	if(stream->closing){
		mutex_unlock(&stream->card->lock);
		return -ESHUTDOWN;
	}
	stream->running=true;
	stream->prepared=true;
	stream->last_tick_ns=now;
	mtaudio_status_write(stream,AUX_AUDIO_RUNNING,stream->clock_frames,
		stream->mono_ns);
	mtaudio_schedule(stream->card);
	mutex_unlock(&stream->card->lock);
	return mtaudio_empty_reply(call);
}

static int mtaudio_stop(ipcbus_kcall*call,void*priv){
	mtaudio_stream*stream=priv;
	if(!mtaudio_caller_owns(call,stream))return -EACCES;
	mutex_lock_uninterruptible(&stream->card->lock);
	stream->running=false;
	mtaudio_status_write(stream,AUX_AUDIO_PREPARED,stream->clock_frames,
		stream->mono_ns);
	mutex_unlock(&stream->card->lock);
	wait_queue_wake_all(&stream->wait);
	return mtaudio_empty_reply(call);
}

static int mtaudio_prepare(ipcbus_kcall*call,void*priv){
	mtaudio_stream*stream=priv;
	if(!mtaudio_caller_owns(call,stream))return -EACCES;
	mutex_lock_uninterruptible(&stream->card->lock);
	stream->running=false;
	stream->prepared=true;
	stream->consumed=0;
	stream->clock_ns=0;
	stream->clock_frames=0;
	stream->clock_rem=0;
	stream->last_tick_ns=timer_read_milliseconds();
	stream->mono_ns=stream->last_tick_ns*1000000ULL;
	mtaudio_status_write(stream,AUX_AUDIO_PREPARED,0,stream->mono_ns);
	mutex_unlock(&stream->card->lock);
	return mtaudio_empty_reply(call);
}

static int mtaudio_drain(ipcbus_kcall*call,void*priv){
	mtaudio_stream*stream=priv;
	if(!mtaudio_caller_owns(call,stream))return -EACCES;
	mutex_lock_uninterruptible(&stream->card->lock);
	mtaudio_status_write(stream,AUX_AUDIO_DRAINING,stream->clock_frames,
		stream->mono_ns);
	mutex_unlock(&stream->card->lock);
	return mtaudio_empty_reply(call);
}

static int mtaudio_close_stream(ipcbus_kcall*call,void*priv){
	mtaudio_stream*stream=priv;
	if(!mtaudio_caller_owns(call,stream))return -EACCES;
	mtaudio_stream_close(stream);
	return mtaudio_empty_reply(call);
}

static int mtaudio_status_close(file*fo){
	mtaudio_stream*stream=fo->private;
	fo->private=NULL;
	if(stream){
		mtaudio_stream_close(stream);
		mtaudio_stream_put(stream);
	}
	return 0;
}

static uint32_t mtaudio_status_poll(file*fo,poll_table*table){
	mtaudio_stream*stream=fo->private;
	if(!stream||stream->closing)return POLLERR;
	poll_wait_key(fo,&stream->wait,table,POLLIN);
	mutex_lock_uninterruptible(&mtcard.lock);
	bool running=stream->running&&!stream->closing;
	mutex_unlock(&mtcard.lock);
	return running?POLLIN:0;
}

static int mtaudio_status_map(file*fo,uintptr_t*addr,off_t off,size_t len,
	file_flag flag){
	mtaudio_stream*stream=fo->private;
	return stream&&!stream->closing?
		file_map(stream->status_backing,addr,off,len,flag):EINVAL;
}

static int mtaudio_status_map_user(file*fo,mm_struct*mm,uintn_t address,
	off_t offset,size_t length,uint32_t prot,uint32_t flags){
	mtaudio_stream*stream=fo->private;
	if(!stream||stream->closing||!stream->status_backing->ops||
	   !stream->status_backing->ops->map_user)return EINVAL;
	return stream->status_backing->ops->map_user(stream->status_backing,mm,
		address,offset,length,prot,flags);
}

static int mtaudio_status_get_size(file*fo,size_t*size){
	mtaudio_stream*stream=fo->private;
	if(!stream||stream->closing||!size)return EINVAL;
	*size=PAGE_SIZE;
	return 0;
}

static file*mtaudio_status_mapped_from(file*fo){
	mtaudio_stream*stream=fo->private;
	return stream&&!stream->closing?stream->status_backing:NULL;
}

static int mtaudio_parse_int(ipcbus_view map,const char*name,
	int64_t*value,int64_t fallback){
	ipcbus_view view=ipcbus_view_get(map,name);
	if(!view.at)return *value=fallback,0;
	return ipcbus_view_int(view,value)?0:EINVAL;
}

static int mtaudio_open(ipcbus_kcall*call,void*priv){
	mtaudio_endpoint*endpoint=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	const char*format=ipcbus_view_string(ipcbus_view_get(request,"format"),
		NULL);
	int64_t rate=MTAUDIO_RATE,channels=2,period=1024,periods=4;
	int r=mtaudio_parse_int(request,"rate",&rate,MTAUDIO_RATE);
	if(!r)r=mtaudio_parse_int(request,"channels",&channels,2);
	if(!r)r=mtaudio_parse_int(request,"period_frames",&period,1024);
	if(!r)r=mtaudio_parse_int(request,"periods",&periods,4);
	if(r)return -r;
	if(format&&strcmp(format,"s16le"))return -EINVAL;
	if(rate<8000||rate>192000||channels<1||channels>2||period<16||
	   period>MTAUDIO_MAX_PERIOD_FRAMES||periods<1||
	   periods>MTAUDIO_MAX_PERIODS)return -EINVAL;
	size_t frames=(size_t)period*periods;
	size_t frame_bytes=(size_t)channels*sizeof(int16_t);
	size_t size=frames*frame_bytes;
	if(size<PAGE_SIZE)size=PAGE_SIZE;
	uint64_t owner_bus=ipcbus_kcall_bus(call);
	pid_t owner_pid=0,owner_tgid=0,owner_sid=0;
	ipcbus_kcall_sender(call,&owner_pid,&owner_tgid,&owner_sid);
	mutex_lock_uninterruptible(&mtcard.lock);
	if(mtcard.streams_count>=MTAUDIO_MAX_STREAMS)r=EBUSY;
	else mtcard.streams_count++;
	mutex_unlock(&mtcard.lock);
	if(r)return -r;
	mtaudio_stream*stream=zalloc(sizeof(*stream));
	if(!stream){
		mutex_lock_uninterruptible(&mtcard.lock);
		if(mtcard.streams_count)mtcard.streams_count--;
		mutex_unlock(&mtcard.lock);
		return -ENOMEM;
	}
	stream->refs=1;
	stream->fd_counted=true;
	stream->card=endpoint->card;
	stream->capture=endpoint->capture;
	stream->owner_bus=owner_bus;
	stream->owner_pid=owner_pid;
	stream->owner_tgid=owner_tgid;
	stream->rate=(uint32_t)rate;
	stream->channels=(uint32_t)channels;
	stream->buffer_frames=frames;
	stream->buffer_size=size;
	stream->wait=(wait_queue)wait_queue_initiator("mtaudio-poll");
	INIT_WORK(&stream->destroy_work,mtaudio_stream_destroy);
	r=shmem_file_create(endpoint->capture?"mtaudio-capture":"mtaudio-playback",
		size,FILE_READ|FILE_WRITE,&stream->buffer_file);
	if(!r)r=shmem_file_create("mtaudio-status",PAGE_SIZE,
		FILE_READ|FILE_WRITE,&stream->status_backing);
	if(!r)r=shmem_kmap(stream->buffer_file,0,size,true,
		&stream->buffer_map,(void**)&stream->buffer);
	if(!r)r=shmem_kmap(stream->status_backing,0,PAGE_SIZE,true,
		&stream->status_map,(void**)&stream->status);
	if(r)goto fail;
	stream->status_file=file_new();
	if(!stream->status_file){r=ENOMEM;goto fail;}
	stream->status_file->ops=&mtaudio_status_ops;
	stream->status_file->private=stream;
	stream->status_file->type=FILE_NORMAL;
	stream->status_file->mode=S_IRUSR|S_IWUSR;
	stream->status_file->flags=FILE_READ|FILE_WRITE;
	strlcpy(stream->status_file->name,"mtaudio-status",
		sizeof(stream->status_file->name));
	mtaudio_stream_get(stream);
	mutex_lock_uninterruptible(&stream->card->lock);
	stream->id=++stream->card->next_stream;
	mutex_unlock(&stream->card->lock);
	snprintf(stream->path,sizeof(stream->path),
		"/kernel/audio/mtaudio0/%s/streams/%llu",endpoint->name,
		(unsigned long long)stream->id);
	r=ipcbus_kproperty_create_lazy_bus(stream->path,"State",
		IPCBUS_PROP_READONLY,0444,owner_bus,NULL,mtaudio_state_read,stream,
		&stream->state_prop);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"Start",0,0,0700,
		owner_bus,mtaudio_start,stream,&stream->start_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"Stop",0,0,0700,
		owner_bus,mtaudio_stop,stream,&stream->stop_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"Prepare",0,0,0700,
		owner_bus,mtaudio_prepare,stream,&stream->prepare_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"Drain",0,0,0700,
		owner_bus,mtaudio_drain,stream,&stream->drain_m);
	if(!r)r=ipcbus_kmethod_create_group_bus(stream->path,"CloseStream",0,0,
		0700,owner_bus,mtaudio_close_stream,stream,&stream->close_m);
	if(r)goto fail;
	mutex_lock_uninterruptible(&stream->card->lock);
	stream->next=stream->card->streams;
	stream->card->streams=stream;
	mutex_unlock(&stream->card->lock);
	ipcbus_writer w;
	const void*data;
	size_t len=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,stream->path);
	ipcbus_write_key(&w,"buffer");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"status");ipcbus_write_fd(&w,1);
	ipcbus_write_key(&w,"buffer_size");ipcbus_write_int(&w,(int64_t)size);
	ipcbus_write_key(&w,"buffer_frames");
	ipcbus_write_int(&w,(int64_t)frames);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	file*files[2]={stream->buffer_file,stream->status_file};
	if(!r)r=ipcbus_kcall_reply_stage(call,data,len,files,2);
	ipcbus_writer_fini(&w);
	if(r)goto fail;
	ipcbus_kcall_reply_commit(call);
	file_unref(stream->status_file);
	stream->status_file=NULL;
	return 0;
fail:
	if(stream->status_file){
		file_unref(stream->status_file);
		stream->status_file=NULL;
	}
	mtaudio_stream_close(stream);
	return -r;
}

static int mtaudio_caps_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	mtaudio_endpoint*endpoint=priv;
	(void)read;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"formats");
	ipcbus_write_array_begin(w);ipcbus_write_string(w,"s16le");
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"rate_min");ipcbus_write_int(w,8000);
	ipcbus_write_key(w,"rate_max");ipcbus_write_int(w,192000);
	ipcbus_write_key(w,"channels");ipcbus_write_int(w,2);
	ipcbus_write_key(w,"period_bytes_min");ipcbus_write_int(w,32);
	ipcbus_write_key(w,"period_bytes_max");
	ipcbus_write_int(w,MTAUDIO_MAX_PERIOD_FRAMES*4);
	ipcbus_write_key(w,"periods_min");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"periods_max");ipcbus_write_int(w,MTAUDIO_MAX_PERIODS);
	ipcbus_write_key(w,"mmap");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"direction");
	ipcbus_write_string(w,endpoint->capture?"capture":"playback");
	ipcbus_write_map_end(w);
	return w->error;
}

static int mtaudio_info_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"driver");ipcbus_write_string(w,"mtaudio");
	ipcbus_write_key(w,"name");ipcbus_write_string(w,"mtaudio loopback");
	ipcbus_write_key(w,"components");
	ipcbus_write_array_begin(w);
	ipcbus_write_string(w,"playback0");ipcbus_write_string(w,"capture0");
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int mtaudio_cards_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_array_begin(w);
	if(mtaudio_ready)ipcbus_write_string(w,"/kernel/audio/mtaudio0");
	ipcbus_write_array_end(w);
	return w->error;
}

static int mtaudio_ppm_review(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,void*priv){
	(void)prop;(void)sender;
	mtaudio_card*card=priv;
	int64_t ppm=0;
	if(!ipcbus_view_int(value,&ppm)||ppm< -1000||ppm>1000)return -EINVAL;
	mutex_lock_uninterruptible(&card->lock);
	card->ppm=(int32_t)ppm;
	mutex_unlock(&card->lock);
	return 1;
}

static int mtaudio_audio_init(void){
	static const int64_t version=AUX_AUDIO_ABI_VERSION;
	ipcbus_writer value;
	const void*value_data;
	size_t value_len=0;
	if(mtaudio_ready)return 0;
	unsigned step=1;
	int r=ipcbus_kproperty_create_lazy("/kernel/audio","Cards",
		IPCBUS_PROP_READONLY,0444,NULL,mtaudio_cards_read,NULL,
		&mtaudio_cards_property);
	if(!r)step=2,r=ipcbus_kproperty_create_lazy("/kernel/audio/mtaudio0","Info",
		IPCBUS_PROP_READONLY,0444,NULL,mtaudio_info_read,NULL,
		&mtaudio_info_property);
	if(!r)step=3,r=ipcbus_kproperty_create_lazy("/kernel/audio/mtaudio0/playback0",
		"Capabilities",IPCBUS_PROP_READONLY,0444,NULL,mtaudio_caps_read,
		&playback_endpoint,&playback_endpoint.capabilities);
	if(!r)step=4,r=ipcbus_kproperty_create_lazy("/kernel/audio/mtaudio0/capture0",
		"Capabilities",IPCBUS_PROP_READONLY,0444,NULL,mtaudio_caps_read,
		&capture_endpoint,&capture_endpoint.capabilities);
	if(!r)step=5,r=ipcbus_kmethod_create_group("/kernel/audio/mtaudio0/playback0",
		"OpenStream",0,0,0700,mtaudio_open,&playback_endpoint,
		&playback_endpoint.open_m);
	if(!r)step=6,r=ipcbus_kmethod_create_group("/kernel/audio/mtaudio0/capture0",
		"OpenStream",0,0,0700,mtaudio_open,&capture_endpoint,
		&capture_endpoint.open_m);
	ipcbus_writer_init(&value,NULL,0);
	ipcbus_write_int(&value,0);
	if(!r)r=ipcbus_writer_finish(&value,&value_data,&value_len);
	if(!r)step=7,r=ipcbus_kproperty_create_mode("/kernel/audio/mtaudio0/Control",
		"ppm",IPCBUS_PROP_REVIEW,0644,value_data,value_len,
		mtaudio_ppm_review,&mtcard,&mtcard.ppm_prop);
	ipcbus_writer_fini(&value);
	ipcbus_writer_init(&value,NULL,0);
	ipcbus_write_int(&value,version);
	if(!r)r=ipcbus_writer_finish(&value,&value_data,&value_len);
	if(!r)step=8,r=ipcbus_kproperty_create_mode("/kernel/audio","Version",
		IPCBUS_PROP_READONLY,0444,value_data,value_len,NULL,NULL,
		&mtaudio_version_property);
	ipcbus_writer_fini(&value);
	if(!r){
		delayed_work_init(&mtcard.tick,mtaudio_tick);
		mtaudio_ready=true;
	}
	if(r)log_error("mtaudio: init step %u failed: %d",step,r);
	return r;
}

REGISTER_IPCBUS_NAMESPACE(audio,"/kernel/audio",mtaudio_audio_init);

#ifdef CONFIG_SELFTEST
static unsigned mtaudio_passed,mtaudio_failed;

static bool mtaudio_check(bool good,const char*message){
	if(good)mtaudio_passed++;
	else{mtaudio_failed++;log_error("FAIL: mtaudio: %s",message);}
	return good;
}

typedef struct mtaudio_test_stream{
	mtaudio_stream*stream;
	file*buffer_file,*status_file;
}mtaudio_test_stream;

static int mtaudio_open_test_stream(ipcbus_kconn*conn,
	mtaudio_endpoint*endpoint,uint64_t period,uint64_t periods,
	mtaudio_test_stream*out){
	static uint8_t reply[1024];
	static ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"format");ipcbus_write_string(&writer,"s16le");
	ipcbus_write_key(&writer,"rate");ipcbus_write_int(&writer,MTAUDIO_RATE);
	ipcbus_write_key(&writer,"channels");ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"period_frames");
	ipcbus_write_int(&writer,(int64_t)period);
	ipcbus_write_key(&writer,"periods");ipcbus_write_int(&writer,
		(int64_t)periods);
	ipcbus_write_map_end(&writer);
	const void*data;
	size_t len=0,out_len=0;
	int32_t status=0;
	ipcbus_khandle handles[2];
	size_t nhandles=0;
	int r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(conn,endpoint->capture?
		"/kernel/audio/mtaudio0/capture0":
		"/kernel/audio/mtaudio0/playback0","OpenStream",data,len,NULL,0,
		reply,sizeof(reply),&out_len,&status,0,handles,2,&nhandles);
	ipcbus_writer_fini(&writer);
	if(r||status||nhandles!=2)return r?:status?:EIO;
	ipcbus_view root=ipcbus_view_root(reply,out_len,NULL);
	const char*path=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	mtaudio_stream*stream=NULL;
	mutex_lock_uninterruptible(&mtcard.lock);
	for(mtaudio_stream*at=mtcard.streams;at;at=at->next)
		if(path&&!strcmp(path,at->path)){stream=at;break;}
	mutex_unlock(&mtcard.lock);
	if(!stream){
		for(size_t i=0;i<nhandles;i++)file_unref(handles[i].file);
		return EIO;
	}
	*out=(mtaudio_test_stream){.stream=stream,
		.buffer_file=handles[0].file,.status_file=handles[1].file};
	return 0;
}

static int mtaudio_call_action(ipcbus_kconn*conn,const char*path,
	const char*name){
	static uint8_t reply[128];
	ipcbus_writer writer;
	const void*data;
	size_t len=0;
	int32_t status=0;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);ipcbus_write_map_end(&writer);
	int r=ipcbus_writer_finish(&writer,&data,&len);
	if(!r)r=ipcbus_kconn_call(conn,path,name,data,len,reply,sizeof(reply),
		&len,&status,0);
	ipcbus_writer_fini(&writer);
	int result=r?:status;
	if(result)log_error("mtaudio: %s %s failed: r=%d status=%d",path,name,r,
		status);
	return result;
}

static bool mtaudio_test_linked(mtaudio_stream*stream){
	bool found=false;
	mutex_lock_uninterruptible(&mtcard.lock);
	for(mtaudio_stream*at=mtcard.streams;at;at=at->next)
		if(at==stream){found=true;break;}
	mutex_unlock(&mtcard.lock);
	return found;
}

static void mtaudio_close_test_stream(ipcbus_kconn*conn,
	mtaudio_test_stream*test){
	if(test->stream)mtaudio_call_action(conn,test->stream->path,
		"CloseStream");
	file_unref(test->status_file);
	file_unref(test->buffer_file);
	*test=(mtaudio_test_stream){0};
}

static void mtaudio_snapshot(mtaudio_stream*stream,uint64_t*frames,
	uint64_t*mono_ns){
	for(;;){
		uint32_t before=__atomic_load_n(&stream->status->seq,
			__ATOMIC_ACQUIRE);
		if(before&1)continue;
		uint64_t f=__atomic_load_n(&stream->status->hw_frames,
			__ATOMIC_RELAXED);
		uint64_t n=__atomic_load_n(&stream->status->hw_mono_ns,
			__ATOMIC_RELAXED);
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
		uint32_t after=__atomic_load_n(&stream->status->seq,
			__ATOMIC_RELAXED);
		if(before!=after)continue;
		*frames=f;*mono_ns=n;
		return;
	}
}

static unsigned mtaudio_test_streams(void){
	unsigned count=0;
	mutex_lock_uninterruptible(&mtcard.lock);
	for(mtaudio_stream*at=mtcard.streams;at;at=at->next)count++;
	mutex_unlock(&mtcard.lock);
	return count;
}

static int mtaudio_bounds_test(void){
	mtaudio_stream stream={0};
	aux_audio_status status={0};
	mtaudio_stream loop_stream={0};
	aux_audio_status loop_status={0};
	mtaudio_stream capture_stream={0};
	aux_audio_status capture_status={0};
	uint8_t buffer[512];
	uint8_t playback_buffer[64];
	static uint8_t capture_buffer[4096+1024];
	int16_t*frames=(int16_t*)buffer;
	int16_t*playback_frames=(int16_t*)playback_buffer;
	stream.channels=1;
	stream.buffer_frames=16;
	stream.buffer_size=sizeof(buffer);
	stream.buffer=buffer;
	stream.status=&status;
	memset(buffer,0x11,sizeof(buffer));
	frames[16]=0x5a5a;
	status.appl_frames=UINT64_MAX;
	mtcard.loop_read=mtcard.loop_write=0;
	mtaudio_loop_write(&stream,128);
	bool playback=stream.consumed<=stream.buffer_frames&&
		mtcard.loop_write<=stream.buffer_frames&&frames[16]==0x5a5a;
	stream.consumed=0;
	status.appl_frames=0;
	memset(buffer,0x11,sizeof(buffer));
	frames[16]=0x5a5a;
	mtcard.loop_read=0;
	mtcard.loop_write=128;
	for(uint64_t i=0;i<128;i++)((int16_t*)mtcard.loop)[i]=0x2323;
	mtaudio_loop_read(&stream,128);
	bool capture=stream.consumed<=stream.buffer_frames&&frames[16]==0x5a5a;
	mtcard.loop_read=mtcard.loop_write=0;
	bool basic=mtaudio_check(playback&&capture,
		"userspace counters cannot move PCM beyond the stream buffer");
	memset(playback_buffer,0x5a,sizeof(playback_buffer));
	for(size_t i=0;i<sizeof(playback_buffer)/sizeof(*playback_frames);i++)
		playback_frames[i]=(int16_t)(i+1);
	for(size_t i=0;i<sizeof(mtcard.loop)/sizeof(int16_t);i++)
		((int16_t*)mtcard.loop)[i]=0x3333;
	loop_stream.channels=2;
	loop_stream.buffer_frames=16;
	loop_stream.buffer_size=sizeof(playback_buffer);
	loop_stream.buffer=playback_buffer;
	loop_stream.status=&loop_status;
	loop_stream.consumed=2;
	loop_status.appl_frames=18;
	mtcard.loop_read=65009;
	mtcard.loop_write=65521;
	mtaudio_loop_write(&loop_stream,128);
	bool loop_wrap=mtaudio_check(loop_stream.consumed==18&&
		mtcard.loop_write==65537&&mtcard.loop_read==65009&&
		((int16_t*)mtcard.loop)[0]==playback_frames[2]&&
		((int16_t*)mtcard.loop)[1]==playback_frames[3]&&
		((int16_t*)mtcard.loop)[65535*2]==playback_frames[0]&&
		((int16_t*)mtcard.loop)[65535*2+1]==playback_frames[1],
		"playback loop wrap stays inside the global loop ring");
	mtcard.loop_read=mtcard.loop_write=0;
	capture_stream.channels=2;
	capture_stream.buffer_frames=1024;
	capture_stream.buffer_size=4096;
	capture_stream.buffer=capture_buffer;
	capture_stream.status=&capture_status;
	capture_stream.consumed=100;
	memset(capture_buffer,0xa5,sizeof(capture_buffer));
	mtcard.loop_read=65486;
	mtcard.loop_write=65486+1024;
	mtaudio_loop_read(&capture_stream,1024);
	bool canary=true;
	for(size_t i=4096;i<sizeof(capture_buffer);i++)
		if(capture_buffer[i]!=0xa5)canary=false;
	bool capture_wrap=mtaudio_check(capture_stream.consumed==1124&&
		mtcard.loop_read==66510&&canary,
		"capture loop wrap stays inside the PCM buffer");
	mtcard.loop_read=mtcard.loop_write=0;
	return basic&&loop_wrap&&capture_wrap?0:EIO;
}

static int mtaudio_lifecycle_test(ipcbus_kconn*owner,ipcbus_kconn*other){
	enum{MTAUDIO_TEST_LIMIT=8};
	mtaudio_test_stream streams[MTAUDIO_TEST_LIMIT+1]={0};
	unsigned opened=0;
	int r=0;
	for(unsigned i=0;i<ARRAY_SIZE(streams);i++){
		r=mtaudio_open_test_stream(owner,&playback_endpoint,16,1,
			&streams[i]);
		if(r)break;
		opened++;
	}
	bool limited=opened==MTAUDIO_TEST_LIMIT&&r==-EBUSY;
	mtaudio_check(limited,"the stream limit rejects the next OpenStream");
	for(unsigned i=0;i<opened;i++)
		mtaudio_close_test_stream(owner,&streams[i]);
	for(unsigned i=0;i<1000&&mtaudio_test_streams();i++)task_msleep(1);
	r=mtaudio_open_test_stream(owner,&playback_endpoint,16,1,&streams[0]);
	bool owner_ok=!r;
	if(!r){
		int denied=mtaudio_call_action(other,streams[0].stream->path,
			"Start");
		owner_ok=denied&&mtaudio_call_action(owner,
			streams[0].stream->path,"Start")==0;
		owner_ok=owner_ok&&mtaudio_call_action(other,
			streams[0].stream->path,"CloseStream")!=0;
		owner_ok=owner_ok&&mtaudio_call_action(owner,
			streams[0].stream->path,"CloseStream")==0;
		for(unsigned i=0;i<1000&&mtaudio_test_linked(streams[0].stream);i++)
			task_msleep(1);
		owner_ok=owner_ok&&!mtaudio_test_linked(streams[0].stream);
		file_unref(streams[0].status_file);
		file_unref(streams[0].buffer_file);
		streams[0]=(mtaudio_test_stream){0};
	}
	r=mtaudio_open_test_stream(owner,&capture_endpoint,16,1,&streams[1]);
	bool fd_close=!r;
	if(!r){
		file_unref(streams[1].status_file);
		file_unref(streams[1].buffer_file);
		streams[1]=(mtaudio_test_stream){0};
		for(unsigned i=0;i<1000&&mtaudio_test_streams();i++)task_msleep(1);
		fd_close=mtaudio_test_streams()==0;
	}
	mtaudio_check(owner_ok,
		"CloseStream and owner credentials isolate one stream");
	mtaudio_check(fd_close,"closing the status fd tears the stream down");
	return limited&&owner_ok&&fd_close?0:EIO;
}

static int mtaudio_selftest(void){
	ipcbus_kconn*owner=NULL,*other=NULL;
	mtaudio_test_stream playback={0},capture={0};
	int r=mtaudio_audio_init();
	if(!mtaudio_check(!r,"publish the loopback card")){
		log_error("mtaudio: init returned %d",r);
		goto out;
	}
	if(!mtaudio_check(!ipcbus_kconn_create(0,&owner)&&
		!ipcbus_kconn_create(0,&other),"create owner buses"))goto out;
	mtaudio_bounds_test();
	mtaudio_lifecycle_test(owner,other);
	r=mtaudio_open_test_stream(owner,&playback_endpoint,4096,8,&playback);
	if(!mtaudio_check(!r&&playback.stream,"open a playback stream"))goto out;
	r=mtaudio_open_test_stream(owner,&capture_endpoint,4096,8,&capture);
	if(!mtaudio_check(!r&&capture.stream,"open a capture stream"))goto out;
	for(uint64_t i=0;i<playback.stream->buffer_frames;i++)
		((int16_t*)playback.stream->buffer)[i]=(int16_t)(i*17+1000);
	__atomic_store_n(&playback.stream->status->appl_frames,
		playback.stream->buffer_frames,__ATOMIC_RELEASE);
	r=mtaudio_call_action(owner,playback.stream->path,"Start");
	if(!mtaudio_check(!r,"start playback"))goto out;
	task_msleep(20);
	r=mtaudio_call_action(owner,capture.stream->path,"Start");
	if(!mtaudio_check(!r,"start capture after the loop has samples"))goto out;
	task_msleep(50);
	mtaudio_call_action(owner,capture.stream->path,"Stop");
	mtaudio_call_action(owner,playback.stream->path,"Stop");
	bool samples=true;
	for(unsigned i=0;i<480;i++)
		if(((int16_t*)capture.stream->buffer)[i]!=
		   ((int16_t*)playback.stream->buffer)[i])samples=false;
	if(!samples)log_info("mtaudio: samples p=%d,%d,%d c=%d,%d,%d "
		"loop=%llu/%llu frames=%llu/%llu",
		((int16_t*)playback.stream->buffer)[0],
		((int16_t*)playback.stream->buffer)[1],
		((int16_t*)playback.stream->buffer)[2],
		((int16_t*)capture.stream->buffer)[0],
		((int16_t*)capture.stream->buffer)[1],
		((int16_t*)capture.stream->buffer)[2],
		(unsigned long long)mtcard.loop_read,
		(unsigned long long)mtcard.loop_write,
		(unsigned long long)playback.stream->consumed,
		(unsigned long long)capture.stream->consumed);
	mtaudio_check(samples,"capture reads back the playback samples");
	mtaudio_check(__atomic_load_n(&playback.stream->status->hw_frames,
		__ATOMIC_ACQUIRE)>0,"the playback hardware clock advances");
	mtaudio_call_action(owner,playback.stream->path,"Prepare");
	__atomic_store_n(&playback.stream->status->appl_frames,0,__ATOMIC_RELEASE);
	mutex_lock_uninterruptible(&mtcard.lock);
	mtcard.ppm=100;
	mutex_unlock(&mtcard.lock);
	__atomic_store_n(&playback.stream->status->appl_frames,
		playback.stream->buffer_frames,__ATOMIC_RELEASE);
	mtaudio_call_action(owner,playback.stream->path,"Start");
	task_msleep(20);
	uint64_t first_frames=0,first_ns=0;
	mtaudio_snapshot(playback.stream,&first_frames,&first_ns);
	/* One frame of floor error must stay below 5 ppm at 48 kHz. */
	task_msleep(5000);
	uint64_t last_frames=0,last_ns=0;
	mtaudio_snapshot(playback.stream,&last_frames,&last_ns);
	mtaudio_call_action(owner,playback.stream->path,"Stop");
	double measured=last_ns>first_ns?
		(double)(last_frames-first_frames)*1000000000.0/
		(double)(last_ns-first_ns)/(double)MTAUDIO_RATE-1.0:0.0;
	if(!(measured>0.000095&&measured<0.000105))
		log_info("mtaudio: ppm first=%llu/%llu last=%llu/%llu "
			"measured=%d ppm",(unsigned long long)first_frames,
			(unsigned long long)first_ns,
			(unsigned long long)last_frames,
			(unsigned long long)last_ns,(int)(measured*1000000.0));
	mtaudio_check(measured>0.000095&&measured<0.000105,
		"the +100 ppm clock is measured within 5 ppm");
out:
	if(owner){
		if(capture.stream)mtaudio_close_test_stream(owner,&capture);
		if(playback.stream)mtaudio_close_test_stream(owner,&playback);
		for(unsigned i=0;i<1000&&mtaudio_test_streams();i++)task_msleep(1);
	}
	ipcbus_kconn_destroy(owner);
	ipcbus_kconn_destroy(other);
	log_info("mtaudio self test: %u passed, %u failed",mtaudio_passed,
		mtaudio_failed);
	return mtaudio_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mtaudio,"mtaudio",
	"loopback PCM and ppm audio clock",mtaudio_selftest,SELFTEST_DEFAULT);
#endif
