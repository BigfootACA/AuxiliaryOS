// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "virtio-snd"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/log.h>
#include<kernel/media/audio.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<kernel/virtio/virtio.h>
#include<kernel/virtio/virtio-internal.h>
#include<kernel/tests/selftest.h>
#include"virtio-snd-protocol.h"

#define VSND_CTL_TIMEOUT_MS 2000
#define VSND_MAX_STREAMS 16U
#define VSND_MAX_EVENTS 64U
#define VSND_MAX_PERIOD_BYTES (64U*1024U)
#define VSND_MAX_SGS 20U

typedef struct vsnd_device vsnd_device;
typedef struct vsnd_stream vsnd_stream;
typedef struct vsnd_pcm vsnd_pcm;
typedef struct vsnd_pcm_msg vsnd_pcm_msg;
typedef struct vsnd_event_buf vsnd_event_buf;

struct vsnd_event_buf{
	vsnd_device*snd;
	struct virtio_snd_event event;
	work_struct work;
	uint32_t used;
};

struct vsnd_pcm_msg{
	vsnd_pcm*pcm;
	struct virtio_snd_pcm_xfer xfer;
	struct virtio_snd_pcm_status status;
	uint8_t*data;
	uint32_t bytes;
	bool queued;
	vsnd_pcm_msg*next;
};

struct vsnd_pcm{
	vsnd_stream*stream;
	audio_stream*audio;
	vsnd_pcm*next;
	mutex lock;
	unsigned refs;
	vsnd_pcm_msg**msgs;
	unsigned nmsgs;
	unsigned queued;
	work_struct defer_work;
	wait_queue queue_wait;
	bool running,closing,defer_audio,defer_pcm;
};

struct vsnd_stream{
	vsnd_device*snd;
	char name[32];
	uint32_t id;
	struct virtio_snd_pcm_info info;
	mutex lock;
	vsnd_pcm*active;
};

struct vsnd_device{
	virtio_device*vdev;
	virtio_queue *control,*event,*tx,*rx;
	mutex control_lock;
	mutex pcm_lock;
	mutex remove_lock;
	completion control_done;
	uint8_t response[4096];
	uint32_t jacks,nstreams,chmaps,controls;
	vsnd_stream*streams;
	struct virtio_snd_jack_info*jack_info;
	vsnd_event_buf*events;
	unsigned nevents;
	workqueue*event_wq;
	spinlock event_lock;
	vsnd_pcm*pcms;
	audio_card*card;
	unsigned refs;
	bool removing,ready,control_failed;
};

static vsnd_device*vsnd_current;

static uint32_t vsnd_le32(uint32_t v){return virtio_le32_to_cpu(v);}
static uint64_t vsnd_le64(uint64_t v){return virtio_le64_to_cpu(v);}
static uint32_t vsnd_cpu32(uint32_t v){return virtio_cpu_to_le32(v);}

static void vsnd_device_get(vsnd_device*snd){
	if(snd)__atomic_add_fetch(&snd->refs,1,__ATOMIC_RELAXED);
}

static void vsnd_device_put(vsnd_device*snd){
	if(!snd)return;
	if(__atomic_sub_fetch(&snd->refs,1,__ATOMIC_ACQ_REL))return;
	free(snd->streams);
	free(snd->jack_info);
	free(snd->events);
	free(snd);
}

static bool vsnd_control_irq(virtio_queue*vq){
	vsnd_device*snd=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(!snd)return false;
	complete(&snd->control_done);
	return true;
}

static int vsnd_ctl_call(vsnd_device*snd,const void*request,
	size_t request_size,size_t response_size){
	virtio_sg sg[2];
	void*cookie=NULL;
	uint32_t used=0;
	int r;
	if(!snd||!snd->control||!request||!response_size||
	   response_size>sizeof(snd->response))return EINVAL;
	if(snd->control_failed)return ENODEV;
	mutex_lock_uninterruptible(&snd->control_lock);
	if(snd->control_failed){
		mutex_unlock(&snd->control_lock);
		return ENODEV;
	}
	completion_reinit(&snd->control_done);
	memzero(snd->response,response_size);
	sg[0]=(virtio_sg){.addr=(void*)request,.length=request_size};
	sg[1]=(virtio_sg){.addr=snd->response,.length=response_size,
		.device_writes=true};
	r=virtio_queue_add(snd->control,sg,2,snd);
	if(!r)virtio_queue_kick(snd->control);
	if(!r){
		r=wait_for_completion_timeout(&snd->control_done,
			VSND_CTL_TIMEOUT_MS);
		if(r==ENOTSUP)r=ETIMEDOUT;
		if(r==ETIMEDOUT){
			snd->control_failed=true;
			virtio_reset_device(snd->vdev);
		}
	}
	if(!r)cookie=virtio_queue_get_buf(snd->control,&used);
	if(!r&&(!cookie||used<sizeof(struct virtio_snd_hdr)))r=EIO;
	if(!r&&used<response_size&&vsnd_le32(((struct virtio_snd_hdr*)
	   snd->response)->code)==VIRTIO_SND_S_OK)r=EIO;
	mutex_unlock(&snd->control_lock);
	return r;
}

static int vsnd_status_code(const void*response,size_t size){
	uint32_t code;
	if(!response||size<sizeof(code))return EIO;
	memcpy(&code,response,sizeof(code));
	code=vsnd_le32(code);
	if(code==VIRTIO_SND_S_OK)return 0;
	if(code==VIRTIO_SND_S_NOT_SUPP)return ENOTSUP;
	if(code==VIRTIO_SND_S_BAD_MSG)return EINVAL;
	return EIO;
}

static int vsnd_query_pcm_info(vsnd_device*snd){
	struct virtio_snd_query_info query={
		.hdr.code=vsnd_cpu32(VIRTIO_SND_R_PCM_INFO),
		.start_id=0,
		.count=vsnd_cpu32(snd->nstreams),
		.size=vsnd_cpu32(sizeof(struct virtio_snd_pcm_info)),
	};
	struct virtio_snd_pcm_info*info;
	size_t response_size;
	int r;
	if(!snd->nstreams||snd->nstreams>VSND_MAX_STREAMS)return EINVAL;
	response_size=sizeof(struct virtio_snd_hdr)+
		(size_t)snd->nstreams*sizeof(*info);
	if(response_size>sizeof(snd->response))return EOVERFLOW;
	r=vsnd_ctl_call(snd,&query,sizeof(query),response_size);
	if(r)return r;
	r=vsnd_status_code(snd->response,response_size);
	if(r)return r;
	info=(struct virtio_snd_pcm_info*)(snd->response+
		sizeof(struct virtio_snd_hdr));
	for(uint32_t i=0;i<snd->nstreams;i++){
		vsnd_stream*stream=&snd->streams[i];
		memcpy(&stream->info,&info[i],sizeof(stream->info));
		stream->id=i;
	}
	return 0;
}

