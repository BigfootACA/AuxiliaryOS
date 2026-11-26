/* SPDX-License-Identifier: GPL-2.0-or-later */

#define TAG "virtio-input"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/handoff.h>
#include<kernel/interaction/input/input.h>
#include<kernel/virtio/virtio.h>
#include"virtio-input.h"

static spinlock virtio_input_list_lock=spinlock_initiator;
static virtio_input*virtio_input_list;
static uint64_t virtio_input_poll_generation;
static bool virtio_input_poll_running;

#define VIRTIO_INPUT_POLL_BATCH 8U

static uint16_t virtio_input_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static uint32_t virtio_input_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static uint16_t virtio_input_queue_size(virtio_device*vdev,uint16_t index){
	uint16_t size=vdev->ops->get_queue_size(vdev,index);
	uint16_t selected=1;
	if(!size)return 0;
	while(selected<=UINT16_MAX/2U&&selected<=size/2U)selected=(uint16_t)(selected*2U);
	return selected;
}

static int virtio_input_config_select(virtio_input*input,uint8_t select,uint8_t subsel){
	uint8_t selector[2]={select,subsel};
	if(!input||!input->vdev||!input->vdev->ops)RET(EINVAL);
	if(!input->vdev->ops->write_config)RET(ENOTSUP);
	return input->vdev->ops->write_config(input->vdev,0,selector,sizeof(selector));
}

static int virtio_input_config_payload(
	virtio_input*input,uint8_t select,uint8_t subsel,
	void*buffer,size_t capacity,size_t*length
){
	uint8_t reported=0;
	int r;
	if(length)*length=0;
	if(unlikely(!input||(!buffer&&capacity)))RET(EINVAL);
	if((r=virtio_input_config_select(input,select,subsel))!=0)return r;
	if((r=input->vdev->ops->read_config(input->vdev,2,&reported,sizeof(reported)))!=0)return r;
	if(reported>capacity)reported=(uint8_t)capacity;
	if(reported&&(!buffer||!capacity))RET(ERANGE);
	if(reported&&(r=input->vdev->ops->read_config(
		input->vdev,offsetof(virtio_input_config,u),buffer,reported
	))!=0)return r;
	if(length)*length=reported;
	return 0;
}

static int virtio_input_config_string(
	virtio_input*input,uint8_t select,char*buffer,size_t capacity
){
	size_t length;
	int r;
	if(unlikely(!buffer||capacity<2U))RET(EINVAL);
	memzero(buffer,capacity);
	r=virtio_input_config_payload(input,select,0,buffer,capacity-1U,&length);
	if(r)return r;
	buffer[length]=0;
	return 0;
}

static int virtio_input_config_bitmap(
	virtio_input*input,uint8_t select,uint8_t subsel,
	uint8_t*bitmap,size_t capacity,size_t*length
){
	if(unlikely(!bitmap||!capacity))RET(EINVAL);
	memzero(bitmap,capacity);
	return virtio_input_config_payload(input,select,subsel,bitmap,capacity,length);
}

static unsigned virtio_input_event_max(unsigned type){
	switch(type){
		case EV_KEY:return KEY_MAX;
		case EV_REL:return REL_MAX;
		case EV_ABS:return ABS_MAX;
		case EV_SW:return SW_MAX;
		case EV_MSC:return MSC_MAX;
		case EV_LED:return LED_MAX;
		default:return 0;
	}
}

static int virtio_input_apply_event_bits(
	virtio_input*input,unsigned type,uint8_t*bitmap,size_t capacity
){
	unsigned maximum=virtio_input_event_max(type);
	size_t length;
	int r;
	if(!maximum)return 0;
	if((r=virtio_input_config_bitmap(
		input,VIRTIO_INPUT_CFG_EV_BITS,(uint8_t)type,bitmap,capacity,&length
	))!=0)return r;
	for(unsigned code=0;code<=maximum&&code<length*8U;code++)
		if(bitmap[code/8U]&BIT(code%8U)){
			r=input_set_capability(&input->input,type,code);
			if(r&&r!=EINVAL)return r;
		}
	return 0;
}

static int virtio_input_apply_properties(virtio_input*input){
	uint8_t bitmap[VIRTIO_INPUT_BITMAP_BYTES];
	size_t length;
	int r;
	if((r=virtio_input_config_bitmap(
		input,VIRTIO_INPUT_CFG_PROP_BITS,0,bitmap,sizeof(bitmap),&length
	))!=0)return r;
	for(unsigned bit=0;bit<sizeof(input->input.properties)*8U&&bit<length*8U;bit++)
		if(bitmap[bit/8U]&BIT(bit%8U))input->input.properties|=BIT(bit);
	return 0;
}

