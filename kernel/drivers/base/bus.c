/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/ns/capable.h>
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/of-tree.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/ipc/uevent.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<aux/permissions.h>
#include"bus-private.h"
#include"../../ipc/kobject-bus-private.h"

enum{
	PROP_NAME,PROP_DRIVER,PROP_STATUS,PROP_STATUS_NAME,PROP_FAIL,PROP_DEFER,
	PROP_PARENT,PROP_CHILDREN,PROP_OF,PROP_COMPATIBLE,PROP_TIME,PROP_ATTEMPTS,
	PROP_SUPPLIERS,PROP_CONSUMERS,PROP_RESOURCES,PROP_POWER,PROP_NUMA_NODE,
	PROP_INSTANCE,PROP_GENERATION,PROP_CAPABILITIES,PROP_LINKS,PROP_DEVNODES,
};

typedef struct device_bus_object{
	device*dev;
	kobject_bus*bus;
	mutex action_lock;
	unsigned stalled;
	unsigned pending;
	unsigned refs;
	bool removing;
	uint64_t instance,generation;
}device_bus_object;

typedef struct driver_bus_object{
	char id[64],name[256];
	ipcbus_value*compatible;
	kobject_bus*bus;
	unsigned pending;
	uint64_t instance,generation;
	struct driver_bus_object*next;
}driver_bus_object;

static driver_bus_object*drivers;
static mutex bus_lock=mutex_initiator("device-bus");
static workqueue*publish_wq;
static bool ready;
static bool prepared;
static bool attempted;
static int metadata_error;
static completion publish_ready=completion_initiator("device-bus-published");
static bool drivers_ready;
static bool links_dirty;
static kobject_bus*device_root,*driver_root,*event_root;
static spinlock publish_state_lock=spinlock_initiator;
static char publish_path[IPCBUS_PATH_MAX]="/kernel/device",publish_name[IPCBUS_NAME_MAX];
static const char*publish_stage="idle";
static size_t published,publish_total;
typedef struct publish_issue{
	char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
	const char*stage;
	size_t completed,total;
}publish_issue;
static publish_issue metadata_issue;
static unsigned retry_delay=100,test_failure;
static bool test_pause,test_seen,test_publisher_paused;
static char test_failure_id[64],test_reader_id[64],test_reader_name[IPCBUS_NAME_MAX]="Name";
static completion*test_reader_entered,*test_reader_release,*test_reader_expired;
static completion*test_remove_entered,*test_remove_done,*test_remove_release;
static char test_update_id[64];
static completion*test_update_entered,*test_update_release,*test_update_done;
static spinlock test_reader_lock=spinlock_initiator;
static spinlock test_update_lock=spinlock_initiator;
static uint64_t bus_generation;
static uint64_t driver_generation;
static uint64_t published_bus_generation,published_driver_generation;
static uint64_t device_instances,driver_instances;
static void publish_devices(work_struct*work);
static DECLARE_DELAYED_WORK(publish_work,publish_devices);

static void publish_schedule(void){mod_delayed_work(publish_wq,&publish_work,0);}

static bool publish_fault(unsigned stage,const char*id){
	if(test_failure!=stage||(id&&strcmp(test_failure_id,id)))return false;
	test_failure=0;
	__atomic_store_n(&test_seen,true,__ATOMIC_RELEASE);
	return true;
}

static void publish_progress(const char*path,const char*name,const char*stage,size_t done,size_t total){
	spinlock_lock(&publish_state_lock);
	strlcpy(publish_path,path,sizeof(publish_path));
	strlcpy(publish_name,name,sizeof(publish_name));
	publish_stage=stage;published=done;publish_total=total;
	spinlock_unlock(&publish_state_lock);
}

static void publish_status(ipcbus_writer*w){
	char path[IPCBUS_PATH_MAX],name[IPCBUS_NAME_MAX];
	spinlock_lock(&publish_state_lock);
	strlcpy(path,publish_path,sizeof(path));
	strlcpy(name,publish_name,sizeof(name));
	const char*stage=publish_stage;
	size_t done=published,total=publish_total;
	if(__atomic_load_n(&metadata_error,__ATOMIC_ACQUIRE)){
		strlcpy(path,metadata_issue.path,sizeof(path));
		strlcpy(name,metadata_issue.name,sizeof(name));
		stage=metadata_issue.stage;done=metadata_issue.completed;total=metadata_issue.total;
	}
	spinlock_unlock(&publish_state_lock);
	ipcbus_write_key(w,"path");ipcbus_write_string(w,path);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,name);
	ipcbus_write_key(w,"stage");ipcbus_write_string(w,stage);
	ipcbus_write_key(w,"completed");ipcbus_write_int(w,done);
	ipcbus_write_key(w,"total");ipcbus_write_int(w,total);
}

const char*device_bus_status(device*dev){
	static const char*const names[]={"none","stopped","probing","started","removing","failed","deferred"};
	device_status status=__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE);
	if(dev->absent)return "absent";
	return status<ARRAY_SIZE(names)?names[status]:"unknown";
}

static void device_bus_emit(device*dev,const char*action,bool notify){
	bool registered=__atomic_load_n(&dev->bus_registered,__ATOMIC_ACQUIRE);
	if(!registered&&strcmp(action,"remove")&&strcmp(action,"unbind"))return;
	if(kernel_uevent_listening()){
		char path[256],compat[256];
		const char*env[1];
		size_t nenv=0;
		int len;
		const char*s=of_property_string(&dev->of,"compatible",0,&len);
		if(s){snprintf(compat,sizeof(compat),"MODALIAS=of:%s",s);env[nenv++]=compat;}
		if(!kobject_bus_path(path,sizeof(path),"/kernel/device",dev->id))
			(void)kernel_uevent(action,path,"device",dev->id,dev->bus_unbound?"":dev->driver->id,
				__atomic_load_n(&dev->bus_instance,__ATOMIC_ACQUIRE),env,nenv);
	}
	if(!notify)return;
	device_bus_registry_changed();
	__atomic_store_n(&links_dirty,true,__ATOMIC_RELEASE);
	if(registered)__atomic_store_n(&dev->bus_dirty,true,__ATOMIC_RELEASE);
	if(__atomic_load_n(&ready,__ATOMIC_ACQUIRE))publish_schedule();
}

void device_bus_registry_changed(void){__atomic_add_fetch(&bus_generation,1,__ATOMIC_ACQ_REL);}

void device_bus_event(device*dev,const char*action){
	device_bus_emit(dev,action,true);
}

static void write_of_path(ipcbus_writer*w,of_node*node){
	char path[512];
	if(of_node_full_name(node,path,sizeof(path)))path[0]=0;
	ipcbus_write_string(w,path);
}

static device*find_supplier(device**devices,size_t count,of_node*node){
	of_node current=*node;
	do{
		device*supplier=NULL;
		for(size_t i=0;i<count;i++)
			if(of_node_equal(&devices[i]->of,&current))supplier=devices[i];
		if(supplier)return supplier;
	}while(!of_get_parent(&current,&current));
	return NULL;
}

typedef struct link_writer{
	ipcbus_writer*w;
	bool deferred,written;
}link_writer;

