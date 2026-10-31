// SPDX-License-Identifier: GPL-2.0-or-later
/* PCI functions, configuration access and claims on ipcbus. */

#define TAG "pci-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/pci/pci.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>

#define PCI_BUS_PATH "/kernel/pci"
#define PCI_PATH_MAX 160U
#define PCI_EXT_CAP_ID_LMR 0x27
#define PCI_LMR_CAPS 0x04
#define PCI_LMR_CAPS_DRIVER 0x0001
#define PCI_LMR_PORT_STATUS 0x06
#define PCI_LMR_STATUS_READY 0x0001
#define PCI_LMR_STATUS_SOFTWARE 0x0002

struct pci_session;
struct pci_object{
	pci_dev*dev;
	uint64_t instance;
	spinlock lock;
	spinlock ref_lock;
	wait_queue refs_wait;
	wait_queue sessions_wait;
	unsigned refs;
	uint64_t generation;
	uint64_t sequence;
	struct pci_session*sessions;
	char path[PCI_PATH_MAX];
	ipcbus_kproperty*device_prop;
	ipcbus_kproperty*instance_prop;
	ipcbus_kproperty*info;
	ipcbus_kproperty*bars;
	ipcbus_kproperty*link;
	ipcbus_kproperty*config_size;
	ipcbus_kproperty*margin;
	ipcbus_kproperty*capabilities;
	ipcbus_kchannel*changed;
	ipcbus_kmethod*read_config;
	ipcbus_kmethod*claim;
	ipcbus_kmethod*reset;
	bool removed;
};

struct pci_session{
	struct pci_object*object;
	struct pci_session*next;
	uint64_t bus;
	uint64_t instance;
	char path[PCI_PATH_MAX];
	ipcbus_kproperty*owner_bus;
	ipcbus_kmethod*write_config;
	ipcbus_kmethod*close;
	ipcbus_kwatch*watch;
	work_struct destroy_work;
	bool closed;
	bool stopping;
	bool destroy_queued;
};

static mutex pci_root_lock=mutex_initiator("pci-ipcbus-root");
static ipcbus_collection pci_root;
static bool pci_root_ready;
static uint64_t next_instance;
static uint64_t next_session;

static struct pci_object*pci_object_get(struct pci_object*object){
	if(!object)return NULL;
	spinlock_lock(&object->ref_lock);
	if(object->removed){
		spinlock_unlock(&object->ref_lock);
		return NULL;
	}
	object->refs++;
	spinlock_unlock(&object->ref_lock);
	return object;
}

static void pci_object_put(struct pci_object*object){
	bool wake=false,free_object=false;
	spinlock_lock(&object->ref_lock);
	if(!--object->refs)free_object=true;
	else if(object->removed&&object->refs==1)wake=true;
	spinlock_unlock(&object->ref_lock);
	if(wake)wait_queue_wake_all(&object->refs_wait);
	if(free_object)free(object);
}

static void pci_object_wait_refs(struct pci_object*object){
	spinlock_lock(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_uninterruptible(&object->refs_wait,
			&object->ref_lock);
	spinlock_unlock(&object->ref_lock);
}

static pci_dev*pci_object_dev(struct pci_object*object){
	pci_dev*dev;
	spinlock_lock(&object->lock);
	dev=object->removed?NULL:object->dev;
	spinlock_unlock(&object->lock);
	return dev;
}

static void pci_write_sequence(ipcbus_writer*w,struct pci_object*object){
	ipcbus_write_key(w,"sequence");
	ipcbus_write_int(w,MIN(__atomic_add_fetch(&object->sequence,1,
		__ATOMIC_ACQ_REL),(uint64_t)INT64_MAX));
	ipcbus_write_key(w,"monotonic_ns");
	ipcbus_write_int(w,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_key(w,"generation");
	ipcbus_write_int(w,MIN(__atomic_load_n(&object->generation,
		__ATOMIC_ACQUIRE),(uint64_t)INT64_MAX));
}

static int pci_device_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct pci_object*object=priv;
	pci_dev*dev=pci_object_dev(object);
	char path[PCI_PATH_MAX];
	(void)read;
	if(!dev||!dev->dev||kobject_bus_path(path,sizeof(path),
	   "/kernel/device",dev->dev->id))return ENODATA;
	return ipcbus_write_string(w,path);
}

static int pci_instance_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct pci_object*object=priv;
	(void)read;
	return ipcbus_write_int(w,MIN(object->instance,(uint64_t)INT64_MAX));
}

