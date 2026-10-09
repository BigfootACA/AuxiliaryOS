/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * VirtIO console serial ports.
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
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/tty/serial.h>
#include<kernel/tty/tty.h>
#include"virtio-console.h"

static bool virtio_console_rx_empty(const virtio_console_port*port){
	return port->rx_head==port->rx_tail;
}

static bool virtio_console_rx_full(const virtio_console_port*port){
	return port->rx_head-port->rx_tail>=VIRTIO_CONSOLE_RX_RING_SIZE;
}

static size_t virtio_console_rx_store(virtio_console_port*port,const uint8_t*data,size_t length){
	size_t stored=0;
	spinlock_lock(&port->rx_lock);
	while(stored<length&&!virtio_console_rx_full(port)){
		port->rx_ring[port->rx_head&(VIRTIO_CONSOLE_RX_RING_SIZE-1U)]=data[stored++];
		port->rx_head++;
	}
	spinlock_unlock(&port->rx_lock);
	if(stored)wait_queue_wake_all(&port->rx_wait);
	return stored;
}

static int virtio_console_post_input(virtio_console_port*port){
	virtio_console_controller*controller=port?port->controller:NULL;
	virtio_sg sg;
	int r;
	if(unlikely(!controller||!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE)||
		!port->input_queue||__atomic_load_n(&controller->stopping,__ATOMIC_ACQUIRE)))return ENODEV;
	if(port->input_posted)return 0;
	sg=(virtio_sg){.addr=port->rx_transfer,.length=sizeof(port->rx_transfer),.device_writes=true};
	if((r=virtio_queue_add(port->input_queue,&sg,1,port))!=0)return r;
	port->input_posted=true;
	(void)virtio_queue_kick(port->input_queue);
	return 0;
}

int virtio_console_port_drain_input(virtio_console_port*port){
	virtio_console_port*cookie;
	uint32_t used;
	size_t stored;
	int first=0,r;
	if(unlikely(!port||!port->input_queue))return EINVAL;
	while((cookie=virtio_queue_get_buf(port->input_queue,&used))){
		if(unlikely(cookie!=port))return EPROTO;
		port->input_posted=false;
		if(used>sizeof(port->rx_transfer)){
			used=sizeof(port->rx_transfer);
			first=EPROTO;
		}
		stored=virtio_console_rx_store(port,port->rx_transfer,used);
		if(stored<used)dev_warn(port->backend,"dropped %zu receive bytes because the tty ring is full",(size_t)used-stored);
		if(__atomic_load_n(&port->active,__ATOMIC_ACQUIRE)&&
			!__atomic_load_n(&port->controller->stopping,__ATOMIC_ACQUIRE)&&
			(r=virtio_console_post_input(port))!=0&&!first)first=r;
	}
	return first;
}

void virtio_console_port_tx_wake(virtio_console_port*port){
	if(port)complete(&port->tx_complete);
}

static int virtio_console_getc(device*dev,bool nonblock,uint8_t*value){
	virtio_console_port*port;
	if(unlikely(!dev||!(port=dev->data)||!value))ERET(EINVAL);
	spinlock_lock(&port->rx_lock);
	if(virtio_console_rx_empty(port)){
		bool active=__atomic_load_n(&port->active,__ATOMIC_ACQUIRE);
		spinlock_unlock(&port->rx_lock);
		if(!active)ERET(ENODEV);
		(void)nonblock;
		ERET(EAGAIN);
	}
	*value=port->rx_ring[port->rx_tail&(VIRTIO_CONSOLE_RX_RING_SIZE-1U)];
	port->rx_tail++;
	spinlock_unlock(&port->rx_lock);
	errno=0;
	return 1;
}

static int virtio_console_rx_wait(device*dev,bool nonblock){
	virtio_console_port*port;
	int r=0;
	if(unlikely(!dev))return EINVAL;
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED)return ENODEV;
	if(unlikely(!(port=dev->data)))return EINVAL;
	spinlock_lock(&port->rx_lock);
	for(;;){
		if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED||!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE)){
			r=ENODEV;
			break;
		}
		if(!virtio_console_rx_empty(port))break;
		if(nonblock){
			r=EAGAIN;
			break;
		}
		if((r=wait_queue_wait_guarded(&port->rx_wait,&port->rx_lock))!=0)break;
	}
	if(__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE)!=DEVICE_STARTED||!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE))r=ENODEV;
	spinlock_unlock(&port->rx_lock);
	return r;
}

