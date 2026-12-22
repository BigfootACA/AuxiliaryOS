// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "audio-alsa"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<linux/asound.h>
#include<kernel/core/initdata.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/media/audio.h>
#include<kernel/mm/shmem.h>
#include<kernel/mm/vma.h>
#include<kernel/ns/capable.h>
#include<kernel/task/eventfd.h>
#include<kernel/task/perm.h>
#include<kernel/task/poll.h>
#include<kernel/task/task.h>
#include<kernel/task/wait-event.h>
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>

#define ALSA_MAJOR 116
#define ALSA_MAX_CARDS (AUDIO_MAX_CARDS+1U)
#define ALSA_IO_TIMEOUT_MS 2000
#define ALSA_MAX_XFER_BYTES (1024U*1024U)
#define ALSA_VIRTUAL_BOUNDARY (1U<<30)

#ifdef CONFIG_SELFTEST
static void(*alsa_refine_test_hook)(void);
#endif

enum alsa_card_kind{ALSA_CARD_VIRTUAL,ALSA_CARD_HARDWARE};

typedef struct alsa_card alsa_card;
typedef struct alsa_pcm alsa_pcm;
typedef struct alsa_pcm_node alsa_pcm_node;

struct alsa_card{
	unsigned index;
	enum alsa_card_kind kind;
	bool present;
	audio_card*hardware;
	char id[16],driver[16],name[32],longname[80],components[128];
	alsa_pcm_node *playback,*capture;
	int32_t virtual_volume;
	ipcbus_kproperty*unused;
};

struct alsa_pcm_node{
	alsa_card*card;
	bool capture;
};

struct alsa_pcm{
	alsa_card*card;
	alsa_pcm_node*node;
	bool capture,prepared,started,paused,draining;
	audio_params params;
	uint64_t appl,capacity;
	snd_pcm_uframes_t avail_min;
	snd_pcm_uframes_t start_threshold;
	struct timespec trigger_tstamp;
	audio_stream*stream;
	char path[192];
	shmem_kmapping *ring_map,*status_map;
	/* audiod signals event_file whenever a virtual stream has moved on. */
	file *ring_file,*status_file,*event_file;
	eventfd_listener event_listener;
	aux_audio_ring*ring;
	aux_audio_status*status;
	size_t ring_size;
	uint8_t*data;
	mutex lock;
	wait_queue user_wait;
	wait_queue data_wait;
	/*
	 * Transfers and drains wait without the lock and count as users. The
	 * stream, its mappings and its parameters change only when none is left;
	 * a new epoch tells them to let go.
	 */
	unsigned users,epoch;
	bool reconfig;
};

typedef struct alsa_use{
	unsigned epoch;
	uint64_t capacity,frame_bytes;
}alsa_use;

static mutex alsa_lock=mutex_initiator("audio-alsa");
static alsa_card alsa_cards[ALSA_MAX_CARDS];
static unsigned alsa_card_count;
static bool alsa_ready;
static ipcbus_kconn*alsa_bus;
static ipcbus_kconn*alsa_service_bus;
static audio_card*alsa_pending[AUDIO_MAX_CARDS];
static unsigned alsa_npending;

static int alsa_pcm_open(file*fo,void*data);
static int alsa_pcm_close(file*fo);
static int alsa_pcm_read(file*fo,void*buf,size_t len,size_t*done,
	off_t*pos);
static int alsa_pcm_write(file*fo,const void*buf,size_t len,size_t*done,
	off_t*pos);
static int alsa_pcm_ioctl(file*fo,uint64_t action,uint64_t value,
	mm_struct*mm,intn_t*result);
static uint32_t alsa_pcm_poll(file*fo,poll_table*table);
static int alsa_pcm_start(alsa_pcm*pcm);

static const file_operations alsa_pcm_ops={
	.open=alsa_pcm_open,
	.close=alsa_pcm_close,
	.read=alsa_pcm_read,
	.write=alsa_pcm_write,
	.ioctl=alsa_pcm_ioctl,
	.poll=alsa_pcm_poll,
};

static int alsa_ctl_ioctl(file*fo,uint64_t action,uint64_t value,
	mm_struct*mm,intn_t*result);
static int alsa_ctl_ioctl_locked(file*fo,uint64_t action,uint64_t value,
	mm_struct*mm,intn_t*result);
static const file_operations alsa_ctl_ops={.ioctl=alsa_ctl_ioctl};

static int alsa_timer_ioctl(file*fo,uint64_t action,uint64_t value,
	mm_struct*mm,intn_t*result){
	int version=SNDRV_PROTOCOL_VERSION(2,0,6);
	(void)fo;(void)result;
	if(action==_IOR('T',0x00,int))return mm_copy_to_user(mm,value,
		&version,sizeof(version));
	if(action==_IOR('T',0x10,int)){
		int zero=0;
		return mm_copy_to_user(mm,value,&zero,sizeof(zero));
	}
	return ENOTTY;
}

static const file_operations alsa_timer_ops={.ioctl=alsa_timer_ioctl};

static uint64_t alsa_frame_bytes(const alsa_pcm*pcm){
	return (uint64_t)pcm->params.channels*sizeof(int16_t);
}

static void alsa_copy_ring(void*dst,uint64_t dst_pos,uint64_t dst_frames,
	const void*src,uint64_t src_pos,uint64_t src_frames,uint64_t frames,
	uint64_t frame_bytes){
	uint8_t*d=(uint8_t*)dst;
	const uint8_t*s=src;
	while(frames){
		uint64_t dleft=dst_frames-(dst_pos%dst_frames);
		uint64_t sleft=src_frames-(src_pos%src_frames);
		uint64_t chunk=MIN(frames,MIN(dleft,sleft));
		memcpy(d+(dst_pos%dst_frames)*frame_bytes,
			s+(src_pos%src_frames)*frame_bytes,chunk*frame_bytes);
		dst_pos+=chunk;
		src_pos+=chunk;
		frames-=chunk;
	}
}

static int alsa_service_ensure(void){
	int r=0;
	mutex_lock_uninterruptible(&alsa_lock);
	if(!alsa_bus)r=ipcbus_kconn_create(0,&alsa_bus);
	if(!r&&!alsa_service_bus)r=ipcbus_kconn_create(0,&alsa_service_bus);
	mutex_unlock(&alsa_lock);
	return r;
}

static int alsa_service_method(const char*path,const char*name){
	uint8_t reply[256] __attribute__((aligned(8)));
	size_t reply_len=0;
	int status=0;
	const void*data;
	size_t len=0;
	ipcbus_writer w;
	int r=alsa_service_ensure();
	if(r)return r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call(alsa_service_bus,path,name,data,len,reply,
		sizeof(reply),&reply_len,&status,ALSA_IO_TIMEOUT_MS);
	ipcbus_writer_fini(&w);
	return r?:abs(status);
}

static int alsa_service_master_get(int32_t*value){
	uint8_t reply[256] __attribute__((aligned(8)));
	size_t reply_len=0;
	int status=0,r;
	ipcbus_view root;
	int64_t number;
	if(!value)return EINVAL;
	r=alsa_service_ensure();
	if(r)return r;
	r=ipcbus_kconn_call(alsa_service_bus,"/system/audio",
		"GetMasterVolume",NULL,0,reply,sizeof(reply),&reply_len,&status,
		ALSA_IO_TIMEOUT_MS);
	if(r)return r;
	if(status)return status<0?-status:status;
	root=ipcbus_view_root(reply,reply_len,NULL);
	if(!ipcbus_view_int(root,&number)||number<0||number>100)return EPROTO;
	*value=(int32_t)number;
	return 0;
}

static int alsa_service_master_set(int32_t value){
	uint8_t reply[256] __attribute__((aligned(8)));
	size_t reply_len=0;
	int status=0;
	const void*data;
	size_t len=0;
	ipcbus_writer w;
	int r=alsa_service_ensure();
	if(r)return r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"value");ipcbus_write_int(&w,value);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call(alsa_service_bus,"/system/audio",
		"SetMasterVolume",data,len,reply,sizeof(reply),&reply_len,
		&status,ALSA_IO_TIMEOUT_MS);
	ipcbus_writer_fini(&w);
	return r?:abs(status);
}

static void alsa_stream_event(void*data){
	alsa_pcm*pcm=data;
	wait_queue_wake_all(&pcm->data_wait);
}

static void alsa_close_stream(alsa_pcm*pcm){
	if(!pcm)return;
	if(pcm->path[0])alsa_service_method(pcm->path,"CloseStream");
	if(pcm->event_listener.attached)
		eventfd_unsubscribe(pcm->event_file,&pcm->event_listener);
	if(pcm->ring_map)shmem_kunmap(pcm->ring_map);
	if(pcm->status_map)shmem_kunmap(pcm->status_map);
	pcm->ring_map=pcm->status_map=NULL;
	pcm->ring=NULL;
	pcm->status=NULL;
	pcm->data=NULL;
	if(pcm->stream)audio_stream_close(pcm->stream);
	if(pcm->stream)audio_stream_put(pcm->stream);
	pcm->stream=NULL;
	file_unref(pcm->ring_file);
	file_unref(pcm->status_file);
	file_unref(pcm->event_file);
	pcm->ring_file=pcm->status_file=pcm->event_file=NULL;
	pcm->path[0]=0;
	pcm->prepared=pcm->started=pcm->paused=false;
	pcm->appl=pcm->capacity=0;
	memzero(&pcm->params,sizeof(pcm->params));
}

