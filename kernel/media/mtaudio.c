// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "mtaudio"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/media/audio.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/task/syscall.h>
#include<kernel/task/task-api.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>

#define MTAUDIO_RATE 48000U
#define MTAUDIO_LOOP_FRAMES 65536U
#define MTAUDIO_TICK_MS 5U
#define MTAUDIO_MAX_TICK_MS 1000U
#define MTAUDIO_MAX_PERIOD_FRAMES 65536U
#define MTAUDIO_MAX_PERIODS 16U

typedef struct mtaudio_card mtaudio_card;
typedef struct mtaudio_conn mtaudio_conn;

struct mtaudio_conn{
	mtaudio_card*card;
	audio_stream*stream;
	mtaudio_conn*next;
	uint64_t last_tick_ms;
	uint64_t buffer_pos;
	uint64_t clock_ns,clock_frames,clock_rem,mono_ns;
	bool running;
};

enum mtaudio_control{
	MTAUDIO_CONTROL_VOLUME,
	MTAUDIO_CONTROL_PPM,
};

struct mtaudio_card{
	mutex lock;
	uint8_t loop[MTAUDIO_LOOP_FRAMES*2*sizeof(int16_t)];
	uint64_t loop_write,loop_read;
	unsigned loop_frame_bytes;
	mtaudio_conn*streams;
	delayed_work tick;
	bool ticking,ready;
	audio_card*card;
};

static mtaudio_card mtcard={
	.lock=mutex_initiator("mtaudio-card"),
};

static const audio_control_desc mtaudio_controls[]={
	{
		.name="Playback Volume",
		.min=0,.max=100,.step=1,.value=80,
		.writable=true,
	},
	{
		.name="Clock PPM",
		.min=-1000,.max=1000,.step=1,.value=0,
		.writable=true,
	},
};

static const struct audio_endpoint_ops mtaudio_endpoint_ops;

static const audio_endpoint_desc mtaudio_endpoints[]={
	{
		.name="playback0",
		.caps={
			.formats=AUDIO_FORMAT_S16LE,
			.rate_min=8000,.rate_max=192000,
			.channels_min=1,.channels_max=2,
			.period_frames_min=16,
			.period_frames_max=MTAUDIO_MAX_PERIOD_FRAMES,
			.periods_min=1,.periods_max=MTAUDIO_MAX_PERIODS,
			.fifo_frames=MTAUDIO_LOOP_FRAMES,
			.mmap=true,
		},
		.ops=&mtaudio_endpoint_ops,
		.priv=&mtcard,
	},
	{
		.name="capture0",
		.capture=true,
		.caps={
			.formats=AUDIO_FORMAT_S16LE,
			.rate_min=8000,.rate_max=192000,
			.channels_min=1,.channels_max=2,
			.period_frames_min=16,
			.period_frames_max=MTAUDIO_MAX_PERIOD_FRAMES,
			.periods_min=1,.periods_max=MTAUDIO_MAX_PERIODS,
			.fifo_frames=MTAUDIO_LOOP_FRAMES,
			.mmap=true,
		},
		.ops=&mtaudio_endpoint_ops,
		.priv=&mtcard,
	},
};

static const audio_card_desc mtaudio_card_desc={
	.name="mtaudio0",
	.driver="mtaudio",
	.model="loopback audio",
	.components="playback0 capture0",
	.controls=mtaudio_controls,
	.ncontrols=ARRAY_SIZE(mtaudio_controls),
	.endpoints=mtaudio_endpoints,
	.nendpoints=ARRAY_SIZE(mtaudio_endpoints),
};