static int virtio_input_apply_abs(virtio_input*input){
	uint8_t bitmap[VIRTIO_INPUT_BITMAP_BYTES];
	virtio_input_absinfo info;
	size_t length;
	int r;
	if((r=virtio_input_config_bitmap(
		input,VIRTIO_INPUT_CFG_EV_BITS,EV_ABS,bitmap,sizeof(bitmap),&length
	))!=0)return r;
	for(unsigned code=0;code<=ABS_MAX&&code<length*8U;code++){
		int32_t minimum,maximum,fuzz,flat,resolution;
		if(!(bitmap[code/8U]&BIT(code%8U)))continue;
		if((r=virtio_input_config_payload(
			input,VIRTIO_INPUT_CFG_ABS_INFO,(uint8_t)code,&info,sizeof(info),&length
		))!=0)return r;
		if(length<sizeof(info))RET(EPROTO);
		minimum=(int32_t)virtio_input_le32(info.min);
		maximum=(int32_t)virtio_input_le32(info.max);
		fuzz=(int32_t)virtio_input_le32(info.fuzz);
		flat=(int32_t)virtio_input_le32(info.flat);
		resolution=(int32_t)virtio_input_le32(info.res);
		if(unlikely(minimum>maximum||fuzz<0||flat<0||resolution<0))RET(EPROTO);
		if((r=input_set_abs_params(
			&input->input,code,minimum,maximum,fuzz,flat,resolution
		))!=0)return r;
	}
	return 0;
}

static int virtio_input_read_identity(virtio_input*input){
	virtio_input_devids ids;
	size_t length;
	int r;
	if((r=virtio_input_config_string(
		input,VIRTIO_INPUT_CFG_ID_NAME,input->name,sizeof(input->name)
	))!=0)return r;
	if(!input->name[0])snprintf(input->name,sizeof(input->name),"VirtIO input");
	if((r=virtio_input_config_string(
		input,VIRTIO_INPUT_CFG_ID_SERIAL,input->serial,sizeof(input->serial)
	))!=0)return r;
	if((r=virtio_input_config_payload(
		input,VIRTIO_INPUT_CFG_ID_DEVIDS,0,&ids,sizeof(ids),&length
	))!=0)return r;
	input->input.id=(input_id){.bustype=BUS_VIRTUAL};
	if(length>=sizeof(ids)){
		input->input.id.bustype=virtio_input_le16(ids.bustype);
		input->input.id.vendor=virtio_input_le16(ids.vendor);
		input->input.id.product=virtio_input_le16(ids.product);
		input->input.id.version=virtio_input_le16(ids.version);
	}
	snprintf(input->phys,sizeof(input->phys),"virtio-input/%u",input->vdev->device_id);
	input->input.name=input->name;
	input->input.phys=input->phys;
	input->input.dev=input->vdev->dev;
	input->input.driver_data=input;
	input->input.kind=INPUT_DEVICE_GENERIC;
	return 0;
}

static int virtio_input_output_event(input_dev*dev,unsigned type,unsigned code,int value){
	virtio_input*input=input_get_drvdata(dev);
	virtio_input_status*status;
	virtio_sg sg;
	int r;
	if(unlikely(!input||type!=EV_LED))return ENOTSUP;
	if(unlikely(!(status=zalloc(sizeof(*status)))))return ENOMEM;
	status->event.type=virtio_input_le16((uint16_t)type);
	status->event.code=virtio_input_le16((uint16_t)code);
	status->event.value=virtio_input_le32((uint32_t)value);
	sg=(virtio_sg){.addr=&status->event,.length=sizeof(status->event)};
	spinlock_lock(&input->status_lock);
	if(!input->ready||__atomic_load_n(&input->stopping,__ATOMIC_ACQUIRE)){
		spinlock_unlock(&input->status_lock);
		free(status);
		return ENODEV;
	}
	r=virtio_queue_add(input->status_queue,&sg,1,status);
	if(!r)status->next=input->status_pending,input->status_pending=status;
	spinlock_unlock(&input->status_lock);
	if(r){
		free(status);
		return r;
	}
	virtio_queue_kick(input->status_queue);
	return 0;
}