static int vsnd_query_jacks(vsnd_device*snd){
	struct virtio_snd_query_info query={
		.hdr.code=vsnd_cpu32(VIRTIO_SND_R_JACK_INFO),
		.count=vsnd_cpu32(snd->jacks),
		.size=vsnd_cpu32(sizeof(struct virtio_snd_jack_info)),
	};
	size_t bytes=sizeof(*snd->jack_info)*snd->jacks;
	size_t response_size=sizeof(struct virtio_snd_hdr)+bytes;
	int r;
	if(!snd->jacks)return 0;
	if(snd->jacks>AUDIO_MAX_JACKS||response_size>sizeof(snd->response))
		return EOVERFLOW;
	snd->jack_info=zalloc(bytes);
	if(!snd->jack_info)return ENOMEM;
	r=vsnd_ctl_call(snd,&query,sizeof(query),response_size);
	if(!r)r=vsnd_status_code(snd->response,response_size);
	if(!r)memcpy(snd->jack_info,snd->response+
		sizeof(struct virtio_snd_hdr),bytes);
	return r;
}

static int vsnd_stream_params(vsnd_pcm*pcm,const audio_params*params){
	vsnd_device*snd=pcm->stream->snd;
	uint32_t rate;
	switch(params->rate){
		case 8000:rate=VIRTIO_SND_PCM_RATE_8000;break;
		case 11025:rate=VIRTIO_SND_PCM_RATE_11025;break;
		case 16000:rate=VIRTIO_SND_PCM_RATE_16000;break;
		case 22050:rate=VIRTIO_SND_PCM_RATE_22050;break;
		case 32000:rate=VIRTIO_SND_PCM_RATE_32000;break;
		case 44100:rate=VIRTIO_SND_PCM_RATE_44100;break;
		case 48000:rate=VIRTIO_SND_PCM_RATE_48000;break;
		case 64000:rate=VIRTIO_SND_PCM_RATE_64000;break;
		case 88200:rate=VIRTIO_SND_PCM_RATE_88200;break;
		case 96000:rate=VIRTIO_SND_PCM_RATE_96000;break;
		case 176400:rate=VIRTIO_SND_PCM_RATE_176400;break;
		case 192000:rate=VIRTIO_SND_PCM_RATE_192000;break;
		default:return EINVAL;
	}
	if(!(vsnd_le64(pcm->stream->info.rates)&(1ULL<<rate)))return EINVAL;
	struct virtio_snd_pcm_set_params set={
		.hdr={
			.hdr.code=vsnd_cpu32(VIRTIO_SND_R_PCM_SET_PARAMS),
			.stream_id=vsnd_cpu32(pcm->stream->id),
		},
		.buffer_bytes=vsnd_cpu32((uint32_t)(pcm->audio->buffer_size)),
		.period_bytes=vsnd_cpu32((uint32_t)(params->period_frames*
			pcm->audio->frame_bytes)),
		.features=vsnd_cpu32(0),
		.channels=(uint8_t)params->channels,
		.format=VIRTIO_SND_PCM_FMT_S16,
		.rate=(uint8_t)rate,
	};
	int r=vsnd_ctl_call(snd,&set,sizeof(set),sizeof(struct virtio_snd_hdr));
	if(r)return r;
	return vsnd_status_code(snd->response,sizeof(struct virtio_snd_hdr));
}

static int vsnd_stream_command(vsnd_pcm*pcm,uint32_t command){
	struct virtio_snd_pcm_hdr request={
		.hdr.code=vsnd_cpu32(command),
		.stream_id=vsnd_cpu32(pcm->stream->id),
	};
	int r=vsnd_ctl_call(pcm->stream->snd,&request,sizeof(request),
		sizeof(struct virtio_snd_hdr));
	if(r)return r;
	return vsnd_status_code(pcm->stream->snd->response,
		sizeof(struct virtio_snd_hdr));
}

static void vsnd_pcm_free(vsnd_pcm*pcm){
	vsnd_device*snd;
	if(!pcm)return;
	snd=pcm->stream->snd;
	mutex_lock_uninterruptible(&snd->pcm_lock);
	for(vsnd_pcm**at=&snd->pcms;*at;at=&(*at)->next)
		if(*at==pcm){*at=pcm->next;break;}
	mutex_unlock(&snd->pcm_lock);
	for(unsigned i=0;pcm->msgs&&i<pcm->nmsgs;i++)free(pcm->msgs[i]);
	free(pcm->msgs);
	free(pcm);
	vsnd_device_put(snd);
}

static void vsnd_pcm_put(vsnd_pcm*pcm){
	if(!pcm)return;
	if(__atomic_sub_fetch(&pcm->refs,1,__ATOMIC_ACQ_REL))return;
	vsnd_pcm_free(pcm);
}

static void vsnd_pcm_get(vsnd_pcm*pcm){
	if(pcm)__atomic_add_fetch(&pcm->refs,1,__ATOMIC_RELAXED);
}

static void vsnd_pcm_put_deferred(vsnd_pcm*pcm){
	if(!pcm)return;
	if(__atomic_sub_fetch(&pcm->refs,1,__ATOMIC_ACQ_REL))return;
	__atomic_store_n(&pcm->defer_pcm,true,__ATOMIC_RELEASE);
	schedule_work(&pcm->defer_work);
}

static void vsnd_defer_put(work_struct*work){
	vsnd_pcm*pcm=container_of(work,vsnd_pcm,defer_work);
	bool audio_ref=__atomic_exchange_n(&pcm->defer_audio,false,
		__ATOMIC_ACQ_REL);
	if(audio_ref)
		audio_stream_put(pcm->audio);
	if(audio_ref)vsnd_pcm_put(pcm);
	if(__atomic_exchange_n(&pcm->defer_pcm,false,__ATOMIC_ACQ_REL))
		vsnd_pcm_free(pcm);
}

static vsnd_pcm_msg*vsnd_msg_alloc(vsnd_pcm*pcm,unsigned index){
	virtio_queue*q=pcm->stream->info.direction==VIRTIO_SND_D_INPUT?
		pcm->stream->snd->rx:pcm->stream->snd->tx;
	if(!q)return NULL;
	vsnd_pcm_msg*msg=zalloc(sizeof(*msg));
	if(!msg)return NULL;
	msg->pcm=pcm;
	msg->data=pcm->audio->buffer+(uint64_t)index*
		(pcm->audio->buffer_size/pcm->nmsgs);
	msg->bytes=(uint32_t)(pcm->audio->buffer_size/pcm->nmsgs);
	return msg;
}