static uint64_t mtaudio_clock_advance(mtaudio_conn*conn,uint64_t elapsed_ms){
	int32_t ppm=0;
	uint64_t factor;
	uint64_t elapsed_ns;
	uint64_t number;
	uint64_t frames;
	(void)audio_card_control_get(conn->card->card,MTAUDIO_CONTROL_PPM,
		&ppm);
	if(elapsed_ms>MTAUDIO_MAX_TICK_MS)elapsed_ms=MTAUDIO_MAX_TICK_MS;
	factor=1000000ULL+(uint64_t)ppm;
	elapsed_ns=elapsed_ms*factor;
	if(elapsed_ns>UINT64_MAX/conn->stream->params.rate)
		elapsed_ns=UINT64_MAX/conn->stream->params.rate;
	number=elapsed_ns*conn->stream->params.rate+conn->clock_rem;
	frames=number/1000000000ULL;
	conn->clock_rem=number%1000000000ULL;
	conn->clock_ns+=elapsed_ns;
	conn->clock_frames+=frames;
	conn->mono_ns+=elapsed_ms*1000000ULL;
	return frames;
}

static void mtaudio_loop_write(mtaudio_conn*conn,uint64_t frames){
	audio_stream*stream=conn->stream;
	uint64_t frame_bytes=stream->frame_bytes;
	uint64_t capacity=MTAUDIO_LOOP_FRAMES;
	uint64_t used=mtcard.loop_write>mtcard.loop_read?
		mtcard.loop_write-mtcard.loop_read:0;
	uint64_t room=used>=capacity?0:capacity-used;
	uint64_t appl=__atomic_load_n(&stream->status->appl_frames,
		__ATOMIC_ACQUIRE);
	uint64_t available=appl>conn->buffer_pos?appl-conn->buffer_pos:0;
	uint64_t copy=MIN(frames,MIN(available,room));
	uint64_t position=conn->buffer_pos;
	uint64_t written=0;
	while(written<copy){
		uint64_t offset=(mtcard.loop_write+written)%capacity;
		uint64_t chunk=MIN(copy-written,capacity-offset);
		audio_stream_copy_out(stream,mtcard.loop+offset*frame_bytes,
			position+written,chunk);
		written+=chunk;
	}
	mtcard.loop_write+=copy;
	conn->buffer_pos+=copy;
}

static void mtaudio_zero_stream(audio_stream*stream,uint64_t position,
	uint64_t frames,uint64_t frame_bytes){
	while(frames){
		uint64_t offset=position%stream->buffer_frames;
		uint64_t chunk=MIN(frames,stream->buffer_frames-offset);
		memzero(stream->buffer+offset*frame_bytes,chunk*frame_bytes);
		position+=chunk;
		frames-=chunk;
	}
}

static void mtaudio_loop_read(mtaudio_conn*conn,uint64_t frames){
	audio_stream*stream=conn->stream;
	uint64_t frame_bytes=stream->frame_bytes;
	uint64_t capacity=MTAUDIO_LOOP_FRAMES;
	uint64_t available=mtcard.loop_write>mtcard.loop_read?
		mtcard.loop_write-mtcard.loop_read:0;
	uint64_t copy=MIN(frames,available);
	uint64_t position=conn->buffer_pos;
	uint64_t read=0;
	while(read<copy){
		uint64_t offset=(mtcard.loop_read+read)%capacity;
		uint64_t chunk=MIN(copy-read,capacity-offset);
		audio_stream_copy_in(stream,position+read,
			mtcard.loop+offset*frame_bytes,chunk);
		read+=chunk;
	}
	if(copy<frames)mtaudio_zero_stream(stream,position+copy,
		frames-copy,frame_bytes);
	mtcard.loop_read+=copy;
	conn->buffer_pos+=frames;
}

static bool mtaudio_any_running_locked(void){
	for(mtaudio_conn*conn=mtcard.streams;conn;conn=conn->next)
		if(conn->running)return true;
	return false;
}

static void mtaudio_schedule(void){
	if(!mtcard.ticking){
		mtcard.ticking=true;
		schedule_delayed_work(&mtcard.tick,MTAUDIO_TICK_MS);
	}
}