static int virtio_input_set_kind(virtio_input*input){
	int slots;
	if(input_test_capability(&input->input,EV_ABS,ABS_MT_SLOT)){
		slots=input->input.absinfo[ABS_MT_SLOT].maximum+1;
		if(unlikely(slots<=0||slots>(int)INPUT_MT_MAX_SLOTS))RET(E2BIG);
		CHKRET(input_mt_init_slots(
			&input->input,(unsigned)slots,
			input->input.properties&INPUT_PROP_DIRECT?INPUT_MT_DIRECT:0
		));
	}
	if(input->input.properties&INPUT_PROP_DIRECT)
		input->input.kind=INPUT_DEVICE_TOUCHSCREEN;
	else if(
		input_test_capability(&input->input,EV_KEY,BTN_GAMEPAD)||
		input_test_capability(&input->input,EV_KEY,BTN_TL)||
		input_test_capability(&input->input,EV_KEY,BTN_TR)||
		input_test_capability(&input->input,EV_ABS,ABS_RX)||
		input_test_capability(&input->input,EV_ABS,ABS_RY)||
		input_test_capability(&input->input,EV_ABS,ABS_Z)||
		input_test_capability(&input->input,EV_ABS,ABS_RZ)||
		input_test_capability(&input->input,EV_ABS,ABS_HAT0X)
	)input->input.kind=INPUT_DEVICE_GAMEPAD;
	else if(
		input_test_capability(&input->input,EV_ABS,ABS_X)||
		input_test_capability(&input->input,EV_ABS,ABS_Y)||
		input_test_capability(&input->input,EV_ABS,ABS_MT_POSITION_X)
	)input->input.kind=INPUT_DEVICE_TABLET;
	else if(
		input_test_capability(&input->input,EV_REL,REL_X)||
		input_test_capability(&input->input,EV_REL,REL_Y)
	)input->input.kind=INPUT_DEVICE_MOUSE;
	else if(
		input_test_capability(&input->input,EV_KEY,KEY_A)||
		input_test_capability(&input->input,EV_KEY,KEY_ENTER)
	)input->input.kind=INPUT_DEVICE_KEYBOARD;
	return 0;
}

static int virtio_input_discover(virtio_input*input){
	uint8_t bitmap[VIRTIO_INPUT_BITMAP_BYTES];
	int r;
	if(unlikely(!input||!input->vdev||!input->vdev->ops->read_config))RET(EINVAL);
	if((r=virtio_input_read_identity(input))!=0)return r;
	if((r=virtio_input_apply_properties(input))!=0)return r;
	if((r=virtio_input_apply_event_bits(input,EV_KEY,bitmap,sizeof(bitmap)))!=0)return r;
	if((r=virtio_input_apply_event_bits(input,EV_REL,bitmap,sizeof(bitmap)))!=0)return r;
	if((r=virtio_input_apply_abs(input))!=0)return r;
	if((r=virtio_input_apply_event_bits(input,EV_SW,bitmap,sizeof(bitmap)))!=0)return r;
	if((r=virtio_input_apply_event_bits(input,EV_MSC,bitmap,sizeof(bitmap)))!=0)return r;
	if((r=virtio_input_apply_event_bits(input,EV_LED,bitmap,sizeof(bitmap)))!=0)return r;
	input->input.output_event=virtio_input_output_event;
	return virtio_input_set_kind(input);
}

static void virtio_input_report_event(virtio_input*input,virtio_input_event*event,size_t length);

static void virtio_input_recycle_events(virtio_input*input){
	virtio_input_event*event;
	uint32_t used;
	virtio_sg sg;
	bool kick=false;
	while((event=virtio_queue_get_buf(input->event_queue,&used))){
		if(__atomic_load_n(&input->stopping,__ATOMIC_ACQUIRE))continue;
		virtio_input_report_event(input,event,used);
		sg=(virtio_sg){.addr=event,.length=sizeof(*event),.device_writes=true};
		if(virtio_queue_add(input->event_queue,&sg,1,event)==0)kick=true;
	}
	if(kick)(void)virtio_queue_kick(input->event_queue);
}

static void virtio_input_drain_events(virtio_input*input){
	virtio_input_recycle_events(input);
}

