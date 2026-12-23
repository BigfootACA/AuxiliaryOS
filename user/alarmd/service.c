/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"alarmd.h"
#include<errno.h>
#include<limits.h>
#include<poll.h>
#include<fcntl.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<time.h>
#include<unistd.h>
#include<sys/random.h>
#include<sys/stat.h>
#include<sys/statfs.h>
#include<sys/timerfd.h>

#define ALARMD_RETRY_MIN_MS 100U
#define ALARMD_RETRY_MAX_MS 30000U
#define ALARMD_DELIVERY_RETRY_MAX_MS 900000U
/* Failed deliveries in a row that still wake the system: the first seven minutes or so. */
#define ALARMD_DELIVERY_RETRY_WAKES 12U

static int alarmd_set(alarmd_service*service,alarmd_alarm*alarm,int64_t now);
static alarmd_alarm*alarmd_find(alarmd_service*service,uint64_t id);
static void alarmd_alarm_clear_retry(alarmd_alarm*alarm);
static void alarmd_remove(alarmd_service*service,size_t index);
static int alarmd_send_event(alarmd_service*service,const alarmd_alarm*alarm);

static void alarmd_insert_sorted(alarmd_service*service,alarmd_alarm alarm){
	size_t position=service->count;
	while(position&&(alarm.unix_sec<service->alarms[position-1].unix_sec||
		(alarm.unix_sec==service->alarms[position-1].unix_sec&&
		alarm.sequence<service->alarms[position-1].sequence)))position--;
	memmove(&service->alarms[position+1],&service->alarms[position],
		(service->count-position)*sizeof(*service->alarms));
	service->alarms[position]=alarm;
	service->count++;
}

static int alarmd_remove_id(alarmd_service*service,uint64_t id){
	alarmd_alarm*alarm=alarmd_find(service,id);
	if(!alarm)return ENOENT;
	alarmd_remove(service,(size_t)(alarm-service->alarms));
	return 0;
}

static int alarmd_append(alarmd_service*service,alarmd_alarm*alarm,int64_t created){
	if(service->count>=ALARMD_ALARMS)return ENOSPC;
	if(service->next_id>=INT64_MAX||service->sequence>=INT64_MAX)return EOVERFLOW;
	alarmd_alarm*previous=service->alarms;
	if(!(service->alarms=realloc(service->alarms,
		(service->count+1)*sizeof(*service->alarms)))){
		service->alarms=previous;
		return ENOMEM;
	}
	alarm->id=service->next_id++;
	alarm->sequence=++service->sequence;
	alarm->created_unix_sec=created;
	alarm->sent=false;
	alarmd_alarm_clear_retry(alarm);
	alarmd_insert_sorted(service,*alarm);
	return 0;
}

static int alarmd_save_state(alarmd_service*service,const char*path,bool*published);

static int alarmd_commit_state(alarmd_service*service,bool*published){
	*published=false;
	return service->state_path?alarmd_save_state(service,service->state_path,published):0;
}

static int32_t alarmd_reply_error(ipcbus_call*call,int error){
	const char*name;
	if(error<=0)error=EIO;
	switch(error){
		case ENOENT:name=ALARMD_ERROR "NotFound";break;
		case EINVAL:name=ALARMD_ERROR "InvalidArguments";break;
		case ENOMEM:name=ALARMD_ERROR "NoMemory";break;
		case ENOSPC:name=ALARMD_ERROR "TooManyAlarms";break;
		case ENODEV:name=ALARMD_ERROR "NoRealtimeClock";break;
		case EOPNOTSUPP:name=ALARMD_ERROR "Unsupported";break;
		case EACCES:name=ALARMD_ERROR "AccessDenied";break;
		case ERANGE:name=ALARMD_ERROR "TimeOutOfRange";break;
		default:name=ALARMD_ERROR "Failed";break;
	}
	(void)ipcbus_reply_error(call,-error,name,strerror(error));
	return -error;
}

static int32_t alarmd_reply_writer(ipcbus_call*call,ipcbus_writer*writer){
	int32_t result;
	if(writer->error)result=alarmd_reply_error(call,writer->error);
	else if(ipcbus_reply_writer(call,0,writer)<0)result=-errno;
	else result=0;
	ipcbus_writer_fini(writer);
	return result;
}

int alarmd_service_ready(void){
	const char*text=getenv("ESYSMGR_STARTUP_FD");
	int fd;
	if(!text)return 0;
	fd=atoi(text);
	if(fd<3)return 0;
	if(write(fd,"OK\n",3)!=3)return errno?:EIO;
	close(fd);
	return 0;
}

static int alarmd_now_unix(int64_t*unix_sec){
	timespec now;
	if(!unix_sec||clock_gettime(CLOCK_REALTIME,&now))return errno?:EIO;
	*unix_sec=now.tv_sec;
	return 0;
}

/* Counts suspend, so a backoff has ended when the RTC wakes the system for it. */
static uint64_t alarmd_monotonic_ms(void){
	timespec now;
	if(clock_gettime(CLOCK_BOOTTIME,&now))return 0;
	return (uint64_t)now.tv_sec*1000U+(uint64_t)now.tv_nsec/1000000U;
}

static int alarmd_clock_timer_open(alarmd_service*service){
	int fd;
	if(service->timer_fd>=0)return 0;
	fd=timerfd_create(CLOCK_REALTIME,TFD_NONBLOCK|TFD_CLOEXEC);
	if(fd<0)return errno?:ENOSYS;
	service->timer_fd=fd;
	return 0;
}

static int alarmd_clock_timer_arm(alarmd_service*service){
	struct itimerspec spec;
	time_t now=time(NULL);
	if(service->timer_fd<0)return ENOSYS;
	memset(&spec,0,sizeof(spec));
	spec.it_value.tv_sec=now>0?now+315360000:315360000;
	if(timerfd_settime(service->timer_fd,
		TFD_TIMER_ABSTIME|TFD_TIMER_CANCEL_ON_SET,&spec,NULL)<0)
		return errno?:EIO;
	return 0;
}

static int alarmd_alarms_write(alarmd_service*service,ipcbus_writer*writer){
	ipcbus_write_array_begin(writer);
	for(size_t index=0;index<service->count;index++)
		alarmd_alarm_write(writer,&service->alarms[index]);
	ipcbus_write_array_end(writer);
	return writer->error;
}

static int alarmd_publish_alarms(alarmd_service*service){
	ipcbus_writer writer;
	int r=0;
	if(service->alarms_property<0)return 0;
	ipcbus_writer_init(&writer,NULL,0);
	if(!(r=alarmd_alarms_write(service,&writer))&&
		ipcbus_property_set_writer(service->alarms_property,&writer)<0)
		r=errno?:EIO;
	ipcbus_writer_fini(&writer);
	return r;
}

static int alarmd_create_alarms_property(alarmd_service*service){
	ipcbus_writer writer;
	int r;
	ipcbus_writer_init(&writer,NULL,0);
	r=alarmd_alarms_write(service,&writer);
	if(!r){
		service->alarms_property=ipcbus_create_property_writer(service->bus,
			service->path,"Alarms",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
		if(service->alarms_property<0)r=errno?:EIO;
	}
	ipcbus_writer_fini(&writer);
	return r;
}

static void alarmd_write_capabilities(alarmd_service*service,ipcbus_writer*writer){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"granularity_sec");
	ipcbus_write_int(writer,(int64_t)service->rtc_granularity_sec);
	ipcbus_write_key(writer,"range_min_sec");
	ipcbus_write_int(writer,service->rtc_range_min_sec);
	ipcbus_write_key(writer,"range_max_sec");
	ipcbus_write_int(writer,service->rtc_range_max_sec);
	ipcbus_write_key(writer,"horizon_sec");
	ipcbus_write_int(writer,(int64_t)service->rtc_horizon_sec);
	ipcbus_write_key(writer,"max_alarms");
	ipcbus_write_int(writer,ALARMD_ALARMS);
	ipcbus_write_map_end(writer);
}