static bool alsa_ring_geometry_ok(uint32_t channels,int64_t ring_size,
	int64_t status_size,int64_t frame_bytes,int64_t capacity){
	uint64_t payload;
	if(!channels||channels>AUX_AUDIO_MAX_CHANNELS)return false;
	if(ring_size<=0||(uint64_t)ring_size>AUX_AUDIO_MAX_RING_BYTES)
		return false;
	if(status_size!=PAGE_SIZE)return false;
	if(frame_bytes<=0||frame_bytes>(int64_t)(AUX_AUDIO_MAX_CHANNELS*2)||
	   frame_bytes!=(int64_t)(channels*2))return false;
	if(capacity<=0||capacity>AUX_AUDIO_MAX_BUFFER_FRAMES)return false;
	if((uint64_t)ring_size<AUX_AUDIO_RING_HEADER_SIZE)return false;
	payload=(uint64_t)capacity*(uint64_t)frame_bytes;
	return payload<=(uint64_t)ring_size-AUX_AUDIO_RING_HEADER_SIZE;
}

static __attribute__((noinline)) int alsa_open_virtual(alsa_pcm*pcm,
	uint32_t rate,uint32_t channels,uint32_t period,uint32_t periods){
	uint8_t reply[1024] __attribute__((aligned(8)));
	uint8_t request[1024] __attribute__((aligned(8)));
	const void*data;
	size_t len=0,reply_len=0;
	int status=0,r;
	ipcbus_khandle handles[2];
	size_t nhandles=0;
	ipcbus_view root;
	const char*path;
	int64_t ring_size,status_size,frame_bytes,capacity;
	aux_audio_ring*ring;
	ipcbus_writer w;
	memzero(handles,sizeof(handles));
	r=alsa_service_ensure();
	if(r)return r;
	if(!(pcm->event_file=eventfd_file_new(0)))return errno?:ENOMEM;
	pcm->event_listener=(eventfd_listener){.notify=alsa_stream_event,
		.data=pcm};
	r=eventfd_subscribe(pcm->event_file,&pcm->event_listener);
	if(r)goto fail;
	ipcbus_writer_init(&w,request,sizeof(request));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"format");ipcbus_write_string(&w,"s16le");
	ipcbus_write_key(&w,"rate");ipcbus_write_int(&w,rate);
	ipcbus_write_key(&w,"channels");ipcbus_write_int(&w,channels);
	ipcbus_write_key(&w,"period_frames");ipcbus_write_int(&w,period);
	ipcbus_write_key(&w,"periods");ipcbus_write_int(&w,periods);
	ipcbus_write_key(&w,"usage");ipcbus_write_string(&w,"media");
	ipcbus_write_key(&w,"content");ipcbus_write_string(&w,"music");
	ipcbus_write_key(&w,"direction");ipcbus_write_string(&w,
		pcm->capture?"capture":"playback");
	ipcbus_write_key(&w,"event");ipcbus_write_fd(&w,0);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_handles(alsa_service_bus,"/system/audio",
		"OpenStream",data,len,&pcm->event_file,1,reply,sizeof(reply),
		&reply_len,&status,ALSA_IO_TIMEOUT_MS,handles,2,&nhandles);
	ipcbus_writer_fini(&w);
	if(r)goto fail;
	if(status){r=abs(status);goto fail;}
	if(nhandles!=2){r=EPROTO;goto fail;}
	root=ipcbus_view_root(reply,reply_len,NULL);
	path=ipcbus_view_string(ipcbus_view_get(root,"path"),NULL);
	if(!path||strlen(path)>=sizeof(pcm->path)||
	   !ipcbus_view_int(ipcbus_view_get(root,"ring_size"),&ring_size)||
	   !ipcbus_view_int(ipcbus_view_get(root,"status_size"),&status_size)||
	   !ipcbus_view_int(ipcbus_view_get(root,"frame_bytes"),&frame_bytes)||
	   !ipcbus_view_int(ipcbus_view_get(root,"capacity_frames"),&capacity)){
		r=EPROTO;
		goto fail;
	}
	if(!alsa_ring_geometry_ok(channels,ring_size,status_size,frame_bytes,
	   capacity)){
		r=EPROTO;
		goto fail;
	}
	strlcpy(pcm->path,path,sizeof(pcm->path));
	pcm->ring_file=handles[0].file;
	pcm->status_file=handles[1].file;
	handles[0].file=handles[1].file=NULL;
	nhandles=0;
	r=shmem_kmap(pcm->ring_file,0,(size_t)ring_size,true,&pcm->ring_map,
		(void**)&pcm->ring);
	if(!r)r=shmem_kmap(pcm->status_file,0,PAGE_SIZE,true,&pcm->status_map,
		(void**)&pcm->status);
	if(r)goto fail;
	ring=pcm->ring;
	if(ring->magic!=AUX_AUDIO_RING_MAGIC||
	   ring->abi_version!=AUX_AUDIO_ABI_VERSION||
	   ring->header_size!=AUX_AUDIO_RING_HEADER_SIZE||
	   ring->frame_bytes!=(uint32_t)frame_bytes||
	   ring->capacity_frames!=(uint32_t)capacity){
		r=EPROTO;
		goto fail;
	}
	pcm->data=(uint8_t*)ring+AUX_AUDIO_RING_HEADER_SIZE;
	pcm->ring_size=(size_t)ring_size;
	pcm->capacity=(uint64_t)capacity;
	return 0;
fail:
	for(size_t i=0;i<nhandles;i++)file_unref(handles[i].file);
	alsa_close_stream(pcm);
	return r;
}

static bool alsa_mask_has(const struct snd_mask*mask,unsigned bit){
	return bit<256&&(mask->bits[bit/32]&(1U<<(bit%32)));
}

static void alsa_mask_clear(struct snd_mask*mask){
	memzero(mask->bits,sizeof(mask->bits));
}

static void alsa_mask_set(struct snd_mask*mask,unsigned bit){
	if(bit<256)mask->bits[bit/32]|=1U<<(bit%32);
}

static void alsa_interval_set(struct snd_interval*interval,unsigned min,
	unsigned max){
	interval->min=min;
	interval->max=max;
	interval->integer=1;
}

static struct snd_interval*alsa_interval(struct snd_pcm_hw_params*hw,
	unsigned param){
	if(param<SNDRV_PCM_HW_PARAM_FIRST_INTERVAL||
	   param>SNDRV_PCM_HW_PARAM_LAST_INTERVAL)return NULL;
	return &hw->intervals[param-SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
}

static uint32_t alsa_param_value(struct snd_pcm_hw_params*hw,unsigned param,
	uint32_t preferred){
	struct snd_interval*interval=alsa_interval(hw,param);
	if(!interval||interval->min>interval->max)return preferred;
	if(preferred<interval->min)return interval->min;
	if(preferred>interval->max)return interval->max;
	return preferred;
}

static int alsa_hw_refine(alsa_pcm*pcm,struct snd_pcm_hw_params*hw){
	audio_caps caps;
	unsigned rate_min=8000,rate_max=192000;
	unsigned channels_min=1,channels_max=2;
	unsigned period_min=16,period_max=65536;
	unsigned periods_min=1,periods_max=16;
	memzero(hw,sizeof(*hw));
	if(pcm->stream){
		caps=pcm->stream->endpoint->caps;
		rate_min=caps.rate_min;rate_max=caps.rate_max;
		channels_min=caps.channels_min;channels_max=caps.channels_max;
		period_min=caps.period_frames_min;
		period_max=caps.period_frames_max;
		periods_min=caps.periods_min;periods_max=caps.periods_max;
	}else if(pcm->node&&pcm->node->card->kind==ALSA_CARD_HARDWARE){
		audio_endpoint*endpoint=NULL;
		mutex_lock_uninterruptible(&alsa_lock);
		if(pcm->node->card->hardware){
			endpoint=audio_endpoint_find(
				pcm->node->card->hardware->id,
				pcm->capture?"capture":"playback");
			if(endpoint)audio_card_get(endpoint->card);
		}
		mutex_unlock(&alsa_lock);
		if(!endpoint)return ENODEV;
#ifdef CONFIG_SELFTEST
		if(alsa_refine_test_hook)alsa_refine_test_hook();
#endif
		caps=endpoint->caps;
		audio_card_put(endpoint->card);
		rate_min=caps.rate_min;rate_max=caps.rate_max;
		channels_min=caps.channels_min;
		channels_max=caps.channels_max;
		period_min=caps.period_frames_min;
		period_max=caps.period_frames_max;
		periods_min=caps.periods_min;periods_max=caps.periods_max;
	}
	alsa_mask_set(&hw->masks[SNDRV_PCM_HW_PARAM_ACCESS],
		SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	alsa_mask_set(&hw->masks[SNDRV_PCM_HW_PARAM_FORMAT],
		SNDRV_PCM_FORMAT_S16_LE);
	alsa_mask_set(&hw->masks[SNDRV_PCM_HW_PARAM_SUBFORMAT],0);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_RATE),rate_min,
		rate_max);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_CHANNELS),
		channels_min,channels_max);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_PERIOD_SIZE),
		period_min,period_max);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_PERIODS),
		periods_min,periods_max);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_SAMPLE_BITS),16,16);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_FRAME_BITS),
		16*channels_min,16*channels_max);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_BUFFER_SIZE),
		period_min*periods_min,period_max*periods_max);
	hw->info=SNDRV_PCM_INFO_INTERLEAVED|SNDRV_PCM_INFO_BLOCK_TRANSFER|
		SNDRV_PCM_INFO_PAUSE;
	hw->rmask=0;
	hw->cmask=0;
	return 0;
}