static bool virtio_input_queue_irq(virtio_queue*queue){
	virtio_input*input=queue&&queue->vdev?queue->vdev->driver_data:NULL;
	if(unlikely(!input))return false;
	if(virtio_queue_is_broken(queue)){
		__atomic_store_n(&input->stopping,true,__ATOMIC_RELEASE);
		complete_all(&input->work_ready);
	}else complete(&input->work_ready);
	return true;
}

static void virtio_input_remove_status(virtio_input*input,virtio_input_status*status){
	virtio_input_status**at;
	bool found=false;
	spinlock_lock(&input->status_lock);
	for(at=&input->status_pending;*at&&*at!=status;at=&(*at)->next);
	if(*at){
		*at=status->next;
		status->next=NULL;
		found=true;
	}
	spinlock_unlock(&input->status_lock);
	if(found)free(status);
}

static void virtio_input_drain_status(virtio_input*input){
	virtio_input_status*status;
	uint32_t used;
	while((status=virtio_queue_get_buf(input->status_queue,&used)))
		virtio_input_remove_status(input,status);
}

static bool virtio_input_drain_queues(virtio_input*input,bool wait){
	int r;
	if(wait)r=mutex_lock_uninterruptible(&input->drain_lock);
	else r=mutex_trylock(&input->drain_lock);
	if(r)return false;
	virtio_input_drain_status(input);
	virtio_input_drain_events(input);
	mutex_unlock(&input->drain_lock);
	return true;
}

static int virtio_input_post_events(virtio_input*input){
	virtio_sg sg;
	unsigned posted=0;
	int r=0;
	for(unsigned i=0;i<input->event_count;i++){
		sg=(virtio_sg){
			.addr=&input->events[i],
			.length=sizeof(input->events[i]),
			.device_writes=true,
		};
		if((r=virtio_queue_add(input->event_queue,&sg,1,&input->events[i]))!=0)break;
		posted++;
	}
	if(posted)virtio_queue_kick(input->event_queue);
	return posted==input->event_count?0:r?:EIO;
}

static void virtio_input_report_event(virtio_input*input,virtio_input_event*event,size_t length){
	static unsigned reported;
	unsigned type,code,n;
	int32_t value;
	if(length<sizeof(*event))return;
	type=virtio_input_le16(event->type),code=virtio_input_le16(event->code);
	value=(int32_t)virtio_input_le32(event->value);
	n=__atomic_fetch_add(&reported,1,__ATOMIC_RELAXED);
	if(n<8U)log_debug(
		"virtio-input %s event type=%u code=%u value=%d",
		input->name,type,code,value
	);
	input_event(&input->input,type,code,value);
}

static void virtio_input_list_add(virtio_input*input){
	uintn_t flags=spinlock_lock_irqsave(&virtio_input_list_lock);
	input->list_next=virtio_input_list;
	virtio_input_list=input;
	spinlock_unlock_irqrestore(&virtio_input_list_lock,flags);
}

static bool virtio_input_poll_get_locked(virtio_input*input){
	if(!input||!input->ready||__atomic_load_n(&input->stopping,__ATOMIC_ACQUIRE))return false;
	if(!input->poll_refs)completion_reinit(&input->poll_idle);
	input->poll_refs++;
	return true;
}

static void virtio_input_poll_put(virtio_input*input){
	bool idle=false;
	uintn_t flags=spinlock_lock_irqsave(&virtio_input_list_lock);
	if(input&&input->poll_refs)idle=--input->poll_refs==0;
	spinlock_unlock_irqrestore(&virtio_input_list_lock,flags);
	if(idle)complete_all(&input->poll_idle);
}

static void virtio_input_list_remove(virtio_input*input){
	virtio_input**at;
	bool idle;
	int r;
	uintn_t flags=spinlock_lock_irqsave(&virtio_input_list_lock);
	for(at=&virtio_input_list;*at;at=&(*at)->list_next){
		if(*at!=input)continue;
		*at=input->list_next;
		input->list_next=NULL;
		break;
	}
	idle=!input->poll_refs;
	spinlock_unlock_irqrestore(&virtio_input_list_lock,flags);
	while(!idle){
		do{
			r=wait_for_completion(&input->poll_idle);
		}while(r==EINTR);
		flags=spinlock_lock_irqsave(&virtio_input_list_lock);
		idle=!input->poll_refs;
		spinlock_unlock_irqrestore(&virtio_input_list_lock,flags);
		if(r&&!idle)task_yield();
	}
}

