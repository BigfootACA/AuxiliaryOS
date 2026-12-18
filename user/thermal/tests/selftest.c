/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../thermal.h"
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>

#define TEST_PATH "/test/power"
#define TEST_SOURCE TEST_PATH
#define TEST_ZONE_PATH TEST_SOURCE "/zone/test-owner/zone0"
#define MALFORMED_ZONE_PATH TEST_SOURCE "/zone/test-owner/zone1"

static char test_path[64];


static unsigned passed,failed;

struct thermal_save_fault{
	int errors[3];
	unsigned next;
};

static struct thermal_save_fault*notification_save_fault;

static int notification_state_write_fault(thermal_service*service,
	ipcbus_writer*writer){
	int error=EIO;
	if(notification_save_fault){
		if(notification_save_fault->next<3)
			error=notification_save_fault->errors[
				notification_save_fault->next++];
		errno=error;
		return -1;
	}
	return ipcbus_property_set_writer(service->notification_state,writer);
}

typedef struct thermal_test_order thermal_test_order;
typedef struct thermal_test_event thermal_test_event;

struct thermal_test_event{
	unsigned count;
	int64_t temperature_mc;
	int64_t status_temperature_mc;
	uint32_t trip_index;
	uint32_t level;
	char zone[64];
	char trip[32];
	bool throttled;
	int status_revision;
	int status_level;
	thermal_service*service;
	thermal_test_order*order;
	int client;
};

typedef struct thermal_test_source thermal_test_source;

struct thermal_test_source{
	int bus;
	int info;
	int temperature;
	int trips;
};

struct thermal_test_order{
	unsigned status_changed;
	unsigned event_changed;
	int64_t status_revision;
	int64_t status_temperature_mc;
	int status_read;
};

static void status_order_callback(int bus,int subscription,
	const ipcbus_message*message,void*userdata){
	thermal_test_order*order=userdata;
	thermal_snapshot*snapshot=calloc(1,sizeof(*snapshot));
	(void)bus;(void)subscription;
	if(!snapshot)return;
	if(message->type==IPCBUS_MSG_CHANGED){
		order->status_changed++;
		order->status_read=thermal_client_status(bus,test_path,snapshot);
		order->status_revision=(int64_t)snapshot->revision;
		order->status_temperature_mc=snapshot->count?
			snapshot->zones[0].temperature_mc:INT64_MIN;
		free(snapshot);
	}
}

static void check(bool condition,const char*what){
	if(condition)passed++;
	else failed++,printf("FAIL: %s\n",what);
}

static int open_service_path(thermal_service*service,unsigned test_id){
	snprintf(test_path,sizeof(test_path),TEST_PATH "/service%u",test_id);
	return thermal_service_open_source(service,test_path,TEST_SOURCE);
}

static void check_mode(int bus,const char*path,const char*name,
	unsigned kind,mode_t expected,const char*what){
	ipcbus_result listing={0};
	bool found=false;
	if(ipcbus_list(bus,path,&listing)<0){
		check(false,what);
		return;
	}
	for(size_t index=0;index<ipcbus_view_count(listing.value);index++){
		ipcbus_view row=ipcbus_view_at(listing.value,index);
		const char*row_path=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		const char*row_name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t row_kind,mode;
		if(!row_path||!row_name||strcmp(row_path,path)||strcmp(row_name,name))
			continue;
		found=ipcbus_view_int(ipcbus_view_get(row,"kind"),&row_kind)&&
			row_kind==kind&&
			ipcbus_view_int(ipcbus_view_get(row,"mode"),&mode)&&
			mode==expected;
		break;
	}
	ipcbus_result_release(bus,&listing);
	check(found,what);
}

static bool read_notification_state(int bus,const char*path,bool*pending,
	bool*reconcile_all,bool*zone_pending){
	ipcbus_result result={0};
	ipcbus_view zones;
	const char*integrity;
	bool state_pending,state_reconcile_all;
	bool found=false;
	if(ipcbus_read_property(bus,path,"NotificationState",&result))return false;
	if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_MAP||
	   !(integrity=ipcbus_view_string(
		ipcbus_view_get(result.value,"integrity"),NULL))||
	   strcmp(integrity,"ipcbus-atomic-v1")||
	   !ipcbus_view_bool(ipcbus_view_get(result.value,"pending"),
		&state_pending)||
	   !ipcbus_view_bool(ipcbus_view_get(result.value,"reconcile_all"),
		&state_reconcile_all)){
		ipcbus_result_release(bus,&result);
		return false;
	}
	zones=ipcbus_view_get(result.value,"zones");
	if(ipcbus_view_type(zones)!=IPCBUS_TYPE_ARRAY){
		ipcbus_result_release(bus,&result);
		return false;
	}
	*pending=state_pending;
	*reconcile_all=state_reconcile_all;
	*zone_pending=false;
	for(size_t index=0;index<ipcbus_view_count(zones);index++){
		ipcbus_view value=ipcbus_view_at(zones,index);
		const char*row_path=ipcbus_view_string(
			ipcbus_view_get(value,"path"),NULL);
		bool row_pending;
		if(!row_path||strcmp(row_path,TEST_ZONE_PATH)||
		   !ipcbus_view_bool(ipcbus_view_get(value,"pending"),
			&row_pending))continue;
		*zone_pending=row_pending;
		found=true;
		break;
	}
	ipcbus_result_release(bus,&result);
	return found||(!state_pending&&!state_reconcile_all);
}

static bool read_notification_level(int bus,const char*path,uint32_t*level,
	bool*found){
	ipcbus_result result={0};
	ipcbus_view zones;
	bool matched=false;
	if(ipcbus_read_property(bus,path,"NotificationState",&result))return false;
	if(ipcbus_view_type(result.value)!=IPCBUS_TYPE_MAP){
		ipcbus_result_release(bus,&result);
		return false;
	}
	zones=ipcbus_view_get(result.value,"zones");
	if(ipcbus_view_type(zones)!=IPCBUS_TYPE_ARRAY){
		ipcbus_result_release(bus,&result);
		return false;
	}
	for(size_t index=0;index<ipcbus_view_count(zones);index++){
		ipcbus_view value=ipcbus_view_at(zones,index);
		const char*row_path=ipcbus_view_string(
			ipcbus_view_get(value,"path"),NULL);
		int64_t row_level;
		if(!row_path||strcmp(row_path,TEST_ZONE_PATH)||
		   !ipcbus_view_int(ipcbus_view_get(value,"level"),&row_level)||
		   row_level<THERMAL_LEVEL_NONE||row_level>THERMAL_LEVEL_CRITICAL)
			continue;
		*level=(uint32_t)row_level;
		matched=true;
		break;
	}
	ipcbus_result_release(bus,&result);
	*found=matched;
	return true;
}

static void abandon_service(thermal_service*service){
	service->notification_state=-1;
	(void)thermal_service_close(service);
}

enum notification_state_fixture{
	STATE_BAD_MISSING_FIELD,
	STATE_BAD_TYPE,
	STATE_BAD_DUPLICATE,
	STATE_BAD_OVERSIZE,
	STATE_BAD_PATH,
	STATE_BAD_CORRUPT,
	STATE_BAD_SEMANTIC,
	STATE_BAD_UNKNOWN_VERSION,
	STATE_BAD_TRUNCATED,
	STATE_BAD_INTEGRITY,
	STATE_VALID_MAP,
	STATE_V2,
	STATE_LEGACY_ARRAY,
	STATE_R12_MAP,
	STATE_RETRY_REMAINING,
};

static void write_state_row(ipcbus_writer*writer,const char*path,
	uint32_t level,bool pending){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"path");ipcbus_write_string(writer,path);
	ipcbus_write_key(writer,"level");ipcbus_write_int(writer,level);
	ipcbus_write_key(writer,"pending");ipcbus_write_bool(writer,pending);
	ipcbus_write_map_end(writer);
}

static int write_notification_state_fixture(int property,unsigned fixture){
	ipcbus_writer writer;
	char path[THERMAL_PATH_MAX];
	bool pending_value;
	bool r12_map=fixture==STATE_R12_MAP;
	bool v2=fixture==STATE_V2;
	bool retry_remaining=fixture==STATE_RETRY_REMAINING;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	pending_value=fixture!=STATE_BAD_SEMANTIC;
	if(fixture==STATE_BAD_CORRUPT){
		ipcbus_write_int(&writer,7);
	}else if(fixture==STATE_LEGACY_ARRAY){
		ipcbus_write_array_begin(&writer);
		write_state_row(&writer,TEST_ZONE_PATH,THERMAL_LEVEL_THROTTLED,true);
		ipcbus_write_array_end(&writer);
		}else if(v2){
			ipcbus_write_map_begin(&writer);
			ipcbus_write_key(&writer,"version");ipcbus_write_int(&writer,2);
			ipcbus_write_key(&writer,"pending");ipcbus_write_bool(&writer,true);
			ipcbus_write_key(&writer,"reconcile_all");
			ipcbus_write_bool(&writer,true);
			ipcbus_write_key(&writer,"retry_delay_ms");ipcbus_write_int(&writer,0);
			ipcbus_write_key(&writer,"retry_remaining_ms");
			ipcbus_write_int(&writer,0);
			ipcbus_write_key(&writer,"hangup");ipcbus_write_bool(&writer,true);
			ipcbus_write_key(&writer,"zones");ipcbus_write_array_begin(&writer);
			write_state_row(&writer,TEST_ZONE_PATH,THERMAL_LEVEL_THROTTLED,true);
			ipcbus_write_array_end(&writer);
			ipcbus_write_map_end(&writer);
		}else if(r12_map){
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"pending");ipcbus_write_bool(&writer,true);
		ipcbus_write_key(&writer,"reconcile_all");ipcbus_write_bool(&writer,true);
		ipcbus_write_key(&writer,"zones");ipcbus_write_array_begin(&writer);
		write_state_row(&writer,TEST_ZONE_PATH,THERMAL_LEVEL_THROTTLED,true);
		ipcbus_write_array_end(&writer);
		ipcbus_write_map_end(&writer);
	}else{
		ipcbus_write_map_begin(&writer);
		if(fixture!=STATE_BAD_MISSING_FIELD){
			ipcbus_write_key(&writer,"version");ipcbus_write_int(&writer,
				fixture==STATE_BAD_UNKNOWN_VERSION?99:3);
			ipcbus_write_key(&writer,"integrity");
			ipcbus_write_string(&writer,
				fixture==STATE_BAD_INTEGRITY?"bad":"ipcbus-atomic-v1");
		}
		ipcbus_write_key(&writer,"pending");
		if(fixture==STATE_BAD_TYPE)ipcbus_write_int(&writer,1);
		else ipcbus_write_bool(&writer,pending_value);
			ipcbus_write_key(&writer,"reconcile_all");
			ipcbus_write_bool(&writer,fixture==STATE_BAD_SEMANTIC);
			if(fixture!=STATE_BAD_MISSING_FIELD)
			ipcbus_write_key(&writer,"retry_delay_ms");
			if(fixture!=STATE_BAD_MISSING_FIELD)ipcbus_write_int(&writer,
				fixture==STATE_VALID_MAP?30000:retry_remaining?30000:0);
			if(fixture!=STATE_BAD_MISSING_FIELD){
				ipcbus_write_key(&writer,"retry_remaining_ms");
				ipcbus_write_int(&writer,retry_remaining?30000:0);
				ipcbus_write_key(&writer,"hangups");
				ipcbus_write_array_begin(&writer);
				ipcbus_write_array_end(&writer);
			}
			if(fixture==STATE_BAD_TRUNCATED){
				ipcbus_write_key(&writer,"truncated");
				ipcbus_write_bool(&writer,true);
				ipcbus_write_map_end(&writer);
				result=ipcbus_property_set_writer(property,&writer);
				ipcbus_writer_fini(&writer);
				return result;
			}
		ipcbus_write_key(&writer,"zones");
		ipcbus_write_array_begin(&writer);
		if(fixture==STATE_BAD_DUPLICATE){
			write_state_row(&writer,TEST_ZONE_PATH,THERMAL_LEVEL_THROTTLED,true);
			write_state_row(&writer,TEST_ZONE_PATH,THERMAL_LEVEL_CRITICAL,true);
		}else if(fixture==STATE_BAD_OVERSIZE){
			for(size_t index=0;index<=THERMAL_STATUS_MAX;index++){
				snprintf(path,sizeof(path),TEST_SOURCE "/zone/test-owner/zone%zu",
					index);
				write_state_row(&writer,path,THERMAL_LEVEL_NONE,false);
			}
		}else if(fixture==STATE_BAD_PATH){
			write_state_row(&writer,"/not/thermal/zone",THERMAL_LEVEL_NONE,false);
		}else{
			write_state_row(&writer,TEST_ZONE_PATH,THERMAL_LEVEL_THROTTLED,true);
		}
		ipcbus_write_array_end(&writer);
		if(fixture==STATE_BAD_MISSING_FIELD){
			ipcbus_write_key(&writer,"legacy");ipcbus_write_bool(&writer,false);
		}
		ipcbus_write_map_end(&writer);
	}
	result=ipcbus_property_set_writer(property,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int create_property(int bus,const char*path,const char*name,
	const char*key,const char*text){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,key);ipcbus_write_string(&writer,text);
	ipcbus_write_map_end(&writer);
	result=ipcbus_create_property_writer(bus,path,name,IPCBUS_PROP_READONLY,
		&writer,NULL,NULL);
	ipcbus_writer_fini(&writer);
	return result;
}

static int create_overlong_type(int bus,const char*path){
	char type[80];
	memset(type,'x',sizeof(type)-1);
	type[sizeof(type)-1]=0;
	return create_property(bus,path,"Info","type",type);
}