static int pci_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct pci_object*object=priv;
	pci_dev*dev=pci_object_dev(object);
	(void)read;
	if(!dev)return ENODEV;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"domain");
	ipcbus_write_int(w,dev->bus->domain->number);
	ipcbus_write_key(w,"bus");ipcbus_write_int(w,dev->bus->number);
	ipcbus_write_key(w,"device");ipcbus_write_int(w,PCI_SLOT(dev->devfn));
	ipcbus_write_key(w,"function");ipcbus_write_int(w,PCI_FUNC(dev->devfn));
	ipcbus_write_key(w,"vendor");ipcbus_write_int(w,dev->vendor);
	ipcbus_write_key(w,"product");ipcbus_write_int(w,dev->device);
	ipcbus_write_key(w,"class");ipcbus_write_int(w,dev->class);
	ipcbus_write_key(w,"revision");ipcbus_write_int(w,dev->revision);
	ipcbus_write_key(w,"driver");
	if(dev->driver)ipcbus_write_string(w,dev->driver->name);
	else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static void pci_write_u64(ipcbus_writer*w,uint64_t value){
	uint8_t bytes[8];
	for(unsigned i=0;i<sizeof(bytes);i++)bytes[i]=(uint8_t)(value>>(i*8));
	ipcbus_write_blob(w,bytes,sizeof(bytes));
}

static int pci_bars_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct pci_object*object=priv;
	pci_dev*dev=pci_object_dev(object);
	unsigned count=0;
	(void)read;
	if(!dev)return ENODEV;
	for(unsigned i=0;i<PCI_NUM_BARS;i++)
		if(dev->resource[i].size)count++;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"count");ipcbus_write_int(w,count);
	ipcbus_write_key(w,"entries");ipcbus_write_array_begin(w);
	for(unsigned i=0;i<PCI_NUM_BARS;i++){
		struct pci_resource*res=&dev->resource[i];
		const char*kind;
		if(!res->size)continue;
		kind=(res->flags&PCI_RESOURCE_IO)?"io":
			(res->flags&PCI_RESOURCE_ROM)?"rom":
			(res->flags&PCI_RESOURCE_MEM64)?"mem64":"mem";
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"index");ipcbus_write_int(w,i);
		ipcbus_write_key(w,"kind");ipcbus_write_string(w,kind);
		ipcbus_write_key(w,"start");pci_write_u64(w,res->bus_addr);
		ipcbus_write_key(w,"size_bytes");
		ipcbus_write_int(w,MIN(res->size,(uint64_t)INT64_MAX));
		ipcbus_write_key(w,"prefetchable");
		ipcbus_write_bool(w,res->flags&PCI_RESOURCE_PREFETCH);
		ipcbus_write_key(w,"claimed");ipcbus_write_bool(w,res->assigned);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static uint64_t pci_speed_mtps(unsigned code){
	switch(code){
		case 1:return 2500;case 2:return 5000;case 3:return 8000;
		case 4:return 16000;case 5:return 32000;case 6:return 64000;
		default:return 0;
	}
}

