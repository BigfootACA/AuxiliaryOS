// SPDX-License-Identifier: LGPL-3.0-or-later
#include"audiod.h"
#include<errno.h>
#include<fcntl.h>
#include<poll.h>
#include<signal.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/mman.h>
#include<sys/stat.h>
#include<time.h>
#include<unistd.h>

#include"mixer.c"

audiod audio;
static volatile sig_atomic_t stopping;

static uint64_t now_ns(void){
	struct timespec ts;
	if(clock_gettime(CLOCK_MONOTONIC,&ts)<0)return 0;
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

static void stop_signal(int signal){
	(void)signal;
	stopping=1;
}

static int kernel_call(const char*path,const char*name,ipcbus_writer*w){
	ipcbus_result result={.timeout_ms=5000};
	int r=ipcbus_call_method_writer(audio.kbus,path,name,w,&result);
	int status=result.status;
	ipcbus_result_release(audio.kbus,&result);
	if(r<0)return errno;
	return status<0?-status:status;
}

static int empty_call(const char*path,const char*name){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	r=kernel_call(path,name,&w);
	ipcbus_writer_fini(&w);
	return r;
}

static const char*view_string(ipcbus_view map,const char*key,size_t max){
	size_t len=0;
	const char*s=ipcbus_view_string(ipcbus_view_get(map,key),&len);
	return s&&len<max? s:NULL;
}

static int view_int(ipcbus_view map,const char*key,int64_t*out,
	int64_t fallback,int64_t min,int64_t max){
	ipcbus_view view=ipcbus_view_get(map,key);
	if(!view.at)return *out=fallback,0;
	if(!ipcbus_view_int(view,out)||*out<min||*out>max)return -EINVAL;
	return 0;
}

static void hw_release(audiod_hw*hw){
	if(hw->buffer)munmap(hw->buffer,hw->buffer_size);
	if(hw->status)munmap(hw->status,AUDIOD_PAGE_SIZE);
	if(hw->buffer_fd>=0)close(hw->buffer_fd);
	if(hw->status_fd>=0)close(hw->status_fd);
	memset(hw,0,sizeof(*hw));
	hw->buffer_fd=hw->status_fd=-1;
}

static int hw_close_one(audiod_hw*hw){
	int r=0;
	if(!hw||!hw->open)return 0;
	(void)audiod_hw_stop(hw);
	r=empty_call(hw->path,"CloseStream");
	hw_release(hw);
	return r;
}

void audiod_close_sink(audiod*a){
	hw_close_one(&a->source);
	hw_close_one(&a->sink);
}

static int hw_open(audiod_hw*hw,const char*card,const char*endpoint,
	bool capture){
	ipcbus_writer w;
	ipcbus_result result={.timeout_ms=5000};
	const void*data;
	size_t len=0;
	const char*path;
	int64_t size,frames,frame_bytes;
	int r;
	if(!hw||!card||!endpoint||hw->open)return EINVAL;
	snprintf(hw->path,sizeof(hw->path),"/kernel/audio/%s/%s",card,endpoint);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"format");ipcbus_write_string(&w,"s16le");
	ipcbus_write_key(&w,"rate");ipcbus_write_int(&w,AUDIOD_HW_RATE);
	ipcbus_write_key(&w,"channels");ipcbus_write_int(&w,
		AUDIOD_HW_CHANNELS);
	ipcbus_write_key(&w,"period_frames");
	ipcbus_write_int(&w,AUDIOD_HW_PERIOD_FRAMES);
	ipcbus_write_key(&w,"periods");ipcbus_write_int(&w,AUDIOD_HW_PERIODS);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_call_method_writer(audio.kbus,hw->path,"OpenStream",&w,
		&result);
	ipcbus_writer_fini(&w);
	if(r<0){r=errno;goto fail_result;}
	if(result.status<0){r=-result.status;goto fail_result;}
	path=ipcbus_view_string(ipcbus_view_get(result.value,"path"),NULL);
	if(!path||strlen(path)>=sizeof(hw->path)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"buffer_size"),&size)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"buffer_frames"),&frames)||
	   !ipcbus_view_int(ipcbus_view_get(result.value,"frame_bytes"),
		&frame_bytes)){
		r=EPROTO;
		goto fail_result;
	}
	if(size<=0||size>AUX_AUDIO_MAX_RING_BYTES||frames<=0||
	   frames>AUX_AUDIO_MAX_BUFFER_FRAMES||frame_bytes<=0||
	   frame_bytes>AUX_AUDIO_MAX_CHANNELS*2){
		r=EPROTO;
		goto fail_result;
	}
	hw->buffer_fd=ipcbus_view_take_fd(ipcbus_view_get(result.value,
		"buffer"));
	hw->status_fd=ipcbus_view_take_fd(ipcbus_view_get(result.value,
		"status"));
	if(hw->buffer_fd<0||hw->status_fd<0){r=EPROTO;goto fail_result;}
	strlcpy(hw->path,path,sizeof(hw->path));
	strlcpy(hw->card,card,sizeof(hw->card));
	strlcpy(hw->endpoint,endpoint,sizeof(hw->endpoint));
	hw->buffer_size=(size_t)size;
	hw->frames=(uint64_t)frames;
	hw->frame_bytes=(uint32_t)frame_bytes;
	hw->channels=(uint32_t)(frame_bytes/2);
	hw->rate=AUDIOD_HW_RATE;
	hw->buffer=mmap(NULL,hw->buffer_size,PROT_READ|PROT_WRITE,MAP_SHARED,
		hw->buffer_fd,0);
	hw->status=mmap(NULL,AUDIOD_PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,
		hw->status_fd,0);
	if(hw->buffer==MAP_FAILED||hw->status==MAP_FAILED){r=ENOMEM;goto fail;}
	hw->open=true;
	hw->appl=0;
	hw->started_ns=now_ns();
	(void)capture;
	ipcbus_result_release(audio.kbus,&result);
	r=audiod_hw_start(hw);
	if(r)goto fail;
	return 0;
