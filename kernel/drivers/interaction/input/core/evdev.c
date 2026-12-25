/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "evdev"
#include<defines.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/fs/device-groups.h>
#include<kernel/interaction/input/input.h>
#include<kernel/mm/vma.h>
#include<kernel/task/context.h>
#include<kernel/task/poll.h>
#include<kernel/task/restart.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include<kernel/video/kiosk-guard.h>
#include"evdev-private.h"

static unsigned evdev_next_index;
static spinlock evdev_registry_lock=spinlock_initiator;

#define EVDEV_WRITE_MAX 4096U

static int evdev_open(file*fo,void*data){
	evdev_device*device=data;
	evdev_client*client;
	uintn_t flags;
	if(!fo||!device)return EINVAL;
	if(kiosk_guard_input_check(false))return EPERM;
	if(!(client=zalloc(sizeof(*client))))return ENOMEM;
	client->device=device;
	client->clock_id=CLOCK_MONOTONIC;
	client->clock_available=true;
	spinlock_init(&client->lock);
	mutex_init(&client->operation_lock,"evdev-operation");
	client->wait=wait_queue_initiator("evdev-client");
	flags=spinlock_lock_irqsave(&device->lock);
	if(device->disconnected||!device->input){
		spinlock_unlock_irqrestore(&device->lock,flags);
		free(client);
		return ENODEV;
	}
	device->refs++;
	client->next=device->clients;
	device->clients=client;
	fo->private=client;
	spinlock_unlock_irqrestore(&device->lock,flags);
	return 0;
}

static int evdev_close(file*fo){
	evdev_client*client=fo?fo->private:NULL;
	evdev_device*device;
	evdev_client**at;
	input_dev*input=NULL;
	uintn_t device_flags,client_flags;
	int r;
	if(!client||!(device=client->device))return EINVAL;
	if((r=mutex_lock_uninterruptible(&client->operation_lock))!=0)return r;
	fo->private=NULL;
	device_flags=spinlock_lock_irqsave(&device->lock);
	for(at=&device->clients;*at&&*at!=client;at=&(*at)->next);
	if(*at==client)*at=client->next;
	if(device->grab==client){
		device->grab=NULL;
		if(device->input)input_release_device(device->input,&evdev_handler);
	}
	if(device->input&&input_device_get(device->input)==0)input=device->input;
	client_flags=spinlock_lock_irqsave(&client->lock);
	client->revoked=true;
	client->frame_started=false;
	spinlock_unlock_irqrestore(&client->lock,client_flags);
	spinlock_unlock_irqrestore(&device->lock,device_flags);
	wait_queue_wake(&client->wait);
	if(input){
		input_ff_flush(input,client);
		input_device_put(input);
	}
	for(unsigned type=0;type<EV_CNT;type++)free(client->masks[type]);
	mutex_unlock(&client->operation_lock);
	free(client);
	evdev_device_put(device);
	return 0;
}

static int evdev_read(
	file*fo,void*buffer,size_t length,size_t*done,off_t*pos
){
	evdev_client*client=fo?fo->private:NULL;
	evdev_event events[16];
	size_t limit,count;
	uintn_t flags;
	int r;
	(void)pos;
	if(!client||!done||(!buffer&&length))return EINVAL;
	if(kiosk_guard_input_check(false))return EPERM;
	*done=0;
	if(!length){
		flags=spinlock_lock_irqsave(&client->lock);
		r=client->revoked||client->disconnected?ENODEV:0;
		spinlock_unlock_irqrestore(&client->lock,flags);
		return r;
	}
	if(length<sizeof(evdev_event))return EINVAL;
	limit=MIN(length/sizeof(evdev_event),ARRAYLEN(events));
	for(;;){
		flags=spinlock_lock_irqsave(&client->lock);
		if(client->revoked||client->disconnected){
			spinlock_unlock_irqrestore(&client->lock,flags);
			return ENODEV;
		}
		count=evdev_client_read_locked(client,events,limit);
		if(count){
			spinlock_unlock_irqrestore(&client->lock,flags);
			break;
		}
		if(has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled()){
			spinlock_unlock_irqrestore(&client->lock,flags);
			return EAGAIN;
		}
		r=wait_queue_wait_guarded_irqsave(&client->wait,&client->lock,&flags);
		spinlock_unlock_irqrestore(&client->lock,flags);
		if(r==EINTR)syscall_restart_mark(SYSCALL_RESTART_SYS);
		if(r)return r;
	}
	memcpy(buffer,events,count*sizeof(events[0]));
	*done=count*sizeof(events[0]);
	return 0;
}

