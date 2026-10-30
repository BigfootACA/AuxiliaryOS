/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Linux GPIO character-device ABI, including the v1 compatibility ioctls.
 */

#include<assert.h>
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<sys/stat.h>
#include<list.h>
#include<libfdt.h>
#include<linux/gpio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/context.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/fd.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/task/poll.h>
#include"gpio-internal.h"
#include"gpio-cdev.h"

#define GPIO_CDEV_MAJOR 254
#define GPIO_WATCH_EVENTS 32

struct gpio_cdev;

struct gpio_chip_file{
	struct gpio_cdev*cdev;
	struct gpio_chip_file*next;
	wait_queue wait;
	bool*watched;
	unsigned abi;
	unsigned head;
	unsigned used;
	struct gpio_v2_line_info_changed events[GPIO_WATCH_EVENTS];
};

static spinlock gpio_cdev_lock=spinlock_initiator;
static int gpio_cdev_next_index;

static uint64_t gpio_now(void){
	timespec ts;
	if(!timer_read_timespec(&ts))memzero(&ts,sizeof(ts));
	return (uint64_t)ts.tv_sec*1000000000ULL+(uint64_t)ts.tv_nsec;
}

static bool gpio_words_zero(const uint32_t*values,size_t count){
	size_t i;
	for(i=0;i<count;i++)if(values[i])return false;
	return true;
}

static uint64_t gpio_internal_flags(unsigned flags){
	uint64_t out=0;
	if(flags&GPIO_ACTIVE_LOW)out|=GPIO_V2_LINE_FLAG_ACTIVE_LOW;
	if((flags&GPIO_OPEN_DRAIN)==GPIO_OPEN_DRAIN)out|=GPIO_V2_LINE_FLAG_OPEN_DRAIN;
	else if(flags&GPIO_OPEN_SOURCE)out|=GPIO_V2_LINE_FLAG_OPEN_SOURCE;
	if(flags&GPIO_PULL_UP)out|=GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
	if(flags&GPIO_PULL_DOWN)out|=GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN;
	if(flags&GPIO_BIAS_DISABLED)out|=GPIO_V2_LINE_FLAG_BIAS_DISABLED;
	return out;
}

static int gpio_fill_v2(
	struct gpio_cdev*cdev,unsigned offset,struct gpio_v2_line_info*info
){
	struct gpio_line_snapshot line;
	const char*raw_name;
	char*name;
	int length;
	if(offset>=cdev->chip->ngpio)return EINVAL;
	if(gpio_line_snapshot(cdev->chip,offset,&line)!=0)return ENODEV;
	memzero(info,sizeof(*info));
	info->offset=offset;
	if(cdev->chip->of_node_valid){
		raw_name=fdt_stringlist_get(
			cdev->chip->of_fdt,cdev->chip->of_node,
			"gpio-line-names",(int)offset,&length
		);
		if(raw_name&&length>0)
			strncpy(info->name,raw_name,MIN((size_t)length,sizeof(info->name)-1));
	}else if(cdev->chip->dev){
		name=of_read_string_index(&cdev->chip->dev->of,"gpio-line-names",(int)offset,NULL);
		if(name){
			strlcpy(info->name,name,sizeof(info->name));
			free(name);
		}
	}
	strlcpy(info->consumer,line.consumer,sizeof(info->consumer));
	info->flags=line.flags_are_v2?line.flags:gpio_internal_flags((unsigned)line.flags);
	if(line.requested)info->flags|=GPIO_V2_LINE_FLAG_USED;
	if(line.direction==GPIO_DIRECTION_OUTPUT)info->flags|=GPIO_V2_LINE_FLAG_OUTPUT;
	else info->flags|=GPIO_V2_LINE_FLAG_INPUT;
	if(line.debounce_us){
		info->attrs[0].id=GPIO_V2_LINE_ATTR_ID_DEBOUNCE;
		info->attrs[0].debounce_period_us=line.debounce_us;
		info->num_attrs=1;
	}
	return 0;
}

