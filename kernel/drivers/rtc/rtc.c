/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#define TAG "rtc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<ctype.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/power/suspend.h>
#include<kernel/fs/sysfs.h>
#include<kernel/task/sync.h>
#include<kernel/time/rtc.h>
#include"../../task/syscall_time/syscall-time-private.h"

typedef struct rtc_state{
	device*dev;
	rtc_ops ops;
	sysfs_attribute**sysfs_files;
	size_t sysfs_count;
	unsigned index;
	bool hctosys;
	timespec base;
	uint64_t tick;
	uint64_t generation;
	uint64_t freq;
	uint64_t alarm_events;
	unsigned max_user_freq;
	uint64_t alarm_generation;
	rtc_alarm alarm;
	bool alarm_valid;
	bool anchored;
}rtc_state;

static spinlock rtc_lock=spinlock_initiator;
static mutex rtc_set_time_lock=mutex_initiator("rtc-set-time");
static rtc_state rtc;
static uint64_t rtc_generation;
static unsigned next_rtc_index;
#ifdef CONFIG_SELFTEST
static int rtc_test_set_time_error;
static int rtc_test_read_alarm_error;
static void(*rtc_alarm_test_notify_hook)(void*);
static void*rtc_alarm_test_notify_priv;
static void(*rtc_alarm_test_locked_hook)(void*);
static void*rtc_alarm_test_locked_priv;
static uint64_t rtc_test_last_alarm_generation;
static bool rtc_test_last_alarm_have_deadline;
static timespec rtc_test_last_alarm_deadline;
static unsigned rtc_test_alarm_enable_calls;
static unsigned rtc_test_alarm_set_calls;

int rtc_test_inject_set_time_error(int error){
	if(error<=0)return EINVAL;
	__atomic_store_n(&rtc_test_set_time_error,error,__ATOMIC_RELEASE);
	return 0;
}

int rtc_test_inject_read_alarm_error(int error){
	if(error<=0)return EINVAL;
	__atomic_store_n(&rtc_test_read_alarm_error,error,__ATOMIC_RELEASE);
	return 0;
}

void rtc_alarm_test_set_notify_hook(void(*hook)(void*),void*priv){
	rtc_alarm_test_notify_hook=hook;
	rtc_alarm_test_notify_priv=priv;
}

void rtc_alarm_test_set_locked_hook(void(*hook)(void*),void*priv){
	rtc_alarm_test_locked_hook=hook;
	rtc_alarm_test_locked_priv=priv;
}

bool rtc_test_last_alarm_event(uint64_t*generation,bool*have_deadline,
	timespec*deadline){
	if(!generation||!have_deadline||!deadline)return false;
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	*generation=rtc_test_last_alarm_generation;
	*have_deadline=rtc_test_last_alarm_have_deadline;
	*deadline=rtc_test_last_alarm_deadline;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	return true;
}

void rtc_test_reset_alarm_calls(void){
	rtc_test_alarm_enable_calls=0;
	rtc_test_alarm_set_calls=0;
}

void rtc_test_alarm_calls(unsigned*enable,unsigned*set){
	if(enable)*enable=rtc_test_alarm_enable_calls;
	if(set)*set=rtc_test_alarm_set_calls;
}

static void rtc_alarm_test_record(const rtc_alarm_event*event){
	uintn_t flags;
	if(!event)return;
	if(rtc_alarm_test_notify_hook)
		rtc_alarm_test_notify_hook(rtc_alarm_test_notify_priv);
	flags=spinlock_lock_irqsave(&rtc_lock);
	if(rtc_alarm_test_locked_hook)
		rtc_alarm_test_locked_hook(rtc_alarm_test_locked_priv);
	rtc_test_last_alarm_generation=event->generation;
	rtc_test_last_alarm_have_deadline=event->valid&&event->alarm.enabled;
	if(rtc_test_last_alarm_have_deadline)
		rtc_test_last_alarm_deadline=event->alarm.time;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
}
#endif
#ifdef CONFIG_FULL_SELFTEST
static void(*rtc_register_resync_hook)(void*);
static void*rtc_register_resync_hook_arg;
static void(*rtc_set_time_publish_hook)(const timespec*,void*);
static void*rtc_set_time_publish_hook_arg;
#endif

enum rtc_sysfs_kind{
	RTC_SYSFS_NAME,RTC_SYSFS_DATE,RTC_SYSFS_TIME,RTC_SYSFS_MAX_USER_FREQ,
	RTC_SYSFS_SINCE_EPOCH,RTC_SYSFS_HCTOSYS,
};