fail_result:
	ipcbus_result_release(audio.kbus,&result);
fail:
	if(hw->buffer&&hw->buffer!=MAP_FAILED)munmap(hw->buffer,hw->buffer_size);
	if(hw->status&&hw->status!=MAP_FAILED)munmap(hw->status,
		AUDIOD_PAGE_SIZE);
	if(hw->buffer_fd>=0)close(hw->buffer_fd);
	if(hw->status_fd>=0)close(hw->status_fd);
	memset(hw,0,sizeof(*hw));
	hw->buffer_fd=hw->status_fd=-1;
	return r;
}

int audiod_hw_start(audiod_hw*hw){
	if(!hw||!hw->open)return EINVAL;
	return empty_call(hw->path,"Start");
}

int audiod_hw_stop(audiod_hw*hw){
	if(!hw||!hw->open)return EINVAL;
	return empty_call(hw->path,"Stop");
}

int audiod_hw_suspend(audiod_hw*hw){
	if(!hw||!hw->open)return EINVAL;
	return empty_call(hw->path,"Suspend");
}

static int validate_card_endpoint(const char*card,const char*endpoint){
	if(!card||!endpoint||!*card||strlen(card)>=32||
	   strlen(endpoint)>=32)return EINVAL;
	for(const char*p=card;*p;p++)if(!((*p>='a'&&*p<='z')||
		(*p>='0'&&*p<='9')||*p=='-'||*p=='_'))return EINVAL;
	for(const char*p=endpoint;*p;p++)if(!((*p>='a'&&*p<='z')||
		(*p>='0'&&*p<='9')||*p=='-'||*p=='_'))return EINVAL;
	return 0;
}

int audiod_open_sink(audiod*a,const char*card,const char*endpoint){
	int r;
	if(!a||validate_card_endpoint(card,endpoint))return EINVAL;
	if(a->exclusive_active)return EBUSY;
	audiod_close_sink(a);
	a->sink_mixed=0;
	a->source_read=0;
	r=hw_open(&a->sink,card,endpoint,false);
	if(r)return r;
	audiod_state(a);
	return 0;
}

int audiod_open_source(audiod*a,const char*card,const char*endpoint){
	int r;
	if(!a||validate_card_endpoint(card,endpoint))return EINVAL;
	hw_close_one(&a->source);
	a->source_read=0;
	r=hw_open(&a->source,card,endpoint,true);
	if(r)return r;
	audiod_state(a);
	return 0;
}