static int alsa_hw_params_check(struct snd_pcm_hw_params*hw,
	uint32_t*rate,uint32_t*channels,uint32_t*period,uint32_t*buffer){
	uint32_t periods;
	uint64_t bytes;
	for(unsigned i=0;i<ARRAY_SIZE(hw->intervals);i++){
		const struct snd_interval*interval=&hw->intervals[i];
		if(interval->min>interval->max)return EINVAL;
		if(!interval->min&&interval->max)return EINVAL;
	}
	*rate=alsa_param_value(hw,SNDRV_PCM_HW_PARAM_RATE,48000);
	*channels=alsa_param_value(hw,SNDRV_PCM_HW_PARAM_CHANNELS,2);
	*period=alsa_param_value(hw,SNDRV_PCM_HW_PARAM_PERIOD_SIZE,1024);
	*buffer=alsa_param_value(hw,SNDRV_PCM_HW_PARAM_BUFFER_SIZE,4096);
	if(!*rate||!*channels||!*period||!*buffer)return EINVAL;
	if(*rate<AUX_AUDIO_MIN_RATE||*rate>AUX_AUDIO_MAX_RATE)return EINVAL;
	if(*channels>AUX_AUDIO_MAX_CHANNELS)return EINVAL;
	if(*period>AUX_AUDIO_MAX_PERIOD_FRAMES)return EINVAL;
	if(*buffer%*period)return EINVAL;
	periods=*buffer / *period;
	if(!periods||periods>AUX_AUDIO_MAX_PERIODS)return EINVAL;
	bytes=(uint64_t)*period*periods*(uint64_t)*channels*2;
	if(bytes>UINT32_MAX)return EOVERFLOW;
	return 0;
}

static wait_queue*alsa_pcm_data_wait(alsa_pcm*pcm){
	return pcm->stream?&pcm->stream->wait:&pcm->data_wait;
}

static void alsa_pcm_wake_data(alsa_pcm*pcm){
	wait_queue_wake_all(&pcm->data_wait);
	if(pcm->stream)wait_queue_wake_all(&pcm->stream->wait);
}

/* End the transfers and drains in progress; the lock is held. */
static void alsa_pcm_interrupt(alsa_pcm*pcm){
	__atomic_add_fetch(&pcm->epoch,1,__ATOMIC_ACQ_REL);
	pcm->draining=false;
	alsa_pcm_wake_data(pcm);
}

static int alsa_pcm_use(alsa_pcm*pcm,alsa_use*use){
	int r=0;
	mutex_lock_uninterruptible(&pcm->lock);
	use->epoch=pcm->epoch;
	use->capacity=pcm->capacity;
	use->frame_bytes=alsa_frame_bytes(pcm);
	if(!use->capacity||!use->frame_bytes)r=EINVAL;
	else if(pcm->reconfig||pcm->draining)r=EBADFD;
	else __atomic_add_fetch(&pcm->users,1,__ATOMIC_ACQ_REL);
	mutex_unlock(&pcm->lock);
	return r;
}

static void alsa_pcm_unuse_locked(alsa_pcm*pcm){
	if(!__atomic_sub_fetch(&pcm->users,1,__ATOMIC_ACQ_REL))
		wait_queue_wake_all(&pcm->user_wait);
}

static void alsa_pcm_unuse(alsa_pcm*pcm){
	mutex_lock_uninterruptible(&pcm->lock);
	alsa_pcm_unuse_locked(pcm);
	mutex_unlock(&pcm->lock);
}

static int alsa_use_check(alsa_pcm*pcm,const alsa_use*use){
	if(__atomic_load_n(&pcm->epoch,__ATOMIC_ACQUIRE)!=use->epoch)
		return EBADFD;
	if(pcm->stream&&__atomic_load_n(&pcm->stream->closing,
		__ATOMIC_ACQUIRE))return ENODEV;
	return 0;
}

/*
 * Get every user off the stream before it changes. The lock is held, dropped
 * while they leave, and held again on return, when none is left.
 */
static int alsa_pcm_quiesce(alsa_pcm*pcm){
	if(pcm->reconfig)return EBUSY;
	pcm->reconfig=true;
	alsa_pcm_interrupt(pcm);
	while(pcm->users){
		mutex_unlock(&pcm->lock);
		(void)wait_event_uninterruptible(&pcm->user_wait,
			!__atomic_load_n(&pcm->users,__ATOMIC_ACQUIRE));
		mutex_lock_uninterruptible(&pcm->lock);
	}
	pcm->reconfig=false;
	return 0;
}

static __attribute__((noinline)) int alsa_hw_params(alsa_pcm*pcm,
	struct snd_pcm_hw_params*hw){
	uint32_t rate,channels,period,buffer,periods;
	audio_params params;
	int r=0;
	r=alsa_hw_params_check(hw,&rate,&channels,&period,&buffer);
	if(r)return r;
	if(!alsa_mask_has(&hw->masks[SNDRV_PCM_HW_PARAM_ACCESS],
	   SNDRV_PCM_ACCESS_RW_INTERLEAVED))
		return EINVAL;
	if(!alsa_mask_has(&hw->masks[SNDRV_PCM_HW_PARAM_FORMAT],
	   SNDRV_PCM_FORMAT_S16_LE))return EINVAL;
	periods=buffer/period;
	if(!periods||periods>AUX_AUDIO_MAX_PERIODS)return EINVAL;
	if((r=alsa_pcm_quiesce(pcm)))return r;
	alsa_close_stream(pcm);
	params=(audio_params){
		.format=AUDIO_FORMAT_S16LE,
		.rate=rate,.channels=channels,
		.period_frames=period,.periods=periods,
	};
	if(pcm->node->card->kind==ALSA_CARD_VIRTUAL)
		r=alsa_open_virtual(pcm,rate,channels,period,periods);
	else{
		audio_endpoint*endpoint=NULL;
		mutex_lock_uninterruptible(&alsa_lock);
		if(pcm->node->card->hardware){
			endpoint=audio_endpoint_find(
				pcm->node->card->hardware->id,
				pcm->capture?"capture":"playback");
			if(endpoint)r=audio_open_kernel(endpoint,&params,
				&pcm->stream);
		}
		mutex_unlock(&alsa_lock);
		if(!endpoint)return ENODEV;
		if(!r){
			pcm->status=pcm->stream->status;
			pcm->capacity=pcm->stream->buffer_frames;
		}
	}
	if(r)return r;
	pcm->params=params;
	r=alsa_hw_refine(pcm,hw);
	if(r){
		alsa_close_stream(pcm);
		return r;
	}
	alsa_mask_clear(&hw->masks[SNDRV_PCM_HW_PARAM_ACCESS]);
	alsa_mask_set(&hw->masks[SNDRV_PCM_HW_PARAM_ACCESS],
		SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	alsa_mask_clear(&hw->masks[SNDRV_PCM_HW_PARAM_FORMAT]);
	alsa_mask_set(&hw->masks[SNDRV_PCM_HW_PARAM_FORMAT],
		SNDRV_PCM_FORMAT_S16_LE);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_RATE),rate,rate);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_CHANNELS),
		channels,channels);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_PERIOD_SIZE),
		period,period);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_PERIODS),
		periods,periods);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_BUFFER_SIZE),
		period*periods,period*periods);
	alsa_interval_set(alsa_interval(hw,SNDRV_PCM_HW_PARAM_BUFFER_BYTES),
		period*periods*(channels*2),period*periods*(channels*2));
	hw->fifo_size=4096;
	pcm->prepared=true;
	pcm->started=false;
	pcm->appl=0;
	return 0;
}

static uint64_t alsa_hw_frames(alsa_pcm*pcm){
	if(pcm->stream)return __atomic_load_n(&pcm->stream->hw_frames,
		__ATOMIC_ACQUIRE);
	if(pcm->status)return __atomic_load_n(&pcm->status->hw_frames,
		__ATOMIC_ACQUIRE);
	return 0;
}

static uint32_t alsa_ring_index(uint64_t frame){
	return (uint32_t)(frame&UINT32_MAX);
}

static uint64_t alsa_appl_frames(alsa_pcm*pcm){
	return __atomic_load_n(&pcm->appl,__ATOMIC_ACQUIRE);
}

/* What playback has queued and the hardware has not reached. */
static uint64_t alsa_queued_frames(alsa_pcm*pcm){
	uint64_t appl=alsa_appl_frames(pcm),hw=alsa_hw_frames(pcm);
	return appl>hw?appl-hw:0;
}

static size_t alsa_playback_avail(alsa_pcm*pcm){
	uint64_t used=alsa_queued_frames(pcm);
	return used>=pcm->capacity?0:(size_t)(pcm->capacity-used);
}

static size_t alsa_capture_avail(alsa_pcm*pcm){
	uint64_t appl=alsa_appl_frames(pcm),hw=alsa_hw_frames(pcm);
	return hw>appl?(size_t)MIN(hw-appl,(uint64_t)SIZE_MAX):0;
}

static size_t alsa_pcm_avail(alsa_pcm*pcm){
	return pcm->capture?alsa_capture_avail(pcm):alsa_playback_avail(pcm);
}

static int alsa_pcm_maybe_start(alsa_pcm*pcm,uint64_t frames){
	if(pcm->started||pcm->paused||!pcm->prepared)return 0;
	if(frames<pcm->start_threshold)return 0;
	return alsa_pcm_start(pcm);
}

static void alsa_pcm_write_data(alsa_pcm*pcm,const void*buf,size_t frames){
	if(pcm->stream)audio_stream_copy_in(pcm->stream,pcm->appl,buf,frames);
	else alsa_copy_ring(pcm->data,pcm->appl,pcm->capacity,buf,0,frames,
		frames,alsa_frame_bytes(pcm));
	__atomic_store_n(&pcm->appl,pcm->appl+frames,__ATOMIC_RELEASE);
	if(pcm->stream){
		__atomic_store_n(&pcm->stream->status->appl_frames,pcm->appl,
			__ATOMIC_RELEASE);
	}else{
		__atomic_store_n(&pcm->ring->write_index,alsa_ring_index(pcm->appl),
			__ATOMIC_RELEASE);
		__atomic_store_n(&pcm->status->appl_frames,pcm->appl,
			__ATOMIC_RELEASE);
	}
}

