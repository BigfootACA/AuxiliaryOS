/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* TSENS sensors (TSNn) and the virtual CPU/GPU thermal zones built on them (TZCn). */

#include<kernel/firmware/acpi-dt.h>
#include<kernel/core/of.h>
#include<stdio.h>

#define TSENS_HID_PREFIX "QCOMF"
#define TSENS_HID_BASE 0x120
#define TSENS_HID_LAST 0x14E
#define TSENS_SAMPLING_PERIOD 50
#define TSENS_PEP_PATH "\\_SB.PEP0"
#define TSENS_SENSOR_COUNT "#qcom,sensors"
#define TSENS_MAX_PER_NODE 64

#define TSENS_ZONES_PATH "/thermal-zones"
#define TSENS_ZONE_SENSORS "thermal-sensors"
#define TSENS_ZONE_TRIPS "trips"
#define TSENS_ZONE_MAPS "cooling-maps"
#define TSENS_MAP_DEVICE "cooling-device"
#define TSENS_MAP_TRIP "trip"
#define TSENS_TRIP_PASSIVE "passive"
#define TSENS_TRIP_ACTIVE "active"
#define TSENS_TRIP_CRITICAL "critical"
#define TSENS_NO_TRIP INT32_MAX
#define TSENS_KELVIN_DECI 2732
#define TSENS_MILLI_PER_DECI 100
#define TSENS_ALL_CLUSTERS SIZE_MAX

#define TSENS_VZONE_PREFIX "TZC"
#define TSENS_VZONE_SHORT "TC"
#define TSENS_VZONE_SENSOR_UID 0
#define TSENS_VZONE_COOLING_UID 1
#define TSENS_VZONE_MTL 20
#define TSENS_CLUSTER_TC1 0
#define TSENS_CLUSTER_TC2 1
#define TSENS_CLUSTER_TSP 1
#define TSENS_CRT_HID "QCOMF152"
#define TSENS_CRT_TC1 0
#define TSENS_CRT_TC2 1
#define TSENS_CPU_PASSIVE_MIN 108000
#define TSENS_CRT_TSP 10
#define TSENS_GPU_HID "QCOMF153"
#define TSENS_GPU_TSP 2
#define TSENS_MAX_COOLING (ACPI_MAX_CLUSTERS*16+1+ACPI_COOLING_MAX)


static const char*const tsens_cluster_hid[]={"QCOMF154","QCOMF151"};

typedef struct tsens_trips{
	int32_t passive;
	int32_t critical;
	int32_t active;
	int active_device;
	const char*active_path;
}tsens_trips;

static size_t tsens_next_sensor;
static size_t tsens_next_zone;

static void tsens_begin(aml_bytes*scope,acpi_dt_context*context){
	tsens_next_sensor=0;
	tsens_next_zone=0;
}

