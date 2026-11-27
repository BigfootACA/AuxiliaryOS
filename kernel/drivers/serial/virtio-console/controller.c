/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * VirtIO console controller and multiport control protocol.
 */

#define TAG "virtio-console"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/virtio/virtio.h>
#include<platform.h>
#include"virtio-console.h"

#define VIRTIO_CONSOLE_WAIT_POLL_MS 1000U

static spinlock virtio_console_instance_lock=spinlock_initiator;
static unsigned virtio_console_next_instance;

static uint16_t virtio_console_le16(uint16_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap16(value);
#else
	return value;
#endif
}

static uint32_t virtio_console_le32(uint32_t value){
#if defined(__BYTE_ORDER__)&&__BYTE_ORDER__==__ORDER_BIG_ENDIAN__
	return __builtin_bswap32(value);
#else
	return value;
#endif
}

static uint16_t virtio_console_queue_size(virtio_device*vdev,uint16_t index){
	uint16_t size=vdev->ops->get_queue_size(vdev,index);
	uint16_t selected=1;
	if(!size)return 0;
	while(selected<=UINT16_MAX/2U&&selected<=size/2U)selected=(uint16_t)(selected*2U);
	return selected;
}

int virtio_console_wait_used(
	virtio_console_controller*controller,virtio_queue*queue,
	completion*event,void*expected,uint32_t*used
){
	void*cookie;
	int r;
	if(unlikely(!controller||!queue||!event||!expected))return EINVAL;
	for(;;){
		if((cookie=virtio_queue_get_buf(queue,used)))return cookie==expected?0:EPROTO;
		if(virtio_queue_is_broken(queue))return EIO;
		if(__atomic_load_n(&controller->stopping,__ATOMIC_ACQUIRE))return ECANCELED;
		if(!sched_is_enabled()){
			cpu_relax();
			continue;
		}
		do{
			r=wait_for_completion_timeout(event,VIRTIO_CONSOLE_WAIT_POLL_MS);
		}while(r==EINTR);
		if(r==ENOTSUP)do{
			r=wait_for_completion(event);
		}while(r==EINTR);
		if(r&&r!=ETIMEDOUT)return r;
	}
}

unsigned virtio_console_queue_port(uint16_t index){
	return index<2U?0U:(unsigned)(index-2U)/2U;
}

bool virtio_console_queue_input(uint16_t index){
	return index==0U||(index>=4U&&(index&1U)==0U);
}

static bool virtio_console_queue_irq(virtio_queue*queue){
	virtio_console_controller*controller=queue&&queue->vdev?queue->vdev->driver_data:NULL;
	unsigned id;
	if(unlikely(!controller))return false;
	if(virtio_queue_is_broken(queue)){
		if(controller->multiport&&queue==controller->control_output_queue)complete_all(&controller->control_tx_complete);
		else if(virtio_console_queue_input(queue->index))complete_all(&controller->receive_event);
		else{
			id=virtio_console_queue_port(queue->index);
			if(id<controller->max_ports&&controller->ports[id])
				complete_all(&controller->ports[id]->tx_complete);
		}
	}else if(controller->multiport&&queue==controller->control_input_queue)complete(&controller->receive_event);
	else if(controller->multiport&&queue==controller->control_output_queue)complete(&controller->control_tx_complete);
	else if(virtio_console_queue_input(queue->index))complete(&controller->receive_event);
	else{
		id=virtio_console_queue_port(queue->index);
		if(id>=controller->max_ports||!controller->ports[id])return false;
		virtio_console_port_tx_wake(controller->ports[id]);
	}
	return true;
}

static virtio_queue*virtio_console_create_queue(virtio_console_controller*controller,uint16_t index){
	uint16_t size=virtio_console_queue_size(controller->vdev,index);
	virtio_queue*queue;
	if(!size){
		errno=ENOSPC;
		return NULL;
	}
	queue=virtio_queue_create(controller->vdev,index,size);
	if(queue)virtio_queue_set_callback(queue,virtio_console_queue_irq);
	return queue;
}