static void alsa_pcm_read_data(alsa_pcm*pcm,void*buf,size_t frames){
	if(pcm->stream)audio_stream_copy_out(pcm->stream,buf,pcm->appl,frames);
	else alsa_copy_ring(buf,0,frames,pcm->data,pcm->appl,pcm->capacity,
		frames,alsa_frame_bytes(pcm));
	__atomic_store_n(&pcm->appl,pcm->appl+frames,__ATOMIC_RELEASE);
	if(pcm->stream)__atomic_store_n(&pcm->stream->status->appl_frames,
		pcm->appl,__ATOMIC_RELEASE);
	else{
		__atomic_store_n(&pcm->ring->read_index,alsa_ring_index(pcm->appl),
			__ATOMIC_RELEASE);
		__atomic_store_n(&pcm->status->appl_frames,pcm->appl,
			__ATOMIC_RELEASE);
	}
}

/*
 * Move what fits, and wait only when nothing does. Called by a user, without
 * the lock; from is what to play, to where to record. Frames that were moved
 * before an error count as a success, and the next call meets the error.
 */
static int alsa_pcm_transfer(alsa_pcm*pcm,const alsa_use*use,const void*from,
	void*to,size_t frames,bool nonblock,size_t*done){
	size_t at=0;
	int r=0;
	while(at<frames){
		size_t chunk=0;
		mutex_lock_uninterruptible(&pcm->lock);
		r=alsa_use_check(pcm,use);
		if(!r&&pcm->capture)r=alsa_pcm_maybe_start(pcm,frames);
		if(!r)chunk=MIN(frames-at,MIN(alsa_pcm_avail(pcm),
			(size_t)use->capacity));
		if(chunk){
			if(pcm->capture)alsa_pcm_read_data(pcm,
				(uint8_t*)to+at*use->frame_bytes,chunk);
			else alsa_pcm_write_data(pcm,
				(const uint8_t*)from+at*use->frame_bytes,chunk);
			at+=chunk;
		}
		if(!r&&!pcm->capture)r=alsa_pcm_maybe_start(pcm,
			alsa_queued_frames(pcm));
		mutex_unlock(&pcm->lock);
		if(r)break;
		if(chunk)continue;
		if(nonblock){r=EAGAIN;break;}
		r=wait_event_timeout(alsa_pcm_data_wait(pcm),
			alsa_use_check(pcm,use)||alsa_pcm_avail(pcm),
			ALSA_IO_TIMEOUT_MS);
		if(r){
			if(r==ETIMEDOUT)r=EAGAIN;
			break;
		}
	}
	*done=at;
	return at?0:r;
}

static void alsa_status_fill(alsa_pcm*pcm,struct snd_pcm_status*status){
	uint64_t hw=alsa_hw_frames(pcm),appl=pcm->appl;
	uint64_t boundary=ALSA_VIRTUAL_BOUNDARY;
	memzero(status,sizeof(*status));
	if(pcm->draining)status->state=SNDRV_PCM_STATE_DRAINING;
	else if(pcm->started)status->state=SNDRV_PCM_STATE_RUNNING;
	else if(pcm->paused)status->state=SNDRV_PCM_STATE_PAUSED;
	else status->state=pcm->prepared?SNDRV_PCM_STATE_PREPARED:
		SNDRV_PCM_STATE_OPEN;
	status->appl_ptr=appl%boundary;
	status->hw_ptr=hw%boundary;
	if(pcm->capture)status->avail=alsa_capture_avail(pcm);
	else status->avail=alsa_playback_avail(pcm);
	status->avail_max=status->avail;
	status->delay=pcm->capture?(hw>appl?(snd_pcm_sframes_t)(hw-appl):0):
		(appl>hw?(snd_pcm_sframes_t)(appl-hw):0);
	status->suspended_state=SNDRV_PCM_STATE_RUNNING;
	if(!timer_read_timespec(&status->tstamp))status->tstamp=pcm->trigger_tstamp;
	status->trigger_tstamp=pcm->trigger_tstamp;
}

static int alsa_pcm_prepare(alsa_pcm*pcm){
	int r=0;
	if(pcm->stream)r=audio_stream_prepare(pcm->stream);
	else if(pcm->path[0])r=alsa_service_method(pcm->path,"Prepare");
	__atomic_store_n(&pcm->appl,0,__ATOMIC_RELEASE);
	if(pcm->stream){
		__atomic_store_n(&pcm->stream->status->appl_frames,0,
			__ATOMIC_RELEASE);
	}else if(pcm->ring){
		__atomic_store_n(&pcm->ring->read_index,0,__ATOMIC_RELEASE);
		__atomic_store_n(&pcm->ring->write_index,0,__ATOMIC_RELEASE);
	}
	pcm->prepared=!r;
	pcm->started=pcm->paused=false;
	alsa_pcm_wake_data(pcm);
	return r;
}

static int alsa_pcm_start(alsa_pcm*pcm){
	int r=0;
	if(pcm->stream)r=audio_stream_start(pcm->stream);
	else if(pcm->path[0])r=alsa_service_method(pcm->path,"Start");
	if(!r){
		pcm->started=true;
		pcm->paused=false;
		timer_read_timespec(&pcm->trigger_tstamp);
	}
	alsa_pcm_wake_data(pcm);
	return r;
}

static int alsa_pcm_drop(alsa_pcm*pcm){
	int r=0;
	if(pcm->stream)r=audio_stream_stop(pcm->stream);
	else if(pcm->path[0])r=alsa_service_method(pcm->path,"Stop");
	pcm->started=pcm->paused=false;
	alsa_pcm_wake_data(pcm);
	return r;
}

/*
 * Play what is queued, then stop. The lock is held, and dropped while the
 * hardware plays, so that a drop can end the drain and a poll is answered.
 */
static int alsa_pcm_drain(alsa_pcm*pcm,bool nonblock){
	alsa_use use={0};
	uint64_t target;
	int r;
	if(pcm->capture||!alsa_queued_frames(pcm)){
		alsa_pcm_interrupt(pcm);
		return pcm->started?alsa_pcm_drop(pcm):0;
	}
	if(!pcm->prepared||pcm->reconfig)return EBADFD;
	if(!pcm->started&&(r=alsa_pcm_start(pcm)))return r;
	if(nonblock)return EAGAIN;
	alsa_pcm_interrupt(pcm);
	pcm->draining=true;
	use.epoch=pcm->epoch;
	target=pcm->appl;
	__atomic_add_fetch(&pcm->users,1,__ATOMIC_ACQ_REL);
	mutex_unlock(&pcm->lock);
	r=wait_event_timeout(alsa_pcm_data_wait(pcm),
		alsa_use_check(pcm,&use)||alsa_hw_frames(pcm)>=target,
		alsa_queued_frames(pcm)*1000/pcm->params.rate+
		ALSA_IO_TIMEOUT_MS);
	mutex_lock_uninterruptible(&pcm->lock);
	/* A drop, a prepare or a second drain has taken over by now. */
	if(pcm->epoch!=use.epoch)r=r==EINTR?r:0;
	else{
		pcm->draining=false;
		if(!r)r=alsa_use_check(pcm,&use)?:alsa_pcm_drop(pcm);
	}
	alsa_pcm_unuse_locked(pcm);
	return r;
}

static int alsa_pcm_ioctl_xfer(file*fo,bool write,uint64_t value,
	mm_struct*mm){
	alsa_pcm*pcm=fo->private;
	struct snd_xferi xfer;
	alsa_use use;
	void*buffer=NULL;
	size_t done=0;
	int r;
	if(!mm||write==pcm->capture)return EINVAL;
	if(mm_copy_from_user(mm,&xfer,value,sizeof(xfer))!=0)return EFAULT;
	if((r=alsa_pcm_use(pcm,&use)))return r;
	if(!xfer.frames)goto out;
	if(xfer.frames>ALSA_MAX_XFER_BYTES/use.frame_bytes)r=E2BIG;
	else if(!(buffer=malloc(xfer.frames*use.frame_bytes)))r=ENOMEM;
	else if(write&&mm_copy_from_user(mm,buffer,(uintn_t)xfer.buf,
		xfer.frames*use.frame_bytes)!=0)r=EFAULT;
	else r=alsa_pcm_transfer(pcm,&use,buffer,buffer,xfer.frames,
		file_has_flag(fo,FILE_NONBLOCK),&done);
	if(!write&&done&&mm_copy_to_user(mm,(uintn_t)xfer.buf,buffer,
		done*use.frame_bytes)!=0)r=EFAULT;
	free(buffer);
out:
	alsa_pcm_unuse(pcm);
	xfer.result=(snd_pcm_sframes_t)done;
	if(mm_copy_to_user(mm,value,&xfer,sizeof(xfer))!=0&&!r)r=EFAULT;
	return r;
}

static void alsa_pcm_info(const alsa_card*card,bool capture,
	struct snd_pcm_info*info){
	memzero(info,sizeof(*info));
	info->device=0;
	info->subdevice=0;
	info->stream=capture?SNDRV_PCM_STREAM_CAPTURE:SNDRV_PCM_STREAM_PLAYBACK;
	info->card=card->index;
	strlcpy((char*)info->id,card->id,sizeof(info->id));
	strlcpy((char*)info->name,card->name,sizeof(info->name));
	strlcpy((char*)info->subname,capture?"capture0":"playback0",
		sizeof(info->subname));
	info->subdevices_count=1;
	info->subdevices_avail=1;
}