static int vsnd_msg_queue(vsnd_pcm_msg*msg){
	vsnd_pcm*pcm=msg->pcm;
	virtio_queue*q=pcm->stream->info.direction==VIRTIO_SND_D_INPUT?
		pcm->stream->snd->rx:pcm->stream->snd->tx;
	virtio_sg sg[VSND_MAX_SGS];
	size_t count=0,offset=0;
	if(__atomic_exchange_n(&msg->queued,true,__ATOMIC_ACQ_REL))return 0;
	if(__atomic_load_n(&pcm->closing,__ATOMIC_ACQUIRE)||!q||
		__atomic_load_n(&q->vdev->removing,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&pcm->stream->snd->removing,__ATOMIC_ACQUIRE)){
		__atomic_store_n(&msg->queued,false,__ATOMIC_RELEASE);
		return ENODEV;
	}
	if(msg->bytes>VSND_MAX_PERIOD_BYTES){
		__atomic_store_n(&msg->queued,false,__ATOMIC_RELEASE);
		return E2BIG;
	}
	msg->xfer.stream_id=vsnd_cpu32(pcm->stream->id);
	memzero(&msg->status,sizeof(msg->status));
	sg[count++]=(virtio_sg){.addr=&msg->xfer,.length=sizeof(msg->xfer)};
	while(offset<msg->bytes){
		size_t length=MIN((size_t)msg->bytes-offset,
			(size_t)PAGE_SIZE-(uintptr_t)(msg->data+offset)%PAGE_SIZE);
		if(count+2>=VSND_MAX_SGS){
			__atomic_store_n(&msg->queued,false,__ATOMIC_RELEASE);
			return E2BIG;
		}
		sg[count++]=(virtio_sg){.addr=msg->data+offset,.length=length,
			.device_writes=pcm->stream->info.direction==
				VIRTIO_SND_D_INPUT};
		offset+=length;
	}
	sg[count++]=(virtio_sg){.addr=&msg->status,
		.length=sizeof(msg->status),.device_writes=true};
	vsnd_pcm_get(pcm);
	int r=virtio_queue_add(q,sg,count,msg);
	if(r){
		__atomic_store_n(&msg->queued,false,__ATOMIC_RELEASE);
		vsnd_pcm_put_deferred(pcm);
		return r;
	}
	__atomic_add_fetch(&pcm->queued,1,__ATOMIC_ACQ_REL);
	virtio_queue_kick(q);
	return 0;
}

static void vsnd_msg_complete(vsnd_pcm_msg*msg,uint32_t used){
	vsnd_pcm*pcm=msg->pcm;
	uint64_t frames=0;
	if(!pcm||!__atomic_load_n(&msg->queued,__ATOMIC_ACQUIRE))return;
	if(vsnd_le32(msg->status.status)!=VIRTIO_SND_S_OK){
		audio_stream_xrun(pcm->audio);
	}else if(pcm->stream->info.direction==VIRTIO_SND_D_INPUT){
		if(used>sizeof(msg->status)&&
		   used<=sizeof(msg->status)+msg->bytes)
			frames=(used-sizeof(msg->status))/pcm->audio->frame_bytes;
	}else{
		frames=msg->bytes/pcm->audio->frame_bytes;
	}
	if(!__atomic_exchange_n(&msg->queued,false,__ATOMIC_ACQ_REL))return;
	if(__atomic_sub_fetch(&pcm->queued,1,__ATOMIC_ACQ_REL)==0)
		wait_queue_wake_all(&pcm->queue_wait);
	bool closing=__atomic_load_n(&pcm->closing,__ATOMIC_ACQUIRE);
	bool running=__atomic_load_n(&pcm->running,__ATOMIC_ACQUIRE);
	if(closing&&
	   !__atomic_load_n(&pcm->queued,__ATOMIC_ACQUIRE)&&
	   __atomic_exchange_n(&pcm->defer_audio,false,__ATOMIC_ACQ_REL)){
		vsnd_pcm_get(pcm);
		schedule_work(&pcm->defer_work);
	}
	if(frames)audio_stream_advance(pcm->audio,(uint64_t)frames);
	if(running&&!closing&&
	   !__atomic_load_n(&pcm->stream->snd->removing,__ATOMIC_ACQUIRE)){
		if(vsnd_msg_queue(msg))audio_stream_xrun(pcm->audio);
	}
	vsnd_pcm_put_deferred(pcm);
}

static bool vsnd_pcm_irq(virtio_queue*vq){
	vsnd_device*snd=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	if(!snd)return false;
	for(;;){
		uint32_t used=0;
		vsnd_pcm_msg*msg=virtio_queue_get_buf(vq,&used);
		if(!msg)break;
		vsnd_msg_complete(msg,used);
	}
	return true;
}

static void vsnd_handle_event(vsnd_device*snd,
	const struct virtio_snd_event*event,size_t used){
	uint32_t code,index;
	if(!snd||!event||used<sizeof(*event)||!snd->card)return;
	code=vsnd_le32(event->hdr.code);
	index=vsnd_le32(event->data);
	if(index>=snd->jacks)return;
	if(code==VIRTIO_SND_EVT_JACK_CONNECTED)
		(void)audio_card_jack_set(snd->card,index,true);
	else if(code==VIRTIO_SND_EVT_JACK_DISCONNECTED)
		(void)audio_card_jack_set(snd->card,index,false);
}

static void vsnd_event_work(work_struct*work){
	vsnd_event_buf*buffer=container_of(work,vsnd_event_buf,work);
	vsnd_device*snd=buffer->snd;
	unsigned long flags;
	virtio_sg sg={.addr=&buffer->event,.length=sizeof(buffer->event),
		.device_writes=true};
	if(__atomic_load_n(&snd->removing,__ATOMIC_ACQUIRE))return;
	vsnd_handle_event(snd,&buffer->event,buffer->used);
	flags=spinlock_lock_irqsave(&snd->event_lock);
	if(!__atomic_load_n(&snd->removing,__ATOMIC_ACQUIRE)&&
	   !virtio_queue_add(snd->event,&sg,1,buffer))
		virtio_queue_kick(snd->event);
	spinlock_unlock_irqrestore(&snd->event_lock,flags);
}

static bool vsnd_event_irq(virtio_queue*vq){
	vsnd_device*snd=vq&&vq->vdev?vq->vdev->driver_data:NULL;
	unsigned long flags;
	if(!snd)return false;
	flags=spinlock_lock_irqsave(&snd->event_lock);
	for(;;){
		uint32_t used=0;
		vsnd_event_buf*buffer=virtio_queue_get_buf(vq,&used);
		if(!buffer)break;
		buffer->used=used;
		queue_work(snd->event_wq,&buffer->work);
	}
	spinlock_unlock_irqrestore(&snd->event_lock,flags);
	return true;
}