static void mtaudio_tick(work_struct*work){
	delayed_work*dw=to_delayed_work(work);
	mtaudio_card*card=container_of(dw,mtaudio_card,tick);
	uint64_t now=timer_read_milliseconds();
	mutex_lock_uninterruptible(&card->lock);
	for(mtaudio_conn*conn=card->streams;conn;conn=conn->next){
		audio_stream*stream=conn->stream;
		uint64_t elapsed,frames;
		if(!conn->running||stream->closing)continue;
		elapsed=now-conn->last_tick_ms;
		if(!elapsed)continue;
		conn->last_tick_ms=now;
		frames=mtaudio_clock_advance(conn,elapsed);
		if(!frames)continue;
		if(stream->endpoint->capture)mtaudio_loop_read(conn,frames);
		else mtaudio_loop_write(conn,frames);
		audio_stream_advance_at(stream,frames,conn->mono_ns);
	}
	bool running=mtaudio_any_running_locked();
	card->ticking=running;
	mutex_unlock(&card->lock);
	if(running)schedule_delayed_work(&card->tick,MTAUDIO_TICK_MS);
}

static int mtaudio_open(audio_stream*stream){
	mtaudio_conn*conn=zalloc(sizeof(*conn));
	if(!conn)return ENOMEM;
	conn->card=stream->endpoint->priv;
	conn->stream=stream;
	stream->priv=conn;
	mutex_lock_uninterruptible(&conn->card->lock);
	if(!conn->card->streams){
		conn->card->loop_read=0;
		conn->card->loop_write=0;
		conn->card->loop_frame_bytes=stream->frame_bytes;
	}else if(conn->card->loop_frame_bytes!=stream->frame_bytes){
		mutex_unlock(&conn->card->lock);
		free(conn);
		stream->priv=NULL;
		return EBUSY;
	}
	conn->next=conn->card->streams;
	conn->card->streams=conn;
	mutex_unlock(&conn->card->lock);
	return 0;
}

static int mtaudio_start(audio_stream*stream){
	mtaudio_conn*conn=stream->priv;
	if(!conn)return EINVAL;
	mutex_lock_uninterruptible(&conn->card->lock);
	conn->running=true;
	conn->last_tick_ms=timer_read_milliseconds();
	mtaudio_schedule();
	mutex_unlock(&conn->card->lock);
	return 0;
}

static int mtaudio_stop(audio_stream*stream){
	mtaudio_conn*conn=stream->priv;
	if(!conn)return EINVAL;
	mutex_lock_uninterruptible(&conn->card->lock);
	conn->running=false;
	mutex_unlock(&conn->card->lock);
	return 0;
}

static int mtaudio_prepare(audio_stream*stream){
	mtaudio_conn*conn=stream->priv;
	if(!conn)return EINVAL;
	mutex_lock_uninterruptible(&conn->card->lock);
	conn->running=false;
	conn->clock_ns=0;
	conn->clock_frames=0;
	conn->clock_rem=0;
	conn->buffer_pos=0;
	conn->mono_ns=timer_read_milliseconds()*1000000ULL;
	conn->last_tick_ms=timer_read_milliseconds();
	mutex_unlock(&conn->card->lock);
	return 0;
}

static int mtaudio_drain(audio_stream*stream){
	(void)stream;
	return 0;
}

static int mtaudio_suspend(audio_stream*stream){
	return mtaudio_stop(stream);
}

static void mtaudio_close(audio_stream*stream){
	mtaudio_conn*conn=stream?stream->priv:NULL;
	if(!conn)return;
	mutex_lock_uninterruptible(&conn->card->lock);
	for(mtaudio_conn**at=&conn->card->streams;*at;at=&(*at)->next)
		if(*at==conn){*at=conn->next;break;}
	if(!conn->card->streams)conn->card->loop_frame_bytes=0;
	conn->running=false;
	mutex_unlock(&conn->card->lock);
	stream->priv=NULL;
	free(conn);
}

static const struct audio_endpoint_ops mtaudio_endpoint_ops={
	.open=mtaudio_open,
	.start=mtaudio_start,
	.stop=mtaudio_stop,
	.prepare=mtaudio_prepare,
	.drain=mtaudio_drain,
	.suspend=mtaudio_suspend,
	.close=mtaudio_close,
};