static void write_supplier(device*consumer,device*supplier,of_node*node,const char*property,void*data){
	link_writer*state=data;
	ipcbus_writer*w=state->w;
	(void)consumer;
	if(state->deferred){
		if(state->written||(supplier&&supplier->status==DEVICE_STARTED))return;
		state->written=true;
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Id");ipcbus_write_string(w,supplier?supplier->id:"");
	ipcbus_write_key(w,"OfPath");write_of_path(w,node);
	ipcbus_write_key(w,"Property");ipcbus_write_string(w,property);
	ipcbus_write_key(w,"Status");ipcbus_write_string(w,supplier?device_bus_status(supplier):"unregistered");
	ipcbus_write_map_end(w);
}

static bool device_path(char*path,size_t size,const device*dev){
	return !kobject_bus_path(path,size,"/kernel/device",dev->id);
}

static bool driver_path(char*path,size_t size,const char*id){
	return !kobject_bus_path(path,size,"/kernel/driver",id);
}

static void write_string_array(ipcbus_writer*w,const char*const*items,size_t count){
	ipcbus_write_array_begin(w);
	for(size_t i=0;i<count;i++)ipcbus_write_string(w,items[i]);
	ipcbus_write_array_end(w);
}

static void write_device_capabilities(ipcbus_writer*w){
	static const char*const names[]={
		"Name","OfPath","Compatible","Driver","Status","StatusName","Parent",
		"Children","Suppliers","Consumers","FailReason","DeferReason",
		"ProbeTimeMs","ProbeAttempts","Resources","PowerState","Instance",
		"Generation","Capabilities","Links","Devnodes",
	};
	static const char*const methods[]={"Bind","Unbind","Reprobe","Operate"};
	static const char*const channels[]={"Changed"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");write_string_array(w,names,ARRAY_SIZE(names));
	ipcbus_write_key(w,"writable");write_string_array(w,NULL,0);
	ipcbus_write_key(w,"methods");write_string_array(w,methods,ARRAY_SIZE(methods));
	ipcbus_write_key(w,"channels");write_string_array(w,channels,ARRAY_SIZE(channels));
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

static void write_driver_capabilities(ipcbus_writer*w){
	static const char*const names[]={
		"Name","Compatible","Devices","DevicePaths","Generation","Instance",
		"Capabilities",
	};
	static const char*const channels[]={"Changed"};
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"schema_version");ipcbus_write_int(w,1);
	ipcbus_write_key(w,"properties");write_string_array(w,names,ARRAY_SIZE(names));
	ipcbus_write_key(w,"writable");write_string_array(w,NULL,0);
	ipcbus_write_key(w,"methods");write_string_array(w,NULL,0);
	ipcbus_write_key(w,"channels");write_string_array(w,channels,ARRAY_SIZE(channels));
	ipcbus_write_key(w,"max_transfer_bytes");ipcbus_write_int(w,0);
	ipcbus_write_map_end(w);
}

static void write_device_links(ipcbus_writer*w,device*dev){
	char path[IPCBUS_PATH_MAX];
	size_t count;
	device**devices=device_bus_snapshot(&count);
	if(!devices&&errno){
		ipcbus_write_map_begin(w);
		ipcbus_write_map_end(w);
		return;
	}
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"parent");
	if(dev->parent&&device_path(path,sizeof(path),dev->parent))ipcbus_write_string(w,path);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"children");ipcbus_write_array_begin(w);
	for(size_t i=0;i<count;i++)if(devices[i]->parent==dev&&device_path(path,sizeof(path),devices[i])){
		ipcbus_write_string(w,path);
	}
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"suppliers");ipcbus_write_array_begin(w);
	for(size_t i=0;i<count;i++)if(device_bus_has_supplier(dev,devices[i])&&device_path(path,sizeof(path),devices[i]))
		ipcbus_write_string(w,path);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"consumers");ipcbus_write_array_begin(w);
	for(size_t i=0;i<count;i++)if(device_bus_has_supplier(devices[i],dev)&&device_path(path,sizeof(path),devices[i]))
		ipcbus_write_string(w,path);
	ipcbus_write_array_end(w);
	ipcbus_write_key(w,"driver");
	if(dev->driver&&!dev->bus_unbound&&driver_path(path,sizeof(path),dev->driver->id))
		ipcbus_write_string(w,path);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"subsystems");ipcbus_write_array_begin(w);ipcbus_write_array_end(w);
	ipcbus_write_map_end(w);
	device_bus_snapshot_put(devices,count);
}

static void write_devnodes(ipcbus_writer*w){
	ipcbus_write_array_begin(w);
	ipcbus_write_array_end(w);
}

static int read_device(ipcbus_writer*w,void*data,unsigned id);
#define DEVICE_PROPERTY(_name,_type,_id,_mode) {.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.get=read_device,.lazy=true,.mode=(_mode)}
#define PROP(_name,_type,_id) DEVICE_PROPERTY(_name,_type,_id,0444)
#define MEDIATED(_name,_type,_id) DEVICE_PROPERTY(_name,_type,_id,IPCBUS_SYSTEM_ONLY|0444)
static const kobject_bus_property properties[]={
	MEDIATED("Name",STRING,PROP_NAME),MEDIATED("Driver",STRING,PROP_DRIVER),
	MEDIATED("Status",INTEGER,PROP_STATUS),MEDIATED("StatusName",STRING,PROP_STATUS_NAME),
	MEDIATED("FailReason",MAP,PROP_FAIL),MEDIATED("DeferReason",MAP,PROP_DEFER),
	MEDIATED("Parent",STRING,PROP_PARENT),MEDIATED("Children",ARRAY,PROP_CHILDREN),
	MEDIATED("OfPath",STRING,PROP_OF),MEDIATED("Compatible",ARRAY,PROP_COMPATIBLE),
	MEDIATED("ProbeTimeMs",INTEGER,PROP_TIME),MEDIATED("ProbeAttempts",INTEGER,PROP_ATTEMPTS),
	MEDIATED("Suppliers",ARRAY,PROP_SUPPLIERS),
	MEDIATED("Consumers",ARRAY,PROP_CONSUMERS),
	MEDIATED("Resources",MAP,PROP_RESOURCES),MEDIATED("PowerState",STRING,PROP_POWER),
	MEDIATED("NumaNode",INTEGER,PROP_NUMA_NODE),
	MEDIATED("Instance",INTEGER,PROP_INSTANCE),MEDIATED("Generation",INTEGER,PROP_GENERATION),
	MEDIATED("Capabilities",MAP,PROP_CAPABILITIES),MEDIATED("Links",MAP,PROP_LINKS),
	MEDIATED("Devnodes",ARRAY,PROP_DEVNODES),
};