static int pci_link_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct pci_object*object=priv;
	pci_dev*dev=pci_object_dev(object);
	uint32_t cap=0;
	uint16_t status=0;
	uint64_t speed=0,max_speed=0;
	unsigned width=0,max_width=0;
	(void)read;
	if(!dev)return ENODEV;
	if(dev->pcie_cap&&!pci_read_config_dword(dev,
	   dev->pcie_cap+PCI_EXP_LNKCAP,&cap)&&
	   !pci_read_config_word(dev,dev->pcie_cap+PCI_EXP_LNKSTA,&status)){
		speed=pci_speed_mtps(status&0xf);
		max_speed=pci_speed_mtps(cap&0xf);
		width=(status>>4)&0x3f;
		max_width=(cap>>4)&0x3f;
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"speed_mtps");
	if(speed)ipcbus_write_int(w,speed);else ipcbus_write_null(w);
	ipcbus_write_key(w,"width");
	if(width)ipcbus_write_int(w,width);else ipcbus_write_null(w);
	ipcbus_write_key(w,"max_width");
	if(max_width)ipcbus_write_int(w,max_width);else ipcbus_write_null(w);
	ipcbus_write_key(w,"max_speed_mtps");
	if(max_speed)ipcbus_write_int(w,max_speed);else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int pci_config_size_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	struct pci_object*object=priv;
	pci_dev*dev=pci_object_dev(object);
	(void)read;
	if(!dev)return ENODEV;
	return ipcbus_write_int(w,dev->cfg_size);
}

static int pci_margin_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct pci_object*object=priv;
	pci_dev*dev=pci_object_dev(object);
	uint32_t header=0,caps=0;
	uint16_t status=0;
	unsigned pos;
	bool present=false;
	(void)read;
	if(!dev)return ENODEV;
	if((pos=pci_find_ext_capability(dev,PCI_EXT_CAP_ID_LMR))){
		present=!pci_read_config_dword(dev,pos,&header)&&
			!pci_read_config_dword(dev,pos+PCI_LMR_CAPS,&caps)&&
			!pci_read_config_word(dev,pos+PCI_LMR_PORT_STATUS,&status);
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"present");ipcbus_write_bool(w,present);
	ipcbus_write_key(w,"version");
	if(present)ipcbus_write_int(w,(header>>16)&0xf);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"driver_control");
	if(present)ipcbus_write_bool(w,caps&PCI_LMR_CAPS_DRIVER);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"ready");
	if(present)ipcbus_write_bool(w,status&PCI_LMR_STATUS_READY);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"software_ready");
	if(present)ipcbus_write_bool(w,status&PCI_LMR_STATUS_SOFTWARE);
	else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int pci_capabilities_read(ipcbus_writer*w,const ipcbus_kread*read,
	void*priv){
	(void)read;(void)priv;
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"read_config");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"claim");ipcbus_write_bool(w,true);
	ipcbus_write_key(w,"margin_control");ipcbus_write_bool(w,false);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_map_end(w);
	return w->error;
}

static void pci_object_changed(struct pci_object*object,const char*what){
	struct pci_object*ref=pci_object_get(object);
	ipcbus_writer w;
	const void*data;
	size_t length;
	if(!ref)return;
	__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	pci_write_sequence(&w,object);
	ipcbus_write_key(&w,"field");ipcbus_write_string(&w,what);
	ipcbus_write_map_end(&w);
	if(!w.error&&!ipcbus_writer_finish(&w,&data,&length)&&object->changed)
		(void)ipcbus_kchannel_send(object->changed,data,length);
	ipcbus_writer_fini(&w);
	pci_object_put(ref);
}

static bool pci_request_keys(ipcbus_view request,const char*const*keys,
	size_t count){
	size_t i,j;
	bool seen;
	if(!request.at||ipcbus_view_type(request)!=IPCBUS_TYPE_MAP)return false;
	for(i=0;i<ipcbus_view_count(request);i++){
		const char*key=ipcbus_view_key_at(request,i,NULL);
		if(!key)return false;
		for(seen=false,j=0;j<count;j++)
			if(!strcmp(key,keys[j]))seen=true;
		if(!seen)return false;
	}
	return true;
}