static int mtaudio_init(void){
	int r;
	if(mtcard.ready)return 0;
	delayed_work_init(&mtcard.tick,mtaudio_tick);
	r=audio_card_register(&mtaudio_card_desc,&mtcard.card);
	if(r)return r;
	mtcard.ready=true;
	return 0;
}

static void mtaudio_task_init(void){
	int r=mtaudio_init();
	if(r)log_error("mtaudio: init failed: %d",r);
}
REGISTER_TASK_INIT(mtaudio_task_init);

#ifdef CONFIG_SELFTEST
static unsigned mtaudio_passed,mtaudio_failed;

static bool mtaudio_check(bool good,const char*message){
	if(good)mtaudio_passed++;
	else{
		mtaudio_failed++;
		log_error("FAIL: mtaudio: %s",message);
	}
	return good;
}

static void mtaudio_jack_test(void){
	const audio_jack_desc jack={
		.name="headphone",.type="headphone",.connected=false,
	};
	audio_card_desc desc=mtaudio_card_desc;
	audio_card*card=NULL;
	ipcbus_kconn*bus=NULL;
	ipcbus_ksub*sub=NULL;
	struct ipcbus_recv_ent event;
	uint64_t buffer[128];
	size_t len=0,count=0;
	bool connected=false;
	ipcbus_view root,entry;
	int r;
	r=ipcbus_kproperty_get(mtcard.card->path,"Jacks",buffer,
		sizeof(buffer),&len,NULL);
	root=ipcbus_view_root(buffer,len,NULL);
	mtaudio_check(!r&&ipcbus_view_type(root)==IPCBUS_TYPE_MAP&&
		!ipcbus_view_count(root),"a card without jacks has no jacks");
	desc.name="mtaudio-jack-test";
	desc.jacks=&jack;
	desc.njacks=1;
	r=ipcbus_kconn_create(65536,&bus);
	if(!r)r=ipcbus_kconn_subscribe(bus,"/kernel/audio/mtaudio-jack-test",
		"Events",1,&sub);
	if(!mtaudio_check(!r,"subscribe to jack events"))goto out;
	r=audio_card_register(&desc,&card);
	if(!mtaudio_check(!r&&card,"register a card with a jack"))goto out;
	r=ipcbus_kconn_recv(bus,NULL,0,&event,1,0,&count);
	if(!mtaudio_check(!r&&count==1&&event.type==IPCBUS_MSG_UP,
	   "observe the jack event channel"))goto out;
	r=ipcbus_kconn_recv(bus,NULL,0,&event,1,0,&count);
	root=count?ipcbus_kconn_value(bus,&event):(ipcbus_view){0};
	const char*type=ipcbus_view_string(ipcbus_view_get(root,"type"),NULL);
	mtaudio_check(!r&&count==1&&type&&!strcmp(type,"CardAdded"),
		"card registration emits an event after publication");
	if(count){
		uint32_t handle=event.handle;
		(void)ipcbus_kconn_recv(bus,&handle,1,NULL,0,0,&count);
	}
	r=ipcbus_kproperty_get("/kernel/audio","Cards",buffer,sizeof(buffer),
		&len,NULL);
	root=ipcbus_view_root(buffer,len,NULL);
	bool found=false;
	for(size_t i=0;i<ipcbus_view_count(root);i++){
		const char*path=ipcbus_view_string(ipcbus_view_at(root,i),NULL);
		if(path&&!strcmp(path,card->path))found=true;
	}
	mtaudio_check(!r&&found,"the announced card is already enumerable");
	r=audio_card_jack_set(card,0,true);
	mtaudio_check(!r,"connect a jack");
	r=ipcbus_kproperty_get(card->path,"Jacks",buffer,sizeof(buffer),
		&len,NULL);
	root=ipcbus_view_root(buffer,len,NULL);
	entry=ipcbus_view_get(root,"headphone");
	mtaudio_check(!r&&ipcbus_view_bool(ipcbus_view_get(entry,"connected"),
		&connected)&&connected,"jack property reflects connection");
	mtaudio_check(ipcbus_view_type(ipcbus_view_get(entry,"endpoint"))==
		IPCBUS_TYPE_NULL,"an unknown jack endpoint is explicit");
	r=ipcbus_kconn_recv(bus,NULL,0,&event,1,0,&count);
	root=count?ipcbus_kconn_value(bus,&event):(ipcbus_view){0};
	type=ipcbus_view_string(ipcbus_view_get(root,"type"),NULL);
	mtaudio_check(!r&&count==1&&type&&!strcmp(type,"JackChanged"),
		"jack connection emits an event");
	if(count){
		uint32_t handle=event.handle;
		(void)ipcbus_kconn_recv(bus,&handle,1,NULL,0,0,&count);
	}
	r=audio_card_jack_set(card,0,true);
	mtaudio_check(!r&&ipcbus_kconn_recv(bus,NULL,0,&event,1,0,&count)==EAGAIN,
		"an unchanged jack does not emit an event");
	(void)audio_card_jack_set(card,0,false);
	r=ipcbus_kproperty_get(card->path,"Jacks",buffer,sizeof(buffer),
		&len,NULL);
	root=ipcbus_view_root(buffer,len,NULL);
	entry=ipcbus_view_get(root,"headphone");
	mtaudio_check(!r&&ipcbus_view_bool(ipcbus_view_get(entry,"connected"),
		&connected)&&!connected,"jack property reflects disconnection");
	mtaudio_check(audio_card_jack_set(card,1,true)==EINVAL,
		"reject an invalid jack index");
	r=ipcbus_kconn_recv(bus,NULL,0,&event,1,0,&count);
	mtaudio_check(!r&&count==1&&event.type==IPCBUS_MSG_EVENT,
		"jack disconnection emits an event");
	if(count){
		uint32_t handle=event.handle;
		(void)ipcbus_kconn_recv(bus,&handle,1,NULL,0,0,&count);
	}
	audio_card_unregister(card);
	card=NULL;
	r=ipcbus_kconn_recv(bus,NULL,0,&event,1,0,&count);
	root=count?ipcbus_kconn_value(bus,&event):(ipcbus_view){0};
	type=ipcbus_view_string(ipcbus_view_get(root,"type"),NULL);
	mtaudio_check(!r&&count==1&&type&&!strcmp(type,"CardRemoved"),
		"card removal emits an event after unpublishing");
out:
	if(bus)ipcbus_kconn_destroy(bus);
	audio_card_unregister(card);
}