static int virtio_console_create_queues(virtio_console_controller*controller){
	if(unlikely(!(controller->input_queues[0]=virtio_console_create_queue(controller,0))))return errno?:ENOMEM;
	if(unlikely(!(controller->output_queues[0]=virtio_console_create_queue(controller,1))))return errno?:ENOMEM;
	if(!controller->multiport)return 0;
	if(unlikely(!(controller->control_input_queue=virtio_console_create_queue(controller,2))))return errno?:ENOMEM;
	if(unlikely(!(controller->control_output_queue=virtio_console_create_queue(controller,3))))return errno?:ENOMEM;
	for(unsigned id=1;id<controller->max_ports;id++){
		uint16_t input=(uint16_t)(2U+id*2U);
		if(unlikely(!(controller->input_queues[id]=virtio_console_create_queue(controller,input))))return errno?:ENOMEM;
		if(unlikely(!(controller->output_queues[id]=virtio_console_create_queue(controller,input+1U))))return errno?:ENOMEM;
	}
	return 0;
}

static void virtio_console_delete_queues(virtio_console_controller*controller){
	if(!controller||!controller->vdev)return;
	while(controller->vdev->queues)virtio_queue_delete(controller->vdev->queues);
	controller->control_input_queue=NULL;
	controller->control_output_queue=NULL;
	for(unsigned id=0;id<controller->max_ports;id++){
		controller->input_queues[id]=NULL;
		controller->output_queues[id]=NULL;
	}
}

static int virtio_console_post_control_input(virtio_console_controller*controller){
	virtio_sg sg;
	int r;
	if(unlikely(!controller||!controller->control_input_queue||
		__atomic_load_n(&controller->stopping,__ATOMIC_ACQUIRE)))return ENODEV;
	if(controller->control_input_posted)return 0;
	memzero(controller->control_input,sizeof(controller->control_input));
	sg=(virtio_sg){.addr=controller->control_input,.length=sizeof(controller->control_input),.device_writes=true};
	if((r=virtio_queue_add(controller->control_input_queue,&sg,1,controller))!=0)return r;
	controller->control_input_posted=true;
	(void)virtio_queue_kick(controller->control_input_queue);
	return 0;
}

static int virtio_console_send_control(virtio_console_controller*controller,uint32_t id,uint16_t event,uint16_t value){
	virtio_sg sg;
	uint32_t used;
	int r;
	if(unlikely(!controller||!controller->multiport||!controller->control_output_queue))return ENOTSUP;
	if((r=mutex_lock(&controller->control_tx_lock))!=0)return r;
	controller->control_output.id=virtio_console_le32(id);
	controller->control_output.event=virtio_console_le16(event);
	controller->control_output.value=virtio_console_le16(value);
	sg=(virtio_sg){.addr=&controller->control_output,.length=sizeof(controller->control_output)};
	completion_reinit(&controller->control_tx_complete);
	if((r=virtio_queue_add(controller->control_output_queue,&sg,1,controller))==0){
		(void)virtio_queue_kick(controller->control_output_queue);
		r=virtio_console_wait_used(
			controller,controller->control_output_queue,
			&controller->control_tx_complete,controller,&used
		);
	}
	mutex_unlock(&controller->control_tx_lock);
	return r;
}

static int virtio_console_handle_control(virtio_console_controller*controller,const uint8_t*data,size_t length){
	virtio_console_control control;
	virtio_console_port*port;
	uint32_t id;
	uint16_t event,value;
	int result,r;
	if(unlikely(!virtio_console_control_message_valid(data,length)))return EPROTO;
	memcpy(&control,data,sizeof(control));
	id=virtio_console_le32(control.id);
	event=virtio_console_le16(control.event);
	value=virtio_console_le16(control.value);
	if(event==VIRTIO_CONSOLE_PORT_ADD){
		result=id<controller->max_ports?virtio_console_port_add(controller,id):EINVAL;
		r=virtio_console_send_control(controller,id,VIRTIO_CONSOLE_PORT_READY,result?0U:1U);
		if(!result&&r)result=r;
		if(!result&&(r=virtio_console_send_control(controller,id,VIRTIO_CONSOLE_PORT_OPEN,1U))!=0)result=r;
		return result;
	}
	if(unlikely(id>=controller->max_ports||(port=controller->ports[id])==NULL))return ENODEV;
	switch(event){
		case VIRTIO_CONSOLE_PORT_REMOVE:
			virtio_console_port_remove(controller,id);
			return 0;
		case VIRTIO_CONSOLE_CONSOLE_PORT:
			if(!value)return 0;
			port->console=true;
			port->backend->features.console=true;
			return virtio_console_send_control(controller,id,VIRTIO_CONSOLE_PORT_OPEN,1U);
		case VIRTIO_CONSOLE_PORT_OPEN:
			spinlock_lock(&port->rx_lock);
			__atomic_store_n(&port->host_open,value!=0,__ATOMIC_RELEASE);
			wait_queue_wake_all(&port->rx_wait);
			spinlock_unlock(&port->rx_lock);
			return 0;
		case VIRTIO_CONSOLE_RESIZE:
		case VIRTIO_CONSOLE_PORT_NAME:return 0;
		default:return ENOTSUP;
	}
}