static void tsens_add(aml_bytes*scope,acpi_dt_context*context,int node,size_t index){
	aml_bytes device;
	char name[5],hid[9];
	const uint32_t*cell;
	const void*fdt=context->fdt;
	int length;
	size_t sensors;
	if(!acpi_dt_is_compatible(fdt,node,"qcom,tsens-v2"))return;
	cell=fdt_getprop(fdt,node,TSENS_SENSOR_COUNT,&length);
	if(!cell||length<(int)sizeof(uint32_t)){
		acpi_dt_error("%s has no %s; its sensors are not published",fdt_get_name(fdt,node,NULL),TSENS_SENSOR_COUNT);
		return;
	}
	sensors=fdt32_to_cpu(*cell);
	if(sensors>TSENS_MAX_PER_NODE){
		acpi_dt_error(
			"%s claims %u sensors; refusing more than %u",
			fdt_get_name(fdt,node,NULL),(unsigned)sensors,(unsigned)TSENS_MAX_PER_NODE
		);
		return;
	}
	for(size_t sensor=0;sensor<sensors;sensor++){
		size_t id=TSENS_HID_BASE+tsens_next_sensor;
		if(id>TSENS_HID_LAST){
			acpi_dt_error(
				"sensor %u would need an id past %s%03X; stopping",
				(unsigned)tsens_next_sensor,TSENS_HID_PREFIX,TSENS_HID_LAST
			);
			return;
		}
		if(!dsdt_device_name(name,"TSN","TS",tsens_next_sensor))return;
		snprintf(hid,sizeof(hid),"%s%03X",TSENS_HID_PREFIX,(unsigned)id);
		aml_bytes_init(&device);
		aml_gen_name_string8(&device,"_HID",dsdt_soc_hid(fdt,hid).text);
		aml_gen_name_integer(&device,"_UID",tsens_next_sensor);
		dsdt_add_dependency(&device,TSENS_PEP_PATH);
		aml_gen_name_integer(&device,"_TSP",TSENS_SAMPLING_PERIOD);
		aml_gen_thermal_zone(scope,name,&device);
		aml_bytes_free(&device);
		tsens_next_sensor++;
	}
	acpi_dt_info(
		"%s contributed %u sensors, %u published so far",
		fdt_get_name(fdt,node,NULL),(unsigned)sensors,(unsigned)tsens_next_sensor
	);
}

static int tsens_phandle_node(const void*fdt,int node,const char*property){
	int length;
	const uint32_t*cell=fdt_getprop(fdt,node,property,&length);
	if(!cell||length<(int)sizeof(uint32_t))return -1;
	return of_node_offset_by_phandle(fdt,fdt32_to_cpu(*cell));
}

extern const driver_acpi_ops qcom_tsens_acpi;

static bool tsens_zone_is_tsens(acpi_dt_context*context,int zone){
	int sensor=tsens_phandle_node(context->fdt,zone,TSENS_ZONE_SENSORS);
	if(sensor<0)return false;
	if(!acpi_dt_is_compatible(context->fdt,sensor,"qcom,tsens-v2"))return false;
	for(int node=acpi_dt_next_owned(context,&qcom_tsens_acpi,-1);node>=0;node=acpi_dt_next_owned(context,&qcom_tsens_acpi,node))
		if(node==sensor)return true;
	return false;
}

static bool tsens_zone_cools_cluster(const void*fdt,int zone,const acpi_dt_topology*topology,size_t cluster){
	int maps,map;
	if(cluster==TSENS_ALL_CLUSTERS)return true;
	maps=of_subnode_offset(fdt,zone,TSENS_ZONE_MAPS);
	if(maps<0)return false;
	fdt_for_each_subnode(map,fdt,maps){
		int device=tsens_phandle_node(fdt,map,TSENS_MAP_DEVICE);
		if(device<0)continue;
		for(size_t i=0;i<topology->core_count;i++)
			if(topology->cores[i].node==device&&topology->cores[i].cluster==cluster)return true;
	}
	return false;
}

static void tsens_zone_trips(const void*fdt,int zone,tsens_trips*trips){
	const char*type;
	const uint32_t*cell;
	int tripset,trip,maps,map,device,length;
	int32_t temperature;
	tripset=of_subnode_offset(fdt,zone,TSENS_ZONE_TRIPS);
	if(tripset<0)return;
	fdt_for_each_subnode(trip,fdt,tripset){
		type=fdt_getprop(fdt,trip,"type",NULL);
		cell=fdt_getprop(fdt,trip,"temperature",&length);
		if(!type||!cell||length<(int)sizeof(uint32_t))continue;
		temperature=(int32_t)fdt32_to_cpu(*cell);
		if(!strcmp(type,TSENS_TRIP_PASSIVE)&&temperature<trips->passive)trips->passive=temperature;
		if(!strcmp(type,TSENS_TRIP_CRITICAL)&&temperature<trips->critical)trips->critical=temperature;
	}
	maps=of_subnode_offset(fdt,zone,TSENS_ZONE_MAPS);
	if(maps<0)return;
	fdt_for_each_subnode(map,fdt,maps){
		trip=tsens_phandle_node(fdt,map,TSENS_MAP_TRIP);
		device=tsens_phandle_node(fdt,map,TSENS_MAP_DEVICE);
		if(trip<0||device<0)continue;
		type=fdt_getprop(fdt,trip,"type",NULL);
		cell=fdt_getprop(fdt,trip,"temperature",&length);
		if(!type||!cell||length<(int)sizeof(uint32_t))continue;
		if(strcmp(type,TSENS_TRIP_ACTIVE))continue;
		temperature=(int32_t)fdt32_to_cpu(*cell);
		if(temperature<trips->active){
			trips->active=temperature;
			trips->active_device=device;
		}
	}
}