static int pci_read_config_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"offset","width","count"};
	struct pci_object*object=priv,*ref;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value;
	pci_dev*dev;
	uint8_t data[1024];
	int64_t offset,width,count=1;
	uint32_t word;
	size_t i;
	ipcbus_writer w;
	const void*payload;
	size_t length;
	int r=0;
	if(!(ref=pci_object_get(object)))return -ENODEV;
	if(!(dev=pci_object_dev(object))){r=ENODEV;goto out;}
	if(!pci_request_keys(request,keys,ARRAY_SIZE(keys))){r=EINVAL;goto out;}
	value=ipcbus_view_get(request,"offset");
	if(!ipcbus_view_int(value,&offset)){r=EINVAL;goto out;}
	value=ipcbus_view_get(request,"width");
	if(!ipcbus_view_int(value,&width)){r=EINVAL;goto out;}
	value=ipcbus_view_get(request,"count");
	if(value.at&&!ipcbus_view_int(value,&count)){r=EINVAL;goto out;}
	if(offset<0||count<1||(width!=1&&width!=2&&width!=4)||
	   (offset&(width-1))||(uint64_t)count>(sizeof(data)/(uint64_t)width)||
	   (uint64_t)offset+(uint64_t)width*(uint64_t)count>dev->cfg_size){
		r=ERANGE;goto out;
	}
	for(i=0;i<(size_t)count;i++){
		word=0xffffffff;
		if((r=pci_bus_read_config(dev->bus,dev->devfn,
		   (unsigned)offset+i*width,width,&word)))goto out;
		for(unsigned b=0;b<(unsigned)width;b++)
			data[i*width+b]=(uint8_t)(word>>(b*8));
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_blob(&w,data,(size_t)count*width);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&payload,&length);
	if(!r)r=ipcbus_kcall_reply(call,payload,length);
	ipcbus_writer_fini(&w);
out:
	pci_object_put(ref);
	return r>0?-r:0;
}

static void pci_session_free(struct pci_session*session){
	struct pci_object*object;
	struct pci_session**link;
	if(!session)return;
	object=session->object;
	ipcbus_kwatch_cancel(session->watch);session->watch=NULL;
	ipcbus_kmethod_destroy(session->close);session->close=NULL;
	ipcbus_kmethod_destroy(session->write_config);
	session->write_config=NULL;
	ipcbus_kproperty_destroy(session->owner_bus);session->owner_bus=NULL;
	spinlock_lock(&object->lock);
	for(link=&object->sessions;*link&&*link!=session;link=&(*link)->next);
	if(*link==session)*link=session->next;
	spinlock_unlock(&object->lock);
	wait_queue_wake_all(&object->sessions_wait);
	free(session);
}

static void pci_session_destroy_work(work_struct*work){
	pci_session_free(container_of_work(work,struct pci_session,
		destroy_work));
}

static void pci_session_queue_destroy(struct pci_session*session){
	if(!session||__atomic_exchange_n(&session->destroy_queued,true,
	   __ATOMIC_ACQ_REL))return;
	__atomic_store_n(&session->stopping,true,__ATOMIC_RELEASE);
	(void)queue_work(system_wq,&session->destroy_work);
}

