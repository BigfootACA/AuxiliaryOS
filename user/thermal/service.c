/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"thermal.h"
#include<errno.h>
#include<limits.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<time.h>

#define THERMAL_ZONE_ROOT "/kernel/thermal"
#define THERMAL_NOTIFICATION_STATE "NotificationState"
#define THERMAL_NOTIFICATION_VERSION "version"
#define THERMAL_NOTIFICATION_ZONES "zones"
#define THERMAL_NOTIFICATION_PENDING "pending"
#define THERMAL_NOTIFICATION_RECONCILE_ALL "reconcile_all"
#define THERMAL_NOTIFICATION_RETRY_DELAY "retry_delay_ms"
#define THERMAL_NOTIFICATION_RETRY_REMAINING "retry_remaining_ms"
#define THERMAL_NOTIFICATION_HANGUPS "hangups"
#define THERMAL_NOTIFICATION_INTEGRITY "integrity"
#define THERMAL_NOTIFICATION_INTEGRITY_CONTRACT "ipcbus-atomic-v1"
#define THERMAL_NOTIFICATION_SCHEMA_VERSION 3
#define THERMAL_NOTIFY_RETRY_INITIAL_MS 250U
#define THERMAL_NOTIFY_RETRY_MAX_MS 30000U

enum thermal_zone_log_kind {
	THERMAL_LOG_NONE = 0,
	THERMAL_LOG_INFO_UNAVAILABLE,
	THERMAL_LOG_MALFORMED_INFO,
	THERMAL_LOG_PROPS_UNAVAILABLE,
	THERMAL_LOG_MALFORMED_TRIPS,
	THERMAL_LOG_MALFORMED_TEMPERATURE,
	THERMAL_LOG_TEMP_READ_FAILED,
	THERMAL_LOG_TEMP_UNAVAILABLE,
	THERMAL_LOG_MALFORMED_TRIP,
};

struct thermal_zone_log_state {
	char path[THERMAL_PATH_MAX];
	enum thermal_zone_log_kind kind;
	int64_t error;
	bool seen;
};

static void zone_logs_begin(thermal_service *service)
{
	if (!service)
		return;
	for (size_t i = 0; i < service->zone_log_count; i++)
		service->zone_logs[i].seen = false;
}

static void zone_logs_prune(thermal_service *service)
{
	size_t out = 0;

	if (!service)
		return;
	for (size_t i = 0; i < service->zone_log_count; i++) {
		if (!service->zone_logs[i].seen)
			continue;
		if (out != i)
			service->zone_logs[out] = service->zone_logs[i];
		out++;
	}
	service->zone_log_count = out;
}

static struct thermal_zone_log_state *zone_log_find(thermal_service *service,
						    const char *path)
{
	if (!service || !path)
		return NULL;
	for (size_t i = 0; i < service->zone_log_count; i++) {
		if (!strcmp(service->zone_logs[i].path, path))
			return &service->zone_logs[i];
	}
	return NULL;
}

static void zone_log_clear(thermal_service *service, const char *path)
{
	struct thermal_zone_log_state *entry = zone_log_find(service, path);

	if (!entry)
		return;
	entry->seen = true;
	entry->kind = THERMAL_LOG_NONE;
	entry->error = 0;
}

/* Suppress identical 1 Hz error repeats until the zone recovers or its error changes. */
static bool zone_log_should_emit(thermal_service *service, const char *path,
				 enum thermal_zone_log_kind kind, int64_t error)
{
	struct thermal_zone_log_state *entry;

	if (!service || !path)
		return true;
	entry = zone_log_find(service, path);
	if (!entry) {
		if (service->zone_log_count >= THERMAL_TOTAL_MAX) {
			service->zone_log_emitted++;
			return true;
		}
		if (service->zone_log_count == service->zone_log_capacity) {
			size_t cap = service->zone_log_capacity ?
				service->zone_log_capacity * 2U : 16U;
			struct thermal_zone_log_state *grown;

			if (cap > THERMAL_TOTAL_MAX)
				cap = THERMAL_TOTAL_MAX;
			grown = realloc(service->zone_logs,
					cap * sizeof(*grown));
			if (!grown) {
				service->zone_log_emitted++;
				return true;
			}
			service->zone_logs = grown;
			service->zone_log_capacity = cap;
		}
		entry = &service->zone_logs[service->zone_log_count++];
		memset(entry, 0, sizeof(*entry));
		strlcpy(entry->path, path, sizeof(entry->path));
	}
	entry->seen = true;
	if (entry->kind == kind && entry->error == error)
		return false;
	entry->kind = kind;
	entry->error = error;
	service->zone_log_emitted++;
	return true;
}


static uint64_t now_ms(void){
	struct timespec time;
	if(clock_gettime(CLOCK_MONOTONIC,&time)<0||time.tv_sec<0)return 0;
	if((uint64_t)time.tv_sec>UINT64_MAX/1000U)return UINT64_MAX;
	return (uint64_t)time.tv_sec*1000U+(uint64_t)time.tv_nsec/1000000U;
}

static bool integer(ipcbus_view value,const char*key,int64_t*number){
	ipcbus_view item=ipcbus_view_get(value,key);
	return ipcbus_view_type(item)==IPCBUS_TYPE_INTEGER&&ipcbus_view_int(item,number);
}


static bool duplicate(const thermal_snapshot*snapshot,const char*path){
	for(size_t index=0;index<snapshot->count;index++)
		if(!strcmp(snapshot->zones[index].path,path))return true;
	return false;
}

static const thermal_status*previous_status(const thermal_snapshot*snapshot,
	const char*path){
	if(!snapshot)return NULL;
	for(size_t index=0;index<snapshot->count;index++)
		if(!strcmp(snapshot->zones[index].path,path))
			return &snapshot->zones[index];
	return NULL;
}

static void retain_unavailable(thermal_status*status,
	const thermal_status*old){
	if(old&&old->level>=status->level)*status=*old;
	status->available=false;
	status->throttled=status->level>=THERMAL_LEVEL_THROTTLED;
}

static void append_status(thermal_snapshot*snapshot,thermal_status*status){
	status->throttled=status->level>=THERMAL_LEVEL_THROTTLED;
	if(status->level>snapshot->level)snapshot->level=status->level;
	snapshot->total++;
	if(snapshot->count<THERMAL_STATUS_MAX)snapshot->count++;
	else snapshot->truncated=true;
}