void audiod_client_state(audiod*a,audiod_client*c,const char*state){
	ipcbus_writer w;
	(void)a;
	if(!c||!c->used)return;
	strlcpy(c->state,state,sizeof(c->state));
	if(!c->exclusive&&c->status){
		uint32_t value=AUX_AUDIO_FAILED;
		if(!strcmp(state,"setup"))value=AUX_AUDIO_SETUP;
		else if(!strcmp(state,"prepared"))value=AUX_AUDIO_PREPARED;
		else if(!strcmp(state,"running"))value=AUX_AUDIO_RUNNING;
		else if(!strcmp(state,"draining"))value=AUX_AUDIO_DRAINING;
		else if(!strcmp(state,"paused"))value=AUX_AUDIO_PAUSED;
		else if(!strcmp(state,"suspended"))value=AUX_AUDIO_SUSPENDED;
		else if(!strcmp(state,"closed"))value=AUX_AUDIO_CLOSED;
		__atomic_store_n(&c->status->state,value,__ATOMIC_RELEASE);
	}
	if(c->state_prop<0)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"state");ipcbus_write_string(&w,state);
	ipcbus_write_key(&w,"xruns");ipcbus_write_int(&w,0);
	ipcbus_write_map_end(&w);
	ipcbus_property_set_writer(c->state_prop,&w);
	ipcbus_writer_fini(&w);
}

static void audiod_status_store(aux_audio_status*status,uint32_t state){
	uint32_t seq;
	if(!status)return;
	seq=__atomic_load_n(&status->seq,__ATOMIC_ACQUIRE);
	if(!(seq&1))seq++;
	__atomic_store_n(&status->seq,seq,__ATOMIC_RELEASE);
	__atomic_store_n(&status->state,state,__ATOMIC_RELAXED);
	__atomic_store_n(&status->seq,seq+1,__ATOMIC_RELEASE);
}

void audiod_reclaim(audiod*a,audiod_client*c){
	aux_audio_status*status;
	if(!a||!c||!c->exclusive)return;
	status=a->sink.status;
	(void)audiod_hw_suspend(&a->sink);
	(void)audiod_hw_stop(&a->sink);
	(void)empty_call(a->sink.path,"CloseStream");
	audiod_status_store(status,AUX_AUDIO_SUSPENDED);
	hw_release(&a->sink);
	hw_close_one(&a->source);
	a->exclusive_active=false;
	c->exclusive=false;
	c->ring=NULL;
	c->status=NULL;
	c->data=NULL;
	audiod_client_state(a,c,"suspended");
	audiod_event(a,"Suspended",c->path);
}

void audiod_client_close(audiod*a,audiod_client*c){
	int i;
	if(!c||!c->used)return;
	if(c->exclusive)audiod_reclaim(a,c);
	audiod_client_state(a,c,"closed");
	for(i=0;i<(int)(sizeof(c->methods)/sizeof(c->methods[0]));i++)
		if(c->methods[i]>=0)ipcbus_close(c->methods[i]);
	if(c->state_prop>=0)ipcbus_close(c->state_prop);
	if(c->volume_prop>=0)ipcbus_close(c->volume_prop);
	if(c->ring_map)munmap(c->ring_map,c->ring_size);
	if(c->status_map)munmap(c->status_map,AUDIOD_PAGE_SIZE);
	if(c->ring_fd>=0)close(c->ring_fd);
	if(c->status_fd>=0)close(c->status_fd);
	if(c->lease_fd>=0)close(c->lease_fd);
	memset(c,0,sizeof(*c));
	c->ring_fd=c->status_fd=c->lease_fd=-1;
	c->state_prop=c->volume_prop=-1;
	for(i=0;i<(int)(sizeof(c->methods)/sizeof(c->methods[0]));i++)
		c->methods[i]=-1;
	audiod_state(a);
}

static int client_owns(const ipcbus_message*msg,audiod_client*c){
	if(!msg||!c||!c->used)return 0;
	if(c->kernel)return msg->pid==0;
	return msg->bus==c->owner_bus&&msg->uid==c->owner_uid;
}

static int client_method_start(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	audiod_client*c=private;
	(void)bus;(void)call;
	if(!client_owns(msg,c))return -EACCES;
	c->started=true;
	c->paused=false;
	audiod_client_state(&audio,c,"running");
	return 0;
}

static int client_method_stop(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	audiod_client*c=private;
	(void)bus;(void)call;
	if(!client_owns(msg,c))return -EACCES;
	c->started=false;
	audiod_client_state(&audio,c,"prepared");
	return 0;
}

