/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"gpio-line-private.h"

static uint64_t gpio_timestamp(bool realtime){
	timespec ts;
	if(realtime){
		if(rtc_read_time(&ts)!=0)memzero(&ts,sizeof(ts));
	}else if(!timer_read_timespec(&ts))memzero(&ts,sizeof(ts));
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

unsigned gpio_flags_to_internal(uint64_t flags){
	unsigned out=0;
	if(flags&GPIO_V2_LINE_FLAG_ACTIVE_LOW)out|=GPIO_ACTIVE_LOW;
	if(flags&GPIO_V2_LINE_FLAG_OPEN_DRAIN)out|=GPIO_OPEN_DRAIN;
	else if(flags&GPIO_V2_LINE_FLAG_OPEN_SOURCE)out|=GPIO_OPEN_SOURCE;
	if(flags&GPIO_V2_LINE_FLAG_BIAS_PULL_UP)out|=GPIO_PULL_UP;
	if(flags&GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN)out|=GPIO_PULL_DOWN;
	if(flags&GPIO_V2_LINE_FLAG_BIAS_DISABLED)out|=GPIO_BIAS_DISABLED;
	return out;
}

static int gpio_validate_flags(uint64_t flags){
	uint64_t bias=flags&(GPIO_V2_LINE_FLAG_BIAS_PULL_UP|
		GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN|GPIO_V2_LINE_FLAG_BIAS_DISABLED);
	if(flags&~GPIO_V2_VALID_FLAGS||flags&GPIO_V2_LINE_FLAG_USED)return EINVAL;
	if(flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE)return ENOTSUP;
	if((flags&GPIO_V2_LINE_FLAG_INPUT)&&(flags&GPIO_V2_LINE_FLAG_OUTPUT))return EINVAL;
	if(
		(flags&(GPIO_V2_LINE_FLAG_EDGE_RISING|GPIO_V2_LINE_FLAG_EDGE_FALLING))&&
		!(flags&GPIO_V2_LINE_FLAG_INPUT)
	)return EINVAL;
	if(
		(flags&(GPIO_V2_LINE_FLAG_OPEN_DRAIN|GPIO_V2_LINE_FLAG_OPEN_SOURCE))&&
		!(flags&GPIO_V2_LINE_FLAG_OUTPUT)
	)return EINVAL;
	if((flags&GPIO_V2_LINE_FLAG_OPEN_DRAIN)&&(flags&GPIO_V2_LINE_FLAG_OPEN_SOURCE))return EINVAL;
	if(bias&&(bias&(bias-1)))return EINVAL;
	if(
		(flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME)&&
		(flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_HTE)
	)return EINVAL;
	if(bias&&!(flags&(GPIO_V2_LINE_FLAG_INPUT|GPIO_V2_LINE_FLAG_OUTPUT)))return EINVAL;
	return 0;
}

bool gpio_values_all_zero(const uint32_t*values,size_t count){
	size_t i;
	for(i=0;i<count;i++)if(values[i])return false;
	return true;
}

static bool bytes_zero(const void*data,size_t size){
	const uint8_t*bytes=data;
	size_t i;
	for(i=0;i<size;i++)if(bytes[i])return false;
	return true;
}

int gpio_expand_config(
	const struct gpio_v2_line_config*cfg,unsigned count,uint64_t*flags,
	uint64_t*values,uint32_t*debounce,uint64_t*debounced
){
	uint64_t valid=count==64?UINT64_MAX:(1ULL<<count)-1;
	uint64_t seen_flags=0,seen_values=0,seen_debounce=0;
	unsigned i,j;
	int r;
	if(
		cfg->num_attrs>GPIO_V2_LINE_NUM_ATTRS_MAX||
		!gpio_values_all_zero(cfg->padding,ARRAYLEN(cfg->padding))
	)return EINVAL;
	if(
		cfg->num_attrs<GPIO_V2_LINE_NUM_ATTRS_MAX&&
		!bytes_zero(
			&cfg->attrs[cfg->num_attrs],
			(GPIO_V2_LINE_NUM_ATTRS_MAX-cfg->num_attrs)*sizeof(cfg->attrs[0])
		)
	)return EINVAL;
	for(i=0;i<count;i++){
		flags[i]=cfg->flags;
		debounce[i]=0;
	}
	*values=0;
	*debounced=0;
	for(i=0;i<cfg->num_attrs;i++){
		const struct gpio_v2_line_config_attribute*a=&cfg->attrs[i];
		uint64_t mask=a->mask&valid;
		if(a->attr.padding)return EINVAL;
		switch(a->attr.id){
			case GPIO_V2_LINE_ATTR_ID_FLAGS:
				mask&=~seen_flags;
				seen_flags|=mask;
				for(j=0;j<count;j++)if(mask&(1ULL<<j))flags[j]=a->attr.flags;
				break;
			case GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES:
				mask&=~seen_values;
				seen_values|=mask;
				*values=(*values&~mask)|(a->attr.values&mask);
				break;
			case GPIO_V2_LINE_ATTR_ID_DEBOUNCE:
				mask&=~seen_debounce;
				seen_debounce|=mask;
				*debounced|=mask;
				for(j=0;j<count;j++)if(mask&(1ULL<<j))
					debounce[j]=a->attr.debounce_period_us;
				break;
			default:
				break;
		}
	}
	for(i=0;i<count;i++){
		if((r=gpio_validate_flags(flags[i]))!=0)return r;
		if((*debounced&(1ULL<<i))&&!(flags[i]&GPIO_V2_LINE_FLAG_INPUT))return EINVAL;
	}
	return 0;
}

void gpio_request_release(struct gpio_request*request){
	unsigned i;
	int code;
	if(!request)return;
	if(request->worker){
		spinlock_lock(&request->event_lock);
		request->stopping=true;
		spinlock_unlock(&request->event_lock);
		task_join(request->worker,&code);
		request->worker=NULL;
	}
	for(i=0;i<request->count;i++)gpiod_put(request->lines[i].desc);
	free(request->events);
	free(request);
}

int gpio_line_close(file*fo){
	struct gpio_request*request=fo?fo->private:NULL;
	if(!request)return 0;
	fo->private=NULL;
	gpio_request_release(request);
	return 0;
}

static int gpio_line_values(
	struct gpio_request*request,struct gpio_v2_line_values*values,bool set
){
	uint64_t valid=request->count==64?UINT64_MAX:(1ULL<<request->count)-1;
	uint64_t bits=values->bits,selected=values->mask&valid;
	unsigned i;
	int r;
	if(!selected)return EINVAL;
	if(set)for(i=0;i<request->count;i++)
		if((selected&(1ULL<<i))&&!request->lines[i].output)return EPERM;
	if(!set)values->bits=0;
	for(i=0;i<request->count;i++)if(selected&(1ULL<<i)){
		if(set){
			r=gpiod_set_value(request->lines[i].desc,!!(bits&(1ULL<<i)));
		}else r=gpiod_get_value(request->lines[i].desc);
		if(r>1)return r;
		if(!set){
			if(r)values->bits|=1ULL<<i;
			else values->bits&=~(1ULL<<i);
		}
	}
	return 0;
}

static int gpio_apply_config(
	struct gpio_request*request,const struct gpio_v2_line_config*config
){
	uint64_t flags[GPIO_V2_LINES_MAX],values,debounced;
	uint32_t debounce[GPIO_V2_LINES_MAX];
	unsigned i;
	int r;
	r=gpio_expand_config(config,request->count,flags,&values,debounce,&debounced);
	if(r)return r;
	for(i=0;i<request->count;i++){
		if(!(flags[i]&(GPIO_V2_LINE_FLAG_INPUT|GPIO_V2_LINE_FLAG_OUTPUT)))continue;
		if((r=gpiod_set_config_nonotify(request->lines[i].desc,gpio_flags_to_internal(flags[i])))!=0)return r;
		if(flags[i]&GPIO_V2_LINE_FLAG_INPUT)
			r=gpiod_direction_input_nonotify(request->lines[i].desc);
		else if(flags[i]&GPIO_V2_LINE_FLAG_OUTPUT)
			r=gpiod_direction_output_nonotify(request->lines[i].desc,!!(values&(1ULL<<i)));
		if(r)return r;
		request->lines[i].flags=flags[i];
		request->lines[i].debounce_us=debounce[i];
		request->lines[i].last_event_ns=0;
		request->lines[i].output=!!(flags[i]&GPIO_V2_LINE_FLAG_OUTPUT);
		r=gpiod_get_value(request->lines[i].desc);
		if(r>1)return r;
		request->lines[i].last=!!r;
		r=gpio_line_set_cdev_config(request->chip,gpiod_get_offset(request->lines[i].desc),flags[i],debounce[i]);
		if(r)return r;
		gpio_cdev_notify(request->chip,gpiod_get_offset(request->lines[i].desc),GPIO_NOTIFY_CONFIG);
	}
	return 0;
}

int gpio_line_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	struct gpio_request*request=fo?fo->private:NULL;
	struct gpio_v2_line_values values;
	struct gpio_v2_line_config config;
	struct gpiohandle_data legacy;
	struct gpiohandle_config oldcfg;
	unsigned i;
	int r=0;
	(void)result;
	if(unlikely(!request||!mm))RET(EINVAL);
	if((r=mutex_lock(&request->io_lock))!=0)return r;
	switch(action){
		case GPIO_V2_LINE_GET_VALUES_IOCTL:
		case GPIO_V2_LINE_SET_VALUES_IOCTL:
			if(request->kind!=GPIO_REQUEST_V2){
				r=EINVAL;
				break;
			}
			if(mm_copy_from_user(mm,&values,value,sizeof(values))!=0){
				r=EFAULT;
				break;
			}
			r=gpio_line_values(request,&values,action==GPIO_V2_LINE_SET_VALUES_IOCTL);
			if(
				!r&&action==GPIO_V2_LINE_GET_VALUES_IOCTL&&
				mm_copy_to_user(mm,value,&values,sizeof(values))!=0
			)r=EFAULT;
			break;
		case GPIO_V2_LINE_SET_CONFIG_IOCTL:
			if(request->kind!=GPIO_REQUEST_V2){
				r=EINVAL;
				break;
			}
			if(mm_copy_from_user(mm,&config,value,sizeof(config))!=0)r=EFAULT;
			else r=gpio_apply_config(request,&config);
			break;
		case GPIOHANDLE_GET_LINE_VALUES_IOCTL:
			if(request->kind==GPIO_REQUEST_V2){
				r=EINVAL;
				break;
			}
			memzero(&legacy,sizeof(legacy));
			memzero(&values,sizeof(values));
			values.mask=request->count==64?UINT64_MAX:(1ULL<<request->count)-1;
			r=gpio_line_values(request,&values,false);
			for(i=0;!r&&i<request->count;i++)legacy.values[i]=!!(values.bits&(1ULL<<i));
			if(!r&&mm_copy_to_user(mm,value,&legacy,sizeof(legacy))!=0)r=EFAULT;
			break;
		case GPIOHANDLE_SET_LINE_VALUES_IOCTL:
			if(request->kind!=GPIO_REQUEST_V1_HANDLE){
				r=EINVAL;
				break;
			}
			if(mm_copy_from_user(mm,&legacy,value,sizeof(legacy))!=0){
				r=EFAULT;
				break;
			}
			memzero(&values,sizeof(values));
			values.mask=request->count==64?UINT64_MAX:(1ULL<<request->count)-1;
			for(i=0;i<request->count;i++)if(legacy.values[i])values.bits|=1ULL<<i;
			r=gpio_line_values(request,&values,true);
			break;
		case GPIOHANDLE_SET_CONFIG_IOCTL:
			if(request->kind!=GPIO_REQUEST_V1_HANDLE){
				r=EINVAL;
				break;
			}
			if(mm_copy_from_user(mm,&oldcfg,value,sizeof(oldcfg))!=0){
				r=EFAULT;
				break;
			}
			if(
				(oldcfg.flags&~GPIO_V1_VALID_FLAGS)||
				!(oldcfg.flags&(GPIOHANDLE_REQUEST_INPUT|GPIOHANDLE_REQUEST_OUTPUT))
			){
				r=EINVAL;
				break;
			}
			memzero(&config,sizeof(config));
			config.flags=(oldcfg.flags&GPIOHANDLE_REQUEST_INPUT?GPIO_V2_LINE_FLAG_INPUT:0)|
				(oldcfg.flags&GPIOHANDLE_REQUEST_OUTPUT?GPIO_V2_LINE_FLAG_OUTPUT:0)|
				(oldcfg.flags&GPIOHANDLE_REQUEST_ACTIVE_LOW?GPIO_V2_LINE_FLAG_ACTIVE_LOW:0)|
				(oldcfg.flags&GPIOHANDLE_REQUEST_OPEN_DRAIN?GPIO_V2_LINE_FLAG_OPEN_DRAIN:0)|
				(oldcfg.flags&GPIOHANDLE_REQUEST_OPEN_SOURCE?GPIO_V2_LINE_FLAG_OPEN_SOURCE:0)|
				(oldcfg.flags&GPIOHANDLE_REQUEST_BIAS_PULL_UP?GPIO_V2_LINE_FLAG_BIAS_PULL_UP:0)|
				(oldcfg.flags&GPIOHANDLE_REQUEST_BIAS_PULL_DOWN?GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN:0)|
				(oldcfg.flags&GPIOHANDLE_REQUEST_BIAS_DISABLE?GPIO_V2_LINE_FLAG_BIAS_DISABLED:0);
			config.num_attrs=1;
			config.attrs[0].attr.id=GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
			config.attrs[0].mask=request->count==64?UINT64_MAX:(1ULL<<request->count)-1;
			for(i=0;i<request->count;i++)if(oldcfg.default_values[i])
				config.attrs[0].attr.values|=1ULL<<i;
			r=gpio_apply_config(request,&config);
			break;
		default:
			r=EINVAL;
	}
	mutex_unlock(&request->io_lock);
	return r;
}