static int read_device(ipcbus_writer*w,void*data,unsigned id){
	device_bus_object*object=data;
	device*dev=object->dev;
	int r=0;
	if(id<ARRAY_SIZE(properties)){
		completion*entered=NULL,*release=NULL;
		spinlock_lock(&test_reader_lock);
		if(test_reader_entered&&!strcmp(test_reader_id,dev->id)&&!strcmp(test_reader_name,properties[id].name)){
			entered=test_reader_entered;release=test_reader_release;
		}
		spinlock_unlock(&test_reader_lock);
		if(entered){complete(entered);wait_for_completion(release);}
	}
	if(!device_bus_get(dev))return ENODEV;
	spinlock_lock(&dev->lock);
	if (!dev->bus_object || dev->bus_object != object) {
		spinlock_unlock(&dev->lock);
		device_bus_put(dev);
		return ENODEV;
	}
	int probe_errno=dev->probe_errno;
	const char*probe_step=dev->probe_step,*defer_reason=dev->defer_reason;
	of_node defer_node=dev->defer_node;
	uint64_t probe_time=dev->probe_time_ms;
	unsigned attempts=dev->probe_attempts;
	spinlock_unlock(&dev->lock);
	switch(id){
		case PROP_NAME:ipcbus_write_string(w,dev->id);break;
		case PROP_DRIVER:ipcbus_write_string(w,dev->bus_unbound?"":dev->driver->id);break;
		case PROP_STATUS:ipcbus_write_int(w,__atomic_load_n(&dev->status,__ATOMIC_ACQUIRE));break;
		case PROP_STATUS_NAME:ipcbus_write_string(w,device_bus_status(dev));break;
		case PROP_FAIL:
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"Errno");ipcbus_write_int(w,probe_errno);
			ipcbus_write_key(w,"Step");ipcbus_write_string(w,probe_errno?(probe_step?:""):"");
			ipcbus_write_key(w,"Message");ipcbus_write_string(w,probe_errno?strerror(probe_errno):"");
			ipcbus_write_map_end(w);
			break;
		case PROP_DEFER:{
			bool diagnostic=probe_errno&&(defer_reason||probe_errno==EPROBE_DEFER);
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"Step");ipcbus_write_string(w,diagnostic?(probe_step?:""):"");
			ipcbus_write_key(w,"Supplier");
			link_writer state={.w=w,.deferred=true};
			if(probe_errno==EPROBE_DEFER){
				size_t count;
				device**devices=device_bus_snapshot(&count);
				if(!devices&&errno){r=errno;break;}
				device*parent=NULL;
				for(size_t i=0;i<count;i++)if(devices[i]==dev->parent)parent=devices[i];
				if(parent&&defer_reason&&!strcmp(defer_reason,"parent")){
					of_node node=parent->of;
					state.deferred=false;
					write_supplier(dev,parent,&node,"parent",&state);
					state.written=true;
				}else if(defer_reason&&of_node_is_valid(&defer_node)){
					device*supplier=NULL;
					supplier=find_supplier(devices,count,&defer_node);
					state.deferred=false;
					write_supplier(dev,supplier,&defer_node,defer_reason,&state);
					state.written=true;
				}
				device_bus_snapshot_put(devices,count);
			}
			if(!state.written)ipcbus_write_null(w);
			ipcbus_write_key(w,"Detail");
			ipcbus_write_string(w,diagnostic&&!state.written?
				(defer_reason?:"supplier not reported by driver"):"");
			ipcbus_write_map_end(w);
			break;
		}
		case PROP_PARENT:
		case PROP_CHILDREN:
		case PROP_SUPPLIERS:
		case PROP_CONSUMERS:{
			size_t count;
			device**devices=device_bus_snapshot(&count);
			if(!devices&&errno){r=errno;break;}
			if(id==PROP_PARENT){
				const char*parent="";
				for(size_t i=0;i<count;i++)if(devices[i]==dev->parent)parent=devices[i]->id;
				ipcbus_write_string(w,parent);
			}else{
				ipcbus_write_array_begin(w);
				link_writer state={.w=w};
				if(id==PROP_SUPPLIERS)device_bus_suppliers(dev,devices,count,write_supplier,&state);
				else for(size_t i=0;i<count;i++){
					if(id==PROP_CHILDREN){if(devices[i]->parent==dev)ipcbus_write_string(w,devices[i]->id);}
					else if(device_bus_has_supplier(devices[i],dev))ipcbus_write_string(w,devices[i]->id);
				}
				ipcbus_write_array_end(w);
			}
			device_bus_snapshot_put(devices,count);
			break;
		}
		case PROP_OF:write_of_path(w,&dev->of);break;
		case PROP_COMPATIBLE:{
			ipcbus_write_array_begin(w);
			for(int i=0;;i++){
				int len;
				const char*s=of_property_string(&dev->of,"compatible",i,&len);
				if(!s)break;
				ipcbus_write_stringn(w,s,len);
			}
			ipcbus_write_array_end(w);
			break;
		}
		case PROP_TIME:ipcbus_write_int(w,probe_time);break;
		case PROP_ATTEMPTS:ipcbus_write_int(w,attempts);break;
		case PROP_RESOURCES:r=device_bus_resources(w,dev);break;
		case PROP_POWER:ipcbus_write_string(w,dev->domains_deferred?"firmware":dev->status==DEVICE_STARTED?"active":dev->status==DEVICE_STOPPED?"stopped":"unknown");break;
		case PROP_NUMA_NODE:ipcbus_write_int(w,dev->numa_nid);break;
		case PROP_INSTANCE:ipcbus_write_int(w,object->instance);break;
		case PROP_GENERATION:ipcbus_write_int(w,__atomic_load_n(&object->generation,__ATOMIC_ACQUIRE));break;
		case PROP_CAPABILITIES:write_device_capabilities(w);break;
		case PROP_LINKS:write_device_links(w,dev);break;
		case PROP_DEVNODES:write_devnodes(w);break;
		default:r=EINVAL;
	}
	device_bus_put(dev);
	return r?:w->error;
}

static int operate_common(ipcbus_kcall*call,device_bus_object*object,unsigned action,uint64_t instance){
	device*dev=object->dev;
	int r=0;
	if(!ipcbus_kcall_capable(call,NS_CAP_SYS_ADMIN))return -EACCES;
	if((r=mutex_trylock(&object->action_lock)))return -r;
	if(instance&&object->instance!=instance){r=ESTALE;goto done;}
	if(!device_bus_get(dev)){r=ENODEV;goto done;}
	if(action!=1){
		if(dev->status==DEVICE_STARTED&&dev->driver->probe&&!dev->driver->remove)r=EOPNOTSUPP;
		else r=driver_call_remove(dev);
		if(!r){dev->bus_unbound=true;device_bus_event(dev,"change");}
	}
	if(!r&&action){
		if(dev->bus_unmatched)r=ENODEV;
		else if(!dev->bus_unbound&&dev->status==DEVICE_STARTED)r=EALREADY;
		else{
			dev->bus_unbound=false;
			r=driver_call_probe(dev);
		}
	}
	device_bus_put(dev);
done:
	mutex_unlock(&object->action_lock);
	return r?-r:0;
}

static int operate(ipcbus_kcall*call,device_bus_object*object,unsigned action){
	ipcbus_view req=ipcbus_kcall_request(call);
	if(ipcbus_view_type(req)!=IPCBUS_TYPE_INVALID&&ipcbus_view_type(req)!=IPCBUS_TYPE_NULL)return -EINVAL;
	return operate_common(call,object,action,0);
}

static int unbind(ipcbus_kcall*call,void*data){return operate(call,data,0);}
static int bind(ipcbus_kcall*call,void*data){return operate(call,data,1);}
static int reprobe(ipcbus_kcall*call,void*data){return operate(call,data,2);}
static int operate_instance(ipcbus_kcall*call,void*data){
	device_bus_object*object=data;
	ipcbus_view req=ipcbus_kcall_request(call);
	if(ipcbus_view_type(req)!=IPCBUS_TYPE_MAP)return -EINVAL;
	int64_t instance;
	const char*action=ipcbus_view_string(ipcbus_view_get(req,"action"),NULL);
	if(!ipcbus_view_int(ipcbus_view_get(req,"instance"),&instance)||instance<1||!action)return -EINVAL;
	for(size_t i=0;i<ipcbus_view_count(req);i++){
		const char*key=ipcbus_view_key_at(req,i,NULL);
		if(strcmp(key,"instance")&&strcmp(key,"action"))return -EINVAL;
	}
	if(!strcmp(action,"unbind"))return operate_common(call,object,0,(uint64_t)instance);
	if(!strcmp(action,"bind"))return operate_common(call,object,1,(uint64_t)instance);
	if(!strcmp(action,"reprobe"))return operate_common(call,object,2,(uint64_t)instance);
	return -EINVAL;
}
static const kobject_bus_method methods[]={
	{.name="Unbind",.call=unbind,.mode=0610,.group=AUX_BUS_CONTROL_GID},
	{.name="Bind",.call=bind,.mode=0610,.group=AUX_BUS_CONTROL_GID},
	{.name="Reprobe",.call=reprobe,.mode=0610,.group=AUX_BUS_CONTROL_GID},
	{.name="Operate",.call=operate_instance,.mode=0610,.group=AUX_BUS_CONTROL_GID},
};
static const kobject_bus_desc device_desc={
	.properties=properties,.nproperties=ARRAY_SIZE(properties),
	.methods=methods,.nmethods=ARRAY_SIZE(methods),
};

static bool matches(device*dev,const char*filter){
	if(!strcmp(filter,"all"))return true;
	if(!strcmp(filter,"unbound"))return dev->bus_unbound;
	return !strcmp(filter,device_bus_status(dev));
}

static void summary(ipcbus_writer*w,device*dev){
	char path[256];
	device_bus_object*object=dev->bus_object;
	(void)kobject_bus_path(path,sizeof(path),"/kernel/device",dev->id);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Id");ipcbus_write_string(w,dev->id);
	ipcbus_write_key(w,"Path");ipcbus_write_string(w,path);
	ipcbus_write_key(w,"instance");ipcbus_write_int(w,object?object->instance:0);
	ipcbus_write_key(w,"Parent");ipcbus_write_string(w,dev->parent?dev->parent->id:"");
	ipcbus_write_key(w,"Driver");ipcbus_write_string(w,dev->bus_unbound?"":dev->driver->id);
	ipcbus_write_key(w,"Status");ipcbus_write_string(w,device_bus_status(dev));
	ipcbus_write_key(w,"NumaNode");ipcbus_write_int(w,dev->numa_nid);
	ipcbus_write_map_end(w);
}