static void virtio_console_rx_cancel(device*dev){
	virtio_console_port*port=dev?dev->data:NULL;
	if(!port)return;
	spinlock_lock(&port->rx_lock);
	wait_queue_wake_all(&port->rx_wait);
	spinlock_unlock(&port->rx_lock);
}

static int virtio_console_host_wait(virtio_console_port*port,bool nonblock){
	virtio_console_controller*controller=port?port->controller:NULL;
	int r=0;
	if(unlikely(!controller))return ENODEV;
	spinlock_lock(&port->rx_lock);
	while(
		__atomic_load_n(&port->active,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&port->host_open,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&controller->stopping,__ATOMIC_ACQUIRE)
	){
		if(nonblock){
			r=EAGAIN;
			break;
		}
		if((r=wait_queue_wait_guarded(&port->rx_wait,&port->rx_lock))!=0)break;
	}
	if(!r&&(
		!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&controller->stopping,__ATOMIC_ACQUIRE)
	))r=ENODEV;
	spinlock_unlock(&port->rx_lock);
	return r;
}

static int virtio_console_send(virtio_console_port*port,const uint8_t*data,size_t length,bool nonblock){
	virtio_console_controller*controller=port?port->controller:NULL;
	virtio_sg sg;
	uint32_t used;
	int r;
	if(unlikely(!controller||!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&controller->stopping,__ATOMIC_ACQUIRE)||!port->output_queue))return ENODEV;
	if(unlikely(!data||!length||length>sizeof(port->tx_transfer)))return EINVAL;
	if((r=virtio_console_host_wait(port,nonblock))!=0)return r;
	if(data!=port->tx_transfer)memcpy(port->tx_transfer,data,length);
	sg=(virtio_sg){.addr=port->tx_transfer,.length=length};
	completion_reinit(&port->tx_complete);
	if((r=virtio_queue_add(port->output_queue,&sg,1,port))!=0)return r;
	(void)virtio_queue_kick(port->output_queue);
	return virtio_console_wait_used(controller,port->output_queue,&port->tx_complete,port,&used);
}

static ssize_t virtio_console_write(device*dev,bool nonblock,uint8_t*data,size_t length,uint32_t flags){
	virtio_console_port*port;
	size_t done=0;
	if(unlikely(!dev||!(port=dev->data)||(!data&&length)))ERET(EINVAL);
	while(done<length){
		size_t start=done;
		size_t used=0;
		int r;
		while(done<length&&used<sizeof(port->tx_transfer)){
			if(has_bit(flags,SERIAL_WRITE_ONLCR)&&data[done]=='\n'&&(done==0||data[done-1]!='\r')){
				if(sizeof(port->tx_transfer)-used<2U)break;
				port->tx_transfer[used++]='\r';
			}
			port->tx_transfer[used++]=data[done++];
		}
		if(!used)break;
		r=virtio_console_send(port,port->tx_transfer,used,nonblock);
		if(r)return start?(ssize_t)start:-r;
	}
	return (ssize_t)done;
}

static int virtio_console_drain(device*dev){
	virtio_console_port*port=dev?dev->data:NULL;
	if(unlikely(!port||!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE)))return ENODEV;
	return 0;
}

static int virtio_console_backend_probe(device*dev){
	virtio_console_port*port=dev?dev->data:NULL;
	if(unlikely(!port||!port->controller||!port->input_queue||!port->output_queue||
		!__atomic_load_n(&port->active,__ATOMIC_ACQUIRE)))return EINVAL;
	return 0;
}

static int virtio_console_backend_remove(device*dev){
	virtio_console_port*port=dev?dev->data:NULL;
	if(!port)return EINVAL;
	__atomic_store_n(&port->active,false,__ATOMIC_RELEASE);
	complete_all(&port->tx_complete);
	wait_queue_wake_all(&port->rx_wait);
	return 0;
}

static serial_driver virtio_console_backend_driver={
	.driver={
		.id="virtio-console-port",
		.name="VirtIO console port",
		.type=DRIVER_SERIAL,
		.data_size=sizeof(virtio_console_port),
		.probe=virtio_console_backend_probe,
		.remove=virtio_console_backend_remove,
	},
	.tty={
		.name_prefix="hvc",
		.major=VIRTIO_CONSOLE_TTY_MAJOR,
		.count=1,
	},
	.getc=virtio_console_getc,
	.write=virtio_console_write,
	.rx_event_wait=virtio_console_rx_wait,
	.rx_event_cancel=virtio_console_rx_cancel,
	.tx_drain=virtio_console_drain,
};