static void mtaudio_snapshot(audio_stream*stream,uint64_t*frames,
	uint64_t*mono_ns){
	unsigned long flags=spinlock_lock_irqsave(&stream->stat_lock);
	*frames=stream->hw_frames;
	*mono_ns=stream->status->hw_mono_ns;
	spinlock_unlock_irqrestore(&stream->stat_lock,flags);
}

static bool mtaudio_bounds_test(void){
	audio_endpoint*playback=audio_endpoint_find("mtaudio0","playback");
	audio_endpoint*capture=audio_endpoint_find("mtaudio0","capture");
	audio_stream*stream=NULL;
	audio_params params={
		.format=AUDIO_FORMAT_S16LE,
		.rate=48000,.channels=2,
		.period_frames=1024,.periods=4,
	};
	bool good=playback&&capture;
	params.rate=400000;
	good=good&&audio_open_kernel(playback,&params,&stream)==EINVAL&&!stream;
	params.rate=48000;
	params.channels=AUX_AUDIO_MAX_CHANNELS+1;
	good=good&&audio_open_kernel(playback,&params,&stream)==EINVAL&&!stream;
	params.channels=2;
	params.period_frames=0;
	good=good&&audio_open_kernel(playback,&params,&stream)==EINVAL&&!stream;
	params.period_frames=1024;
	params.periods=AUX_AUDIO_MAX_PERIODS+1;
	good=good&&audio_open_kernel(playback,&params,&stream)==EINVAL&&!stream;
	params.periods=4;
	params.channels=1;
	good=good&&audio_open_kernel(playback,&params,&stream)==0&&stream;
	if(stream){
		audio_stream*mismatch=NULL;
		params.channels=2;
		good=good&&audio_open_kernel(capture,&params,&mismatch)==EBUSY&&
			!mismatch;
		params.channels=1;
		audio_stream_close(stream);
		audio_stream_put(stream);
	}
	return mtaudio_check(good,"invalid stream bounds are refused");
}