static void sort_swap(uint8_t*a,uint8_t*b,size_t size){
	for(size_t i=0;i<size;i++){uint8_t byte=a[i];a[i]=b[i];b[i]=byte;}
}

static void sort_sift(uint8_t*base,size_t root,size_t count,size_t size,
	int(*compare)(const void*,const void*)){
	while(root<count/2U){
		size_t child=root*2U+1U;
		if(child+1U<count&&compare(base+child*size,base+(child+1U)*size)<0)child++;
		if(compare(base+root*size,base+child*size)>=0)break;
		sort_swap(base+root*size,base+child*size,size);
		root=child;
	}
}

static void sort(void*base,size_t count,size_t size,int(*compare)(const void*,const void*)){
	for(size_t i=count/2U;i;i--)sort_sift(base,i-1U,count,size,compare);
	for(size_t i=count;i>1U;i--){
		sort_swap(base,(uint8_t*)base+(i-1U)*size,size);
		sort_sift(base,0,i-1U,size,compare);
	}
}

static int device_path_order(const void*a,const void*b){
	const device*left=*(device*const*)a,*right=*(device*const*)b;
	char lpath[IPCBUS_PATH_MAX],rpath[IPCBUS_PATH_MAX];
	(void)kobject_bus_path(lpath,sizeof(lpath),"/kernel/device",left->id);
	(void)kobject_bus_path(rpath,sizeof(rpath),"/kernel/device",right->id);
	return strcmp(lpath,rpath);
}

typedef struct list_cursor{
	const char*filter,*after;
	uint64_t generation;
	bool set;
	size_t limit;
}list_cursor;

typedef struct list_row{
	device*dev;
	size_t len;
}list_row;