typedef struct rtc_sysfs_file{
	sysfs_attribute attribute;
	device*dev;
	enum rtc_sysfs_kind kind;
	char path[];
}rtc_sysfs_file;

static unsigned rtc_month_days(unsigned year,unsigned month){
	static const unsigned days[]={31,28,31,30,31,30,31,31,30,31,30,31};
	return days[month]+(month==1&&!(year%4)&&((year%100)||!(year%400)));
}

static bool rtc_time_calendar(time_t value,struct tm*calendar){
	uint64_t days,seconds;
	unsigned year=1970,month=0;
	if(!calendar||value<0)return false;
	days=(uint64_t)value/86400U;
	seconds=(uint64_t)value%86400U;
	while(days>=(uint64_t)(365U+(!(year%4)&&((year%100)||!(year%400))))){
		days-=365U+(!(year%4)&&((year%100)||!(year%400)));
		if(year==UINT_MAX)return false;
		year++;
	}
	while(days>=rtc_month_days(year,month))days-=rtc_month_days(year,month++);
	memzero(calendar,sizeof(*calendar));
	calendar->tm_year=(int)year-1900;
	calendar->tm_mon=(int)month;
	calendar->tm_mday=(int)days+1;
	calendar->tm_hour=(int)(seconds/3600U);
	calendar->tm_min=(int)((seconds%3600U)/60U);
	calendar->tm_sec=(int)(seconds%60U);
	return true;
}

static int rtc_sysfs_render(const rtc_sysfs_file*file,char**out,size_t*length){
	const char*name,*driver;
	const device*parent;
	char*buffer;
	timespec time;
	struct tm tm;
	int r,used;
	if(file->kind==RTC_SYSFS_NAME){
		parent=file->dev->parent?:file->dev;
		name=parent->id;
		driver=parent->driver?(parent->driver->name[0]?
			parent->driver->name:parent->driver->id):"(null)";
		if(!(buffer=malloc(strlen(driver)+strlen(name)+3)))return ENOMEM;
		used=snprintf(buffer,strlen(driver)+strlen(name)+3,
			"%s %s\n",driver,name);
	}else if(file->kind==RTC_SYSFS_HCTOSYS){
		bool hctosys;
		spinlock_lock(&rtc_lock);
		hctosys=file->dev==rtc.dev&&rtc.hctosys;
		spinlock_unlock(&rtc_lock);
		if(!(buffer=malloc(3)))return ENOMEM;
		used=snprintf(buffer,3,"%u\n",hctosys);
	}else if(file->kind==RTC_SYSFS_MAX_USER_FREQ){
		unsigned frequency;
		spinlock_lock(&rtc_lock);
		frequency=rtc.max_user_freq;
		spinlock_unlock(&rtc_lock);
		if(!(buffer=malloc(32)))return ENOMEM;
		used=snprintf(buffer,32,"%u\n",frequency);
	}else if(file->kind==RTC_SYSFS_DATE||file->kind==RTC_SYSFS_TIME){
		if((r=rtc_read_time(&time))!=0)return r;
		if(!rtc_time_calendar(time.tv_sec,&tm))return EOVERFLOW;
		if(file->kind==RTC_SYSFS_DATE){
			if(!(buffer=malloc(16)))return ENOMEM;
			used=snprintf(buffer,16,"%04d-%02d-%02d\n",
				tm.tm_year+1900,tm.tm_mon+1,tm.tm_mday);
		}else{
			if(!(buffer=malloc(12)))return ENOMEM;
			used=snprintf(buffer,12,"%02d:%02d:%02d\n",
				tm.tm_hour,tm.tm_min,tm.tm_sec);
		}
	}else{
		if((r=rtc_read_time(&time))!=0)return r;
		if(!(buffer=malloc(32)))return ENOMEM;
		used=snprintf(buffer,32,"%lld\n",(long long)time.tv_sec);
	}
	if(used<0){free(buffer);return EIO;}
	*out=buffer,*length=(size_t)used;
	return 0;
}

static int rtc_sysfs_size(void*context,size_t*size){
	char*buffer;
	int r=rtc_sysfs_render(context,&buffer,size);
	if(!r)free(buffer);
	return r;
}

