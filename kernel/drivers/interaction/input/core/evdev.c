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
#include<kernel/interaction/input/input.h>
#include<kernel/mm/vma.h>
#include<kernel/task/context.h>
#include<kernel/task/poll.h>
#include<kernel/task/task.h>
#include<kernel/time/timer.h>
#include"evdev-private.h"

static unsigned evdev_next_index;
static spinlock evdev_registry_lock=spinlock_initiator;
static input_handler evdev_handler;

static int evdev_open(file*fo,void*data){
	evdev_device*device=data;
	evdev_client*client;
	if(!fo||!device)return EINVAL;
	if(!(client=zalloc(sizeof(*client))))return ENOMEM;
	client->device=device;
	client->clock_id=CLOCK_MONOTONIC;
	client->clock_available=true;
	spinlock_init(&client->lock);
	client->wait=wait_queue_initiator("evdev-client");
	spinlock_lock(&device->lock);
	if(device->disconnected||!device->input){
		spinlock_unlock(&device->lock);
		free(client);
		return ENODEV;
	}
	device->refs++;
	client->next=device->clients;
	device->clients=client;
	fo->private=client;
	spinlock_unlock(&device->lock);
	return 0;
}

static int evdev_close(file*fo){
	evdev_client*client=fo?fo->private:NULL;
	evdev_device*device;
	evdev_client**at;
	input_dev*input=NULL;
	if(!client||!(device=client->device))return EINVAL;
	fo->private=NULL;
	spinlock_lock(&device->lock);
	for(at=&device->clients;*at&&*at!=client;at=&(*at)->next);
	if(*at==client)*at=client->next;
	if(device->grab==client){
		device->grab=NULL;
		if(device->input)input_release_device(device->input,&evdev_handler);
	}
	if(device->input&&input_device_get(device->input)==0)input=device->input;
	spinlock_lock(&client->lock);
	client->revoked=true;
	wait_queue_wake(&client->wait);
	spinlock_unlock(&client->lock);
	spinlock_unlock(&device->lock);
	if(input){
		input_ff_flush(input,client);
		input_device_put(input);
	}
	for(unsigned type=0;type<EV_CNT;type++)free(client->masks[type]);
	free(client);
	evdev_device_put(device);
	return 0;
}

static int evdev_read(file*fo,void*buffer,size_t length,size_t*done){
	evdev_client*client=fo?fo->private:NULL;
	evdev_event events[16];
	size_t limit,count;
	int r;
	if(!client||!done||(!buffer&&length))return EINVAL;
	*done=0;
	if(!length){
		spinlock_lock(&client->lock);
		r=client->revoked||client->disconnected?ENODEV:0;
		spinlock_unlock(&client->lock);
		return r;
	}
	if(length<sizeof(evdev_event))return EINVAL;
	limit=MIN(length/sizeof(evdev_event),ARRAYLEN(events));
	for(;;){
		spinlock_lock(&client->lock);
		if(client->revoked||client->disconnected){
			spinlock_unlock(&client->lock);
			return ENODEV;
		}
		count=evdev_client_read_locked(client,events,limit);
		if(count){
			spinlock_unlock(&client->lock);
			break;
		}
		if(has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled()){
			spinlock_unlock(&client->lock);
			return EAGAIN;
		}
		r=wait_queue_wait_guarded(&client->wait,&client->lock);
		spinlock_unlock(&client->lock);
		if(r)return r;
	}
	memcpy(buffer,events,count*sizeof(events[0]));
	*done=count*sizeof(events[0]);
	return 0;
}

static int evdev_write(file*fo,const void*buffer,size_t length,size_t*done){
	evdev_client*client=fo?fo->private:NULL;
	input_dev*input;
	const evdev_event*events=buffer;
	size_t count,i;
	int r=0;
	if(!client||!done||(!buffer&&length)||length%sizeof(*events))return EINVAL;
	*done=0,count=length/sizeof(*events);
	spinlock_lock(&client->device->lock);
	if(client->revoked||client->device->disconnected||!(input=client->device->input)){
		spinlock_unlock(&client->device->lock);
		return ENODEV;
	}
	if((r=input_device_get(input))!=0){
		spinlock_unlock(&client->device->lock);
		return r;
	}
	spinlock_unlock(&client->device->lock);
	for(i=0;i<count;i++){
		if(events[i].type==EV_SYN&&events[i].code==SYN_REPORT){
			input_sync(input);
			r=0;
		}else r=input_output_event(input,events[i].type,events[i].code,events[i].value);
		if(r)break;
		*done=(i+1U)*sizeof(*events);
	}
	input_device_put(input);
	return *done?0:r;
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
	if(!client)return POLLNVAL;
	poll_wait_key(fo,&client->wait,table,POLLIN|POLLRDNORM|POLLOUT|POLLWRNORM|POLLERR|POLLHUP);
	spinlock_lock(&client->lock);
	if(client->revoked||client->disconnected)mask|=POLLHUP|POLLERR;
	else mask|=POLLOUT|POLLWRNORM;
	if(client->ready_count)mask|=POLLIN|POLLRDNORM;
	spinlock_unlock(&client->lock);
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
	int r;
	(void)data;
	if(!input||!input->name)return EINVAL;
	if(!(device=zalloc(sizeof(*device))))return ENOMEM;
	spinlock_init(&device->lock);
	device->input=input;
	device->refs=1;
	spinlock_lock(&evdev_registry_lock);
	device->index=evdev_next_index++;
	spinlock_unlock(&evdev_registry_lock);
	snprintf(device->name,sizeof(device->name),"input/event%u",device->index);
	r=devfs_register(
		device->name,FILE_CHAR,makedev(EVDEV_MAJOR,device->index),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP|S_IROTH,&evdev_ops,device
	);
	if(r){
		free(device);
		return r;
	}
	device->registered=true;
	spinlock_lock(&evdev_registry_lock);
	input->evdev_data=device;
	spinlock_unlock(&evdev_registry_lock);
	return 0;
}