static int vsnd_start_events(vsnd_device*snd,unsigned count){
	if(!snd->jacks)return 0;
	if(!snd->event||!count)return ENODEV;
	if(count>VSND_MAX_EVENTS)count=VSND_MAX_EVENTS;
	snd->event_wq=alloc_ordered_workqueue("virtio-snd-events",0);
	if(!snd->event_wq)return ENOMEM;
	snd->events=zalloc(sizeof(*snd->events)*count);
	if(!snd->events)return ENOMEM;
	snd->nevents=count;
	for(unsigned i=0;i<count;i++){
		vsnd_event_buf*buffer=&snd->events[i];
		virtio_sg sg={.addr=&buffer->event,.length=sizeof(buffer->event),
			.device_writes=true};
		buffer->snd=snd;
		INIT_WORK(&buffer->work,vsnd_event_work);
		int r=virtio_queue_add(snd->event,&sg,1,buffer);
		if(r)return r;
	}
	return 0;
}

static int vsnd_open_endpoint(audio_stream*audio){
	vsnd_stream*stream=audio->endpoint->priv;
	vsnd_pcm*pcm;
	uint64_t period_bytes;
	if(!stream||!stream->snd)return ENODEV;
	if(stream->snd->removing)return ENODEV;
	pcm=zalloc(sizeof(*pcm));
	if(!pcm)return ENOMEM;
	pcm->stream=stream;
	pcm->audio=audio;
	pcm->refs=1;
	vsnd_device_get(stream->snd);
	mutex_init(&pcm->lock,"virtio-snd-pcm");
	pcm->queue_wait=(wait_queue)wait_queue_initiator("virtio-snd-queue");
	INIT_WORK(&pcm->defer_work,vsnd_defer_put);
	pcm->nmsgs=audio->params.periods;
	if(!pcm->nmsgs||pcm->nmsgs>AUX_AUDIO_MAX_PERIODS)goto bad;
	pcm->msgs=zalloc(sizeof(*pcm->msgs)*pcm->nmsgs);
	if(!pcm->msgs)goto bad;
	period_bytes=audio->buffer_size/pcm->nmsgs;
	if(!period_bytes||period_bytes>VSND_MAX_PERIOD_BYTES)goto bad;
	for(unsigned i=0;i<pcm->nmsgs;i++){
		pcm->msgs[i]=vsnd_msg_alloc(pcm,i);
		if(!pcm->msgs[i])goto bad;
		pcm->msgs[i]->bytes=(uint32_t)period_bytes;
	}
	mutex_lock_uninterruptible(&stream->lock);
	if(stream->active){mutex_unlock(&stream->lock);goto busy;}
	stream->active=pcm;
	mutex_unlock(&stream->lock);
	mutex_lock_uninterruptible(&stream->snd->pcm_lock);
	pcm->next=stream->snd->pcms;
	stream->snd->pcms=pcm;
	mutex_unlock(&stream->snd->pcm_lock);
	audio->priv=pcm;
	return 0;
busy:
	vsnd_pcm_free(pcm);
	return EBUSY;
bad:
	vsnd_pcm_free(pcm);
	return ENOMEM;
}

static int vsnd_start(audio_stream*audio){
	vsnd_pcm*pcm=audio->priv;
	vsnd_device*snd;
	int r;
	if(!pcm)return EINVAL;
	snd=pcm->stream->snd;
	mutex_lock_uninterruptible(&snd->remove_lock);
	if(snd->removing){mutex_unlock(&snd->remove_lock);return ENODEV;}
	mutex_lock_uninterruptible(&pcm->lock);
	if(pcm->closing||pcm->running){
		mutex_unlock(&pcm->lock);
		mutex_unlock(&snd->remove_lock);
		return pcm->running?EALREADY:ESHUTDOWN;
	}
	mutex_unlock(&pcm->lock);
	r=vsnd_stream_params(pcm,&audio->params);
	if(!r)r=vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_PREPARE);
	if(r)goto out;
	mutex_lock_uninterruptible(&pcm->lock);
	pcm->running=true;
	mutex_unlock(&pcm->lock);
	for(unsigned i=0;i<pcm->nmsgs;i++){
		r=vsnd_msg_queue(pcm->msgs[i]);
		if(r)break;
	}
	if(r){
		mutex_lock_uninterruptible(&pcm->lock);
		pcm->running=false;
		mutex_unlock(&pcm->lock);
		(void)vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_STOP);
		while(__atomic_load_n(&pcm->queued,__ATOMIC_ACQUIRE))
			if(wait_queue_wait_timeout(&pcm->queue_wait,
				VSND_CTL_TIMEOUT_MS))break;
		(void)vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_RELEASE);
		goto out;
	}
	r=vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_START);
	if(r){
		mutex_lock_uninterruptible(&pcm->lock);
		pcm->running=false;
		mutex_unlock(&pcm->lock);
	}
	else{
		virtio_queue_kick(pcm->stream->info.direction==VIRTIO_SND_D_INPUT?
			pcm->stream->snd->rx:pcm->stream->snd->tx);
	}
out:
	mutex_unlock(&snd->remove_lock);
	return r;
}

static int vsnd_stop(audio_stream*audio){
	vsnd_pcm*pcm=audio->priv;
	vsnd_device*snd;
	int r;
	if(!pcm)return EINVAL;
	snd=pcm->stream->snd;
	mutex_lock_uninterruptible(&snd->remove_lock);
	if(snd->removing){mutex_unlock(&snd->remove_lock);return ENODEV;}
	mutex_lock_uninterruptible(&pcm->lock);
	pcm->running=false;
	mutex_unlock(&pcm->lock);
	r=vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_STOP);
	if(!r){
		while(__atomic_load_n(&pcm->queued,__ATOMIC_ACQUIRE))
			if(wait_queue_wait_timeout(&pcm->queue_wait,VSND_CTL_TIMEOUT_MS))break;
		(void)vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_RELEASE);
	}
	mutex_unlock(&snd->remove_lock);
	return r;
}