int gpio_event_worker(void*data){
	struct gpio_request*request=data;
	struct gpio_v2_line_event event;
	uint64_t now;
	unsigned i,tail;
	int r;
	for(;;){
		task_msleep(1);
		spinlock_lock(&request->event_lock);
		if(request->stopping){
			spinlock_unlock(&request->event_lock);
			break;
		}
		spinlock_unlock(&request->event_lock);
		if(mutex_lock(&request->io_lock)!=0)continue;
		for(i=0;i<request->count;i++){
			bool rising=request->lines[i].flags&GPIO_V2_LINE_FLAG_EDGE_RISING;
			bool falling=request->lines[i].flags&GPIO_V2_LINE_FLAG_EDGE_FALLING;
			if(!rising&&!falling)continue;
			r=gpiod_get_value(request->lines[i].desc);
			if(r>1||!!r==request->lines[i].last)continue;
			request->lines[i].last=!!r;
			if((r&&!rising)||(!r&&!falling))continue;
			now=gpio_timestamp(
				request->lines[i].flags&GPIO_V2_LINE_FLAG_EVENT_CLOCK_REALTIME
			);
			if(
				request->lines[i].debounce_us&&request->lines[i].last_event_ns&&
				now-request->lines[i].last_event_ns<
				(uint64_t)request->lines[i].debounce_us*1000
			)continue;
			request->lines[i].last_event_ns=now;
			memzero(&event,sizeof(event));
			event.timestamp_ns=now;
			event.id=r?GPIO_V2_LINE_EVENT_RISING_EDGE:
				GPIO_V2_LINE_EVENT_FALLING_EDGE;
			event.offset=gpiod_get_offset(request->lines[i].desc);
			event.seqno=++request->seqno;
			event.line_seqno=++request->lines[i].seqno;
			spinlock_lock(&request->event_lock);
			if(request->event_used==request->event_capacity){
				if(request->kind!=GPIO_REQUEST_V2){
					spinlock_unlock(&request->event_lock);
					continue;
				}
				request->event_head=(request->event_head+1)%request->event_capacity;
				request->event_used--;
			}
			tail=(request->event_head+request->event_used)%request->event_capacity;
			request->events[tail]=event;
			request->event_used++;
			wait_queue_wake(&request->wait);
			spinlock_unlock(&request->event_lock);
		}
		mutex_unlock(&request->io_lock);
	}
	return 0;
}

