/* SPDX-License-Identifier: LGPL-3.0-or-later */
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
#include"bus-private.h"
#include"../../ipc/kobject-bus-private.h"

enum{
	PROP_NAME,PROP_DRIVER,PROP_STATUS,PROP_STATUS_NAME,PROP_FAIL,PROP_DEFER,
	PROP_PARENT,PROP_CHILDREN,PROP_OF,PROP_COMPATIBLE,PROP_TIME,PROP_ATTEMPTS,
	PROP_SUPPLIERS,PROP_CONSUMERS,PROP_RESOURCES,PROP_POWER,PROP_NUMA_NODE,
};

typedef struct device_bus_object{
	device*dev;
	kobject_bus*bus;
	mutex action_lock;
	unsigned stalled;
	unsigned pending;
}device_bus_object;

typedef struct driver_bus_object{
	char id[64],name[256];
	ipcbus_value*compatible;
	kobject_bus*bus;
	unsigned pending;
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
static bool test_pause,test_seen;
static char test_failure_id[64],test_reader_id[64],test_reader_name[IPCBUS_NAME_MAX]="Name";
static completion*test_reader_entered,*test_reader_release,*test_reader_expired;
static spinlock test_reader_lock=spinlock_initiator;
static uint64_t bus_generation;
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
		fdt tree=of_node_get_fdt(&dev->of);
		int len;
		const char*s=tree?fdt_stringlist_get(tree,dev->of.node,"compatible",0,&len):NULL;
		if(s){snprintf(compat,sizeof(compat),"MODALIAS=of:%s",s);env[nenv++]=compat;}
		if(!kobject_bus_path(path,sizeof(path),"/kernel/device",dev->id))
			(void)kernel_uevent(action,path,"device",dev->id,dev->bus_unbound?"":dev->driver->id,env,nenv);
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
	fdt tree=of_node_get_fdt(node);
	if(!tree||of_node_full_name(node,path,sizeof(path)))path[0]=0;
	ipcbus_write_string(w,path);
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

static int read_device(ipcbus_writer*w,void*data,unsigned id);
#define PROP(_name,_type,_id) {.name=(_name),.type=IPCBUS_TYPE_##_type,.id=(_id),.get=read_device,.lazy=true}
static const kobject_bus_property properties[]={
	PROP("Name",STRING,PROP_NAME),PROP("Driver",STRING,PROP_DRIVER),
	PROP("Status",INTEGER,PROP_STATUS),PROP("StatusName",STRING,PROP_STATUS_NAME),
	PROP("FailReason",MAP,PROP_FAIL),PROP("DeferReason",MAP,PROP_DEFER),
	PROP("Parent",STRING,PROP_PARENT),PROP("Children",ARRAY,PROP_CHILDREN),
	PROP("OfPath",STRING,PROP_OF),PROP("Compatible",ARRAY,PROP_COMPATIBLE),
	PROP("ProbeTimeMs",INTEGER,PROP_TIME),PROP("ProbeAttempts",INTEGER,PROP_ATTEMPTS),
	PROP("Suppliers",ARRAY,PROP_SUPPLIERS),
	{.name="Consumers",.type=IPCBUS_TYPE_ARRAY,.id=PROP_CONSUMERS,.get=read_device,.lazy=true},
	PROP("Resources",MAP,PROP_RESOURCES),PROP("PowerState",STRING,PROP_POWER),
	PROP("NumaNode",INTEGER,PROP_NUMA_NODE),
};

static int read_device(ipcbus_writer*w,void*data,unsigned id){
	device*dev=((device_bus_object*)data)->dev;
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
			ipcbus_write_map_begin(w);
			ipcbus_write_key(w,"Step");ipcbus_write_string(w,probe_errno==EPROBE_DEFER?(probe_step?:""):"");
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
				}else if(defer_reason&&of_node_get_fdt(&defer_node)){
					device*supplier=NULL;
					fdt tree=of_node_get_fdt(&defer_node);
					for(int off=defer_node.node;off>=0&&!supplier;off=of_parent_offset(tree,off))
						for(size_t i=0;i<count;i++)if(of_node_get_fdt(&devices[i]->of)==tree&&devices[i]->of.node==off)supplier=devices[i];
					state.deferred=false;
					write_supplier(dev,supplier,&defer_node,defer_reason,&state);
					state.written=true;
				}
				device_bus_snapshot_put(devices,count);
			}
			if(!state.written)ipcbus_write_null(w);
			ipcbus_write_key(w,"Detail");
			ipcbus_write_string(w,probe_errno==EPROBE_DEFER&&!state.written?"supplier not reported by driver":"");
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
			fdt tree=of_node_get_fdt(&dev->of);
			if(tree)for(int i=0;;i++){
				int len;
				const char*s=fdt_stringlist_get(tree,dev->of.node,"compatible",i,&len);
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
		default:r=EINVAL;
	}
	device_bus_put(dev);
	return r?:w->error;
}