static int write_temperature(int prop,int64_t value){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"value_mc");ipcbus_write_int(&writer,value);
	ipcbus_write_key(&writer,"sample_ns");ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"error");ipcbus_write_int(&writer,0);
	ipcbus_write_map_end(&writer);
	result=ipcbus_property_set_writer(prop,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int write_temperature_error(int prop,int64_t error){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"value_mc");ipcbus_write_null(&writer);
	ipcbus_write_key(&writer,"sample_ns");ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"error");ipcbus_write_int(&writer,error);
	ipcbus_write_map_end(&writer);
	result=ipcbus_property_set_writer(prop,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int write_temperature_missing_error(int prop){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"value_mc");ipcbus_write_int(&writer,125000);
	ipcbus_write_key(&writer,"sample_ns");ipcbus_write_int(&writer,1);
	ipcbus_write_map_end(&writer);
	result=ipcbus_property_set_writer(prop,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int create_temperature(int bus,const char*path,int64_t value){
	int prop=ipcbus_create_property(bus,path,"Temperature",IPCBUS_PROP_READONLY,
		NULL,NULL,NULL);
	if(prop<0)return -1;
	if(write_temperature(prop,value)<0){
		ipcbus_close(prop);
		return -1;
	}
	return prop;
}

static int write_trips(int prop,const char*const*types,
	const int64_t*temperatures,const bool*tripped,size_t count){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	for(size_t index=0;index<count;index++){
		ipcbus_write_map_begin(&writer);
		ipcbus_write_key(&writer,"index");ipcbus_write_int(&writer,index);
		ipcbus_write_key(&writer,"type");ipcbus_write_string(&writer,types[index]);
		ipcbus_write_key(&writer,"temperature_mc");
		ipcbus_write_int(&writer,temperatures[index]);
		ipcbus_write_key(&writer,"hysteresis_mc");ipcbus_write_int(&writer,5000);
		ipcbus_write_key(&writer,"tripped");ipcbus_write_bool(&writer,tripped[index]);
		ipcbus_write_key(&writer,"writable");ipcbus_write_bool(&writer,false);
		ipcbus_write_map_end(&writer);
	}
	ipcbus_write_array_end(&writer);
	result=ipcbus_property_set_writer(prop,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int write_malformed_trips(int prop){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_array_begin(&writer);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"index");ipcbus_write_int(&writer,0);
	ipcbus_write_key(&writer,"type");ipcbus_write_string(&writer,"critical");
	ipcbus_write_key(&writer,"temperature_mc");ipcbus_write_int(&writer,125000);
	ipcbus_write_map_end(&writer);
	ipcbus_write_array_end(&writer);
	result=ipcbus_property_set_writer(prop,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

enum malformed_trips_kind{
	MALFORMED_TRIPS_SCALAR,
	MALFORMED_TRIPS_STRING,
	MALFORMED_TRIPS_MAP,
};

static int write_malformed_trips_container(int prop,
	enum malformed_trips_kind kind){
	ipcbus_writer writer;
	int result;
	ipcbus_writer_init(&writer,NULL,0);
	if(kind==MALFORMED_TRIPS_SCALAR)ipcbus_write_int(&writer,1);
	else if(kind==MALFORMED_TRIPS_STRING)
		ipcbus_write_string(&writer,"not-an-array");
	else{
		ipcbus_write_map_begin(&writer);
		ipcbus_write_map_end(&writer);
	}
	result=ipcbus_property_set_writer(prop,&writer);
	ipcbus_writer_fini(&writer);
	return result;
}

static int create_trips(int bus,const char*path,const char*const*types,
	const int64_t*temperatures,const bool*tripped,size_t count){
	int prop=ipcbus_create_property(bus,path,"Trips",IPCBUS_PROP_READONLY,
		NULL,NULL,NULL);
	if(prop<0)return -1;
	if(write_trips(prop,types,temperatures,tripped,count)<0){
		ipcbus_close(prop);
		return -1;
	}
	return prop;
}

static int create_single_trip(int bus,const char*path,const char*type,
	int64_t temperature,bool tripped){
	const char*const types[]={type};
	const int64_t temperatures[]={temperature};
	const bool states[]={tripped};
	return create_trips(bus,path,types,temperatures,states,1);
}

static int source_open_named(thermal_test_source*source,const char*path,
	const char*zone_name,int64_t temperature,const char*const*types,
	const int64_t*trip_temperatures,const bool*states,size_t trip_count){
	memset(source,0,sizeof(*source));
	source->bus=source->info=source->temperature=source->trips=-1;
	source->bus=ipcbus_create();
	if(source->bus<0)return -1;
	source->info=create_property(source->bus,path,"Info","type",zone_name);
	source->temperature=create_temperature(source->bus,path,temperature);
	source->trips=create_trips(source->bus,path,types,
		trip_temperatures,states,trip_count);
	if(source->info<0||source->temperature<0||source->trips<0)return -1;
	return 0;
}

static int source_open(thermal_test_source*source,int64_t temperature,
	const char*const*types,const int64_t*trip_temperatures,
	const bool*states,size_t trip_count){
	return source_open_named(source,TEST_ZONE_PATH,"event-zone",temperature,
		types,trip_temperatures,states,trip_count);
}

static void source_close(thermal_test_source*source){
	if(source->trips>=0)ipcbus_close(source->trips);
	if(source->temperature>=0)ipcbus_close(source->temperature);
	if(source->info>=0)ipcbus_close(source->info);
	if(source->bus>=0)ipcbus_destroy(source->bus);
	memset(source,0,sizeof(*source));
	source->bus=source->info=source->temperature=source->trips=-1;
}

static bool status_is_unavailable_at_level(thermal_service*service,
	uint32_t level){
	thermal_snapshot*snapshot=calloc(1,sizeof(*snapshot));
	bool result=false;
	if(!snapshot||!service||thermal_client_status(service->bus,test_path,snapshot)){
		free(snapshot);
		return false;
	}
	for(size_t index=0;index<snapshot->count;index++){
		thermal_status*status=&snapshot->zones[index];
		if(strcmp(status->path,TEST_ZONE_PATH))continue;
		result=snapshot->level==level&&status->level==level&&
			!status->available&&status->throttled;
		break;
	}
	free(snapshot);
	return result;
}

static int source_inject(thermal_test_source*source,thermal_service*service,
	const char*trip_type,unsigned trip_index,int64_t temperature,
	uint64_t sequence){
	ipcbus_message message={.type=IPCBUS_MSG_EVENT,.path=TEST_ZONE_PATH};
	ipcbus_writer writer;
	const void*data;
	size_t length;
	(void)source;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"trip");ipcbus_write_int(&writer,trip_index);
	ipcbus_write_key(&writer,"direction");ipcbus_write_string(&writer,"rising");
	ipcbus_write_key(&writer,"trip_type");ipcbus_write_string(&writer,trip_type);
	ipcbus_write_key(&writer,"zone_name");ipcbus_write_string(&writer,"event-zone");
	ipcbus_write_key(&writer,"temperature_mc");ipcbus_write_int(&writer,temperature);
	ipcbus_write_key(&writer,"sequence");ipcbus_write_int(&writer,sequence);
	ipcbus_write_key(&writer,"monotonic_ns");ipcbus_write_int(&writer,sequence);
	ipcbus_write_map_end(&writer);
	if(ipcbus_writer_finish(&writer,&data,&length)){
		ipcbus_writer_fini(&writer);
		return -1;
	}
	message.value=ipcbus_view_root(data,length,NULL);
	thermal_service_kernel_event(service,&message);
	ipcbus_writer_fini(&writer);
	return 0;
}

static int inject_event_direct(thermal_service*service,const char*path,
	const char*zone_name,const char*trip_type,unsigned trip_index,
	int64_t temperature,uint64_t sequence,const char*direction){
	ipcbus_message message={.type=IPCBUS_MSG_EVENT,.path=path};
	ipcbus_writer writer;
	const void*data;
	size_t length;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"trip");ipcbus_write_int(&writer,trip_index);
	ipcbus_write_key(&writer,"direction");ipcbus_write_string(&writer,direction);
	ipcbus_write_key(&writer,"trip_type");ipcbus_write_string(&writer,trip_type);
	ipcbus_write_key(&writer,"zone_name");ipcbus_write_string(&writer,zone_name);
	ipcbus_write_key(&writer,"temperature_mc");ipcbus_write_int(&writer,temperature);
	ipcbus_write_key(&writer,"sequence");ipcbus_write_int(&writer,sequence);
	ipcbus_write_key(&writer,"monotonic_ns");ipcbus_write_int(&writer,sequence);
	ipcbus_write_map_end(&writer);
	if(ipcbus_writer_finish(&writer,&data,&length)){
		ipcbus_writer_fini(&writer);
		return -1;
	}
	message.value=ipcbus_view_root(data,length,NULL);
	thermal_service_kernel_event(service,&message);
	ipcbus_writer_fini(&writer);
	return 0;
}

static void wait_for_changed(thermal_test_event*event,unsigned count){
	unsigned attempt;
	for(attempt=0;attempt<8&&event->count<count;attempt++)
		(void)ipcbus_poll(event->client,100);
	while(ipcbus_poll(event->client,0)==1);
}

static int inject_lost(thermal_service*service,const char*path,uint64_t lost){
	ipcbus_message message={.type=IPCBUS_MSG_LOST,.path=path,.lost=lost};
	thermal_service_kernel_event(service,&message);
	return 0;
}

static int inject_hangup(thermal_service*service){
	ipcbus_message message={.type=IPCBUS_MSG_HANGUP};
	thermal_service_kernel_event(service,&message);
	return 0;
}

static int inject_hangup_path(thermal_service*service,const char*path){
	ipcbus_message message={.type=IPCBUS_MSG_HANGUP,.path=path};
	thermal_service_kernel_event(service,&message);
	return 0;
}

static int inject_name_event(thermal_service*service,uint32_t type,
	const char*path){
	ipcbus_message message={.type=type,.path=path};
	thermal_service_kernel_event(service,&message);
	return 0;
}

static int source_inject_path(thermal_test_source*source,thermal_service*service,
	const char*path,const char*zone_name,const char*trip_type,
	unsigned trip_index,int64_t temperature,uint64_t sequence){
	(void)source;
	return inject_event_direct(service,path,zone_name,trip_type,trip_index,
		temperature,sequence,"rising");
}

static void test_event(int bus,int subscription,const ipcbus_message*message,
	void*userdata);

static int prepare_event_source(thermal_test_source*source,
	thermal_service*service,int client,thermal_test_event*event,unsigned test_id){
	static const char*const types[]={"passive"};
	const int64_t temperatures[]={95000};
	const bool states[]={true};
	int handle;
	if(source_open(source,85000,types,temperatures,states,1))return -1;
	if(open_service_path(service,test_id))return -1;
	handle=thermal_client_subscribe(client,test_path,test_event,event);
	if(handle<0)return -1;
	check(ipcbus_poll(client,100)==1,"the App observes the subscription");
	return handle;
}

static void close_event_source(thermal_test_source*source,
	thermal_service*service,int handle,int client){
	if(handle>=0)ipcbus_close(handle);
	source_close(source);
	if(client>=0)ipcbus_destroy(client);
	check(thermal_service_close(service)==0,"the event source service closes");
}

static void test_service_close_partial(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1};
	check(thermal_service_open_source(&service,NULL,TEST_SOURCE)<0,
		"an invalid open is rejected before service initialization");
	check(thermal_service_close(&service)==0,
		"closing after an open-before-initialization failure is safe");
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1};
	service.snapshot=calloc(1,sizeof(*service.snapshot));
	service.notification_state=0;
	check(thermal_service_close(&service)==0,
		"closing a partially initialized service is safe");
}

static void test_notification_state_immediate_save(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	bool pending,reconcile_all,zone_pending;
	int saved_status;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,22)){
		check(false,"the immediate notification-save source and service open");
		goto close_service;
	}
	check(write_temperature(source.temperature,95000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0,
		"the immediate notification-save source rises");
	saved_status=service.status;
	service.status=-1;
	check(source_inject(&source,&service,"passive",0,95000,22)==0&&
		service.notification_pending,
		"the rising event remains pending after Status publish fails");
	service.status=saved_status;
	check(read_notification_state(service.bus,test_path,&pending,
		&reconcile_all,&zone_pending)&&pending&&!reconcile_all&&zone_pending,
		"the rising pending state is saved before refresh returns");
close_service:
	if(service.active)check(thermal_service_close(&service)==0,
		"the immediate notification-save service closes");
	source_close(&source);
}

static void test_restart_global_notification_state(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	bool pending,reconcile_all,zone_pending;
	int client=-1,handle=-1;
	client=ipcbus_create();
	check(client>=0,"the global notification-state App client opens");
	event.client=client;
	if(client<0)goto close_event_source;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,23)){
		check(false,"the global notification-state source and service open");
		goto close_event_source;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the global notification-state App subscribes");
	if(handle<0)goto close_event_source;
	check(ipcbus_poll(client,100)==1,
		"the global notification-state subscription is observed");
	check(write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0&&
		write_temperature_error(source.temperature,5)==0,
		"the LOST source becomes throttled but temporarily unavailable");
	check(inject_lost(&service,TEST_ZONE_PATH,1)==0&&
		service.notification_pending&&service.notification_reconcile_all&&
		service.snapshot&&service.snapshot->count==1&&
		!service.snapshot->zones[0].available,
		"LOST schedules reconciliation for the unavailable zone");
	check(read_notification_state(service.bus,test_path,&pending,
		&reconcile_all,&zone_pending)&&pending&&reconcile_all,
		"LOST global reconciliation is saved immediately");
	check(thermal_service_close(&service)==0,
		"the unavailable LOST service closes before restart");
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	check(open_service_path(&service,23)==0,
		"the unavailable LOST service reopens");
	if(service.active){
		check(service.notification_pending&&service.notification_reconcile_all,
			"global reconciliation survives restart");
		if(handle>=0){ipcbus_close(handle);handle=-1;}
		event.count=0;
		handle=thermal_client_subscribe(client,test_path,test_event,&event);
		check(handle>=0,"a new App subscribes after global reconciliation restart");
		if(handle>=0)check(ipcbus_poll(client,100)==1,
			"the global reconciliation restart subscription is observed");
		check(write_temperature(source.temperature,95000)==0,
			"the LOST source recovers after restart");
		service.notification_retry_at_ms=0;
		check(thermal_service_poll(&service,0)>=0&&
			!service.notification_pending&&
			!service.notification_reconcile_all,
			"recovery retries the retained global reconciliation");
		wait_for_changed(&event,1);
		check(event.count==1&&event.level==THERMAL_LEVEL_THROTTLED,
			"recovered global reconciliation emits one Changed");
		check(thermal_service_close(&service)==0,
			"the recovered LOST service closes before HANGUP coverage");
		service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,
			.status=-1,.notification_state=-1,.active=true};
		check(open_service_path(&service,24)==0,
			"the unavailable HANGUP service opens");
		if(service.active){
			if(handle>=0){ipcbus_close(handle);handle=-1;}
			event.count=0;
			handle=thermal_client_subscribe(client,test_path,test_event,
				&event);
			check(handle>=0,"the HANGUP service App subscribes");
			if(handle>=0)check(ipcbus_poll(client,100)==1,
				"the HANGUP service subscription is observed");
			check(write_temperature_error(source.temperature,6)==0,
				"the HANGUP source becomes temporarily unavailable");
			check(inject_hangup(&service)==0&&service.notification_pending&&
				service.notification_reconcile_all&&service.snapshot&&
				!service.snapshot->zones[0].available,
				"HANGUP schedules reconciliation for the unavailable zone");
			check(read_notification_state(service.bus,test_path,&pending,
				&reconcile_all,&zone_pending)&&pending&&reconcile_all,
				"HANGUP global reconciliation is saved immediately");
			check(thermal_service_close(&service)==0,
				"the unavailable HANGUP service closes before restart");
			service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,
				.status=-1,.notification_state=-1,.active=true};
			check(open_service_path(&service,24)==0,
				"the unavailable HANGUP service reopens");
			if(service.active){
				check(service.notification_pending&&
					service.notification_reconcile_all,
					"HANGUP global reconciliation survives restart");
				if(handle>=0){ipcbus_close(handle);handle=-1;}
				event.count=0;
				handle=thermal_client_subscribe(client,test_path,
					test_event,&event);
				check(handle>=0,
					"a new App subscribes after HANGUP reconciliation restart");
				if(handle>=0)check(ipcbus_poll(client,100)==1,
					"the HANGUP restart subscription is observed");
				check(write_temperature(source.temperature,95000)==0,
					"the HANGUP source recovers after restart");
				service.notification_retry_at_ms=0;
				check(thermal_service_poll(&service,0)>=0&&
					!service.notification_pending&&
					!service.notification_reconcile_all,
					"HANGUP recovery retries the retained reconciliation");
				wait_for_changed(&event,1);
				check(event.count==1&&
					event.level==THERMAL_LEVEL_THROTTLED,
					"HANGUP recovery emits one Changed");
				check(thermal_service_refresh(&service)==0,
					"a refresh after HANGUP recovery succeeds");
				wait_for_changed(&event,2);
				check(event.count==1,
					"HANGUP recovery does not repeat Changed");
			}
		}
	}