static int gpio_line_read_common(
	file*fo,mm_struct*mm,uintn_t user,void*buf,size_t len,size_t*done
){
	struct gpio_request*request=fo?fo->private:NULL;
	struct gpio_v2_line_event event;
	struct gpioevent_data legacy;
	bool legacy_event;
	size_t size;
	int r;
	if(unlikely(!request||!done||(!mm&&!buf)))RET(EINVAL);
	if(unlikely(mm&&!user))RET(EFAULT);
	*done=0;
	if(request->kind==GPIO_REQUEST_V1_HANDLE)RET(EINVAL);
	legacy_event=request->kind==GPIO_REQUEST_V1_EVENT;
	size=legacy_event?sizeof(legacy):sizeof(event);
	if(len<size)RET(EINVAL);
	spinlock_lock(&request->event_lock);
	for(;;){
		while(!request->event_used){
			if(*done){
				spinlock_unlock(&request->event_lock);
				return 0;
			}
			if(file_has_flag(fo,FILE_NONBLOCK)){
				spinlock_unlock(&request->event_lock);
				RET(EAGAIN);
			}
			if((r=wait_queue_wait_guarded(&request->wait,&request->event_lock))!=0){
				spinlock_unlock(&request->event_lock);
				return r;
			}
		}
		event=request->events[request->event_head];
		request->event_head=(request->event_head+1)%request->event_capacity;
		request->event_used--;
		spinlock_unlock(&request->event_lock);
		if(legacy_event){
			memzero(&legacy,sizeof(legacy));
			legacy.timestamp=event.timestamp_ns;
			legacy.id=event.id==GPIO_V2_LINE_EVENT_RISING_EDGE?
				GPIOEVENT_EVENT_RISING_EDGE:GPIOEVENT_EVENT_FALLING_EDGE;
			if(mm){
				if(mm_copy_to_user(mm,user+*done,&legacy,sizeof(legacy))!=0)RET(EFAULT);
			}else memcpy((uint8_t*)buf+*done,&legacy,sizeof(legacy));
		}else if(mm){
			if(mm_copy_to_user(mm,user+*done,&event,sizeof(event))!=0)RET(EFAULT);
		}else memcpy((uint8_t*)buf+*done,&event,sizeof(event));
		*done+=size;
		if(len-*done<size)return 0;
		spinlock_lock(&request->event_lock);
	}
}

int gpio_line_read(
	file*fo,void*buf,size_t len,size_t*done,off_t*pos
){
	(void)pos;
	return gpio_line_read_common(fo,NULL,0,buf,len,done);
}

int gpio_line_read_user(
	file*fo,mm_struct*mm,uintn_t buf,size_t len,size_t*done
){
	return gpio_line_read_common(fo,mm,buf,NULL,len,done);
}