static void gpio_v2_to_v1(
	const struct gpio_v2_line_info*from,struct gpioline_info*to
){
	memzero(to,sizeof(*to));
	to->line_offset=from->offset;
	strlcpy(to->name,from->name,sizeof(to->name));
	strlcpy(to->consumer,from->consumer,sizeof(to->consumer));
	if(from->flags&GPIO_V2_LINE_FLAG_USED)to->flags|=GPIOLINE_FLAG_KERNEL;
	if(from->flags&GPIO_V2_LINE_FLAG_OUTPUT)to->flags|=GPIOLINE_FLAG_IS_OUT;
	if(from->flags&GPIO_V2_LINE_FLAG_ACTIVE_LOW)to->flags|=GPIOLINE_FLAG_ACTIVE_LOW;
	if(from->flags&GPIO_V2_LINE_FLAG_OPEN_DRAIN)to->flags|=GPIOLINE_FLAG_OPEN_DRAIN;
	if(from->flags&GPIO_V2_LINE_FLAG_OPEN_SOURCE)to->flags|=GPIOLINE_FLAG_OPEN_SOURCE;
	if(from->flags&GPIO_V2_LINE_FLAG_BIAS_PULL_UP)to->flags|=GPIOLINE_FLAG_BIAS_PULL_UP;
	if(from->flags&GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN)to->flags|=GPIOLINE_FLAG_BIAS_PULL_DOWN;
	if(from->flags&GPIO_V2_LINE_FLAG_BIAS_DISABLED)to->flags|=GPIOLINE_FLAG_BIAS_DISABLE;
}

static int gpio_chip_open(file*fo,void*data){
	struct gpio_chip_file*opened;
	struct gpio_cdev*cdev=data;
	if(unlikely(!fo||!cdev))RET(EINVAL);
	if (!gpiochip_is_ready(cdev->chip))
		RET(EPROBE_DEFER);
	opened=zalloc(sizeof(*opened));
	if(unlikely(!opened))RET(ENOMEM);
	opened->watched=zalloc(sizeof(bool)*cdev->chip->ngpio);
	if(unlikely(!opened->watched)){
		free(opened);
		RET(ENOMEM);
	}
	opened->cdev=cdev;
	opened->wait=(wait_queue)wait_queue_initiator("gpio-watch");
	spinlock_lock(&cdev->lock);
	if (!gpiochip_is_ready(cdev->chip)) {
		spinlock_unlock(&cdev->lock);
		free(opened->watched);
		free(opened);
		RET(EPROBE_DEFER);
	}
	opened->next=cdev->opens;
	cdev->opens=opened;
	spinlock_unlock(&cdev->lock);
	fo->private=opened;
	return 0;
}

static int gpio_chip_close(file*fo){
	struct gpio_chip_file*opened=fo?fo->private:NULL;
	struct gpio_chip_file**at;
	if(!opened)return 0;
	spinlock_lock(&opened->cdev->lock);
	for(at=&opened->cdev->opens;*at&&*at!=opened;at=&(*at)->next);
	if(*at)*at=opened->next;
	spinlock_unlock(&opened->cdev->lock);
	fo->private=NULL;
	free(opened->watched);
	free(opened);
	return 0;
}

static int gpio_watch(struct gpio_chip_file*opened,unsigned offset,unsigned abi){
	if(offset>=opened->cdev->chip->ngpio)return EINVAL;
	if(opened->abi&&opened->abi!=abi)return EPERM;
	if(opened->watched[offset])return EBUSY;
	opened->abi=abi;
	opened->watched[offset]=true;
	return 0;
}