static int evdev_write(
	file*fo,const void*buffer,size_t length,size_t*done,off_t*pos
){
	(void)pos;
	evdev_client*client=fo?fo->private:NULL;
	input_dev*input;
	const evdev_event*events=buffer;
	size_t count,i;
	uintn_t flags;
	int r;
	if(!client||!done||(!buffer&&length))return EINVAL;
	if(kiosk_guard_input_check(true))return EPERM;
	*done=0;
	if((r=mutex_lock_uninterruptible(&client->operation_lock))!=0)return r;
	length=MIN(length,(size_t)EVDEV_WRITE_MAX);
	if(length&&length<sizeof(*events)){
		mutex_unlock(&client->operation_lock);
		return EINVAL;
	}
	count=length/sizeof(*events);
	flags=spinlock_lock_irqsave(&client->device->lock);
	if(client->revoked||client->device->disconnected||!(input=client->device->input)){
		spinlock_unlock_irqrestore(&client->device->lock,flags);
		mutex_unlock(&client->operation_lock);
		return ENODEV;
	}
	if((r=input_device_get(input))!=0){
		spinlock_unlock_irqrestore(&client->device->lock,flags);
		mutex_unlock(&client->operation_lock);
		return r;
	}
	if(!evdev_input_mutable(input)){
		input_device_put(input);
		spinlock_unlock_irqrestore(&client->device->lock,flags);
		mutex_unlock(&client->operation_lock);
		return EPERM;
	}
	spinlock_unlock_irqrestore(&client->device->lock,flags);
	for(i=0;i<count;i++){
		r=input_inject_event_owned(input,&evdev_handler,client,
			events[i].type,events[i].code,events[i].value);
		if(r){
			input_device_put(input);
			mutex_unlock(&client->operation_lock);
			return r;
		}
		*done=(i+1U)*sizeof(*events);
	}
	input_device_put(input);
	mutex_unlock(&client->operation_lock);
	return 0;
}

static int evdev_set_pos(file*fo,off_t pos){
	(void)fo;
	(void)pos;
	return ESPIPE;
}

static int evdev_get_pos(file*fo,off_t*pos){
	(void)fo;
	(void)pos;
	return ESPIPE;
}

static int evdev_ioctl_file(file*fo,uint64_t action,uint64_t value,struct mm_struct*mm,intn_t*result){
	return evdev_ioctl(fo,action,value,mm,result);
}

static uint32_t evdev_poll(file*fo,poll_table*table){
	evdev_client*client=fo?fo->private:NULL;
	uint32_t mask=0;
	uintn_t flags;
	if(!client)return POLLNVAL;
	if(kiosk_guard_input_check(false))return POLLERR|POLLHUP;
	poll_wait_key(fo,&client->wait,table,POLLIN|POLLRDNORM|POLLOUT|POLLWRNORM|POLLERR|POLLHUP);
	flags=spinlock_lock_irqsave(&client->lock);
	if(client->revoked||client->disconnected)mask|=POLLHUP|POLLERR;
	else mask|=POLLOUT|POLLWRNORM;
	if(client->ready_count)mask|=POLLIN|POLLRDNORM;
	spinlock_unlock_irqrestore(&client->lock,flags);
	return mask;
}

static const file_operations evdev_ops={
	.open=evdev_open,
	.close=evdev_close,
	.read=evdev_read,
	.write=evdev_write,
	.ioctl=evdev_ioctl_file,
	.poll=evdev_poll,
	.set_pos=evdev_set_pos,
	.get_pos=evdev_get_pos,
};

