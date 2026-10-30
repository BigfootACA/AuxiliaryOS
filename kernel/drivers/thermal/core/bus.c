/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "thermal"
#include"thermal-core.h"
#include<kernel/core/initdata.h>
#include<kernel/ipc/ipcbus.h>
#include<stdio.h>

static const char*thermal_unavailable_reason(thermal_zone*zone){
	if(!zone->tree)return "unavailable: provider not registered";
	FOREACH_INITDATA(INITDATA_THERMAL_UNAVAILABLE,item){
		const thermal_unavailable_provider*provider=item.data->value;
		if(!fdt_node_check_compatible(zone->tree,zone->sensor_node,provider->compatible))
			return provider->reason;
	}
	return "unavailable: provider not registered";
}

int thermal_zone_bus_status(ipcbus_writer*w,const struct ipcbus_kread*read,
	void*data){
	thermal_zone*zone=data;
	(void)read;
	const char*state="unavailable",*reason="",*compatible="",*name="";
	char path[512]="";
	int temperature=0,r;
	bool absent=false;
	if(!zone||!w)return EINVAL;
	if(zone->tree&&zone->sensor_node>=0){
		for(int node=zone->sensor_node;node>=0;node=fdt_parent_offset(zone->tree,node)){
			device*provider=device_find_by_node(zone->tree,node);
			if(provider&&__atomic_load_n(&provider->absent,__ATOMIC_ACQUIRE)){
				absent=true;
				break;
			}
		}
		compatible=fdt_getprop(zone->tree,zone->sensor_node,"compatible",NULL)?:"";
		name=fdt_get_name(zone->tree,zone->sensor_node,NULL)?:"";
		(void)fdt_get_path(zone->tree,zone->sensor_node,path,sizeof(path));
	}
	if((r=thermal_lock(&thermal_registry_lock))!=0)return r;
	if(zone->sensor){
		r=thermal_device_get_temp_locked(zone->sensor,zone->sensor_channel,&temperature);
		if(!r)state="available";
		else reason=strerror(r);
	}else if(absent)
		reason="unavailable: provider absent";
	else reason=thermal_unavailable_reason(zone);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Name");ipcbus_write_string(w,zone->name);
	ipcbus_write_key(w,"State");ipcbus_write_string(w,state);
	ipcbus_write_key(w,"Reason");ipcbus_write_string(w,reason);
	ipcbus_write_key(w,"Provider");ipcbus_write_string(w,name);
	ipcbus_write_key(w,"ProviderPath");ipcbus_write_string(w,path);
	ipcbus_write_key(w,"Compatible");ipcbus_write_string(w,compatible);
	ipcbus_write_key(w,"Channel");ipcbus_write_int(w,zone->sensor_channel);
	if(!strcmp(state,"available")){
		ipcbus_write_key(w,"Temperature");ipcbus_write_int(w,temperature);
	}
	if(absent){
		ipcbus_write_key(w,"ProviderState");ipcbus_write_string(w,"absent");
	}
	ipcbus_write_map_end(w);
	mutex_unlock(&thermal_registry_lock);
	return 0;
}

int thermal_zone_bus_add(thermal_zone*zone){
	char path[64];
	snprintf(path,sizeof(path),"/kernel/thermal/zone%u",zone->id);
	return ipcbus_kproperty_create_lazy(path,"Status",IPCBUS_PROP_READONLY,
		0777U,NULL,thermal_zone_bus_status,zone,&zone->bus_status);
}

void thermal_zone_bus_remove(thermal_zone*zone){
	if(zone->bus_status)ipcbus_kproperty_destroy(zone->bus_status);
	zone->bus_status=NULL;
}