static int gpio_chip_ioctl(
	file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*result
){
	struct gpio_chip_file*opened=fo?fo->private:NULL;
	struct gpio_cdev*cdev=opened?opened->cdev:NULL;
	struct gpiochip_info chipinfo;
	struct gpio_v2_line_info info;
	struct gpio_v2_line_request request;
	struct gpioline_info oldinfo;
	struct gpiohandle_request handle;
	struct gpioevent_request event;
	uint32_t offset;
	int r=0;
	(void)result;
	if(unlikely(!cdev||!mm))RET(EINVAL);
	if (!gpiochip_is_ready(cdev->chip))
		RET(EPROBE_DEFER);
	switch(action){
		case GPIO_GET_CHIPINFO_IOCTL:
			memzero(&chipinfo,sizeof(chipinfo));
			snprintf(chipinfo.name,sizeof(chipinfo.name),"gpiochip%d",cdev->index);
			strlcpy(chipinfo.label,cdev->chip->label?:"",sizeof(chipinfo.label));
			chipinfo.lines=cdev->chip->ngpio;
			return mm_copy_to_user(mm,value,&chipinfo,sizeof(chipinfo))?EFAULT:0;
		case GPIO_V2_GET_LINEINFO_IOCTL:
		case GPIO_V2_GET_LINEINFO_WATCH_IOCTL:
			if(mm_copy_from_user(mm,&info,value,sizeof(info))!=0)return EFAULT;
			if(!gpio_words_zero(info.padding,ARRAYLEN(info.padding)))return EINVAL;
			offset=info.offset;
			if((r=gpio_fill_v2(cdev,offset,&info))!=0)return r;
			if(action==GPIO_V2_GET_LINEINFO_WATCH_IOCTL){
				spinlock_lock(&cdev->lock);
				r=gpio_watch(opened,offset,2);
				spinlock_unlock(&cdev->lock);
				if(r)return r;
			}
			if(mm_copy_to_user(mm,value,&info,sizeof(info))!=0){
				if(action==GPIO_V2_GET_LINEINFO_WATCH_IOCTL){
					spinlock_lock(&cdev->lock);
					opened->watched[offset]=false;
					spinlock_unlock(&cdev->lock);
				}
				return EFAULT;
			}
			return 0;
		case GPIO_GET_LINEINFO_IOCTL:
		case GPIO_GET_LINEINFO_WATCH_IOCTL:
			if(mm_copy_from_user(mm,&oldinfo,value,sizeof(oldinfo))!=0)return EFAULT;
			offset=oldinfo.line_offset;
			if((r=gpio_fill_v2(cdev,offset,&info))!=0)return r;
			gpio_v2_to_v1(&info,&oldinfo);
			if(action==GPIO_GET_LINEINFO_WATCH_IOCTL){
				spinlock_lock(&cdev->lock);
				r=gpio_watch(opened,offset,1);
				spinlock_unlock(&cdev->lock);
				if(r)return r;
			}
			if(mm_copy_to_user(mm,value,&oldinfo,sizeof(oldinfo))!=0){
				if(action==GPIO_GET_LINEINFO_WATCH_IOCTL){
					spinlock_lock(&cdev->lock);
					opened->watched[offset]=false;
					spinlock_unlock(&cdev->lock);
				}
				return EFAULT;
			}
			return 0;
		case GPIO_GET_LINEINFO_UNWATCH_IOCTL:
			if(mm_copy_from_user(mm,&offset,value,sizeof(offset))!=0)return EFAULT;
			spinlock_lock(&cdev->lock);
			if(offset>=cdev->chip->ngpio)r=EINVAL;
			else if(!opened->watched[offset])r=EBUSY;
			else opened->watched[offset]=false;
			spinlock_unlock(&cdev->lock);
			return r;
		case GPIO_V2_GET_LINE_IOCTL:
			if(mm_copy_from_user(mm,&request,value,sizeof(request))!=0)return EFAULT;
			if((r=gpio_line_create_v2(cdev->chip,&request))!=0)return r;
			if(mm_copy_to_user(mm,value,&request,sizeof(request))!=0){
				fd_close(request.fd);
				return EFAULT;
			}
			return 0;
		case GPIO_GET_LINEHANDLE_IOCTL:
			if(mm_copy_from_user(mm,&handle,value,sizeof(handle))!=0)return EFAULT;
			if((r=gpio_line_create_v1(cdev->chip,&handle))!=0)return r;
			if(mm_copy_to_user(mm,value,&handle,sizeof(handle))!=0){
				fd_close(handle.fd);
				return EFAULT;
			}
			return 0;
		case GPIO_GET_LINEEVENT_IOCTL:
			if(mm_copy_from_user(mm,&event,value,sizeof(event))!=0)return EFAULT;
			if((r=gpio_event_create_v1(cdev->chip,&event))!=0)return r;
			if(mm_copy_to_user(mm,value,&event,sizeof(event))!=0){
				fd_close(event.fd);
				return EFAULT;
			}
			return 0;
		default:
			return EINVAL;
	}
}