static int alsa_pcm_ioctl_locked(file*fo,uint64_t action,uint64_t value,
	mm_struct*mm,intn_t*result){
	alsa_pcm*pcm=fo?fo->private:NULL;
	int version=SNDRV_PCM_VERSION;
	union{
		struct snd_pcm_info info;
		struct snd_pcm_hw_params hw;
		struct snd_pcm_sw_params sw;
		struct snd_pcm_status status;
		struct snd_pcm_sync_ptr sync;
	}u;
	(void)result;
	if(!pcm||!mm)return EINVAL;
	switch(action){
		case SNDRV_PCM_IOCTL_PVERSION:
			return mm_copy_to_user(mm,value,&version,sizeof(version));
		case SNDRV_PCM_IOCTL_INFO:
			alsa_pcm_info(pcm->card,pcm->capture,&u.info);
			return mm_copy_to_user(mm,value,&u.info,sizeof(u.info));
		case SNDRV_PCM_IOCTL_HW_REFINE:
		case SNDRV_PCM_IOCTL_HW_PARAMS:{
			struct snd_pcm_hw_params*hw=&u.hw;
			int r;
			if(mm_copy_from_user(mm,hw,value,sizeof(*hw))!=0)
				return EFAULT;
			if(action==SNDRV_PCM_IOCTL_HW_REFINE)
				r=alsa_hw_refine(pcm,hw);
			else r=alsa_hw_params(pcm,hw);
			if(!r&&mm_copy_to_user(mm,value,hw,sizeof(*hw))!=0)
				r=EFAULT;
			return r;
		}
		case SNDRV_PCM_IOCTL_HW_FREE:{
			int r=alsa_pcm_quiesce(pcm);
			if(!r)alsa_close_stream(pcm);
			return r;
		}
		case SNDRV_PCM_IOCTL_SW_PARAMS:{
			struct snd_pcm_sw_params*sw=&u.sw;
			if(mm_copy_from_user(mm,sw,value,sizeof(*sw))!=0)
				return EFAULT;
			if(!sw->boundary)sw->boundary=ALSA_VIRTUAL_BOUNDARY;
			pcm->avail_min=sw->avail_min;
			pcm->start_threshold=sw->start_threshold;
			return mm_copy_to_user(mm,value,sw,sizeof(*sw));
		}
		case SNDRV_PCM_IOCTL_STATUS:
		case SNDRV_PCM_IOCTL_STATUS_EXT:{
			alsa_status_fill(pcm,&u.status);
			return mm_copy_to_user(mm,value,&u.status,sizeof(u.status));
		}
		case SNDRV_PCM_IOCTL_DELAY:{
			snd_pcm_sframes_t delay;
			uint64_t hw=alsa_hw_frames(pcm);
			delay=pcm->capture?(hw>pcm->appl?(snd_pcm_sframes_t)
				(hw-pcm->appl):0):(pcm->appl>hw?
				(snd_pcm_sframes_t)(pcm->appl-hw):0);
			return mm_copy_to_user(mm,value,&delay,sizeof(delay));
		}
		case SNDRV_PCM_IOCTL_HWSYNC:return 0;
		case SNDRV_PCM_IOCTL_SYNC_PTR:{
			struct snd_pcm_sync_ptr*sync=&u.sync;
			struct snd_pcm_status status;
			if(mm_copy_from_user(mm,sync,value,sizeof(*sync))!=0)
				return EFAULT;
			alsa_status_fill(pcm,&status);
			sync->s.status.state=status.state;
			sync->s.status.hw_ptr=status.hw_ptr;
			sync->s.status.tstamp=status.tstamp;
			sync->s.status.suspended_state=status.suspended_state;
			sync->c.control.appl_ptr=status.appl_ptr;
			sync->c.control.avail_min=pcm->avail_min;
			return mm_copy_to_user(mm,value,sync,sizeof(*sync));
		}
		case SNDRV_PCM_IOCTL_PREPARE:
		case SNDRV_PCM_IOCTL_RESET:
			alsa_pcm_interrupt(pcm);
			return alsa_pcm_prepare(pcm);
		case SNDRV_PCM_IOCTL_START:return alsa_pcm_start(pcm);
		case SNDRV_PCM_IOCTL_DROP:
			alsa_pcm_interrupt(pcm);
			return alsa_pcm_drop(pcm);
		case SNDRV_PCM_IOCTL_DRAIN:
			return alsa_pcm_drain(pcm,file_has_flag(fo,FILE_NONBLOCK));
		case SNDRV_PCM_IOCTL_PAUSE:{
			bool started=pcm->started;
			int pause,r;
			if(mm_copy_from_user(mm,&pause,value,sizeof(pause))!=0)
				return EFAULT;
			if(!pause)return alsa_pcm_start(pcm);
			r=alsa_pcm_drop(pcm);
			pcm->paused=!r&&started;
			return r;
		}
		case SNDRV_PCM_IOCTL_RESUME:return alsa_pcm_start(pcm);
		default:return ENOTTY;
	}
}

static int alsa_pcm_ioctl(file*fo,uint64_t action,uint64_t value,
	mm_struct*mm,intn_t*result){
	alsa_pcm*pcm=fo?fo->private:NULL;
	int r;
	if(!pcm)return EPIPE;
	if(action==SNDRV_PCM_IOCTL_WRITEI_FRAMES||
	   action==SNDRV_PCM_IOCTL_READI_FRAMES)return alsa_pcm_ioctl_xfer(fo,
		action==SNDRV_PCM_IOCTL_WRITEI_FRAMES,value,mm);
	mutex_lock_uninterruptible(&pcm->lock);
	r=alsa_pcm_ioctl_locked(fo,action,value,mm,result);
	mutex_unlock(&pcm->lock);
	return r;
}

static int alsa_pcm_file_xfer(file*fo,const void*from,void*to,size_t len,
	size_t*done){
	alsa_pcm*pcm=fo?fo->private:NULL;
	alsa_use use;
	size_t frames=0;
	int r;
	if(!pcm||!done||(!from&&!to))return EINVAL;
	*done=0;
	if(pcm->capture!=(to!=NULL))return EINVAL;
	if((r=alsa_pcm_use(pcm,&use)))return r;
	if(len<use.frame_bytes)r=EINVAL;
	else r=alsa_pcm_transfer(pcm,&use,from,to,len/use.frame_bytes,
		file_has_flag(fo,FILE_NONBLOCK),&frames);
	*done=frames*use.frame_bytes;
	alsa_pcm_unuse(pcm);
	return r;
}

static int alsa_pcm_read(file*fo,void*buf,size_t len,size_t*done,off_t*pos){
	(void)pos;
	return alsa_pcm_file_xfer(fo,NULL,buf,len,done);
}

static int alsa_pcm_write(file*fo,const void*buf,size_t len,size_t*done,
	off_t*pos){
	(void)pos;
	return alsa_pcm_file_xfer(fo,buf,NULL,len,done);
}

static void*alsa_poll_stream_get(void*owner){
	audio_stream_get(owner);
	return owner;
}

static void alsa_poll_stream_put(void*owner){
	audio_stream_put(owner);
}

static uint32_t alsa_pcm_poll(file*fo,poll_table*table){
	const uint32_t events=POLLIN|POLLOUT|POLLERR|POLLHUP;
	alsa_pcm*pcm=fo?fo->private:NULL;
	uint32_t mask=0;
	if(!pcm)return POLLNVAL;
	mutex_lock_uninterruptible(&pcm->lock);
	poll_wait_key(fo,&pcm->data_wait,table,events);
	/* The stream may be replaced while the poll sleeps on its queue. */
	if(pcm->stream){
		poll_wait_ref_key(&pcm->stream->wait,table,pcm->stream,
			alsa_poll_stream_get,alsa_poll_stream_put,false,events);
		if(__atomic_load_n(&pcm->stream->closing,__ATOMIC_ACQUIRE))
			mask|=POLLERR|POLLHUP;
	}
	if(alsa_pcm_avail(pcm))mask|=pcm->capture?POLLIN:POLLOUT;
	mutex_unlock(&pcm->lock);
	return mask;
}

static int alsa_pcm_open(file*fo,void*data){
	alsa_pcm_node*node=data;
	alsa_pcm*pcm;
	if(!fo||!node)return EINVAL;
	if(!(pcm=zalloc(sizeof(*pcm))))return ENOMEM;
	pcm->card=node->card;
	pcm->node=node;
	pcm->capture=node->capture;
	pcm->avail_min=1;
	mutex_init(&pcm->lock,"alsa-pcm");
	pcm->user_wait=(wait_queue)wait_queue_initiator("alsa-pcm-user");
	pcm->data_wait=(wait_queue)wait_queue_initiator("alsa-pcm-data");
	fo->private=pcm;
	return 0;
}

/* The last reference to the file is gone, and with it every caller. */
static int alsa_pcm_close(file*fo){
	alsa_pcm*pcm=fo?fo->private:NULL;
	if(!pcm)return 0;
	fo->private=NULL;
	alsa_close_stream(pcm);
	free(pcm);
	return 0;
}

static uint32_t alsa_ctl_count(alsa_card*card){
	if(card->kind!=ALSA_CARD_HARDWARE)return 1;
	return card->hardware?card->hardware->ncontrols:0;
}

static const char*alsa_ctl_name(alsa_card*card,unsigned index){
	if(card->kind==ALSA_CARD_HARDWARE){
		if(!card->hardware)return NULL;
		if(index>=card->hardware->ncontrols)return NULL;
		return card->hardware->controls[index].name;
	}
	return index?"": "Master Playback Volume";
}

static int alsa_ctl_get(alsa_card*card,unsigned index,int32_t*value){
	if(!value)return EINVAL;
	if(card->kind==ALSA_CARD_HARDWARE){
		if(!card->hardware)return ENODEV;
		return audio_card_control_get(card->hardware,index,value);
	}
	if(index)return EINVAL;
	*value=card->virtual_volume;
	return 0;
}

static int alsa_ctl_set(alsa_card*card,unsigned index,int32_t value){
	if(card->kind==ALSA_CARD_HARDWARE){
		if(!card->hardware)return ENODEV;
		return audio_card_control_set(card->hardware,index,value);
	}
	if(index||value<0||value>100)return EINVAL;
	card->virtual_volume=value;
	(void)alsa_service_master_set(value);
	return 0;
}

static int alsa_ctl_find(alsa_card*card,const struct snd_ctl_elem_id*id){
	unsigned count=alsa_ctl_count(card);
	if(id->numid){
		if(id->numid>count)return -1;
		return (int)id->numid-1;
	}
	for(unsigned i=0;i<count;i++){
		const char*name=alsa_ctl_name(card,i);
		if(name&&!strncmp(name,(const char*)id->name,
		   SNDRV_CTL_ELEM_ID_NAME_MAXLEN))return (int)i;
	}
	return -1;
}