close_event_source:
	if(handle>=0)ipcbus_close(handle);
	if(service.active)check(thermal_service_close(&service)==0,
		"the global notification-state service closes");
	if(client>=0)ipcbus_destroy(client);
	source_close(&source);
}

static void test_notification_state_schema(void){
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	static const unsigned bad_fixtures[]={STATE_BAD_MISSING_FIELD,
		STATE_BAD_TYPE,STATE_BAD_DUPLICATE,STATE_BAD_OVERSIZE,
		STATE_BAD_PATH,STATE_BAD_CORRUPT,STATE_BAD_SEMANTIC,
		STATE_BAD_UNKNOWN_VERSION,STATE_BAD_TRUNCATED,
		STATE_BAD_INTEGRITY};
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)){
		check(false,"the notification-state schema source opens");
		return;
	}
	for(size_t index=0;index<sizeof(bad_fixtures)/sizeof(bad_fixtures[0]);index++){
		thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
			.notification_state=-1,.active=true};
		unsigned test_id=30+(unsigned)index;
		check(open_service_path(&service,test_id)==0,
			"the schema fixture service opens before corruption");
		if(!service.active)continue;
		check(write_notification_state_fixture(service.notification_state,
			bad_fixtures[index])==0,
			"the schema fixture writes corrupted persistent state");
		abandon_service(&service);
		service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
			.notification_state=-1,.active=true};
		check(open_service_path(&service,test_id)==0,
			"malformed persistent state is discarded without blocking startup");
		if(service.active){
			check(service.notification_state_rebuilt,
				"malformed persistent state records a rebuild warning");
			check(!service.notification_pending&&
				!service.notification_reconcile_all&&
				service.notification_state_rebuilt,
				"malformed persistent state rebuilds a safe notification state");
			check(thermal_service_close(&service)==0,
				"the recovered malformed-state service closes");
		}
	}
	{
		thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
			.notification_state=-1,.active=true};
		ipcbus_writer writer;
		bool pending,reconcile_all,zone_pending;
		check(open_service_path(&service,50)==0,
			"the partial-write service opens");
		if(service.active){
			ipcbus_writer_init(&writer,NULL,0);
			ipcbus_write_map_begin(&writer);
			errno=0;
			check(ipcbus_property_set_writer(service.notification_state,
				&writer)<0&&(errno==EPROTO||errno==EINVAL),
				"a truncated property value is rejected before install");
			ipcbus_writer_fini(&writer);
			check(read_notification_state(service.bus,test_path,&pending,
				&reconcile_all,&zone_pending),
				"the previous whole value survives a rejected partial write");
			thermal_service_close(&service);
		}
	}
	{
		thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
			.notification_state=-1,.active=true};
		bool found=false;
		uint32_t level=THERMAL_LEVEL_NONE;
		check(write_temperature(source.temperature,95000)==0&&
			write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0,
			"the legacy state source enters throttled severity");
		check(open_service_path(&service,40)==0,
			"the legacy state service opens");
		if(service.active){
			check(write_notification_state_fixture(service.notification_state,
				STATE_LEGACY_ARRAY)==0,"the legacy array state writes");
			abandon_service(&service);
			service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,
				.status=-1,.notification_state=-1,.active=true};
			check(open_service_path(&service,40)==0,
				"the legacy array state is discarded without blocking startup");
			if(service.active){
				check(service.notification_state_rebuilt&&
					service.notification_pending&&
					!service.notification_reconcile_all,
					"the legacy array state rebuild queues throttled severity");
				check(read_notification_level(service.bus,test_path,&level,
				&found)&&found&&level==THERMAL_LEVEL_NONE,
				"the legacy array state resets its baseline before notification");
				thermal_service_close(&service);
			}
		}
		check(write_temperature(source.temperature,85000)==0&&
			write_trips(source.trips,types,temperatures,(const bool[]){false},1)==0,
			"the legacy state source returns to baseline");
	}
	{
		thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
			.notification_state=-1,.active=true};
		bool pending,reconcile_all,zone_pending;
		uint32_t level=THERMAL_LEVEL_NONE;
		bool found=false;
		check(write_temperature(source.temperature,95000)==0&&
			write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0,
			"the r12 migration source enters throttled severity");
		check(open_service_path(&service,45)==0,
			"the r12 migration service opens before legacy state is written");
		if(service.active){
			check(write_notification_state_fixture(service.notification_state,
				STATE_R12_MAP)==0,"the r12 three-key state writes");
			abandon_service(&service);
			service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,
				.status=-1,.notification_state=-1,.active=true};
			check(open_service_path(&service,45)==0,
				"the r12 three-key state is discarded on restart");
			if(service.active){
				check(service.notification_state_rebuilt&&
					service.notification_pending&&
					!service.notification_reconcile_all,
					"the r12 state rebuild queues throttled severity");
				check(read_notification_state(service.bus,test_path,&pending,
					&reconcile_all,&zone_pending)&&pending&&!reconcile_all&&
					zone_pending,"the r12 state rebuild persists a pending row");
				check(read_notification_level(service.bus,test_path,&level,&found)&&
					found&&level==THERMAL_LEVEL_NONE,
					"r12 throttled baseline is reset before notification");
				check(thermal_service_close(&service)==0,
					"the migrated r12 service closes");
			}
		}
	}
	{
		thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
			.notification_state=-1,.active=true};
		check(open_service_path(&service,41)==0,
			"the retry-delay state service opens");
		if(service.active){
			check(write_notification_state_fixture(service.notification_state,
				STATE_VALID_MAP)==0,"the retry-delay state writes");
			abandon_service(&service);
			service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,
				.status=-1,.notification_state=-1,.active=true};
			check(open_service_path(&service,41)==0,
				"the retry-delay state reopens");
			if(service.active){
				check(service.notification_pending&&
					service.notification_retry_delay_ms==30000,
					"restart preserves the bounded retry backoff");
				thermal_service_close(&service);
			}
		}
	}
	{
		thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
			.notification_state=-1,.active=true};
		check(write_temperature(source.temperature,95000)==0&&
			write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0,
			"the retry-deadline source enters throttled severity");
		check(open_service_path(&service,46)==0,
			"the retry-deadline service opens before state injection");
		if(service.active){
			check(write_notification_state_fixture(service.notification_state,
				STATE_RETRY_REMAINING)==0,
				"the remaining retry deadline state writes");
			abandon_service(&service);
			service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,
				.status=-1,.notification_state=-1,.active=true};
			check(open_service_path(&service,46)==0,
				"the retry-deadline state reopens");
			if(service.active){
				check(service.notification_pending&&
					service.notification_retry_at_ms>0,
					"restart restores a retry deadline still in the future");
				check(thermal_service_poll(&service,0)>=0&&
					service.notification_pending,
					"restart does not retry before the restored deadline");
				thermal_service_close(&service);
			}
		}
	}
	source_close(&source);
}

static void test_notification_mutation_persistence(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	int client=-1,handle=-1;
	uint32_t level=THERMAL_LEVEL_CRITICAL;
	bool found=false;
	client=ipcbus_create();
	check(client>=0,"the mutation persistence App opens");
	event.client=client;
	if(client<0)goto close_mutation;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,42)){
		check(false,"the falling mutation source and service open");
		goto close_mutation;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the mutation persistence App subscribes");
	if(handle<0)goto close_mutation;
	check(ipcbus_poll(client,100)==1,
		"the mutation persistence subscription is observed");
	check(write_temperature(source.temperature,95000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0&&
		source_inject(&source,&service,"passive",0,95000,42)==0,
		"the mutation persistence source rises");
	wait_for_changed(&event,1);
	check(event.count==1&&event.level==THERMAL_LEVEL_THROTTLED,
		"the initial mutation persistence Changed arrives");
	check(write_temperature(source.temperature,85000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){false},1)==0&&
		inject_event_direct(&service,TEST_ZONE_PATH,"event-zone","passive",
			0,85000,43,"falling")==0,
		"the falling event lowers the in-memory baseline");
	check(read_notification_level(service.bus,test_path,&level,&found)&&found&&
		level==THERMAL_LEVEL_NONE,
		"the falling baseline is persisted before final cleanup");
	check(write_temperature_error(source.temperature,9)==0,
		"the falling source becomes unavailable before the crash simulation");
	if(handle>=0){ipcbus_close(handle);handle=-1;}
	abandon_service(&service);
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	check(open_service_path(&service,42)==0,
		"the falling mutation service reopens after crash-like abort");
	if(service.active){
		event.count=0;
		handle=thermal_client_subscribe(client,test_path,test_event,&event);
		check(handle>=0,"the recovered mutation persistence App subscribes");
		if(handle>=0)check(ipcbus_poll(client,100)==1,
			"the recovered mutation subscription is observed");
		check(write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0&&
			write_temperature(source.temperature,95000)==0&&
			source_inject(&source,&service,"passive",0,95000,44)==0,
			"the recovered falling source rises again");
		wait_for_changed(&event,1);
		check(event.count==1,
			"the recovered falling baseline emits exactly one Changed");
	}
close_mutation:
	if(handle>=0)ipcbus_close(handle);
	if(service.active)thermal_service_close(&service);
	if(client>=0)ipcbus_destroy(client);
	source_close(&source);
}