static int rtc_sysfs_read(
	void*context,uint64_t offset,void*out,size_t size,size_t*done
){
	char*buffer;
	size_t length;
	int r=rtc_sysfs_render(context,&buffer,&length);
	if(r)return r;
	*done=offset<length?MIN(size,length-(size_t)offset):0;
	if(*done)memcpy(out,buffer+(size_t)offset,*done);
	free(buffer);
	return 0;
}

static int rtc_sysfs_write(void*context,const void*buffer,size_t size){
	rtc_sysfs_file*file=context;
	char*text,*end;
	uint64_t value;
	int r=0;
	if(!file||file->kind!=RTC_SYSFS_MAX_USER_FREQ)return EACCES;
	if(!buffer||!size||!(text=malloc(size+1)))return ENOMEM;
	memcpy(text,buffer,size),text[size]=0;
	if(isspace((unsigned char)text[0])||text[0]=='-')r=EINVAL;
	if(!r){
		errno=0;
		value=strtoull(text,&end,0);
		if(errno==ERANGE||end==text||
			(text[size-1]=='\n'?end!=text+size-1:end!=text+size))
			r=errno==ERANGE?ERANGE:EINVAL;
	}
	free(text);
	if(r)return r;
	if(!value||value>4095)return EINVAL;
	spinlock_lock(&rtc_lock);
	if(rtc.dev!=file->dev)r=ENODEV;
	else rtc.max_user_freq=(unsigned)value;
	spinlock_unlock(&rtc_lock);
	return r;
}

static rtc_sysfs_file*rtc_sysfs_create(
	device*dev,unsigned index,enum rtc_sysfs_kind kind,const char*name
){
	char path[128];
	int used=snprintf(path,sizeof(path),"/class/rtc/rtc%u/%s",index,name);
	rtc_sysfs_file*file;
	if(used<0||(size_t)used>=sizeof(path))return NULL;
	if(!(file=zalloc(sizeof(*file)+(size_t)used+1)))return NULL;
	memcpy(file->path,path,(size_t)used+1);
	file->dev=dev,file->kind=kind;
	file->attribute=(sysfs_attribute){
		.path=file->path,
		.mode=kind==RTC_SYSFS_MAX_USER_FREQ?0644:0444,.context=file,
		.read=rtc_sysfs_read,.get_size=rtc_sysfs_size,
		.write=kind==RTC_SYSFS_MAX_USER_FREQ?rtc_sysfs_write:NULL,
	};
	return file;
}

static int rtc_sysfs_add(device*dev,unsigned index,
	sysfs_attribute***out_files,size_t*out_count){
	static const char*const names[]={"name","date","time","since_epoch","max_user_freq","hctosys"};
	static const enum rtc_sysfs_kind kinds[]={
		RTC_SYSFS_NAME,RTC_SYSFS_DATE,RTC_SYSFS_TIME,
		RTC_SYSFS_SINCE_EPOCH,RTC_SYSFS_MAX_USER_FREQ,RTC_SYSFS_HCTOSYS,
	};
	rtc_sysfs_file**files;
	size_t count=ARRAY_SIZE(names);
	int r;
	if(!(files=calloc(count,sizeof(*files))))return ENOMEM;
	for(size_t i=0;i<count;i++)
		if(!(files[i]=rtc_sysfs_create(
			dev,index,kinds[i],names[i]
		))){
			r=ENOMEM;
			goto fail;
		}
	if((r=sysfs_register_attributes((const sysfs_attribute*const*)files,count))!=0)
		goto fail;
	*out_files=(sysfs_attribute**)files;
	*out_count=count;
	return 0;
fail:
	for(size_t i=0;i<count;i++)free(files[i]);
	free(files);
	return r;
}

static int rtc_sysfs_remove_state(rtc_state*state){
	int r;
	if(!state->sysfs_files)return 0;
	if((r=sysfs_unregister_attributes(
		(const sysfs_attribute*const*)state->sysfs_files,state->sysfs_count
	))!=0)return r;
	for(size_t i=0;i<state->sysfs_count;i++)free(state->sysfs_files[i]);
	free(state->sysfs_files);
	state->sysfs_files=NULL,state->sysfs_count=0;
	return 0;
}

