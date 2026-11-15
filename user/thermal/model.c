/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"protocol.h"
#include<errno.h>
#include<string.h>

static bool string_field(ipcbus_view value,const char*key,char*out,size_t size){
	size_t length;
	const char*text=ipcbus_view_string(ipcbus_view_get(value,key),&length);
	if(!text||length>=size)return false;
	memcpy(out,text,length);
	out[length]=0;
	return true;
}

const char*thermal_level_name(uint32_t level){
	switch(level){
		case THERMAL_LEVEL_WARNING:return "warning";
		case THERMAL_LEVEL_THROTTLED:return "throttled";
		case THERMAL_LEVEL_CRITICAL:return "critical";
		default:return "normal";
	}
}

uint32_t thermal_level_from_trip(const char*type){
	if(!type)return THERMAL_LEVEL_NONE;
	if(!strcmp(type,"active"))return THERMAL_LEVEL_WARNING;
	if(!strcmp(type,"passive")||!strcmp(type,"hot"))return THERMAL_LEVEL_THROTTLED;
	if(!strcmp(type,"critical"))return THERMAL_LEVEL_CRITICAL;
	return THERMAL_LEVEL_NONE;
}

int thermal_status_write(ipcbus_writer*writer,const thermal_status*status){
	if(!writer||!status)return EINVAL;
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"path");ipcbus_write_string(writer,status->path);
	ipcbus_write_key(writer,"zone");ipcbus_write_string(writer,status->zone);
	ipcbus_write_key(writer,"level");ipcbus_write_int(writer,status->level);
	ipcbus_write_key(writer,"available");ipcbus_write_bool(writer,status->available);
	ipcbus_write_key(writer,"throttled");ipcbus_write_bool(writer,status->throttled);
	ipcbus_write_key(writer,"temperature_mc");ipcbus_write_int(writer,status->temperature_mc);
	ipcbus_write_key(writer,"trip");ipcbus_write_string(writer,status->trip);
	ipcbus_write_key(writer,"trip_index");ipcbus_write_int(writer,status->trip_index);
	ipcbus_write_key(writer,"sequence");ipcbus_write_int(writer,(int64_t)status->sequence);
	ipcbus_write_key(writer,"monotonic_ns");ipcbus_write_int(writer,(int64_t)status->monotonic_ns);
	ipcbus_write_map_end(writer);
	return writer->error;
}

int thermal_status_read(ipcbus_view value,thermal_status*status){
	int64_t number;
	if(!status||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP||
	   !string_field(value,"path",status->path,sizeof(status->path))||
	   !string_field(value,"zone",status->zone,sizeof(status->zone))||
	   !ipcbus_view_bool(ipcbus_view_get(value,"available"),&status->available)||
	   !ipcbus_view_bool(ipcbus_view_get(value,"throttled"),&status->throttled)||
	   !ipcbus_view_int(ipcbus_view_get(value,"temperature_mc"),&status->temperature_mc)||
	   !string_field(value,"trip",status->trip,sizeof(status->trip))||
	   !ipcbus_view_int(ipcbus_view_get(value,"trip_index"),&number)||
	   number<0||number>UINT32_MAX)return EPROTO;
	status->trip_index=(uint32_t)number;
	if(!ipcbus_view_int(ipcbus_view_get(value,"level"),&number)||
	   number<THERMAL_LEVEL_NONE||number>THERMAL_LEVEL_CRITICAL)return EPROTO;
	status->level=(uint32_t)number;
	if(!ipcbus_view_int(ipcbus_view_get(value,"sequence"),&number)||number<0)return EPROTO;
	status->sequence=(uint64_t)number;
	if(!ipcbus_view_int(ipcbus_view_get(value,"monotonic_ns"),&number)||number<0)return EPROTO;
	status->monotonic_ns=(uint64_t)number;
	return 0;
}

