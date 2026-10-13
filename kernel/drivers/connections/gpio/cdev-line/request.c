/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"gpio-line-private.h"

static int gpio_line_set_pos(file*fo,off_t pos){
	(void)fo;
	(void)pos;
	RET(ESPIPE);
}

static int gpio_line_get_pos(file*fo,off_t*pos){
	(void)fo;
	(void)pos;
	RET(ESPIPE);
}

static uint32_t gpio_line_poll(file*fo,poll_table*table){
	struct gpio_request*request=fo?fo->private:NULL;
	uint32_t mask=0;
	if(unlikely(!request))return POLLNVAL;
	if(request->kind==GPIO_REQUEST_V1_HANDLE)return POLLERR;
	poll_wait_key(fo,&request->wait,table,POLLIN|POLLRDNORM|POLLERR|POLLHUP);
	spinlock_lock(&request->event_lock);
	if(request->event_used)mask|=POLLIN|POLLRDNORM;
	if(request->stopping)mask|=POLLHUP;
	spinlock_unlock(&request->event_lock);
	return mask;
}

static const file_operations gpio_line_fops={
	.close=gpio_line_close,
	.read=gpio_line_read,
	.read_user=gpio_line_read_user,
	.ioctl=gpio_line_ioctl,
	.poll=gpio_line_poll,
	.set_pos=gpio_line_set_pos,
	.get_pos=gpio_line_get_pos,
};

static int gpio_request_install(struct gpio_request*request){
	file*fo;
	int fd;
	if(unlikely(!(fo=file_new())))return -ENOMEM;
	strlcpy(fo->name,"gpio-line",sizeof(fo->name));
	fo->type=FILE_CHAR;
	fo->mode=S_IRUSR;
	fo->flags=FILE_READ;
	fo->ops=&gpio_line_fops;
	fo->private=request;
	if((fd=fd_install(fo,0,FD_CLOEXEC))<0){
		fo->private=NULL;
		file_unref(fo);
	}
	return fd;
}

static int gpio_request_build(
	gpio_chip*chip,const uint32_t*offsets,unsigned count,
	const char*consumer,const struct gpio_v2_line_config*config,
	enum gpio_request_kind kind,uint32_t event_buffer_size,struct gpio_request**out
){
	struct gpio_request*request;
	struct gpio_line_snapshot snapshot;
	uint64_t flags[GPIO_V2_LINES_MAX],values,debounced;
	uint32_t debounce[GPIO_V2_LINES_MAX];
	task*worker;
	unsigned i;
	int r;
	if(!count||count>GPIO_V2_LINES_MAX)return EINVAL;
	if((r=gpio_expand_config(config,count,flags,&values,debounce,&debounced))!=0)return r;
	for(i=0;i<count;i++)if(offsets[i]>=chip->ngpio)return EINVAL;
	if(unlikely(!(request=zalloc(sizeof(*request)))))return ENOMEM;
	mutex_init(&request->io_lock,"gpio-request");
	request->event_lock=(spinlock)spinlock_initiator;
	request->wait=(wait_queue)wait_queue_initiator("gpio-event");
	request->chip=chip;
	request->kind=kind;
	if(kind!=GPIO_REQUEST_V1_HANDLE){
		request->event_capacity=kind==GPIO_REQUEST_V1_EVENT?16:event_buffer_size;
		if(!request->event_capacity)request->event_capacity=count*16;
		if(request->event_capacity>GPIO_EVENT_BUFFER_MAX)
			request->event_capacity=GPIO_EVENT_BUFFER_MAX;
		request->events=zalloc(request->event_capacity*sizeof(request->events[0]));
		if(unlikely(!request->events)){
			r=ENOMEM;
			goto fail;
		}
	}
	for(i=0;i<count;i++){
		request->lines[i].desc=gpio_to_desc(chip,offsets[i],gpio_flags_to_internal(flags[i]));
		if(!request->lines[i].desc){
			r=errno?:ENOMEM;
			goto fail;
		}
		request->count=i+1;
		if((r=gpiod_request_nonotify(request->lines[i].desc,consumer))!=0)goto fail;
		if((r=gpiod_set_config_nonotify(request->lines[i].desc,gpio_flags_to_internal(flags[i])))!=0)goto fail;
		if(flags[i]&GPIO_V2_LINE_FLAG_INPUT)
			r=gpiod_direction_input_nonotify(request->lines[i].desc);
		else if(flags[i]&GPIO_V2_LINE_FLAG_OUTPUT)
			r=gpiod_direction_output_nonotify(request->lines[i].desc,!!(values&(1ULL<<i)));
		if(r)goto fail;
		request->lines[i].flags=flags[i];
		request->lines[i].debounce_us=debounce[i];
		if((r=gpio_line_set_cdev_config(chip,offsets[i],flags[i],debounce[i]))!=0)
			goto fail;
		if((r=gpio_line_snapshot(chip,offsets[i],&snapshot))!=0)goto fail;
		request->lines[i].output=snapshot.direction==GPIO_DIRECTION_OUTPUT;
		r=gpiod_get_value(request->lines[i].desc);
		if(r>1)goto fail;
		request->lines[i].last=!!r;
		gpio_cdev_notify(chip,offsets[i],GPIO_NOTIFY_REQUESTED);
	}
	if(kind!=GPIO_REQUEST_V1_HANDLE){
		worker=task_create_kernel_ex("gpio-event",gpio_event_worker,request,TASK_PRIORITY_DEFAULT,false);
		if(unlikely(!worker)){
			r=errno?:ENOMEM;
			goto fail;
		}
		if(unlikely((r=task_start(worker))!=0)){
			task_free(worker);
			goto fail;
		}
		request->worker=worker;
	}
	*out=request;
	return 0;
fail:
	gpio_request_release(request);
	return r;
}