int rtc_register_ops(device*dev,const rtc_ops*ops){
	int r;
	uint64_t before,after,freq,tick,generation;
	unsigned index;
	sysfs_attribute**sysfs_files;
	size_t sysfs_count;
	timespec base={0};
	timespec handoff_base;
	bool anchored=false;
	if(unlikely(!dev||!ops||!ops->read_time))RET(EINVAL);
	before=timer_read_tick();
	r=ops->read_time(dev,&base);
	after=timer_read_tick();
	if(unlikely(r!=0&&r!=ENODATA))return r;
	if(unlikely(!r&&!realtime_time_valid(&base)))RET(EINVAL);
	freq=timer_read_freq();
	if(!r&&freq>0&&after>=before)anchored=true;
	uintn_t flags;
	flags=spinlock_lock_irqsave(&rtc_lock);
	if(rtc.ops.read_time){
		spinlock_unlock_irqrestore(&rtc_lock,flags);
		RET(EEXIST);
	}
	index=__atomic_fetch_add(&next_rtc_index,1,__ATOMIC_RELAXED);
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	if((r=rtc_sysfs_add(dev,index,&sysfs_files,&sysfs_count))!=0)return r;
	flags=spinlock_lock_irqsave(&rtc_lock);
	if(rtc.ops.read_time){
		spinlock_unlock_irqrestore(&rtc_lock,flags);
		(void)rtc_sysfs_remove_state(&(rtc_state){
			.sysfs_files=sysfs_files,.sysfs_count=sysfs_count,
		});
		RET(EEXIST);
	}
	rtc.dev=dev;
	rtc.ops=*ops;
	rtc.sysfs_files=sysfs_files;
	rtc.sysfs_count=sysfs_count;
	rtc.index=index;
	rtc.hctosys=anchored;
	rtc.base=base;
	rtc.generation=++rtc_generation;
	rtc.freq=freq;
	rtc.max_user_freq=64;
	rtc.tick=before+(after-before)/2;
	rtc.anchored=anchored;
	handoff_base=rtc.base;
	tick=rtc.tick;
	generation=rtc.generation;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	log_info("registered realtime clock %s",dev->id);
	rtc_ipcbus_register(dev);
#ifdef CONFIG_FULL_SELFTEST
	if(rtc_register_resync_hook)
		rtc_register_resync_hook(rtc_register_resync_hook_arg);
#endif
	if(anchored){
		bool resync=false;
		flags=spinlock_lock_irqsave(&rtc_lock);
		resync=rtc.ops.read_time&&rtc.generation==generation;
		spinlock_unlock_irqrestore(&rtc_lock,flags);
		if(resync){
			syscall_time_resync(&handoff_base,tick);
			flags=spinlock_lock_irqsave(&rtc_lock);
			if(rtc.ops.read_time&&rtc.generation==generation)
				rtc.hctosys=syscall_time_rtc_owns_clock();
			spinlock_unlock_irqrestore(&rtc_lock,flags);
		}
	}
	RET(0);
}

#ifdef CONFIG_FULL_SELFTEST
void rtc_test_set_register_resync_hook(void(*hook)(void*),void*arg){
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	rtc_register_resync_hook=hook;
	rtc_register_resync_hook_arg=arg;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
}
#endif

int rtc_register(device*dev,rtc_read_fn read){
	rtc_ops ops={.read_time=read};
	return rtc_register_ops(dev,&ops);
}

int rtc_info_get(rtc_info*info){
	if(!info)RET(EINVAL);
	memzero(info,sizeof(*info));
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	if(rtc.ops.read_time){
		info->present=true;
		info->can_set_time=rtc.ops.set_time!=NULL;
		info->can_read_alarm=rtc.ops.read_alarm!=NULL;
		info->can_set_alarm=rtc.ops.set_alarm!=NULL;
		info->can_toggle_alarm=rtc.ops.alarm_enable!=NULL;
		if(info->can_set_alarm){
			info->alarm_granularity_sec=rtc.ops.alarm_granularity_sec?
				rtc.ops.alarm_granularity_sec:1;
			info->alarm_range_min_sec=rtc.ops.alarm_range_min_sec;
			info->alarm_range_max_sec=rtc.ops.alarm_range_max_sec?
				rtc.ops.alarm_range_max_sec:(int64_t)UINT32_MAX;
			info->alarm_horizon_sec=rtc.ops.alarm_horizon_sec;
		}
	}
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	return 0;
}

device*rtc_device_get(void){
	device*dev;
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	dev=rtc.dev;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	return dev;
}

