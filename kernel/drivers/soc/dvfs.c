/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<kernel/soc/dvfs.h>
#include<kernel/soc/cpu.h>

bool dvfs_in_atomic(void){
	cpu*c=cpu_get_current();
	return c&&(c->irq_frame||c->atomic_depth);
}

uint64_t dvfs_scale(uint64_t value,unsigned util,unsigned scale){
	return value/scale*util+value%scale*util/scale;
}

static int encode(ipcbus_writer*w,unsigned i,const dvfs_status*s){
	switch(i){
		case DVFS_GOVERNOR:return ipcbus_write_string(w,s->governor);
		case DVFS_AVAILABLE:return ipcbus_write_string(w,s->available);
		case DVFS_MIN:return ipcbus_write_int(w,s->min);
		case DVFS_MAX:return ipcbus_write_int(w,s->max);
		case DVFS_CUR:return ipcbus_write_int(w,s->cur);
		default:return EINVAL;
	}
}

static int read_status(ipcbus_writer*w,void*priv,unsigned id){
	dvfs_interface*bus=priv;
	return encode(w,id,&bus->published);
}

static int write_status(void*priv,unsigned id,ipcbus_view value){
	dvfs_interface*bus=priv;
	return bus->write(bus->data,id,value);
}

static const kobject_bus_property properties[]={
	{.name="Governor",.type=IPCBUS_TYPE_STRING,.id=DVFS_GOVERNOR,.get=read_status,.set=write_status},
	{.name="AvailableGovernors",.type=IPCBUS_TYPE_STRING,.id=DVFS_AVAILABLE,.get=read_status},
	{.name="MinFreq",.type=IPCBUS_TYPE_INTEGER,.id=DVFS_MIN,.get=read_status,.set=write_status},
	{.name="MaxFreq",.type=IPCBUS_TYPE_INTEGER,.id=DVFS_MAX,.get=read_status,.set=write_status},
	{.name="CurFreq",.type=IPCBUS_TYPE_INTEGER,.id=DVFS_CUR,.get=read_status},
};
static const kobject_bus_desc descriptor={.properties=properties,.nproperties=ARRAY_SIZE(properties)};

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
		}
		if(!(bus->pending&(1U<<i)))continue;
		ipcbus_writer_init(&w,buf,sizeof(buf));
		int error=encode(&w,i,status);
		if(!error)error=kobject_bus_set(bus->object,i,&w);
		if(!error)bus->pending&=~(1U<<i);
		if(!r)r=error;
		ipcbus_writer_fini(&w);
	}
	return r;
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