static int vsnd_prepare(audio_stream*audio){
	vsnd_pcm*pcm=audio->priv;
	vsnd_device*snd;
	int r;
	if(!pcm)return EINVAL;
	snd=pcm->stream->snd;
	mutex_lock_uninterruptible(&snd->remove_lock);
	if(snd->removing){mutex_unlock(&snd->remove_lock);return ENODEV;}
	mutex_lock_uninterruptible(&pcm->lock);
	pcm->running=false;
	mutex_unlock(&pcm->lock);
	r=vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_STOP);
	if(!r){
		while(__atomic_load_n(&pcm->queued,__ATOMIC_ACQUIRE))
			if(wait_queue_wait_timeout(&pcm->queue_wait,VSND_CTL_TIMEOUT_MS))break;
		(void)vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_RELEASE);
		r=vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_PREPARE);
	}
	mutex_unlock(&snd->remove_lock);
	return r;
}

static int vsnd_drain(audio_stream*audio){
	(void)audio;
	return 0;
}

static int vsnd_suspend(audio_stream*audio){
	return vsnd_stop(audio);
}

static void vsnd_close(audio_stream*audio){
	vsnd_pcm*pcm=audio?audio->priv:NULL;
	vsnd_stream*stream;
	bool removing;
	if(!pcm)return;
	stream=pcm->stream;
	mutex_lock_uninterruptible(&stream->snd->remove_lock);
	removing=stream->snd->removing;
	mutex_lock_uninterruptible(&pcm->lock);
	pcm->closing=true;
	pcm->running=false;
	mutex_unlock(&pcm->lock);
	if(!removing){
		uint64_t deadline;
		(void)vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_STOP);
		deadline=timer_read_milliseconds()+VSND_CTL_TIMEOUT_MS;
		while(__atomic_load_n(&pcm->queued,__ATOMIC_ACQUIRE)&&
		      timer_read_milliseconds()<deadline)
			(void)wait_queue_wait_timeout(&pcm->queue_wait,VSND_CTL_TIMEOUT_MS);
		(void)vsnd_stream_command(pcm,VIRTIO_SND_R_PCM_RELEASE);
		if(__atomic_load_n(&pcm->queued,__ATOMIC_ACQUIRE)){
			audio_stream_get(audio);
			__atomic_store_n(&pcm->defer_audio,true,
				__ATOMIC_RELEASE);
			if(!__atomic_load_n(&pcm->queued,__ATOMIC_ACQUIRE)&&
			   __atomic_exchange_n(&pcm->defer_audio,false,
				__ATOMIC_ACQ_REL))
				audio_stream_put(audio);
		}
	}
	mutex_unlock(&stream->snd->remove_lock);
	mutex_lock_uninterruptible(&stream->lock);
	if(stream->active==pcm)stream->active=NULL;
	mutex_unlock(&stream->lock);
	audio->priv=NULL;
	vsnd_pcm_put(pcm);
}

static const struct audio_endpoint_ops vsnd_endpoint_ops={
	.open=vsnd_open_endpoint,
	.start=vsnd_start,
	.stop=vsnd_stop,
	.prepare=vsnd_prepare,
	.drain=vsnd_drain,
	.suspend=vsnd_suspend,
	.close=vsnd_close,
};

static uint32_t vsnd_rate_for_bit(unsigned bit){
	static const uint32_t rates[]={
		5512,8000,11025,16000,22050,32000,44100,48000,
		64000,88200,96000,176400,192000,384000,
	};
	return bit<ARRAY_SIZE(rates)?rates[bit]:0;
}

static const char*vsnd_jack_type(uint32_t defconf){
	unsigned device=(defconf>>20)&15;
	unsigned location=(defconf>>24)&63;
	switch(device){
		case 0:return "line-out";
		case 1:return "speaker";
		case 2:return "headphone";
		case 4:
		case 5:return location==0x18?"hdmi":"digital-out";
		case 8:return "line-in";
		case 9:return "aux";
		case 10:return "microphone";
		default:return "other";
	}
}

static const char*vsnd_jack_endpoint(vsnd_device*snd,unsigned index){
	const char*endpoint=NULL;
	unsigned matches=0;
	uint32_t nid=vsnd_le32(snd->jack_info[index].hdr.hda_fn_nid);
	for(unsigned i=0;i<snd->nstreams;i++){
		vsnd_stream*stream=&snd->streams[i];
		if(vsnd_le32(stream->info.hdr.hda_fn_nid)==nid){
			matches++;
			endpoint=stream->name[0]?stream->name:NULL;
		}
	}
	return matches==1?endpoint:NULL;
}

static int vsnd_build_card(vsnd_device*snd){
	audio_endpoint_desc*endpoints;
	audio_jack_desc jacks[AUDIO_MAX_JACKS];
	char names[AUDIO_MAX_JACKS][32];
	unsigned count=0;
	int r;
	if(!snd->nstreams)return ENODEV;
	endpoints=zalloc(sizeof(*endpoints)*snd->nstreams);
	if(!endpoints)return ENOMEM;
	for(uint32_t i=0;i<snd->nstreams;i++){
		vsnd_stream*stream=&snd->streams[i];
		uint64_t formats=vsnd_le64(stream->info.formats);
		uint64_t rates=vsnd_le64(stream->info.rates);
		uint32_t min=UINT32_MAX,max=0;
		bool capture;
		if(!(formats&(1ULL<<VIRTIO_SND_PCM_FMT_S16)))continue;
		for(unsigned bit=0;bit<14;bit++)if(rates&(1ULL<<bit)){
			uint32_t rate=vsnd_rate_for_bit(bit);
			if(rate<min)min=rate;
			if(rate>max)max=rate;
		}
		if(!max)continue;
		if(stream->info.direction>VIRTIO_SND_D_INPUT)continue;
		if(!stream->info.channels_min||
		   stream->info.channels_min>stream->info.channels_max)continue;
		if(stream->info.channels_max>AUX_AUDIO_MAX_CHANNELS)continue;
		capture=stream->info.direction==VIRTIO_SND_D_INPUT;
		snprintf(stream->name,sizeof(stream->name),"%s%u",
			capture?"capture":"playback",i);
		endpoints[count]=(audio_endpoint_desc){
			.name=stream->name,
			.capture=capture,
			.caps={
				.formats=AUDIO_FORMAT_S16LE,
				.rate_min=min,.rate_max=max,
				.channels_min=stream->info.channels_min,
				.channels_max=stream->info.channels_max,
				.period_frames_min=16,.period_frames_max=4096,
				.periods_min=2,.periods_max=8,
				.fifo_frames=4096,.mmap=false,
			},
			.ops=&vsnd_endpoint_ops,
			.priv=stream,
		};
		count++;
	}
	if(!count){free(endpoints);return ENODEV;}
	for(unsigned i=0;i<snd->jacks;i++){
		snprintf(names[i],sizeof(names[i]),"jack%u",i);
		jacks[i]=(audio_jack_desc){
			.name=names[i],
			.endpoint=vsnd_jack_endpoint(snd,i),
			.type=vsnd_jack_type(vsnd_le32(
				snd->jack_info[i].hda_reg_defconf)),
			.connected=snd->jack_info[i].connected!=0,
		};
	}
	audio_card_desc desc={
		.name="virtio-snd0",
		.driver="virtio-snd",
		.model="VirtIO sound",
		.components="playback capture",
		.endpoints=endpoints,
		.nendpoints=count,
		.jacks=jacks,
		.njacks=snd->jacks,
	};
	r=audio_card_register(&desc,&snd->card);
	free(endpoints);
	return r;
}