static int alarmd_create_capabilities_property(alarmd_service*service){
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	alarmd_write_capabilities(service,&writer);
	if(!writer.error){
		service->capabilities_property=ipcbus_create_property_writer(service->bus,
			service->path,"Capabilities",IPCBUS_PROP_READONLY,&writer,NULL,NULL);
		if(service->capabilities_property<0)writer.error=errno?:EIO;
	}
	int r=writer.error;
	ipcbus_writer_fini(&writer);
	return r;
}

int alarmd_service_refresh_capabilities(alarmd_service*service){
	ipcbus_writer writer;
	int r=0;
	if(!service)return EINVAL;
	if(service->capabilities_property<0)return 0;
	ipcbus_writer_init(&writer,NULL,0);
	alarmd_write_capabilities(service,&writer);
	if(!writer.error&&ipcbus_property_set_writer(service->capabilities_property,&writer)<0)
		r=errno?:EIO;
	if(!r)r=writer.error;
	ipcbus_writer_fini(&writer);
	return r;
}

static bool alarmd_error_is_permanent(int error){
	return error==EOPNOTSUPP||error==ENOSYS||error==EPERM||
		error==EACCES;
}

static void alarmd_service_clear_retry(alarmd_service*service){
	service->retry_ms=0;
	service->retry_delay_ms=0;
	service->last_log_error=0;
}

static void alarmd_alarm_clear_retry(alarmd_alarm*alarm){
	alarm->retry_count=0;
	alarm->retry_delay_ms=0;
	alarm->retry_ms=0;
	alarm->retry_unix_sec=0;
}

static bool alarmd_service_retry_active(const alarmd_service*service){
	uint64_t now;
	if(!service||!service->retry_ms)return false;
	now=alarmd_monotonic_ms();
	return now&&now<service->retry_ms;
}

/*
 * When alarm next needs the system awake after now, or 0: when it is due, or at
 * the end of its backoff until too many deliveries in a row have failed.
 */
static int64_t alarmd_alarm_wake(const alarmd_alarm*alarm,int64_t now){
	if(alarm->unix_sec>now)return alarm->unix_sec;
	if(!alarm->retry_ms||alarm->retry_count>ALARMD_DELIVERY_RETRY_WAKES)return 0;
	return alarm->retry_unix_sec>now?alarm->retry_unix_sec:0;
}

static int64_t alarmd_next_wake(const alarmd_service*service,int64_t now){
	int64_t next=0;
	for(size_t index=0;index<service->count;index++){
		int64_t wake=alarmd_alarm_wake(&service->alarms[index],now);
		if(wake&&(!next||wake<next))next=wake;
	}
	return next;
}

static bool alarmd_before_deadline_with_tolerance(int64_t now,int64_t deadline){
	return now<deadline&&deadline-now>1;
}

static void alarmd_service_permanent_failure(alarmd_service*service,int error){
	if(!service)return;
	if(!service->rtc_permanent){
		service->rtc_permanent=true;
		if(service->last_log_error!=error)
			fprintf(stderr,"alarmd: RTC unavailable, using software timer: %s\n",
				strerror(error));
		service->last_log_error=error;
	}
	service->retry_ms=0;
	service->retry_delay_ms=0;
	service->rtc_need_recover=false;
	service->rtc_need_reprogram=false;
	service->rtc_hw_unknown=false;
	service->rtc_armed=false;
	service->rtc_deadline=0;
	service->rtc_hw_deadline=0;
	service->rtc_horizon_wake_deadline=0;
	service->rtc_due_deadline=0;
	service->rtc_generation=0;
	service->rtc_offset_valid=false;
	service->rtc_software_deadline=service->count?
		service->alarms[0].unix_sec:0;
	if(!service->rtc_disarm_tried&&service->backend&&service->backend->set_alarm){
		service->rtc_disarm_tried=true;
		(void)service->backend->set_alarm(service->backend_opaque,false,0,0,NULL);
	}
}

void alarmd_service_note_transient(alarmd_service*service,int error){
	uint64_t now;
	if(!service||error<=0)return;
	if(alarmd_error_is_permanent(error)){
		alarmd_service_permanent_failure(service,error);
		return;
	}
	if(service->last_log_error!=error){
		fprintf(stderr,"alarmd: transient failure, retrying: %s\n",strerror(error));
		service->last_log_error=error;
	}
	service->rtc_need_reprogram=true;
	service->rtc_offset_valid=false;
	now=alarmd_monotonic_ms();
	if(service->retry_ms&&now&&service->retry_ms>now)return;
	if(!service->retry_delay_ms)service->retry_delay_ms=ALARMD_RETRY_MIN_MS;
	else if(service->retry_delay_ms<ALARMD_RETRY_MAX_MS){
		uint32_t delay=service->retry_delay_ms*2U;
		service->retry_delay_ms=delay>ALARMD_RETRY_MAX_MS?
			ALARMD_RETRY_MAX_MS:delay;
	}
	service->retry_ms=now?now+service->retry_delay_ms:1;
}

/* The alarm stays queued and backs off alone, whatever the error. */
static void alarmd_alarm_delivery_failed(alarmd_alarm*alarm,int error){
	uint64_t now=alarmd_monotonic_ms();
	struct timespec wall;
	if(!alarm->retry_count)fprintf(stderr,"alarmd: cannot deliver alarm %llu, retrying: %s\n",
		(unsigned long long)alarm->id,strerror(error));
	else if(alarm->retry_count==ALARMD_DELIVERY_RETRY_WAKES)
		fprintf(stderr,"alarmd: alarm %llu no longer wakes the system to retry: %s\n",
			(unsigned long long)alarm->id,strerror(error));
	if(alarm->retry_count<UINT_MAX)alarm->retry_count++;
	alarm->retry_delay_ms=alarm->retry_delay_ms?
		MIN(alarm->retry_delay_ms*2U,ALARMD_DELIVERY_RETRY_MAX_MS):ALARMD_RETRY_MIN_MS;
	alarm->retry_ms=now?now+alarm->retry_delay_ms:1;
	/* Without a valid wall clock time the retry still runs while the system is awake. */
	if(clock_gettime(CLOCK_REALTIME,&wall)||__builtin_add_overflow((int64_t)wall.tv_sec,
		(int64_t)(wall.tv_nsec/1000000+alarm->retry_delay_ms)/1000+1,&alarm->retry_unix_sec))
		alarm->retry_unix_sec=0;
}

static void alarmd_service_tick_done(alarmd_service*service,int tick_r){
	if(tick_r>0)alarmd_service_note_transient(service,tick_r);
	else if(tick_r<0)alarmd_service_note_transient(service,errno?:EIO);
	/* A tick during the backoff left the RTC alone, so the retry that programs it is still needed. */
	else if(!service->rtc_need_reprogram||!alarmd_service_retry_active(service))
		alarmd_service_clear_retry(service);
}

void alarmd_service_request_recover(alarmd_service*service){
	uint64_t now;
	if(!service||service->rtc_permanent)return;
	service->rtc_need_recover=true;
	now=alarmd_monotonic_ms();
	service->retry_ms=now?now:1;
}

static alarmd_alarm*alarmd_find(alarmd_service*service,uint64_t id){
	for(size_t index=0;index<service->count;index++)
		if(service->alarms[index].id==id)return &service->alarms[index];
	return NULL;
}