static void test_hangup_removal_persistence(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	int client=-1,handle=-1,saved_status;
	uint32_t level=THERMAL_LEVEL_NONE;
	bool found=false;
	client=ipcbus_create();
	check(client>=0,"the HANGUP removal App opens");
	event.client=client;
	if(client<0)goto close_hangup;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,43)){
		check(false,"the HANGUP removal source and service open");
		goto close_hangup;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the HANGUP removal App subscribes");
	if(handle<0)goto close_hangup;
	if(handle>=0)check(ipcbus_poll(client,100)==1,
		"the HANGUP removal subscription is observed");
	check(write_temperature(source.temperature,95000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0&&
		source_inject(&source,&service,"passive",0,95000,45)==0,
		"the HANGUP removal source rises");
	wait_for_changed(&event,1);
	check(event.count==1,"the HANGUP removal baseline is established");
	check(ipcbus_destroy(source.bus)==0,
		"the HANGUP provider disappears");
	source.bus=source.info=source.temperature=source.trips=-1;
	saved_status=service.status;
	service.status=-1;
		check(inject_hangup_path(&service,TEST_ZONE_PATH "/Info")==0&&
			service.notification_pending,
		"HANGUP records a retry while final Status publish fails");
	check(read_notification_level(service.bus,test_path,&level,&found)&&!found,
		"HANGUP removes the zone state before the failed final save");
	service.status=saved_status;
	if(handle>=0){ipcbus_close(handle);handle=-1;}
	abandon_service(&service);
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	check(open_service_path(&service,43)==0,
		"the HANGUP removal service reopens after crash-like abort");
	if(service.active){
		check(source_open_named(&source,TEST_ZONE_PATH,"event-zone",95000,
			types,temperatures,(const bool[]){true},1)==0,
			"the HANGUP provider re-registers");
		event.count=0;
		handle=thermal_client_subscribe(client,test_path,test_event,&event);
		check(handle>=0,"the re-registered App subscribes");
		if(handle>=0)check(ipcbus_poll(client,100)==1,
			"the re-registered subscription is observed");
		check(write_temperature(source.temperature,95000)==0&&
			write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0&&
			source_inject(&source,&service,"passive",0,95000,46)==0,
			"the re-registered provider rises at the old severity");
		wait_for_changed(&event,1);
		check(event.count==1,
			"the removed zone baseline does not suppress the new Changed");
	}
close_hangup:
	if(handle>=0)ipcbus_close(handle);
	if(service.active)thermal_service_close(&service);
	if(client>=0)ipcbus_destroy(client);
	source_close(&source);
}

static void test_hangup_tombstone_persistence(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	int client=-1,handle=-1;
	client=ipcbus_create();
	check(client>=0,"the fallback HANGUP App opens");
	event.client=client;
	if(client<0)goto close_tombstone;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,47)){
		check(false,"the fallback HANGUP source and service open");
		goto close_tombstone;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the fallback HANGUP App subscribes");
	if(handle<0)goto close_tombstone;
	if(handle>=0)check(ipcbus_poll(client,100)==1,
		"the fallback HANGUP subscription is observed");
	check(write_temperature(source.temperature,95000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0&&
		source_inject(&source,&service,"passive",0,95000,47)==0,
		"the fallback HANGUP provider establishes a baseline");
	wait_for_changed(&event,1);
	check(event.count==1,"the fallback HANGUP baseline is delivered");
	check(write_temperature_error(source.temperature,11)==0,
		"the fallback HANGUP provider becomes unavailable");
	service.source[0]=0;
	check(inject_hangup_path(&service,TEST_ZONE_PATH "/Temperature")==0&&
		service.notification_pending,
		"fallback HANGUP is persisted before discovery failure");
	if(handle>=0){ipcbus_close(handle);handle=-1;}
	abandon_service(&service);
	source_close(&source);
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	check(open_service_path(&service,47)==0,
		"the fallback HANGUP service reopens after interruption");
	if(service.active){
		check(!service.notified[0].path[0],
			"the persisted HANGUP tombstone removes the stale baseline");
		check(source_open_named(&source,TEST_ZONE_PATH,"event-zone",95000,
			types,temperatures,(const bool[]){true},1)==0,
			"a same-severity provider re-registers after restart");
		event.count=0;
		handle=thermal_client_subscribe(client,test_path,test_event,&event);
		check(handle>=0,"the replacement provider App subscribes");
		if(handle>=0)check(ipcbus_poll(client,100)==1,
			"the replacement provider subscription is observed");
		check(source_inject(&source,&service,"passive",0,95000,48)==0,
			"the replacement provider emits the same severity");
		wait_for_changed(&event,1);
		check(event.count==1,
			"the replacement provider is not suppressed by the old baseline");
	}
close_tombstone:
	if(handle>=0)ipcbus_close(handle);
	if(service.active)thermal_service_close(&service);
	if(client>=0)ipcbus_destroy(client);
	source_close(&source);
}

static void test_event_ordering(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_order order={0};
	thermal_test_event event={.service=&service,.order=&order};
	int client=-1,handle=-1,status_watch=-1;
	client=ipcbus_create();
	check(client>=0,"the ordering App client opens");
	event.client=client;
	if(client<0)goto close_event_source;
	handle=prepare_event_source(&source,&service,client,&event,6);
	check(handle>=0,"the source starts below threshold before the event");
	if(handle<0)goto close_event_source;
	status_watch=ipcbus_watch_property(client,test_path,"Status",
		status_order_callback,&order);
	check(status_watch>=0,"the App watches Status for ordering");
	if(status_watch<0)goto close_event_source;
	while(ipcbus_poll(client,0)==1);
	order.status_changed=0;
	order.event_changed=0;
	check(write_temperature(source.temperature,95000)==0,
		"the source rises from 85000 mC after service startup");
	check(source_inject(&source,&service,"passive",0,95000,7)==0,
		"the passive event injects after the source update");
	for(unsigned attempt=0;attempt<6&&
	    (!order.status_changed||!event.count);attempt++)
		(void)ipcbus_poll(client,100);
	check(event.count==1&&event.temperature_mc==95000&&
	      event.level==THERMAL_LEVEL_THROTTLED&&event.trip_index==0&&
	      event.throttled&&!strcmp(event.trip,"passive")&&
	      event.status_temperature_mc==95000&&
	      order.status_changed==1&&order.event_changed==1&&
	      order.status_read==0&&order.status_revision==1&&
	      order.status_temperature_mc==95000,
		"the Changed payload equals the refreshed Status before delivery");
close_event_source:
	if(status_watch>=0)ipcbus_close(status_watch);
	close_event_source(&source,&service,handle,client);
}

static void test_batched_dts_events(void){
	static const char*const types[]={"passive","hot","critical",
		"active","active","active"};
	static const int64_t temperatures[]={95000,120000,125000,
		55000,65000,75000};
	static const bool states[]={true,true,true,true,true,true};
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	int client=-1,handle=-1,initial_count=0;
	client=ipcbus_create();
	check(client>=0,"the DTS-order App client opens");
	event.client=client;
	if(client<0)goto close_event_source;
	if(source_open(&source,26500,types,temperatures,states,6)||
	   open_service_path(&service,7)){
		check(false,"the DTS-order source and service open");
		goto close_event_source;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the DTS-order App subscribes to Changed");
	if(handle<0)goto close_event_source;
	check(ipcbus_poll(client,100)==1,"the DTS-order subscription is observed");
	check(write_temperature(source.temperature,125000)==0,
		"all six DTS trips rise in one sample");
	for(size_t index=0;index<6;index++)
		check(source_inject(&source,&service,types[index],index,
			temperatures[index],index+1)==0,
			"a DTS-order trip event injects");
	for(unsigned attempt=0;attempt<6&&event.count<1;attempt++)
		(void)ipcbus_poll(client,100);
	initial_count=event.count;
	check(initial_count==1&&event.level==THERMAL_LEVEL_CRITICAL&&
	      event.status_level==THERMAL_LEVEL_CRITICAL&&!strcmp(event.trip,"critical")&&
	      event.throttled,
		"one throttling Changed equals the final critical Status");
close_event_source:
	close_event_source(&source,&service,handle,client);
}

static void test_notification_severity(void){
	static const char*const warning_types[]={"active"};
	static const int64_t warning_temperatures[]={75000};
	static const bool warning_states[]={true};
	static const char*const throttled_types[]={"passive"};
	static const int64_t throttled_temperatures[]={95000};
	static const bool throttled_states[]={true};
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	int client=-1,handle=-1;
	unsigned attempt;
	client=ipcbus_create();
	check(client>=0,"the notification App client opens");
	event.client=client;
	if(client<0)goto close_event_source;
	if(source_open(&source,26500,warning_types,warning_temperatures,
	   warning_states,1)||open_service_path(&service,8)){
		check(false,"the warning source and service open");
		goto close_event_source;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the App subscribes to throttling Changed");
	if(handle<0)goto close_event_source;
	check(ipcbus_poll(client,100)==1,"the notification subscription is observed");
	check(write_temperature(source.temperature,75000)==0,
		"the warning source rises");
	check(source_inject(&source,&service,"active",0,75000,1)==0,
		"the warning event injects");
	for(attempt=0;attempt<6&&event.count<1;attempt++)
		(void)ipcbus_poll(client,100);
	while(ipcbus_poll(client,0)==1);
	check(event.count==0,"a warning-only rise emits no Changed");
	check(write_trips(source.trips,throttled_types,throttled_temperatures,
		throttled_states,1)==0,"the zone enters throttled severity");
	check(write_temperature(source.temperature,95000)==0,
		"the throttled source rises");
	check(source_inject(&source,&service,"passive",0,95000,2)==0,
		"the throttled event injects");
	for(attempt=0;attempt<6&&event.count<2;attempt++)
		(void)ipcbus_poll(client,100);
	while(ipcbus_poll(client,0)==1);
	check(event.count==1&&event.level==THERMAL_LEVEL_THROTTLED,
		"a throttled rise emits one Changed");
	check(write_temperature(source.temperature,95001)==0,
		"the throttled temperature changes without a new severity");
	check(source_inject(&source,&service,"passive",0,95001,3)==0,
		"the repeated throttled event injects");
	for(attempt=0;attempt<6&&event.count<2;attempt++)
		(void)ipcbus_poll(client,100);
	while(ipcbus_poll(client,0)==1);
	check(event.count==1,"an unchanged throttled severity does not repeat Changed");
close_event_source:
	close_event_source(&source,&service,handle,client);
}

static void test_second_zone_notification(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	thermal_test_source first={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_source second={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	int client=-1,handle=-1;
	unsigned attempt;
	char second_path[128];
	static const char*const first_types[]={"passive"};
	static const int64_t first_temperatures[]={95000};
	static const bool first_states[]={false};
	static const char*const second_types[]={"passive"};
	static const int64_t second_temperatures[]={95000};
	static const bool second_states[]={false};
	snprintf(second_path,sizeof(second_path),"%s/zone/test-owner/zone1",
		TEST_SOURCE);
	client=ipcbus_create();
	check(client>=0,"the second-zone App client opens");
	if(client<0)goto close_event_source;
	if(source_open_named(&first,TEST_ZONE_PATH,"event-zone",85000,
	   first_types,first_temperatures,first_states,1)||
	   source_open_named(&second,second_path,"second-zone",85000,
	   second_types,second_temperatures,second_states,1)||
	   open_service_path(&service,9)){
		check(false,"the two-zone source and service open");
		goto close_event_source;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the App subscribes to the second zone");
	if(handle<0)goto close_event_source;
	check(ipcbus_poll(client,100)==1,"the second-zone subscription is observed");
	check(write_temperature(first.temperature,95000)==0,
		"the first throttled zone rises");
	check(write_trips(first.trips,first_types,first_temperatures,
			(const bool[]){true},1)==0,
			"the first zone trip rises");
	check(source_inject(&first,&service,"passive",0,95000,1)==0,
		"the first throttled event injects");
	for(attempt=0;attempt<6&&event.count<2;attempt++)
		(void)ipcbus_poll(client,100);
	while(ipcbus_poll(client,0)==1);
	check(event.count==1,"the first zone emits one Changed");
	check(write_temperature(second.temperature,95000)==0,
		"the second throttled zone rises");
	check(write_trips(second.trips,second_types,second_temperatures,
			(const bool[]){true},1)==0,
			"the second zone trip rises");
	check(source_inject_path(&second,&service,second_path,"event-zone",
		"passive",0,95000,2)==0,"the second throttled event injects");
	for(attempt=0;attempt<6&&event.count<3;attempt++)
		(void)ipcbus_poll(client,100);
	while(ipcbus_poll(client,0)==1);
	check(event.count==2,"a distinct throttled zone emits one Changed");
	check(write_temperature(second.temperature,95001)==0,
		"the second zone changes without a new severity");
	check(source_inject_path(&second,&service,second_path,"event-zone",
		"passive",0,95001,3)==0,"the repeated second-zone event injects");
	for(attempt=0;attempt<6&&event.count<2;attempt++)
		(void)ipcbus_poll(client,100);
	check(event.count==2,"the second zone does not repeat Changed");
	check(inject_hangup_path(&service,TEST_ZONE_PATH "/Info")==0,
		"the first zone Info HANGUP is scoped");
	check(inject_hangup_path(&service,TEST_ZONE_PATH "/Temperature")==0,
		"the first zone Temperature HANGUP is scoped");
	{
		bool second_baseline=false;
		for(size_t index=0;index<THERMAL_STATUS_MAX;index++)
			if(!strcmp(service.notified[index].path,second_path)&&
			   service.notified[index].level>=THERMAL_LEVEL_THROTTLED)
				second_baseline=true;
		check(second_baseline,
			"one zone HANGUP does not clear another zone baseline");
	}
	check(inject_name_event(&service,IPCBUS_MSG_UP,
		TEST_ZONE_PATH "/Trips")==0,
		"the first zone Trips UP is scoped");
	{
		bool second_baseline=false;
		for(size_t index=0;index<THERMAL_STATUS_MAX;index++)
			if(!strcmp(service.notified[index].path,second_path)&&
			   service.notified[index].level>=THERMAL_LEVEL_THROTTLED)
				second_baseline=true;
		check(second_baseline,
			"one zone UP does not clear another zone baseline");
	}
close_event_source:
	if(handle>=0)ipcbus_close(handle);
	if(client>=0)ipcbus_destroy(client);
	if(service.active)check(thermal_service_close(&service)==0,
		"the second-zone service closes");
	else thermal_service_close(&service);
	source_close(&first);
	source_close(&second);
}

static void test_notification_zone_lifecycle(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	thermal_test_source first={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_source second={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	int client=-1,handle=-1;
	unsigned attempt;
	char second_path[128];
	static const char*const passive_types[]={"passive"};
	static const int64_t passive_temperatures[]={95000};
	static const bool passive_states[]={false};
	static const char*const critical_types[]={"passive","critical"};
	static const int64_t critical_temperatures[]={95000,125000};
	static const bool critical_states[]={false,false};
	snprintf(second_path,sizeof(second_path),"%s/zone/test-owner/zone1",
		TEST_SOURCE);
	client=ipcbus_create();
	check(client>=0,"the notification lifecycle App client opens");
	event.client=client;
	if(client<0)goto close_event_source;
	if(source_open_named(&first,TEST_ZONE_PATH,"event-zone",85000,
	   passive_types,passive_temperatures,passive_states,1)||
	   source_open_named(&second,second_path,"second-zone",85000,
		   critical_types,critical_temperatures,critical_states,2)||
	   open_service_path(&service,17)){
		check(false,"the lifecycle sources and service open");
		goto close_event_source;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the App subscribes to lifecycle Changed");
	if(handle<0)goto close_event_source;
	check(ipcbus_poll(client,100)==1,"the lifecycle subscription is observed");
	check(write_temperature(first.temperature,95000)==0,
		"the first zone enters throttled severity");
	check(write_trips(first.trips,passive_types,passive_temperatures,
			(const bool[]){true},1)==0,
			"the first lifecycle trip rises");
	check(source_inject(&first,&service,"passive",0,95000,1)==0,
		"the first zone rising event injects");
	for(attempt=0;attempt<6&&event.count<3;attempt++)
		(void)ipcbus_poll(client,100);
	check(event.count==1,"the first zone emits its first Changed");
	check(write_temperature(second.temperature,125000)==0,
		"the second zone enters critical severity");
	check(write_trips(second.trips,critical_types,critical_temperatures,
			(const bool[]){true,true},2)==0,
			"the second lifecycle trips rise");
	check(inject_event_direct(&service,second_path,"second-zone",
		"critical",1,125000,2,"rising")==0,
		"the second zone critical event injects");
	(void)ipcbus_poll(client,100);
	check(event.count==2&&event.level==THERMAL_LEVEL_CRITICAL,
		"the second zone emits its critical Changed");
	check(source_inject(&first,&service,"passive",0,95000,3)==0,
		"the first zone repeats its throttled event");
	(void)ipcbus_poll(client,100);
	check(event.count==2,"alternating zones do not repeat Changed");
	check(write_trips(second.trips,critical_types,critical_temperatures,
		(const bool[]){true,false},2)==0,"the second critical trip clears");
	check(write_temperature(second.temperature,95000)==0,
		"the second zone falls from critical to passive");
	check(inject_event_direct(&service,second_path,"second-zone",
		"critical",1,95000,3,"falling")==0,
		"the second zone critical falling event injects");
	(void)ipcbus_poll(client,100);
	check(event.count==2,"critical falling emits no Changed");
	check(write_trips(second.trips,critical_types,critical_temperatures,
		(const bool[]){true,true},2)==0,
		"the second critical trip rises again");
	check(write_temperature(second.temperature,125000)==0,
		"the second zone rises back to critical");
	check(inject_event_direct(&service,second_path,"second-zone",
		"critical",1,125000,4,"rising")==0,
		"the second zone critical re-rise event injects");
	(void)ipcbus_poll(client,100);
	check(event.count==3&&event.level==THERMAL_LEVEL_CRITICAL,
		"critical 3-to-2-to-3 re-arms Changed");
	check(write_trips(first.trips,passive_types,passive_temperatures,
		(const bool[]){false},1)==0,"the first zone trip clears");
	check(write_temperature(first.temperature,26500)==0,
		"the first zone falls below threshold");
	check(inject_event_direct(&service,TEST_ZONE_PATH,"event-zone",
		"passive",0,26500,5,"falling")==0,
		"the first zone falling event injects");
	(void)ipcbus_poll(client,100);
	check(event.count==3,"falling events emit no Changed");
	check(write_trips(first.trips,passive_types,passive_temperatures,
		(const bool[]){true},1)==0,"the first zone trip rises again");
	check(write_temperature(first.temperature,95000)==0,
		"the first zone rises again after falling");
	check(inject_event_direct(&service,TEST_ZONE_PATH,"event-zone",
		"passive",0,95000,6,"rising")==0,
		"the first zone re-rises event injects");
	(void)ipcbus_poll(client,100);
	check(event.count==4,"fall then rise emits a new Changed");
	close_event_source:
	if(handle>=0)ipcbus_close(handle);
	if(client>=0)ipcbus_destroy(client);
	if(service.active)check(thermal_service_close(&service)==0,
		"the lifecycle service closes");
	source_close(&first);
	source_close(&second);
}

static void test_notification_provider_reappear(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	int client=-1,handle=-1;
	unsigned attempt;
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	static const bool states[]={true};
	client=ipcbus_create();
	check(client>=0,"the provider-reappear App client opens");
	event.client=client;
	if(client<0)goto close_event_source;
	if(source_open_named(&source,TEST_ZONE_PATH,"event-zone",85000,
	   types,temperatures,states,1)||open_service_path(&service,18)){
		check(false,"the provider source and service open");
		goto close_event_source;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the App subscribes to provider lifecycle Changed");
	if(handle<0)goto close_event_source;
	check(ipcbus_poll(client,100)==1,"the provider subscription is observed");
	check(write_temperature(source.temperature,95000)==0,
		"the provider zone enters throttled severity");
	check(source_inject(&source,&service,"passive",0,95000,1)==0,
		"the provider first rising event injects");
	(void)ipcbus_poll(client,100);
	check(event.count==1,"the provider emits its first Changed");
	check(ipcbus_destroy(source.bus)==0,
		"the provider bus withdraws");
	source.bus=source.info=source.temperature=source.trips=-1;
	check(thermal_service_refresh(&service)==0,
		"the service refreshes after provider disappearance");
	check(service.notified&&service.notified[0].level==THERMAL_LEVEL_THROTTLED,
		"a missing snapshot alone does not clear the notification baseline");
	check(inject_hangup_path(&service,TEST_ZONE_PATH "/Info")==0&&
		service.notified&&service.notification_hangup_count>0&&
		!service.notified[0].path[0],
		"a provider HANGUP clears the baseline and retains its tombstone");
	check(source_open_named(&source,TEST_ZONE_PATH,"event-zone",85000,
	   types,temperatures,states,1)==0,"the provider re-registers");
	check(thermal_service_refresh(&service)==0,
		"the service refreshes after provider re-registration");
	check(write_temperature(source.temperature,95000)==0,
		"the re-registered provider rises");
	check(source_inject(&source,&service,"passive",0,95000,2)==0,
		"the re-registered provider rising event injects");
	for(attempt=0;attempt<6&&event.count<2;attempt++)
		(void)ipcbus_poll(client,100);
	while(ipcbus_poll(client,0)==1);
	check(event.count==2,"provider re-registration emits a new Changed");
close_event_source:
	if(handle>=0)ipcbus_close(handle);
	if(client>=0)ipcbus_destroy(client);
	if(service.active)check(thermal_service_close(&service)==0,
		"the provider-reappear service closes");
	source_close(&source);
}

static void test_refresh_downgrade_and_lost(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const critical_types[]={"passive","critical"};
	static const int64_t critical_temperatures[]={95000,125000};
	static const bool critical_states[]={true,true};
	int client=-1,handle=-1;

	client=ipcbus_create();
	check(client>=0,"the refresh-reconcile App client opens");
	event.client=client;
	if(client<0)goto close_event_source;
	if(source_open(&source,125000,critical_types,critical_temperatures,
	   critical_states,2)||open_service_path(&service,19)){
		check(false,"the refresh-reconcile source and service open");
		goto close_event_source;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the App subscribes to refresh-reconcile Changed");
	if(handle<0)goto close_event_source;
	check(ipcbus_poll(client,100)==1,"the refresh-reconcile subscription is observed");
	check(source_inject(&source,&service,"critical",1,125000,1)==0,
		"the critical rising event injects");
	wait_for_changed(&event,1);
	check(event.count==1&&event.level==THERMAL_LEVEL_CRITICAL,
		"the initial critical event emits Changed");
	check(write_trips(source.trips,critical_types,critical_temperatures,
		(const bool[]){true,false},2)==0,"the critical trip clears");
	check(thermal_service_refresh(&service)==0,
		"a refresh observes the downgrade without a falling event");
	wait_for_changed(&event,2);
	check(event.count==1,"a refresh-only downgrade does not emit Changed");
	check(write_trips(source.trips,critical_types,critical_temperatures,
		(const bool[]){true,true},2)==0,"the critical trip rises again");
	check(inject_event_direct(&service,TEST_ZONE_PATH,"event-zone",
		"critical",1,125000,2,"rising")==0,
		"the critical event after refresh downgrade injects");
	wait_for_changed(&event,2);
	check(event.count==2&&event.level==THERMAL_LEVEL_CRITICAL,
		"a refresh-observed downgrade re-arms Changed");
	check(inject_lost(&service,TEST_ZONE_PATH,7)==0,
		"an event loss notification injects");
	wait_for_changed(&event,3);
	check(event.count==2,"a reconciling LOST does not duplicate Changed");
	check(write_trips(source.trips,critical_types,critical_temperatures,
		(const bool[]){true,false},2)==0,
		"the critical trip clears for the missed-event case");
	check(thermal_service_refresh(&service)==0,
		"a refresh observes the passive state");
	check(write_trips(source.trips,critical_types,critical_temperatures,
		critical_states,2)==0,"the critical trip rises without an event");
	check(inject_lost(&service,TEST_ZONE_PATH,11)==0,
		"the missed-event loss notification injects");
	wait_for_changed(&event,3);
	check(event.count==3&&event.level==THERMAL_LEVEL_CRITICAL,
		"a LOST event refresh reconciles and emits the missed Changed");
close_event_source:
	if(handle>=0)ipcbus_close(handle);
	if(client>=0)ipcbus_destroy(client);
	if(service.active)check(thermal_service_close(&service)==0,
		"the refresh-reconcile service closes");
	source_close(&source);
}

static void test_refresh_failure(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	int client=-1,handle=-1,saved_status,saved_changed;
	client=ipcbus_create();
	check(client>=0,"the refresh-failure App client opens");
	event.client=client;
	if(client<0)goto close_event_source;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,10)){
		check(false,"the refresh-failure service opens");
		goto close_event_source;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the refresh-failure App subscribes");
	if(handle<0)goto close_event_source;
	check(ipcbus_poll(client,100)==1,
		"the refresh-failure subscription is observed");
	check(write_temperature(source.temperature,95000)==0,
		"the source rises before refresh fails");
	check(write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0,
		"the source trip rises before refresh fails");
	saved_status=service.status;
	service.status=-1;
	check(source_inject(&source,&service,"passive",0,95000,9)==0,
		"the event injects while refresh will fail");
	check(event.count==0&&service.notification_pending&&
		service.notification_retry_delay_ms==250,
		"refresh failure keeps the rising notification pending");
	service.status=saved_status;
	service.notification_retry_at_ms=0;
	check(thermal_service_poll(&service,0)>=0&&!service.notification_pending,
		"recovered refresh retries the rising notification");
	wait_for_changed(&event,1);
	check(event.count==1&&event.level==THERMAL_LEVEL_THROTTLED,
		"recovered refresh emits the rising Changed exactly once");
	check(write_temperature(source.temperature,85000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){false},1)==0,
		"the source falls below the throttling trip");
	check(inject_event_direct(&service,TEST_ZONE_PATH,"event-zone","passive",
		0,85000,10,"falling")==0,
		"the falling event rearms the rising notification");
	check(event.count==1,"the falling event emits no Changed");
	check(write_temperature(source.temperature,95000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0,
		"the source rises for Changed delivery failure");
	saved_changed=service.changed;
	service.changed=-1;
	check(source_inject(&source,&service,"passive",0,95000,11)==0,
		"the rising event injects while Changed delivery fails");
	check(event.count==1&&service.notification_pending&&
		service.notification_retry_delay_ms==250,
		"Changed failure keeps the rising notification pending");
	service.changed=saved_changed;
	service.notification_retry_at_ms=0;
	check(thermal_service_poll(&service,0)>=0&&!service.notification_pending,
		"recovered Changed delivery retries the rising notification");
	wait_for_changed(&event,2);
	check(event.count==2&&event.level==THERMAL_LEVEL_THROTTLED,
		"recovered Changed delivery emits one retry");
	check(write_temperature(source.temperature,85000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){false},1)==0&&
		inject_event_direct(&service,TEST_ZONE_PATH,"event-zone","passive",
			0,85000,12,"falling")==0&&event.count==2,
		"the falling event rearms the unavailable rising notification");
	check(write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0&&
		write_temperature_error(source.temperature,5)==0,
		"the rising trip becomes active while temperature is unavailable");
	check(source_inject(&source,&service,"passive",0,95000,13)==0,
		"the rising event injects while temperature is unavailable");
	check(service.snapshot&&service.snapshot->count==1&&
		!service.snapshot->zones[0].available&&event.count==2&&
		service.notification_pending&&
		service.notified&&service.notified[0].pending,
		"temporary unavailability preserves the pending rising notification");
	check(write_temperature(source.temperature,95000)==0,
		"the unavailable source recovers");
	service.notification_retry_at_ms=0;
	check(thermal_service_poll(&service,0)>=0&&
		!service.notification_pending,
		"restored temperature retries the pending rising notification");
	wait_for_changed(&event,3);
	check(event.count==3,
		"temporary unavailability recovers with exactly one Changed");
close_event_source:
	close_event_source(&source,&service,handle,client);
}

static void test_restart_notification_state(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	int client=-1,handle=-1,saved_changed;
	client=ipcbus_create();
	check(client>=0,"the restart-state App client opens");
	event.client=client;
	if(client<0)goto close_event_source;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,21)){
		check(false,"the restart-state service opens");
		goto close_event_source;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the restart-state App subscribes");
	if(handle<0)goto close_event_source;
	check(ipcbus_poll(client,100)==1,
		"the restart-state subscription is observed");
	check(write_temperature(source.temperature,95000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0,
		"the restart-state source rises");
	saved_changed=service.changed;
	service.changed=-1;
	check(source_inject(&source,&service,"passive",0,95000,21)==0&&
		service.notification_pending,
		"the restart-state Changed failure remains pending");
	service.changed=saved_changed;
	check(thermal_service_close(&service)==0,
		"the failed notification service closes");
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	check(open_service_path(&service,21)==0,
		"the throttled source service reopens");
	if(service.active){
		if(handle>=0){ipcbus_close(handle);handle=-1;}
		event.count=0;
		handle=thermal_client_subscribe(client,test_path,test_event,&event);
		check(handle>=0,"a new App subscribes after restart");
		if(handle>=0)check(ipcbus_poll(client,100)==1,
			"the new subscription is observed after restart");
		service.notification_retry_at_ms=0;
		check(thermal_service_poll(&service,0)>=0&&
			!service.notification_pending,
			"restart reconciliation sends the retained pending notification");
		wait_for_changed(&event,1);
		check(event.count==1&&event.level==THERMAL_LEVEL_THROTTLED,
			"restart sends the retained throttled state once");
		check(thermal_service_refresh(&service)==0,"restart refresh succeeds");
		wait_for_changed(&event,2);
		check(event.count==1,
			"restart does not repeat an already delivered state");
		check(thermal_service_close(&service)==0,
			"the delivered notification service closes");
		service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,
			.active=true};
		check(open_service_path(&service,21)==0,
			"the delivered notification service reopens again");
		if(service.active){
			if(handle>=0){ipcbus_close(handle);handle=-1;}
			event.count=0;
			handle=thermal_client_subscribe(client,test_path,test_event,&event);
			check(handle>=0,"a new App subscribes after delivered restart");
			if(handle>=0)check(ipcbus_poll(client,100)==1,
				"the delivered restart subscription is observed");
			check(thermal_service_refresh(&service)==0,
				"the delivered restart refresh succeeds");
			wait_for_changed(&event,1);
			check(event.count==0,
				"a delivered throttled state is not repeated after restart");
		}
	}
close_event_source:
	if(handle>=0)ipcbus_close(handle);
	if(service.active)check(thermal_service_close(&service)==0,
		"the restart-state service closes");
	if(client>=0)ipcbus_destroy(client);
	source_close(&source);
}

static void test_restart_rising_notification(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	int client=-1,handle=-1;
	client=ipcbus_create();
	check(client>=0,"the offline-rise App client opens");
	event.client=client;
	if(client<0)goto close_offline_rise;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,25)){
		check(false,"the offline-rise source and service open");
		goto close_offline_rise;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the offline-rise App subscribes");
	if(handle<0)goto close_offline_rise;
	check(ipcbus_poll(client,100)==1,
		"the offline-rise subscription is observed");
	check(write_temperature(source.temperature,95000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0,
		"the provider rises while the service is stopped next");
	check(thermal_service_close(&service)==0,
		"the service stops while the provider stays alive");
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	check(open_service_path(&service,25)==0,
		"the service restarts after the offline rise");
	if(service.active){
		if(handle>=0){ipcbus_close(handle);handle=-1;}
		event.count=0;
		handle=thermal_client_subscribe(client,test_path,test_event,&event);
		check(handle>=0,"the offline-rise App resubscribes");
		if(handle>=0)check(ipcbus_poll(client,100)==1,
			"the offline-rise subscription is observed after restart");
		check(service.notification_pending,
			"restart queues the rise observed while the service was stopped");
		check(thermal_service_poll(&service,0)>=0&&
			!service.notification_pending,
			"restart delivers the queued rise");
		wait_for_changed(&event,1);
		check(event.count==1&&event.level==THERMAL_LEVEL_THROTTLED,
			"the stopped-service rise emits one Changed after restart");
		check(thermal_service_refresh(&service)==0,
			"the offline-rise refresh succeeds");
		wait_for_changed(&event,2);
		check(event.count==1,
			"the restarted offline rise is not repeated");
	}
close_offline_rise:
	if(handle>=0)ipcbus_close(handle);
	if(service.active)thermal_service_close(&service);
	if(client>=0)ipcbus_destroy(client);
	source_close(&source);
}

static void test_restart_new_throttled_notification(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	int client=-1,handle=-1;
	client=ipcbus_create();
	check(client>=0,"the new-zone restart App client opens");
	event.client=client;
	if(client<0)goto close_new_zone;
	source.bus=ipcbus_create();
	source.info=source.temperature=source.trips=-1;
	check(source.bus>=0&&open_service_path(&service,27)==0,
		"the service saves an empty state before the offline registration");
	if(service.active)check(thermal_service_close(&service)==0,
		"the empty-state service closes before the offline registration");
	if(source.bus>=0){
		source.info=create_property(source.bus,TEST_ZONE_PATH,"Info","type",
			"offline-zone");
		source.temperature=create_temperature(source.bus,TEST_ZONE_PATH,95000);
		source.trips=create_trips(source.bus,TEST_ZONE_PATH,types,temperatures,
			(const bool[]){true},1);
	}
	check(source.info>=0&&source.temperature>=0&&source.trips>=0,
		"the throttled zone registers while the service is stopped");
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	check(open_service_path(&service,27)==0,
		"the service restarts after a new throttled zone registers");
	if(service.active){
		handle=thermal_client_subscribe(client,test_path,test_event,&event);
		check(handle>=0,"the new-zone restart App subscribes");
		if(handle>=0)check(ipcbus_poll(client,100)==1,
			"the new-zone restart subscription is observed");
		check(service.notification_pending,
			"restart queues a newly registered throttled zone");
		service.notification_retry_at_ms=0;
		check(thermal_service_poll(&service,0)>=0&&
			!service.notification_pending,
			"restart delivers the newly registered throttled zone");
		wait_for_changed(&event,1);
		check(event.count==1&&event.level==THERMAL_LEVEL_THROTTLED,
			"the new throttled zone emits one Changed after restart");
		check(thermal_service_refresh(&service)==0,
			"the new-zone restart refresh succeeds");
		wait_for_changed(&event,2);
		check(event.count==1,
			"the new throttled zone is not repeated after refresh");
	}
close_new_zone:
	if(handle>=0)ipcbus_close(handle);
	if(service.active)thermal_service_close(&service);
	if(client>=0)ipcbus_destroy(client);
	source_close(&source);
}

static void test_hangup_notification_save_failure(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	int client=-1,handle=-1,saved_notification;
	client=ipcbus_create();
	check(client>=0,"the HANGUP save-failure App opens");
	event.client=client;
	if(client<0)goto close_save_failure;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,28)){
		check(false,"the HANGUP save-failure source and service open");
		goto close_save_failure;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the HANGUP save-failure App subscribes");
	if(handle<0)goto close_save_failure;
	check(ipcbus_poll(client,100)==1,
		"the HANGUP save-failure subscription is observed");
	check(write_temperature(source.temperature,95000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0&&
		source_inject(&source,&service,"passive",0,95000,28)==0,
		"the HANGUP save-failure provider establishes a baseline");
	wait_for_changed(&event,1);
	check(event.count==1,"the HANGUP save-failure baseline is delivered");
	check(ipcbus_destroy(source.bus)==0,
		"the HANGUP save-failure provider disappears");
	source.bus=source.info=source.temperature=source.trips=-1;
	saved_notification=service.notification_state;
	service.notification_state=service.events;
	check(inject_hangup_path(&service,TEST_ZONE_PATH "/Info")==0,
		"the HANGUP is delivered with NotificationState writes failing");
	service.notification_state=saved_notification;
	check(service.notification_hangup_count==1&&service.notified&&
		!service.notified[0].path[0],
		"a failed HANGUP save retains the tombstone and removes the baseline");
	check(thermal_service_refresh(&service)==0&&
		service.notification_hangup_count==1,
		"a later refresh retries the retained HANGUP tombstone save");
	if(handle>=0){ipcbus_close(handle);handle=-1;}
	check(thermal_service_close(&service)==0,
		"the HANGUP save-failure service closes after retry");
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	check(open_service_path(&service,28)==0,
		"the HANGUP save-failure service reopens while the provider is absent");
	if(service.active){
		check(source_open_named(&source,TEST_ZONE_PATH,"event-zone",95000,
			types,temperatures,(const bool[]){true},1)==0,
			"the provider re-registers at the same severity");
		handle=thermal_client_subscribe(client,test_path,test_event,&event);
		check(handle>=0,"the same-severity replacement App subscribes");
		if(handle>=0)check(ipcbus_poll(client,100)==1,
			"the same-severity replacement subscription is observed");
		check(thermal_service_refresh(&service)==0,
			"the same-severity replacement refreshes");
		service.notification_retry_at_ms=0;
		check(thermal_service_poll(&service,0)>=0,
			"the same-severity replacement retries the tombstone");
		wait_for_changed(&event,2);
		check(event.count==2,
			"the same-severity replacement emits exactly one new Changed");
		check(source_inject(&source,&service,"passive",0,95000,29)==0,
			"the same-severity replacement rising event is delivered");
		wait_for_changed(&event,3);
		check(event.count==2,
			"the same-severity replacement is not notified twice");
	}
close_save_failure:
	if(handle>=0)ipcbus_close(handle);
	if(service.active)thermal_service_close(&service);
	if(client>=0)ipcbus_destroy(client);
	source_close(&source);
}

static void test_v2_state_rebuild_notification(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	int client=-1,handle=-1;
	client=ipcbus_create();
	check(client>=0,"the v2-state App opens");
	event.client=client;
	if(client<0)goto close_v2_state;
	if(source_open(&source,95000,types,temperatures,(const bool[]){true},1)||
	   open_service_path(&service,29)){
		check(false,"the v2-state source and service open");
		goto close_v2_state;
	}
	check(write_notification_state_fixture(service.notification_state,
		STATE_V2)==0,"the v2 fixture writes");
	abandon_service(&service);
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	check(open_service_path(&service,29)==0,
		"the v2 state is discarded without blocking startup");
	if(service.active){
		check(service.notification_state_rebuilt&&service.notification_pending,
			"the v2 state rebuild queues current throttled severity");
		handle=thermal_client_subscribe(client,test_path,test_event,&event);
		check(handle>=0,"the v2-state App subscribes after rebuild");
		if(handle>=0)check(ipcbus_poll(client,100)==1,
			"the v2-state subscription is observed");
		service.notification_retry_at_ms=0;
		check(thermal_service_poll(&service,0)>=0&&
			!service.notification_pending,
			"the v2 rebuild delivers the current throttled state");
		wait_for_changed(&event,1);
		check(event.count==1&&event.level==THERMAL_LEVEL_THROTTLED,
			"the discarded v2 state emits one Changed");
		check(thermal_service_refresh(&service)==0,
			"the discarded v2 state refreshes");
		wait_for_changed(&event,2);
		check(event.count==1,"the rebuilt v2 state is not repeated");
	}
close_v2_state:
	if(handle>=0)ipcbus_close(handle);
	if(service.active)thermal_service_close(&service);
	if(client>=0)ipcbus_destroy(client);
	source_close(&source);
}

static void test_notification_permissions(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	int client=-1;
	client=ipcbus_create();
	check(client>=0,"the unauthorized thermal App opens");
	if(client<0)goto close_permissions;
	check(open_service_path(&service,26)==0,
		"the permission service opens");
	if(service.active){
		ipcbus_writer writer;
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_map_end(&writer);
		errno=0;
		check(ipcbus_write_property_writer(client,test_path,
			"NotificationState",&writer)<0&&errno==EACCES,
			"an unauthorized client cannot write NotificationState");
		ipcbus_writer_fini(&writer);
		ipcbus_writer_init(&writer,NULL,0);
		ipcbus_write_map_begin(&writer);
		ipcbus_write_map_end(&writer);
		errno=0;
		check(ipcbus_write_property_writer(client,test_path,"Status",
			&writer)<0&&errno==EACCES,
			"an unauthorized client cannot write Status");
		ipcbus_writer_fini(&writer);
	}
close_permissions:
	if(service.active)thermal_service_close(&service);
	if(client>=0)ipcbus_destroy(client);
}

static void test_lost_refresh_retry(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	static const bool states[]={true};
	int client=-1,handle=-1,saved_status,saved_changed;
	unsigned attempt;
	client=ipcbus_create();
	check(client>=0,"the LOST retry client opens");
	event.client=client;
	if(client<0)goto close_event_source;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,20)){
		check(false,"the LOST retry source and service open");
		goto close_event_source;
	}
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the LOST retry client subscribes");
	if(handle<0)goto close_event_source;
	check(ipcbus_poll(client,100)==1,"the LOST retry subscription is observed");
	check(write_temperature(source.temperature,95000)==0,
		"the LOST retry source changes");
	check(write_trips(source.trips,types,temperatures,states,1)==0,
		"the trip rises without a delivered event");
	saved_status=service.status;
	service.status=-1;
	check(inject_lost(&service,TEST_ZONE_PATH,1)==0,
		"LOST is delivered while Status publishing fails");
	check(service.notification_pending&&service.notification_retry_delay_ms==250,
		"failed LOST refresh schedules a retry");
	service.status=saved_status;
	check(event.count==0,"failed LOST refresh emits no Changed");
	for(attempt=0;attempt<8&&service.notification_pending;attempt++)
		if(thermal_service_poll(&service,1000)<0)break;
	check(!service.notification_pending,
		"poll retries LOST reconciliation after refresh recovers");
	wait_for_changed(&event,1);
	check(event.count==1&&event.level==THERMAL_LEVEL_THROTTLED,
		"successful refresh retries the lost Changed exactly once");
	check(thermal_service_refresh(&service)==0,
		"a subsequent refresh succeeds");
	wait_for_changed(&event,2);
	check(event.count==1,"the recovered LOST is not repeated");
	check(write_trips(source.trips,types,temperatures,(const bool[]){false},1)==0&&
		thermal_service_refresh(&service)==0,
		"a downgrade rearms the LOST notification");
	check(write_trips(source.trips,types,temperatures,states,1)==0,
		"the trip rises without an event");
	saved_changed=service.changed;
	service.changed=-1;
	check(inject_lost(&service,TEST_ZONE_PATH,1)==0&&service.notification_pending,
		"a failed LOST Changed schedules a retry");
	service.notification_retry_at_ms=0;
	check(thermal_service_poll(&service,0)>=0&&
		service.notification_pending&&service.notification_retry_delay_ms==500,
		"repeated failure increases the retry delay");
	service.notification_retry_delay_ms=16000;
	service.notification_retry_at_ms=0;
	check(thermal_service_poll(&service,0)>=0&&
		service.notification_retry_delay_ms==30000,
		"the retry delay has an upper bound");
	service.changed=saved_changed;
	service.notification_retry_at_ms=0;
	check(thermal_service_poll(&service,0)>=0&&!service.notification_pending,
		"poll retries a failed LOST Changed");
	wait_for_changed(&event,2);
	check(event.count==2,"the failed LOST Changed is delivered once");
close_event_source:
	close_event_source(&source,&service,handle,client);
}

static void test_publish_retry(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1};
	thermal_snapshot*snapshot=calloc(1,sizeof(*snapshot));
	static const char*const types[]={"passive"};
	const int64_t temperatures[]={95000};
	const bool states[]={true};
	int client=-1,info=-1,temperature=-1,trips=-1,opened=0;
	client=ipcbus_create();
	check(client>=0,"the publish-retry App client opens");
	if(client<0)goto close_service;
	info=create_property(client,TEST_ZONE_PATH,"Info","type","retry-zone");
	temperature=create_temperature(client,TEST_ZONE_PATH,85000);
	trips=create_trips(client,TEST_ZONE_PATH,types,temperatures,states,1);
	check(info>=0&&temperature>=0&&trips>=0,"the publish-retry fixture publishes");
	if(info<0||temperature<0||trips<0)goto close_service;
	opened=open_service_path(&service,11)==0;
	check(opened,"the publish-retry service opens");
	if(!opened)goto close_service;
	check(write_temperature(temperature,95000)==0,"the retry source rises");
	{
		int saved_status=service.status;
		service.status=-1;
		check(thermal_service_refresh(&service)<0,
			"a failed Status publish preserves the prior snapshot");
		service.status=saved_status;
	}
	check(snapshot&&thermal_client_status(service.bus,test_path,snapshot)==0&&
	      snapshot->count==1&&snapshot->zones[0].temperature_mc==85000,
		"the public Status remains the last published value after failure");
	check(thermal_service_refresh(&service)==0,
		"an unchanged snapshot retries a previously failed publish");
	check(snapshot&&thermal_client_status(service.bus,test_path,snapshot)==0&&
	      snapshot->count==1&&snapshot->zones[0].temperature_mc==95000,
		"the retry publishes the new Status");
close_service:
	if(trips>=0)ipcbus_close(trips);
	if(temperature>=0)ipcbus_close(temperature);
	if(info>=0)ipcbus_close(info);
	if(opened)check(thermal_service_close(&service)==0,
		"the publish-retry service closes");
	else thermal_service_close(&service);
	if(client>=0)ipcbus_destroy(client);
	free(snapshot);
}

static void test_malformed_zone(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1};
	thermal_snapshot*snapshot=calloc(1,sizeof(*snapshot));
	int fixture=-1,valid_info=-1,valid_temperature=-1,valid_trips=-1;
	int malformed_info=-1,malformed_temperature=-1,malformed_trips=-1,opened=0;
	fixture=ipcbus_create();
	check(fixture>=0,"the malformed-zone fixture bus opens");
	if(fixture<0)goto close_service;
	valid_info=create_property(fixture,TEST_ZONE_PATH,"Info","type","valid-zone");
	valid_temperature=create_temperature(fixture,TEST_ZONE_PATH,26500);
	valid_trips=create_single_trip(fixture,TEST_ZONE_PATH,"active",75000,false);
	check(valid_info>=0&&valid_temperature>=0&&valid_trips>=0,
		"the valid malformed-zone neighbor publishes");
	if(valid_info<0||valid_temperature<0||valid_trips<0)goto close_service;
	malformed_info=create_overlong_type(fixture,MALFORMED_ZONE_PATH);
	malformed_temperature=create_temperature(fixture,MALFORMED_ZONE_PATH,26500);
	malformed_trips=create_single_trip(fixture,MALFORMED_ZONE_PATH,"active",75000,false);
	check(malformed_info>=0&&malformed_temperature>=0&&malformed_trips>=0,
		"the malformed zone publishes an oversized type and missing value");
	if(malformed_info<0||malformed_temperature<0||malformed_trips<0)goto close_service;
	opened=open_service_path(&service,14)==0;
	check(opened,"the malformed zone does not stall service discovery");
	if(!opened)goto close_service;
	check(thermal_service_refresh(&service)==0,
		"refreshing with a malformed zone keeps the service healthy");
	check(snapshot&&thermal_client_status(service.bus,test_path,snapshot)==0&&
	      snapshot->count==1&&snapshot->total==1&&!snapshot->truncated&&
	      snapshot->zones[0].temperature_mc==26500,
		"the malformed zone is skipped without changing the snapshot invariant");
close_service:
	if(malformed_trips>=0)ipcbus_close(malformed_trips);
	if(malformed_temperature>=0)ipcbus_close(malformed_temperature);
	if(malformed_info>=0)ipcbus_close(malformed_info);
	if(valid_trips>=0)ipcbus_close(valid_trips);
	if(valid_temperature>=0)ipcbus_close(valid_temperature);
	if(valid_info>=0)ipcbus_close(valid_info);
	if(opened)check(thermal_service_close(&service)==0,
		"the malformed-zone service closes");
	else thermal_service_close(&service);
	if(fixture>=0)ipcbus_destroy(fixture);
	free(snapshot);
}

static void test_event(int bus,int subscription,const ipcbus_message*message,void*userdata){
	thermal_test_event*event=userdata;
	const char*zone;
	int64_t trip,temperature,level;
	const char*trip_text;
	(void)bus;(void)subscription;
	if(message->type!=IPCBUS_MSG_EVENT)return;
	zone=ipcbus_view_string(ipcbus_view_get(message->value,"zone"),NULL);
	trip_text=ipcbus_view_string(ipcbus_view_get(message->value,"trip"),NULL);
	if(!ipcbus_view_int(ipcbus_view_get(message->value,"trip_index"),&trip)||
	   !ipcbus_view_int(ipcbus_view_get(message->value,"temperature_mc"),&temperature)||
	   !ipcbus_view_int(ipcbus_view_get(message->value,"level"),&level)||
		   !zone||!trip_text||
	   strlen(zone)>=sizeof(event->zone))return;
	event->count++;
	if(event->order&&message->type==IPCBUS_MSG_EVENT){
		event->order->event_changed++;
	}
	event->trip_index=(uint32_t)trip;
	event->temperature_mc=temperature;
	event->level=(uint32_t)level;
	strcpy(event->zone,zone);
	strlcpy(event->trip,trip_text,sizeof(event->trip));
	event->throttled=ipcbus_view_bool(
		ipcbus_view_get(message->value,"throttled"),&event->throttled)&&
		event->throttled;
	if(event->service){
		thermal_snapshot*status=calloc(1,sizeof(*status));
		if(status&&thermal_client_status(event->service->bus,test_path,status)==0){
			event->status_temperature_mc=status->count?
				status->zones[0].temperature_mc:INT64_MIN;
			event->status_revision=(int)status->revision;
			event->status_level=(int)status->level;
		}
		free(status);
	}
}

static void write_zone(ipcbus_writer*writer,const char*path,const char*zone,
	bool available,bool throttled,int64_t temperature,
	const char*trip,uint32_t trip_index){
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"path");ipcbus_write_string(writer,path);
	ipcbus_write_key(writer,"zone");ipcbus_write_string(writer,zone);
	ipcbus_write_key(writer,"level");ipcbus_write_int(writer,
		thermal_level_from_trip(trip));
	ipcbus_write_key(writer,"available");ipcbus_write_bool(writer,available);
	ipcbus_write_key(writer,"throttled");ipcbus_write_bool(writer,throttled);
	ipcbus_write_key(writer,"temperature_mc");ipcbus_write_int(writer,temperature);
	ipcbus_write_key(writer,"trip");ipcbus_write_string(writer,trip);
	ipcbus_write_key(writer,"trip_index");ipcbus_write_int(writer,trip_index);
	ipcbus_write_key(writer,"sequence");ipcbus_write_int(writer,7);
	ipcbus_write_key(writer,"monotonic_ns");ipcbus_write_int(writer,8);
	ipcbus_write_map_end(writer);
}

static void test_levels(void){
	check(!strcmp(thermal_level_name(THERMAL_LEVEL_NONE),"normal")&&
	      !strcmp(thermal_level_name(THERMAL_LEVEL_WARNING),"warning")&&
	      !strcmp(thermal_level_name(THERMAL_LEVEL_THROTTLED),"throttled")&&
	      !strcmp(thermal_level_name(THERMAL_LEVEL_CRITICAL),"critical"),
		"all thermal levels have stable names");
	check(thermal_level_from_trip("active")==THERMAL_LEVEL_WARNING&&
	      thermal_level_from_trip("passive")==THERMAL_LEVEL_THROTTLED&&
	      thermal_level_from_trip("hot")==THERMAL_LEVEL_THROTTLED&&
	      thermal_level_from_trip("critical")==THERMAL_LEVEL_CRITICAL&&
	      thermal_level_from_trip("unknown")==THERMAL_LEVEL_NONE,
		"provider trip types map to bounded user levels");
	check(!strcmp(THERMAL_BUS_PATH,"/system/power/thermal"),
		"thermal status defaults below the power bus");
}

static void test_values(void){
	thermal_snapshot*source=calloc(1,sizeof(*source)),*decoded=NULL;
	thermal_status event={.path="/kernel/thermal/zone1",.zone="cpu",
		.level=THERMAL_LEVEL_THROTTLED,.available=true,.throttled=true,
		.temperature_mc=95000,.trip="passive",.trip_index=2,
		.sequence=11,.monotonic_ns=12};
	thermal_status*decoded_event;
	ipcbus_writer writer;
	const void*data;
	size_t length;
	ipcbus_view view;
	decoded=calloc(1,sizeof(*decoded));
	decoded_event=calloc(1,sizeof(*decoded_event));
	if(!source||!decoded||!decoded_event){
		free(source);free(decoded);free(decoded_event);
		check(false,"the value fixtures allocate their snapshots");
		return;
	}
	source->count=2;
	source->total=2;
	source->level=THERMAL_LEVEL_THROTTLED;
	source->revision=9;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"level");
	ipcbus_write_string(&writer,thermal_level_name(source->level));
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,(int64_t)source->revision);
	ipcbus_write_key(&writer,"total");ipcbus_write_int(&writer,source->total);
	ipcbus_write_key(&writer,"truncated");ipcbus_write_bool(&writer,false);
	ipcbus_write_key(&writer,"zones");ipcbus_write_array_begin(&writer);
	write_zone(&writer,source->zones[0].path,"cpu",true,false,
		70000,"active",0);
	source->zones[0].level=THERMAL_LEVEL_WARNING;
	source->zones[0].available=true;
	source->zones[0].temperature_mc=70000;
	strlcpy(source->zones[0].trip,"active",sizeof(source->zones[0].trip));
	write_zone(&writer,source->zones[1].path,"gpu",true,true,
		90000,"passive",1);
	source->zones[1].level=THERMAL_LEVEL_THROTTLED;
	source->zones[1].available=true;
	source->zones[1].throttled=true;
	source->zones[1].temperature_mc=90000;
	strlcpy(source->zones[1].trip,"passive",sizeof(source->zones[1].trip));
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	check(!ipcbus_writer_finish(&writer,&data,&length)&&
	      (view=ipcbus_view_root(data,length,NULL)).at&&
	      thermal_snapshot_read(view,decoded)==0&&
		      decoded->count==2&&decoded->total==2&&
		      decoded->level==source->level&&
	      decoded->revision==source->revision&&
	      !strcmp(decoded->zones[1].zone,"gpu")&&decoded->zones[1].throttled,
		"a status snapshot round-trips every zone");
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	check(thermal_status_write(&writer,&event)==0&&
	      ipcbus_writer_finish(&writer,&data,&length)==0&&
	      (view=ipcbus_view_root(data,length,NULL)).at&&
	      thermal_event_read(view,decoded_event)==0&&
	      !strcmp(decoded_event->path,event.path)&&
	      decoded_event->level==event.level&&
	      decoded_event->temperature_mc==event.temperature_mc,
		"a throttling event round-trips its zone and level");
	ipcbus_writer_fini(&writer);
	free(source);
	free(decoded);
	free(decoded_event);
}

static void test_snapshot_validation(void){
	thermal_snapshot*snapshot=calloc(1,sizeof(*snapshot));
	ipcbus_writer writer;
	const void*data;
	size_t length;
	ipcbus_view view;
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"level");ipcbus_write_string(&writer,"bogus");
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"zones");ipcbus_write_array_begin(&writer);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	check(!ipcbus_writer_finish(&writer,&data,&length),
		"snapshot writer finishes");
	view=ipcbus_view_root(data,length,NULL);
	check(view.at,"snapshot view is valid");
	check(snapshot&&thermal_snapshot_read(view,snapshot)==EPROTO,
		"an unknown severity cannot become a valid snapshot");
	ipcbus_writer_fini(&writer);
	free(snapshot);
}