static void seed_previous_snapshot(const thermal_service*service,
	thermal_snapshot*snapshot){
	if(!service||!snapshot)return;
	memset(snapshot,0,sizeof(*snapshot));
	snapshot->level=THERMAL_LEVEL_NONE;
	if(!service->notified)return;
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++){
		const struct thermal_notify_state*notified=&service->notified[index];
		thermal_status*status;
		if(!notified->path[0])continue;
		if(snapshot->count>=THERMAL_STATUS_MAX){
			snapshot->total++;
			snapshot->truncated=true;
			if(notified->level>snapshot->level)
				snapshot->level=notified->level;
			continue;
		}
		status=&snapshot->zones[snapshot->count];
		memset(status,0,sizeof(*status));
		strlcpy(status->path,notified->path,sizeof(status->path));
		status->level=notified->level;
		status->available=false;
		status->throttled=status->level>=THERMAL_LEVEL_THROTTLED;
		append_status(snapshot,status);
	}
}

static bool zone_path(const char*path,const char*source){
	char prefix[THERMAL_PATH_MAX];
	size_t length;
	const char*owner,*leaf,*index;
	size_t owner_length;
	if(!path||!source||source[0]!='/')return false;
	length=strlen(source);
	if(length+sizeof("/zone/")>sizeof(prefix))return false;
	memcpy(prefix,source,length);
	memcpy(prefix+length,"/zone/",sizeof("/zone/"));
	if(strncmp(path,prefix,strlen(prefix)))return false;
	owner=path+strlen(prefix);
	owner_length=strcspn(owner,"/");
	if(!owner_length||owner[owner_length]!='/')return false;
	leaf=owner+owner_length+1;
	index=strstr(leaf,"zone");
	if(index!=leaf||index[4]=='\0')return false;
	index+=4;
	if(*index<'0'||*index>'9')return false;
	while(*index){
		if(*index<'0'||*index>'9')return false;
		index++;
	}
	return true;
}

static int read_trip(ipcbus_view trips,size_t index,thermal_trip_info*trip){
	ipcbus_view value;
	const char*type;
	int64_t number;
	size_t length;
	if(index>=ipcbus_view_count(trips))return EPROTO;
	value=ipcbus_view_at(trips,index);
	type=ipcbus_view_string(ipcbus_view_get(value,"type"),&length);
	if(!type||!length||length>=sizeof(trip->type)||
	   !integer(value,"index",&number)||number!=(int64_t)index||
	   !integer(value,"temperature_mc",&number)||
	   !ipcbus_view_bool(ipcbus_view_get(value,"tripped"),&trip->tripped))
		return EPROTO;
	memcpy(trip->type,type,length);
	trip->type[length]=0;
	trip->temperature_mc=number;
	return 0;
}

static bool status_order(const thermal_status*left,const thermal_status*right){
	if(left->level!=right->level)return left->level<right->level;
	return strcmp(left->path,right->path)<0;
}

static void discover_page(thermal_service *service, ipcbus_view listing,
			  thermal_snapshot *snapshot,
			  const thermal_snapshot *previous)
{
	int bus = service->bus;
	const char *source = service->source;
	for(size_t index=0;index<ipcbus_view_count(listing);index++){
		ipcbus_view entry=ipcbus_view_at(listing,index);
		const char*path=ipcbus_view_string(ipcbus_view_get(entry,"path"),NULL);
		const char*name=ipcbus_view_string(ipcbus_view_get(entry,"name"),NULL);
		ipcbus_view info,temperature,trips;
		ipcbus_result result_info={0},result_temperature={0},result_trips={0};
		thermal_status candidate,*status;
		const thermal_status*old;
		const char*type;
		int64_t kind,error=0;
		bool value_valid;
		int temperature_result,trips_result;
		size_t length;
		if(!path||!name||strcmp(name,"Info")||
		   !integer(entry,"kind",&kind)||kind!=IPCBUS_OBJ_PROPERTY||
		   !zone_path(path,source))continue;
		status=snapshot->count<THERMAL_STATUS_MAX?
			&snapshot->zones[snapshot->count]:&candidate;
		memset(status,0,sizeof(*status));
		strlcpy(status->path,path,sizeof(status->path));
		old=previous_status(previous,path);
		if(ipcbus_read_property(bus,path,"Info",&result_info)){
			if(!old){
				ipcbus_result_release(bus,&result_info);
				continue;
			}
			retain_unavailable(status,old);
			if (zone_log_should_emit(service, path,
						 THERMAL_LOG_INFO_UNAVAILABLE, 0))
				fprintf(stderr, "thermal-status: Info unavailable for %s\n", path);
			goto append_status;
		}
		info=result_info.value;
		type=ipcbus_view_string(ipcbus_view_get(info,"type"),&length);
		if(!type||!length||length>=sizeof(snapshot->zones[0].zone)){
			if(!old){
				ipcbus_result_release(bus,&result_info);
				continue;
			}
			retain_unavailable(status,old);
			if (zone_log_should_emit(service, path,
						 THERMAL_LOG_MALFORMED_INFO, 0))
				fprintf(stderr, "thermal-status: malformed Info for %s\n", path);
			goto append_status;
		}
		memcpy(status->zone,type,length);
		status->zone[length]=0;
		temperature_result=ipcbus_read_property(bus,path,"Temperature",
			&result_temperature);
		trips_result=temperature_result?temperature_result:
			ipcbus_read_property(bus,path,"Trips",&result_trips);
		if(temperature_result||trips_result){
			old=previous_status(previous,path);
			if(old){
				*status=*old;
				status->available=false;
			}
			if (zone_log_should_emit(service, path,
						 THERMAL_LOG_PROPS_UNAVAILABLE, 0))
				fprintf(stderr,
					"thermal-status: thermal properties unavailable for %s\n",
					path);
			goto append_status;
		}
		temperature=result_temperature.value,trips=result_trips.value;
		if(ipcbus_view_type(trips)!=IPCBUS_TYPE_ARRAY){
			retain_unavailable(status,old);
			if (zone_log_should_emit(service, path,
						 THERMAL_LOG_MALFORMED_TRIPS, 0))
				fprintf(stderr, "thermal-status: malformed Trips for %s\n", path);
			goto append_status;
		}
		if(!integer(temperature,"error",&error)||error<INT_MIN||error>INT_MAX){
			retain_unavailable(status,old);
			if (zone_log_should_emit(service, path,
						 THERMAL_LOG_MALFORMED_TEMPERATURE, 0))
				fprintf(stderr,
					"thermal-status: malformed Temperature for %s\n", path);
			goto append_status;
		}
		value_valid=ipcbus_view_type(ipcbus_view_get(temperature,"value_mc"))==
			IPCBUS_TYPE_INTEGER;
		status->available=!error&&value_valid&&ipcbus_view_int(
			ipcbus_view_get(temperature,"value_mc"),&status->temperature_mc);
		if(!status->available){
			retain_unavailable(status,old);
			if (error) {
				if (zone_log_should_emit(service, path,
							 THERMAL_LOG_TEMP_READ_FAILED,
							 error))
					fprintf(stderr,
						"thermal-status: temperature read failed for %s: error=%lld\n",
						path, (long long)error);
			} else if (zone_log_should_emit(service, path,
							THERMAL_LOG_TEMP_UNAVAILABLE, 0)) {
				fprintf(stderr,
					"thermal-status: temperature value unavailable for %s\n",
					path);
			}
		}
		for(size_t trip_index=0;trip_index<ipcbus_view_count(trips)&&status->available;trip_index++){
			thermal_trip_info trip;
			uint32_t level;
			if(read_trip(trips,trip_index,&trip)){
				retain_unavailable(status,old);
				if (zone_log_should_emit(service, path,
							 THERMAL_LOG_MALFORMED_TRIP, 0))
					fprintf(stderr,
						"thermal-status: malformed Trip for %s\n", path);
				break;
			}
			if(!trip.tripped)continue;
			level=thermal_level_from_trip(trip.type);
			if(level<=status->level)continue;
			status->level=level;
			strlcpy(status->trip,trip.type,sizeof(status->trip));
			status->trip_index=trip_index;
		}
		if (status->available)
			zone_log_clear(service, path);
	append_status:
		if(duplicate(snapshot,path)){
			ipcbus_result_release(bus,&result_trips);
			ipcbus_result_release(bus,&result_temperature);
			ipcbus_result_release(bus,&result_info);
			continue;
		}
		append_status(snapshot,status);
		ipcbus_result_release(bus,&result_trips);
		ipcbus_result_release(bus,&result_temperature);
		ipcbus_result_release(bus,&result_info);
	}
}