static int gpio_chip_read_common(
	file*fo,mm_struct*mm,uintn_t user,void*buf,size_t len,size_t*done
){
	struct gpio_chip_file*opened=fo?fo->private:NULL;
	struct gpio_v2_line_info_changed event;
	struct gpioline_info_changed legacy;
	unsigned abi,size;
	int r;
	if(unlikely(!opened||!done||(!mm&&!buf)))RET(EINVAL);
	if(unlikely(mm&&!user))RET(EFAULT);
	*done=0;
	spinlock_lock(&opened->cdev->lock);
	for(;;){
		while(!opened->used){
			if(*done){
				spinlock_unlock(&opened->cdev->lock);
				return 0;
			}
			if(file_has_flag(fo,FILE_NONBLOCK)){
				spinlock_unlock(&opened->cdev->lock);
				RET(EAGAIN);
			}
			if((r=wait_queue_wait_guarded(&opened->wait,&opened->cdev->lock))!=0){
				spinlock_unlock(&opened->cdev->lock);
				return r;
			}
		}
		abi=opened->abi;
		if(abi!=1&&abi!=2){
			spinlock_unlock(&opened->cdev->lock);
			RET(EIO);
		}
		size=abi==2?sizeof(event):sizeof(legacy);
		if(len<size){
			spinlock_unlock(&opened->cdev->lock);
			RET(EINVAL);
		}
		event=opened->events[opened->head];
		opened->head=(opened->head+1)%GPIO_WATCH_EVENTS;
		opened->used--;
		spinlock_unlock(&opened->cdev->lock);
		if(abi==2){
			if(mm){
				if(mm_copy_to_user(mm,user+*done,&event,sizeof(event))!=0)RET(EFAULT);
			}else memcpy((uint8_t*)buf+*done,&event,sizeof(event));
		}else{
			memzero(&legacy,sizeof(legacy));
			gpio_v2_to_v1(&event.info,&legacy.info);
			legacy.timestamp=event.timestamp_ns;
			legacy.event_type=event.event_type;
			if(mm){
				if(mm_copy_to_user(mm,user+*done,&legacy,sizeof(legacy))!=0)RET(EFAULT);
			}else memcpy((uint8_t*)buf+*done,&legacy,sizeof(legacy));
		}
		*done+=size;
		if(len-*done<size)return 0;
		spinlock_lock(&opened->cdev->lock);
	}
}

static int gpio_chip_read(
	file*fo,void*buf,size_t len,size_t*done,off_t*pos
){
	(void)pos;
	return gpio_chip_read_common(fo,NULL,0,buf,len,done);
}

static int gpio_chip_read_user(
	file*fo,mm_struct*mm,uintn_t buf,size_t len,size_t*done
){
	return gpio_chip_read_common(fo,mm,buf,NULL,len,done);
}

static int gpio_chip_set_pos(file*fo,off_t pos){
	(void)fo;
	(void)pos;
	RET(ESPIPE);
}

static int gpio_chip_get_pos(file*fo,off_t*pos){
	(void)fo;
	(void)pos;
	RET(ESPIPE);
}