bool virtio_console_control_message_valid(const void*data,size_t length){
	virtio_console_control control;
	uint16_t event;
	if(!data||length<sizeof(control)||length>VIRTIO_CONSOLE_CONTROL_SIZE)return false;
	memcpy(&control,data,sizeof(control));
	event=virtio_console_le16(control.event);
	if(event==VIRTIO_CONSOLE_RESIZE)return length==sizeof(control)+2U*sizeof(uint16_t);
	if(event==VIRTIO_CONSOLE_PORT_NAME)return true;
	return length==sizeof(control);
}

static int virtio_console_drain_control(virtio_console_controller*controller){
	void*cookie;
	uint32_t used;
	int first=0,r;
	if(!controller->multiport)return 0;
	while((cookie=virtio_queue_get_buf(controller->control_input_queue,&used))){
		controller->control_input_posted=false;
		if(cookie!=controller)r=EPROTO;
		else if(used>sizeof(controller->control_input))r=EPROTO;
		else r=virtio_console_handle_control(controller,controller->control_input,used);
		if(r&&r!=ENODEV&&!first)first=r;
		if(r&&r!=ENODEV)dev_warn(controller->vdev->dev,"control message failed: %s",strerror(r));
		if(!__atomic_load_n(&controller->stopping,__ATOMIC_ACQUIRE)&&
			(r=virtio_console_post_control_input(controller))!=0&&!first)first=r;
	}
	return first;
}

static int virtio_console_worker(void*argument){
	virtio_console_controller*controller=argument;
	for(;;){
		int r;
		// where a kexec or firmware handoff can freeze it; it holds no lock here
		do{
			r=wait_for_completion_handoff_timeout(&controller->receive_event,VIRTIO_CONSOLE_WAIT_POLL_MS);
		}while(r==EINTR);
		if(r==ENOTSUP)do{
			r=wait_for_completion_handoff(&controller->receive_event);
		}while(r==EINTR);
		if(r&&r!=ETIMEDOUT)return r;
		if(__atomic_load_n(&controller->stopping,__ATOMIC_ACQUIRE))break;
		(void)virtio_console_drain_control(controller);
		for(unsigned id=0;id<controller->max_ports;id++)if(controller->ports[id]){
			r=virtio_console_port_drain_input(controller->ports[id]);
			if(r&&r!=ENODEV)dev_warn(controller->ports[id]->backend,"receive queue failed: %s",strerror(r));
		}
	}
	return 0;
}

static int virtio_console_start_worker(virtio_console_controller*controller){
	task*worker;
	int r;
	worker=task_create_kernel_ex("virtio-console",virtio_console_worker,controller,TASK_PRIORITY_DEFAULT,false);
	if(!worker)return errno?:ENOMEM;
	controller->worker=worker;
	if((r=task_start(worker))!=0){
		controller->worker=NULL;
		task_free(worker);
		return r;
	}
	return 0;
}

static void virtio_console_stop_worker(virtio_console_controller*controller){
	int r;
	if(!controller||!controller->worker)return;
	__atomic_store_n(&controller->stopping,true,__ATOMIC_RELEASE);
	complete_all(&controller->receive_event);
	complete_all(&controller->control_tx_complete);
	do{
		r=task_join(controller->worker,NULL);
	}while(r==EINTR);
	if(r)dev_warn(controller->vdev->dev,"event worker stopped with error: %s",strerror(r));
	controller->worker=NULL;
}

static void virtio_console_free(virtio_console_controller*controller){
	if(!controller)return;
	free(controller->ports);
	free(controller->output_queues);
	free(controller->input_queues);
	free(controller);
}