static bool mtaudio_open_fail_test(void){
	audio_endpoint*playback=audio_endpoint_find("mtaudio0","playback");
	audio_stream*stream=NULL;
	ipcbus_kconn*conn=NULL;
	audio_params params={
		.format=AUDIO_FORMAT_S16LE,
		.rate=48000,.channels=1,
		.period_frames=1024,.periods=4,
	};
	char reply[8];
	unsigned streams=playback?__atomic_load_n(&playback->streams,
		__ATOMIC_ACQUIRE):0;
	bool good=playback&&!ipcbus_kconn_create(0,&conn);
	for(unsigned i=0;good&&i<4;i++){
		ipcbus_writer w;
		const void*data;
		size_t len=0,reply_len=0;
		int status=0,r;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"format");ipcbus_write_string(&w,"s16le");
		ipcbus_write_key(&w,"rate");ipcbus_write_int(&w,48000);
		ipcbus_write_key(&w,"channels");ipcbus_write_int(&w,1);
		ipcbus_write_key(&w,"period_frames");ipcbus_write_int(&w,1024);
		ipcbus_write_key(&w,"periods");ipcbus_write_int(&w,4);
		ipcbus_write_map_end(&w);
		r=ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=ipcbus_kconn_call(conn,
			"/kernel/audio/mtaudio0/playback0","OpenStream",
			data,len,reply,sizeof(reply),&reply_len,&status,2000);
		ipcbus_writer_fini(&w);
		good=good&&(r<0||status<0);
	}
	if(conn)ipcbus_kconn_destroy(conn);
	/* A failed open gives its place back once the close work has run. */
	if(good)selftest_wait_while(__atomic_load_n(&playback->streams,
		__ATOMIC_ACQUIRE)>streams)task_msleep(1);
	if(good){
		good=audio_open_kernel(playback,&params,&stream)==0&&stream;
		if(stream){
			audio_stream_close(stream);
			audio_stream_put(stream);
		}
	}
	return good;
}

/* A user's OpenStream, with a close of its status file forced in at one point of the other way it closes. */
typedef struct mtaudio_race{
	audio_endpoint*endpoint;
	unsigned stage;
	unsigned streams_at_hook;
	file*status;
	intn_t result;
	completion done;
}mtaudio_race;

static mtaudio_race race;

static void mtaudio_race_hook(unsigned stage){
	if(stage!=race.stage)return;
	audio_stream_test_hook=NULL;
	file_unref(race.status);
	/* The stream's destroy work runs, and drops its reference. */
	flush_workqueue(system_wq);
	race.streams_at_hook=__atomic_load_n(&race.endpoint->streams,__ATOMIC_ACQUIRE);
	__atomic_store_n(&race.status,NULL,__ATOMIC_RELEASE);
}

/* One method of path as the user in mm calls it over bus, returning up to nfds descriptors: what the call returned. */
static intn_t mtaudio_user_call(
	mm_struct*mm,int bus,const char*path,const char*name,const void*data,size_t len,uint32_t nfds,
	struct ipcbus_call_args*args
){
	const uintn_t base=0x52000000;
	*args=(struct ipcbus_call_args){
		.path=base,.name=base+256,.data=base+512,.len=(uint32_t)len,
		.reply=base+PAGE_SIZE,.reply_cap=512,.reply_fds=base+2048,.reply_fds_cap=nfds,
	};
	if(mm_copy_to_user(mm,base,path,strlen(path)+1)||mm_copy_to_user(mm,base+256,name,strlen(name)+1)||
	   mm_copy_to_user(mm,base+512,data,len)||mm_copy_to_user(mm,base+1024,args,sizeof(*args)))return -EFAULT;
	intn_t result=syscall_dispatch(SYS_ipcbus_call,(uintn_t)bus,base+1024,0,0,0,0);
	if(!result&&!mm_copy_from_user(mm,args,base+1024,sizeof(*args)))result=args->status;
	return result;
}