int gpio_line_create_v2(gpio_chip*chip,struct gpio_v2_line_request*request){
	struct gpio_request*state;
	char consumer[GPIO_MAX_NAME_SIZE];
	int fd,r;
	if(!gpio_values_all_zero(request->padding,ARRAYLEN(request->padding)))return EINVAL;
	memcpy(consumer,request->consumer,sizeof(consumer));
	consumer[sizeof(consumer)-1]=0;
	r=gpio_request_build(
		chip,request->offsets,request->num_lines,consumer,&request->config,
		GPIO_REQUEST_V2,request->event_buffer_size,&state
	);
	if(r)return r;
	if((fd=gpio_request_install(state))<0){
		gpio_request_release(state);
		return -fd;
	}
	request->fd=fd;
	return 0;
}

uint64_t gpio_v1_flags(uint32_t flags){
	return (flags&GPIOHANDLE_REQUEST_INPUT?GPIO_V2_LINE_FLAG_INPUT:0)|
		(flags&GPIOHANDLE_REQUEST_OUTPUT?GPIO_V2_LINE_FLAG_OUTPUT:0)|
		(flags&GPIOHANDLE_REQUEST_ACTIVE_LOW?GPIO_V2_LINE_FLAG_ACTIVE_LOW:0)|
		(flags&GPIOHANDLE_REQUEST_OPEN_DRAIN?GPIO_V2_LINE_FLAG_OPEN_DRAIN:0)|
		(flags&GPIOHANDLE_REQUEST_OPEN_SOURCE?GPIO_V2_LINE_FLAG_OPEN_SOURCE:0)|
		(flags&GPIOHANDLE_REQUEST_BIAS_PULL_UP?GPIO_V2_LINE_FLAG_BIAS_PULL_UP:0)|
		(flags&GPIOHANDLE_REQUEST_BIAS_PULL_DOWN?GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN:0)|
		(flags&GPIOHANDLE_REQUEST_BIAS_DISABLE?GPIO_V2_LINE_FLAG_BIAS_DISABLED:0);
}

int gpio_line_create_v1(gpio_chip*chip,struct gpiohandle_request*request){
	struct gpio_v2_line_config config;
	struct gpio_request*state;
	char consumer[GPIO_MAX_NAME_SIZE];
	unsigned i;
	int fd,r;
	if(!request->lines||request->lines>GPIOHANDLES_MAX)return EINVAL;
	if(request->flags&~GPIO_V1_VALID_FLAGS)return EINVAL;
	memzero(&config,sizeof(config));
	config.flags=gpio_v1_flags(request->flags);
	config.num_attrs=1;
	config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
	config.attrs[0].mask=request->lines==64?UINT64_MAX:(1ULL<<request->lines)-1;
	for(i=0;i<request->lines;i++)if(request->default_values[i])
		config.attrs[0].attr.values|=1ULL<<i;
	memcpy(consumer,request->consumer_label,sizeof(consumer));
	consumer[sizeof(consumer)-1]=0;
	r=gpio_request_build(
		chip,request->lineoffsets,request->lines,consumer,&config,
		GPIO_REQUEST_V1_HANDLE,0,&state
	);
	if(r)return r;
	if((fd=gpio_request_install(state))<0){
		gpio_request_release(state);
		return -fd;
	}
	request->fd=fd;
	return 0;
}

int gpio_event_create_v1(gpio_chip*chip,struct gpioevent_request*request){
	struct gpio_v2_line_config config;
	struct gpio_request*state;
	char consumer[GPIO_MAX_NAME_SIZE];
	uint32_t offset=request->lineoffset;
	int fd,r;
	if(
		(request->eventflags&~GPIOEVENT_REQUEST_BOTH_EDGES)||
		(request->handleflags&~GPIO_V1_VALID_FLAGS)
	)return EINVAL;
	memzero(&config,sizeof(config));
	config.flags=gpio_v1_flags(request->handleflags)|GPIO_V2_LINE_FLAG_INPUT;
	if(request->eventflags&GPIOEVENT_REQUEST_RISING_EDGE)
		config.flags|=GPIO_V2_LINE_FLAG_EDGE_RISING;
	if(request->eventflags&GPIOEVENT_REQUEST_FALLING_EDGE)
		config.flags|=GPIO_V2_LINE_FLAG_EDGE_FALLING;
	memcpy(consumer,request->consumer_label,sizeof(consumer));
	consumer[sizeof(consumer)-1]=0;
	r=gpio_request_build(chip,&offset,1,consumer,&config,GPIO_REQUEST_V1_EVENT,16,&state);
	if(r)return r;
	if((fd=gpio_request_install(state))<0){
		gpio_request_release(state);
		return -fd;
	}
	request->fd=fd;
	return 0;
}