static int list_request(ipcbus_kcall*call,bool paged,list_cursor*cursor){
	ipcbus_view req=ipcbus_kcall_request(call);
	const char*request_filter="all";
	*cursor=(list_cursor){.filter="all",.limit=IPCBUS_LIST_PAGE_MAX};
	if(ipcbus_view_type(req)==IPCBUS_TYPE_STRING)cursor->filter=request_filter=ipcbus_view_string(req,NULL);
	else if(ipcbus_view_type(req)==IPCBUS_TYPE_MAP){
		ipcbus_view value=ipcbus_view_get(req,"filter");
		if(!value.at||!(request_filter=ipcbus_view_string(value,NULL)))return -EINVAL;
		cursor->filter=request_filter;
		value=ipcbus_view_get(req,"limit");
		if(value.at&&!ipcbus_view_is_null(value)){
			int64_t limit;
			if(!ipcbus_view_int(value,&limit)||limit<1||limit>IPCBUS_LIST_PAGE_MAX)return -EINVAL;
			cursor->limit=(size_t)limit;
		}
		value=ipcbus_view_get(req,"cursor");
		if(value.at&&!ipcbus_view_is_null(value)){
			int64_t generation;
			if(!paged||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return -EINVAL;
			cursor->filter=ipcbus_view_string(ipcbus_view_get(value,"filter"),NULL);
			cursor->after=ipcbus_view_string(ipcbus_view_get(value,"id"),NULL);
			if(!cursor->filter||strcmp(cursor->filter,request_filter)||
			   !cursor->after||!*cursor->after||!ipcbus_view_int(ipcbus_view_get(value,"generation"),&generation)||
			   generation<0)return -EINVAL;
			cursor->generation=(uint64_t)generation;
			cursor->set=true;
		}
	}else if(ipcbus_view_type(req)!=IPCBUS_TYPE_INVALID&&ipcbus_view_type(req)!=IPCBUS_TYPE_NULL)return -EINVAL;
	static const char*const filters[]={"all","started","failed","deferred","stopped","unbound"};
	bool valid=false;
	for(unsigned i=0;i<ARRAY_SIZE(filters);i++)if(!strcmp(cursor->filter,filters[i]))valid=true;
	if(!valid)return -EINVAL;
	return 0;
}

static int list_snapshot(device***devices,size_t*count,uint64_t*generation){
	for(unsigned attempt=0;attempt<4;attempt++){
		uint64_t before=__atomic_load_n(&bus_generation,__ATOMIC_ACQUIRE);
		device**snapshot=device_bus_snapshot(count);
		if(!snapshot&&errno)return errno;
		if(before==__atomic_load_n(&bus_generation,__ATOMIC_ACQUIRE)){
			*devices=snapshot;
			*generation=before;
			return 0;
		}
		device_bus_snapshot_put(snapshot,*count);
	}
	return EAGAIN;
}

static int list_devices(ipcbus_kcall*call,void*data){
	(void)data;
	list_cursor cursor;
	int r=list_request(call,false,&cursor);
	if(r)return r;
	size_t count;
	uint64_t generation;
	device**devices;
	if((r=list_snapshot(&devices,&count,&generation)))return -r;
	(void)generation;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(size_t i=0;i<count;i++)if(matches(devices[i],cursor.filter))summary(&w,devices[i]);
	ipcbus_write_array_end(&w);
	device_bus_snapshot_put(devices,count);
	r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static size_t list_round8(size_t n){return (n+7)&~(size_t)7;}
static size_t list_key_size(const char*key){return list_round8(4+strlen(key)+1);}
static size_t list_string_size(const char*str){return 8+list_round8(strlen(str)+1);}
static size_t list_int_size(uint64_t value){return value<=INT32_MAX?8:16;}

/* Everything the page needs after its rows, including both closing maps. */
static size_t list_tail_size(const char*filter,uint64_t generation,const char*last,bool more,size_t rows){
	size_t n=list_round8(rows*4U)+list_key_size("generation")+list_int_size(generation);
	n+=list_key_size("next");
	if(more){
		n+=16+list_key_size("filter")+list_string_size(filter);
		n+=list_key_size("id")+list_string_size(last)+list_round8(3*8);
	}else n+=8;
	return n+list_round8(2*8);
}

static int list_summary_size(device*dev,ipcbus_writer*row,const void**value,size_t*size){
	ipcbus_writer_reset(row);
	summary(row,dev);
	return ipcbus_writer_finish(row,value,size);
}

static int list_devices_page(ipcbus_kcall*call,void*data){
	(void)data;
	list_cursor cursor;
	int r=list_request(call,true,&cursor);
	if(r)return r;
	size_t count;
	uint64_t generation;
	device**devices;
	if((r=list_snapshot(&devices,&count,&generation)))return -r;
	if(cursor.set&&cursor.generation!=generation){
		device_bus_snapshot_put(devices,count);
		return -ESTALE;
	}
	if(count>1)sort(devices,count,sizeof(*devices),device_path_order);
	size_t start=0;
	if(cursor.set){
		for(;start<count;start++)if(!strcmp(devices[start]->id,cursor.after))break;
		if(start==count||!matches(devices[start],cursor.filter)){
			device_bus_snapshot_put(devices,count);
			return -ESTALE;
		}
		start++;
	}
	ipcbus_writer out,row;
	ipcbus_writer_init(&out,NULL,0);
	ipcbus_writer_init(&row,NULL,0);
	ipcbus_write_map_begin(&out);
	ipcbus_write_key(&out,"entries");ipcbus_write_array_begin(&out);
	size_t base=out.len;
	list_row rows[IPCBUS_LIST_PAGE_MAX];
	size_t found=0;
	bool more=false;
	size_t i=start;
	for(;i<count;i++){
		if(!matches(devices[i],cursor.filter))continue;
		if(found==cursor.limit||found==ARRAY_SIZE(rows)){more=true;break;}
		const void*value;
		if((r=list_summary_size(devices[i],&row,&value,&rows[found].len)))goto done;
		rows[found++].dev=devices[i];
	}
	size_t page=0,used=0;
	for(;page<found;page++){
		bool has_more=more||page+1<found;
		if(base+used+rows[page].len+
		   list_tail_size(cursor.filter,generation,rows[page].dev->id,has_more,page+1)>IPCBUS_LIST_PAGE_BYTES)break;
		used+=rows[page].len;
	}
	if(!page&&found){r=EMSGSIZE;goto done;}
	for(size_t n=0;n<page;n++){
		const void*value;
		size_t len;
		if((r=list_summary_size(rows[n].dev,&row,&value,&len)))goto done;
		if(len!=rows[n].len){r=ESTALE;goto done;}
		if((r=ipcbus_write_view(&out,ipcbus_view_root(value,len,NULL))))goto done;
	}
	ipcbus_write_array_end(&out);
	ipcbus_write_key(&out,"generation");ipcbus_write_int(&out,generation);
	ipcbus_write_key(&out,"next");
	bool has_more=more||page<found;
	if(page&&has_more){
		ipcbus_write_map_begin(&out);
		ipcbus_write_key(&out,"filter");ipcbus_write_string(&out,cursor.filter);
		ipcbus_write_key(&out,"generation");ipcbus_write_int(&out,generation);
		ipcbus_write_key(&out,"id");ipcbus_write_string(&out,rows[page-1].dev->id);
		ipcbus_write_map_end(&out);
	}else ipcbus_write_null(&out);
	ipcbus_write_map_end(&out);
	if(!r&&out.len>IPCBUS_LIST_PAGE_BYTES)r=EMSGSIZE;
	if(!r)r=kobject_bus_reply(call,&out);
done:
	device_bus_snapshot_put(devices,count);
	ipcbus_writer_fini(&row);
	ipcbus_writer_fini(&out);
	return r?-r:(int)page;
}

static int trigger(ipcbus_kcall*call,void*data){
	(void)data;
	if(!ipcbus_kcall_capable(call,NS_CAP_SYS_ADMIN))return -EACCES;
	ipcbus_type type=ipcbus_view_type(ipcbus_kcall_request(call));
	if(type!=IPCBUS_TYPE_INVALID&&type!=IPCBUS_TYPE_NULL)return -EINVAL;
	size_t count;
	device**devices=device_bus_snapshot(&count);
	if(!devices&&errno)return -errno;
	for(size_t i=0;i<count;i++){
		device_bus_emit(devices[i],"add",false);
		if(i%32==31)kernel_uevent_flush();
	}
	device_bus_snapshot_put(devices,count);
	kernel_uevent_flush();
	count+=devfs_uevent_trigger();
	if(ready)publish_schedule();
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,count);
	int r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

static int read_driver(ipcbus_writer*w,void*data,unsigned id){
	driver_bus_object*object=data;
	switch(id){
		case 0:return ipcbus_write_string(w,object->name);
		case 2:return ipcbus_value_write(object->compatible,w);
		case 3:ipcbus_write_int(w,__atomic_load_n(&object->generation,__ATOMIC_ACQUIRE));return w->error;
		case 4:ipcbus_write_int(w,object->instance);return w->error;
		case 5:write_driver_capabilities(w);return w->error;
		case 6:{
			char path[IPCBUS_PATH_MAX];
			size_t count;
			device**devices=device_bus_snapshot(&count);
			if(!devices&&errno)return errno;
			ipcbus_write_array_begin(w);
			for(size_t i=0;i<count;i++)if(!strcmp(devices[i]->driver->id,object->id)&&
				!devices[i]->bus_unbound&&device_path(path,sizeof(path),devices[i]))
				ipcbus_write_string(w,path);
			ipcbus_write_array_end(w);
			device_bus_snapshot_put(devices,count);
			return w->error;
		}
	}
	ipcbus_write_array_begin(w);
	{
		size_t count;
		device**devices=device_bus_snapshot(&count);
		if(!devices&&errno)return errno;
		for(size_t i=0;i<count;i++)if(!strcmp(devices[i]->driver->id,object->id)&&!devices[i]->bus_unbound&&devices[i]->status==DEVICE_STARTED)ipcbus_write_string(w,devices[i]->id);
		device_bus_snapshot_put(devices,count);
	}
	ipcbus_write_array_end(w);
	return w->error;
}

static const kobject_bus_property driver_properties[]={
	{.name="Name",.type=IPCBUS_TYPE_STRING,.id=0,.get=read_driver,.lazy=true},
	{.name="Devices",.type=IPCBUS_TYPE_ARRAY,.id=1,.get=read_driver,.lazy=true},
	{.name="Compatible",.type=IPCBUS_TYPE_ARRAY,.id=2,.get=read_driver,.lazy=true},
	{.name="Generation",.type=IPCBUS_TYPE_INTEGER,.id=3,.get=read_driver,.lazy=true},
	{.name="Instance",.type=IPCBUS_TYPE_INTEGER,.id=4,.get=read_driver,.lazy=true},
	{.name="Capabilities",.type=IPCBUS_TYPE_MAP,.id=5,.get=read_driver,.lazy=true},
	{.name="DevicePaths",.type=IPCBUS_TYPE_ARRAY,.id=6,.get=read_driver,.lazy=true},
};
static const kobject_bus_desc driver_desc={.properties=driver_properties,.nproperties=ARRAY_SIZE(driver_properties)};

static int publish_driver(const driver*drv){
	driver_bus_object *entry;

	if (!drv || !drv->id[0])
		return EINVAL;
	for (entry = drivers; entry; entry = entry->next)
		if (entry->id[0] && !strcmp(entry->id, drv->id))
			return 0;
	char path[256];
	publish_progress("/kernel/driver",drv->id,"driver-metadata",0,0);
	int r=kobject_bus_path(path,sizeof(path),"/kernel/driver",drv->id);
	if(r)return r;
	publish_progress(path,"","driver-metadata",0,0);
	if(publish_fault(DEVICE_BUS_FAIL_DRIVER,drv->id))return ENOMEM;
	driver_bus_object*object=zalloc(sizeof(*object));
	if(!object)return ENOMEM;
	strlcpy(object->id,drv->id,sizeof(object->id));
	strlcpy(object->name,drv->name,sizeof(object->name));
	object->compatible=ipcbus_value_array();
	if(!object->compatible){free(object);return ENOMEM;}
	if(drv->of)for(of_match*m=drv->of;m->compatible;m++)
		if(ipcbus_value_append(object->compatible,ipcbus_value_string(m->compatible))){
			ipcbus_value_free(object->compatible);free(object);return ENOMEM;
		}
	object->instance=__atomic_add_fetch(&driver_instances,1,__ATOMIC_RELAXED);
	object->generation=1;
	r=kobject_bus_register(path,&driver_desc,object,&object->bus);
	if(r){ipcbus_value_free(object->compatible);free(object);return r;}
	object->pending=(1U<<ARRAY_SIZE(driver_properties))-1;
	object->next=drivers;drivers=object;
	__atomic_add_fetch(&driver_generation,1,__ATOMIC_ACQ_REL);
	return 0;
}

static void publish_failure(int*error,publish_issue*issue,int r){
	if(!r||*error)return;
	*error=r;
	spinlock_lock(&publish_state_lock);
	strlcpy(issue->path,publish_path,sizeof(issue->path));
	strlcpy(issue->name,publish_name,sizeof(issue->name));
	issue->stage=publish_stage;issue->completed=published;issue->total=publish_total;
	spinlock_unlock(&publish_state_lock);
}

/* Called with bus_lock held.  The pin spans the unlocked IPCBUS refresh. */
static bool device_bus_object_get(device_bus_object*object){
	if(object->removing)return false;
	__atomic_add_fetch(&object->refs,1,__ATOMIC_RELAXED);
	return true;
}

static void device_bus_object_put(device_bus_object*object){
	__atomic_sub_fetch(&object->refs,1,__ATOMIC_RELEASE);
}

/* IPCBUS getters can wait for another worker; do not hold the registry lock. */
static int publish_update(kobject_bus*bus,device_bus_object*object,unsigned id){
	completion*entered=NULL,*release=NULL,*done=NULL;
	if(object){
		spinlock_lock(&test_update_lock);
		if(id==PROP_DRIVER&&test_update_entered&&!strcmp(test_update_id,object->dev->id)){
			entered=test_update_entered;release=test_update_release;done=test_update_done;
		}
		spinlock_unlock(&test_update_lock);
	}
	int r;
	mutex_unlock(&bus_lock);
	if(entered){
		complete(entered);wait_for_completion(release);
	}
	r=kobject_bus_update(bus,id);
	mutex_lock_uninterruptible(&bus_lock);
	if(done)complete(done);
	return r;
}

static int publish_value(device_bus_object*object,unsigned id){
	bool fail=id==PROP_NAME&&publish_fault(DEVICE_BUS_FAIL_COMMIT,object->dev->id);
	if(fail)kobject_bus_test_fail_set(object->bus,id,true);
	int r=publish_update(object->bus,object,id);
	if(fail)kobject_bus_test_fail_set(object->bus,id,false);
	if(r==ETIMEDOUT&&id==PROP_NAME&&test_reader_expired&&!strcmp(test_reader_id,object->dev->id))
		complete(test_reader_expired);
	return r;
}

static bool publish_wanted(device_bus_object*object,unsigned id){
	if((id!=PROP_CONSUMERS&&id!=PROP_LINKS)||
	   kobject_bus_listening(object->bus,id))return true;
	object->pending&=~(1U<<id);
	if(object->stalled==id+1)object->stalled=0;
	return false;
}

static void publish_retry(void){
	queue_delayed_work(publish_wq,&publish_work,retry_delay);
	if(retry_delay<2000)retry_delay=MIN(retry_delay*2,2000U);
}

static void publish_devices(work_struct*work){
	(void)work;
	publish_progress("/kernel/device","","lock",0,0);
	mutex_lock_uninterruptible(&bus_lock);
	if(test_publisher_paused||(test_pause&&__atomic_load_n(&test_seen,__ATOMIC_ACQUIRE))){
		mutex_unlock(&bus_lock);publish_retry();return;
	}
	int error=0;
	publish_issue issue={0};
	if(!drivers_ready){
		size_t done=0,total=0;
		bool complete=true;
		FOREACH_INITDATA(INITDATA_DRIVER,item)if(item.data->value){
			int r=publish_driver(item.data->value);
			total++;
			if(!r)done++;
			else{complete=false;publish_failure(&error,&issue,r);}
		}
		drivers_ready=complete;
		if(error){issue.completed=done;issue.total=total;}
	}
	size_t count=0,done=0;
	device**devices=NULL;
	publish_progress("/kernel/device","","snapshot",0,0);
	int snapshot_error=publish_fault(DEVICE_BUS_FAIL_SNAPSHOT,NULL)?ENOMEM:0;
	if(!snapshot_error){devices=device_bus_snapshot(&count);if(!devices&&errno)snapshot_error=errno;}
	if(snapshot_error)publish_failure(&error,&issue,snapshot_error);
	bool related=!snapshot_error&&__atomic_exchange_n(&links_dirty,false,__ATOMIC_ACQ_REL);
	for(size_t i=0;i<count;i++){
		device*dev=devices[i];
		device_bus_object*object=dev->bus_object;
		publish_failure(&error,&issue,publish_driver(dev->driver));
		if(!object){
			char path[256];
			publish_progress("/kernel/device",dev->id,"device-metadata",i,count);
			int r=kobject_bus_path(path,sizeof(path),"/kernel/device",dev->id);
			if(r){publish_failure(&error,&issue,r);continue;}
			publish_progress(path,"","device-metadata",i,count);
			object=publish_fault(DEVICE_BUS_FAIL_DEVICE,dev->id)?NULL:zalloc(sizeof(*object));
			if(!object){publish_failure(&error,&issue,ENOMEM);continue;}
			object->dev=dev;
			object->instance=__atomic_add_fetch(&device_instances,1,__ATOMIC_RELAXED);
			dev->bus_instance=object->instance;
			object->generation=1;
			object->pending=(1U<<ARRAY_SIZE(properties))-1;
			mutex_init(&object->action_lock,"device-bus-action");
			r=kobject_bus_register(path,&device_desc,object,&object->bus);
			if(r){free(object);publish_failure(&error,&issue,r);continue;}
			dev->bus_object=object;
		}
		done++;
	}
	/* Enumeration needs the namespace, not a refresh of every value. */
	if(error&&issue.stage&&!strcmp(issue.stage,"device-metadata")){issue.completed=done;issue.total=count;}
	spinlock_lock(&publish_state_lock);
	if(error)metadata_issue=issue;
	__atomic_store_n(&prepared,!error,__ATOMIC_RELEASE);
	__atomic_store_n(&metadata_error,error,__ATOMIC_RELEASE);
	__atomic_store_n(&attempted,true,__ATOMIC_RELEASE);
	spinlock_unlock(&publish_state_lock);
	complete_all(&publish_ready);
	bool again=error!=0;
	for(size_t i=0;i<count;i++){
		device*dev=devices[i];
		device_bus_object*object=dev->bus_object;
		if(!object)continue;
		if(!device_bus_object_get(object))continue;
		char path[IPCBUS_PATH_MAX];
		(void)kobject_bus_path(path,sizeof(path),"/kernel/device",dev->id);
		bool dirty=__atomic_exchange_n(&dev->bus_dirty,false,__ATOMIC_ACQ_REL);
		if(dirty||related){
			__atomic_add_fetch(&object->generation,1,__ATOMIC_ACQ_REL);
			object->pending|=dirty?(1U<<ARRAY_SIZE(properties))-1:
				(1U<<PROP_SUPPLIERS)|(1U<<PROP_CONSUMERS);
		}
		if(object->stalled){
			unsigned p=object->stalled-1;
			if(publish_wanted(object,p)){
				publish_progress(path,properties[p].name,"getter",i,count);
				int r=publish_value(object,p);
				if(!r)object->pending&=~(1U<<p);
				if(r==ETIMEDOUT){again=true;device_bus_object_put(object);continue;}
				object->stalled=0;
			}
		}
		for(unsigned p=0;p<ARRAY_SIZE(properties);p++)if(object->pending&(1U<<p)&&publish_wanted(object,p)){
			publish_progress(path,properties[p].name,"getter",i,count);
			int r=publish_value(object,p);
			if(!r)object->pending&=~(1U<<p);
			if(r==ETIMEDOUT){object->stalled=p+1;break;}
		}
		if(object->pending)again=true;
		device_bus_object_put(object);
	}
	device_bus_snapshot_put(devices,count);
	if(related)__atomic_add_fetch(&driver_generation,1,__ATOMIC_ACQ_REL);
	for(driver_bus_object*p=drivers;p;p=p->next){
		if(related){
			__atomic_add_fetch(&p->generation,1,__ATOMIC_ACQ_REL);
			p->pending|=(1U<<3)|(1U<<1)|(1U<<6);
		}
		for(unsigned id=0;id<ARRAY_SIZE(driver_properties);id++)if(p->pending&(1U<<id)){
				int r=publish_update(p->bus,NULL,id);
			if(!r)p->pending&=~(1U<<id);
			if(r==ETIMEDOUT)break;
		}
		if(p->pending)again=true;
	}
	uint64_t device_gen=__atomic_load_n(&bus_generation,__ATOMIC_ACQUIRE);
	uint64_t driver_gen=__atomic_load_n(&driver_generation,__ATOMIC_ACQUIRE);
	if(device_root&&published_bus_generation!=device_gen){
		int r=publish_update(device_root,NULL,0);
		if(!r)published_bus_generation=device_gen;
		else again=true;
	}
	if(driver_root&&published_driver_generation!=driver_gen){
		int r=publish_update(driver_root,NULL,0);
		if(!r)published_driver_generation=driver_gen;
		else again=true;
	}
	mutex_unlock(&bus_lock);
	if(again)publish_retry();
	else{retry_delay=100;publish_progress("/kernel/device","","done",done,count);}
}

void device_bus_remove(device*dev){
	mutex_lock_uninterruptible(&bus_lock);
	device_bus_object*object=dev->bus_object;
	dev->bus_object=NULL;
	if(object)object->removing=true;
	completion*entered=test_remove_entered,*done=test_remove_done,*release=test_remove_release;
	mutex_unlock(&bus_lock);
	if(object&&entered)complete(entered);
	while(object&&__atomic_load_n(&object->refs,__ATOMIC_ACQUIRE))
		task_yield();
	if(object){
		kobject_bus_unregister(object->bus);
		if(done)complete(done);
		if(release)wait_for_completion(release);
	}
	while (__atomic_load_n(&dev->bus_users, __ATOMIC_ACQUIRE))
		task_yield();
	free(object);
	if(ready)publish_schedule();
}

static int prepare_devices(void){
	if(!device_root||!publish_wq)return ENODEV;
	if(__atomic_load_n(&prepared,__ATOMIC_ACQUIRE))return 0;
	if(!__atomic_exchange_n(&ready,true,__ATOMIC_ACQ_REL))publish_schedule();
	if(!__atomic_load_n(&attempted,__ATOMIC_ACQUIRE)){
		int r=wait_for_completion_timeout(&publish_ready,5000);
		if(r)return r;
	}
	int r=__atomic_load_n(&metadata_error,__ATOMIC_ACQUIRE);
	return __atomic_load_n(&prepared,__ATOMIC_ACQUIRE)?0:r?:EAGAIN;
}
REGISTER_IPCBUS_NAMESPACE_STATUS(devices,"/kernel/device",prepare_devices,publish_status);
REGISTER_IPCBUS_NAMESPACE_STATUS(drivers,"/kernel/driver",prepare_devices,publish_status);

void device_bus_flush(void){
	prepare_devices();
	if(ready){publish_schedule();flush_delayed_work(&publish_work);}
	kernel_uevent_flush();
}

void device_bus_test_fail_publish(unsigned stage,const char*id){
	cancel_delayed_work_sync(&publish_work);
	mutex_lock_uninterruptible(&bus_lock);
	test_failure=stage;test_pause=true;
	__atomic_store_n(&test_seen,false,__ATOMIC_RELEASE);
	strlcpy(test_failure_id,id?:"",sizeof(test_failure_id));
	if(stage==DEVICE_BUS_FAIL_DRIVER){
		driver_bus_object**slot=&drivers;
		while(*slot&&strcmp((*slot)->id,test_failure_id))slot=&(*slot)->next;
		if(*slot){
			driver_bus_object*p=*slot;
			*slot=p->next;kobject_bus_unregister(p->bus);ipcbus_value_free(p->compatible);free(p);
		}
		drivers_ready=false;
	}
	__atomic_store_n(&prepared,false,__ATOMIC_RELEASE);
	__atomic_store_n(&ready,false,__ATOMIC_RELEASE);
	__atomic_store_n(&attempted,false,__ATOMIC_RELEASE);
	__atomic_store_n(&metadata_error,0,__ATOMIC_RELEASE);
	completion_reinit(&publish_ready);
	retry_delay=100;
	mutex_unlock(&bus_lock);
}

void device_bus_test_resume(void){
	mutex_lock_uninterruptible(&bus_lock);
	test_pause=false;
	mutex_unlock(&bus_lock);
}

int device_bus_test_publish_error(void){return __atomic_load_n(&metadata_error,__ATOMIC_ACQUIRE);}
bool device_bus_test_fault_seen(void){return __atomic_load_n(&test_seen,__ATOMIC_ACQUIRE);}

void device_bus_test_pause_publisher(bool pause){
	if(pause)cancel_delayed_work_sync(&publish_work);
	mutex_lock_uninterruptible(&bus_lock);
	test_publisher_paused=pause;
	mutex_unlock(&bus_lock);
	if(!pause)publish_schedule();
}

void device_bus_test_hold_property(const char*id,const char*name,completion*entered,completion*release,completion*expired){
	cancel_delayed_work_sync(&publish_work);
	mutex_lock_uninterruptible(&bus_lock);
	spinlock_lock(&test_reader_lock);
	strlcpy(test_reader_id,id?:"",sizeof(test_reader_id));
	strlcpy(test_reader_name,name?:"",sizeof(test_reader_name));
	test_reader_entered=entered;test_reader_release=release;test_reader_expired=expired;
	spinlock_unlock(&test_reader_lock);
	mutex_unlock(&bus_lock);
}

void device_bus_test_hold_reader(const char*id,completion*entered,completion*release,completion*expired){
	device_bus_test_hold_property(id,"Name",entered,release,expired);
}

void device_bus_test_hold_remove(completion*entered,completion*done,completion*release){
	mutex_lock_uninterruptible(&bus_lock);
	test_remove_entered=entered;test_remove_done=done;test_remove_release=release;
	mutex_unlock(&bus_lock);
}

void device_bus_test_hold_update(const char*id,completion*entered,completion*release,completion*done){
	mutex_lock_uninterruptible(&bus_lock);
	spinlock_lock(&test_update_lock);
	strlcpy(test_update_id,id?:"",sizeof(test_update_id));
	test_update_entered=entered;test_update_release=release;test_update_done=done;
	spinlock_unlock(&test_update_lock);
	mutex_unlock(&bus_lock);
}

static void driver_summary_values(ipcbus_writer*w,const char*id,const char*name){
	char path[256];
	kobject_bus_path(path,sizeof(path),"/kernel/driver",id);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Id");ipcbus_write_string(w,id);
	ipcbus_write_key(w,"Name");ipcbus_write_string(w,name);
	ipcbus_write_key(w,"Path");ipcbus_write_string(w,path);
	ipcbus_write_map_end(w);
}

static void driver_summary(ipcbus_writer*w,const driver*drv){
	driver_summary_values(w,drv->id,drv->name);
}

static int list_drivers(ipcbus_kcall*call,void*data){
	(void)data;
	size_t count;
	device**devices=device_bus_snapshot(&count);
	if(!devices&&errno)return -errno;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	FOREACH_INITDATA(INITDATA_DRIVER,item)if(item.data->value)driver_summary(&w,item.data->value);
	for(size_t i=0;i<count;i++){
		const driver*drv=devices[i]->driver;
		if(driver_find_by_id(drv->id))continue;
		bool duplicate=false;
		for(size_t j=0;j<i;j++)if(!strcmp(devices[j]->driver->id,drv->id))duplicate=true;
		if(!duplicate)driver_summary(&w,drv);
	}
	device_bus_snapshot_put(devices,count);
	ipcbus_write_array_end(&w);
	int r=kobject_bus_reply(call,&w);
	ipcbus_writer_fini(&w);
	return r?-r:0;
}

typedef struct driver_cursor{
	uint64_t generation;
	char id[64];
	bool set;
	size_t limit;
}driver_cursor;

static int driver_page_request(ipcbus_kcall*call,driver_cursor*cursor){
	ipcbus_view req=ipcbus_kcall_request(call);
	*cursor=(driver_cursor){.limit=IPCBUS_LIST_PAGE_MAX};
	if(ipcbus_view_type(req)==IPCBUS_TYPE_INVALID||ipcbus_view_type(req)==IPCBUS_TYPE_NULL)return 0;
	if(ipcbus_view_type(req)!=IPCBUS_TYPE_MAP)return -EINVAL;
	ipcbus_view value=ipcbus_view_get(req,"limit");
	if(value.at&&!ipcbus_view_is_null(value)){
		int64_t limit;
		if(!ipcbus_view_int(value,&limit)||limit<1||limit>IPCBUS_LIST_PAGE_MAX)return -EINVAL;
		cursor->limit=(size_t)limit;
	}
	value=ipcbus_view_get(req,"cursor");
	if(!value.at||ipcbus_view_is_null(value))return 0;
	if(ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	int64_t generation;
	const char*id=ipcbus_view_string(ipcbus_view_get(value,"id"),NULL);
	if(!ipcbus_view_int(ipcbus_view_get(value,"generation"),&generation)||generation<0||!id||!*id||
	   strlcpy(cursor->id,id,sizeof(cursor->id))>=sizeof(cursor->id))return -EINVAL;
	cursor->generation=(uint64_t)generation;
	cursor->set=true;
	return 0;
}

static int driver_page_size(driver_bus_object*object,ipcbus_writer*row,const void**value,size_t*size){
	char path[IPCBUS_PATH_MAX];
	if(kobject_bus_path(path,sizeof(path),"/kernel/driver",object->id))return ENAMETOOLONG;
	ipcbus_writer_reset(row);
	ipcbus_write_map_begin(row);
	ipcbus_write_key(row,"path");ipcbus_write_string(row,path);
	ipcbus_write_key(row,"device");ipcbus_write_null(row);
	ipcbus_write_key(row,"instance");ipcbus_write_int(row,object->instance);
	ipcbus_write_key(row,"id");ipcbus_write_string(row,object->id);
	ipcbus_write_key(row,"name");ipcbus_write_string(row,object->name);
	ipcbus_write_map_end(row);
	return ipcbus_writer_finish(row,value,size);
}

static int driver_path_order(const void*a,const void*b){
	const driver_bus_object*left=*(driver_bus_object*const*)a,*right=*(driver_bus_object*const*)b;
	char lpath[IPCBUS_PATH_MAX],rpath[IPCBUS_PATH_MAX];
	(void)kobject_bus_path(lpath,sizeof(lpath),"/kernel/driver",left->id);
	(void)kobject_bus_path(rpath,sizeof(rpath),"/kernel/driver",right->id);
	return strcmp(lpath,rpath);
}

static size_t driver_page_tail_size(uint64_t generation,const char*last,bool more,size_t rows){
	size_t n=list_round8(rows*4U)+list_key_size("generation")+list_int_size(generation);
	n+=list_key_size("next");
	if(more){
		n+=16;
		n+=list_key_size("id")+list_string_size(last)+list_round8(3*8);
	}else n+=8;
	return n+list_round8(2*8);
}

static int list_drivers_page(ipcbus_kcall*call,void*data){
	(void)data;
	driver_cursor cursor;
	int r=driver_page_request(call,&cursor);
	if(r)return r;
	mutex_lock_uninterruptible(&bus_lock);
	size_t count=0,start=0;
	for(driver_bus_object*p=drivers;p;p=p->next)count++;
	driver_bus_object**items=malloc(sizeof(*items)*(count?:1));
	if(!items){mutex_unlock(&bus_lock);return -ENOMEM;}
	size_t n=0;
	for(driver_bus_object*p=drivers;p;p=p->next)items[n++]=p;
	if(count>1)sort(items,count,sizeof(*items),driver_path_order);
	uint64_t generation=__atomic_load_n(&driver_generation,__ATOMIC_ACQUIRE);
	if(cursor.set){
		if(cursor.generation!=generation){r=ESTALE;goto done;}
		for(;start<count;start++)if(!strcmp(items[start]->id,cursor.id))break;
		if(start==count){r=ESTALE;goto done;}
		start++;
	}
	ipcbus_writer out,row;
	ipcbus_writer_init(&out,NULL,0);
	ipcbus_writer_init(&row,NULL,0);
	size_t *sizes=malloc(sizeof(*sizes)*cursor.limit);
	if(!sizes){r=ENOMEM;goto out_fini;}
	ipcbus_write_map_begin(&out);
	ipcbus_write_key(&out,"entries");ipcbus_write_array_begin(&out);
	size_t found=0;
	for(size_t i=start;i<count&&found<cursor.limit;i++){
		const void*value;
		if((r=driver_page_size(items[i],&row,&value,&sizes[found]))){free(sizes);goto out_done;}
		found++;
	}
	bool truncated=start+found<count;
	size_t page=0,used=0;
	for(;page<found;page++){
		bool more=truncated||page+1<found;
		if(out.len+used+sizes[page]+driver_page_tail_size(generation,items[start+page]->id,more,page+1)>
		   IPCBUS_LIST_PAGE_BYTES)break;
		used+=sizes[page];
	}
	if(!page&&found)r=EMSGSIZE;
	for(size_t i=0;i<page&&!r;i++){
		const void*value;
		size_t len;
		if((r=driver_page_size(items[start+i],&row,&value,&len)))break;
		if(len!=sizes[i]){r=ESTALE;break;}
		r=ipcbus_write_view(&out,ipcbus_view_root(value,len,NULL));
	}
	ipcbus_write_array_end(&out);
	ipcbus_write_key(&out,"generation");ipcbus_write_int(&out,generation);
	ipcbus_write_key(&out,"next");
	bool more=truncated||page<found;
	if(page&&more){
		ipcbus_write_map_begin(&out);
		ipcbus_write_key(&out,"generation");ipcbus_write_int(&out,generation);
		ipcbus_write_key(&out,"id");ipcbus_write_string(&out,items[start+page-1]->id);
		ipcbus_write_map_end(&out);
	}else ipcbus_write_null(&out);
	ipcbus_write_map_end(&out);
	if(!r&&out.len>IPCBUS_LIST_PAGE_BYTES)r=EMSGSIZE;
	if(!r)r=kobject_bus_reply(call,&out);
	free(sizes);
out_done:
out_fini:
	ipcbus_writer_fini(&row);
	ipcbus_writer_fini(&out);
done:
	free(items);
	mutex_unlock(&bus_lock);
	return r?-r:(int)page;
}

static int read_device_root(ipcbus_writer*w,void*data,unsigned id){
	(void)data;
	if(id)return EINVAL;
	ipcbus_write_int(w,__atomic_load_n(&bus_generation,__ATOMIC_ACQUIRE));
	return w->error;
}

static int read_driver_root(ipcbus_writer*w,void*data,unsigned id){
	(void)data;
	if(id)return EINVAL;
	ipcbus_write_int(w,__atomic_load_n(&driver_generation,__ATOMIC_ACQUIRE));
	return w->error;
}

static const kobject_bus_property device_root_properties[]={
	{.name="Generation",.type=IPCBUS_TYPE_INTEGER,.id=0,.get=read_device_root,.lazy=true},
};
static const kobject_bus_property driver_root_properties[]={
	{.name="Generation",.type=IPCBUS_TYPE_INTEGER,.id=0,.get=read_driver_root,.lazy=true},
};

static void device_bus_init(void){
	static const kobject_bus_method list_methods[]={
		{.name="List",.call=list_devices,.mode=0555,.group=0},
		{.name="ListPage",.call=list_devices_page,.mode=0555,.group=0},
	};
	static const kobject_bus_method driver_methods[]={
		{.name="List",.call=list_drivers,.mode=0555,.group=0},
		{.name="ListPage",.call=list_drivers_page,.mode=0555,.group=0},
	};
	static const kobject_bus_method event_methods[]={{.name="Trigger",.call=trigger,.mode=0700,.group=0}};
	static const kobject_bus_desc list_desc={
		.properties=device_root_properties,.nproperties=ARRAY_SIZE(device_root_properties),
		.methods=list_methods,.nmethods=ARRAY_SIZE(list_methods),
	};
	static const kobject_bus_desc drivers_desc={
		.properties=driver_root_properties,.nproperties=ARRAY_SIZE(driver_root_properties),
		.methods=driver_methods,.nmethods=ARRAY_SIZE(driver_methods),
	};
	static const kobject_bus_desc event_desc={.methods=event_methods,.nmethods=1};
	publish_wq=alloc_ordered_workqueue("device-bus",0);
	int r=publish_wq?kobject_bus_register("/kernel/device",&list_desc,NULL,&device_root):ENOMEM;
	if(!r)r=kobject_bus_register("/kernel/driver",&drivers_desc,NULL,&driver_root);
	if(!r)r=kobject_bus_register("/kernel/uevent",&event_desc,NULL,&event_root);
	if(r){
		kobject_bus_unregister(event_root);event_root=NULL;
		kobject_bus_unregister(driver_root);driver_root=NULL;
		kobject_bus_unregister(device_root);device_root=NULL;
		if(publish_wq){destroy_workqueue(publish_wq);publish_wq=NULL;}
		log_error("device bus: %s",strerror(r));
	}
}
REGISTER_TASK_INIT(device_bus_init);

static void device_bus_start(void){
	if(ready)publish_schedule();
}
REGISTER_PROBE_INIT(device_bus_start);