static int virtio_console_probe(virtio_device*vdev){
	virtio_console_controller*controller;
	uint32_t max_ports=1;
	uint64_t wanted=BIT(VIRTIO_CONSOLE_F_SIZE)|BIT(VIRTIO_CONSOLE_F_MULTIPORT);
	int r;
	if(unlikely(!vdev||vdev->device_id!=VIRTIO_ID_CONSOLE||!vdev->ops||!vdev->ops->get_queue_size))return EINVAL;
	if(unlikely(!(controller=zalloc(sizeof(*controller)))))return ENOMEM;
	controller->vdev=vdev;
	vdev->driver_data=controller;
	if((r=virtio_negotiate_features(vdev,wanted))!=0)goto fail;
	controller->multiport=!!(vdev->features&BIT(VIRTIO_CONSOLE_F_MULTIPORT));
	if(controller->multiport){
		if(!vdev->ops->read_config){
			r=ENOTSUP;
			goto fail;
		}
		if((r=vdev->ops->read_config(vdev,offsetof(virtio_console_config,max_ports),&max_ports,sizeof(max_ports)))!=0)goto fail;
		max_ports=virtio_console_le32(max_ports);
		if(!max_ports||max_ports>VIRTIO_CONSOLE_MAX_PORTS){
			r=E2BIG;
			goto fail;
		}
	}
	controller->max_ports=max_ports;
	controller->input_queues=zalloc(sizeof(*controller->input_queues)*max_ports);
	controller->output_queues=zalloc(sizeof(*controller->output_queues)*max_ports);
	controller->ports=zalloc(sizeof(*controller->ports)*max_ports);
	if(!controller->input_queues||!controller->output_queues||!controller->ports){
		r=ENOMEM;
		goto fail;
	}
	completion_init(&controller->receive_event,"virtio-console-rx");
	completion_init(&controller->control_tx_complete,"virtio-console-control-tx");
	mutex_init(&controller->control_tx_lock,"virtio-console-control");
	spinlock_lock(&virtio_console_instance_lock);
	controller->instance=virtio_console_next_instance++;
	spinlock_unlock(&virtio_console_instance_lock);
	if((r=virtio_console_create_queues(controller))!=0)goto fail_queue;
	if((r=virtio_console_start_worker(controller))!=0)goto fail_queue;
	if((r=virtio_set_status(vdev,vdev->status|VIRTIO_STATUS_DRIVER_OK))!=0)goto fail_worker;
	if(controller->multiport){
		if((r=virtio_console_post_control_input(controller))!=0)goto fail_ready;
		if((r=virtio_console_send_control(controller,VIRTIO_CONSOLE_BAD_ID,VIRTIO_CONSOLE_DEVICE_READY,1U))!=0)goto fail_ready;
	}else if((r=virtio_console_port_add(controller,0))!=0)goto fail_ready;
	log_info("virtio-console: controller %u with %u port slot(s)",controller->instance,controller->max_ports);
	return 0;
fail_ready:
	virtio_reset_device(vdev);
fail_worker:
	for(unsigned id=0;id<controller->max_ports;id++)virtio_console_port_remove(controller,id);
	virtio_console_stop_worker(controller);
	virtio_console_port_disconnect_all(controller);
fail_queue:
	virtio_reset_device(vdev);
	virtio_console_delete_queues(controller);
fail:
	vdev->driver_data=NULL;
	virtio_console_free(controller);
	return r;
}

static void virtio_console_remove(virtio_device*vdev){
	virtio_console_controller*controller=vdev?vdev->driver_data:NULL;
	if(!controller)return;
	__atomic_store_n(&controller->stopping,true,__ATOMIC_RELEASE);
	for(unsigned id=0;id<controller->max_ports;id++)virtio_console_port_remove(controller,id);
	virtio_console_stop_worker(controller);
	virtio_console_port_disconnect_all(controller);
	virtio_reset_device(vdev);
	virtio_console_delete_queues(controller);
	vdev->driver_data=NULL;
	virtio_console_free(controller);
}

static const virtio_device_id virtio_console_ids[]={
	{VIRTIO_ID_CONSOLE,VIRTIO_VENDOR_ANY},
	{VIRTIO_ID_NONE,0},
};

static virtio_driver virtio_console_driver={
	.name="virtio-console",
	.ids=virtio_console_ids,
	.features=BIT(VIRTIO_CONSOLE_F_SIZE)|BIT(VIRTIO_CONSOLE_F_MULTIPORT),
	.probe=virtio_console_probe,
	.remove=virtio_console_remove,
};

static void virtio_console_register(void){
	int r=virtio_register_driver(&virtio_console_driver);
	if(r&&r!=EEXIST)log_warn("failed to register virtio-console: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(virtio_console_register);