static int pci_write_config_call(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"offset","width","data","mask"};
	struct pci_session*session=priv;
	struct pci_object*object=session->object,*ref;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value;
	pci_dev*dev;
	const uint8_t*blob,*mask=NULL;
	size_t blob_len,mask_len=0;
	int64_t offset,width;
	uint32_t word=0,bits=0;
	ipcbus_writer w;
	const void*payload;
	size_t length;
	int r=0;
	if(ipcbus_kcall_bus(call)!=session->bus)return -EACCES;
	if(!(ref=pci_object_get(object)))return -ENODEV;
	if(!(dev=pci_object_dev(object))){r=ENODEV;goto out;}
	spinlock_lock(&object->lock);
	if(session->closed){spinlock_unlock(&object->lock);r=ENODEV;goto out;}
	spinlock_unlock(&object->lock);
	if(!pci_request_keys(request,keys,ARRAY_SIZE(keys))){r=EINVAL;goto out;}
	value=ipcbus_view_get(request,"offset");
	if(!ipcbus_view_int(value,&offset)){r=EINVAL;goto out;}
	value=ipcbus_view_get(request,"width");
	if(!ipcbus_view_int(value,&width)){r=EINVAL;goto out;}
	value=ipcbus_view_get(request,"data");
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_BLOB){r=EINVAL;goto out;}
	blob=ipcbus_view_blob(value,&blob_len);
	value=ipcbus_view_get(request,"mask");
	if(value.at){
		if(ipcbus_view_type(value)!=IPCBUS_TYPE_BLOB){r=EINVAL;goto out;}
		mask=ipcbus_view_blob(value,&mask_len);
	}
	if(!blob||(value.at&&!mask)){r=EINVAL;goto out;}
	if(offset<0||(width!=1&&width!=2&&width!=4)||(offset&(width-1))||
	   blob_len!=(size_t)width||(mask&&mask_len!=(size_t)width)||
	   (uint64_t)offset+(uint64_t)width>dev->cfg_size){r=ERANGE;goto out;}
	for(unsigned b=0;b<(unsigned)width;b++){
		word|=(uint32_t)blob[b]<<(b*8);
		if(mask)bits|=(uint32_t)mask[b]<<(b*8);
	}
	if(mask){
		uint32_t current=0;
		if((r=pci_bus_read_config(dev->bus,dev->devfn,
		   (unsigned)offset,width,&current)))goto out;
		word=(current&~bits)|(word&bits);
	}
	if((r=pci_bus_write_config(dev->bus,dev->devfn,(unsigned)offset,
	   width,word)))goto out;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"completed");ipcbus_write_int(&w,width);
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&payload,&length);
	if(!r)r=ipcbus_kcall_reply(call,payload,length);
	ipcbus_writer_fini(&w);
out:
	pci_object_put(ref);
	return r>0?-r:0;
}