static int operate(ipcbus_kcall*call,device_bus_object*object,unsigned action){
	device*dev=object->dev;
	int r=0;
	uid_t uid;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid)return -EACCES;
	ipcbus_view req=ipcbus_kcall_request(call);
	if(ipcbus_view_type(req)!=IPCBUS_TYPE_INVALID&&ipcbus_view_type(req)!=IPCBUS_TYPE_NULL)return -EINVAL;
	if((r=mutex_trylock(&object->action_lock)))return -r;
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

static int unbind(ipcbus_kcall*call,void*data){return operate(call,data,0);}
static int bind(ipcbus_kcall*call,void*data){return operate(call,data,1);}
static int reprobe(ipcbus_kcall*call,void*data){return operate(call,data,2);}
static const kobject_bus_method methods[]={
	{.name="Unbind",.call=unbind,.mode=0600},
	{.name="Bind",.call=bind,.mode=0600},
	{.name="Reprobe",.call=reprobe,.mode=0600},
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
	(void)kobject_bus_path(path,sizeof(path),"/kernel/device",dev->id);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Id");ipcbus_write_string(w,dev->id);
	ipcbus_write_key(w,"Path");ipcbus_write_string(w,path);
	ipcbus_write_key(w,"Parent");ipcbus_write_string(w,dev->parent?dev->parent->id:"");
	ipcbus_write_key(w,"Driver");ipcbus_write_string(w,dev->bus_unbound?"":dev->driver->id);
	ipcbus_write_key(w,"Status");ipcbus_write_string(w,device_bus_status(dev));
	ipcbus_write_key(w,"NumaNode");ipcbus_write_int(w,dev->numa_nid);
	ipcbus_write_map_end(w);
}

typedef struct list_cursor{
	const char*filter,*after;
	uint64_t generation;
	bool set;
}list_cursor;

typedef struct list_row{
	device*dev;
	size_t len;
}list_row;