static int alarmd_read_alarm_request(ipcbus_view value,alarmd_alarm*alarm,int64_t now){
	memset(alarm,0,sizeof(*alarm));
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return EINVAL;
	for(size_t index=0;index<ipcbus_view_count(value);index++){
		const char*key=ipcbus_view_key_at(value,index,NULL);
		if(!key||(strcmp(key,"name")&&strcmp(key,"label")&&strcmp(key,"unix_sec")))
			return EINVAL;
	}
	ipcbus_view name=ipcbus_view_get(value,"name");
	const char*text=ipcbus_view_string(name,NULL);
	size_t length;
	(void)ipcbus_view_string(name,&length);
	if(!text||!length||length>ALARMD_NAME_MAX||memchr(text,0,length))return EINVAL;
	memcpy(alarm->name,text,length),alarm->name[length]=0;
	text=ipcbus_view_string(ipcbus_view_get(value,"label"),&length);
	if(text&&(length>ALARMD_LABEL_MAX||memchr(text,0,length)))return EINVAL;
	if(text)memcpy(alarm->label,text,length),alarm->label[length]=0;
	if(!ipcbus_view_int(ipcbus_view_get(value,"unix_sec"),&alarm->unix_sec))return EINVAL;
	if(alarm->unix_sec<=now)return EINVAL;
	if(alarm->unix_sec>ALARMD_RTC_MAX_SEC)return ERANGE;
	return alarmd_alarm_validate(alarm);
}

static void alarmd_remove(alarmd_service*service,size_t index){
	memmove(&service->alarms[index],&service->alarms[index+1],
		(service->count-index-1)*sizeof(*service->alarms));
	service->count--;
}

static int alarmd_fire_index(
	alarmd_service*service,size_t index,bool*commit_failed
){
	alarmd_alarm fired=service->alarms[index];
	bool published=false;
	int r=0;
	if(!fired.sent){
		r=alarmd_send_event(service,&fired);
		if(r){
			if(commit_failed)*commit_failed=false;
			return r;
		}
	}
	alarmd_remove(service,index);
	r=alarmd_commit_state(service,&published);
	if(r){
		fired.sent=r==ENOSPC;
		if(!published)alarmd_insert_sorted(service,fired);
		if(commit_failed)*commit_failed=true;
		return r;
	}
	r=alarmd_publish_alarms(service);
	if(commit_failed)*commit_failed=r!=0;
	return r;
}

/*
 * Deliver every alarm due at now. One whose last delivery failed waits for its
 * backoff, whatever caused this call; it holds up no other alarm. All use the
 * same bus and storage, so a delivery that works ends every backoff on purpose.
 * Returns an error only for one that stops the service.
 */
static int alarmd_fire_due(alarmd_service*service,int64_t now){
	uint64_t mono=alarmd_monotonic_ms();
	size_t index=0;
	while(index<service->count&&now>=service->alarms[index].unix_sec){
		alarmd_alarm*alarm=&service->alarms[index];
		uint64_t id=alarm->id;
		bool commit_failed=false;
		int r;
		if(alarm->retry_ms>mono){
			index++;
			continue;
		}
		if(!(r=alarmd_fire_index(service,index,&commit_failed))){
			for(index=0;index<service->count;index++)
				alarmd_alarm_clear_retry(&service->alarms[index]);
			index=0;
			continue;
		}
		if(commit_failed&&r!=ENOSPC){
			alarmd_service_report_error(service,r);
			return r;
		}
		if((alarm=alarmd_find(service,id))){
			alarmd_alarm_delivery_failed(alarm,r);
			index=(size_t)(alarm-service->alarms)+1;
		}
	}
	return 0;
}

static int alarmd_rtc_offset(
	alarmd_service*service,int64_t now,int64_t*rtc_now,int64_t*offset
){
	int64_t current,candidate,delta;
	int r;
	*rtc_now=now,*offset=0;
	if(!service->backend->read_time)return 0;
	if((r=service->backend->read_time(service->backend_opaque,&current)))return r;
	if(__builtin_sub_overflow(current,now,&candidate))return ERANGE;
	delta=candidate-service->rtc_offset;
	if(delta<0)delta=-delta;
	if(!service->rtc_offset_valid||delta>1){
		service->rtc_offset=candidate;
		service->rtc_offset_valid=true;
	}
	*rtc_now=current,*offset=service->rtc_offset;
	return 0;
}

typedef struct alarmd_rtc_cache{
	bool armed;
	bool need_reprogram;
	bool hw_unknown;
	int64_t deadline;
	int64_t hw_deadline;
	int64_t offset;
	bool offset_valid;
	uint64_t generation;
}alarmd_rtc_cache;

static void alarmd_rtc_save(alarmd_service*service,alarmd_rtc_cache*cache){
	cache->armed=service->rtc_armed;
	cache->need_reprogram=service->rtc_need_reprogram;
	cache->hw_unknown=service->rtc_hw_unknown;
	cache->deadline=service->rtc_deadline;
	cache->hw_deadline=service->rtc_hw_deadline;
	cache->offset=service->rtc_offset;
	cache->offset_valid=service->rtc_offset_valid;
	cache->generation=service->rtc_generation;
}

static void alarmd_rtc_restore(alarmd_service*service,const alarmd_rtc_cache*cache){
	service->rtc_armed=cache->armed;
	service->rtc_need_reprogram=cache->need_reprogram;
	service->rtc_hw_unknown=cache->hw_unknown;
	service->rtc_deadline=cache->deadline;
	service->rtc_hw_deadline=cache->hw_deadline;
	service->rtc_offset=cache->offset;
	service->rtc_offset_valid=cache->offset_valid;
	service->rtc_generation=cache->generation;
}

static bool alarmd_cache_in_queue(
	alarmd_service*service,const alarmd_rtc_cache*cache
){
	int64_t now;
	if(!cache->armed||cache->hw_unknown)return false;
	if(alarmd_now_unix(&now))now=0;
	if(cache->deadline<=now)return false;
	for(size_t index=0;index<service->count;index++)
		if(service->alarms[index].unix_sec==cache->deadline||
			alarmd_alarm_wake(&service->alarms[index],now)==cache->deadline)return true;
	return false;
}

static void alarmd_rtc_unknown(alarmd_service*service){
	service->rtc_armed=false;
	service->rtc_need_reprogram=true;
	service->rtc_hw_unknown=true;
	service->rtc_deadline=0;
	service->rtc_hw_deadline=0;
	service->rtc_generation=0;
}

static void alarmd_rtc_disarmed(alarmd_service*service){
	service->rtc_armed=false;
	service->rtc_need_reprogram=true;
	service->rtc_hw_unknown=false;
	service->rtc_deadline=0;
	service->rtc_hw_deadline=0;
	service->rtc_generation=0;
}

static void alarmd_rtc_clear(alarmd_service*service){
	service->rtc_armed=false;
	service->rtc_need_reprogram=false;
	service->rtc_hw_unknown=false;
	service->rtc_deadline=0;
	service->rtc_hw_deadline=0;
	service->rtc_generation=0;
}

static int alarmd_rollback(
	alarmd_service*service,const alarmd_rtc_cache*old,int original_error
){
	int first=0,r;
	if(alarmd_cache_in_queue(service,old)){
		r=service->backend->set_alarm(service->backend_opaque,true,
			old->hw_deadline,old->generation,NULL);
		if(!r){
			alarmd_rtc_restore(service,old);
			service->rtc_need_reprogram=true;
			if(original_error&&!alarmd_error_is_permanent(original_error))
				alarmd_service_note_transient(service,original_error);
			return original_error;
		}
		if(alarmd_error_is_permanent(r)){
			alarmd_service_permanent_failure(service,r);
			return original_error?:r;
		}
		first=r;
	}
	r=service->backend->set_alarm(service->backend_opaque,false,0,0,NULL);
	if(r){
		alarmd_rtc_unknown(service);
		if(!first)first=r;
		if(alarmd_error_is_permanent(first))
			alarmd_service_permanent_failure(service,first);
		else alarmd_service_note_transient(service,first);
		return original_error?:first;
	}
	alarmd_rtc_disarmed(service);
	if(first)alarmd_service_note_transient(service,first);
	else if(original_error&&!alarmd_error_is_permanent(original_error))
		alarmd_service_note_transient(service,original_error);
	return original_error?:first;
}