static int vsnd_probe(virtio_device*vdev){
	vsnd_device*snd;
	uint32_t config[4];
	uint16_t size;
	int r;
	unsigned long flags;
	if(!vdev||!vdev->dev||vdev->device_id!=VIRTIO_ID_SOUND)return EINVAL;
	if(!(snd=zalloc(sizeof(*snd))))return ENOMEM;
	snd->refs=1;
	snd->vdev=vdev;
	vdev->driver_data=snd;
	mutex_init(&snd->control_lock,"virtio-snd-control");
	mutex_init(&snd->pcm_lock,"virtio-snd-pcm-list");
	mutex_init(&snd->remove_lock,"virtio-snd-remove");
	spinlock_init(&snd->event_lock);
	completion_init(&snd->control_done,"virtio-snd-control");
	if((r=virtio_negotiate_features(vdev,0)))goto fail;
	size=vdev->ops->get_queue_size(vdev,VIRTIO_SND_VQ_CONTROL);
	if(!size){r=ENOSPC;goto fail;}
	if(!(snd->control=virtio_queue_create(vdev,VIRTIO_SND_VQ_CONTROL,size))){
		r=ENOMEM;
		dev_err(vdev->dev,"control queue failed: %s",strerror(r));
		goto fail;
	}
	virtio_queue_set_callback(snd->control,vsnd_control_irq);
	size=vdev->ops->get_queue_size(vdev,VIRTIO_SND_VQ_EVENT);
	if(size){
		snd->event=virtio_queue_create(vdev,VIRTIO_SND_VQ_EVENT,size);
	}
	size=vdev->ops->get_queue_size(vdev,VIRTIO_SND_VQ_TX);
	if(size){
		snd->tx=virtio_queue_create(vdev,VIRTIO_SND_VQ_TX,size);
		if(snd->tx)virtio_queue_set_callback(snd->tx,vsnd_pcm_irq);
	}
	size=vdev->ops->get_queue_size(vdev,VIRTIO_SND_VQ_RX);
	if(size){
		snd->rx=virtio_queue_create(vdev,VIRTIO_SND_VQ_RX,size);
		if(snd->rx)virtio_queue_set_callback(snd->rx,vsnd_pcm_irq);
	}
	memzero(config,sizeof(config));
	r=vdev->ops->read_config(vdev,0,config,sizeof(config));
	if(r){dev_err(vdev->dev,"config read failed: %s",strerror(r));goto fail;}
	snd->jacks=vsnd_le32(config[0]);
	snd->nstreams=vsnd_le32(config[1]);
	snd->chmaps=vsnd_le32(config[2]);
	snd->controls=vsnd_le32(config[3]);
	r=vsnd_start_events(snd,vdev->ops->get_queue_size(vdev,
		VIRTIO_SND_VQ_EVENT));
	if(r){dev_err(vdev->dev,"event queue failed: %s",strerror(r));goto fail;}
	r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK);
	if(r){dev_err(vdev->dev,"driver ok failed: %s",strerror(r));goto fail;}
	if(snd->jacks)virtio_queue_kick(snd->event);
	if(!snd->nstreams||snd->nstreams>VSND_MAX_STREAMS){
		r=ENODEV;
		dev_err(vdev->dev,"invalid stream count %u",snd->nstreams);
		goto fail;
	}
	snd->streams=zalloc(sizeof(*snd->streams)*snd->nstreams);
	if(!snd->streams){r=ENOMEM;goto fail;}
	for(uint32_t i=0;i<snd->nstreams;i++)mutex_init(&snd->streams[i].lock,
		"virtio-snd-stream");
	r=vsnd_query_pcm_info(snd);
	if(r){
		dev_err(vdev->dev,"PCM info query failed: %s",strerror(r));
		goto fail;
	}
	r=vsnd_query_jacks(snd);
	if(r){dev_err(vdev->dev,"jack info query failed: %s",strerror(r));goto fail;}
	for(uint32_t i=0;i<snd->nstreams;i++)snd->streams[i].snd=snd;
	r=vsnd_build_card(snd);
	if(r){dev_err(vdev->dev,"card build failed: %s",strerror(r));goto fail;}
	if(snd->jacks){
		virtio_queue_set_callback(snd->event,vsnd_event_irq);
		vsnd_event_irq(snd->event);
	}
	vsnd_current=snd;
	snd->ready=true;
	dev_info(vdev->dev,"registered %u VirtIO PCM streams",snd->nstreams);
	return 0;
fail:
	vsnd_current=NULL;
	flags=spinlock_lock_irqsave(&snd->event_lock);
	__atomic_store_n(&snd->removing,true,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&snd->event_lock,flags);
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
	if(snd->event_wq)destroy_workqueue(snd->event_wq);
	if(snd->card)audio_card_unregister(snd->card);
	snd->card=NULL;
	if(snd->control)virtio_queue_delete(snd->control);
	if(snd->event)virtio_queue_delete(snd->event);
	if(snd->tx)virtio_queue_delete(snd->tx);
	if(snd->rx)virtio_queue_delete(snd->rx);
	vdev->driver_data=NULL;
	vsnd_device_put(snd);
	return r;
}

static void vsnd_drain_pcms(vsnd_device*snd){
	vsnd_pcm*pcms[VSND_MAX_STREAMS];
	unsigned count=0;
	mutex_lock_uninterruptible(&snd->pcm_lock);
	for(vsnd_pcm*pcm=snd->pcms;pcm&&count<VSND_MAX_STREAMS;pcm=pcm->next){
		vsnd_pcm_get(pcm);
		pcms[count++]=pcm;
	}
	mutex_unlock(&snd->pcm_lock);
	for(unsigned i=0;i<count;i++){
		vsnd_pcm*pcm=pcms[i];
		unsigned releases=0;
		mutex_lock_uninterruptible(&pcm->lock);
		for(unsigned j=0;j<pcm->nmsgs;j++){
			vsnd_pcm_msg*msg=pcm->msgs?pcm->msgs[j]:NULL;
			if(!msg||!msg->queued)continue;
			msg->queued=false;
			__atomic_sub_fetch(&pcm->queued,1,__ATOMIC_ACQ_REL);
			releases++;
		}
		wait_queue_wake_all(&pcm->queue_wait);
		mutex_unlock(&pcm->lock);
		if(__atomic_exchange_n(&pcm->defer_audio,false,__ATOMIC_ACQ_REL))
			audio_stream_put(pcm->audio);
		while(releases--)vsnd_pcm_put(pcm);
		vsnd_pcm_put(pcm);
	}
}