static int client_method_prepare(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	audiod_client*c=private;
	(void)bus;(void)call;
	if(!client_owns(msg,c))return -EACCES;
	if(!c->exclusive){
		__atomic_store_n(&c->ring->read_index,0,__ATOMIC_RELEASE);
		__atomic_store_n(&c->ring->write_index,0,__ATOMIC_RELEASE);
		c->mix_pos=0;
		c->mixed_frames=0;
		c->captured_frames=0;
	}
	c->started=false;
	audiod_client_state(&audio,c,"prepared");
	return 0;
}

static int client_method_drain(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	audiod_client*c=private;
	(void)bus;(void)call;
	if(!client_owns(msg,c))return -EACCES;
	audiod_client_state(&audio,c,"draining");
	return 0;
}

static int client_method_reclaim(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	audiod_client*c=private;
	(void)bus;(void)call;
	if(!client_owns(msg,c))return -EACCES;
	if(c->exclusive)audiod_reclaim(&audio,c);
	return 0;
}

static int client_method_close(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	audiod_client*c=private;
	(void)bus;(void)call;
	if(!client_owns(msg,c))return -EACCES;
	c->closing=true;
	c->started=false;
	audiod_client_state(&audio,c,"closed");
	return 0;
}

static int client_volume_review(int bus,int prop,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	audiod_client*c=private;
	int64_t value;
	(void)bus;(void)prop;(void)call;
	if(!client_owns(msg,c))return -EACCES;
	if(!ipcbus_view_int(msg->value,&value)||value<0||value>100)return -EINVAL;
	c->volume=(int)value;
	return 0;
}

static int create_client_ring(audiod_client*c){
	uint64_t frames=c->capacity;
	size_t size=(size_t)(AUX_AUDIO_RING_HEADER_SIZE+frames*c->frame_bytes);
	size=((size+AUDIOD_PAGE_SIZE-1)/AUDIOD_PAGE_SIZE)*AUDIOD_PAGE_SIZE;
	if(size>AUX_AUDIO_MAX_RING_BYTES)return E2BIG;
	c->ring_size=size;
	c->ring_fd=memfd_create("audiod-ring",MFD_CLOEXEC|MFD_ALLOW_SEALING);
	c->status_fd=memfd_create("audiod-status",MFD_CLOEXEC|MFD_ALLOW_SEALING);
	if(c->ring_fd<0||c->status_fd<0)return errno?:ENOMEM;
	if(ftruncate(c->ring_fd,(off_t)size)<0||
	   ftruncate(c->status_fd,AUDIOD_PAGE_SIZE)<0)return errno;
	if(fcntl(c->ring_fd,F_ADD_SEALS,F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_SEAL)<0||
	   fcntl(c->status_fd,F_ADD_SEALS,F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_SEAL)<0)
		return errno;
	c->ring_map=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED,c->ring_fd,0);
	c->status_map=mmap(NULL,AUDIOD_PAGE_SIZE,PROT_READ|PROT_WRITE,MAP_SHARED,
		c->status_fd,0);
	if(c->ring_map==MAP_FAILED||c->status_map==MAP_FAILED)return ENOMEM;
	c->ring=c->ring_map;
	c->status=c->status_map;
	c->data=(uint8_t*)c->ring+AUX_AUDIO_RING_HEADER_SIZE;
	c->ring->magic=AUX_AUDIO_RING_MAGIC;
	c->ring->abi_version=AUX_AUDIO_ABI_VERSION;
	c->ring->header_size=AUX_AUDIO_RING_HEADER_SIZE;
	c->ring->frame_bytes=(uint32_t)c->frame_bytes;
	c->ring->capacity_frames=(uint32_t)frames;
	c->status->avail_min=1;
	return 0;
}

