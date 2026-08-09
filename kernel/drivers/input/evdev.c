/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "evdev"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<sys/stat.h>
#include<kernel/input.h>
#include<kernel/log.h>
#include<kernel/evdev.h>
#include<kernel/filesystem.h>
#include<kernel/devtmpfs.h>
#include<kernel/context.h>
#include<kernel/task.h>
#include<kernel/poll.h>
#include<kernel/vma.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<platform.h>

#define EVDEV_MAJOR 13

typedef struct evdev_handle{
	spinlock lock;
	wait_queue wait;
	input_dev*input;
	unsigned index;
	unsigned refs;
	char name[32];
	bool registered;
	bool disconnected;
}evdev_handle;

static unsigned evdev_next_index;
static spinlock evdev_lock=spinlock_initiator;

static evdev_handle*evdev_get(evdev_handle*h){
	bool valid;
	if(!h)return NULL;
	spinlock_lock(&h->lock);
	valid=h->refs!=0;
	if(valid)h->refs++;
	spinlock_unlock(&h->lock);
	return valid?h:NULL;
}

static void evdev_put(evdev_handle*h){
	bool release=false;
	if(!h)return;
	spinlock_lock(&h->lock);
	if(unlikely(!h->refs)){
		spinlock_unlock(&h->lock);
		return;
	}
	release=--h->refs==0;
	spinlock_unlock(&h->lock);
	if(release)free(h);
}

static int evdev_open(file*fo,void*data){
	evdev_handle*h=data;
	if(unlikely(!fo||!h))RET(EINVAL);
	spinlock_lock(&h->lock);
	if(h->disconnected){spinlock_unlock(&h->lock);RET(ENODEV);}
	h->refs++;
	fo->private=h;
	spinlock_unlock(&h->lock);
	return 0;
}

static int evdev_close(file*fo){
	evdev_handle*h;
	if(!fo)return EINVAL;
	h=fo->private;
	fo->private=NULL;
	evdev_put(h);
	return 0;
}

static int evdev_read(file*fo,void*buf,size_t len,size_t*done){
	evdev_handle*h=fo?fo->private:NULL;
	input_event_data input_events[16];
	evdev_event*events=buf;
	size_t count,limit,i;
	int r;
	if(unlikely(!h||!done||(!buf&&len)))RET(EINVAL);
	*done=0;
	if(len<sizeof(evdev_event))RET(EINVAL);
	limit=MIN(len/sizeof(evdev_event),ARRAYLEN(input_events));
	spinlock_lock(&h->lock);
	for(;;){
		input_dev*input=h->input;
		if(!input){spinlock_unlock(&h->lock);RET(ENODEV);}
		spinlock_lock(&input->event_lock);
		if(input->event_count)break;
		spinlock_unlock(&input->event_lock);
		if(has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled()){
			spinlock_unlock(&h->lock);
			RET(EAGAIN);
		}
		if((r=wait_queue_wait_guarded(
			&h->wait,&h->lock
		))!=0){spinlock_unlock(&h->lock);return r;}
	}
	count=0;
	while(count<limit&&h->input->event_count){
		input_events[count++]=h->input->events[h->input->event_head];
		h->input->event_head=(h->input->event_head+1U)%INPUT_EVENT_QUEUE_LEN;
		h->input->event_count--;
	}
	spinlock_unlock(&h->input->event_lock);
	spinlock_unlock(&h->lock);
	for(i=0;i<count;i++){
		events[i].tv_sec=(int64_t)(input_events[i].timestamp_ms/1000);
		events[i].tv_usec=(int64_t)((input_events[i].timestamp_ms%1000)*1000);
		events[i].type=input_events[i].type;
		events[i].code=input_events[i].code;
		events[i].value=input_events[i].value;
	}
	*done=count*sizeof(*events);
	return 0;
}

static int evdev_set_pos(file*fo,off_t pos){
	(void)fo,(void)pos;
	RET(ESPIPE);
}

static int evdev_get_pos(file*fo,off_t*pos){
	(void)fo,(void)pos;
	RET(ESPIPE);
}