static int alsa_ctl_id(alsa_card*card,unsigned index,
	struct snd_ctl_elem_id*id){
	const char*name=alsa_ctl_name(card,index);
	if(!name)return EINVAL;
	memzero(id,sizeof(*id));
	id->numid=index+1;
	id->iface=SNDRV_CTL_ELEM_IFACE_MIXER;
	strlcpy((char*)id->name,name,sizeof(id->name));
	return 0;
}

static int alsa_ctl_ioctl_locked(file*fo,uint64_t action,uint64_t value,
	mm_struct*mm,intn_t*result){
	alsa_card*card=fo?fo->private:NULL;
	int version=SNDRV_CTL_VERSION;
	(void)result;
	if(!card||!mm)return EINVAL;
	switch(action){
		case SNDRV_CTL_IOCTL_PVERSION:
			return mm_copy_to_user(mm,value,&version,sizeof(version));
		case SNDRV_CTL_IOCTL_SUBSCRIBE_EVENTS:{
			int events=0;
			if(mm_copy_from_user(mm,&events,value,sizeof(events))!=0)
				return EFAULT;
			events=0;
			return mm_copy_to_user(mm,value,&events,sizeof(events));
		}
		case SNDRV_CTL_IOCTL_CARD_INFO:{
			struct snd_ctl_card_info info;
			memzero(&info,sizeof(info));
			info.card=card->index;
			strlcpy((char*)info.id,card->id,sizeof(info.id));
			strlcpy((char*)info.driver,card->driver,
				sizeof(info.driver));
			strlcpy((char*)info.name,card->name,sizeof(info.name));
			strlcpy((char*)info.longname,card->longname,
				sizeof(info.longname));
			strlcpy((char*)info.mixername,"AuxiliaryOS mixer",
				sizeof(info.mixername));
			strlcpy((char*)info.components,card->components,
				sizeof(info.components));
			return mm_copy_to_user(mm,value,&info,sizeof(info));
		}
		case SNDRV_CTL_IOCTL_PCM_NEXT_DEVICE:{
			int device;
			if(mm_copy_from_user(mm,&device,value,sizeof(device))!=0)
				return EFAULT;
			device=card->present&&device<0?0:-1;
			return mm_copy_to_user(mm,value,&device,sizeof(device));
		}
		case SNDRV_CTL_IOCTL_PCM_INFO:{
			struct snd_pcm_info info;
			if(mm_copy_from_user(mm,&info,value,sizeof(info))!=0)
				return EFAULT;
			if(info.stream!=SNDRV_PCM_STREAM_PLAYBACK&&
			   info.stream!=SNDRV_PCM_STREAM_CAPTURE)return EINVAL;
			if(!card->present||info.device||info.subdevice)return ENXIO;
			alsa_pcm_info(card,info.stream==SNDRV_PCM_STREAM_CAPTURE,
				&info);
			return mm_copy_to_user(mm,value,&info,sizeof(info));
		}
		/* There is one subdevice, so every preference is met. */
		case SNDRV_CTL_IOCTL_PCM_PREFER_SUBDEVICE:{
			int subdevice;
			return mm_copy_from_user(mm,&subdevice,value,
				sizeof(subdevice))!=0?EFAULT:0;
		}
		case SNDRV_CTL_IOCTL_ELEM_LIST:{
			struct snd_ctl_elem_list list;
			struct snd_ctl_elem_id ids[32];
			unsigned count=alsa_ctl_count(card),n=0;
			if(mm_copy_from_user(mm,&list,value,sizeof(list))!=0)
				return EFAULT;
			if(list.offset<count&&list.space){
				n=MIN(count-list.offset,MIN(list.space,32U));
				for(unsigned i=0;i<n;i++)
					alsa_ctl_id(card,list.offset+i,&ids[i]);
				if(mm_copy_to_user(mm,(uintn_t)list.pids,ids,
				   n*sizeof(ids[0]))!=0)return EFAULT;
			}
			list.used=n;
			list.count=count;
			return mm_copy_to_user(mm,value,&list,sizeof(list));
		}
		case SNDRV_CTL_IOCTL_ELEM_INFO:{
			struct snd_ctl_elem_info info;
			int index;
			int32_t value_now;
			if(mm_copy_from_user(mm,&info,value,sizeof(info))!=0)
				return EFAULT;
			index=alsa_ctl_find(card,&info.id);
			if(index<0)return ENOENT;
			if(alsa_ctl_get(card,(unsigned)index,&value_now))return EIO;
			memzero(&info,sizeof(info));
			alsa_ctl_id(card,(unsigned)index,&info.id);
			info.type=SNDRV_CTL_ELEM_TYPE_INTEGER;
			info.access=SNDRV_CTL_ELEM_ACCESS_READWRITE;
			info.count=1;
			if(card->kind==ALSA_CARD_HARDWARE){
				info.value.integer.min=card->hardware->controls[index].min;
				info.value.integer.max=card->hardware->controls[index].max;
				info.value.integer.step=card->hardware->controls[index].step;
			}else{
				info.value.integer.min=0;
				info.value.integer.max=100;
				info.value.integer.step=1;
			}
			return mm_copy_to_user(mm,value,&info,sizeof(info));
		}
		case SNDRV_CTL_IOCTL_ELEM_READ:{
			struct snd_ctl_elem_value elem;
			int index;
			int32_t number;
			if(mm_copy_from_user(mm,&elem,value,sizeof(elem))!=0)
				return EFAULT;
			index=alsa_ctl_find(card,&elem.id);
			if(index<0)return ENOENT;
			if(alsa_ctl_get(card,(unsigned)index,&number))return EIO;
			memzero(&elem.value,sizeof(elem.value));
			elem.value.integer.value[0]=number;
			return mm_copy_to_user(mm,value,&elem,sizeof(elem));
		}
		case SNDRV_CTL_IOCTL_ELEM_WRITE:{
			struct snd_ctl_elem_value elem;
			int index;
			if(mm_copy_from_user(mm,&elem,value,sizeof(elem))!=0)
				return EFAULT;
			index=alsa_ctl_find(card,&elem.id);
			if(index<0)return ENOENT;
			return alsa_ctl_set(card,(unsigned)index,
				(int32_t)elem.value.integer.value[0]);
		}
		default:return ENOTTY;
	}
}

static int alsa_ctl_set_unlocked(alsa_card*card,unsigned index,int32_t value){
	audio_card*hardware=NULL;
	int r;
	if(!card)return EINVAL;
	if(card->kind==ALSA_CARD_HARDWARE){
		mutex_lock_uninterruptible(&alsa_lock);
		hardware=card->hardware;
		if(hardware)audio_card_get(hardware);
		mutex_unlock(&alsa_lock);
		if(!hardware)return ENODEV;
		r=audio_card_control_set(hardware,index,value);
		audio_card_put(hardware);
		return r;
	}
	return alsa_ctl_set(card,index,value);
}

static int alsa_ctl_ioctl(file*fo,uint64_t action,uint64_t value,
	mm_struct*mm,intn_t*result){
	if(action==SNDRV_CTL_IOCTL_ELEM_WRITE){
		alsa_card*card=fo?fo->private:NULL;
		struct snd_ctl_elem_value elem;
		perm_cred cred;
		int index;
		int32_t number;
		if(!card||!mm)return EINVAL;
		perm_cred_current(&cred);
		if(!perm_capable(&cred,NS_CAP_SYS_ADMIN))return EPERM;
		if(mm_copy_from_user(mm,&elem,value,sizeof(elem))!=0)return EFAULT;
		mutex_lock_uninterruptible(&alsa_lock);
		index=alsa_ctl_find(card,&elem.id);
		mutex_unlock(&alsa_lock);
		if(index<0)return ENOENT;
		number=(int32_t)elem.value.integer.value[0];
		return alsa_ctl_set_unlocked(card,(unsigned)index,number);
	}
	int r;
	mutex_lock_uninterruptible(&alsa_lock);
	r=alsa_ctl_ioctl_locked(fo,action,value,mm,result);
	mutex_unlock(&alsa_lock);
	return r;
}

static int alsa_register_nodes(alsa_card*card){
	char name[32];
	/* A client opens the control device before a PCM; writes are checked. */
	uint32_t control_mode=0666;
	uint32_t capture_mode=0600;
	uint32_t playback_mode=card->kind==ALSA_CARD_VIRTUAL?0666:0600;
	int r;
	snprintf(name,sizeof(name),"snd/controlC%u",card->index);
	r=devfs_register(name,FILE_CHAR,makedev(ALSA_MAJOR,card->index*16),
		control_mode,&alsa_ctl_ops,card);
	if(r)return r;
	if((card->playback=zalloc(sizeof(*card->playback)))){
		card->playback->card=card;
		card->playback->capture=false;
		snprintf(name,sizeof(name),"snd/pcmC%uD0p",card->index);
		r=devfs_register(name,FILE_CHAR,
			makedev(ALSA_MAJOR,card->index*16+1),
			playback_mode,&alsa_pcm_ops,card->playback);
		if(r)return r;
	}
	if((card->capture=zalloc(sizeof(*card->capture)))){
		card->capture->card=card;
		card->capture->capture=true;
		snprintf(name,sizeof(name),"snd/pcmC%uD0c",card->index);
		r=devfs_register(name,FILE_CHAR,
			makedev(ALSA_MAJOR,card->index*16+2),
			capture_mode,&alsa_pcm_ops,card->capture);
		if(r)return r;
	}
	return 0;
}

