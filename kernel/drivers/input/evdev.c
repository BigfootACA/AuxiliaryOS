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
#include<kernel/vma.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<platform.h>

#define EVDEV_MAJOR 13

typedef struct evdev_handle{
	input_dev*input;
	unsigned index;
	char name[32];
	bool registered;
}evdev_handle;

static unsigned evdev_next_index;

static int evdev_open(file*fo,void*data){
	if(unlikely(!fo||!data))RET(EINVAL);
	fo->private=data;
	return 0;
}

static int evdev_close(file*fo){
	if(!fo)return EINVAL;
	fo->private=NULL;
	return 0;
}

static int evdev_read(file*fo,void*buf,size_t len,size_t*done){
	evdev_handle*h=fo?fo->private:NULL;
	input_event_data input_events[16];
	evdev_event*events=buf;
	size_t count,limit,i;
	int r;
	if(unlikely(!h||!h->input||!done||(!buf&&len)))RET(EINVAL);
	*done=0;
	if(len<sizeof(evdev_event))RET(EINVAL);
	limit=MIN(len/sizeof(evdev_event),ARRAYLEN(input_events));
	for(;;){
		count=input_fetch_events(h->input,input_events,limit);
		if(count)break;
		if(has_bit(fo->flags,FILE_NONBLOCK)||!sched_is_enabled())RET(EAGAIN);
		if((r=task_msleep_interruptible(10))!=0)return r;
	}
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
	unsigned length;
	int version;
	evdev_id id;
	if(result)*result=0;
	if(unlikely(!h||!h->input))RET(EBADF);
	if(action==EVIOCGVERSION){
		version=EV_VERSION;
		if(!mm||!value||mm_copy_to_user(mm,(uintn_t)value,&version,sizeof(version)))RET(EFAULT);
		return 0;
	}
	if(action==EVIOCGID){
		id=(evdev_id){.bustype=h->input->id.bustype,.vendor=h->input->id.vendor,
			.product=h->input->id.product,.version=h->input->id.version};
		if(!mm||!value||mm_copy_to_user(mm,(uintn_t)value,&id,sizeof(id)))RET(EFAULT);
		return 0;
	}
	if((action&0xffffUL)==(EVIOCGNAME(0)&0xffffUL)){
		char*name;
		length=(unsigned)((action>>16)&0xffffU);
		if(!length||!mm||!value)RET(EINVAL);
		if(length>FILE_NAME_MAX)length=FILE_NAME_MAX;
		name=zalloc(length);
		if(!name)RET(ENOMEM);
		strlcpy(name,h->input->name? h->input->name:"",length);
		if(mm_copy_to_user(mm,(uintn_t)value,name,length)!=0){free(name);RET(EFAULT);}
		free(name);
		return 0;
	}
	if(action==EVIOCGRAB)return ENOTSUP;
	RET(ENOTTY);
}

static const file_operations evdev_ops={
	.open=evdev_open,
	.close=evdev_close,
	.read=evdev_read,
	.ioctl=evdev_ioctl,
	.set_pos=evdev_set_pos,
	.get_pos=evdev_get_pos,
};

static int evdev_connect(input_dev*input,void*data){
	evdev_handle*h;
	int r;
	(void)data;
	if(unlikely(!input||!input->name))RET(EINVAL);
	if(unlikely(!(h=zalloc(sizeof(*h)))))RET(ENOMEM);
	h->input=input;
	h->index=evdev_next_index++;
	snprintf(h->name,sizeof(h->name),"input/event%u",h->index);
	r=devfs_register(h->name,FILE_CHAR,makedev(EVDEV_MAJOR,h->index),
		S_IRUSR|S_IRGRP|S_IROTH,&evdev_ops,h);
	if(r){free(h);return r;}
	h->registered=true;
	input->evdev_data=h;
	return 0;
}

static void evdev_disconnect(input_dev*input,void*data){
	evdev_handle*h=input?(evdev_handle*)input->evdev_data:NULL;
	(void)data;
	if(!h)return;
	if(h->registered)devfs_unregister(h->name,FILE_CHAR,
		makedev(EVDEV_MAJOR,h->index));
	if(input)input->evdev_data=NULL;
	free(h);
}

static bool evdev_match(input_dev*input,void*data){
	(void)input,(void)data;
	return true;
}

static void evdev_event_callback(input_dev*input,unsigned type,unsigned code,int value,void*data){
	(void)input,(void)type,(void)code,(void)value,(void)data;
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