static int pci_close_call(ipcbus_kcall*call,void*priv){
	struct pci_session*session=priv;
	ipcbus_writer w;
	const void*data;
	size_t length;
	int r;
	if(ipcbus_kcall_bus(call)!=session->bus)return -EACCES;
	spinlock_lock(&session->object->lock);
	session->closed=true;
	spinlock_unlock(&session->object->lock);
	pci_session_queue_destroy(session);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static void pci_session_gone(uint64_t bus,void*priv){
	struct pci_session*session=priv;
	(void)bus;
	spinlock_lock(&session->object->lock);
	session->closed=true;
	spinlock_unlock(&session->object->lock);
	pci_session_queue_destroy(session);
}

static int pci_claim_call(ipcbus_kcall*call,void*priv){
	struct pci_object*object=priv,*ref;
	struct pci_session*session=NULL;
	pci_dev*dev;
	ipcbus_writer w,owner;
	const void*data;
	size_t length;
	uint64_t bus=ipcbus_kcall_bus(call),instance;
	int r=0;
	if(!(ref=pci_object_get(object)))return -ENODEV;
	dev=pci_object_dev(object);
	if(!dev){r=ENODEV;goto out;}
	if(dev->driver||dev->header_type!=PCI_HEADER_TYPE_NORMAL||
	   (dev->class>>16)==0x06){
		r=EBUSY;goto out;
	}
	if(!(session=zalloc(sizeof(*session)))){r=ENOMEM;goto out;}
	session->object=object;
	session->bus=bus;
	INIT_WORK(&session->destroy_work,pci_session_destroy_work);
	do{
		instance=__atomic_add_fetch(&next_session,1,__ATOMIC_ACQ_REL);
	}while(!instance);
	session->instance=instance;
	if(snprintf(session->path,sizeof(session->path),"%s/session/%llx",
	   object->path,(unsigned long long)instance)>=(int)sizeof(session->path)){
		r=ENAMETOOLONG;goto fail;
	}
	spinlock_lock(&object->lock);
	if(object->removed||object->sessions){
		spinlock_unlock(&object->lock);
		r=EBUSY;goto fail;
	}
	object->sessions=session;
	spinlock_unlock(&object->lock);
	ipcbus_writer_init(&owner,NULL,0);
	ipcbus_write_int(&owner,bus);
	r=owner.error;
	if(!r)r=ipcbus_writer_finish(&owner,&data,&length);
	if(!r)r=ipcbus_kproperty_create_mode(session->path,"OwnerBus",
		IPCBUS_PROP_READONLY,0400,data,length,NULL,NULL,&session->owner_bus);
	ipcbus_writer_fini(&owner);
	if(!r)r=ipcbus_kmethod_create_mode(session->path,"WriteConfig",0,0600,
		pci_write_config_call,session,&session->write_config);
	if(!r)r=ipcbus_kmethod_create_mode(session->path,"Close",0,0600,
		pci_close_call,session,&session->close);
	if(r)goto fail;
	ipcbus_kproperty_set_owner_bus(session->owner_bus,bus);
	ipcbus_kmethod_set_owner_bus(session->write_config,bus);
	ipcbus_kmethod_set_owner_bus(session->close,bus);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"session");ipcbus_write_string(&w,session->path);
	ipcbus_write_map_end(&w);
	r=w.error;
	if(!r)r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=ipcbus_kcall_reply(call,data,length);
	if(!r)r=ipcbus_kcall_watch_bus(call,pci_session_gone,session,
		&session->watch);
	ipcbus_writer_fini(&w);
	if(r==EINVAL)r=0;
out:
	pci_object_put(ref);
	return r>0?-r:0;
fail:
	pci_session_free(session);
	goto out;
}

static int pci_reset_call(ipcbus_kcall*call,void*priv){
	(void)call;(void)priv;
	return -EOPNOTSUPP;
}

static void pci_object_members_destroy(struct pci_object*object){
	ipcbus_kmethod_destroy(object->reset);object->reset=NULL;
	ipcbus_kmethod_destroy(object->claim);object->claim=NULL;
	ipcbus_kmethod_destroy(object->read_config);object->read_config=NULL;
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kproperty_destroy(object->capabilities);
	object->capabilities=NULL;
	ipcbus_kproperty_destroy(object->margin);object->margin=NULL;
	ipcbus_kproperty_destroy(object->config_size);object->config_size=NULL;
	ipcbus_kproperty_destroy(object->link);object->link=NULL;
	ipcbus_kproperty_destroy(object->bars);object->bars=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
	ipcbus_kproperty_destroy(object->instance_prop);object->instance_prop=NULL;
	ipcbus_kproperty_destroy(object->device_prop);object->device_prop=NULL;
}

static int pci_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&pci_root_lock);
	if(!pci_root_ready){
		if(!(r=ipcbus_collection_init(&pci_root,PCI_BUS_PATH)))
			pci_root_ready=true;
	}
	mutex_unlock(&pci_root_lock);
	return r;
}