static int discover(thermal_service *service, thermal_snapshot *snapshot,
		    const thermal_snapshot *previous)
{
	int bus = service->bus;
	const char *source = service->source;
	ipcbus_list_cursor cursor={0};
	zone_logs_begin(service);
	memset(snapshot,0,sizeof(*snapshot));
	snapshot->level=THERMAL_LEVEL_NONE;
	while(!cursor.done){
		ipcbus_result listing={0};
		int result=ipcbus_list_page(bus,source,&cursor,&listing);
		if(result<0)return -1;
		if(result>0){errno=result;return -1;}
		if(listing.status<0){
			result=-listing.status;
			ipcbus_result_release(bus,&listing);
			errno=result;
			return -1;
		}
		discover_page(service, listing.value, snapshot, previous);
		ipcbus_result_release(bus,&listing);
	}
	zone_logs_prune(service);
	if(previous)
		for(size_t index=0;index<previous->count;index++){
			thermal_status retained;
			const thermal_status*old=&previous->zones[index];
			if(duplicate(snapshot,old->path))continue;
			retained=*old;
			retained.available=false;
			retained.throttled=retained.level>=THERMAL_LEVEL_THROTTLED;
			if(snapshot->count<THERMAL_STATUS_MAX)
				snapshot->zones[snapshot->count]=retained;
			append_status(snapshot,&retained);
		}
	for(size_t left=1;left<snapshot->count;left++)
		for(size_t right=left;right&&status_order(
			&snapshot->zones[right],&snapshot->zones[right-1]);right--){
			thermal_status swap=snapshot->zones[right];
			snapshot->zones[right]=snapshot->zones[right-1];
			snapshot->zones[right-1]=swap;
		}
	snapshot->revision++;
	if(snapshot->total>THERMAL_TOTAL_MAX){
		snapshot->total=THERMAL_TOTAL_MAX;
		snapshot->truncated=true;
	}
	return 0;
}

static int publish(int property,const thermal_snapshot*snapshot){
	ipcbus_writer writer;
	int result;
	if(property<0){errno=EBADF;return -1;}
	ipcbus_writer_init(&writer,NULL,0);
	result=thermal_snapshot_write(&writer,snapshot);
	if(result<0)return result;
	if(result>0){
		errno=result;
		return -1;
	}
	result=ipcbus_property_set_writer(property,&writer);
	{
		int saved=errno;
		ipcbus_writer_fini(&writer);
		if(result)errno=saved;
	}
	if(result>0){
		errno=result;
		return -1;
	}
	return result;
}

static int notify(int channel,const thermal_status*status){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	result=thermal_status_write(&writer,status);
	if(!result)result=ipcbus_send_channel_writer(channel,&writer);
	{
		int saved=errno;
		ipcbus_writer_fini(&writer);
		if(result)errno=saved;
	}
	return result;
}

static const thermal_status*find_zone(const thermal_snapshot*snapshot,
	const char*path){
	for(size_t index=0;index<snapshot->count;index++)
		if(!strcmp(snapshot->zones[index].path,path))
			return &snapshot->zones[index];
	return NULL;
}

static bool notification_path_matches(const char*zone,const char*path){
	size_t length;
	if(!zone||!path||strcmp(zone,path)){
		if(!zone||!path)return false;
		length=strlen(zone);
		return !strncmp(zone,path,length)&&path[length]=='/';
	}
	return true;
}

static struct thermal_notify_state*find_notification(thermal_service*service,
	const char*path){
	struct thermal_notify_state*notified;
	if(!service->notified)return NULL;
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++)
		if(!strcmp(service->notified[index].path,path))
			return &service->notified[index];
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++)
		if(!service->notified[index].path[0]){
			notified=&service->notified[index];
			strlcpy(notified->path,path,sizeof(notified->path));
			return notified;
		}
	return NULL;
}

static struct thermal_notify_state*find_existing_notification(
	thermal_service*service,const char*path){
	if(!service->notified)return NULL;
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++)
		if(!strcmp(service->notified[index].path,path))
			return &service->notified[index];
	return NULL;
}

static bool notification_retry_due(const thermal_service*service){
	return service->notification_pending&&(!service->notification_retry_at_ms||
		now_ms()>=service->notification_retry_at_ms);
}

static uint64_t notification_retry_remaining(const thermal_service*service){
	uint64_t now,remaining;
	if(!service->notification_pending||!service->notification_retry_at_ms)
		return 0;
	now=now_ms();
	if(service->notification_retry_at_ms<=now)return 0;
	remaining=service->notification_retry_at_ms-now;
	return remaining>THERMAL_NOTIFY_RETRY_MAX_MS?
		THERMAL_NOTIFY_RETRY_MAX_MS:remaining;
}

static int save_notification_state(thermal_service*service);
static int clear_hangup_path(thermal_service*service,const char*path);

static bool map_schema(ipcbus_view value,const char*const*keys,size_t count){
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||
	   ipcbus_view_count(value)!=count)return false;
	for(size_t index=0;index<count;index++)
		if(!ipcbus_view_get(value,keys[index]).at)return false;
	for(size_t index=0;index<count;index++){
		const char*key=ipcbus_view_key_at(value,index,NULL);
		bool known=false;
		if(!key)return false;
		for(size_t key_index=0;key_index<count;key_index++)
			if(!strcmp(key,keys[key_index])){
				known=true;
				break;
			}
		if(!known)return false;
	}
	return true;
}