static int evdev_connect(input_dev*input,void*data){
	evdev_device*device;
	uintn_t flags;
	mode_t mode;
	int r;
	(void)data;
	if(kiosk_guard_input_check(false))return EPERM;
	if(!input||!input->name)return EINVAL;
	if(!(device=zalloc(sizeof(*device))))return ENOMEM;
	spinlock_init(&device->lock);
	device->input=input;
	device->refs=1;
	flags=spinlock_lock_irqsave(&evdev_registry_lock);
	device->index=evdev_next_index++;
	spinlock_unlock_irqrestore(&evdev_registry_lock,flags);
	snprintf(device->name,sizeof(device->name),"input/event%u",device->index);
	mode = input->evdev_mode ? input->evdev_mode : 0660;
	r=devfs_register_owned(
		device->name,FILE_CHAR,makedev(EVDEV_MAJOR,device->index),
		mode, &evdev_ops, device, 0,
		input->evdev_mode ? 0 : DEVICE_GID_INPUT
	);
	if(r){
		free(device);
		return r;
	}
	device->registered=true;
	flags=spinlock_lock_irqsave(&evdev_registry_lock);
	input->evdev_data=device;
	spinlock_unlock_irqrestore(&evdev_registry_lock,flags);
	return 0;
}

static void evdev_disconnect(input_dev*input,void*data){
	evdev_device*device=input?(evdev_device*)input->evdev_data:NULL;
	evdev_client*client;
	uintn_t registry_flags,device_flags,client_flags;
	int r=0;
	(void)data;
	if(!device)return;
	registry_flags=spinlock_lock_irqsave(&evdev_registry_lock);
	if(input&&input->evdev_data==device)input->evdev_data=NULL;
	spinlock_unlock_irqrestore(&evdev_registry_lock,registry_flags);
	device_flags=spinlock_lock_irqsave(&device->lock);
	if(device->grab){
		device->grab=NULL;
		(void)input_release_device(input,&evdev_handler);
	}
	device->registered=false;
	device->disconnected=true;
	device->input=NULL;
	for(client=device->clients;client;client=client->next){
		client_flags=spinlock_lock_irqsave(&client->lock);
		client->disconnected=true;
		spinlock_unlock_irqrestore(&client->lock,client_flags);
		wait_queue_wake(&client->wait);
	}
	spinlock_unlock_irqrestore(&device->lock,device_flags);
	do{
		r=devfs_unregister(device->name,FILE_CHAR,makedev(EVDEV_MAJOR,device->index));
		if(r==EBUSY)task_yield();
	}while(r==EBUSY);
	if(!r||r==ENODEV)evdev_device_put(device);
	else log_warn("failed to remove /dev/%s: %s",device->name,strerror(r));
}

static bool evdev_match(input_dev*input,void*data){
	(void)data;
	/* An injector's touch device is its owner's, over ipcbus; it has no node. */
	return !input->virtual_touch;
}

static void evdev_event_callback(input_dev*input,unsigned type,unsigned code,int value,void*data){
	evdev_device*device;
	evdev_client*client;
	evdev_event event,monotonic,realtime={0},boottime={0};
	bool need_realtime=false,need_boottime=false;
	uintn_t registry_flags,device_flags,client_flags;
	(void)data;
	if(kiosk_guard_input_check(false))return;
	if(!input)return;
	(void)evdev_event_init_clock(CLOCK_MONOTONIC,&monotonic,type,code,value);
	realtime=monotonic;
	registry_flags=spinlock_lock_irqsave(&evdev_registry_lock);
	device=evdev_device_get((evdev_device*)input->evdev_data);
	spinlock_unlock_irqrestore(&evdev_registry_lock,registry_flags);
	if(!device)return;
	device_flags=spinlock_lock_irqsave(&device->lock);
	if(device->input==input){
		client=device->grab?:device->clients;
		for(;client;client=device->grab?NULL:client->next){
			client_flags=spinlock_lock_irqsave(&client->lock);
			if(client->clock_available){
				need_realtime|=client->clock_id==CLOCK_REALTIME;
				need_boottime|=client->clock_id==CLOCK_BOOTTIME;
			}
			spinlock_unlock_irqrestore(&client->lock,client_flags);
			if(need_realtime&&need_boottime)break;
		}
		if(!need_realtime||evdev_event_init_clock(CLOCK_REALTIME,&realtime,type,code,value)!=0)
			realtime=monotonic;
		if(!need_boottime||evdev_event_init_clock(CLOCK_BOOTTIME,&boottime,type,code,value)!=0)
			boottime=monotonic;
		client=device->grab?:device->clients;
		for(;client;client=device->grab?NULL:client->next){
			bool wake;
			client_flags=spinlock_lock_irqsave(&client->lock);
			event=evdev_client_clock_event_locked(client,&monotonic,&realtime,&boottime);
			wake=evdev_client_queue_locked(client,&event);
			spinlock_unlock_irqrestore(&client->lock,client_flags);
			if(wake)wait_queue_wake(&client->wait);
		}
	}
	spinlock_unlock_irqrestore(&device->lock,device_flags);
	evdev_device_put(device);
}