static int alsa_card_add_hardware(audio_card*hardware){
	alsa_card*card=NULL;
	mutex_lock_uninterruptible(&alsa_lock);
	if(alsa_card_count>=ALSA_MAX_CARDS){
		mutex_unlock(&alsa_lock);
		return ENOSPC;
	}
	for(unsigned i=1;i<alsa_card_count;i++){
		if(!alsa_cards[i].hardware){
			card=&alsa_cards[i];
			break;
		}
	}
	if(!card&&alsa_card_count<ALSA_MAX_CARDS){
		card=&alsa_cards[alsa_card_count++];
		card->index=card-alsa_cards;
	}
	if(!card){
		mutex_unlock(&alsa_lock);
		return ENOSPC;
	}
	card->kind=ALSA_CARD_HARDWARE;
	card->hardware=hardware;
	card->present=true;
	strlcpy(card->id,hardware->id,sizeof(card->id));
	strlcpy(card->driver,hardware->driver,sizeof(card->driver));
	strlcpy(card->name,hardware->model,sizeof(card->name));
	snprintf(card->longname,sizeof(card->longname),"%s (%s)",
		hardware->model,hardware->driver);
	strlcpy(card->components,hardware->components,
		sizeof(card->components));
	int r=alsa_register_nodes(card);
	mutex_unlock(&alsa_lock);
	return r;
}

int audio_alsa_card_add(audio_card*hardware){
	if(!hardware)return 0;
	if(!alsa_ready){
		mutex_lock_uninterruptible(&alsa_lock);
		if(alsa_npending<AUDIO_MAX_CARDS)
			alsa_pending[alsa_npending++]=hardware;
		mutex_unlock(&alsa_lock);
		return 0;
	}
	return alsa_card_add_hardware(hardware);
}

void audio_alsa_card_remove(audio_card*hardware){
	alsa_card*card=NULL;
	char name[32];
	if(!hardware)return;
	mutex_lock_uninterruptible(&alsa_lock);
	for(unsigned i=0;i<alsa_npending;){
		if(alsa_pending[i]==hardware){
			alsa_pending[i]=alsa_pending[--alsa_npending];
			continue;
		}
		i++;
	}
	for(unsigned i=1;i<alsa_card_count;i++)
		if(alsa_cards[i].hardware==hardware){
			card=&alsa_cards[i];
			break;
		}
	if(card){
		card->present=false;
		card->hardware=NULL;
		snprintf(name,sizeof(name),"snd/controlC%u",card->index);
		(void)devfs_unregister(name,FILE_CHAR,
			makedev(ALSA_MAJOR,card->index*16));
		snprintf(name,sizeof(name),"snd/pcmC%uD0p",card->index);
		(void)devfs_unregister(name,FILE_CHAR,
			makedev(ALSA_MAJOR,card->index*16+1));
		snprintf(name,sizeof(name),"snd/pcmC%uD0c",card->index);
		(void)devfs_unregister(name,FILE_CHAR,
			makedev(ALSA_MAJOR,card->index*16+2));
	}
	mutex_unlock(&alsa_lock);
}

static int alsa_init_virtual(void){
	alsa_card*card=&alsa_cards[0];
	card->index=0;
	card->kind=ALSA_CARD_VIRTUAL;
	card->present=true;
	card->virtual_volume=80;
	strlcpy(card->id,"AuxiliaryOS",sizeof(card->id));
	strlcpy(card->driver,"audiod",sizeof(card->driver));
	strlcpy(card->name,"AuxiliaryOS",sizeof(card->name));
	strlcpy(card->longname,"AuxiliaryOS mixed audio",sizeof(card->longname));
	strlcpy(card->components,"audiod",sizeof(card->components));
	alsa_card_count=1;
	(void)alsa_service_master_get(&card->virtual_volume);
	return alsa_register_nodes(card);
}

static void audio_alsa_init(void){
	int r;
	if((r=devfs_mkdir("snd")))goto fail;
	if((r=alsa_init_virtual()))goto fail;
	r=devfs_register("snd/timer",FILE_CHAR,
		makedev(ALSA_MAJOR,255),0666,&alsa_timer_ops,NULL);
	if(r&&r!=EEXIST)goto fail;
	mutex_lock_uninterruptible(&alsa_lock);
	alsa_ready=true;
	unsigned pending=alsa_npending;
	audio_card*cards[AUDIO_MAX_CARDS];
	memcpy(cards,alsa_pending,sizeof(cards));
	alsa_npending=0;
	mutex_unlock(&alsa_lock);
	for(unsigned i=0;i<pending;i++)alsa_card_add_hardware(cards[i]);
	log_info("audio: ALSA compatibility cards ready");
	return;
fail:
	log_error("audio: ALSA init failed: %d",r);
}
REGISTER_TASK_INIT(audio_alsa_init);