static int decode_notification_zones(thermal_service*service,
	ipcbus_view zones,struct thermal_notify_state*decoded,size_t*decoded_count){
	static const char*const keys[]={"path","level","pending"};
	if(ipcbus_view_type(zones)!=IPCBUS_TYPE_ARRAY||
	   ipcbus_view_count(zones)>THERMAL_STATUS_MAX)return EPROTO;
	*decoded_count=0;
	for(size_t index=0;index<ipcbus_view_count(zones);index++){
		ipcbus_view value=ipcbus_view_at(zones,index);
		const char*path;
		int64_t level;
		bool pending;
		size_t length;
		if(!map_schema(value,keys,sizeof(keys)/sizeof(keys[0])))
			return EPROTO;
		path=ipcbus_view_string(ipcbus_view_get(value,"path"),&length);
		if(!path||
		   !length||length>=THERMAL_PATH_MAX||
		   !zone_path(path,service->source)||
		   !integer(value,"level",&level)||level<THERMAL_LEVEL_NONE||
		   level>THERMAL_LEVEL_CRITICAL||
		   !ipcbus_view_bool(ipcbus_view_get(value,"pending"),&pending))
			return EPROTO;
		for(size_t previous=0;previous<*decoded_count;previous++)
			if(!strcmp(decoded[previous].path,path))return EPROTO;
		strlcpy(decoded[*decoded_count].path,path,
			sizeof(decoded[*decoded_count].path));
		decoded[*decoded_count].level=(uint32_t)level;
		decoded[*decoded_count].pending=pending;
		(*decoded_count)++;
	}
	return 0;
}

static void schedule_notification_retry(thermal_service*service){
	uint64_t delay=service->notification_retry_delay_ms;
	uint64_t now;
	if(delay<THERMAL_NOTIFY_RETRY_INITIAL_MS)
		delay=THERMAL_NOTIFY_RETRY_INITIAL_MS;
	else if(delay>THERMAL_NOTIFY_RETRY_MAX_MS/2U)
		delay=THERMAL_NOTIFY_RETRY_MAX_MS;
	else delay*=2U;
	service->notification_pending=true;
	service->notification_retry_delay_ms=delay;
	now=now_ms();
	service->notification_retry_at_ms=now>UINT64_MAX-delay?UINT64_MAX:now+delay;
	(void)save_notification_state(service);
}

static void clear_notification_retry(thermal_service*service){
	service->notification_pending=false;
	service->notification_retry_at_ms=0;
	service->notification_retry_delay_ms=0;
	(void)save_notification_state(service);
}

static bool queue_rising_notifications(thermal_service*service){
	bool changed=false;
	if(!service->snapshot||!service->notified)return false;
	for(size_t index=0;index<service->snapshot->count;index++){
		const thermal_status*status=&service->snapshot->zones[index];
		struct thermal_notify_state*notified;
		if(!status->available||status->level<THERMAL_LEVEL_THROTTLED)
			continue;
		notified=find_existing_notification(service,status->path);
		if(!notified){
			notified=find_notification(service,status->path);
			if(!notified)continue;
			notified->level=THERMAL_LEVEL_NONE;
			notified->pending=true;
			changed=true;
			continue;
		}
		if(status->level<=notified->level)continue;
		if(!notified->pending){
			notified->pending=true;
			changed=true;
		}
	}
	if(changed){
		service->notification_pending=true;
		service->notification_retry_at_ms=0;
	}
	return changed;
}

static bool seed_notification_baselines(thermal_service*service){
	bool changed=false;
	if(!service->snapshot||!service->notified)return false;
	for(size_t index=0;index<service->snapshot->count;index++){
		const thermal_status*status=&service->snapshot->zones[index];
		struct thermal_notify_state*notified;
		if(!status->available||status->level>=THERMAL_LEVEL_THROTTLED||
		   find_existing_notification(service,status->path))continue;
		notified=find_notification(service,status->path);
		if(!notified)continue;
		notified->level=status->level;
		changed=true;
	}
	return changed;
}

static int reconcile_notifications(thermal_service*service){
	uint32_t old_level[THERMAL_STATUS_MAX];
	bool lowered[THERMAL_STATUS_MAX]={0};
	bool changed=false;
	if(!service->notified)return 0;
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++){
		struct thermal_notify_state*notified=&service->notified[index];
		const thermal_status*status;
		if(!notified->path[0])continue;
		status=find_zone(service->snapshot,notified->path);
		if(!status||!status->available)continue;
		if(status->level<notified->level){
			old_level[index]=notified->level;
			notified->level=status->level;
			lowered[index]=true;
			changed=true;
		}
	}
	if(!changed||!save_notification_state(service))return 0;
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++)
		if(lowered[index])service->notified[index].level=old_level[index];
	service->notification_pending=true;
	service->notification_reconcile_all=true;
	service->notification_retry_at_ms=0;
	schedule_notification_retry(service);
	return -1;
}

static bool reconcile_pending_notifications(thermal_service*service){
	bool complete=true,all=service->notification_reconcile_all;
	if(!service->active||!service->notified||!service->snapshot)return false;
	for(size_t index=0;index<service->snapshot->count;index++){
		const thermal_status*status=&service->snapshot->zones[index];
		struct thermal_notify_state*notified;
		if(!status->available){
			notified=find_existing_notification(service,status->path);
			if(all||(notified&&notified->pending))complete=false;
			continue;
		}
		notified=find_notification(service,status->path);
		if(!notified){
			if(all)complete=false;
			continue;
		}
		if(!all&&!notified->pending)continue;
		if(status->level<THERMAL_LEVEL_THROTTLED){
			notified->level=THERMAL_LEVEL_NONE;
			notified->pending=false;
			continue;
		}
		if(status->level<=notified->level){
			notified->pending=false;
			continue;
		}
		if(notify(service->changed,status)==0){
			notified->level=status->level;
			notified->pending=false;
		}else complete=false;
	}
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++){
		struct thermal_notify_state*notified=&service->notified[index];
		const thermal_status*status;
		if(!notified->path[0]||!notified->pending)continue;
		status=find_zone(service->snapshot,notified->path);
		if(!status||!status->available)complete=false;
	}
	if(service->notification_hangup_count)complete=false;
	if(complete){
		service->notification_reconcile_all=false;
		clear_notification_retry(service);
	}
	else schedule_notification_retry(service);
	return complete;
}