static void test_snapshot_capacity(void){
	thermal_snapshot*snapshot=calloc(1,sizeof(*snapshot));
	ipcbus_writer writer;
	const void*data;
	size_t length;
	ipcbus_view view;
	if(!snapshot){check(false,"snapshot capacity fixture allocates");return;}
	snapshot->count=THERMAL_STATUS_MAX;
	snapshot->total=65;
	snapshot->truncated=true;
	snapshot->count=0;
	ipcbus_writer_init(&writer,NULL,0);
	check(thermal_snapshot_write(&writer,snapshot)==0,
		"a snapshot explicitly reports truncation beyond its capacity");
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"level");ipcbus_write_string(&writer,"normal");
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"total");ipcbus_write_int(&writer,THERMAL_TOTAL_MAX+1);
	ipcbus_write_key(&writer,"truncated");ipcbus_write_bool(&writer,true);
	ipcbus_write_key(&writer,"zones");ipcbus_write_array_begin(&writer);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	check(!ipcbus_writer_finish(&writer,&data,&length),
		"the truncated snapshot fixture finishes");
	view=ipcbus_view_root(data,length,NULL);
	check(thermal_snapshot_read(view,snapshot)==EPROTO,
		"a total beyond the explicit protocol limit is rejected");
	ipcbus_writer_fini(&writer);
	free(snapshot);
}