static uint32_t gpio_chip_poll(file*fo,poll_table*table){
	struct gpio_chip_file*opened=fo?fo->private:NULL;
	uint32_t mask=0;
	if(unlikely(!opened||!opened->cdev))return POLLNVAL;
	poll_wait_key(fo,&opened->wait,table,POLLIN|POLLRDNORM|POLLERR|POLLHUP);
	spinlock_lock(&opened->cdev->lock);
	if(opened->used)mask|=POLLIN|POLLRDNORM;
	spinlock_unlock(&opened->cdev->lock);
	return mask;
}

static const file_operations gpio_chip_fops={
	.open=gpio_chip_open,
	.close=gpio_chip_close,
	.read=gpio_chip_read,
	.read_user=gpio_chip_read_user,
	.ioctl=gpio_chip_ioctl,
	.poll=gpio_chip_poll,
	.set_pos=gpio_chip_set_pos,
	.get_pos=gpio_chip_get_pos,
};

int gpio_cdev_add(gpio_chip*chip){
	struct gpio_core_data*core=chip?chip->core_data:NULL;
	struct gpio_cdev*cdev;
	char name[32];
	int r;
	if(unlikely(!chip||!core))return EINVAL;
	if(unlikely(!(cdev=zalloc(sizeof(*cdev)))))return ENOMEM;
	cdev->lock=(spinlock)spinlock_initiator;
	cdev->chip=chip;
	spinlock_lock(&gpio_cdev_lock);
	cdev->index=gpio_cdev_next_index++;
	spinlock_unlock(&gpio_cdev_lock);
	if(snprintf(name,sizeof(name),"gpiochip%d",cdev->index)<=0){
		free(cdev);
		return EINVAL;
	}
	r=devfs_register(
		name,FILE_CHAR,makedev(GPIO_CDEV_MAJOR,cdev->index),
		S_IRUSR|S_IWUSR|S_IRGRP|S_IWGRP,&gpio_chip_fops,cdev
	);
	if(r){
		free(cdev);
		return r;
	}
	core->cdev=cdev;
	return 0;
}

int gpio_cdev_remove(gpio_chip*chip){
	struct gpio_core_data*core=chip?chip->core_data:NULL;
	struct gpio_cdev*cdev=core?core->cdev:NULL;
	char name[32];
	int r;
	if(!cdev)return 0;
	spinlock_lock(&cdev->lock);
	if(cdev->opens){
		spinlock_unlock(&cdev->lock);
		return EBUSY;
	}
	spinlock_unlock(&cdev->lock);
	if(snprintf(name,sizeof(name),"gpiochip%d",cdev->index)<=0)return EINVAL;
	if((r=devfs_unregister(name,FILE_CHAR,makedev(GPIO_CDEV_MAJOR,cdev->index)))!=0)return r;
	core->cdev=NULL;
	free(cdev);
	return 0;
}

void gpio_cdev_notify(gpio_chip*chip,unsigned offset,unsigned type){
	struct gpio_core_data*core=chip?chip->core_data:NULL;
	struct gpio_cdev*cdev=core?core->cdev:NULL;
	struct gpio_chip_file*opened;
	struct gpio_v2_line_info_changed event;
	unsigned tail;
	if(
		!cdev||offset>=chip->ngpio||type<GPIO_NOTIFY_REQUESTED||
		type>GPIO_NOTIFY_CONFIG
	)return;
	memzero(&event,sizeof(event));
	if(gpio_fill_v2(cdev,offset,&event.info)!=0)return;
	event.timestamp_ns=gpio_now();
	event.event_type=type;
	spinlock_lock(&cdev->lock);
	for(opened=cdev->opens;opened;opened=opened->next)if(opened->watched[offset]){
		if(opened->used==GPIO_WATCH_EVENTS)continue;
		tail=(opened->head+opened->used)%GPIO_WATCH_EVENTS;
		opened->events[tail]=event;
		opened->used++;
		wait_queue_wake(&opened->wait);
	}
	spinlock_unlock(&cdev->lock);
}