static void kernel_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	thermal_service*service=userdata;
	const thermal_status*status;
	int64_t temperature,trip;
	const char*direction,*type,*zone;
	(void)bus;(void)subscription;
	if(!service||!service->active)return;
	if(message->type==IPCBUS_MSG_UP){
		(void)thermal_service_refresh(service);
		return;
	}
	if(message->type==IPCBUS_MSG_HANGUP){
		int saved_error=0;
		if(!message->path)
			service->notification_reconcile_all=true;
		service->notification_pending=true;
		service->notification_retry_at_ms=0;
		if(message->path){
			if(clear_hangup_path(service,message->path)<0)
				saved_error=errno;
		}else if(save_notification_state(service)<0)
			saved_error=errno;
		(void)thermal_service_refresh(service);
		if(saved_error)errno=saved_error;
		return;
	}
	if(message->type==IPCBUS_MSG_LOST){
		service->notification_pending=true;
		service->notification_reconcile_all=true;
		service->notification_retry_at_ms=0;
		(void)save_notification_state(service);
		(void)thermal_service_refresh(service);
		return;
	}
	if(message->type!=IPCBUS_MSG_EVENT)return;
	direction=ipcbus_view_string(ipcbus_view_get(message->value,"direction"),NULL);
	type=ipcbus_view_string(ipcbus_view_get(message->value,"trip_type"),NULL);
	zone=ipcbus_view_string(ipcbus_view_get(message->value,"zone_name"),NULL);
	if(!integer(message->value,"trip",&trip)||trip<0||trip>UINT32_MAX||
	   !integer(message->value,"temperature_mc",&temperature)||
		   !direction||(strcmp(direction,"rising")&&strcmp(direction,"falling"))||
	   !type||!zone||
	   !zone_path(message->path,service->source))return;
	(void)trip;(void)temperature;(void)zone;(void)type;
	if(!strcmp(direction,"falling")){
		uint32_t old_level;
		if(thermal_service_refresh(service)){
			service->notification_pending=true;
			service->notification_reconcile_all=true;
			service->notification_retry_at_ms=0;
			schedule_notification_retry(service);
			return;
		}
		status=find_zone(service->snapshot,message->path);
		if(!status||!status->available){
			service->notification_pending=true;
			service->notification_reconcile_all=true;
			service->notification_retry_at_ms=0;
			schedule_notification_retry(service);
			return;
		}
		struct thermal_notify_state*notified=find_notification(service,message->path);
		if(!notified){
			service->notification_pending=true;
			service->notification_reconcile_all=true;
			service->notification_retry_at_ms=0;
			schedule_notification_retry(service);
			return;
		}
		if(status->level<notified->level){
			old_level=notified->level;
			notified->level=status->level;
			if(save_notification_state(service)){
				notified->level=old_level;
				service->notification_pending=true;
				service->notification_reconcile_all=true;
				service->notification_retry_at_ms=0;
				schedule_notification_retry(service);
			}
		}
		return;
	}
	{
		struct thermal_notify_state*notified=find_notification(service,
			message->path);
		if(!notified)return;
		notified->pending=true;
	}
	service->notification_pending=true;
	service->notification_retry_at_ms=0;
	(void)save_notification_state(service);
	(void)thermal_service_refresh(service);
}

static int save_notification_state(thermal_service*service){
	/* IPCBus validates complete immutable values and swaps them atomically. */
	/* There is no file backend, fsync path, or system-reboot durability. */
	ipcbus_writer writer;
	uint64_t remaining;
	int result;
	if(service->notification_state<0||!service->notified||
	   !service->notification_hangup_paths)return 0;
	remaining=notification_retry_remaining(service);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,THERMAL_NOTIFICATION_VERSION);
	ipcbus_write_int(&writer,THERMAL_NOTIFICATION_SCHEMA_VERSION);
	ipcbus_write_key(&writer,THERMAL_NOTIFICATION_INTEGRITY);
	ipcbus_write_string(&writer,THERMAL_NOTIFICATION_INTEGRITY_CONTRACT);
	ipcbus_write_key(&writer,THERMAL_NOTIFICATION_PENDING);
	ipcbus_write_bool(&writer,service->notification_pending);
	ipcbus_write_key(&writer,THERMAL_NOTIFICATION_RECONCILE_ALL);
	ipcbus_write_bool(&writer,service->notification_reconcile_all);
	ipcbus_write_key(&writer,THERMAL_NOTIFICATION_RETRY_DELAY);
	ipcbus_write_int(&writer,service->notification_pending?
		service->notification_retry_delay_ms:0);
	ipcbus_write_key(&writer,THERMAL_NOTIFICATION_RETRY_REMAINING);
	ipcbus_write_int(&writer,service->notification_pending?
		(int64_t)remaining:0);
	ipcbus_write_key(&writer,THERMAL_NOTIFICATION_HANGUPS);
	ipcbus_write_array_begin(&writer);
	for(size_t index=0;index<service->notification_hangup_count;index++)
		ipcbus_write_string(&writer,service->notification_hangup_paths[index]);
	ipcbus_write_array_end(&writer);
	ipcbus_write_key(&writer,THERMAL_NOTIFICATION_ZONES);
	ipcbus_write_array_begin(&writer);
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++){
		struct thermal_notify_state*notified=&service->notified[index];
		if(!notified->path[0])continue;
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"path");
		ipcbus_write_string(&writer,notified->path);
		ipcbus_write_key(&writer,"level");
		ipcbus_write_int(&writer,notified->level);
		ipcbus_write_key(&writer,"pending");
		ipcbus_write_bool(&writer,notified->pending);
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	if(writer.error){
		errno=writer.error;
		ipcbus_writer_fini(&writer);
		return -1;
	}
	result=service->notification_state_write?
		service->notification_state_write(service,&writer):
		ipcbus_property_set_writer(service->notification_state,&writer);
	if(result){
		int saved=errno;
		ipcbus_writer_fini(&writer);
		errno=saved;
		return -1;
	}
	ipcbus_writer_fini(&writer);
	return 0;
}