static void evdev_disconnect(input_dev*input,void*data){
	evdev_device*device=input?(evdev_device*)input->evdev_data:NULL;
	evdev_client*client;
	int r=0;
	(void)data;
	if(!device)return;
	spinlock_lock(&evdev_registry_lock);
	if(input&&input->evdev_data==device)input->evdev_data=NULL;
	spinlock_unlock(&evdev_registry_lock);
	spinlock_lock(&device->lock);
	if(device->grab){
		device->grab=NULL;
		(void)input_release_device(input,&evdev_handler);
	}
	device->registered=false;
	device->disconnected=true;
	device->input=NULL;
	for(client=device->clients;client;client=client->next){
		spinlock_lock(&client->lock);
		client->disconnected=true;
		wait_queue_wake(&client->wait);
		spinlock_unlock(&client->lock);
	}
	spinlock_unlock(&device->lock);
	do{
		r=devfs_unregister(device->name,FILE_CHAR,makedev(EVDEV_MAJOR,device->index));
		if(r==EBUSY)task_yield();
	}while(r==EBUSY);
	if(!r||r==ENODEV)evdev_device_put(device);
	else log_warn("failed to remove /dev/%s: %s",device->name,strerror(r));
}

static bool evdev_match(input_dev*input,void*data){
	(void)input;
	(void)data;
	return true;
}

static void evdev_event_callback(input_dev*input,unsigned type,unsigned code,int value,void*data){
	evdev_device*device;
	evdev_client*client;
	evdev_event event,monotonic,realtime={0},boottime={0};
	bool need_realtime=false,need_boottime=false;
	(void)data;
	if(!input)return;
	(void)evdev_event_init_clock(CLOCK_MONOTONIC,&monotonic,type,code,value);
	realtime=monotonic;
	spinlock_lock(&evdev_registry_lock);
	device=evdev_device_get((evdev_device*)input->evdev_data);
	spinlock_unlock(&evdev_registry_lock);
	if(!device)return;
	spinlock_lock(&device->lock);
	if(device->input==input){
		client=device->grab?:device->clients;
		for(;client;client=device->grab?NULL:client->next){
			spinlock_lock(&client->lock);
			if(client->clock_available){
				need_realtime|=client->clock_id==CLOCK_REALTIME;
				need_boottime|=client->clock_id==CLOCK_BOOTTIME;
			}
			spinlock_unlock(&client->lock);
			if(need_realtime&&need_boottime)break;
		}
		if(!need_realtime||evdev_event_init_clock(CLOCK_REALTIME,&realtime,type,code,value)!=0)
			realtime=monotonic;
		if(!need_boottime||evdev_event_init_clock(CLOCK_BOOTTIME,&boottime,type,code,value)!=0)
			boottime=monotonic;
		client=device->grab?:device->clients;
		for(;client;client=device->grab?NULL:client->next){
			bool wake;
			spinlock_lock(&client->lock);
			event=evdev_client_clock_event_locked(client,&monotonic,&realtime,&boottime);
			wake=evdev_client_queue_locked(client,&event);
			spinlock_unlock(&client->lock);
			if(wake)wait_queue_wake(&client->wait);
		}
	}
	spinlock_unlock(&device->lock);
	evdev_device_put(device);
}

static input_handler evdev_handler={
	.match=evdev_match,
	.connect=evdev_connect,
	.disconnect=evdev_disconnect,
	.event=evdev_event_callback,
};

int evdev_client_set_grab(evdev_client*client,bool grab){
	evdev_device*device;
	input_dev*input;
	int r;
	if(!client||!(device=client->device))return EINVAL;
	spinlock_lock(&device->lock);
	if(client->revoked||device->disconnected||!(input=device->input)){
		spinlock_unlock(&device->lock);
		return ENODEV;
	}
	if(grab){
		if(device->grab){
			spinlock_unlock(&device->lock);
			return EBUSY;
		}
		if((r=input_grab_device(input,&evdev_handler))!=0){
			spinlock_unlock(&device->lock);
			return r;
		}
		device->grab=client;
	}else{
		if(device->grab!=client){
			spinlock_unlock(&device->lock);
			return EINVAL;
		}
		device->grab=NULL;
		(void)input_release_device(input,&evdev_handler);
	}
	spinlock_unlock(&device->lock);
	return 0;
}

int evdev_client_revoke(evdev_client*client,uint64_t value){
	input_dev*input=NULL;
	if(!client||value)return EINVAL;
	spinlock_lock(&client->device->lock);
	if(client->revoked||client->device->disconnected){
		spinlock_unlock(&client->device->lock);
		return ENODEV;
	}
	if(client->device->grab==client){
		client->device->grab=NULL;
		if(client->device->input)(void)input_release_device(client->device->input,&evdev_handler);
	}
	if(client->device->input&&input_device_get(client->device->input)==0)
		input=client->device->input;
	spinlock_lock(&client->lock);
	client->revoked=true;
	wait_queue_wake(&client->wait);
	spinlock_unlock(&client->lock);
	spinlock_unlock(&client->device->lock);
	if(input){
		input_ff_flush(input,client);
		input_device_put(input);
	}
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