static int client_create_objects(audiod_client*c){
	ipcbus_writer w;
	c->state_prop=c->volume_prop=-1;
	for(unsigned i=0;i<sizeof(c->methods)/sizeof(c->methods[0]);i++)
		c->methods[i]=-1;
	snprintf(c->path,sizeof(c->path),AUDIOD_STREAM_PREFIX "%llu",
		(unsigned long long)c->id);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"state");ipcbus_write_string(&w,"setup");
	ipcbus_write_key(&w,"xruns");ipcbus_write_int(&w,0);
	ipcbus_write_map_end(&w);
	c->state_prop=ipcbus_create_property_writer(audio.bus,c->path,"State",
		IPCBUS_PROP_READONLY,&w,NULL,NULL);
	ipcbus_writer_fini(&w);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,c->volume);
	c->volume_prop=ipcbus_create_property_writer(audio.bus,c->path,"Volume",
		IPCBUS_PROP_REVIEW,&w,client_volume_review,c);
	ipcbus_writer_fini(&w);
	if(c->state_prop<0||c->volume_prop<0)return errno;
	if(ipcbus_chmod(c->state_prop,0444)<0)return errno;
	if(ipcbus_chmod(c->volume_prop,0666)<0)return errno;
	c->methods[0]=ipcbus_create_method(audio.bus,c->path,"Start",
		client_method_start,c);
	c->methods[1]=ipcbus_create_method(audio.bus,c->path,"Stop",
		client_method_stop,c);
	c->methods[2]=ipcbus_create_method(audio.bus,c->path,"Prepare",
		client_method_prepare,c);
	c->methods[3]=ipcbus_create_method(audio.bus,c->path,"Drain",
		client_method_drain,c);
	c->methods[4]=ipcbus_create_method(audio.bus,c->path,"Reclaim",
		client_method_reclaim,c);
	c->methods[5]=ipcbus_create_method(audio.bus,c->path,"CloseStream",
		client_method_close,c);
	for(unsigned i=0;i<sizeof(c->methods)/sizeof(c->methods[0]);i++)
		if(c->methods[i]<0)return errno;
	for(unsigned i=0;i<sizeof(c->methods)/sizeof(c->methods[0]);i++)
		if(ipcbus_chmod(c->methods[i],0555)<0)return errno;
	return 0;
}

static int open_stream(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	audiod*a=private;
	ipcbus_view request=msg->value;
	const char*format=view_string(request,"format",16);
	const char*usage=view_string(request,"usage",sizeof(a->clients[0].usage));
	const char*content=view_string(request,"content",
		sizeof(a->clients[0].content));
	const char*direction=view_string(request,"direction",16);
	int64_t rate=48000,channels=2,period=1024,periods=4;
	bool exclusive=false;
	int lease=-1,r;
	audiod_client*c=NULL;
	(void)bus;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return -EINVAL;
	if(format&&strcmp(format,"s16le"))return -EINVAL;
	if(view_int(request,"rate",&rate,48000,AUX_AUDIO_MIN_RATE,
	   AUX_AUDIO_MAX_RATE)||
	   view_int(request,"channels",&channels,2,1,AUX_AUDIO_MAX_CHANNELS)||
	   view_int(request,"period_frames",&period,1024,16,
	   AUX_AUDIO_MAX_PERIOD_FRAMES)||
	   view_int(request,"periods",&periods,4,1,AUX_AUDIO_MAX_PERIODS))
		return -EINVAL;
	ipcbus_view_bool(ipcbus_view_get(request,"exclusive"),&exclusive);
	if(!usage)usage="media";
	if(strcmp(usage,"media")&&strcmp(usage,"game")&&strcmp(usage,"voice")&&
	   strcmp(usage,"alarm")&&strcmp(usage,"notification")&&
	   strcmp(usage,"assistant"))return -EINVAL;
	if(!content)content="music";
	if(direction&&strcmp(direction,"playback")&&strcmp(direction,"capture"))
		return -EINVAL;
	if(!exclusive){
		lease=ipcbus_view_take_fd(ipcbus_view_get(request,"lease"));
		if(lease<0&&msg->pid!=0)return -EINVAL;
	}
	if(exclusive&&(!a->sink.open||a->exclusive_active))return -EBUSY;
	if(exclusive){
		for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++)
			if(a->clients[i].used&&!a->clients[i].closing&&
			   a->clients[i].started)return -EBUSY;
	}
	{
		unsigned same_uid=0;
		for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++)
			if(a->clients[i].used&&
			   a->clients[i].owner_uid==msg->uid)same_uid++;
		if(same_uid>=AUDIOD_MAX_CLIENTS_PER_UID)
			return -ENOSPC;
	}
	for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++)
		if(!a->clients[i].used){c=&a->clients[i];break;}
	if(!c){if(lease>=0)close(lease);return -ENOSPC;}
	memset(c,0,sizeof(*c));
	c->used=true;
	c->id=++a->next_id;
	c->owner_bus=msg->bus;
	c->owner_uid=msg->uid;
	c->owner_pid=msg->pid;
	c->kernel=msg->pid==0;
	c->capture=direction&&!strcmp(direction,"capture");
	c->lease_fd=lease;
	lease=-1;
	c->rate=(uint32_t)rate;
	c->channels=(uint32_t)channels;
	c->frame_bytes=(uint64_t)channels*2;
	c->capacity=(uint64_t)period*periods;
	c->volume=100;
	strlcpy(c->usage,usage,sizeof(c->usage));
	strlcpy(c->content,content,sizeof(c->content));
	c->ring_fd=c->status_fd=-1;
	if(exclusive){
		c->exclusive=true;
		c->ring_size=a->sink.buffer_size;
		c->status=a->sink.status;
		c->ring=(aux_audio_ring*)a->sink.buffer;
		c->data=a->sink.buffer;
		c->capacity=a->sink.frames;
		c->frame_bytes=a->sink.frame_bytes;
		c->channels=a->sink.channels;
		c->rate=a->sink.rate;
		a->exclusive_active=true;
	}else{
		r=create_client_ring(c);
		if(r)goto fail;
	}
	c->state_prop=c->volume_prop=-1;
	r=client_create_objects(c);
	if(r)goto fail;
	audiod_client_state(a,c,"prepared");
	ipcbus_writer w;
	const void*data;
	size_t len=0;
	int ring_fd=exclusive?a->sink.buffer_fd:c->ring_fd;
	int status_fd=exclusive?a->sink.status_fd:c->status_fd;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,c->path);
	ipcbus_write_key(&w,"ring");ipcbus_write_fd(&w,ring_fd);
	ipcbus_write_key(&w,"status");ipcbus_write_fd(&w,status_fd);
	ipcbus_write_key(&w,"ring_size");ipcbus_write_int(&w,
		(int64_t)c->ring_size);
	ipcbus_write_key(&w,"status_size");ipcbus_write_int(&w,
		AUDIOD_PAGE_SIZE);
	ipcbus_write_key(&w,"frame_bytes");ipcbus_write_int(&w,
		(int64_t)c->frame_bytes);
	ipcbus_write_key(&w,"capacity_frames");ipcbus_write_int(&w,
		(int64_t)c->capacity);
	ipcbus_write_key(&w,"rate");ipcbus_write_int(&w,c->rate);
	ipcbus_write_key(&w,"channels");ipcbus_write_int(&w,c->channels);
	ipcbus_write_key(&w,"mode");ipcbus_write_string(&w,
		exclusive?"exclusive":"shared");
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	if(r<0)goto fail_reply;
	audiod_state(a);
	return 0;
