/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<defines.h>
#include<errno.h>
#include<kernel/soc/dvfs.h>
#include<kernel/soc/cpu.h>

static const char*const names[]={
	"Governor","AvailableGovernors","MinFreq","MaxFreq","CurFreq",
};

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

static int review(ipcbus_kproperty*prop,ipcbus_view value,pid_t pid,void*priv){
	dvfs_interface*bus=priv;
	int r;
	(void)pid;
	for(unsigned i=0;i<DVFS_PROPERTIES;i++)if(bus->props[i]==prop){
		r=bus->write(bus->data,i,value);
		/* The policy publishes the resolved value, including thermal limits. */
		return r?-r:1;
	}
	return -ENODEV;
}

int dvfs_interface_update(dvfs_interface*bus,const dvfs_status*status){
	ipcbus_writer w;
	uint64_t buf[32];
	const void*data;
	size_t len;
	int r=0;
	for(unsigned i=0;i<DVFS_PROPERTIES&&!r;i++){
		if(!bus->props[i])continue;
		switch(i){
			case DVFS_GOVERNOR:if(bus->published.governor==status->governor)continue;break;
			case DVFS_AVAILABLE:if(bus->published.available==status->available)continue;break;
			case DVFS_MIN:if(bus->published.min==status->min)continue;break;
			case DVFS_MAX:if(bus->published.max==status->max)continue;break;
			case DVFS_CUR:if(bus->published.cur==status->cur)continue;break;
		}
		ipcbus_writer_init(&w,buf,sizeof(buf));
		r=encode(&w,i,status);
		if(!r)r=ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=ipcbus_kproperty_set(bus->props[i],data,len);
		ipcbus_writer_fini(&w);
	}
	if(!r)bus->published=*status;
	return r;
}

int dvfs_interface_register(dvfs_interface*bus,const dvfs_status*status){
	ipcbus_writer w;
	uint64_t buf[32];
	const void*data;
	size_t len;
	int r=0;
	for(unsigned i=0;i<DVFS_PROPERTIES&&!r;i++){
		bool ro=i==DVFS_AVAILABLE||i==DVFS_CUR;
		ipcbus_writer_init(&w,buf,sizeof(buf));
		r=encode(&w,i,status);
		if(!r)r=ipcbus_writer_finish(&w,&data,&len);
		if(!r)r=ipcbus_kproperty_create(bus->path,names[i],
			ro?IPCBUS_PROP_READONLY:IPCBUS_PROP_REVIEW,
			data,len,ro?NULL:review,bus,&bus->props[i]);
		if(!r)r=ipcbus_kproperty_set_perm(bus->props[i],0,0,0644,NULL,0);
		ipcbus_writer_fini(&w);
	}
	if(!r)bus->published=*status;
	return r;
}

void dvfs_interface_unregister(dvfs_interface*bus){
	for(unsigned i=0;i<DVFS_PROPERTIES;i++)
		ipcbus_kproperty_destroy(bus->props[i]);
	for(unsigned i=0;i<DVFS_PROPERTIES;i++)
		bus->props[i]=NULL;
}