static uint64_t virtio_input_next_poll_generation_locked(void){
	virtio_input*input;
	virtio_input_poll_generation++;
	if(likely(virtio_input_poll_generation))return virtio_input_poll_generation;
	for(input=virtio_input_list;input;input=input->list_next)input->poll_generation=0;
	return ++virtio_input_poll_generation;
}

static unsigned virtio_input_poll_snapshot_locked(
	virtio_input**snapshot,unsigned capacity,uint64_t generation
){
	virtio_input*input;
	unsigned count=0;
	for(input=virtio_input_list;input&&count<capacity;input=input->list_next){
		if(input->poll_generation==generation)continue;
		input->poll_generation=generation;
		if(virtio_input_poll_get_locked(input))snapshot[count++]=input;
	}
	return count;
}

void virtio_input_poll_pending(void){
	virtio_input*snapshot[VIRTIO_INPUT_POLL_BATCH];
	uint64_t generation;
	unsigned count;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&virtio_input_list_lock);
	if(virtio_input_poll_running){
		spinlock_unlock_irqrestore(&virtio_input_list_lock,flags);
		return;
	}
	virtio_input_poll_running=true;
	generation=virtio_input_next_poll_generation_locked();
	spinlock_unlock_irqrestore(&virtio_input_list_lock,flags);
	do{
		flags=spinlock_lock_irqsave(&virtio_input_list_lock);
		count=virtio_input_poll_snapshot_locked(snapshot,ARRAY_SIZE(snapshot),generation);
		spinlock_unlock_irqrestore(&virtio_input_list_lock,flags);
		for(unsigned index=0;index<count;index++){
			(void)virtio_input_drain_queues(snapshot[index],false);
			virtio_input_poll_put(snapshot[index]);
		}
	}while(count==ARRAY_SIZE(snapshot));
	flags=spinlock_lock_irqsave(&virtio_input_list_lock);
	virtio_input_poll_running=false;
	spinlock_unlock_irqrestore(&virtio_input_list_lock,flags);
}

static int virtio_input_worker(void*argument){
	virtio_input*input=argument;
	log_info("virtio-input worker %s running",input->name);
	for(;;){
		int r;
		sched_handoff_checkpoint();
		do{
			r=wait_for_completion_timeout(&input->work_ready,16);
		}while(r==EINTR);
		if(r&&r!=ETIMEDOUT)return r;
		(void)virtio_input_drain_queues(input,true);
		if(__atomic_load_n(&input->stopping,__ATOMIC_ACQUIRE))break;
	}
	(void)virtio_input_drain_queues(input,true);
	return 0;
}

static int virtio_input_start_worker(virtio_input*input){
	int r;
	input->worker=task_create_kernel_ex(
		"virtio-input",virtio_input_worker,input,TASK_PRIORITY_HIGHEST,false
	);
	if(!input->worker)return errno?:ENOMEM;
	if((r=task_start(input->worker))!=0){
		task_free(input->worker),input->worker=NULL;
		return r;
	}
	input->worker_started=true;
	return 0;
}

static int virtio_input_stop_worker(virtio_input*input){
	int r;
	if(!input||!input->worker)return 0;
	__atomic_store_n(&input->stopping,true,__ATOMIC_RELEASE);
	complete_all(&input->work_ready);
	do{
		r=task_join(input->worker,NULL);
	}while(r==EINTR);
	if(r)return r;
	input->worker=NULL,input->worker_started=false;
	return 0;
}

static void virtio_input_free_status(virtio_input*input){
	virtio_input_status*status;
	for(;;){
		spinlock_lock(&input->status_lock);
		status=input->status_pending;
		if(status)input->status_pending=status->next;
		spinlock_unlock(&input->status_lock);
		if(!status)break;
		free(status);
	}
}

static int virtio_input_create_queues(virtio_input*input){
	uint16_t event_size=virtio_input_queue_size(input->vdev,0);
	uint16_t status_size=virtio_input_queue_size(input->vdev,1);
	if(!event_size||!status_size)RET(ENOSPC);
	input->event_count=MIN((unsigned)event_size,VIRTIO_INPUT_EVENT_BUFFERS);
	if(unlikely(!(input->event_queue=virtio_queue_create(input->vdev,0,event_size))))return errno?:ENOMEM;
	if(unlikely(!(input->status_queue=virtio_queue_create(input->vdev,1,status_size)))){
		int r=errno?:ENOMEM;
		virtio_queue_delete(input->event_queue),input->event_queue=NULL;
		return r;
	}
	virtio_queue_set_callback(input->event_queue,virtio_input_queue_irq);
	virtio_queue_set_callback(input->status_queue,virtio_input_queue_irq);
	return 0;
}