static void evdev_event_data_callback(input_dev*input,
	const input_event_data*event,void*data){
	if(event->synthetic)return;
	evdev_event_callback(input,event->type,event->code,event->value,data);
}

input_handler evdev_handler={
	.match=evdev_match,
	.connect=evdev_connect,
	.disconnect=evdev_disconnect,
	.event_data=evdev_event_data_callback,
};

int evdev_client_set_grab(evdev_client*client,bool grab){
	evdev_device*device;
	input_dev*input;
	uintn_t flags;
	int r;
	if(!client||!(device=client->device))return EINVAL;
	flags=spinlock_lock_irqsave(&device->lock);
	if(client->revoked||device->disconnected||!(input=device->input)){
		spinlock_unlock_irqrestore(&device->lock,flags);
		return ENODEV;
	}
	if(!evdev_input_mutable(input)){
		spinlock_unlock_irqrestore(&device->lock,flags);
		return EPERM;
	}
	if(grab){
		if(device->grab){
			spinlock_unlock_irqrestore(&device->lock,flags);
			return EBUSY;
		}
		if((r=input_grab_device(input,&evdev_handler))!=0){
			spinlock_unlock_irqrestore(&device->lock,flags);
			return r;
		}
		device->grab=client;
	}else{
		if(device->grab!=client){
			spinlock_unlock_irqrestore(&device->lock,flags);
			return EINVAL;
		}
		device->grab=NULL;
		(void)input_release_device(input,&evdev_handler);
	}
	spinlock_unlock_irqrestore(&device->lock,flags);
	return 0;
}

int evdev_client_revoke(evdev_client*client,uint64_t value){
	input_dev*input=NULL;
	uintn_t device_flags,client_flags;
	bool serialize;
	int r;
	if(!client||value)return EINVAL;
	/* Synthetic queue fixtures have no input device and predate this lock. */
	serialize=client->device&&client->device->input!=NULL;
	if(serialize&&(r=mutex_lock_uninterruptible(&client->operation_lock))!=0)return r;
	device_flags=spinlock_lock_irqsave(&client->device->lock);
	if(client->revoked||client->device->disconnected){
		spinlock_unlock_irqrestore(&client->device->lock,device_flags);
		if(serialize)mutex_unlock(&client->operation_lock);
		return ENODEV;
	}
	if(client->device->grab==client){
		client->device->grab=NULL;
		if(client->device->input)(void)input_release_device(client->device->input,&evdev_handler);
	}
	if(client->device->input&&input_device_get(client->device->input)==0)
		input=client->device->input;
	client_flags=spinlock_lock_irqsave(&client->lock);
	client->revoked=true;
	client->frame_started=false;
	spinlock_unlock_irqrestore(&client->lock,client_flags);
	spinlock_unlock_irqrestore(&client->device->lock,device_flags);
	wait_queue_wake(&client->wait);
	if(input){
		input_ff_flush(input,client);
		input_device_put(input);
	}
	if(serialize)mutex_unlock(&client->operation_lock);
	return 0;
}

int evdev_init(void){
	if(evdev_handler.registered)return 0;
	return input_register_handler(&evdev_handler);
}

static void evdev_constructor(void){
	int r=evdev_init();
	if(r&&r!=EEXIST)log_warn("failed to register evdev: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(evdev_constructor);