int thermal_snapshot_write(ipcbus_writer*writer,const thermal_snapshot*snapshot){
	if(!writer||!snapshot||snapshot->count>THERMAL_STATUS_MAX||
	   snapshot->total<snapshot->count||snapshot->total>THERMAL_TOTAL_MAX||
	   snapshot->truncated!=(snapshot->total>snapshot->count))return EINVAL;
	ipcbus_write_map_begin(writer);
	ipcbus_write_key(writer,"level");ipcbus_write_string(writer,thermal_level_name(snapshot->level));
	ipcbus_write_key(writer,"revision");ipcbus_write_int(writer,(int64_t)snapshot->revision);
	ipcbus_write_key(writer,"total");ipcbus_write_int(writer,snapshot->total);
	ipcbus_write_key(writer,"truncated");ipcbus_write_bool(writer,snapshot->truncated);
	ipcbus_write_key(writer,"zones");ipcbus_write_array_begin(writer);
	for(size_t index=0;index<snapshot->count;index++)
		if(thermal_status_write(writer,&snapshot->zones[index]))break;
	ipcbus_write_array_end(writer);
	ipcbus_write_map_end(writer);
	return writer->error;
}

int thermal_snapshot_read(ipcbus_view value,thermal_snapshot*snapshot){
	ipcbus_view zones;
	const char*level;
	ipcbus_view level_value;
	bool found=false;
	int64_t revision,total;
	size_t length;
	if(!snapshot||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return EPROTO;
	level_value=ipcbus_view_get(value,"level");
	level=ipcbus_view_string(level_value,&length);
	if(!level||!length||length>=16)return EPROTO;
	memset(snapshot,0,sizeof(*snapshot));
	for(uint32_t candidate=THERMAL_LEVEL_NONE;candidate<=THERMAL_LEVEL_CRITICAL;candidate++)
		if(!strcmp(level,thermal_level_name(candidate))){
			snapshot->level=candidate;
			found=true;
		}
	if(!found||
	   !ipcbus_view_int(ipcbus_view_get(value,"revision"),&revision)||revision<0)
		return EPROTO;
	zones=ipcbus_view_get(value,"zones");
	if(ipcbus_view_type(zones)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(zones)>THERMAL_STATUS_MAX)
		return EPROTO;
	snapshot->count=ipcbus_view_count(zones);
	if(!ipcbus_view_int(ipcbus_view_get(value,"total"),&total)||
	   total<snapshot->count||total>THERMAL_TOTAL_MAX||
	   !ipcbus_view_bool(ipcbus_view_get(value,"truncated"),
	   &snapshot->truncated)||
	   snapshot->truncated!=(total>snapshot->count))return EPROTO;
	snapshot->revision=(uint64_t)revision;
	snapshot->total=(uint32_t)total;
	for(size_t index=0;index<snapshot->count;index++)
		if(thermal_status_read(ipcbus_view_at(zones,index),&snapshot->zones[index]))return EPROTO;
	return 0;
}

int thermal_event_read(ipcbus_view value,thermal_status*status){
	return thermal_status_read(value,status);
}

int thermal_client_status(int bus,const char*path,thermal_snapshot*snapshot){
	ipcbus_result result={0};
	int status=0,saved=0;
	if(bus<0||!path||!snapshot)return EINVAL;
	status=ipcbus_read_property(bus,path,"Status",&result);
	if(!status&&result.flags&IPCBUS_MSGF_ERROR){
		status=-1;
		saved=-result.status;
		errno=saved>0?saved:EIO;
	}else if(!status){
		status=thermal_snapshot_read(result.value,snapshot);
	}else saved=errno;
	ipcbus_result_release(bus,&result);
	if(status&&saved>0)errno=saved;
	return status;
}

int thermal_client_subscribe(int bus,const char*path,ipcbus_event_cb callback,void*userdata){
	if(bus<0||!path||!callback)return EINVAL;
	return ipcbus_subscribe(bus,path,"Changed",callback,userdata);
}