static int virtio_console_register_dynamic_tty(virtio_console_port*port){
	char name[32];
	int r;
	if(!tty_is_initialized())return 0;
	for(unsigned index=0;index<VIRTIO_CONSOLE_TTY_COUNT;index++){
		snprintf(name,sizeof(name),"hvc%u",index);
		r=tty_register_port(name,VIRTIO_CONSOLE_TTY_MAJOR,index,port->backend);
		if(r==EEXIST)continue;
		if(r)return r;
		port->tty_index=index;
		port->tty_registered=true;
		return 0;
	}
	return ENOSPC;
}

static void virtio_console_free_backend(device*backend){
	if(!backend)return;
	device_mem_free_all(backend);
	free(backend->data);
	free(backend);
}

int virtio_console_port_add(virtio_console_controller*controller,unsigned id){
	virtio_console_port*port;
	device*backend;
	int cleanup,r;
	if(unlikely(!controller||id>=controller->max_ports||!controller->input_queues[id]||!controller->output_queues[id]))return EINVAL;
	if((port=controller->ports[id])){
		if(__atomic_load_n(&port->active,__ATOMIC_ACQUIRE))return 0;
		port->rx_head=port->rx_tail=0;
		__atomic_store_n(&port->host_open,false,__ATOMIC_RELEASE);
		__atomic_store_n(&port->active,true,__ATOMIC_RELEASE);
		r=virtio_console_post_input(port);
		if(r){
			__atomic_store_n(&port->active,false,__ATOMIC_RELEASE);
			complete_all(&port->tx_complete);
			wait_queue_wake_all(&port->rx_wait);
		}
		return r;
	}
	if(unlikely(!(backend=device_create_by_driver(&virtio_console_backend_driver.driver))))return errno?:ENOMEM;
	port=backend->data;
	port->controller=controller;
	port->backend=backend;
	port->input_queue=controller->input_queues[id];
	port->output_queue=controller->output_queues[id];
	port->id=id;
	port->host_open=!controller->multiport;
	port->console=!controller->multiport;
	port->active=true;
	completion_init(&port->tx_complete,"virtio-console-tx");
	spinlock_init(&port->rx_lock);
	port->rx_wait=(wait_queue)wait_queue_initiator("virtio-console-rx");
	backend->features.console=port->console;
	snprintf(backend->id,sizeof(backend->id),"virtio-console-%u-port-%u",controller->instance,id);
	if((r=device_register(drv_system,backend))!=0)goto fail;
	if((r=driver_call_probe(backend))!=0)goto unregister;
	controller->ports[id]=port;
	if((r=virtio_console_post_input(port))!=0){
		controller->ports[id]=NULL;
		goto unregister;
	}
	if((r=virtio_console_register_dynamic_tty(port))!=0)
		dev_warn(backend,"failed to register dynamic tty: %s",strerror(r));
	return 0;
unregister:
	if((cleanup=device_unregister(backend))!=0){
		dev_warn(backend,"failed to release rejected VirtIO console port: %s",strerror(cleanup));
		return r;
	}
fail:
	virtio_console_free_backend(backend);
	return r;
}

void virtio_console_port_remove(virtio_console_controller*controller,unsigned id){
	virtio_console_port*port;
	if(!controller||id>=controller->max_ports||(port=controller->ports[id])==NULL)return;
	spinlock_lock(&port->rx_lock);
	__atomic_store_n(&port->active,false,__ATOMIC_RELEASE);
	__atomic_store_n(&port->host_open,false,__ATOMIC_RELEASE);
	wait_queue_wake_all(&port->rx_wait);
	spinlock_unlock(&port->rx_lock);
	complete_all(&port->tx_complete);
}

void virtio_console_port_disconnect_all(virtio_console_controller*controller){
	if(!controller)return;
	for(unsigned id=0;id<controller->max_ports;id++){
		virtio_console_port*port=controller->ports[id];
		int r;
		if(!port)continue;
		virtio_console_port_remove(controller,id);
		if(port->backend&&(r=device_unregister(port->backend))!=0)
			dev_warn(port->backend,"failed to stop VirtIO console port: %s",strerror(r));
		port->controller=NULL;
		port->input_queue=NULL;
		port->output_queue=NULL;
		controller->ports[id]=NULL;
	}
}

REGISTER_DRIVER(virtio_console_backend_driver);
