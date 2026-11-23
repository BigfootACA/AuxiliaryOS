/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dvfs.h>
#include<kernel/soc/cpu.h>
#include<aux/permissions.h>

#define DVFS_DEVICE_PATH_MAX 192U

bool dvfs_in_atomic(void){
	cpu*c=cpu_get_current();
	return c&&(c->irq_frame||c->atomic_depth);
}

uint64_t dvfs_scale(uint64_t value,unsigned util,unsigned scale){
	return value/scale*util+value%scale*util/scale;
}

static int empty_array(ipcbus_writer*w){
	ipcbus_write_array_begin(w);
	ipcbus_write_array_end(w);
	return w->error;
}

static int encode(ipcbus_writer*w,dvfs_interface*bus,unsigned i,
	const dvfs_status*s){
	switch(i){
		case DVFS_GOVERNOR:return ipcbus_write_string(w,s->governor);
		case DVFS_AVAILABLE:return ipcbus_write_string(w,s->available);
		case DVFS_MIN:return ipcbus_write_int(w,s->min);
		case DVFS_MAX:return ipcbus_write_int(w,s->max);
		case DVFS_CUR:return ipcbus_write_int(w,s->cur);
		case DVFS_DEVICE:{
			char path[DVFS_DEVICE_PATH_MAX]="";
			if(bus->device&&bus->device->id[0])
				(void)kobject_bus_path(path,sizeof(path),
					"/kernel/device",bus->device->id);
			return ipcbus_write_string(w,path);
		}
		case DVFS_INSTANCE:
			return ipcbus_write_int(w,bus->device?
				bus->device->bus_instance:0);
		case DVFS_CPUS:
			return bus->read_cpus?bus->read_cpus(bus->data,w):
				empty_array(w);
		case DVFS_OPPS:
			return bus->read_opps?bus->read_opps(bus->data,w):
				empty_array(w);
		case DVFS_LIMITS:
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"min_hz");
			ipcbus_write_int(w,s->min);
			ipcbus_write_key(w,"max_hz");
			ipcbus_write_int(w,s->max);
			ipcbus_write_map_end(w);
			return w->error;
		default:return EINVAL;
	}
}

static int read_status(ipcbus_writer*w,void*priv,unsigned id){
	dvfs_interface*bus=priv;
	return encode(w,bus,id,&bus->published);
}

static int write_status(void*priv,unsigned id,ipcbus_view value){
	dvfs_interface*bus=priv;
	return bus->write(bus->data,id,value);
}

static const kobject_bus_property properties[]={
	{.name="Governor",.type=IPCBUS_TYPE_STRING,.id=DVFS_GOVERNOR,.mode=0664,.gid=AUX_DVFS_GID,.get=read_status,.set=write_status},
	{.name="AvailableGovernors",.type=IPCBUS_TYPE_STRING,.id=DVFS_AVAILABLE,.get=read_status},
	{.name="MinFreq",.type=IPCBUS_TYPE_INTEGER,.id=DVFS_MIN,.mode=0664,.gid=AUX_DVFS_GID,.get=read_status,.set=write_status},
	{.name="MaxFreq",.type=IPCBUS_TYPE_INTEGER,.id=DVFS_MAX,.mode=0664,.gid=AUX_DVFS_GID,.get=read_status,.set=write_status},
	{.name="CurFreq",.type=IPCBUS_TYPE_INTEGER,.id=DVFS_CUR,.get=read_status},
	{.name="Device",.type=IPCBUS_TYPE_STRING,.id=DVFS_DEVICE,.get=read_status},
	{.name="Instance",.type=IPCBUS_TYPE_INTEGER,.id=DVFS_INSTANCE,.get=read_status},
	{.name="RelatedCpus",.type=IPCBUS_TYPE_ARRAY,.id=DVFS_CPUS,.get=read_status},
	{.name="OPPs",.type=IPCBUS_TYPE_ARRAY,.id=DVFS_OPPS,.get=read_status},
	{.name="Limits",.type=IPCBUS_TYPE_MAP,.id=DVFS_LIMITS,.mode=0664,.gid=AUX_DVFS_GID,.get=read_status,.set=write_status},
};
static const kobject_bus_desc descriptor={.properties=properties,.nproperties=ARRAY_SIZE(properties),.system_only=true};

int dvfs_interface_update(dvfs_interface*bus,const dvfs_status*status){
	ipcbus_writer w;
	uint64_t buf[32];
	int r=0;
	dvfs_status previous=bus->published;
	bus->published=*status;
	for(unsigned i=0;i<DVFS_PROPERTIES;i++){
		if(!bus->object)continue;
		switch(i){
			case DVFS_GOVERNOR:if(previous.governor!=status->governor)bus->pending|=1U<<i;break;
			case DVFS_AVAILABLE:if(previous.available!=status->available)bus->pending|=1U<<i;break;
			case DVFS_MIN:if(previous.min!=status->min)bus->pending|=1U<<i;break;
			case DVFS_MAX:if(previous.max!=status->max)bus->pending|=1U<<i;break;
			case DVFS_CUR:if(previous.cur!=status->cur)bus->pending|=1U<<i;break;
			case DVFS_LIMITS:
				if(previous.min!=status->min||previous.max!=status->max)
					bus->pending|=1U<<i;
				break;
		}
		if(!(bus->pending&(1U<<i)))continue;
		ipcbus_writer_init(&w,buf,sizeof(buf));
		int error=encode(&w,bus,i,status);
		if(!error)error=kobject_bus_set(bus->object,i,&w);
		if(!error)bus->pending&=~(1U<<i);
		if(!r)r=error;
		ipcbus_writer_fini(&w);
	}
	return r;
}

int dvfs_interface_refresh(dvfs_interface*bus,unsigned property){
	if(!bus||property>=DVFS_PROPERTIES)return EINVAL;
	if(property>=sizeof(bus->pending)*8)return EINVAL;
	bus->pending|=1U<<property;
	return dvfs_interface_update(bus,&bus->published);
}

int dvfs_parse_limits(ipcbus_view value,uint64_t*min,uint64_t*max){
	int64_t low,high;
	if(!min||!max||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)
		return EINVAL;
	for(size_t i=0;i<ipcbus_view_count(value);i++){
		const char*key=ipcbus_view_key_at(value,i,NULL);
		if(!key||(strcmp(key,"min_hz")&&strcmp(key,"max_hz")))
			return EINVAL;
	}
	if(!ipcbus_view_int(ipcbus_view_get(value,"min_hz"),&low)||
	   !ipcbus_view_int(ipcbus_view_get(value,"max_hz"),&high)||
	   low<0||high<0)
		return EINVAL;
	*min=(uint64_t)low,*max=(uint64_t)high;
	return 0;
}

int dvfs_interface_register(dvfs_interface*bus,const dvfs_status*status){
	bus->published=*status;
	bus->pending=0;
	return kobject_bus_register(bus->path,&descriptor,bus,&bus->object);
}

void dvfs_interface_unregister(dvfs_interface*bus){
	kobject_bus_unregister(bus->object);
	bus->object=NULL;
}