static int alarmd_reprogram(alarmd_service*service){
	alarmd_rtc_cache old;
	int64_t now,rtc_now,offset,hardware=0,deadline=0,after=0;
	uint64_t generation=0,applied=0;
	bool software=false,horizon_wake=false;
	int r;
	alarmd_rtc_save(service,&old);
	if(service->rtc_permanent){
		service->rtc_software_deadline=service->count?
			service->alarms[0].unix_sec:0;
		service->rtc_need_reprogram=false;
		return 0;
	}
	if(!service->backend||!service->backend->set_alarm)return ENODEV;
	service->rtc_due_deadline=0;
	service->rtc_software_deadline=0;
	service->rtc_horizon_wake_deadline=0;
	if(service->count){
		if((r=alarmd_now_unix(&now)))return alarmd_rollback(service,&old,r);
		if((r=alarmd_rtc_offset(service,now,&rtc_now,&offset))){
			if(alarmd_error_is_permanent(r)){
				alarmd_service_permanent_failure(service,r);
				return 0;
			}
			return alarmd_rollback(service,&old,r);
		}
		if((deadline=alarmd_next_wake(service,now)))do{
			if(__builtin_add_overflow(deadline,offset,&hardware)){
				software=true;
				break;
			}
			if(service->rtc_granularity_sec>1){
				uint64_t granularity=service->rtc_granularity_sec;
				uint64_t remainder=hardware<0?0:(uint64_t)hardware%granularity;
				if(remainder&&__builtin_add_overflow(hardware,
					(int64_t)(granularity-remainder),&hardware)){
					software=true;
					break;
				}
			}
			if(hardware<service->rtc_range_min_sec||
				hardware>service->rtc_range_max_sec){
				software=true;
				break;
			}
			if(service->rtc_horizon_sec&&hardware>rtc_now){
				int64_t horizon_limit;
				if(__builtin_add_overflow(rtc_now,
					(int64_t)service->rtc_horizon_sec,&horizon_limit)){
					software=true;
					break;
				}
				if(hardware>horizon_limit){
					hardware=horizon_limit;
					if(service->rtc_granularity_sec>1){
						uint64_t granularity=service->rtc_granularity_sec;
						uint64_t remainder=hardware<0?0:
							(uint64_t)hardware%granularity;
						hardware-=(int64_t)remainder;
					}
					if(hardware<=rtc_now||
						__builtin_sub_overflow(hardware,offset,
							&service->rtc_horizon_wake_deadline)){
						software=true;
						break;
					}
					horizon_wake=true;
				}
				if(hardware<service->rtc_range_min_sec||
					hardware>service->rtc_range_max_sec){
					service->rtc_horizon_wake_deadline=0;
					software=true;
					break;
				}
			}
			if(hardware<=rtc_now){
				service->rtc_horizon_wake_deadline=0;
				software=true;
				break;
			}
			generation=service->arm_generation+1;
			if(!generation||generation>INT64_MAX)generation=1;
			service->arm_generation=generation;
		}while(0);
	}
	if(software||!deadline){
		r=service->backend->set_alarm(service->backend_opaque,false,0,0,NULL);
		if(r){
			if(alarmd_error_is_permanent(r)){
				alarmd_service_permanent_failure(service,r);
				return 0;
			}
			return alarmd_rollback(service,&old,r);
		}
		alarmd_rtc_clear(service);
		if(software){
			service->rtc_software_deadline=deadline;
		}
		return 0;
	}
	r=service->backend->set_alarm(service->backend_opaque,false,0,0,NULL);
	if(r){
		if(alarmd_error_is_permanent(r)){
			alarmd_service_permanent_failure(service,r);
			return 0;
		}
		return alarmd_rollback(service,&old,r);
	}
	r=service->backend->set_alarm(service->backend_opaque,true,hardware,
		generation,&applied);
	if((r==EINVAL||r==ERANGE)&&service->backend->read_time){
		int64_t retry_now=0;
		int retry_r=service->backend->read_time(service->backend_opaque,&retry_now);
		if(!retry_r&&retry_now>=hardware){
			alarmd_rtc_clear(service);
			service->rtc_software_deadline=deadline;
			if(horizon_wake)service->rtc_need_reprogram=true;
			return 0;
		}
		if(!retry_r)r=service->backend->set_alarm(service->backend_opaque,true,
			hardware,generation,&applied);
	}
	if(r){
		if(alarmd_error_is_permanent(r)){
			alarmd_service_permanent_failure(service,r);
			return 0;
		}
		return alarmd_rollback(service,&old,r);
	}
	service->rtc_armed=true;
	service->rtc_need_reprogram=false;
	service->rtc_hw_unknown=false;
	service->rtc_deadline=deadline;
	service->rtc_hw_deadline=hardware;
	service->rtc_generation=applied?:generation;
	if(service->backend->read_time){
		r=service->backend->read_time(service->backend_opaque,&after);
		if(r)alarmd_service_note_transient(service,r);
		else if(hardware<=after){
			service->rtc_due_deadline=deadline;
			if(horizon_wake)service->rtc_need_reprogram=true;
		}
	}
	return 0;
}

static int alarmd_restore_earliest(alarmd_service*service,int original_error){
	int restore_error=alarmd_reprogram(service);
	if(restore_error){
		alarmd_service_note_transient(service,restore_error);
		/* This left the RTC off with alarms queued: repair it at once, and back off only if that fails. */
		if(!service->rtc_permanent&&!service->rtc_armed)service->retry_ms=alarmd_monotonic_ms()?:1;
	}
	return restore_error?:original_error;
}

static int32_t alarmd_on_set(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	alarmd_service*service=userdata;
	alarmd_alarm alarm;
	ipcbus_writer writer;
	int r;
	(void)bus;
	if(message->uid)return alarmd_reply_error(call,EACCES);
	if(ipcbus_view_type(message->value)!=IPCBUS_TYPE_MAP){
		return alarmd_reply_error(call,EINVAL);
	}
	int64_t now;
	if((r=alarmd_now_unix(&now)))return alarmd_reply_error(call,r);
	if((r=alarmd_read_alarm_request(message->value,&alarm,now)))
		return alarmd_reply_error(call,r);
	alarm.owner_uid=message->uid;
	if((r=alarmd_set(service,&alarm,now)))return alarmd_reply_error(call,r);
	ipcbus_writer_init(&writer,NULL,0);
	alarmd_alarm_write(&writer,&alarm);
	return alarmd_reply_writer(call,&writer);
}

static int32_t alarmd_on_cancel(int bus,ipcbus_call*call,const ipcbus_message*message,void*userdata){
	alarmd_service*service=userdata;
	int64_t id;
	int r;
	(void)bus;
	if(message->uid)return alarmd_reply_error(call,EACCES);
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"id"),&id)||id<=0)
		return alarmd_reply_error(call,EINVAL);
	if((r=alarmd_service_cancel(service,(uint64_t)id)))return alarmd_reply_error(call,r);
	ipcbus_writer writer;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"id");ipcbus_write_int(&writer,id);
	ipcbus_write_map_end(&writer);
	return alarmd_reply_writer(call,&writer);
}