static int load_notification_state(thermal_service*service){
	static const char*const current_keys[]={THERMAL_NOTIFICATION_VERSION,
		THERMAL_NOTIFICATION_INTEGRITY,
		THERMAL_NOTIFICATION_PENDING,THERMAL_NOTIFICATION_RECONCILE_ALL,
		THERMAL_NOTIFICATION_RETRY_DELAY,THERMAL_NOTIFICATION_RETRY_REMAINING,
		THERMAL_NOTIFICATION_HANGUPS,THERMAL_NOTIFICATION_ZONES};
	ipcbus_result result={0};
	ipcbus_view hangups={0},zones={0},value;
	struct thermal_notify_state*decoded;
	char (*hangup_paths)[THERMAL_PATH_MAX];
	size_t decoded_count;
	size_t hangup_count=0;
	int64_t version,retry_delay,retry_remaining;
	uint64_t now;
	const char*integrity;
	bool pending=false,reconcile_all=false;
	bool valid;
	int error=0;
	decoded=calloc(THERMAL_STATUS_MAX,sizeof(*decoded));
	if(!decoded){
		errno=ENOMEM;
		return -1;
	}
	hangup_paths=calloc(THERMAL_STATUS_MAX,sizeof(*hangup_paths));
	if(!hangup_paths){
		free(decoded);
		errno=ENOMEM;
		return -1;
	}
	if(ipcbus_read_property(service->bus,service->path,
		THERMAL_NOTIFICATION_STATE,&result)){
		free(decoded);
		free(hangup_paths);
		return -1;
	}
	value=result.value;
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||
	   !map_schema(value,current_keys,sizeof(current_keys)/
		 sizeof(current_keys[0])))
		error=EPROTO;
	valid=integer(value,THERMAL_NOTIFICATION_VERSION,&version);
	valid=valid&&version==THERMAL_NOTIFICATION_SCHEMA_VERSION;
	integrity=ipcbus_view_string(ipcbus_view_get(value,
		THERMAL_NOTIFICATION_INTEGRITY),NULL);
	valid=valid&&integrity&&
		!strcmp(integrity,THERMAL_NOTIFICATION_INTEGRITY_CONTRACT);
	valid=valid&&ipcbus_view_bool(ipcbus_view_get(value,
		THERMAL_NOTIFICATION_PENDING),&pending);
	valid=valid&&ipcbus_view_bool(ipcbus_view_get(value,
		THERMAL_NOTIFICATION_RECONCILE_ALL),&reconcile_all);
	valid=valid&&ipcbus_view_type(ipcbus_view_get(value,
		THERMAL_NOTIFICATION_HANGUPS))==IPCBUS_TYPE_ARRAY;
	valid=valid&&integer(value,THERMAL_NOTIFICATION_RETRY_DELAY,&retry_delay);
	valid=valid&&retry_delay>=0&&retry_delay<=THERMAL_NOTIFY_RETRY_MAX_MS;
	valid=valid&&integer(value,THERMAL_NOTIFICATION_RETRY_REMAINING,
		&retry_remaining);
	valid=valid&&retry_remaining>=0&&
		retry_remaining<=THERMAL_NOTIFY_RETRY_MAX_MS;
	valid=valid&&(!pending||!retry_delay||
		retry_delay>=THERMAL_NOTIFY_RETRY_INITIAL_MS);
	valid=valid&&(!retry_delay||retry_remaining<=retry_delay);
	if(!error&&!valid)
		error=EPROTO;
	if(!error){
		hangups=ipcbus_view_get(value,THERMAL_NOTIFICATION_HANGUPS);
		zones=ipcbus_view_get(value,THERMAL_NOTIFICATION_ZONES);
	}
	if(!error&&ipcbus_view_type(hangups)!=IPCBUS_TYPE_INVALID){
		if(ipcbus_view_type(hangups)!=IPCBUS_TYPE_ARRAY||
		   ipcbus_view_count(hangups)>THERMAL_STATUS_MAX)error=EPROTO;
		for(size_t index=0;!error&&index<ipcbus_view_count(hangups);index++){
			const char*path=ipcbus_view_string(ipcbus_view_at(hangups,index),NULL);
			if(!path||!zone_path(path,service->source)){
				error=EPROTO;
				break;
			}
			for(size_t previous=0;previous<hangup_count;previous++)
				if(!strcmp(hangup_paths[previous],path))error=EPROTO;
			if(error)break;
			strlcpy(hangup_paths[hangup_count++],path,
				sizeof(hangup_paths[0]));
		}
	}
	if(!error)error=decode_notification_zones(service,zones,decoded,
		&decoded_count);
	if(!error&&(
		(reconcile_all&&!pending)||(!pending&&retry_delay)||
		(!pending&&retry_remaining)||(!pending&&hangup_count)))error=EPROTO;
	if(!error&&!pending)
		for(size_t index=0;index<decoded_count;index++)
			if(decoded[index].pending){
				error=EPROTO;
				break;
			}
	if(error){
		ipcbus_result_release(service->bus,&result);
		free(decoded);
		memset(service->notified,0,
			THERMAL_STATUS_MAX*sizeof(*service->notified));
		service->notification_pending=false;
		service->notification_reconcile_all=false;
		service->notification_hangup_count=0;
		memset(service->notification_hangup_paths,0,
			THERMAL_STATUS_MAX*sizeof(*service->notification_hangup_paths));
		service->notification_retry_at_ms=0;
		service->notification_retry_delay_ms=0;
		service->notification_state_rebuilt=true;
		fprintf(stderr,
			"thermal-status: WARN: rebuilding invalid NotificationState (%d)\n",
			error);
		free(hangup_paths);
		return 0;
	}
	memcpy(service->notified,decoded,
		THERMAL_STATUS_MAX*sizeof(*decoded));
	service->notification_pending=pending;
	service->notification_reconcile_all=reconcile_all;
	service->notification_retry_delay_ms=(uint64_t)retry_delay;
	service->notification_hangup_count=hangup_count;
	memcpy(service->notification_hangup_paths,hangup_paths,
		THERMAL_STATUS_MAX*sizeof(*hangup_paths));
	for(size_t index=0;index<decoded_count;index++)
		if(decoded[index].pending)service->notification_pending=true;
	if(service->notification_reconcile_all||service->notification_hangup_count)
		service->notification_pending=true;
	now=now_ms();
	service->notification_retry_at_ms=service->notification_pending&&
		retry_remaining>0&&now<=UINT64_MAX-(uint64_t)retry_remaining?
		now+(uint64_t)retry_remaining:0;
	service->notification_state_rebuilt=false;
	free(decoded);
	free(hangup_paths);
	ipcbus_result_release(service->bus,&result);
	return 0;
}