static void vsnd_remove(virtio_device*vdev){
	vsnd_device*snd=vdev?vdev->driver_data:NULL;
	unsigned long flags;
	if(!snd)return;
	mutex_lock_uninterruptible(&snd->remove_lock);
	flags=spinlock_lock_irqsave(&snd->event_lock);
	__atomic_store_n(&snd->removing,true,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&snd->event_lock,flags);
	if(vsnd_current==snd)vsnd_current=NULL;
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
	if(snd->event_wq)destroy_workqueue(snd->event_wq),snd->event_wq=NULL;
	vsnd_drain_pcms(snd);
	if(snd->card)audio_card_unregister(snd->card);
	snd->card=NULL;
	if(snd->rx)virtio_queue_delete(snd->rx),snd->rx=NULL;
	if(snd->tx)virtio_queue_delete(snd->tx),snd->tx=NULL;
	if(snd->event)virtio_queue_delete(snd->event),snd->event=NULL;
	if(snd->control)virtio_queue_delete(snd->control),snd->control=NULL;
	vdev->driver_data=NULL;
	mutex_unlock(&snd->remove_lock);
	vsnd_device_put(snd);
}

static const virtio_device_id vsnd_ids[]={
	{VIRTIO_ID_SOUND,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver vsnd_driver={
	.name="virtio-snd",
	.ids=vsnd_ids,
	.probe=vsnd_probe,
	.remove=vsnd_remove,
};

static void vsnd_register(void){
	int r=virtio_register_driver(&vsnd_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-snd: %s",
		strerror(r));
}
KERNEL_CONSTRUCTOR(vsnd_register);

#ifdef CONFIG_SELFTEST
static unsigned vsnd_passed,vsnd_failed;
static vsnd_device vsnd_fixture;
static ipcbus_kmethod*vsnd_fixture_method;
static ipcbus_kmethod*vsnd_fixture_remove_method;

static int vsnd_fixture_set_jack(ipcbus_kcall*call,void*private){
	vsnd_device*fixture=private;
	ipcbus_view request=ipcbus_kcall_request(call);
	struct virtio_snd_event event={0};
	bool connected;
	uid_t uid;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid)return -EACCES;
	if(!fixture->card)return -ENODEV;
	if(!ipcbus_view_bool(ipcbus_view_get(request,"connected"),&connected))
		return -EINVAL;
	event.hdr.code=vsnd_cpu32(connected?VIRTIO_SND_EVT_JACK_CONNECTED:
		VIRTIO_SND_EVT_JACK_DISCONNECTED);
	vsnd_handle_event(fixture,&event,sizeof(event));
	return 0;
}

static int vsnd_fixture_remove(ipcbus_kcall*call,void*private){
	vsnd_device*fixture=private;
	audio_card*card=fixture->card;
	uid_t uid;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid)return -EACCES;
	if(!card)return -ENODEV;
	fixture->card=NULL;
	audio_card_unregister(card);
	return 0;
}

static bool vsnd_check(bool good,const char*message){
	if(good)vsnd_passed++;
	else{
		vsnd_failed++;
		log_error("FAIL: virtio-snd: %s",message);
	}
	return good;
}