static void tsens_collect_trips(acpi_dt_context*context,const acpi_dt_topology*topology,size_t cluster,tsens_trips*trips){
	const void*fdt=context->fdt;
	int zones,zone;
	trips->passive=TSENS_NO_TRIP;
	trips->critical=TSENS_NO_TRIP;
	trips->active=TSENS_NO_TRIP;
	trips->active_device=-1;
	trips->active_path=NULL;
	zones=of_path_offset(fdt,TSENS_ZONES_PATH);
	if(zones<0)return;
	fdt_for_each_subnode(zone,fdt,zones){
		if(!tsens_zone_is_tsens(context,zone)||!tsens_zone_cools_cluster(fdt,zone,topology,cluster))continue;
		tsens_zone_trips(fdt,zone,trips);
	}
	if(trips->passive!=TSENS_NO_TRIP&&trips->passive<TSENS_CPU_PASSIVE_MIN)trips->passive=TSENS_CPU_PASSIVE_MIN;
}

static uint64_t tsens_deci_kelvin(int32_t millicelsius){
	return (uint64_t)(TSENS_KELVIN_DECI+millicelsius/TSENS_MILLI_PER_DECI);
}

static void tsens_add_path_package(aml_bytes*zone,const char*name,const char*const*paths,size_t count){
	aml_bytes elements,value;
	aml_bytes_init(&elements);
	for(size_t i=0;i<count;i++)aml_gen_name_ref(&elements,paths[i]);
	aml_bytes_init(&value);
	aml_gen_package(&value,count,&elements);
	aml_gen_name_bytes(zone,name,&value);
	aml_bytes_free(&value);
	aml_bytes_free(&elements);
}

static void tsens_add_virtual_zone(
	aml_bytes*scope,const char*hid,size_t uid,const tsens_trips*trips,const char*const*cooling,
	size_t cooling_count,uint64_t tc1,uint64_t tc2,uint64_t tsp
){
	aml_bytes zone;
	char name[5];
	if(!dsdt_device_name(name,TSENS_VZONE_PREFIX,TSENS_VZONE_SHORT,tsens_next_zone))return;
	aml_bytes_init(&zone);
	aml_gen_name_string8(&zone,"_HID",hid);
	aml_gen_name_integer(&zone,"_UID",uid);
	dsdt_add_dependency(&zone,TSENS_PEP_PATH);
	if(cooling_count){
		tsens_add_path_package(&zone,"_TZD",cooling,cooling_count);
		if(trips&&trips->passive!=TSENS_NO_TRIP){
			aml_gen_name_integer(&zone,"_PSV",tsens_deci_kelvin(trips->passive));
			aml_gen_name_integer(&zone,"_MTL",TSENS_VZONE_MTL);
			aml_gen_name_integer(&zone,"_TC1",tc1);
			aml_gen_name_integer(&zone,"_TC2",tc2);
			aml_gen_name_integer(&zone,"_TZP",0);
		}
		if(trips&&trips->critical!=TSENS_NO_TRIP)aml_gen_name_integer(&zone,"_CRT",tsens_deci_kelvin(trips->critical));
	}
	if(trips&&trips->active!=TSENS_NO_TRIP&&trips->active_path){
		aml_gen_name_integer(&zone,"_AC0",tsens_deci_kelvin(trips->active));
		tsens_add_path_package(&zone,"_AL0",&trips->active_path,1);
	}
	aml_gen_name_integer(&zone,"_TSP",tsp);
	aml_gen_thermal_zone(scope,name,&zone);
	aml_bytes_free(&zone);
	acpi_dt_info(
		"%s is %s uid %u, passive %d, critical %d, active %d %s, %u cooling devices",
		name,hid,(unsigned)uid,
		(int)(trips?trips->passive:TSENS_NO_TRIP),
		(int)(trips?trips->critical:TSENS_NO_TRIP),
		(int)(trips?trips->active:TSENS_NO_TRIP),
		trips&&trips->active_path?trips->active_path:"-",
		(unsigned)cooling_count
	);
	tsens_next_zone++;
}