int pci_ipcbus_device_add(pci_dev*dev){
	struct pci_object*object=NULL;
	uint64_t instance;
	int r=0;
	if(!dev||dev->removed)return EINVAL;
	if((r=pci_root_prepare()))return r;
	if(!(object=zalloc(sizeof(*object))))return ENOMEM;
	do{
		instance=__atomic_add_fetch(&next_instance,1,__ATOMIC_ACQ_REL);
	}while(!instance);
	object->dev=dev;
	object->instance=instance;
	object->refs=1;
	object->generation=1;
	spinlock_init(&object->lock);
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("pci-ipcbus-refs");
	object->sessions_wait=wait_queue_initiator("pci-ipcbus-sessions");
	if(snprintf(object->path,sizeof(object->path),
	   PCI_BUS_PATH"/%04x/%02x/%02x.%x",dev->bus->domain->number,
	   dev->bus->number,PCI_SLOT(dev->devfn),PCI_FUNC(dev->devfn))>=
	   (int)sizeof(object->path)){r=ENAMETOOLONG;goto fail;}
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Device",
		IPCBUS_PROP_READONLY,0444,NULL,pci_device_read,object,
		&object->device_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Instance",
		IPCBUS_PROP_READONLY,0444,NULL,pci_instance_read,object,
		&object->instance_prop);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,0444,NULL,pci_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Bars",
		IPCBUS_PROP_READONLY,0444,NULL,pci_bars_read,object,
		&object->bars);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Link",
		IPCBUS_PROP_READONLY,0444,NULL,pci_link_read,object,
		&object->link);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"ConfigSize",
		IPCBUS_PROP_READONLY,0444,NULL,pci_config_size_read,object,
		&object->config_size);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"MarginCapabilities",
		IPCBUS_PROP_READONLY,0444,NULL,pci_margin_read,object,
		&object->margin);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Capabilities",
		IPCBUS_PROP_READONLY,0444,NULL,pci_capabilities_read,object,
		&object->capabilities);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",0444,
		&object->changed);
	if(!r)r=ipcbus_kmethod_create_mode(object->path,"ReadConfig",0,0600,
		pci_read_config_call,object,&object->read_config);
	if(!r)r=ipcbus_kmethod_create_mode(object->path,"Claim",0,0600,
		pci_claim_call,object,&object->claim);
	if(!r)r=ipcbus_kmethod_create_mode(object->path,"Reset",0,0600,
		pci_reset_call,object,&object->reset);
	if(r)goto fail;
	if((r=ipcbus_collection_add(&pci_root,object->path,
	   (uint32_t)MIN(instance,(uint64_t)UINT32_MAX))))goto fail;
	__atomic_store_n(&dev->ipcbus,object,__ATOMIC_RELEASE);
	return 0;
fail:
	if(object){
		if(object->path[0])ipcbus_collection_remove(&pci_root,object->path);
		pci_object_members_destroy(object);
		free(object);
	}
	if(r)log_warn("pci ipcbus: cannot publish %s: %s",dev->name,
		strerror(r));
	return r;
}

void pci_ipcbus_device_remove(pci_dev*dev){
	struct pci_object*object;
	struct pci_session*session;
	if(!dev)return;
	object=__atomic_exchange_n(&dev->ipcbus,NULL,__ATOMIC_ACQ_REL);
	if(!object)return;
	spinlock_lock(&object->lock);
	object->removed=true;
	object->dev=NULL;
	for(session=object->sessions;session;session=session->next){
		session->closed=true;
		pci_session_queue_destroy(session);
	}
	spinlock_unlock(&object->lock);
	ipcbus_collection_remove(&pci_root,object->path);
	pci_object_wait_refs(object);
	spinlock_lock(&object->lock);
	while(object->sessions)
		(void)wait_queue_wait_guarded_uninterruptible(
			&object->sessions_wait,&object->lock);
	spinlock_unlock(&object->lock);
	pci_object_members_destroy(object);
	pci_object_put(object);
}

void pci_ipcbus_device_changed(pci_dev*dev){
	struct pci_object*object;
	if(!dev)return;
	object=__atomic_load_n(&dev->ipcbus,__ATOMIC_ACQUIRE);
	if(object)pci_object_changed(object,"driver");
}

REGISTER_IPCBUS_NAMESPACE(pci,PCI_BUS_PATH,pci_root_prepare);