int alarmd_service_init(alarmd_service*service,const alarmd_service_config*config){
	if(!service||!config||!config->path||config->path[0]!='/')return EINVAL;
	memset(service,0,sizeof(*service));
	uint64_t boot_nonce;
	if(getentropy(&boot_nonce,sizeof(boot_nonce)))return errno?:EIO;
	boot_nonce&=(UINT64_C(1)<<62)-1U;
	service->arm_generation=boot_nonce?boot_nonce:1;
	service->path=config->path;
	service->backend=config->backend;
	service->backend_opaque=config->backend_opaque;
	service->state_path=config->state_path;
	service->bus=-1,service->events=-1;
	service->set_method=-1,service->cancel_method=-1;
	service->alarms_property=-1,service->capabilities_property=-1;
	service->timer_fd=-1;
	service->rtc_granularity_sec=1;
	service->rtc_range_min_sec=0;
	service->rtc_range_max_sec=ALARMD_RTC_MAX_SEC;
	service->rtc_horizon_sec=0;
	service->next_id=1;
	return 0;
}

/* Production storage is a provisioned ext volume. The root tmpfs can
 * contain the same directory name before the volume is mounted. */
static int alarmd_check_volume(int fd){
	struct statfs fs;
	if(fstatfs(fd,&fs))return errno;
	if(fs.f_type!=0xef53)return ENODEV; /* ext filesystem magic */
	return fs.f_flags&ST_RDONLY?EROFS:0;
}

static int alarmd_private_dir(int fd){
	struct stat st;
	if(fstat(fd,&st))return errno;
	if(st.st_uid||(st.st_mode&0022))return EACCES;
	if((st.st_mode&07777)==0700)return 0;
	if(fchmod(fd,0700)||fsync(fd))return errno;
	return 0;
}