static int evdev_ioctl(file*fo,uint64_t action,uint64_t value,
	struct mm_struct*mm,intn_t*result){
	evdev_handle*h=fo?fo->private:NULL;
	input_dev*input;
	char name[FILE_NAME_MAX]={0};
	unsigned length;
	int version;
	evdev_id id;
	if(result)*result=0;
	if(unlikely(!h))RET(EBADF);
	spinlock_lock(&h->lock);
	if(unlikely(!(input=h->input))){spinlock_unlock(&h->lock);RET(ENODEV);}
	if(action==EVIOCGVERSION){
		version=EV_VERSION;
		spinlock_unlock(&h->lock);
		if(!mm||!value||mm_copy_to_user(mm,(uintn_t)value,&version,sizeof(version)))RET(EFAULT);
		return 0;
	}
	if(action==EVIOCGID){
		id=(evdev_id){.bustype=input->id.bustype,.vendor=input->id.vendor,
			.product=input->id.product,.version=input->id.version};
		spinlock_unlock(&h->lock);
		if(!mm||!value||mm_copy_to_user(mm,(uintn_t)value,&id,sizeof(id)))RET(EFAULT);
		return 0;
	}
	if((action&0xffffUL)==(EVIOCGNAME(0)&0xffffUL)){
		length=(unsigned)((action>>16)&0xffffU);
		if(!length||!mm||!value){spinlock_unlock(&h->lock);RET(EINVAL);}
		if(length>FILE_NAME_MAX)length=FILE_NAME_MAX;
		strlcpy(name,input->name?input->name:"",sizeof(name));
		spinlock_unlock(&h->lock);
		if(mm_copy_to_user(mm,(uintn_t)value,name,length)!=0)RET(EFAULT);
		return 0;
	}
	spinlock_unlock(&h->lock);
	if(action==EVIOCGRAB)return ENOTSUP;
	RET(ENOTTY);
}

static uint32_t evdev_poll(file*fo,poll_table*table){
	evdev_handle*h=fo?fo->private:NULL;
	uint32_t mask=0;
	if(unlikely(!h))return POLLNVAL;
	poll_wait(fo,&h->wait,table);
	spinlock_lock(&h->lock);
	if(!h->input)mask=POLLHUP;
	else{
		spinlock_lock(&h->input->event_lock);
		if(h->input->event_count)mask|=POLLIN|POLLRDNORM;
		spinlock_unlock(&h->input->event_lock);
	}
	spinlock_unlock(&h->lock);
	return mask;
}

static const file_operations evdev_ops={
	.open=evdev_open,
	.close=evdev_close,
	.read=evdev_read,
	.ioctl=evdev_ioctl,
	.poll=evdev_poll,
	.set_pos=evdev_set_pos,
	.get_pos=evdev_get_pos,
};

static int evdev_connect(input_dev*input,void*data){
	evdev_handle*h;
	int r;
	(void)data;
	if(unlikely(!input||!input->name))RET(EINVAL);
	if(unlikely(!(h=zalloc(sizeof(*h)))))RET(ENOMEM);
	spinlock_init(&h->lock);
	h->wait=wait_queue_initiator("evdev");
	h->refs=1;
	h->input=input;
	h->index=evdev_next_index++;
	snprintf(h->name,sizeof(h->name),"input/event%u",h->index);
	r=devfs_register(h->name,FILE_CHAR,makedev(EVDEV_MAJOR,h->index),
		S_IRUSR|S_IRGRP|S_IROTH,&evdev_ops,h);
	if(r){evdev_put(h);return r;}
	h->registered=true;
	spinlock_lock(&evdev_lock);
	input->evdev_data=h;
	spinlock_unlock(&evdev_lock);
	return 0;
}

static void evdev_disconnect(input_dev*input,void*data){
	evdev_handle*h=input?(evdev_handle*)input->evdev_data:NULL;
	(void)data;
	if(!h)return;
	if(h->registered)devfs_unregister(h->name,FILE_CHAR,
		makedev(EVDEV_MAJOR,h->index));
	spinlock_lock(&evdev_lock);
	if(input&&input->evdev_data==h)input->evdev_data=NULL;
	spinlock_unlock(&evdev_lock);
	spinlock_lock(&h->lock);
	h->registered=false;
	h->disconnected=true;
	h->input=NULL;
	wait_queue_wake(&h->wait);
	spinlock_unlock(&h->lock);
	evdev_put(h);
}

static bool evdev_match(input_dev*input,void*data){
	(void)input,(void)data;
	return true;
}

static void evdev_event_callback(input_dev*input,unsigned type,unsigned code,int value,void*data){
	evdev_handle*h;
	(void)type,(void)code,(void)value,(void)data;
	spinlock_lock(&evdev_lock);
	h=evdev_get(input?input->evdev_data:NULL);
	spinlock_unlock(&evdev_lock);
	if(!h)return;
	spinlock_lock(&h->lock);
	if(h->input==input)wait_queue_wake(&h->wait);
	spinlock_unlock(&h->lock);
	evdev_put(h);
}

static input_handler evdev_handler={
	.match=evdev_match,
	.connect=evdev_connect,
	.disconnect=evdev_disconnect,
	.event=evdev_event_callback,
};

int evdev_init(void){
	if(evdev_handler.registered)return 0;
	return input_register_handler(&evdev_handler);
}

static void evdev_constructor(void){
	int r=evdev_init();
	if(r&&r!=EEXIST)log_warn("failed to register evdev: %s",strerror(r));
}

KERNEL_CONSTRUCTOR(evdev_constructor);