static intn_t mtaudio_race_run(mm_struct*mm){
	static ipcbus_writer writer;
	static uint8_t reply[512];
	static const uint8_t empty[]={};
	const uintn_t base=0x52000000;
	struct ipcbus_call_args args;
	const void*data;
	size_t len=0;
	int fds[2]={-1,-1};
	if(mm_map_area(mm,base,2*PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,NULL,0))return -ENOMEM;
	int bus=(int)syscall_dispatch(SYS_ipcbus_create,0,0,0,0,0,0);
	if(bus<0)return bus;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"channels");ipcbus_write_int(&writer,1);
	ipcbus_write_map_end(&writer);
	intn_t result=ipcbus_writer_finish(&writer,&data,&len)?-ENOMEM:
		mtaudio_user_call(mm,bus,"/kernel/audio/mtaudio0/playback0","OpenStream",data,len,2,&args);
	ipcbus_writer_fini(&writer);
	if(!result&&(args.reply_len>sizeof(reply)||mm_copy_from_user(mm,reply,base+PAGE_SIZE,args.reply_len)||
	   mm_copy_from_user(mm,fds,base+2048,sizeof(fds))))result=-EFAULT;
	const char*path=result?NULL:
		ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(reply,args.reply_len,NULL),"path"),NULL);
	if(!path||!(race.status=fd_get(fds[1]))){
		fd_close(bus);
		return result?:-ENOENT;
	}
	fd_close(fds[1]);
	audio_stream_test_hook=mtaudio_race_hook;
	if(race.stage==AUDIO_TEST_BUS_GONE){
		fd_close(bus);
		selftest_wait_while(__atomic_load_n(&race.status,__ATOMIC_ACQUIRE))task_msleep(1);
		return 0;
	}
	result=mtaudio_user_call(mm,bus,path,"CloseStream",empty,sizeof(empty),0,&args);
	audio_stream_test_hook=NULL;
	fd_close(bus);
	return result;
}

static int mtaudio_race_worker(void*priv){
	task*caller=task_current();
	mm_struct*old_mm=caller->mm,*mm=mm_new();
	fd_table*old_files=caller->files,*table=fdtable_new();
	(void)priv;
	race.result=-ENOMEM;
	if(mm&&table){
		caller->mm=mm;
		caller->files=table;
		race.result=mtaudio_race_run(mm);
		caller->mm=old_mm;
		caller->files=old_files;
	}
	if(table)fdtable_unref(table);
	if(mm)mm_unref(mm);
	complete(&race.done);
	return 0;
}

static void mtaudio_close_race_test(unsigned stage){
	audio_endpoint*playback=audio_endpoint_find("mtaudio0","playback");
	/* Earlier tests' streams give their places back as their destroy work runs. */
	flush_workqueue(system_wq);
	unsigned streams=__atomic_load_n(&playback->streams,__ATOMIC_ACQUIRE);
	race=(mtaudio_race){.endpoint=playback,.stage=stage};
	completion_init(&race.done,"mtaudio-race");
	task*worker=task_create_kernel("mtaudio-race",mtaudio_race_worker,NULL);
	if(!mtaudio_check(worker&&!task_start(worker),"start a stream's user"))return;
	/* A CloseStream that waits for itself stays, with its stream. */
	if(!mtaudio_check(!wait_for_completion_timeout(&race.done,5000),
	   "CloseStream returns when the status file closes during it"))return;
	mtaudio_check(!race.result&&!race.status,"the stream opens and the race runs");
	if(stage==AUDIO_TEST_BUS_GONE)
		mtaudio_check(race.streams_at_hook==streams+1,"a stream its owner's bus is closing stays until that is done");
	selftest_wait_while(__atomic_load_n(&playback->streams,__ATOMIC_ACQUIRE)>streams)task_msleep(1);
}