fail_reply:
	r=errno;
fail:
	if(lease>=0)close(lease);
	c->closing=true;
	audiod_client_close(a,c);
	return -(r?:ENOMEM);
}

static int select_sink(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*private){
	audiod*a=private;
	const char*card=view_string(msg->value,"card",32);
	const char*endpoint=view_string(msg->value,"endpoint",32);
	int r;
	(void)bus;(void)call;
	if(msg->uid)return -EACCES;
	if(!card)return -EINVAL;
	if(!endpoint)endpoint="playback0";
	r=audiod_open_sink(a,card,endpoint);
	return r?-r:0;
}

static int select_source(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*private){
	audiod*a=private;
	const char*card=view_string(msg->value,"card",32);
	const char*endpoint=view_string(msg->value,"endpoint",32);
	int r;
	(void)bus;(void)call;
	if(msg->uid)return -EACCES;
	if(!card)return -EINVAL;
	if(!*card){
		hw_close_one(&a->source);
		audiod_state(a);
		return 0;
	}
	if(!endpoint)endpoint="capture0";
	r=audiod_open_source(a,card,endpoint);
	return r?-r:0;
}

static int master_set(int bus,ipcbus_call*call,const ipcbus_message*msg,
	void*private){
	audiod*a=private;
	ipcbus_view value_view=msg->value;
	int64_t value;
	(void)bus;(void)call;
	if(msg->uid)return -EACCES;
	if(ipcbus_view_type(value_view)==IPCBUS_TYPE_MAP)
		value_view=ipcbus_view_get(value_view,"value");
	if(!ipcbus_view_int(value_view,&value)||value<0||value>100)
		return -EINVAL;
	a->master=(int)value;
	audiod_state(a);
	return 0;
}