int rtc_unregister(device*dev){
	rtc_state state;
	int r;
	if(unlikely(!dev))RET(EINVAL);
	if((r=mutex_lock_uninterruptible(&rtc_set_time_lock))!=0)return r;
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	if(rtc.dev!=dev){
		spinlock_unlock_irqrestore(&rtc_lock,flags);
		mutex_unlock(&rtc_set_time_lock);
		RET(ENOENT);
	}
	state=rtc;
	++rtc_generation;
	memzero(&rtc,sizeof(rtc));
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	mutex_unlock(&rtc_set_time_lock);
	if((r=rtc_sysfs_remove_state(&state))!=0){
		flags=spinlock_lock_irqsave(&rtc_lock);
		if(!rtc.dev)rtc=state;
		spinlock_unlock_irqrestore(&rtc_lock,flags);
		return r;
	}
	rtc_ipcbus_unregister(dev);
	return 0;
}

int rtc_read_time(timespec*time){
	rtc_state state;
	uint64_t now,delta;
	#if defined(HAVE_uint128_t)
	uint128_t nsec;
	#else
	uint64_t nsec;
	#endif
	if(unlikely(!time))RET(EINVAL);
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	state=rtc;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	if(unlikely(!state.ops.read_time))RET(ENODEV);
	if(!state.anchored||state.ops.require_live_time)return state.ops.read_time(state.dev,time);
	now=timer_read_tick();
	if(unlikely(now<state.tick))return state.ops.read_time(state.dev,time);
	delta=now-state.tick;
	#if defined(HAVE_uint128_t)
	nsec=(uint128_t)(delta%state.freq)*1000000000ULL/state.freq;
	#else
	nsec=(delta%state.freq)*1000000000ULL/state.freq;
	#endif
	time->tv_sec=state.base.tv_sec+(time_t)(delta/state.freq);
	time->tv_nsec=state.base.tv_nsec+(int64_t)nsec;
	if(time->tv_nsec>=1000000000L){
		time->tv_sec++;
		time->tv_nsec-=1000000000L;
	}
	RET(0);
}

int rtc_set_time(const timespec*time){
	rtc_state state;
	timespec actual,resync_time;
	uint64_t before,after,freq,resync_tick=0;
	bool resync=false;
	#ifdef CONFIG_FULL_SELFTEST
	void(*publish_hook)(const timespec*,void*);
	void*publish_hook_arg;
	#endif
	int r;
	if(unlikely(!time||time->tv_nsec<0||time->tv_nsec>=1000000000L))
		RET(EINVAL);
#ifdef CONFIG_SELFTEST
	if((r=__atomic_exchange_n(&rtc_test_set_time_error,0,__ATOMIC_ACQ_REL)))
		return r;
#endif
	if((r=mutex_lock_uninterruptible(&rtc_set_time_lock))!=0)return r;
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	state=rtc;
	#ifdef CONFIG_FULL_SELFTEST
	publish_hook=rtc_set_time_publish_hook;
	publish_hook_arg=rtc_set_time_publish_hook_arg;
	#endif
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	if(unlikely(!state.ops.read_time)){
		mutex_unlock(&rtc_set_time_lock);
		RET(ENODEV);
	}
	if(!state.ops.set_time){
		mutex_unlock(&rtc_set_time_lock);
		RET(ENOTSUP);
	}
	if((r=state.ops.set_time(state.dev,time))!=0){
		mutex_unlock(&rtc_set_time_lock);
		return r;
	}
	before=timer_read_tick();
	r=state.ops.read_time(state.dev,&actual);
	after=timer_read_tick();
	if(r)actual=*time;
	freq=timer_read_freq();
	#ifdef CONFIG_FULL_SELFTEST
	if(publish_hook)publish_hook(time,publish_hook_arg);
	#endif
	flags=spinlock_lock_irqsave(&rtc_lock);
	if(rtc.dev==state.dev&&rtc.generation==state.generation){
		rtc.base=actual;
		rtc.tick=r?after:before+(after-before)/2;
		rtc.freq=freq;
		rtc.generation=++rtc_generation;
		rtc.anchored=freq>0&&after>=before;
		resync=rtc.anchored;
		resync_time=rtc.base;
		resync_tick=rtc.tick;
		r=0;
	}else r=ENODEV;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	if(!r&&resync)syscall_time_resync(&resync_time,resync_tick);
	if(!r)rtc_ipcbus_time_notify(state.dev);
	mutex_unlock(&rtc_set_time_lock);
	return r;
}