static int mtaudio_selftest(void){
	audio_endpoint*playback_endpoint=audio_endpoint_find("mtaudio0",
		"playback");
	audio_endpoint*capture_endpoint=audio_endpoint_find("mtaudio0",
		"capture");
	audio_stream *playback=NULL,*capture=NULL;
	audio_params params={
		.format=AUDIO_FORMAT_S16LE,
		.rate=MTAUDIO_RATE,.channels=1,
		.period_frames=4096,.periods=8,
	};
	int r=mtaudio_init();
	if(!mtaudio_check(!r&&playback_endpoint&&capture_endpoint,
	   "publish the loopback card"))goto out;
	mtaudio_jack_test();
	mtaudio_bounds_test();
	mtaudio_check(mtaudio_open_fail_test(),
		"failed OpenStream keeps the card alive");
	mtaudio_close_race_test(AUDIO_TEST_BUS_GONE);
	mtaudio_close_race_test(AUDIO_TEST_OWNER_DROP);
	r=audio_open_kernel(playback_endpoint,&params,&playback);
	if(!mtaudio_check(!r&&playback,"open a playback stream"))goto out;
	r=audio_open_kernel(capture_endpoint,&params,&capture);
	if(!mtaudio_check(!r&&capture,"open a capture stream"))goto out;
	for(uint64_t i=0;i<playback->buffer_frames;i++)
		((int16_t*)playback->buffer)[i]=(int16_t)(i*17+1000);
	__atomic_store_n(&playback->status->appl_frames,
		playback->buffer_frames,__ATOMIC_RELEASE);
	r=audio_stream_start(playback);
	if(!mtaudio_check(!r,"start playback"))goto out;
	task_msleep(20);
	__atomic_store_n(&capture->status->appl_frames,0,__ATOMIC_RELEASE);
	r=audio_stream_start(capture);
	if(!mtaudio_check(!r,"start capture after the loop has samples"))goto out;
	task_msleep(50);
	audio_stream_stop(capture);
	audio_stream_stop(playback);
	bool samples=true;
	for(unsigned i=0;i<480;i++)
		if(((int16_t*)capture->buffer)[i]!=
		   ((int16_t*)playback->buffer)[i])samples=false;
	mtaudio_check(samples,"capture reads back the playback samples");
	mtaudio_check(__atomic_load_n(&playback->status->hw_frames,
		__ATOMIC_ACQUIRE)>0,"the playback hardware clock advances");
	audio_stream_prepare(playback);
	__atomic_store_n(&playback->status->appl_frames,0,__ATOMIC_RELEASE);
	(void)audio_card_control_set(mtcard.card,MTAUDIO_CONTROL_PPM,100);
	__atomic_store_n(&playback->status->appl_frames,
		playback->buffer_frames,__ATOMIC_RELEASE);
	audio_stream_start(playback);
	task_msleep(20);
	uint64_t first_frames=0,first_ns=0,last_frames=0,last_ns=0;
	mtaudio_snapshot(playback,&first_frames,&first_ns);
	task_msleep(5000);
	mtaudio_snapshot(playback,&last_frames,&last_ns);
	audio_stream_stop(playback);
	(void)audio_card_control_set(mtcard.card,MTAUDIO_CONTROL_PPM,0);
	double measured=last_ns>first_ns?
		(double)(last_frames-first_frames)*1000000000.0/
		(double)(last_ns-first_ns)/(double)MTAUDIO_RATE-1.0:0.0;
	mtaudio_check(measured>0.000095&&measured<0.000105,
		"the +100 ppm clock is measured within 5 ppm");
out:
	if(capture){
		audio_stream_close(capture);
		audio_stream_put(capture);
	}
	if(playback){
		audio_stream_close(playback);
		audio_stream_put(playback);
	}
	log_info("mtaudio self test: %u passed, %u failed",mtaudio_passed,
		mtaudio_failed);
	return mtaudio_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(mtaudio,"mtaudio",
	"loopback PCM and ppm audio clock",mtaudio_selftest,SELFTEST_DEFAULT);
#endif