static void test_capacity_aggregation(void){
	thermal_snapshot*snapshot=calloc(1,sizeof(*snapshot));
	ipcbus_writer writer;
	const void*data;
	size_t length;
	ipcbus_view view;
	if(!snapshot){check(false,"capacity aggregate fixture allocates");return;}
	snapshot->level=THERMAL_LEVEL_NONE;
	for(size_t index=0;index<THERMAL_STATUS_MAX;index++){
		snapshot->zones[index].level=index?THERMAL_LEVEL_WARNING:
			THERMAL_LEVEL_CRITICAL;
		snapshot->zones[index].throttled=index==0;
		snapshot->zones[index].available=true;
	}
	snapshot->count=48;
	snapshot->total=48;
	snapshot->truncated=false;
	snapshot->level=THERMAL_LEVEL_CRITICAL;
	ipcbus_writer_init(&writer,NULL,0);
	check(thermal_snapshot_write(&writer,snapshot)==0,
		"a 48-zone snapshot fits the explicit storage limit");
	ipcbus_writer_fini(&writer);
	ipcbus_writer_init(&writer,NULL,0);
	ipcbus_write_map_begin(&writer);
	ipcbus_write_key(&writer,"level");ipcbus_write_string(&writer,"critical");
	ipcbus_write_key(&writer,"revision");ipcbus_write_int(&writer,1);
	ipcbus_write_key(&writer,"total");ipcbus_write_int(&writer,48);
	ipcbus_write_key(&writer,"truncated");ipcbus_write_bool(&writer,false);
	ipcbus_write_key(&writer,"zones");ipcbus_write_array_begin(&writer);
	ipcbus_write_array_end(&writer);
	ipcbus_write_map_end(&writer);
	check(!ipcbus_writer_finish(&writer,&data,&length),
		"the capacity aggregate fixture finishes");
	view=ipcbus_view_root(data,length,NULL);
	check(thermal_snapshot_read(view,snapshot)==EPROTO,
		"a 48-zone aggregate without retained zones is rejected");
	ipcbus_writer_fini(&writer);
	free(snapshot);
}