static int master_get_value(int bus,ipcbus_call*call,
	const ipcbus_message*msg,void*private){
	audiod*a=private;
	ipcbus_writer w;
	const void*data;
	size_t len=0;
	int r;
	(void)bus;(void)msg;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,a->master);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_reply_writer(call,0,&w);
	ipcbus_writer_fini(&w);
	return r;
}

void audiod_event(audiod*a,const char*name,const char*text){
	ipcbus_writer w;
	if(!a||a->events<0)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"event");ipcbus_write_string(&w,name);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,text?text:"");
	ipcbus_write_map_end(&w);
	ipcbus_send_channel_writer(a->events,&w);
	ipcbus_writer_fini(&w);
}

static int setup_service(void){
	static const struct{const char*name;ipcbus_method_cb cb;mode_t mode;}
	methods[]={
		{"OpenStream",open_stream,0555},
		{"SelectSink",select_sink,0700},
		{"SelectSource",select_source,0700},
		{"GetMasterVolume",master_get_value,0555},
		{"SetMasterVolume",master_set,0700},
	};
	int i;
	audio.bus=ipcbus_create();
	audio.kbus=ipcbus_create();
	if(audio.bus<0||audio.kbus<0)return errno;
	if(ipcbus_set_mode(audio.bus,0)<0)return errno;
	audio.events=ipcbus_create_channel(audio.bus,AUDIOD_PATH,"Events");
	if(audio.events<0)return errno;
	if(ipcbus_chmod(audio.events,0444)<0)return errno;
	for(i=0;i<(int)(sizeof(methods)/sizeof(methods[0]));i++){
		audio.methods[i]=ipcbus_create_method(audio.bus,AUDIOD_PATH,
			methods[i].name,methods[i].cb,&audio);
		if(audio.methods[i]<0)return errno;
		if(ipcbus_chmod(audio.methods[i],methods[i].mode)<0)
			return errno;
	}
	return 0;
}

static int setup_properties(void){
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sink");ipcbus_write_string(&w,"");
	ipcbus_write_key(&w,"clients");ipcbus_write_int(&w,0);
	ipcbus_write_map_end(&w);
	audio.state_prop=ipcbus_create_property_writer(audio.bus,AUDIOD_PATH,
		"State",IPCBUS_PROP_READONLY,&w,NULL,NULL);
	ipcbus_writer_fini(&w);
	if(audio.state_prop<0)return errno;
	if(ipcbus_chmod(audio.state_prop,0444)<0)return errno;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"usage");
	ipcbus_write_array_begin(&w);
	for(const char**u=(const char*[]){"media","game","voice","alarm",
	    "notification","assistant",NULL};*u;u++)
		ipcbus_write_string(&w,*u);
	ipcbus_write_array_end(&w);
	ipcbus_write_key(&w,"duck_percent");ipcbus_write_int(&w,
		audio.duck_percent);
	ipcbus_write_map_end(&w);
	audio.policy_prop=ipcbus_create_property_writer(audio.bus,AUDIOD_PATH,
		"Policy",IPCBUS_PROP_READONLY,&w,NULL,NULL);
	ipcbus_writer_fini(&w);
	if(audio.policy_prop<0)return errno;
	if(ipcbus_chmod(audio.policy_prop,0444)<0)return errno;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,audio.master);
	audio.master_prop=ipcbus_create_property_writer(audio.bus,AUDIOD_PATH,
		"MasterVolume",IPCBUS_PROP_READONLY,&w,NULL,NULL);
	ipcbus_writer_fini(&w);
	if(audio.master_prop<0)return errno;
	return ipcbus_chmod(audio.master_prop,0444)<0?errno:0;
}

static void load_policy(void){
	FILE*f=fopen("/etc/audio/policy.conf","r");
	char line[128];
	if(!f)return;
	while(fgets(line,sizeof(line),f)){
		char*key=line,*value=strchr(line,'=');
		long number;
		if(!value)continue;
		*value++=0;
		while(*key==' '||*key=='\t')key++;
		value[strcspn(value," \t\r\n")]=0;
		number=strtol(value,NULL,10);
		if(!strcmp(key,"master_volume")&&number>=0&&number<=100)
			audio.master=(int)number;
		else if(!strcmp(key,"duck_percent")&&number>=0&&number<=100)
			audio.duck_percent=(uint32_t)number;
	}
	fclose(f);
}