#ifdef CONFIG_FULL_SELFTEST
void rtc_test_set_time_publish_hook(
	void(*hook)(const timespec*,void*),void*arg
){
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	rtc_set_time_publish_hook=hook;
	rtc_set_time_publish_hook_arg=arg;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
}
#endif

int rtc_read_alarm(rtc_alarm*alarm){
	rtc_state state;
#ifdef CONFIG_SELFTEST
	int r;
#endif
	if(unlikely(!alarm))RET(EINVAL);
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	state=rtc;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	if(!state.ops.read_time)RET(ENODEV);
	if(!state.ops.read_alarm)RET(ENOTSUP);
#ifdef CONFIG_SELFTEST
	if((r=__atomic_exchange_n(&rtc_test_read_alarm_error,0,__ATOMIC_ACQ_REL)))
		return r;
#endif
	return state.ops.read_alarm(state.dev,alarm);
}

int rtc_set_alarm_tagged(const rtc_alarm*alarm,uint64_t generation,
	uint64_t*applied){
	rtc_state state;
	uint64_t next=generation;
	int r;
#ifdef CONFIG_SELFTEST
	rtc_test_alarm_set_calls++;
#endif
	if(unlikely(!alarm||alarm->time.tv_nsec<0||alarm->time.tv_nsec>=1000000000L))RET(EINVAL);
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	state=rtc;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	if(!state.ops.read_time)RET(ENODEV);
	if(!state.ops.set_alarm)RET(ENOTSUP);
	if((r=state.ops.set_alarm(state.dev,alarm)))return r;
	flags=spinlock_lock_irqsave(&rtc_lock);
	if(rtc.dev==state.dev){
		if(alarm->enabled){
			if(!next){next=rtc.alarm_generation+1;if(!next)next=1;}
			rtc.alarm_generation=next;
			rtc.alarm=*alarm;
			rtc.alarm_valid=true;
		}else{
			rtc.alarm_generation=0;
			rtc.alarm_valid=false;
			next=0;
		}
	}
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	if(applied)*applied=next;
	return 0;
}

int rtc_set_alarm(const rtc_alarm*alarm){
	return rtc_set_alarm_tagged(alarm,0,NULL);
}

int rtc_alarm_enable(bool enable){
	rtc_state state;
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	int r;
#ifdef CONFIG_SELFTEST
	if(!enable)rtc_test_alarm_enable_calls++;
#endif
	state=rtc;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	if(!state.ops.read_time)RET(ENODEV);
	if(!state.ops.alarm_enable)RET(ENOTSUP);
	if((r=state.ops.alarm_enable(state.dev,enable)))return r;
	if(!enable){
		flags=spinlock_lock_irqsave(&rtc_lock);
		if(rtc.dev==state.dev){
			rtc.alarm_generation=0;
			rtc.alarm_valid=false;
		}
		spinlock_unlock_irqrestore(&rtc_lock,flags);
	}
	return 0;
}

void rtc_alarm_capture(device*dev,rtc_alarm_event*event){
	if(!event)return;
	memzero(event,sizeof(*event));
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	if(rtc.dev==dev){
		rtc.alarm_events++;
		event->generation=rtc.alarm_generation;
		event->alarm=rtc.alarm;
		event->valid=rtc.alarm_valid;
	}
	spinlock_unlock_irqrestore(&rtc_lock,flags);
}

void rtc_alarm_notify(device*dev,const rtc_alarm_event*event){
	if(!event)return;
#ifdef CONFIG_SELFTEST
	rtc_alarm_test_record(event);
#endif
	rtc_ipcbus_alarm_notify(dev,event->generation,
		event->valid&&event->alarm.enabled?&event->alarm.time:NULL);
}

void rtc_alarm_notify_wakeup(device*dev,const rtc_alarm_event*event,
	struct wake_source*source,uint64_t ticket){
	if(!event){
		wake_source_finish_irq(source,ticket);
		return;
	}
#ifdef CONFIG_SELFTEST
	rtc_alarm_test_record(event);
#endif
	rtc_ipcbus_alarm_notify_wakeup(dev,event->generation,
		event->valid&&event->alarm.enabled?&event->alarm.time:NULL,
		source,ticket);
}

uint64_t rtc_alarm_events(void){
	uint64_t events;
	uintn_t flags=spinlock_lock_irqsave(&rtc_lock);
	events=rtc.alarm_events;
	spinlock_unlock_irqrestore(&rtc_lock,flags);
	return events;
}