static int list_request(ipcbus_kcall*call,bool paged,list_cursor*cursor){
	ipcbus_view req=ipcbus_kcall_request(call);
	const char*request_filter="all";
	*cursor=(list_cursor){.filter="all"};
	if(ipcbus_view_type(req)==IPCBUS_TYPE_STRING)cursor->filter=request_filter=ipcbus_view_string(req,NULL);
	else if(ipcbus_view_type(req)==IPCBUS_TYPE_MAP){
		ipcbus_view value=ipcbus_view_get(req,"filter");
		if(!value.at||!(request_filter=ipcbus_view_string(value,NULL)))return -EINVAL;
		cursor->filter=request_filter;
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
	size_t n=list_round8(rows*4U)+list_key_size("next");
	if(more){
		n+=16+list_key_size("filter")+list_string_size(filter);
		n+=list_key_size("generation")+list_int_size(generation);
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
		if(found==ARRAY_SIZE(rows)){more=true;break;}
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
	uid_t uid;
	ipcbus_kcall_creds(call,&uid,NULL);
	if(uid)return -EACCES;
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
	if(id==0)return ipcbus_write_string(w,object->name);
	if(id==2)return ipcbus_value_write(object->compatible,w);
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
};
static const kobject_bus_desc driver_desc={.properties=driver_properties,.nproperties=ARRAY_SIZE(driver_properties)};

static int publish_driver(const driver*drv){
	for(driver_bus_object*p=drivers;p;p=p->next)if(!strcmp(p->id,drv->id))return 0;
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
	r=kobject_bus_register(path,&driver_desc,object,&object->bus);
	if(r){ipcbus_value_free(object->compatible);free(object);return r;}
	object->pending=(1U<<ARRAY_SIZE(driver_properties))-1;
	object->next=drivers;drivers=object;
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

static int publish_value(device_bus_object*object,unsigned id){
	bool fail=id==PROP_NAME&&publish_fault(DEVICE_BUS_FAIL_COMMIT,object->dev->id);
	if(fail)kobject_bus_test_fail_set(object->bus,id,true);
	int r=kobject_bus_update(object->bus,id);
	if(fail)kobject_bus_test_fail_set(object->bus,id,false);
	if(r==ETIMEDOUT&&id==PROP_NAME&&test_reader_expired&&!strcmp(test_reader_id,object->dev->id))
		complete(test_reader_expired);
	return r;
}

static bool publish_wanted(device_bus_object*object,unsigned id){
	if(id!=PROP_CONSUMERS||kobject_bus_listening(object->bus,id))return true;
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
	if(test_pause&&__atomic_load_n(&test_seen,__ATOMIC_ACQUIRE)){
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
		char path[IPCBUS_PATH_MAX];
		(void)kobject_bus_path(path,sizeof(path),"/kernel/device",dev->id);
		bool dirty=__atomic_exchange_n(&dev->bus_dirty,false,__ATOMIC_ACQ_REL);
		if(dirty)object->pending|=(1U<<ARRAY_SIZE(properties))-1;
		if(related)object->pending|=(1U<<PROP_SUPPLIERS)|(1U<<PROP_CONSUMERS);
		if(object->stalled){
			unsigned p=object->stalled-1;
			if(publish_wanted(object,p)){
				publish_progress(path,properties[p].name,"getter",i,count);
				int r=publish_value(object,p);
				if(!r)object->pending&=~(1U<<p);
				if(r==ETIMEDOUT){again=true;continue;}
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
	}
	device_bus_snapshot_put(devices,count);
	for(driver_bus_object*p=drivers;p;p=p->next){
		if(related)p->pending|=1U<<1;
		for(unsigned id=0;id<ARRAY_SIZE(driver_properties);id++)if(p->pending&(1U<<id)){
			int r=kobject_bus_update(p->bus,id);
			if(!r)p->pending&=~(1U<<id);
			if(r==ETIMEDOUT)break;
		}
		if(p->pending)again=true;
	}
	mutex_unlock(&bus_lock);
	if(again)publish_retry();
	else{retry_delay=100;publish_progress("/kernel/device","","done",done,count);}
}

void device_bus_remove(device*dev){
	while(__atomic_load_n(&dev->bus_users,__ATOMIC_ACQUIRE))task_yield();
	mutex_lock_uninterruptible(&bus_lock);
	device_bus_object*object=dev->bus_object;
	dev->bus_object=NULL;
	if(object){kobject_bus_unregister(object->bus);free(object);}
	mutex_unlock(&bus_lock);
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

static void driver_summary(ipcbus_writer*w,const driver*drv){
	char path[256];
	kobject_bus_path(path,sizeof(path),"/kernel/driver",drv->id);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"Id");ipcbus_write_string(w,drv->id);
	ipcbus_write_key(w,"Name");ipcbus_write_string(w,drv->name);
	ipcbus_write_key(w,"Path");ipcbus_write_string(w,path);
	ipcbus_write_map_end(w);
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

static void device_bus_init(void){
	static const kobject_bus_method list_methods[]={
		{.name="List",.call=list_devices,.mode=0555},
		{.name="ListPage",.call=list_devices_page,.mode=0555},
	};
	static const kobject_bus_method driver_methods[]={{.name="List",.call=list_drivers,.mode=0555}};
	static const kobject_bus_method event_methods[]={{.name="Trigger",.call=trigger,.mode=0600}};
	static const kobject_bus_desc list_desc={.methods=list_methods,.nmethods=ARRAY_SIZE(list_methods)};
	static const kobject_bus_desc drivers_desc={.methods=driver_methods,.nmethods=1};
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