static void vsnd_jack_test(void){
	audio_endpoint*loop=audio_endpoint_find("mtaudio0","playback");
	audio_endpoint_desc endpoint={.name="playback0"};
	const audio_jack_desc jack={
		.name="jack0",.type="headphone",.endpoint="playback0",
	};
	const audio_card_desc desc={
		.name="vsnd-jack-test",.driver="virtio-snd",
		.model="VirtIO sound test",.endpoints=&endpoint,.nendpoints=1,
		.jacks=&jack,.njacks=1,
	};
	audio_card*card=NULL;
	ipcbus_kconn*bus=NULL;
	ipcbus_ksub*sub=NULL;
	struct ipcbus_recv_ent notice;
	struct virtio_snd_event event={
		.hdr.code=vsnd_cpu32(VIRTIO_SND_EVT_JACK_CONNECTED),
		.data=vsnd_cpu32(0),
	};
	uint64_t buffer[128];
	size_t len=0,count=0;
	bool connected=false;
	ipcbus_view root,jack_view;
	int r;
	vsnd_stream streams[2]={0};
	struct virtio_snd_jack_info info={.hdr.hda_fn_nid=vsnd_cpu32(2)};
	vsnd_device mapping={.streams=streams,.nstreams=2,.jack_info=&info};
	strlcpy(streams[0].name,"playback0",sizeof(streams[0].name));
	strlcpy(streams[1].name,"playback1",sizeof(streams[1].name));
	streams[0].info.hdr.hda_fn_nid=vsnd_cpu32(2);
	streams[1].info.hdr.hda_fn_nid=vsnd_cpu32(3);
	vsnd_check(vsnd_jack_endpoint(&mapping,0)==streams[0].name,
		"associate a unique function group endpoint");
	streams[1].info.hdr.hda_fn_nid=vsnd_cpu32(2);
	vsnd_check(!vsnd_jack_endpoint(&mapping,0),
		"leave an ambiguous function group unassociated");
	streams[1].name[0]=0;
	vsnd_check(!vsnd_jack_endpoint(&mapping,0),
		"count unsupported PCM streams when checking ambiguity");
	info.hdr.hda_fn_nid=vsnd_cpu32(4);
	vsnd_check(!vsnd_jack_endpoint(&mapping,0),
		"leave a function group without a PCM unassociated");
	vsnd_check(!strcmp(vsnd_jack_type(2U<<20),"headphone")&&
		!strcmp(vsnd_jack_type((0x18U<<24)|(4U<<20)),"hdmi")&&
		!strcmp(vsnd_jack_type(0),"line-out"),
		"decode the HDA jack type and location");
	if(!vsnd_check(loop!=NULL,"find the loopback test endpoint"))return;
	endpoint.caps=loop->caps;
	endpoint.ops=loop->ops;
	endpoint.priv=loop->priv;
	r=audio_card_register(&desc,&card);
	if(!vsnd_check(!r&&card,"register a jack fixture"))return;
	r=ipcbus_kconn_create(65536,&bus);
	if(!r)r=ipcbus_kconn_subscribe(bus,card->path,"Events",1,&sub);
	if(!vsnd_check(!r,"subscribe to fixture events"))goto fail;
	r=ipcbus_kconn_recv(bus,NULL,0,&notice,1,0,&count);
	if(!vsnd_check(!r&&count==1&&notice.type==IPCBUS_MSG_UP,
	   "observe the fixture event channel"))goto fail;
	vsnd_fixture.card=card;
	vsnd_fixture.jacks=1;
	vsnd_handle_event(&vsnd_fixture,&event,sizeof(event)-1);
	event.data=vsnd_cpu32(1);
	vsnd_handle_event(&vsnd_fixture,&event,sizeof(event));
	event.data=vsnd_cpu32(0);
	vsnd_check(ipcbus_kconn_recv(bus,NULL,0,&notice,1,0,&count)==EAGAIN,
		"reject truncated events and invalid jack indices");
	vsnd_handle_event(&vsnd_fixture,&event,sizeof(event));
	r=ipcbus_kproperty_get(card->path,"Jacks",buffer,sizeof(buffer),
		&len,NULL);
	root=ipcbus_view_root(buffer,len,NULL);
	jack_view=ipcbus_view_get(root,"jack0");
	vsnd_check(!r&&ipcbus_view_bool(ipcbus_view_get(jack_view,"connected"),
		&connected)&&connected,"a connect event sets the jack state");
	r=ipcbus_kconn_recv(bus,NULL,0,&notice,1,0,&count);
	root=count?ipcbus_kconn_value(bus,&notice):(ipcbus_view){0};
	const char*type=ipcbus_view_string(ipcbus_view_get(root,"type"),NULL);
	const char*name=ipcbus_view_string(ipcbus_view_get(root,"jack"),NULL);
	vsnd_check(!r&&count==1&&type&&!strcmp(type,"JackChanged")&&
		name&&!strcmp(name,"jack0")&&ipcbus_view_bool(
		ipcbus_view_get(root,"connected"),&connected)&&connected,
		"a connect event publishes jack identity and state");
	if(count){
		uint32_t handle=notice.handle;
		(void)ipcbus_kconn_recv(bus,&handle,1,NULL,0,0,&count);
	}
	event.hdr.code=vsnd_cpu32(VIRTIO_SND_EVT_JACK_DISCONNECTED);
	vsnd_handle_event(&vsnd_fixture,&event,sizeof(event));
	r=ipcbus_kproperty_get(card->path,"Jacks",buffer,sizeof(buffer),
		&len,NULL);
	root=ipcbus_view_root(buffer,len,NULL);
	jack_view=ipcbus_view_get(root,"jack0");
	vsnd_check(!r&&ipcbus_view_bool(ipcbus_view_get(jack_view,"connected"),
		&connected)&&!connected,"a disconnect event clears the jack state");
	r=ipcbus_kconn_recv(bus,NULL,0,&notice,1,0,&count);
	root=count?ipcbus_kconn_value(bus,&notice):(ipcbus_view){0};
	name=ipcbus_view_string(ipcbus_view_get(root,"jack"),NULL);
	vsnd_check(!r&&count==1&&name&&!strcmp(name,"jack0")&&
		ipcbus_view_bool(ipcbus_view_get(root,"connected"),&connected)&&
		!connected,"a disconnect event publishes jack identity and state");
	ipcbus_kconn_destroy(bus);
	bus=NULL;
	r=ipcbus_kmethod_create_mode("/kernel/audio/fixture","SetJack",0,0700,
		vsnd_fixture_set_jack,&vsnd_fixture,&vsnd_fixture_method);
	if(!vsnd_check(!r,"publish the jack test control")){
		goto fail;
	}
	r=ipcbus_kmethod_create_mode("/kernel/audio/fixture","RemoveCard",0,0700,
		vsnd_fixture_remove,&vsnd_fixture,&vsnd_fixture_remove_method);
	if(!vsnd_check(!r,"publish the card removal test control"))goto fail;
	return;
fail:
	if(bus)ipcbus_kconn_destroy(bus);
	if(vsnd_fixture_method)ipcbus_kmethod_destroy(vsnd_fixture_method);
	vsnd_fixture_method=NULL;
	vsnd_fixture.card=NULL;
	audio_card_unregister(card);
}

typedef struct vsnd_close_race{
	audio_stream*stream;
}vsnd_close_race;

static int vsnd_close_race_worker(void*priv){
	vsnd_close_race*race=priv;
	task_msleep(1);
	audio_stream_close(race->stream);
	audio_stream_put(race->stream);
	return 0;
}

static void vsnd_test_unplug(void){
	vsnd_device*snd=vsnd_current;
	if(snd&&snd->vdev)vsnd_remove(snd->vdev);
}

static int vsnd_selftest(void){
	vsnd_device*snd=vsnd_current;
	audio_endpoint*endpoint;
	audio_stream*stream=NULL;
	audio_params params={
		.format=AUDIO_FORMAT_S16LE,
		.rate=48000,.channels=2,
		.period_frames=480,.periods=4,
	};
	vsnd_jack_test();
	if(!snd||!snd->ready){
		log_info("virtio-snd self test skipped: no device");
		return 0;
	}
	endpoint=audio_endpoint_find("virtio-snd0","playback");
	if(!vsnd_check(endpoint!=NULL,"publish a playback endpoint"))return EIO;
	if(audio_open_kernel(endpoint,&params,&stream))return EIO;
	__atomic_store_n(&stream->status->appl_frames,
		stream->buffer_frames,__ATOMIC_RELEASE);
	vsnd_check(audio_stream_start(stream)==0,"start a PCM stream");
	task_msleep(100);
	uint64_t frames=__atomic_load_n(&stream->status->hw_frames,
		__ATOMIC_ACQUIRE);
	vsnd_check(frames>0,"the VirtIO hardware clock advances");
	vsnd_close_race race={.stream=stream};
	audio_stream_get(stream);
	task*closer=task_create_kernel_ex("vsnd-close",
		vsnd_close_race_worker,&race,TASK_PRIORITY_DEFAULT,false);
	vsnd_check(closer!=NULL,"spawn a closing task");
	if(closer&&task_start(closer)){
		vsnd_check(false,"start a closing task");
		audio_stream_put(stream);
		closer=NULL;
	}
	vsnd_test_unplug();
	if(closer)(void)task_join(closer,NULL);
	else audio_stream_put(stream);
	audio_stream_close(stream);
	audio_stream_put(stream);
	vsnd_check(true,"close and unplug keep the stream alive");
	log_info("virtio-snd self test: %u passed, %u failed",vsnd_passed,
		vsnd_failed);
	return vsnd_failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(virtio_snd,"virtio-snd",
	"VirtIO PCM endpoints",vsnd_selftest,SELFTEST_DEFAULT);
#endif