static void test_discovery_capacity(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1};
	thermal_snapshot*snapshot=calloc(1,sizeof(*snapshot));
	char path[128];
	int handles[65][3];
	int fixture=-1,opened=0;
	memset(handles,0xff,sizeof(handles));
	check(snapshot!=NULL,"discovery capacity snapshot allocates");
	fixture=ipcbus_create();
	check(fixture>=0,"the capacity fixture bus opens");
	if(fixture<0)goto close_service;
	for(size_t index=0;index<65;index++){
		int info,temperature,trips;
		snprintf(path,sizeof(path),TEST_SOURCE "/zone/capacity-owner/zone%zu",index);
		info=create_property(fixture,path,"Info","type",index==0?"critical-zone":
			index==1?"held-zone":"normal-zone");
		temperature=create_temperature(fixture,path,index==1?95000:26500);
		if(index==0){
			static const char*const types[]={"passive","critical","active"};
			const int64_t temperatures[]={95000,125000,75000};
			const bool states[]={true,true,true};
			trips=create_trips(fixture,path,types,temperatures,states,3);
		}else if(index==1){
			trips=create_single_trip(fixture,path,"passive",100000,true);
		}else{
			trips=create_single_trip(fixture,path,"active",75000,false);
		}
		if(info<0||temperature<0||trips<0){
			handles[index][0]=info;
			handles[index][1]=temperature;
			handles[index][2]=trips;
			check(false,"capacity fixture zones publish");
			goto close_service;
		}
		handles[index][0]=info;
		handles[index][1]=temperature;
		handles[index][2]=trips;
	}
	opened=open_service_path(&service,15)==0;
	check(opened,"the service discovers 65 real-format zones");
	if(!opened)goto close_service;
	check(thermal_client_status(service.bus,test_path,snapshot)==0,
		"the capacity snapshot reads");
	check(snapshot->count==THERMAL_STATUS_MAX&&snapshot->total==65&&
	      snapshot->truncated&&snapshot->level==THERMAL_LEVEL_CRITICAL,
		"capacity is explicit and the folded level includes every zone");
	{
		thermal_status*critical=NULL,*held=NULL;
		for(size_t index=0;index<snapshot->count;index++){
			if(!strcmp(snapshot->zones[index].path,
			   TEST_SOURCE "/zone/capacity-owner/zone0"))
				critical=&snapshot->zones[index];
			if(!strcmp(snapshot->zones[index].path,
			   TEST_SOURCE "/zone/capacity-owner/zone1"))
				held=&snapshot->zones[index];
		}
	check(critical&&critical->level==THERMAL_LEVEL_CRITICAL,
		"the highest-severity trip wins regardless of array order");
	check(held&&!strcmp(held->trip,"passive")&&
	      held->level==THERMAL_LEVEL_THROTTLED,
		"authoritative trip state preserves hysteresis below threshold");
	}
close_service:
	for(size_t index=0;index<65;index++)
		for(size_t field=0;field<3;field++)
			if(handles[index][field]>=0)
				ipcbus_close(handles[index][field]);
	if(opened)check(thermal_service_close(&service)==0,
		"the capacity service closes");
	else thermal_service_close(&service);
	if(fixture>=0)ipcbus_destroy(fixture);
	free(snapshot);
}

static void test_temperature_failure_preserves_critical(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_snapshot*snapshot=calloc(1,sizeof(*snapshot));
	static const char*const types[]={"passive","critical"};
	static const int64_t temperatures[]={95000,125000};
	static const bool states[]={true,true};
	if(!snapshot||source_open(&source,125000,types,temperatures,states,2)||
	   open_service_path(&service,52)){
		check(false,"the critical temperature-failure source and service open");
		goto close_temperature_failure;
	}
	check(thermal_client_status(service.bus,test_path,snapshot)==0&&
		snapshot->level==THERMAL_LEVEL_CRITICAL&&snapshot->zones[0].available,
		"the held critical status is initially authoritative");
	check(write_temperature_error(source.temperature,5)==0,
		"the critical temperature read fails");
	check(thermal_service_refresh(&service)==0&&
		thermal_client_status(service.bus,test_path,snapshot)==0&&
		snapshot->level==THERMAL_LEVEL_CRITICAL&&
		snapshot->zones[0].level==THERMAL_LEVEL_CRITICAL&&
		!snapshot->zones[0].available&&snapshot->zones[0].throttled,
		"a failed temperature read preserves the held critical status");
	check(write_temperature(source.temperature,125000)==0&&
		thermal_service_refresh(&service)==0&&
		thermal_client_status(service.bus,test_path,snapshot)==0&&
		snapshot->level==THERMAL_LEVEL_CRITICAL&&snapshot->zones[0].available,
		"the critical status becomes fresh again after recovery");
close_temperature_failure:
	if(service.active)check(thermal_service_close(&service)==0,
		"the critical temperature-failure service closes");
	source_close(&source);
	free(snapshot);
}