#ifdef CONFIG_SELFTEST
static bool alsa_hw_params_zero_period(void){
	alsa_card card={.kind=ALSA_CARD_VIRTUAL,.present=true};
	alsa_pcm_node node={.card=&card};
	alsa_pcm pcm={.card=&card,.node=&node};
	struct snd_pcm_hw_params hw;
	memzero(&hw,sizeof(hw));
	alsa_mask_set(&hw.masks[SNDRV_PCM_HW_PARAM_ACCESS],
		SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	alsa_mask_set(&hw.masks[SNDRV_PCM_HW_PARAM_FORMAT],
		SNDRV_PCM_FORMAT_S16_LE);
	alsa_interval_set(alsa_interval(&hw,SNDRV_PCM_HW_PARAM_RATE),
		48000,48000);
	alsa_interval_set(alsa_interval(&hw,SNDRV_PCM_HW_PARAM_CHANNELS),
		2,2);
	alsa_interval_set(alsa_interval(&hw,SNDRV_PCM_HW_PARAM_PERIOD_SIZE),
		0,0);
	alsa_interval_set(alsa_interval(&hw,SNDRV_PCM_HW_PARAM_PERIODS),
		4,4);
	alsa_interval_set(alsa_interval(&hw,SNDRV_PCM_HW_PARAM_BUFFER_SIZE),
		4096,4096);
	return alsa_hw_params(&pcm,&hw)==EINVAL;
}

static bool alsa_hw_params_bad_interval(void){
	alsa_card card={.kind=ALSA_CARD_VIRTUAL,.present=true};
	alsa_pcm_node node={.card=&card};
	alsa_pcm pcm={.card=&card,.node=&node};
	struct snd_pcm_hw_params hw;
	memzero(&hw,sizeof(hw));
	alsa_mask_set(&hw.masks[SNDRV_PCM_HW_PARAM_ACCESS],
		SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	alsa_mask_set(&hw.masks[SNDRV_PCM_HW_PARAM_FORMAT],
		SNDRV_PCM_FORMAT_S16_LE);
	alsa_interval_set(alsa_interval(&hw,SNDRV_PCM_HW_PARAM_RATE),
		48000,48000);
	alsa_interval_set(alsa_interval(&hw,SNDRV_PCM_HW_PARAM_CHANNELS),
		2,2);
	alsa_interval_set(alsa_interval(&hw,SNDRV_PCM_HW_PARAM_PERIOD_SIZE),
		8192,16);
	alsa_interval_set(alsa_interval(&hw,SNDRV_PCM_HW_PARAM_PERIODS),
		4,4);
	alsa_interval_set(alsa_interval(&hw,SNDRV_PCM_HW_PARAM_BUFFER_SIZE),
		4096,4096);
	return alsa_hw_params(&pcm,&hw)==EINVAL;
}

static bool alsa_hw_refine_removed(void){
	alsa_card card={.kind=ALSA_CARD_HARDWARE};
	alsa_pcm_node node={.card=&card};
	alsa_pcm pcm={.card=&card,.node=&node};
	struct snd_pcm_hw_params hw;
	memzero(&hw,sizeof(hw));
	return alsa_hw_refine(&pcm,&hw)==ENODEV;
}

static bool alsa_start_threshold_test(void){
	alsa_pcm pcm={.prepared=true,.start_threshold=8,.appl=4};
	if(alsa_pcm_maybe_start(&pcm,alsa_queued_frames(&pcm))||pcm.started)
		return false;
	pcm.appl=8;
	return !alsa_pcm_maybe_start(&pcm,alsa_queued_frames(&pcm))&&
		pcm.started;
}

typedef struct alsa_transfer_fixture{
	alsa_card card;
	alsa_pcm_node node;
	audio_endpoint endpoint;
	audio_stream stream;
	aux_audio_status status;
	int16_t ring[8],samples[12];
	alsa_pcm pcm;
	size_t done;
	int result;
}alsa_transfer_fixture;

static alsa_transfer_fixture*alsa_transfer_setup(void){
	alsa_transfer_fixture*f=zalloc(sizeof(*f));
	if(!f)return NULL;
	f->node.card=&f->card;
	f->stream.endpoint=&f->endpoint;
	f->stream.status=&f->status;
	f->stream.buffer=(uint8_t*)f->ring;
	f->stream.buffer_frames=ARRAY_SIZE(f->ring);
	f->stream.frame_bytes=sizeof(f->ring[0]);
	f->stream.params=(audio_params){.rate=48000,.channels=1};
	f->stream.wait=(wait_queue)wait_queue_initiator("alsa-test-stream");
	mutex_init(&f->stream.control,"alsa-test-stream");
	f->pcm.card=&f->card;
	f->pcm.node=&f->node;
	f->pcm.stream=&f->stream;
	f->pcm.status=&f->status;
	f->pcm.params=f->stream.params;
	f->pcm.capacity=f->stream.buffer_frames;
	f->pcm.prepared=true;
	f->pcm.start_threshold=ALSA_VIRTUAL_BOUNDARY;
	f->pcm.user_wait=(wait_queue)wait_queue_initiator("alsa-test-user");
	f->pcm.data_wait=(wait_queue)wait_queue_initiator("alsa-test-data");
	mutex_init(&f->pcm.lock,"alsa-test-pcm");
	for(unsigned i=0;i<ARRAY_SIZE(f->samples);i++)
		f->samples[i]=(int16_t)(i+1);
	return f;
}

static int alsa_transfer_run(alsa_transfer_fixture*f,bool nonblock){
	alsa_use use;
	int r=alsa_pcm_use(&f->pcm,&use);
	f->done=0;
	if(r)return r;
	r=alsa_pcm_transfer(&f->pcm,&use,f->samples,NULL,
		ARRAY_SIZE(f->samples),nonblock,&f->done);
	alsa_pcm_unuse(&f->pcm);
	return r;
}

static int alsa_transfer_worker(void*priv){
	alsa_transfer_fixture*f=priv;
	f->result=alsa_transfer_run(f,false);
	return 0;
}

static int alsa_drain_worker(void*priv){
	alsa_transfer_fixture*f=priv;
	mutex_lock_uninterruptible(&f->pcm.lock);
	f->result=alsa_pcm_drain(&f->pcm,false);
	mutex_unlock(&f->pcm.lock);
	return 0;
}

static task*alsa_transfer_start(alsa_transfer_fixture*f,runnable_t entry){
	task*t=task_create_kernel_ex("alsa-transfer",entry,f,
		TASK_PRIORITY_DEFAULT,false);
	PANIC_IF(!t||task_start(t),"audio-alsa: cannot start a transfer");
	selftest_wait_while(!__atomic_load_n(&f->pcm.users,__ATOMIC_ACQUIRE))
		task_msleep(1);
	return t;
}

static bool alsa_transfer_partial_test(void){
	alsa_transfer_fixture*f=alsa_transfer_setup();
	bool good;
	if(!f)return false;
	good=!alsa_transfer_run(f,true)&&f->done==8&&f->pcm.appl==8&&
		f->ring[7]==8;
	good=good&&alsa_transfer_run(f,true)==EAGAIN&&!f->done;
	audio_stream_advance(&f->stream,3);
	good=good&&!alsa_transfer_run(f,true)&&f->done==3&&f->ring[2]==3;
	good=good&&!f->pcm.users;
	free(f);
	return good;
}

static bool alsa_transfer_quiesce_test(void){
	alsa_transfer_fixture*f=alsa_transfer_setup();
	task*t;
	bool good;
	if(!f)return false;
	t=alsa_transfer_start(f,alsa_transfer_worker);
	mutex_lock_uninterruptible(&f->pcm.lock);
	good=!alsa_pcm_quiesce(&f->pcm)&&!f->pcm.users;
	/* From here the stream may go: nobody may look at it again. */
	f->pcm.stream=NULL;
	f->pcm.capacity=0;
	mutex_unlock(&f->pcm.lock);
	PANIC_IF(task_join(t,NULL),"audio-alsa: cannot join a transfer");
	good=good&&(f->result==EBADFD||f->result==EINVAL||
		(!f->result&&f->done<=8));
	free(f);
	return good;
}

static bool alsa_drain_test(bool drop){
	alsa_transfer_fixture*f=alsa_transfer_setup();
	task*t;
	bool good;
	if(!f)return false;
	good=!alsa_transfer_run(f,true)&&!f->pcm.started;
	t=alsa_transfer_start(f,alsa_drain_worker);
	mutex_lock_uninterruptible(&f->pcm.lock);
	good=good&&f->pcm.started&&f->pcm.draining;
	if(drop){
		alsa_pcm_interrupt(&f->pcm);
		good=good&&!alsa_pcm_drop(&f->pcm);
	}
	mutex_unlock(&f->pcm.lock);
	if(!drop)audio_stream_advance(&f->stream,8);
	PANIC_IF(task_join(t,NULL),"audio-alsa: cannot join a drain");
	good=good&&!f->result&&!f->pcm.started&&!f->pcm.draining&&
		!f->pcm.users;
	free(f);
	return good;
}

static bool alsa_ring_index_wrap_test(void){
	return alsa_ring_index((uint64_t)UINT32_MAX+5U)==4U&&
		alsa_ring_index((uint64_t)UINT32_MAX)==UINT32_MAX;
}

static completion alsa_refine_entered,alsa_refine_release;
static audio_card*alsa_refine_card;
static struct snd_pcm_hw_params alsa_refine_hw;
static int alsa_refine_result;
static bool alsa_refine_waiting,alsa_refine_freed;

static void alsa_refine_pause(void){
	__atomic_store_n(&alsa_refine_waiting,true,__ATOMIC_RELEASE);
	complete(&alsa_refine_entered);
	wait_for_completion(&alsa_refine_release);
	__atomic_store_n(&alsa_refine_waiting,false,__ATOMIC_RELEASE);
}

static void alsa_refine_card_freed(audio_card*card){
	if(card!=__atomic_load_n(&alsa_refine_card,__ATOMIC_ACQUIRE))return;
	if(__atomic_load_n(&alsa_refine_waiting,__ATOMIC_ACQUIRE))
		__atomic_store_n(&alsa_refine_freed,true,__ATOMIC_RELEASE);
}

static int alsa_refine_worker(void*priv){
	alsa_refine_result=alsa_hw_refine(priv,&alsa_refine_hw);
	return 0;
}

static int alsa_refine_unregister_worker(void*priv){
	wait_for_completion(&alsa_refine_entered);
	audio_card_unregister(priv);
	complete(&alsa_refine_release);
	return 0;
}

static task*alsa_refine_start(const char*name,runnable_t entry,void*priv){
	task*t=task_create_kernel_ex(name,entry,priv,TASK_PRIORITY_DEFAULT,
		false);
	PANIC_IF(!t||task_start(t),"audio-alsa: cannot start %s",name);
	return t;
}

static bool alsa_hw_refine_unplug(void){
	audio_card*card=zalloc(sizeof(*card));
	alsa_card fake={.kind=ALSA_CARD_HARDWARE};
	alsa_pcm_node node={.card=&fake};
	alsa_pcm pcm={.card=&fake,.node=&node};
	task *refine_task,*unregister_task;
	struct snd_interval *rate,*channels,*period,*periods;
	int join_result;
	bool good;
	if(!card)return false;
	card->refs=1;
	card->nendpoints=1;
	strlcpy(card->id,"alsa-refine-test",sizeof(card->id));
	card->endpoints[0].card=card;
	card->endpoints[0].caps=(audio_caps){
		.rate_min=44100,.rate_max=48000,
		.channels_min=1,.channels_max=2,
		.period_frames_min=64,.period_frames_max=4096,
		.periods_min=2,.periods_max=8,
	};
	fake.hardware=card;
	completion_init(&alsa_refine_entered,"alsa-refine-entered");
	completion_init(&alsa_refine_release,"alsa-refine-release");
	__atomic_store_n(&alsa_refine_card,card,__ATOMIC_RELEASE);
	__atomic_store_n(&alsa_refine_waiting,false,__ATOMIC_RELEASE);
	__atomic_store_n(&alsa_refine_freed,false,__ATOMIC_RELEASE);
	alsa_refine_result=-1;
	memzero(&alsa_refine_hw,sizeof(alsa_refine_hw));
	audio_card_test_publish(card);
	audio_card_test_set_free_hook(alsa_refine_card_freed);
	alsa_refine_test_hook=alsa_refine_pause;
	unregister_task=alsa_refine_start("alsa-unregister",
		alsa_refine_unregister_worker,card);
	refine_task=alsa_refine_start("alsa-refine",alsa_refine_worker,&pcm);
	join_result=task_join(refine_task,NULL);
	join_result|=task_join(unregister_task,NULL);
	PANIC_IF(join_result,
		"audio-alsa: cannot join refine test tasks");
	audio_card_test_set_free_hook(NULL);
	alsa_refine_test_hook=NULL;
	good=alsa_refine_result==0&&
		!__atomic_load_n(&alsa_refine_freed,__ATOMIC_ACQUIRE);
	rate=alsa_interval(&alsa_refine_hw,SNDRV_PCM_HW_PARAM_RATE);
	channels=alsa_interval(&alsa_refine_hw,SNDRV_PCM_HW_PARAM_CHANNELS);
	period=alsa_interval(&alsa_refine_hw,SNDRV_PCM_HW_PARAM_PERIOD_SIZE);
	periods=alsa_interval(&alsa_refine_hw,SNDRV_PCM_HW_PARAM_PERIODS);
	good=good&&rate&&rate->min==44100&&rate->max==48000&&
		channels&&channels->min==1&&channels->max==2&&
		period&&period->min==64&&period->max==4096&&
		periods&&periods->min==2&&periods->max==8;
	return good;
}

static int audio_alsa_selftest(void){
	unsigned passed=0,failed=0;
	struct{
		uint32_t channels;
		int64_t ring_size,status_size,frame_bytes,capacity;
		bool good;
	}cases[]={
		{2,4160,4096,4,1024,true},
		{2,4096,4096,4,1024,false},
		{2,64,4096,4,1024,false},
		{2,4160,4096,4,65536,false},
		{0,4160,4096,0,1024,false},
		{9,4160,4096,18,1024,false},
		{2,4160,2048,4,1024,false},
	};
	for(unsigned i=0;i<sizeof(cases)/sizeof(cases[0]);i++){
		bool ok=alsa_ring_geometry_ok(cases[i].channels,
			cases[i].ring_size,cases[i].status_size,
			cases[i].frame_bytes,cases[i].capacity);
		if(ok==cases[i].good)passed++;
		else failed++;
	}
	if(alsa_hw_params_zero_period())passed++;
	else failed++;
	if(alsa_hw_params_bad_interval())passed++;
	else failed++;
	if(alsa_hw_refine_removed())passed++;
	else failed++;
	if(alsa_hw_refine_unplug())passed++;
	else failed++;
	if(alsa_start_threshold_test())passed++;
	else failed++;
	if(alsa_ring_index_wrap_test())passed++;
	else failed++;
	if(alsa_transfer_partial_test())passed++;
	else failed++;
	if(alsa_transfer_quiesce_test())passed++;
	else failed++;
	if(alsa_drain_test(false))passed++;
	else failed++;
	if(alsa_drain_test(true))passed++;
	else failed++;
	log_info("audio-alsa self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(audio_alsa,"audio-alsa",
	"ALSA shared ring geometry",audio_alsa_selftest,SELFTEST_DEFAULT);
#endif