static void tsens_end(aml_bytes*scope,acpi_dt_context*context,size_t count){
	const acpi_dt_topology*topology=&context->topology;
	const char*cooling[TSENS_MAX_COOLING];
	const char*pep=TSENS_PEP_PATH;
	const char*path;
	tsens_trips trips;
	size_t cooling_count;
	if(!tsens_next_sensor)return;
	for(size_t cluster=0;cluster<topology->cluster_count&&cluster<ARRAY_SIZE(tsens_cluster_hid);cluster++){
		tsens_collect_trips(context,topology,cluster,&trips);
		trips.critical=TSENS_NO_TRIP;
		if(trips.active_device>=0)trips.active_path=acpi_namespace_lookup(&context->namespace,trips.active_device);
		dsdt_hid hid=dsdt_soc_hid(context->fdt,tsens_cluster_hid[cluster]);
		tsens_add_virtual_zone(scope,hid.text,TSENS_VZONE_SENSOR_UID,NULL,NULL,0,0,0,TSENS_CLUSTER_TSP);
		tsens_add_virtual_zone(
			scope,hid.text,TSENS_VZONE_COOLING_UID,&trips,&pep,1,
			TSENS_CLUSTER_TC1,TSENS_CLUSTER_TC2,TSENS_CLUSTER_TSP
		);
	}
	cooling_count=0;
	for(size_t i=0;i<topology->core_count&&cooling_count<TSENS_MAX_COOLING-1-ACPI_COOLING_MAX;i++){
		if(!topology->cores[i].enabled)continue;
		path=acpi_namespace_lookup(&context->namespace,topology->cores[i].node);
		if(path)cooling[cooling_count++]=path;
	}
	cooling[cooling_count++]=TSENS_PEP_PATH;
	for(size_t i=0;i<context->cooling.count&&i<ACPI_COOLING_MAX;i++)cooling[cooling_count++]=context->cooling.paths[i];
	tsens_collect_trips(context,topology,TSENS_ALL_CLUSTERS,&trips);
	if(trips.active_device>=0)trips.active_path=acpi_namespace_lookup(&context->namespace,trips.active_device);
	tsens_add_virtual_zone(
		scope,dsdt_soc_hid(context->fdt,TSENS_CRT_HID).text,TSENS_VZONE_SENSOR_UID,&trips,cooling,cooling_count,
		TSENS_CRT_TC1,TSENS_CRT_TC2,TSENS_CRT_TSP
	);
	tsens_add_virtual_zone(
		scope,dsdt_soc_hid(context->fdt,TSENS_GPU_HID).text,TSENS_VZONE_SENSOR_UID,NULL,NULL,0,0,0,TSENS_GPU_TSP
	);
}

const driver_acpi_ops qcom_tsens_acpi={
	.dt_order=ACPI_DT_TSENS,
	.dt_begin=tsens_begin,
	.dt_describe=tsens_add,
	.dt_end=tsens_end,
};