static int clear_hangup_notifications(thermal_service*service,
	const thermal_snapshot*next){
	size_t removed[THERMAL_STATUS_MAX];
	struct thermal_notify_state*saved;
	char (*saved_paths)[THERMAL_PATH_MAX];
	bool eligible[THERMAL_STATUS_MAX]={0};
	unsigned eligible_count=0;
	unsigned saved_count;
	size_t removed_count=0;
	if(!service->notification_hangup_count||!service->notified)return 0;
	for(size_t index=0;index<service->notification_hangup_count;index++){
		const thermal_status*status=find_zone(next,
			service->notification_hangup_paths[index]);
		if(status&&status->available){
			eligible[index]=true;
			eligible_count++;
		}
	}
	if(!eligible_count)return 0;
	saved=calloc(THERMAL_STATUS_MAX,sizeof(*saved));
	if(!saved){
		errno=ENOMEM;
		return -1;
	}
	saved_paths=calloc(THERMAL_STATUS_MAX,sizeof(*saved_paths));
	if(!saved_paths){
		free(saved);
		errno=ENOMEM;
		return -1;
	}
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++){
		struct thermal_notify_state*notified=&service->notified[index];
		bool match=false;
		for(size_t path_index=0;
			path_index<service->notification_hangup_count;path_index++)
			if(notified->path[0]&&notification_path_matches(notified->path,
				service->notification_hangup_paths[path_index])&&
				eligible[path_index])
				match=true;
		if(match&&!notified->pending){
			removed[removed_count++]=index;
			saved[removed_count-1]=*notified;
			memset(notified,0,sizeof(*notified));
		}
	}
	saved_count=service->notification_hangup_count;
	memcpy(saved_paths,service->notification_hangup_paths,
		THERMAL_STATUS_MAX*sizeof(*saved_paths));
	service->notification_hangup_count=0;
	memset(service->notification_hangup_paths,0,
		THERMAL_STATUS_MAX*sizeof(*service->notification_hangup_paths));
	for(size_t index=0;index<saved_count;index++)
		if(!eligible[index])
			strlcpy(service->notification_hangup_paths[
				service->notification_hangup_count++],saved_paths[index],
				THERMAL_PATH_MAX);
	if(save_notification_state(service)){
		int saved_error=errno;
		for(size_t index=0;index<removed_count;index++)
			service->notified[removed[index]]=saved[index];
		free(saved);
		/* Preserve retry state when the removal cannot be persisted. */
		service->notification_hangup_count=saved_count;
		memcpy(service->notification_hangup_paths,saved_paths,
			THERMAL_STATUS_MAX*sizeof(*saved_paths));
		service->notification_pending=true;
		free(saved_paths);
		schedule_notification_retry(service);
		errno=saved_error;
		return -1;
	}
	free(saved);
	free(saved_paths);
	return 0;
}

static int clear_hangup_path(thermal_service*service,const char*path){
	char zone[THERMAL_PATH_MAX];
	if(!service->notified||!path)return 0;
	zone[0]=0;
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++){
		if(service->notified[index].path[0]&&
		   notification_path_matches(service->notified[index].path,path)){
			strlcpy(zone,service->notified[index].path,sizeof(zone));
			break;
		}
	}
	if(!zone[0]&&service->snapshot)
		for(size_t index=0;index<service->snapshot->count;index++)
			if(notification_path_matches(service->snapshot->zones[index].path,
				path)){
				strlcpy(zone,service->snapshot->zones[index].path,
					sizeof(zone));
				break;
			}
	if(!zone[0])return 0;
	for(size_t index=0;index<service->notification_hangup_count;index++)
		if(!strcmp(service->notification_hangup_paths[index],zone))return 1;
	if(service->notification_hangup_count>=THERMAL_STATUS_MAX){
		errno=ENOSPC;
		return -1;
	}
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++)
		if(service->notified[index].path[0]&&
		   notification_path_matches(service->notified[index].path,zone)){
			memset(&service->notified[index],0,
				sizeof(service->notified[index]));
		}
	strlcpy(service->notification_hangup_paths[
		service->notification_hangup_count++],zone,THERMAL_PATH_MAX);
	if(save_notification_state(service)){
		int saved_error=errno;
		/* Keep the removed baseline and tombstone until the write succeeds. */
		service->notification_pending=true;
		schedule_notification_retry(service);
		errno=saved_error;
		return -1;
	}
	return 1;
}

void thermal_service_kernel_event(thermal_service*service,const ipcbus_message*message){
	kernel_event(-1,-1,message,service);
}

static int thermal_bus_open(bool*managed){
	const char*service=getenv("ESYSMGR_BUS_FD");
	*managed=service&&service[0];
	return *managed?ipcbus_import_service():ipcbus_create();
}

int thermal_service_open_source(thermal_service*service,const char*path,
	const char*source){
	ipcbus_writer initial;
	bool managed=false;
	int result=EINVAL;
	if(!service||!path||path[0]!='/'||!source||source[0]!='/'){
		errno=EINVAL;
		return -1;
	}
	memset(service,0,sizeof(*service));
	service->bus=-1;
	service->events=-1;
	service->names=-1;
	service->changed=-1;
	service->status=-1;
	service->notification_state=-1;
	strlcpy(service->path,path,sizeof(service->path));
	strlcpy(service->source,source,sizeof(service->source));
	service->snapshot=calloc(1,sizeof(*service->snapshot));
	if(!service->snapshot){
		errno=ENOMEM;
		return -1;
	}
	service->notified=calloc(THERMAL_STATUS_MAX,sizeof(*service->notified));
	if(!service->notified){
		free(service->snapshot);
		service->snapshot=NULL;
		errno=ENOMEM;
		return -1;
	}
	service->notification_hangup_paths=calloc(THERMAL_STATUS_MAX,
		sizeof(*service->notification_hangup_paths));
	if(!service->notification_hangup_paths){
		free(service->notified);
		service->notified=NULL;
		free(service->snapshot);
		service->snapshot=NULL;
		errno=ENOMEM;
		return -1;
	}
	service->bus=thermal_bus_open(&managed);
	if(service->bus<0)goto fail;
	if(ipcbus_set_mode(service->bus,0555)<0)goto fail;
	{
		ipcbus_writer state={0};
		ipcbus_writer_init(&state,NULL,0);
		ipcbus_write_map_begin(&state);
		ipcbus_write_key(&state,THERMAL_NOTIFICATION_VERSION);
		ipcbus_write_int(&state,THERMAL_NOTIFICATION_SCHEMA_VERSION);
		ipcbus_write_key(&state,THERMAL_NOTIFICATION_INTEGRITY);
		ipcbus_write_string(&state,THERMAL_NOTIFICATION_INTEGRITY_CONTRACT);
		ipcbus_write_key(&state,THERMAL_NOTIFICATION_PENDING);
		ipcbus_write_bool(&state,false);
		ipcbus_write_key(&state,THERMAL_NOTIFICATION_RECONCILE_ALL);
		ipcbus_write_bool(&state,false);
		ipcbus_write_key(&state,THERMAL_NOTIFICATION_RETRY_DELAY);
		ipcbus_write_int(&state,0);
		ipcbus_write_key(&state,THERMAL_NOTIFICATION_RETRY_REMAINING);
		ipcbus_write_int(&state,0);
		ipcbus_write_key(&state,THERMAL_NOTIFICATION_HANGUPS);
		ipcbus_write_array_begin(&state);
		ipcbus_write_array_end(&state);
		ipcbus_write_key(&state,THERMAL_NOTIFICATION_ZONES);
		ipcbus_write_array_begin(&state);
		ipcbus_write_array_end(&state);
		ipcbus_write_map_end(&state);
		service->notification_state=ipcbus_create_property_writer(service->bus,
			service->path,THERMAL_NOTIFICATION_STATE,
			IPCBUS_PROP_READONLY|IPCBUS_PROP_PERSISTENT,&state,NULL,NULL);
		ipcbus_writer_fini(&state);
		if(service->notification_state<0||
		   ipcbus_chmod(service->notification_state,0400)<0||
		   load_notification_state(service))goto fail;
	}
	service->events=ipcbus_subscribe_prefix(service->bus,service->source,
		kernel_event,service);
	if(service->events<0)goto fail;
	service->names=ipcbus_watch_names(service->bus,service->source,
		kernel_event,service);
	if(service->names<0)goto fail;
	service->changed=ipcbus_create_channel(service->bus,service->path,"Changed");
	if(service->changed<0||
	   ipcbus_chmod(service->changed,0444)<0)goto fail;
	ipcbus_writer_init(&initial,NULL,0);
	ipcbus_write_map_begin(&initial);
	ipcbus_write_key(&initial,"level");
	ipcbus_write_string(&initial,thermal_level_name(THERMAL_LEVEL_NONE));
	ipcbus_write_key(&initial,"revision");ipcbus_write_int(&initial,0);
	ipcbus_write_key(&initial,"total");ipcbus_write_int(&initial,0);
	ipcbus_write_key(&initial,"truncated");ipcbus_write_bool(&initial,false);
	ipcbus_write_key(&initial,"zones");ipcbus_write_array_begin(&initial);
	ipcbus_write_array_end(&initial);
	ipcbus_write_map_end(&initial);
	if(initial.error)result=initial.error;
	else result=ipcbus_create_property_writer(service->bus,service->path,"Status",
		IPCBUS_PROP_READONLY,&initial,NULL,NULL);
	ipcbus_writer_fini(&initial);
	if(result<0)goto fail;
	service->status=result;
	if(ipcbus_chmod(service->status,0444)<0)goto fail;
	service->active=true;
	service->status_dirty=true;
	{
		thermal_snapshot*initial_previous=calloc(1,sizeof(*initial_previous));
		if(!initial_previous){
			errno=ENOMEM;
			goto fail;
		}
		seed_previous_snapshot(service,initial_previous);
		if (discover(service, service->snapshot, initial_previous)) {
			free(initial_previous);
			goto fail;
		}
		free(initial_previous);
	}
	if(clear_hangup_notifications(service,service->snapshot))goto fail;
	seed_notification_baselines(service);
	result=publish(service->status,service->snapshot);
	if(result<0)goto fail;
	queue_rising_notifications(service);
	if(reconcile_notifications(service))goto fail;
	if(save_notification_state(service))goto fail;
	return 0;
fail:
	{
		int saved=errno;
		thermal_service_close(service);
		errno=saved;
	}
	return -1;
}