static int alarmd_prepare_storage(void){
	int parent=open(ALARMD_STATE_MOUNT,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(parent<0)return errno==ENOENT?ENODEV:errno;
	int r=alarmd_check_volume(parent);
	struct stat st;
	if(!r&&fstat(parent,&st))r=errno;
	if(!r&&(st.st_uid||(st.st_mode&0022)))r=EACCES;
	int shared=-1;
	if(!r&&mkdirat(parent,"auxiliaryos",0700)&&errno!=EEXIST)r=errno;
	if(!r){
		shared=openat(parent,"auxiliaryos",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		if(shared<0)r=errno;
		else{
			r=alarmd_check_volume(shared);
			if(!r)r=alarmd_private_dir(shared);
		}
	}
	if(!r&&mkdirat(shared,"alarmd",0700)&&errno!=EEXIST)r=errno;
	if(!r){
		int dir=openat(shared,"alarmd",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
		if(dir<0)r=errno;
		else{
			r=alarmd_check_volume(dir);
			if(!r)r=alarmd_private_dir(dir);
			if(!r&&fsync(dir))r=errno;
			close(dir);
		}
	}
	if(shared>=0){
		if(!r&&fsync(shared))r=errno;
		close(shared);
	}
	if(!r&&fsync(parent))r=errno;
	close(parent);
	return r;
}

static int alarmd_open_state_dir(const char*path,int*out,const char**name){
	const char*slash=path?strrchr(path,'/'):NULL;
	char parent[1024];
	if(!slash||slash==path||!*++slash||!strcmp(slash,".")||!strcmp(slash,".."))return EINVAL;
	size_t len=(size_t)(slash-path)-1;
	if(len>=sizeof(parent))return ENAMETOOLONG;
	memcpy(parent,path,len);
	parent[len]=0;
	int dir=open(parent,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
	if(dir<0)return errno;
	int r=0;
	if(!strcmp(path,ALARMD_STATE_PATH))r=alarmd_check_volume(dir);
	if(!r)r=alarmd_private_dir(dir);
	if(r){close(dir);return r;}
	*out=dir;
	*name=slash;
	return 0;
}

int alarmd_service_clear_state(const char*path){
	int dir;
	const char*name;
	int r=alarmd_open_state_dir(path,&dir,&name);
	if(r)return r==ENOENT?0:r;
	if(unlinkat(dir,name,0))r=errno==ENOENT?0:errno;
	else if(fsync(dir))r=errno;
	close(dir);
	return r;
}

static int alarmd_save_state(alarmd_service*service,const char*path,bool*published){
	if(!service)return EINVAL;
	int dir,fd=-1;
	const char*name;
	int r=alarmd_open_state_dir(path,&dir,&name);
	if(r)return r;
	char temp[40];
	for(unsigned attempt=0;attempt<8;attempt++){
		uint64_t nonce;
		if(getentropy(&nonce,sizeof(nonce))){r=errno;goto out;}
		snprintf(temp,sizeof(temp),".alarmd-%016llx.tmp",(unsigned long long)nonce);
		fd=openat(dir,temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
		if(fd>=0)break;
		if(errno!=EEXIST){r=errno;goto out;}
	}
	if(fd<0){r=EEXIST;goto out;}
	FILE*file=fdopen(fd,"w");
	if(!file){r=errno?:EIO;close(fd);goto discard;}
	if(fprintf(file,"ALARM1 %zu %llu %llu\n",service->count,
		(unsigned long long)service->next_id,(unsigned long long)service->sequence)<0)r=errno?:EIO;
	for(size_t index=0;index<service->count;index++){
		alarmd_alarm*alarm=&service->alarms[index];
		if(!r&&fprintf(file,"%llu %llu %lld %lld %llu\t%s\t%s\n",
			(unsigned long long)alarm->id,(unsigned long long)alarm->owner_uid,
			(long long)alarm->unix_sec,(long long)alarm->created_unix_sec,
			(unsigned long long)alarm->sequence,alarm->name,alarm->label)<0)r=errno?:EIO;
	}
	if(!r&&(fflush(file)||ferror(file)))r=errno?:EIO;
	if(!r&&fsync(fd))r=errno?:EIO;
	if(fclose(file)&&!r)r=errno?:EIO;
	if(!r&&renameat(dir,temp,dir,name))r=errno?:EIO;
	if(!r){
		/* A failed directory sync cannot undo a visible rename. */
		*published=true;
		if(fsync(dir))r=errno?:EIO;
		goto out;
	}
discard:
	unlinkat(dir,temp,0);
out:
	close(dir);
	return r;
}

int alarmd_service_save_state(alarmd_service*service,const char*path){
	bool published=false;
	return alarmd_save_state(service,path,&published);
}

static int alarmd_state_line(FILE*file,char*line,size_t capacity){
	for(size_t index=0;index<capacity;index++){
		int byte=fgetc(file);
		if(byte==EOF)return ferror(file)?errno?:EIO:EBADMSG;
		if(byte=='\n'){line[index]=0;return 0;}
		if(!byte)return EBADMSG;
		line[index]=(char)byte;
	}
	return EBADMSG;
}

static bool alarmd_state_number(char**cursor,uint64_t*number,char separator){
	char*end;
	if(**cursor<'0'||**cursor>'9')return false;
	errno=0;
	*number=strtoull(*cursor,&end,10);
	if(errno==ERANGE||*number>INT64_MAX||*end!=separator)return false;
	*cursor=end+(separator!=0);
	return true;
}

int alarmd_service_load_state(alarmd_service*service,const char*path){
	if(!service||!path)return EINVAL;
	int dir;
	const char*name;
	int r=alarmd_open_state_dir(path,&dir,&name);
	if(r)return r;
	int fd=openat(dir,name,O_RDONLY|O_CLOEXEC|O_NONBLOCK|O_NOFOLLOW);
	r=fd<0?errno:0;
	close(dir);
	if(r)return r==ELOOP?EBADMSG:r;
	struct stat st;
	if(fstat(fd,&st)){int r=errno?:EIO;close(fd);return r;}
	if(!S_ISREG(st.st_mode)){close(fd);return EBADMSG;}
	if(st.st_uid||(st.st_mode&0022)||st.st_nlink!=1){close(fd);return EACCES;}
	if((st.st_mode&07777)!=0600&&(fchmod(fd,0600)||fsync(fd))){
		r=errno;close(fd);return r;
	}
	if(st.st_size>(off_t)((ALARMD_ALARMS+1)*512U)){close(fd);return EFBIG;}
	FILE*file=fdopen(fd,"r");
	if(!file){int r=errno?:EIO;close(fd);return r;}
	char buffer[512],*cursor=buffer+7;
	uint64_t count,next_id,sequence;
	alarmd_alarm*alarms=NULL;
	int result=alarmd_state_line(file,buffer,sizeof(buffer));
	if(result)goto out;
	result=EBADMSG;
	if(strncmp(buffer,"ALARM1 ",7)||
		!alarmd_state_number(&cursor,&count,' ')||count>ALARMD_ALARMS||
		!alarmd_state_number(&cursor,&next_id,' ')||!next_id||
		!alarmd_state_number(&cursor,&sequence,0))goto out;
	if(count&&!(alarms=calloc((size_t)count,sizeof(*alarms)))){result=ENOMEM;goto out;}
	for(size_t index=0;index<count;index++){
		alarmd_alarm*alarm=&alarms[index];
		uint64_t deadline;
		char *end,*tab;
		result=alarmd_state_line(file,buffer,sizeof(buffer));
		if(result)goto out;
		result=EBADMSG;
		cursor=buffer;
		if(!alarmd_state_number(&cursor,&alarm->id,' ')||!alarm->id||alarm->id>=next_id||
			!alarmd_state_number(&cursor,&alarm->owner_uid,' ')||
			!alarmd_state_number(&cursor,&deadline,' ')||!deadline||deadline>ALARMD_RTC_MAX_SEC)goto out;
		alarm->unix_sec=(int64_t)deadline;
		errno=0;
		alarm->created_unix_sec=strtoll(cursor,&end,10);
		if(errno==ERANGE||end==cursor||*end!=' ')goto out;
		cursor=end+1;
		if(!alarmd_state_number(&cursor,&alarm->sequence,'\t')||
			!alarm->sequence||alarm->sequence>sequence)goto out;
		tab=strchr(cursor,'\t');
		if(!tab)goto out;
		*tab++=0;
		if(strlen(cursor)>ALARMD_NAME_MAX||strlen(tab)>ALARMD_LABEL_MAX)goto out;
		memcpy(alarm->name,cursor,strlen(cursor)+1);
		memcpy(alarm->label,tab,strlen(tab)+1);
		if(alarmd_alarm_validate(alarm))goto out;
		if(index&&(alarm->unix_sec<alarms[index-1].unix_sec||
			(alarm->unix_sec==alarms[index-1].unix_sec&&alarm->sequence<=alarms[index-1].sequence)))goto out;
		for(size_t previous=0;previous<index;previous++)
			if(alarm->id==alarms[previous].id||alarm->sequence==alarms[previous].sequence)goto out;
	}
	result=EBADMSG;
	if(fgetc(file)!=EOF)goto out;
	if(ferror(file)){result=errno?:EIO;goto out;}
	free(service->alarms);
	service->alarms=alarms;service->count=count;
	service->next_id=next_id;service->sequence=sequence;
	service->rtc_armed=false;
	service->rtc_need_reprogram=false;
	service->rtc_hw_unknown=false;
	service->rtc_deadline=0;
	service->rtc_hw_deadline=0;
	service->rtc_software_deadline=0;
	service->rtc_horizon_wake_deadline=0;
	service->rtc_due_deadline=0;
	service->rtc_offset=0;
	service->rtc_offset_valid=false;
	service->rtc_generation=0;
	service->rtc_need_recover=false;
	service->retry_ms=0;
	service->retry_delay_ms=0;
	service->last_log_error=0;
	service->rtc_permanent=false;
	service->rtc_disarm_tried=false;
	alarms=NULL;
	result=0;
out:
	free(alarms);
	fclose(file);
	return result;
}

int alarmd_service_clock_changed(alarmd_service*service){
	if(!service)return EINVAL;
	alarmd_service_clear_retry(service);
	/* The wall clock time of each backoff is stale: try now, still as the same failure. */
	for(size_t index=0;index<service->count;index++)service->alarms[index].retry_ms=0;
	service->rtc_offset_valid=false;
	service->rtc_need_reprogram=true;
	return alarmd_service_tick(service);
}

int alarmd_service_consume_error(alarmd_service*service){
	if(!service)return EINVAL;
	int error=service->pending_error;
	service->pending_error=0;
	return error;
}

static int alarmd_quarantine_state(const char*path){
	int dir;
	const char*name;
	char bad[256];
	int r=alarmd_open_state_dir(path,&dir,&name);
	if(r)return r;
	if(snprintf(bad,sizeof(bad),"%s.bad",name)>=(int)sizeof(bad))r=ENAMETOOLONG;
	else if(renameat(dir,name,dir,bad))r=errno;
	else if(fsync(dir))r=errno;
	close(dir);
	return r;
}

static void alarmd_close_bus(alarmd_service*service){
	if(service->bus>=0)ipcbus_destroy(service->bus);
	service->bus=-1;
	service->events=-1;
	service->set_method=-1;
	service->cancel_method=-1;
	service->alarms_property=-1;
	service->capabilities_property=-1;
}

static int alarmd_service_start(alarmd_service*service,const char*rtc_path){
	if(!service||service->bus>=0)return service?EEXIST:EINVAL;
	int r;
	service->storage_error=false;
	if(service->state_path&&!strcmp(service->state_path,ALARMD_STATE_PATH)&&
		(r=alarmd_prepare_storage())){
		service->storage_error=true;
		return r;
	}
	r=service->state_path?alarmd_service_load_state(service,service->state_path):0;
	if(r==EBADMSG||r==EFBIG){
		fprintf(stderr,"alarmd: invalid state: %s\n",strerror(r));
		r=alarmd_quarantine_state(service->state_path);
		if(r)return r;
	}else if(r&&r!=ENOENT)return r;
	if(rtc_path&&(r=alarmd_rtc_open(service,rtc_path)))return r;
	if(!alarmd_clock_timer_open(service)&&alarmd_clock_timer_arm(service)){
		close(service->timer_fd);
		service->timer_fd=-1;
	}
	if((service->bus=ipcbus_create())<0){r=errno?:EIO;goto fail;}
	if(ipcbus_set_mode(service->bus,0600)<0){r=errno?:EIO;goto fail;}
	if((service->set_method=ipcbus_create_method(service->bus,service->path,
		"Set",alarmd_on_set,service))<0){r=errno?:EIO;goto fail;}
	if((service->cancel_method=ipcbus_create_method(service->bus,service->path,
		"Cancel",alarmd_on_cancel,service))<0){r=errno?:EIO;goto fail;}
	if((r=alarmd_create_alarms_property(service)))goto fail;
	if(ipcbus_set_mode(service->bus,0400)<0){r=errno?:EIO;goto fail;}
	if((service->events=ipcbus_create_channel(service->bus,service->path,
		"Events"))<0){r=errno?:EIO;goto fail;}
	if(ipcbus_set_mode(service->bus,0444)<0){r=errno?:EIO;goto fail;}
	if((r=alarmd_create_capabilities_property(service)))goto fail;
	if((r=alarmd_service_tick(service))){
		if(service->pending_error)goto fail;
		alarmd_service_note_transient(service,r);
	}
	if((r=alarmd_service_ready()))goto fail;
	service->running=true;
	return 0;
fail:
	alarmd_close_bus(service);
	if(service->timer_fd>=0){close(service->timer_fd);service->timer_fd=-1;}
	return r;
}

int alarmd_service_open(alarmd_service*service){
	return alarmd_service_start(service,NULL);
}

int alarmd_service_open_rtc(alarmd_service*service,const char*rtc_path){
	if(!rtc_path)return EINVAL;
	return alarmd_service_start(service,rtc_path);
}

int alarmd_service_list(alarmd_service*service,alarmd_alarm*alarms,size_t capacity,size_t*count){
	if(!service||!count||(capacity&&!alarms))return EINVAL;
	*count=service->count<capacity?service->count:capacity;
	if(alarms)memcpy(alarms,service->alarms,*count*sizeof(*alarms));
	return 0;
}

int alarmd_service_cancel(alarmd_service*service,uint64_t id){
	if(!service)return EINVAL;
	alarmd_alarm*alarm=alarmd_find(service,id);
	if(!alarm)return ENOENT;
	size_t index=(size_t)(alarm-service->alarms);
	alarmd_alarm cancelled=*alarm;
	alarmd_remove(service,index);
	int r=alarmd_reprogram(service);
	bool published=false;
	if(r||(r=alarmd_commit_state(service,&published))){
		if(published){
			(void)alarmd_publish_alarms(service);
			return alarmd_service_report_error(service,r);
		}
		alarmd_insert_sorted(service,cancelled);
		return alarmd_restore_earliest(service,r);
	}
	if((r=alarmd_publish_alarms(service)))return alarmd_service_report_error(service,r);
	return 0;
}

int alarmd_service_set(alarmd_service*service,const alarmd_alarm*alarm){
	int r=0;
	if(!service||!alarm||(r=alarmd_alarm_validate(alarm)))return r?:EINVAL;
	int64_t now;
	if((r=alarmd_now_unix(&now)))return r;
	alarmd_alarm copy=*alarm;
	return alarmd_set(service,&copy,now);
}

static int alarmd_set(alarmd_service*service,alarmd_alarm*alarm,int64_t now){
	if(alarm->unix_sec<=now)return EINVAL;
	if(alarm->unix_sec>ALARMD_RTC_MAX_SEC||
		alarm->unix_sec<service->rtc_range_min_sec||
		alarm->unix_sec>service->rtc_range_max_sec)return ERANGE;
	alarmd_service_clear_retry(service);
	int r=alarmd_append(service,alarm,now);
	if(r)return r;
	bool published=false;
	if((r=alarmd_reprogram(service))||(r=alarmd_commit_state(service,&published))){
		if(published){
			(void)alarmd_publish_alarms(service);
			return alarmd_service_report_error(service,r);
		}
		(void)alarmd_remove_id(service,alarm->id);
		service->next_id--;
		service->sequence--;
		return alarmd_restore_earliest(service,r);
	}
	if((r=alarmd_publish_alarms(service)))return alarmd_service_report_error(service,r);
	return 0;
}

static int alarmd_send_event(alarmd_service*service,const alarmd_alarm*alarm){
	ipcbus_writer writer;
	if(service->events<0)return ENOTCONN;
	ipcbus_writer_init(&writer,NULL,0);
	alarmd_alarm_write(&writer,alarm);
	int r=writer.error?writer.error:(ipcbus_send_channel_writer(service->events,&writer)<0?(errno?:EIO):0);
	ipcbus_writer_fini(&writer);
	return r;
}

int alarmd_service_tick(alarmd_service*service){
	if(!service||service->bus<0)return EINVAL;
	bool rtc_waiting=alarmd_service_retry_active(service);
	bool backend_ok=true;
	int backend_r=0;
	bool enabled=false,pending=false;
	int64_t backend_time=0;
	if(service->rtc_permanent){
		backend_ok=false;
	}else if(!service->backend||!service->backend->read_alarm){
		if(service->count)return ENODEV;
		backend_ok=false;
	}else if((backend_r=service->backend->read_alarm(service->backend_opaque,
		&enabled,&pending,&backend_time))){
		backend_ok=false;
		if(alarmd_error_is_permanent(backend_r)){
			alarmd_service_permanent_failure(service,backend_r);
			backend_r=0;
		}
	}
	int64_t now;
	int now_r=alarmd_now_unix(&now);
	if(now_r)return now_r;
	if(service->rtc_horizon_wake_deadline&&
		now>=service->rtc_horizon_wake_deadline){
		service->rtc_horizon_wake_deadline=0;
		service->rtc_need_reprogram=true;
	}
	int first_error=0;
	for(unsigned pass=0;pass<ALARMD_ALARMS+2;pass++){
		int event_r=alarmd_fire_due(service,now);
		if(event_r)return first_error?:event_r;
		service->rtc_due_deadline=0;
		if(!service->count){
			if(!rtc_waiting&&backend_ok&&(enabled||pending||service->rtc_armed||
				service->rtc_need_reprogram)){
				int r=alarmd_reprogram(service);
				if(r){
					if(alarmd_error_is_permanent(r))
						alarmd_service_permanent_failure(service,r);
					else{
						alarmd_service_note_transient(service,r);
						if(!first_error)first_error=r;
					}
				}
			}
			if(!service->count)service->rtc_software_deadline=0;
			if(!first_error&&backend_r)first_error=backend_r;
			return first_error;
		}
		int64_t wake=alarmd_next_wake(service,now);
		if(!backend_ok){
			if(!rtc_waiting&&service->count&&backend_r&&!service->rtc_permanent){
				int repair=alarmd_reprogram(service);
				if(repair)alarmd_service_note_transient(service,repair);
			}
			service->rtc_software_deadline=wake;
			if(!first_error&&backend_r)first_error=backend_r;
			return first_error;
		}
		bool software=!service->rtc_need_reprogram&&
			service->rtc_software_deadline==wake&&(wake||(!service->rtc_armed&&!enabled));
		if(!software&&(!service->rtc_armed||
			service->rtc_deadline!=wake||
			service->rtc_need_reprogram||!enabled||
			backend_time!=service->rtc_hw_deadline)){
			if(rtc_waiting){
				if(!first_error&&backend_r)first_error=backend_r;
				return first_error;
			}
			int r=alarmd_reprogram(service);
			if(r){
				if(alarmd_error_is_permanent(r)){
					alarmd_service_permanent_failure(service,r);
					backend_ok=false;
					service->rtc_software_deadline=wake;
				}else{
					alarmd_service_note_transient(service,r);
					if(!first_error)first_error=r;
					return first_error;
				}
			}
		}
		if(service->rtc_due_deadline)continue;
		if(!first_error&&backend_r)first_error=backend_r;
		return first_error;
	}
	return first_error;
}

int alarmd_service_alarm_event(alarmd_service*service,int64_t unix_sec,
	uint64_t generation){
	int64_t deadline;
	int r;
	if(!service||service->bus<0)return EINVAL;
	if(!generation||generation!=service->rtc_generation||
		!service->rtc_deadline||
		unix_sec<service->rtc_hw_deadline-1||
		unix_sec>service->rtc_hw_deadline+1)return 0;
	if(service->rtc_permanent)return 0;
	if(service->backend&&service->backend->read_time){
		int64_t rtc_now=0;
		int tr=service->backend->read_time(service->backend_opaque,&rtc_now);
		if(tr){
			alarmd_service_note_transient(service,tr);
			return tr;
		}
		if(alarmd_before_deadline_with_tolerance(rtc_now,
			service->rtc_hw_deadline)){
			service->rtc_need_reprogram=true;
			return alarmd_service_tick(service);
		}
	}
	if(service->rtc_horizon_wake_deadline){
		service->rtc_horizon_wake_deadline=0;
		service->rtc_need_reprogram=true;
		return alarmd_service_tick(service);
	}
	deadline=service->rtc_deadline;
	int64_t now;
	int now_r=alarmd_now_unix(&now);
	if(now_r)return now_r;
	if(alarmd_before_deadline_with_tolerance(now,deadline)){
		service->rtc_need_reprogram=true;
		return alarmd_service_tick(service);
	}
	if(now<deadline)return 0;
	if((r=alarmd_fire_due(service,deadline)))return r;
	/* The RTC has fired: it needs the next wake even if this delivery failed. */
	if((r=alarmd_service_tick(service)))alarmd_service_note_transient(service,r);
	return r;
}

int alarmd_service_report_error(alarmd_service*service,int error){
	if(!service)return EINVAL;
	if(!error)return service->pending_error;
	if(error>0&&service->pending_error)return service->pending_error;
	if(error==ENOSPC){
		if(service->last_log_error!=error)
			fprintf(stderr,"alarmd: service path failed: %s\n",strerror(error));
		service->last_log_error=error;
		return error;
	}
	if(error)fprintf(stderr,"alarmd: service path failed: %s\n",strerror(error));
	service->pending_error=error;
	return error;
}

int alarmd_service_poll(alarmd_service*service){
	int r;
	if(!service||service->bus<0)return EINVAL;
	r=ipcbus_poll(service->bus,0);
	if(r<0&&errno!=EINTR&&errno!=EAGAIN)return -1;
	int tick_r=alarmd_service_tick(service);
	if(tick_r>0)alarmd_service_note_transient(service,tick_r);
	else if(tick_r<0)alarmd_service_note_transient(service,errno?:EIO);
	return r;
}

static int alarmd_recover_backend(alarmd_service*service){
	int r;
	if(!service->rtc_need_recover)return 0;
	if(!service->backend||!service->backend->recover){
		service->rtc_need_recover=false;
		service->rtc_need_reprogram=true;
		return 0;
	}
	r=service->backend->recover(service->backend_opaque);
	if(r){
		service->rtc_need_recover=true;
		alarmd_service_note_transient(service,r);
		return r;
	}
	service->rtc_need_recover=false;
	service->rtc_permanent=false;
	service->rtc_disarm_tried=false;
	service->rtc_armed=false;
	service->rtc_need_reprogram=true;
	service->rtc_hw_unknown=true;
	service->rtc_deadline=0;
	service->rtc_hw_deadline=0;
	service->rtc_software_deadline=0;
	service->rtc_horizon_wake_deadline=0;
	service->rtc_due_deadline=0;
	service->rtc_offset_valid=false;
	service->rtc_generation=0;
	alarmd_service_clear_retry(service);
	return 0;
}

static int alarmd_poll_limit(alarmd_service*service,int timeout_ms){
	uint64_t mono=alarmd_monotonic_ms();
	int64_t best=-1,delta;
	bool retrying=service->retry_ms!=0;
	if(retrying){
		delta=service->retry_ms<=mono?0:(int64_t)(service->retry_ms-mono);
		best=delta;
	}else if(service->rtc_due_deadline)best=0;
	if(service->count){
		struct timespec now;
		if(!clock_gettime(CLOCK_REALTIME,&now)){
			if(service->rtc_horizon_wake_deadline){
				int64_t wake=service->rtc_horizon_wake_deadline;
				bool future=wake>now.tv_sec;
				if(!retrying||future){
					if(future){
						int64_t seconds=wake-now.tv_sec;
						delta=seconds>INT_MAX/1000?INT_MAX:
							seconds*1000-now.tv_nsec/1000000;
						if(delta<0)delta=0;
					}else delta=0;
					if(best<0||delta<best)best=delta;
				}
			}
			for(size_t index=0;index<service->count;index++){
				const alarmd_alarm*alarm=&service->alarms[index];
				if(alarm->unix_sec>now.tv_sec){
					int64_t seconds=alarm->unix_sec-now.tv_sec;
					if(seconds>INT64_MAX/1000000000LL)delta=INT_MAX;
					else{
						int64_t remaining=seconds*1000000000LL-now.tv_nsec;
						delta=remaining<=0?0:(remaining+999999)/1000000;
					}
				}else delta=alarm->retry_ms>mono?(int64_t)(alarm->retry_ms-mono):0;
				if(best<0||delta<best)best=delta;
			}
		}
	}
	if(timeout_ms>=0&&(best<0||timeout_ms<best))best=timeout_ms;
	if(best>INT_MAX)best=INT_MAX;
	return (int)best;
}

int alarmd_service_step(alarmd_service*service,int timeout_ms){
	struct pollfd ready[3];
	int count=0,rtc_index=-1,timer_index=-1,r;
	uint64_t now;
	if(!service||service->bus<0)return EINVAL;
	now=alarmd_monotonic_ms();
	if(service->rtc_need_recover&&(!service->retry_ms||now>=service->retry_ms))
		(void)alarmd_recover_backend(service);
	if(service->retry_ms&&alarmd_monotonic_ms()>=service->retry_ms)
		alarmd_service_tick_done(service,alarmd_service_tick(service));
	if(service->pending_error){errno=service->pending_error;return -1;}
	ready[count++]=(struct pollfd){.fd=service->bus,.events=POLLIN};
	if(service->backend&&service->backend->fd){
		int backend_fd=service->backend->fd(service->backend_opaque);
		if(backend_fd>=0){
			rtc_index=count;
			ready[count++]=(struct pollfd){.fd=backend_fd,.events=POLLIN};
		}
	}
	if(service->timer_fd>=0){
		timer_index=count;
		ready[count++]=(struct pollfd){.fd=service->timer_fd,.events=POLLIN};
	}
	r=poll(ready,count,alarmd_poll_limit(service,timeout_ms));
	if(r<0)return errno==EINTR?0:-1;
	if(r>0&&timer_index>=0&&(ready[timer_index].revents&(POLLIN|POLLHUP|POLLERR))){
		uint64_t expirations=0;
		ssize_t bytes=read(service->timer_fd,&expirations,sizeof(expirations));
		int saved=errno;
		(void)alarmd_clock_timer_arm(service);
		if(bytes==(ssize_t)sizeof(expirations)||
			(bytes<0&&(saved==ECANCELED||saved==EAGAIN))){
			int cr=alarmd_service_clock_changed(service);
			if(cr>0)alarmd_service_note_transient(service,cr);
			else if(cr<0)alarmd_service_note_transient(service,errno?:EIO);
		}
	}
	if(r>0&&(ready[0].revents&(POLLIN|POLLHUP|POLLERR))&&
		alarmd_service_poll(service)<0)return -1;
	if(r>0&&rtc_index>=0&&(ready[rtc_index].revents&(POLLIN|POLLHUP|POLLERR))){
		int pr=service->backend&&service->backend->poll?
			service->backend->poll(service->backend_opaque):0;
		if(pr<0)alarmd_service_request_recover(service);
	}
	if(r==0)alarmd_service_tick_done(service,alarmd_service_tick(service));
	if(service->rtc_need_recover&&!alarmd_recover_backend(service))
		alarmd_service_tick_done(service,alarmd_service_tick(service));
	if(service->pending_error){errno=service->pending_error;return -1;}
	return r;
}

int alarmd_service_destroy(alarmd_service*service){
	if(!service)return EINVAL;
	alarmd_close_bus(service);
	if(service->timer_fd>=0){close(service->timer_fd);service->timer_fd=-1;}
	free(service->alarms);
	service->alarms=NULL,service->count=0;
	service->running=false;
	return 0;
}