static void test_fail_safe_sensor_paths(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	static const char*const types[]={"passive","critical"};
	static const int64_t temperatures[]={95000,125000};
	static const bool states[]={true,true};
	bool info_unavailable=false;
	if(source_open(&source,125000,types,temperatures,states,2)||
	   open_service_path(&service,55)){
		check(false,"the fail-safe sensor source and service open");
		goto close_fail_safe_sensor;
	}
	check(status_is_unavailable_at_level(&service,THERMAL_LEVEL_CRITICAL)==false&&
		service.snapshot->level==THERMAL_LEVEL_CRITICAL,
		"the fail-safe sensor starts with critical severity");
	info_unavailable=ipcbus_close(source.info)==0;
	source.info=-1;
	check(info_unavailable,"the fail-safe Info read can be made unavailable");
	check(info_unavailable&&thermal_service_refresh(&service)==0&&
		status_is_unavailable_at_level(&service,THERMAL_LEVEL_CRITICAL),
		"an Info read failure preserves critical severity");
	source.info=create_property(source.bus,TEST_ZONE_PATH,"Info","type",
		"event-zone");
	check(source.info>=0&&thermal_service_refresh(&service)==0,
		"the fail-safe Info property is restored");
	check(write_temperature_missing_error(source.temperature)==0&&
		thermal_service_refresh(&service)==0&&
		status_is_unavailable_at_level(&service,THERMAL_LEVEL_CRITICAL),
		"a malformed Temperature schema preserves critical severity");
	check(write_temperature(source.temperature,125000)==0&&
		write_malformed_trips(source.trips)==0&&
		thermal_service_refresh(&service)==0&&
		status_is_unavailable_at_level(&service,THERMAL_LEVEL_CRITICAL),
		"a malformed trip preserves critical severity");
	for(enum malformed_trips_kind kind=MALFORMED_TRIPS_SCALAR;
		kind<=MALFORMED_TRIPS_MAP;kind++){
		check(write_malformed_trips_container(source.trips,kind)==0&&
			thermal_service_refresh(&service)==0&&
			status_is_unavailable_at_level(&service,THERMAL_LEVEL_CRITICAL),
			kind==MALFORMED_TRIPS_SCALAR?
			"a scalar Trips container preserves critical severity":
			kind==MALFORMED_TRIPS_STRING?
			"a string Trips container preserves critical severity":
			"an empty map Trips container preserves critical severity");
	}
	check(write_trips(source.trips,types,temperatures,states,2)==0&&
		thermal_service_refresh(&service)==0&&
		service.snapshot->level==THERMAL_LEVEL_CRITICAL&&
		service.snapshot->zones[0].available,
		"the fail-safe sensor recovers after valid data returns");
close_fail_safe_sensor:
	if(service.active)check(thermal_service_close(&service)==0,
		"the fail-safe sensor service closes");
	source_close(&source);
}

static void test_restart_sensor_failure_preserves_critical(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	static const char*const types[]={"critical"};
	static const int64_t temperatures[]={125000};
	if(source_open(&source,125000,types,temperatures,(const bool[]){true},1)||
	   open_service_path(&service,56)){
		check(false,"the restart fail-safe source and service open");
		goto close_restart_fail_safe;
	}
	check(service.snapshot->level==THERMAL_LEVEL_CRITICAL,
		"the restart fail-safe starts with critical severity");
	check(thermal_service_poll(&service,0)>=0&&!service.notification_pending,
		"the restart fail-safe persists the critical notification baseline");
	check(thermal_service_close(&service)==0,
		"the restart fail-safe service stops cleanly");
	service=(thermal_service){.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	check(write_temperature_missing_error(source.temperature)==0&&
		open_service_path(&service,56)==0,
		"the restart fail-safe service reopens with a malformed sensor");
	if(service.active)check(status_is_unavailable_at_level(&service,
		THERMAL_LEVEL_CRITICAL),
		"restart preserves persisted critical severity on sensor failure");
close_restart_fail_safe:
	if(service.active)check(thermal_service_close(&service)==0,
		"the restart fail-safe service closes");
	source_close(&source);
}

static void test_tombstone_retry_backoff(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	static const bool states[]={false};
	struct thermal_save_fault fault={.errors={EACCES,EIO,EINVAL}};
	int saved_notification;
	int original_error=0;
	int first_result;
	unsigned previous=0;
	if(source_open(&source,85000,types,temperatures,states,1)||
	   open_service_path(&service,53)){
		check(false,"the tombstone-backoff source and service open");
		goto close_tombstone_backoff;
	}
	check(write_temperature(source.temperature,95000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0&&
		source_inject(&source,&service,"passive",0,95000,53)==0,
		"the tombstone-backoff provider establishes a baseline");
	source_close(&source);
	check(inject_hangup_path(&service,TEST_ZONE_PATH "/Info")==0&&
		service.notification_hangup_count==1,
		"the tombstone-backoff provider leaves a tombstone");
	check(source_open_named(&source,TEST_ZONE_PATH,"event-zone",95000,
		types,temperatures,(const bool[]){true},1)==0,
		"the tombstone-backoff provider returns");
	saved_notification=service.notification_state;
	service.notification_state=service.events;
	notification_save_fault=&fault;
	service.notification_state_write=notification_state_write_fault;
	errno=0;
	first_result=thermal_service_refresh(&service);
	original_error=errno;
	check(first_result<0&&original_error==EACCES&&fault.next==2&&
		service.notification_pending&&service.notification_retry_delay_ms>=250&&
		service.notification_retry_at_ms>0,
		"a failed tombstone consume preserves errno and starts one backoff step");
	for(unsigned attempt=0;attempt<10;attempt++){
		service.notification_retry_at_ms=0;
		errno=0;
		check(thermal_service_refresh(&service)<0&&errno>0&&
			service.notification_retry_delay_ms>=previous&&
			service.notification_retry_delay_ms<=30000,
			"a failed tombstone consume increases bounded backoff");
		previous=service.notification_retry_delay_ms;
	}
	check(previous==30000,"tombstone retry backoff has a fixed upper bound");
	notification_save_fault=NULL;
	service.notification_state_write=NULL;
	service.notification_state=saved_notification;
close_tombstone_backoff:
	if(service.active)check(thermal_service_close(&service)==0,
		"the tombstone-backoff service closes");
	source_close(&source);
}

static void test_real_provider_name_lifecycle(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,
		.notification_state=-1,.active=true};
	thermal_test_source source={.bus=-1,.info=-1,.temperature=-1,.trips=-1};
	thermal_test_event event={.service=&service};
	static const char*const types[]={"passive"};
	static const int64_t temperatures[]={95000};
	int client=-1,handle=-1;
	unsigned attempt;
	client=ipcbus_create();
	check(client>=0,"the real-provider lifecycle App opens");
	event.client=client;
	if(client<0)goto close_real_provider;
	if(source_open(&source,85000,types,temperatures,(const bool[]){false},1)||
	   open_service_path(&service,54)){
		check(false,"the real-provider source and service open");
		goto close_real_provider;
	}
	while(ipcbus_poll(service.bus,0)>0);
	handle=thermal_client_subscribe(client,test_path,test_event,&event);
	check(handle>=0,"the real-provider lifecycle App subscribes");
	if(handle<0)goto close_real_provider;
	check(ipcbus_poll(client,100)==1,
		"the real-provider lifecycle subscription is observed");
	check(write_temperature(source.temperature,95000)==0&&
		write_trips(source.trips,types,temperatures,(const bool[]){true},1)==0&&
		source_inject(&source,&service,"passive",0,95000,54)==0,
		"the real provider first reaches throttled severity");
	wait_for_changed(&event,1);
	check(event.count==1,"the real provider first severity emits Changed");
	source_close(&source);
	for(attempt=0;attempt<20&&service.notification_hangup_count==0;attempt++)
		(void)ipcbus_poll(service.bus,100);
	check(service.notification_hangup_count>0&&service.notified&&
		!service.notified[0].path[0],
		"the real provider bus HANGUP clears baseline and retains tombstone");
	check(status_is_unavailable_at_level(&service,THERMAL_LEVEL_THROTTLED),
		"the real provider HANGUP preserves the held status as unavailable");
	check(source_open_named(&source,TEST_ZONE_PATH,"event-zone",95000,
		types,temperatures,(const bool[]){true},1)==0,
		"the real provider registers again at the same severity");
	for(attempt=0;attempt<40&&event.count<2;attempt++){
		(void)ipcbus_poll(service.bus,100);
		while(ipcbus_poll(client,0)>0);
	}
	check(event.count==2,
		"the real provider UP lifecycle emits exactly one replacement Changed");
	for(attempt=0;attempt<5;attempt++){
		(void)ipcbus_poll(service.bus,0);
		while(ipcbus_poll(client,0)>0);
	}
	check(event.count==2,
		"the real provider replacement does not repeat Changed");
close_real_provider:
	if(handle>=0)ipcbus_close(handle);
	if(service.active)check(thermal_service_close(&service)==0,
		"the real-provider lifecycle service closes");
	if(client>=0)ipcbus_destroy(client);
	source_close(&source);
}

static void test_service(void){
	thermal_service service={.bus=-1,.events=-1,.names=-1,.changed=-1,.status=-1,.notification_state=-1};
	thermal_snapshot*snapshot=calloc(1,sizeof(*snapshot));
	ipcbus_result result={0};
	int fixture=-1,info=-1,temperature=-1,trips=-1;
	int client=-1;
	check(snapshot!=NULL,"snapshot allocates");
	fixture=ipcbus_create();
	client=ipcbus_create();
	check(fixture>=0&&client>=0,"the thermal fixture and client buses open");
	if(fixture<0||client<0)goto close_service;
	info=create_property(fixture,TEST_ZONE_PATH,"Info","type","test-owner-zone");
	temperature=create_temperature(fixture,TEST_ZONE_PATH,95000);
	trips=create_single_trip(fixture,TEST_ZONE_PATH,"passive",95000,true);
	check(info>=0&&temperature>=0&&trips>=0,
		"the real two-segment zone fixture publishes");
	check(open_service_path(&service,16)==0,"the service opens");
	check(thermal_client_status(service.bus,test_path,snapshot)==0,
		"the service status reads");
	check(snapshot->revision>0&&snapshot->count==1&&snapshot->total==1&&
	      snapshot->level==THERMAL_LEVEL_THROTTLED&&
	      !strcmp(snapshot->zones[0].path,TEST_ZONE_PATH)&&
	      !strcmp(snapshot->zones[0].zone,"test-owner-zone"),
		"the service accepts the real zone path and reports its tripped level");
	while(ipcbus_poll(service.bus,0)>0);
	check(thermal_service_poll(&service,0)==0,
		"an idle service poll does not fail");
	check(ipcbus_read_property(service.bus,test_path,"Status",&result)==0,
		"the Status property reads");
	check(result.status>=0&&ipcbus_view_type(result.value)==IPCBUS_TYPE_MAP,
		"an app can read the public Status property");
	ipcbus_result_release(service.bus,&result);
	check_mode(service.bus,test_path,"Changed",IPCBUS_OBJ_CHANNEL,0444,
		"Changed declares an explicit read-only channel mode");
	check_mode(service.bus,test_path,"Status",IPCBUS_OBJ_PROPERTY,0444,
		"Status declares an explicit read-only property mode");
	free(snapshot);
	check(thermal_service_close(&service)==0&&service.bus<0,
		"the service withdraws its bus objects");
close_service:
	if(trips>=0)ipcbus_close(trips);
	if(temperature>=0)ipcbus_close(temperature);
	if(info>=0)ipcbus_close(info);
	if(fixture>=0)ipcbus_destroy(fixture);
	if(client>=0)ipcbus_destroy(client);
}

static void test_temperature_error_log_dedup(void)
{
	thermal_service service = {
		.bus = -1, .events = -1, .names = -1,
		.changed = -1, .status = -1, .notification_state = -1,
	};
	thermal_test_source source = {
		.bus = -1, .info = -1, .temperature = -1, .trips = -1,
	};
	static const char *const types[] = {"passive"};
	static const int64_t temperatures[] = {95000};
	static const bool states[] = {false};

	if (source_open(&source, 45000, types, temperatures, states, 1) ||
	    write_temperature_error(source.temperature, ENODEV) ||
	    open_service_path(&service, 60)) {
		check(false, "the error-dedup source and service open");
		goto out;
	}
	check(service.zone_log_emitted == 1,
	      "an initial ENODEV temperature read logs once");
	check(thermal_service_refresh(&service) == 0 &&
	      thermal_service_refresh(&service) == 0 &&
	      service.zone_log_emitted == 1,
	      "repeated identical ENODEV polls suppress duplicate error logs");
	check(write_temperature_error(source.temperature, EIO) == 0 &&
	      thermal_service_refresh(&service) == 0 &&
	      service.zone_log_emitted == 2,
	      "a changed error code emits a new error log");
	check(thermal_service_refresh(&service) == 0 &&
	      service.zone_log_emitted == 2,
	      "repeated polls with the new error code stay suppressed");
	check(write_temperature(source.temperature, 45000) == 0 &&
	      thermal_service_refresh(&service) == 0 &&
	      service.zone_log_emitted == 2,
	      "sensor recovery clears the latched error log state");
	check(write_temperature_error(source.temperature, ENODEV) == 0 &&
	      thermal_service_refresh(&service) == 0 &&
	      service.zone_log_emitted == 3,
	      "a subsequent ENODEV after recovery logs again");
out:
	if (service.active)
		check(thermal_service_close(&service) == 0,
		      "the error-dedup service closes");
	source_close(&source);
}

int main(int argc,char**argv){
	int result;
	(void)argc;(void)argv;
	passed=0;
	failed=0;
	test_levels();
	test_values();
	test_snapshot_validation();
	test_snapshot_capacity();
	test_capacity_aggregation();
	test_discovery_capacity();
	test_service_close_partial();
	test_notification_state_immediate_save();
	test_restart_global_notification_state();
	test_notification_state_schema();
	test_notification_mutation_persistence();
	test_hangup_removal_persistence();
	test_hangup_tombstone_persistence();
	test_service();
	test_event_ordering();
	test_batched_dts_events();
	test_refresh_failure();
	test_restart_notification_state();
	test_restart_rising_notification();
	test_restart_new_throttled_notification();
	test_hangup_notification_save_failure();
	test_v2_state_rebuild_notification();
	test_notification_permissions();
	test_lost_refresh_retry();
	test_publish_retry();
	test_malformed_zone();
	test_notification_severity();
	test_second_zone_notification();
	test_notification_zone_lifecycle();
	test_notification_provider_reappear();
	test_refresh_downgrade_and_lost();
	test_temperature_failure_preserves_critical();
	test_fail_safe_sensor_paths();
	test_restart_sensor_failure_preserves_critical();
	test_tombstone_retry_backoff();
	test_real_provider_name_lifecycle();
	test_temperature_error_log_dedup();
	result=printf("thermal status selftest: %u passed, %u failed\n",
		passed,failed);
	if(result<0||fflush(stdout)||result<0)return 1;
	return failed?1:0;
}