static void virtio_input_delete_queues(virtio_input*input){
	if(input->status_queue){
		virtio_input_drain_status(input);
		virtio_queue_delete(input->status_queue);
		input->status_queue=NULL;
	}
	if(input->event_queue){
		virtio_queue_delete(input->event_queue);
		input->event_queue=NULL;
	}
}

static int virtio_input_probe(virtio_device*vdev){
	virtio_input*input;
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_INPUT||!vdev->ops||!vdev->ops->read_config))RET(EINVAL);
	if(unlikely(!(input=zalloc(sizeof(*input)))))RET(ENOMEM);
	input->vdev=vdev,vdev->driver_data=input;
	spinlock_init(&input->status_lock);
	completion_init(&input->work_ready,"virtio-input");
	completion_init(&input->poll_idle,"virtio-input-poll");
	mutex_init(&input->drain_lock,"virtio-input-drain");
	if((r=virtio_negotiate_features(vdev,0))!=0)goto fail;
	if((r=virtio_input_discover(input))!=0)goto fail;
	if((r=virtio_input_create_queues(input))!=0)goto fail;
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail_queue;
	if((r=input_register_device(&input->input))!=0)goto fail_ready;
	input->input_registered=true;
	if((r=virtio_input_post_events(input))!=0)goto fail_registered;
	if((r=virtio_input_start_worker(input))!=0)goto fail_registered;
	input->ready=true;
	virtio_input_list_add(input);
	dev_info(
		vdev->dev,"VirtIO input device %s ready kind %u props 0x%x",
		input->name,(unsigned)input->input.kind,input->input.properties
	);
	return 0;
fail_registered:
	input_unregister_device(&input->input);
	input->input_registered=false;
fail_ready:
	input->ready=false;
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
fail_queue:
	virtio_input_delete_queues(input);
fail:
	virtio_input_free_status(input);
	vdev->driver_data=NULL;
	free(input);
	return r;
}

static int virtio_input_prepare_remove(virtio_device*vdev){
	virtio_input*input=vdev?vdev->driver_data:NULL;
	int r;
	if(!input||input->remove_prepared)return 0;
	virtio_input_list_remove(input);
	spinlock_lock(&input->status_lock);
	input->ready=false;
	__atomic_store_n(&input->stopping,true,__ATOMIC_RELEASE);
	spinlock_unlock(&input->status_lock);
	if((r=virtio_input_stop_worker(input))!=0)return r;
	input->remove_prepared=true;
	return 0;
}

static void virtio_input_cancel_remove(virtio_device*vdev){
	virtio_input*input=vdev?vdev->driver_data:NULL;
	int r;
	if(!input||!input->remove_prepared)return;
	completion_reinit(&input->work_ready);
	__atomic_store_n(&input->stopping,false,__ATOMIC_RELEASE);
	if((r=virtio_input_start_worker(input))!=0){
		__atomic_store_n(&input->stopping,true,__ATOMIC_RELEASE);
		dev_error(vdev->dev,"failed to resume VirtIO input worker: %s",strerror(r));
		return;
	}
	spinlock_lock(&input->status_lock);
	input->ready=true;
	spinlock_unlock(&input->status_lock);
	input->remove_prepared=false;
	virtio_input_list_add(input);
	complete(&input->work_ready);
}

static void virtio_input_remove(virtio_device*vdev){
	virtio_input*input=vdev?vdev->driver_data:NULL;
	if(!input)return;
	virtio_reset_device(vdev);
	virtio_synchronize_interrupts(vdev);
	if(input->input_registered){
		input_unregister_device(&input->input);
		input->input_registered=false;
	}
	virtio_input_delete_queues(input);
	virtio_input_free_status(input);
	vdev->driver_data=NULL;
	free(input);
}

static const virtio_device_id virtio_input_ids[]={
	{VIRTIO_ID_INPUT,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver virtio_input_driver={
	.name="virtio-input",
	.ids=virtio_input_ids,
	.probe=virtio_input_probe,
	.prepare_remove=virtio_input_prepare_remove,
	.cancel_remove=virtio_input_cancel_remove,
	.remove=virtio_input_remove,
};

static void virtio_input_register(void){
	int r=virtio_register_driver(&virtio_input_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-input: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(virtio_input_register);