static void default_sink(void){
	ipcbus_result result={.timeout_ms=2000};
	ipcbus_view list;
	if(ipcbus_read_property(audio.kbus,"/kernel/audio","Cards",&result)<0)
		return;
	list=result.value;
	if(ipcbus_view_type(list)==IPCBUS_TYPE_ARRAY&&ipcbus_view_count(list)){
		const char*path=ipcbus_view_string(ipcbus_view_at(list,0),NULL);
		if(path){
			const char*card=strrchr(path,'/');
			if(card&&card[1])audiod_open_sink(&audio,card+1,"playback0");
		}
	}
	ipcbus_result_release(audio.kbus,&result);
}

int main(void){
	struct sigaction action={.sa_handler=stop_signal};
	memset(&audio,0,sizeof(audio));
	audio.bus=audio.kbus=audio.events=-1;
	audio.state_prop=audio.policy_prop=audio.master_prop=-1;
	for(unsigned i=0;i<sizeof(audio.methods)/sizeof(audio.methods[0]);i++)
		audio.methods[i]=-1;
	for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++){
		audio.clients[i].ring_fd=audio.clients[i].status_fd=-1;
		audio.clients[i].lease_fd=audio.clients[i].state_prop=-1;
		audio.clients[i].volume_prop=-1;
		for(unsigned j=0;j<sizeof(audio.clients[i].methods)/
		   sizeof(audio.clients[i].methods[0]);j++)
			audio.clients[i].methods[j]=-1;
	}
	audio.sink.buffer_fd=audio.sink.status_fd=-1;
	audio.source.buffer_fd=audio.source.status_fd=-1;
	audio.master=80;
	audio.duck_percent=25;
	audio.next_id=0;
	load_policy();
	if(geteuid()){
		fprintf(stderr,"audiod: root is required\n");
		return 1;
	}
	sigemptyset(&action.sa_mask);
	sigaction(SIGTERM,&action,NULL);
	sigaction(SIGINT,&action,NULL);
	if(setup_service()||setup_properties()){
		fprintf(stderr,"audiod: cannot publish service: %s\n",strerror(errno));
		return 1;
	}
	if(getenv("ESYSMGR_STARTUP_FD")){
		int fd=atoi(getenv("ESYSMGR_STARTUP_FD"));
		(void)write(fd,"OK\n",3);
	}
	default_sink();
	audio.next_tick_ns=now_ns()+AUDIOD_PERIOD_MS*1000000ULL;
	while(!stopping){
		struct pollfd fds[1+AUX_AUDIO_MAX_CLIENTS];
		size_t count=1;
		int timeout=10,r;
		fds[0]=(struct pollfd){.fd=audio.bus,.events=POLLIN};
		for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++)
			if(audio.clients[i].used&&audio.clients[i].lease_fd>=0)
				fds[count++]=(struct pollfd){
					.fd=audio.clients[i].lease_fd,
					.events=POLLIN|POLLHUP};
		r=poll(fds,count,timeout);
		if(r<0&&errno!=EINTR)break;
		if(r>0&&(fds[0].revents&POLLIN)){
			(void)ipcbus_poll(audio.bus,0);
		}
		for(size_t i=1;i<count;i++)
			if(fds[i].revents&(POLLHUP|POLLERR)){
				for(unsigned j=0;j<AUX_AUDIO_MAX_CLIENTS;j++)
					if(audio.clients[j].used&&
					   audio.clients[j].lease_fd==fds[i].fd)
						audio.clients[j].closing=true;
			}
		audiod_tick(&audio,now_ns());
		for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++)
			if(audio.clients[i].used&&audio.clients[i].closing)
				audiod_client_close(&audio,&audio.clients[i]);
	}
	for(unsigned i=0;i<AUX_AUDIO_MAX_CLIENTS;i++)
		if(audio.clients[i].used)audiod_client_close(&audio,&audio.clients[i]);
	audiod_close_sink(&audio);
	for(unsigned i=0;i<sizeof(audio.methods)/sizeof(audio.methods[0]);i++)
		if(audio.methods[i]>=0)ipcbus_close(audio.methods[i]);
	if(audio.state_prop>=0)ipcbus_close(audio.state_prop);
	if(audio.policy_prop>=0)ipcbus_close(audio.policy_prop);
	if(audio.master_prop>=0)ipcbus_close(audio.master_prop);
	if(audio.events>=0)ipcbus_close(audio.events);
	ipcbus_destroy(audio.bus);
	ipcbus_destroy(audio.kbus);
	return 0;
}