int thermal_service_open(thermal_service*service,const char*path){
	return thermal_service_open_source(service,path,THERMAL_ZONE_ROOT);
}

int thermal_service_poll(thermal_service*service,int timeout_ms){
	uint64_t now,remaining;
	int wait_ms=timeout_ms,result;
	if(!service||!service->active){
		errno=EINVAL;
		return -1;
	}
	service->poll_refreshed=false;
	if(service->notification_pending){
		now=now_ms();
		if(!service->notification_retry_at_ms||
		   now>=service->notification_retry_at_ms)wait_ms=0;
		else{
			remaining=service->notification_retry_at_ms-now;
			if(wait_ms<0||remaining<(uint64_t)wait_ms)
				wait_ms=remaining>INT_MAX?INT_MAX:(int)remaining;
		}
	}
	result=ipcbus_poll(service->bus,wait_ms);
	if(result>=0&&notification_retry_due(service)){
		(void)thermal_service_refresh(service);
		service->poll_refreshed=true;
	}
	return result;
}

int thermal_service_refresh(thermal_service*service){
	int result;
	thermal_snapshot*next;
	bool changed,retry_notification;
	if(!service||!service->active){
		errno=EINVAL;
		return -1;
	}
	retry_notification=notification_retry_due(service);
	next=calloc(1,sizeof(*next));
	if(!next){
		if(retry_notification)schedule_notification_retry(service);
		return -1;
	}
	result = discover(service, next, service->snapshot);
	if(result){
		free(next);
		if(retry_notification)schedule_notification_retry(service);
		if(result>0){errno=result;return -1;}
		return result;
	}
	if(clear_hangup_notifications(service,next)){
		free(next);
		return -1;
	}
	changed=memcmp(next,service->snapshot,sizeof(*next))!=0||
		service->status_dirty;
	if(changed){
		result=publish(service->status,next);
		if(result<0){
			service->status_dirty=true;
			free(next);
			if(retry_notification)schedule_notification_retry(service);
			return result;
		}
		service->status_dirty=false;
	}
	memcpy(service->snapshot,next,sizeof(*next));
	queue_rising_notifications(service);
	if(reconcile_notifications(service)){
		free(next);
		return -1;
	}
	free(next);
	if(retry_notification)reconcile_pending_notifications(service);
	if(save_notification_state(service))return -1;
	return 0;
}

int thermal_service_close(thermal_service*service){
	int saved=0;
	if(!service){
		errno=EINVAL;
		return -1;
	}
	if(service->notification_state>=0&&service->notified&&
	   save_notification_state(service)<0)saved=errno;
	service->active=false;
	if(service->status>=0&&ipcbus_close(service->status)<0)saved=errno;
	if(service->changed>=0&&ipcbus_close(service->changed)<0)saved=errno;
	if(service->names>=0&&ipcbus_close(service->names)<0)saved=errno;
	if(service->events>=0&&ipcbus_close(service->events)<0)saved=errno;
	if(service->notification_state>=0&&service->notified&&
	   ipcbus_close(service->notification_state)<0)saved=errno;
	if(service->bus>=0&&ipcbus_destroy(service->bus)<0)saved=errno;
	service->status=-1;
	service->changed=-1;
	service->events=-1;
	service->names=-1;
	service->bus=-1;
	service->notification_state=-1;
	service->notification_pending=false;
	service->notification_reconcile_all=false;
	service->notification_hangup_count=0;
	free(service->notification_hangup_paths);
	service->notification_hangup_paths=NULL;
	service->poll_refreshed=false;
	service->notification_retry_at_ms=0;
	service->notification_retry_delay_ms=0;
	free(service->snapshot);
	service->snapshot=NULL;
	free(service->notified);
	service->notified=NULL;
	free(service->zone_logs);
	service->zone_logs = NULL;
	service->zone_log_count = 0;
	service->zone_log_capacity = 0;
	service->zone_log_emitted = 0;
	if(saved){errno=saved;return -1;}
	return 0;
}
