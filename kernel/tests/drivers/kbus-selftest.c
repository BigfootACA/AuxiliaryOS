/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "kbus-test"
#include<kernel/tests/ipcbus-wait.h>
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/sections.h>
#include<kernel/core/cmdline.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/ipc/uevent.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/task/signal.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include<stdio.h>
#include"../../drivers/base/bus-private.h"

static unsigned passed,failed;
static uint64_t*reply;
static size_t reply_len;
static uint64_t tree_storage[2][16384];
static fdt trees[2];
static device*held_device;
static completion remove_entered,remove_release;
static device*held_probe,*retained_probe;
static completion probe_entered,probe_release;
static completion silent_reply=completion_initiator("kbus-silent-reply");
static bool silent_namespace;
static bool silent_boot;
#define SCALE_DEVICES 420
#define WIDE_DEVICES 120U
REGISTER_CMDLINE(kbus_test_silent){
	.key="kbus_test_silent",.type=cmd_cb_bool,
	.target.boolean=&silent_boot,.val_len=sizeof(silent_boot),
};

static int prepare_silent(void){
	return silent_namespace||silent_boot?wait_for_completion_timeout(&silent_reply,50):0;
}

static void silent_status(ipcbus_writer*w){
	ipcbus_write_key(w,"path");ipcbus_write_string(w,"/test/kbus-silent/object");
	ipcbus_write_key(w,"name");ipcbus_write_string(w,"Ready");
	ipcbus_write_key(w,"stage");ipcbus_write_string(w,"prepare");
}
REGISTER_IPCBUS_NAMESPACE_STATUS(kbus_silent,"/test/kbus-silent",prepare_silent,silent_status);

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int call(const char*path,const char*name,const char*arg){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int status=0;
	ipcbus_writer_init(&w,NULL,0);
	if(arg)ipcbus_write_string(&w,arg);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=selftest_wait_call(NULL,path,name,data,len,reply,1024*1024,&reply_len,&status,0);
	ipcbus_writer_fini(&w);
	return r?:status<0?-status:0;
}

static int probe(device*dev){
	if(dev==held_probe){complete(&probe_entered);wait_for_completion(&probe_release);}
	if(dev==retained_probe)dev->remove_pending=true;
	return *(int*)dev->data;
}
static int remove_device(device*dev){
	if(dev==held_device){
		complete(&remove_entered);
		wait_for_completion(&remove_release);
		device_mem_free_all(dev);
	}
	return 0;
}
static const driver fixture_driver={
	.id="kbus-selftest",.name="Device bus fixture",.type=DRIVER_GENERIC,
	.data_size=sizeof(int),.probe=probe,.remove=remove_device,
};

static int text_defer_probe(device*dev){
	if(*(int*)dev->data)device_defer_supplier(dev,NULL,"selftest-firmware.bin");
	return *(int*)dev->data;
}
static const driver text_defer_driver={
	.id="kbus-text-defer",.type=DRIVER_GENERIC,
	.data_size=sizeof(int),.probe=text_defer_probe,
};

static device*make_device_driver(device*parent,const driver*drv,const char*id,int result,const of_node*node){
	device*dev=device_create_by_driver(drv);
	if(!dev)return NULL;
	strlcpy(dev->id,id,sizeof(dev->id));
	*(int*)dev->data=result;
	if(node)dev->of=*node;
	if(device_register(parent,dev)){free(dev->data);free(dev);return NULL;}
	return dev;
}

static device*make_device_node(device*parent,const char*id,int result,const of_node*node){
	return make_device_driver(parent,&fixture_driver,id,result,node);
}

static device*make_device(device*parent,const char*id,int result){
	return make_device_node(parent,id,result,NULL);
}

static void free_device(device*dev){
	if(!dev)return;
	if(!check(device_unregister(dev)==0,"unregister fixture before freeing its allocation"))return;
	device_mem_free_all(dev);
	free(dev->data);free(dev);
}

typedef struct list_race{completion entered;bool stop;unsigned calls,errors;}list_race;

static int list_worker(void*data){
	list_race*race=data;
	uint64_t*buf=malloc(1024*1024);
	if(!buf){race->errors++;complete(&race->entered);return 0;}
	complete(&race->entered);
	selftest_wait_while(!__atomic_load_n(&race->stop,__ATOMIC_ACQUIRE)){
		size_t len;
		int status;
		int r=selftest_wait_call(NULL,"/kernel/device","List",NULL,0,buf,1024*1024,&len,&status,0);
		if(r||status)race->errors++;
		race->calls++;
		task_yield();
	}
	free(buf);
	return 0;
}

static void device_tests(void){
	device*parent=make_device(drv_system,"kbus-parent",0);
	device*bad=make_device(drv_system,"kbus-failed",EIO);
	device*child=parent?make_device(parent,"kbus-deferred",0):NULL;
	device*absent=make_device(drv_system,"kbus-absent",ENODEV);
	device*below=absent?make_device(absent,"kbus-below-absent",0):NULL;
	device*firmware=make_device_driver(drv_system,&text_defer_driver,
		"kbus-firmware",EPROBE_DEFER,NULL);
	if(!check(parent&&bad&&child&&absent&&below&&firmware,"register independent failed and deferred fixtures"))goto done;
	check(driver_call_probe(bad)==EIO,"probe failure is retained");
	check(driver_call_probe(child)==EPROBE_DEFER,"an unstarted parent defers its child");
	check(!parent->absent&&child->status==DEVICE_DEFERRED&&
		!strcmp(device_bus_status(child),"deferred"),
		"a present-but-late parent still defers its children");
	check(driver_call_probe(absent)==ENODEV&&absent->absent&&absent->status==DEVICE_FAILED,
		"a parent whose probe reports ENODEV is absent");
	check(driver_call_probe(below)==ENODEV&&below->absent&&below->status==DEVICE_FAILED,
		"a child of absent hardware is absent instead of deferred");
	device_bus_flush();
	size_t count;
	device**devices=device_bus_snapshot(&count);
	int r=call("/kernel/device","List","all");
	check(!r&&ipcbus_view_count(ipcbus_view_root(reply,reply_len,NULL))==count,"List equals the device registry");
	device_bus_snapshot_put(devices,count);
	check(call("/kernel/device","List","invalid")==EINVAL,"List rejects an unknown filter");
	check(!call("/kernel/device","List","failed"),"List accepts a failed filter");
	ipcbus_view rows=ipcbus_view_root(reply,reply_len,NULL);
	bool found=false;
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		const char*id=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(rows,i),"Id"),NULL);
		if(id&&!strcmp(id,bad->id))found=true;
	}
	check(found,"failed List includes the failed fixture");
	size_t len;
	uint64_t value[128];
	int64_t error=0;
	r=ipcbus_kproperty_get("/kernel/device/kbus-failed","FailReason",value,sizeof(value),&len,NULL);
	ipcbus_view reason=ipcbus_view_root(value,r?0:len,NULL);
	ipcbus_view_int(ipcbus_view_get(reason,"Errno"),&error);
	const char*step=ipcbus_view_string(ipcbus_view_get(reason,"Step"),NULL);
	check(!r&&error==EIO&&step&&!strcmp(step,"driver-probe"),"FailReason identifies errno and failing step");
	r=ipcbus_kproperty_get("/kernel/device/kbus-deferred","DeferReason",value,sizeof(value),&len,NULL);
	reason=ipcbus_view_root(value,r?0:len,NULL);
	const char*supplier=ipcbus_view_string(ipcbus_view_get(ipcbus_view_get(reason,"Supplier"),"Id"),NULL);
	check(!r&&supplier&&!strcmp(supplier,parent->id),"DeferReason names the exact parent supplier");
	check(driver_call_probe(firmware)==EPROBE_DEFER,"defer on a dependency without an OF node");
	r=ipcbus_kproperty_get("/kernel/device/kbus-firmware","DeferReason",value,sizeof(value),&len,NULL);
	reason=ipcbus_view_root(value,r?0:len,NULL);
	const char*detail=ipcbus_view_string(ipcbus_view_get(reason,"Detail"),NULL);
	check(!r&&ipcbus_view_type(ipcbus_view_get(reason,"Supplier"))==IPCBUS_TYPE_NULL&&
		detail&&!strcmp(detail,"selftest-firmware.bin"),"publish the text dependency through DeferReason");
	*(int*)firmware->data=ENOENT;
	check(driver_call_probe(firmware)==ENOENT&&firmware->status==DEVICE_FAILED&&!firmware->absent,
		"retain a terminal text dependency as a present failed device");
	device_bus_flush();
	r=ipcbus_kproperty_get("/kernel/device/kbus-firmware","DeferReason",value,sizeof(value),&len,NULL);
	reason=ipcbus_view_root(value,r?0:len,NULL);
	detail=ipcbus_view_string(ipcbus_view_get(reason,"Detail"),NULL);
	step=ipcbus_view_string(ipcbus_view_get(reason,"Step"),NULL);
	check(!r&&detail&&!strcmp(detail,"selftest-firmware.bin")&&step&&!strcmp(step,"driver-probe"),
		"publish a failed probe's retained text and step through DeferReason");
	*(int*)firmware->data=0;
	check(!driver_call_probe(firmware),"retry after the text dependency becomes available");
	r=ipcbus_kproperty_get("/kernel/device/kbus-firmware","DeferReason",value,sizeof(value),&len,NULL);
	detail=ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(value,r?0:len,NULL),"Detail"),NULL);
	check(!r&&detail&&!*detail,"clear the text dependency after successful probe");
	check(!driver_call_probe(parent)&&!driver_call_probe(child),"suppliers becoming ready allow deferred retry");
	uint64_t resources_before=0,resources_after=0;
	ipcbus_kproperty_get("/kernel/device/kbus-deferred","Resources",value,sizeof(value),&len,&resources_before);
	check(!call("/kernel/device/kbus-deferred","Unbind",NULL)&&child->bus_unbound&&child->status==DEVICE_STOPPED,"Unbind stops the driver and preserves the device object");
	check(!call("/kernel/device/kbus-deferred","Bind",NULL)&&!child->bus_unbound&&child->status==DEVICE_STARTED,"Bind restores the driver on the same object");
	device_bus_flush();
	r=ipcbus_kproperty_get("/kernel/device/kbus-deferred","Resources",value,sizeof(value),&len,&resources_after);
	check(!r&&resources_after>resources_before,"rebind publishes a new resource property version");
	check(!call("/kernel/device/kbus-deferred","Reprobe",NULL)&&child->probe_attempts==4,"Reprobe counts the initial defer, retry, bind and new probe");
	check(call("/kernel/device/kbus-parent","Unbind",NULL)==EBUSY,"active consumers prevent supplier unbind");
	list_race race={0};
	completion_init(&race.entered,"kbus-list-race");
	task*worker=task_create_kernel_ex("kbus-list",list_worker,&race,TASK_PRIORITY_DEFAULT,false);
	if(check(worker&&task_start(worker)==0,"start concurrent List reader")){
		wait_for_completion(&race.entered);
		task_msleep(5);
		uint64_t before=0,after=0;
		ipcbus_kproperty_get("/kernel/device/kbus-parent","Children",value,sizeof(value),&len,&before);
		free_device(child);child=NULL;
		__atomic_store_n(&race.stop,true,__ATOMIC_RELEASE);
		check(task_join(worker,NULL)==0&&race.calls&&!race.errors,"List remains safe while unregister frees its owner");
		device_bus_flush();
		r=ipcbus_kproperty_get("/kernel/device/kbus-parent","Children",value,sizeof(value),&len,&after);
		check(!r&&after>before&&!ipcbus_view_count(ipcbus_view_root(value,len,NULL)),"child removal publishes a new parent Children version");
	}else if(worker)task_free(worker);
	r=ipcbus_kproperty_get("/kernel/device/kbus-deferred","Name",value,sizeof(value),&len,NULL);
	check(r==ENOENT,"unregister removes all device properties");
done:
	free_device(firmware);
	free_device(below);free_device(child);free_device(absent);
	free_device(bad);free_device(parent);
}

typedef struct test_list_cursor{
	char filter[16],id[64];
	uint64_t generation;
	bool set;
}test_list_cursor;

static int list_page_call(const char*filter,const test_list_cursor*cursor,size_t*count,test_list_cursor*next){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int status=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"filter");ipcbus_write_string(&w,filter);
	if(cursor->set){
		ipcbus_write_key(&w,"cursor");ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"filter");ipcbus_write_string(&w,cursor->filter);
		ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,cursor->generation);
		ipcbus_write_key(&w,"id");ipcbus_write_string(&w,cursor->id);
		ipcbus_write_map_end(&w);
	}
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=selftest_wait_call(NULL,"/kernel/device","ListPage",data,len,reply,IPCBUS_LIST_PAGE_BYTES,&reply_len,&status,0);
	ipcbus_writer_fini(&w);
	*next=(test_list_cursor){0};
	if(r||status<0)return r?r:-status;
	ipcbus_view page=ipcbus_view_root(reply,reply_len,NULL),rows=ipcbus_view_get(page,"entries");
	if(ipcbus_view_type(rows)!=IPCBUS_TYPE_ARRAY||ipcbus_view_count(rows)>IPCBUS_LIST_PAGE_MAX||
	   ipcbus_view_count(rows)!=(size_t)status||ipcbus_view_size(page)>IPCBUS_LIST_PAGE_BYTES)return EBADMSG;
	ipcbus_view at=ipcbus_view_get(page,"next");
	if(!ipcbus_view_is_null(at)){
		int64_t generation;
		if(ipcbus_view_type(at)!=IPCBUS_TYPE_MAP)return EBADMSG;
		const char*next_filter=ipcbus_view_string(ipcbus_view_get(at,"filter"),NULL);
		const char*id=ipcbus_view_string(ipcbus_view_get(at,"id"),NULL);
		if(!next_filter||strcmp(next_filter,filter)||!id||!*id||
		   !ipcbus_view_int(ipcbus_view_get(at,"generation"),&generation)||generation<0||
		   strlcpy(next->filter,next_filter,sizeof(next->filter))>=sizeof(next->filter)||
		   strlcpy(next->id,id,sizeof(next->id))>=sizeof(next->id))return EBADMSG;
		next->generation=(uint64_t)generation;
		if(cursor->set&&next->generation!=cursor->generation)return EBADMSG;
		if(cursor->set&&!strcmp(cursor->id,next->id))return EBADMSG;
		next->set=true;
	}
	*count=ipcbus_view_count(rows);
	return 0;
}

static bool mark_scale_consumer(bool*seen,const char*id){
	if(!seen||strncmp(id,"kbus-scale-",11))return true;
	char*end;
	unsigned long index=strtoul(id+11,&end,10);
	while(*end=='~')end++;
	if(*end||index>=SCALE_DEVICES||seen[index])return false;
	seen[index]=true;
	return true;
}

static bool list_page_counts(const char*filter,unsigned*rows,unsigned*pages,unsigned*last,bool*seen){
	test_list_cursor cursor={0};
	*rows=*pages=0;if(last)*last=0;
	do{
		size_t count;
		test_list_cursor next;
		int r=list_page_call(filter,&cursor,&count,&next);
		if(r){log_error("device bus scale: %s page: %s",filter,strerror(r));return false;}
		ipcbus_view page=ipcbus_view_root(reply,reply_len,NULL),values=ipcbus_view_get(page,"entries");
		for(size_t i=0;i<ipcbus_view_count(values);i++){
			const char*id=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(values,i),"Id"),NULL);
			if(!id||!mark_scale_consumer(seen,id)){
				log_error("device bus scale: %s row %zu id %s is invalid or duplicated",filter,i,id?:"(null)");
				return false;
			}
		}
		*rows+=count;
		(*pages)++;
		if(last)*last=count;
		cursor=next;
	}while(cursor.set);
	return true;
}

static int list_page_without_filter(const test_list_cursor*cursor){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int status=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"cursor");ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"filter");ipcbus_write_string(&w,cursor->filter);
	ipcbus_write_key(&w,"generation");ipcbus_write_int(&w,cursor->generation);
	ipcbus_write_key(&w,"id");ipcbus_write_string(&w,cursor->id);
	ipcbus_write_map_end(&w);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=selftest_wait_call(NULL,"/kernel/device","ListPage",data,len,reply,sizeof(uint64_t)*IPCBUS_LIST_PAGE_BYTES/8,&reply_len,&status,0);
	ipcbus_writer_fini(&w);
	return r?r:status<0?-status:0;
}

static void supplier_lookup_tests(void){
	int child=fdt_add_subnode(trees[0],of_path_offset(trees[0],"/supplier"),"child");
	bool built=child>=0&&!fdt_setprop_u32(trees[0],child,"phandle",3);
	int exact=-1,ancestor=-1,other=-1,none=-1,gmu=-1,extcon=-1;
	if(built){
		exact=fdt_add_subnode(trees[0],0,"kbus-exact-consumer");
		built=exact>=0&&!fdt_setprop_u32(trees[0],exact,"vdd-supply",1);
	}
	if(built){
		ancestor=fdt_add_subnode(trees[0],0,"kbus-ancestor-consumer");
		built=ancestor>=0&&!fdt_setprop_u32(trees[0],ancestor,"vdd-supply",3);
	}
	if(built){
		other=fdt_add_subnode(trees[1],0,"kbus-other-tree-consumer");
		built=other>=0&&!fdt_setprop_u32(trees[1],other,"vdd-supply",1);
	}
	if(built){
		none=fdt_add_subnode(trees[0],0,"kbus-no-reference");
		built=none>=0;
	}
	if(built){
		gmu=fdt_add_subnode(trees[0],0,"kbus-gmu-consumer");
		built=gmu>=0&&!fdt_setprop_u32(trees[0],gmu,"qcom,gmu",1);
	}
	if(built){
		fdt32_t refs[]={cpu_to_fdt32(3),cpu_to_fdt32(1)};
		extcon=fdt_add_subnode(trees[0],0,"kbus-extcon-consumer");
		built=extcon>=0&&!fdt_setprop(trees[0],extcon,"extcon",refs,sizeof(refs));
	}
	if(!check(built,"build supplier references including GMU and extcon"))return;
	of_node supplier_of={.fdt=&trees[0],.node=of_path_offset(trees[0],"/supplier")};
	of_node exact_of={.fdt=&trees[0],.node=of_path_offset(trees[0],"/kbus-exact-consumer")};
	of_node ancestor_of={.fdt=&trees[0],.node=of_path_offset(trees[0],"/kbus-ancestor-consumer")};
	of_node other_of={.fdt=&trees[1],.node=of_path_offset(trees[1],"/kbus-other-tree-consumer")};
	of_node none_of={.fdt=&trees[0],.node=of_path_offset(trees[0],"/kbus-no-reference")};
	of_node gmu_of={.fdt=&trees[0],.node=of_path_offset(trees[0],"/kbus-gmu-consumer")};
	of_node extcon_of={.fdt=&trees[0],.node=of_path_offset(trees[0],"/kbus-extcon-consumer")};
	of_phandle_args parsed={0};
	int parse=of_parse_phandle_with_fixed_args(&exact_of,"vdd-supply",0,0,&parsed);
	if(parse||parsed.node.node!=supplier_of.node)log_error("supplier fixture parse %d node %d expected %d",parse,parsed.node.node,supplier_of.node);
	check(!parse&&parsed.node.node==supplier_of.node,"the exact consumer fixture names the supplier phandle");
	device*supplier=make_device_node(drv_system,"kbus-lookup-supplier",0,&supplier_of);
	device*c_exact=make_device_node(drv_system,"kbus-lookup-exact",0,&exact_of);
	device*c_ancestor=make_device_node(drv_system,"kbus-lookup-ancestor",0,&ancestor_of);
	device*c_other=make_device_node(drv_system,"kbus-lookup-other",0,&other_of);
	device*c_none=make_device_node(drv_system,"kbus-lookup-none",0,&none_of);
	device*c_gmu=make_device_node(drv_system,"kbus-lookup-gmu",0,&gmu_of);
	device*c_extcon=make_device_node(drv_system,"kbus-lookup-extcon",0,&extcon_of);
	check(supplier&&c_exact&&c_ancestor&&c_other&&c_none&&c_gmu&&c_extcon,
		"register supplier lookup fixtures");
	if(supplier){
		check(c_exact&&device_bus_has_supplier(c_exact,supplier),"an exact phandle resolves as a supplier");
		check(c_ancestor&&device_bus_has_supplier(c_ancestor,supplier),"a phandle below a supplier node resolves through its ancestor");
		check(c_other&&!device_bus_has_supplier(c_other,supplier),"a phandle in another firmware tree does not resolve");
		check(c_none&&!device_bus_has_supplier(c_none,supplier),"a consumer without a reference has no supplier");
		check(c_gmu&&device_bus_has_supplier(c_gmu,supplier),"a fixed GMU phandle resolves as a supplier");
		check(c_extcon&&device_bus_has_supplier(c_extcon,supplier),
			"an extcon list resolves exact and ancestor suppliers");
	}
	free_device(c_extcon);free_device(c_gmu);free_device(c_none);free_device(c_other);
	free_device(c_ancestor);free_device(c_exact);free_device(supplier);
}

static void wide_id(char*id,unsigned index){
	int n=snprintf(id,64,"kbus-scale-%04u",index);
	memset(id+n,'~',63-n);id[63]=0;
}

static void wide_page_tests(void){
	static driver wide;
	wide=fixture_driver;
	memset(wide.id,'d',sizeof(wide.id)-1);wide.id[sizeof(wide.id)-1]=0;
	char parent_id[64];
	int n=snprintf(parent_id,sizeof(parent_id),"maximum-width-parent");
	memset(parent_id+n,'p',63-n);parent_id[63]=0;
	device*parent=make_device_driver(drv_system,&wide,parent_id,0,NULL);
	device*children[WIDE_DEVICES]={0};
	unsigned made=0;
	if(!check(parent!=NULL,"register the maximum-width parent"))goto done;
	for(;made<WIDE_DEVICES;made++){
		char id[64];
		wide_id(id,made);
		if(!(children[made]=make_device_driver(parent,&wide,id,0,NULL)))break;
	}
	if(!check(made==WIDE_DEVICES,"register 120 maximum-width devices"))goto done;
	bool*seen=malloc(SCALE_DEVICES*sizeof(*seen));
	if(seen){
		memset(seen,0,SCALE_DEVICES*sizeof(*seen));
		test_list_cursor cursor={0},next={0};
		bool complete=true,paged=true,sized=false;
		unsigned largest_full=0;
		do{
			size_t count=0;
			int r=list_page_call("all",&cursor,&count,&next);
			if(r){log_error("device bus wide: page: %s",strerror(r));paged=false;break;}
			ipcbus_view page=ipcbus_view_root(reply,reply_len,NULL),values=ipcbus_view_get(page,"entries");
			bool full_wide=true;
			for(size_t i=0;i<ipcbus_view_count(values);i++){
				const char*id=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(values,i),"Id"),NULL);
				if(!id||!mark_scale_consumer(seen,id)){
					log_error("device bus wide: row %zu id %s is invalid or duplicated",i,id?:"(null)");
					complete=false;break;
				}
				if(strncmp(id,"kbus-scale-",11)||!strchr(id,'~'))full_wide=false;
			}
			if(full_wide){
				if(count>largest_full)largest_full=count;
				if(count>=IPCBUS_LIST_PAGE_MAX*3/4)sized=true;
			}
			cursor=next;
		}while(cursor.set);
		unsigned total=0;
		for(unsigned i=0;i<WIDE_DEVICES;i++)total+=seen[i];
		if(!paged||!complete||total!=WIDE_DEVICES)
			log_error("device bus wide: paged=%d complete=%d total=%u",paged,complete,total);
		if(!sized)log_error("device bus wide: largest full page %u rows",largest_full);
		check(paged&&complete&&total==WIDE_DEVICES,
			"maximum-width pages neither duplicate nor skip rows");
		check(sized,"maximum-width rows fill at least three quarters of a page");
		free(seen);
	}else check(false,"allocate maximum-width result tracking");
done:
	for(unsigned i=0;i<made;i++)free_device(children[i]);
	free_device(parent);
}

typedef struct consumers_read{int result;size_t count;}consumers_read;

static int consumers_reader(void*data){
	consumers_read*read=data;
	uint64_t*value=malloc(IPCBUS_PROPERTY_MAX);
	size_t len=0;
	if(!value)return read->result=ENOMEM;
	read->result=ipcbus_kproperty_get("/kernel/device/kbus-scale-supplier","Consumers",value,IPCBUS_PROPERTY_MAX,&len,NULL);
	if(!read->result)read->count=ipcbus_view_count(ipcbus_view_root(value,len,NULL));
	free(value);
	return 0;
}

static bool wait_consumers_watch(ipcbus_kconn*conn,size_t expected){
	selftest_wait_loop_state("Consumers watch reports the expected count","expected=%zu matching_event=0",expected){
		struct ipcbus_recv_ent entries[8];
		uint32_t handles[8];
		size_t n=0,nrelease=0;
		int r=ipcbus_kconn_recv(conn,NULL,0,entries,ARRAY_SIZE(entries),0,&n);
		if(r&&r!=EAGAIN&&r!=ETIMEDOUT)return false;
		for(size_t i=0;!r&&i<n;i++)if(entries[i].handle){
			handles[nrelease++]=entries[i].handle;
			const struct ipcbus_msg_hdr*h=ipcbus_kconn_msg(conn,entries[i].off);
			ipcbus_view value=ipcbus_kconn_value(conn,&entries[i]);
			if(h&&h->type==IPCBUS_MSG_CHANGED&&h->cookie==1&&ipcbus_view_count(value)==expected){
				ipcbus_kconn_recv(conn,handles,nrelease,NULL,0,0,&n);
				return true;
			}
		}
		ipcbus_kconn_recv(conn,handles,nrelease,NULL,0,0,&n);
		task_msleep(1);
	}
}

static void scale_tests(void){
	unsigned before=0,before_pages=0,unbound_before=0,unbound_pages=0;
	unsigned all=0,pages=0,unbound=0,unbound_now=0,last=0;
	device**consumers=NULL,*supplier=NULL,*missing=NULL,*extra=NULL;
	bool*seen=malloc(SCALE_DEVICES*sizeof(*seen));
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	unsigned made=0;
	consumers=calloc(SCALE_DEVICES,sizeof(*consumers));
	if(!seen||!consumers){
		check(false,"allocate scale result tracking");
		free(consumers);free(seen);
		return;
	}
	memset(seen,0,SCALE_DEVICES*sizeof(*seen));
	bool before_ok=list_page_counts("all",&before,&before_pages,NULL,NULL);
	bool unbound_ok=list_page_counts("unbound",&unbound_before,&unbound_pages,NULL,NULL);
	if(!check(before_ok,"enumerate the starting device registry in bounded pages"))goto done;
	if(!check(unbound_ok,"enumerate the starting unbound devices in bounded pages"))goto done;
	int unregistered=fdt_add_subnode(trees[0],0,"kbus-unregistered-supplier");
	int missing_node=fdt_add_subnode(trees[0],0,"kbus-missing-consumer");
	bool built=unregistered>=0&&missing_node>=0;
	if(built&&fdt_setprop_u32(trees[0],unregistered,"phandle",2))built=false;
	if(built&&fdt_setprop_u32(trees[0],missing_node,"vdd-supply",2))built=false;
	if(!check(built,"create a consumer whose supplier has no device"))goto done;
	for(;made<SCALE_DEVICES;made++){
		char node_name[32];
		snprintf(node_name,sizeof(node_name),"kbus-scale-node-%04u",made);
		int node=fdt_add_subnode(trees[0],0,node_name);
		if(node<0||fdt_setprop_u32(trees[0],node,"vdd-supply",1))break;
	}
	if(!check(made==SCALE_DEVICES,"build 420 dependent firmware nodes"))goto done;
	of_node supplier_of={.fdt=&trees[0],.node=of_path_offset(trees[0],"/supplier")};
	of_node missing_of={.fdt=&trees[0],.node=of_path_offset(trees[0],"/kbus-missing-consumer")};
	supplier=make_device_node(drv_system,"kbus-scale-supplier",0,&supplier_of);
	if(!check(supplier!=NULL,"register the scale tree supplier"))goto done;
	missing=make_device_node(drv_system,"kbus-scale-missing",0,&missing_of);
	if(!check(missing!=NULL,"register a consumer with an unregistered supplier"))goto done;
	for(made=0;made<SCALE_DEVICES;made++){
		char id[64],node_name[32];
		snprintf(id,sizeof(id),"kbus-scale-%04u",made);
		snprintf(node_name,sizeof(node_name),"kbus-scale-node-%04u",made);
		of_node of={.fdt=&trees[0],.node=of_subnode_offset(trees[0],0,node_name)};
		if(of.node<0)break;
		if(!(consumers[made]=make_device_node(drv_system,id,0,&of)))break;
	}
	if(!check(made==SCALE_DEVICES,"register 420 dependent devices"))goto done;
	device_bus_flush();
	check(list_page_counts("all",&all,&pages,NULL,NULL)&&all==before+SCALE_DEVICES+2&&pages>before_pages,
		"paged List covers the large registry without one oversized reply");
	check(list_page_counts("unbound",&unbound,&unbound_now,NULL,NULL)&&unbound==unbound_before,
		"unbound filter starts with no scale devices");
	test_list_cursor first={0},stale={0};
	size_t first_count=0;
	check(!list_page_call("all",&first,&first_count,&stale)&&first_count&&stale.set,
		"obtain a live cursor from the first page");
	unsigned marked=70;
	for(unsigned i=0;i<marked;i++){
		char path[256];
		kobject_bus_path(path,sizeof(path),"/kernel/device",consumers[i]->id);
		if(!check(!call(path,"Unbind",NULL),"unbind a scale consumer"))break;
	}
	check(list_page_call("all",&stale,&first_count,&(test_list_cursor){0})==ESTALE,
		"a cursor is rejected after unbind changes the filtered registry");
	memset(seen,0,SCALE_DEVICES*sizeof(*seen));
	unsigned unbound_total=unbound_before+marked;
	unsigned unbound_expected_pages=(unbound_total+IPCBUS_LIST_PAGE_MAX-1)/IPCBUS_LIST_PAGE_MAX;
	unsigned unbound_expected_last=unbound_total%IPCBUS_LIST_PAGE_MAX?:IPCBUS_LIST_PAGE_MAX;
	check(list_page_counts("unbound",&unbound,&unbound_now,&last,seen)&&
		unbound==unbound_total&&unbound_now==unbound_expected_pages&&last==unbound_expected_last,
		"unbound filter pages exact scale IDs through a non-empty last page");
	bool complete=true;
	for(unsigned i=0;i<marked;i++)complete=complete&&seen[i];
	for(unsigned i=marked;i<SCALE_DEVICES;i++)complete=complete&&!seen[i];
	check(complete,"unbound pages neither duplicate nor skip filtered IDs");
	test_list_cursor all_cursor={0},cross={0};
	check(!list_page_call("all",&all_cursor,&first_count,&cross)&&cross.set&&
		list_page_call("unbound",&cross,&first_count,&(test_list_cursor){0})==EINVAL,
		"a cursor cannot be reused with another filter");
	check(list_page_without_filter(&cross)==EINVAL,"ListPage requires the request filter beside a cursor");
	test_list_cursor remove_stale={0};
	check(!list_page_call("all",&all_cursor,&first_count,&remove_stale)&&remove_stale.set,
		"obtain a cursor before a device removal");
	device*temporary=make_device(drv_system,"kbus-scale-temporary",0);
	free_device(temporary);
	check(list_page_call("all",&remove_stale,&first_count,&(test_list_cursor){0})==ESTALE,
		"a cursor is rejected after the device registry changes");
	static uint64_t value[4096];
	size_t len;
	int r=ipcbus_kproperty_get("/kernel/device/kbus-scale-supplier","Consumers",value,sizeof(value),&len,NULL);
	ipcbus_view found=ipcbus_view_root(value,r?0:len,NULL);
	log_debug("device bus scale: %u devices in %u pages, Consumers %u r %d len %zu",
		all,pages,(unsigned)ipcbus_view_count(found),r,len);
	check(!r&&ipcbus_view_count(found)==SCALE_DEVICES,
		"Consumers returns exact reverse links for a production-shaped phandle tree");
	extra=make_device_node(drv_system,"kbus-scale-extra",0,&(of_node){.fdt=&trees[0],.node=of_path_offset(trees[0],"/kbus-exact-consumer")});
	r=ipcbus_kproperty_get("/kernel/device/kbus-scale-supplier","Consumers",value,sizeof(value),&len,NULL);
	check(extra&&!r&&ipcbus_view_count(ipcbus_view_root(value,len,NULL))==SCALE_DEVICES+1,
		"a direct Consumers read refreshes a stale value without a watcher");
	completion entered,release;
	completion_init(&entered,"kbus-consumers-entered");
	completion_init(&release,"kbus-consumers-release");
	consumers_read read={0};
	device_bus_test_pause_publisher(true);
	device_bus_test_hold_property("kbus-scale-supplier","Consumers",&entered,&release,NULL);
	task*reader=task_create_kernel_ex("kbus-consumers-read",consumers_reader,&read,TASK_PRIORITY_DEFAULT,false);
	bool started=reader&&!task_start(reader);
	check(started&&!selftest_wait_completion(&entered),"stall a direct Consumers getter");
	if(started)task_join(reader,NULL);
	else if(reader)task_free(reader);
	check(read.result==ETIMEDOUT,"the stalled Consumers read reports its timeout");
	complete_all(&release);
	device_bus_test_hold_property(NULL,NULL,NULL,NULL,NULL);
	device_bus_test_pause_publisher(false);
	check(!ipcbus_kconn_create(65536,&conn)&&
		!ipcbus_kconn_watch(conn,"/kernel/device/kbus-scale-supplier","Consumers",1,&sub)&&
		wait_consumers_watch(conn,SCALE_DEVICES+1),
		"a Consumers watch started after a stalled timeout refreshes and publishes its value");
done:
	device_bus_test_pause_publisher(true);
	ipcbus_ksub_destroy(sub);ipcbus_kconn_destroy(conn);
	free_device(extra);free_device(missing);
	for(unsigned i=0;i<made;i++)free_device(consumers[i]);
	free_device(supplier);
	free(consumers);free(seen);
	device_bus_test_pause_publisher(false);
}

static int resource_remover(void*data){return driver_call_remove(data);}
static int device_prober(void*data){return driver_call_probe(data);}
static int device_unregisterer(void*data){return device_unregister(data);}

static void supplier_race_test(bool firmware){
	device*p=make_device(drv_system,"kbus-race-supplier",0);
	device*c=p?make_device(firmware?drv_system:p,"kbus-race-consumer",0):NULL;
	if(firmware&&p&&c){
		p->of=(of_node){.fdt=&trees[0],.node=of_path_offset(trees[0],"/supplier")};
		c->of=(of_node){.fdt=&trees[0],.node=of_path_offset(trees[0],"/consumer")};
		device_bus_event(p,"change");device_bus_event(c,"change");
	}
	if(!check(p&&c&&!driver_call_probe(p),"start a supplier for dependency reservation races"))goto done;
	completion_init(&probe_entered,"kbus-probe-entered");
	completion_init(&probe_release,"kbus-probe-release");
	held_probe=c;
	device_bus_flush();
	task*worker=task_create_kernel_ex("kbus-consumer-probe",device_prober,c,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker&&!task_start(worker),"start a blocked consumer probe")){
		if(worker)task_free(worker);
		goto done;
	}
	check(!selftest_wait_completion(&probe_entered),"consumer owns supplier before its callback blocks");
	check(call("/kernel/device/kbus-race-supplier","Unbind",NULL)==EBUSY&&
		call("/kernel/device/kbus-race-supplier","Reprobe",NULL)==EBUSY,
		"Unbind and Reprobe refuse a probing consumer");
	check(driver_call_remove(p)==EBUSY&&device_unregister(p)==EBUSY,
		"common remove and unregister enforce the same dependency reservation");
	complete_all(&probe_release);
	int result=-1;
	check(!task_join(worker,&result)&&!result,"consumer completes after its protected supplier use");
	held_probe=NULL;
	check(!call("/kernel/device/kbus-race-consumer","Unbind",NULL),"release the started consumer");
	retained_probe=c;*(int*)c->data=EIO;
	check(call("/kernel/device/kbus-race-consumer","Bind",NULL)==EIO&&c->remove_pending,
		"failed probe retains explicit resource ownership");
	check(call("/kernel/device/kbus-race-supplier","Unbind",NULL)==EBUSY,
		"retained failed consumer also prevents supplier teardown");
	retained_probe=NULL;*(int*)c->data=0;
	check(!call("/kernel/device/kbus-race-consumer","Unbind",NULL),"remove releases failed consumer ownership");
	completion_init(&remove_entered,"kbus-supplier-remove-entered");
	completion_init(&remove_release,"kbus-supplier-remove-release");
	held_device=p;
	worker=task_create_kernel_ex("kbus-supplier-remove",resource_remover,p,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker&&!task_start(worker),"start a blocked supplier teardown")){
		if(worker)task_free(worker);
		goto done;
	}
	check(!selftest_wait_completion(&remove_entered),"supplier reserves teardown before consumer Bind");
	check(call("/kernel/device/kbus-race-consumer","Bind",NULL)==EPROBE_DEFER&&c->status==DEVICE_DEFERRED,
		"teardown reservation prevents a new consumer callback");
	complete_all(&remove_release);
	check(!task_join(worker,&result)&&!result,"supplier teardown drains safely");
	held_device=NULL;
	check(!driver_call_probe(p)&&!driver_call_probe(c),"supplier rebind reopens consumer probe admission");
	if(firmware){
		check(!call("/kernel/device/kbus-race-consumer","Unbind",NULL),"release consumer before supplier unregister");
		completion_reinit(&remove_entered);
		completion_reinit(&remove_release);
		held_device=p;
		if(!check(device_bus_get(p),"pin supplier metadata before unregister"))goto done;
		worker=task_create_kernel_ex("kbus-supplier-unregister",device_unregisterer,p,TASK_PRIORITY_DEFAULT,false);
		if(!check(worker&&!task_start(worker),"unregister supplier while holding its remove callback")){
			if(worker)task_free(worker);
			device_bus_put(p);
			goto done;
		}
		selftest_wait_while(__atomic_load_n(&p->bus_registered,__ATOMIC_ACQUIRE))task_yield();
		check(!__atomic_load_n(&p->bus_registered,__ATOMIC_ACQUIRE)&&
			!p->remove_running&&p->remove_pending,
			"supplier is unpublished while a metadata reader still pins teardown resources");
		check(!device_find_owner_by_node(trees[0],p->of.node),
			"unpublished supplier cannot be reacquired while metadata remains pinned");
		device_bus_put(p);
		check(!selftest_wait_completion(&remove_entered),
			"remove callback starts after metadata readers drain");
		check(call("/kernel/device/kbus-race-consumer","Bind",NULL)==EPROBE_DEFER,
			"unpublished supplier retains its teardown reservation");
		complete_all(&remove_release);
		check(!task_join(worker,&result)&&!result,"unregistered supplier drains before allocation release");
		held_device=NULL;
		if(!result){free(p->data);free(p);p=NULL;}
	}
done:
	held_probe=retained_probe=held_device=NULL;
	free_device(c);free_device(p);
}

static int properties(const char*path,void*buf,size_t size,size_t*len){
	ipcbus_writer w;
	const void*data;
	size_t n;
	int status=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&n);
	if(!r)r=selftest_wait_call(NULL,"/bus","Properties",data,n,buf,size,len,&status,0);
	ipcbus_writer_fini(&w);
	return r?:status<0?-status:0;
}

typedef struct diagnostic_race{of_node nodes[2];bool stop;unsigned probes,errors;}diagnostic_race;

static int diagnostic_probe(device*dev){
	diagnostic_race*r=dev->data;
	unsigned n=__atomic_fetch_add(&r->probes,1,__ATOMIC_RELEASE)&1;
	device_defer_supplier(dev,&r->nodes[n],n?"supplier-b":"supplier-a");
	task_yield();
	return EPROBE_DEFER;
}

static int diagnostic_worker(void*data){
	device*dev=data;
	diagnostic_race*r=dev->data;
	while(!__atomic_load_n(&r->stop,__ATOMIC_ACQUIRE)){
		if(driver_call_probe(dev)!=EPROBE_DEFER)r->errors++;
		task_msleep(1);
	}
	return 0;
}

static bool valid_defer(ipcbus_view reason){
	const char*step=ipcbus_view_string(ipcbus_view_get(reason,"Step"),NULL);
	ipcbus_view supplier=ipcbus_view_get(reason,"Supplier");
	if(!step)return false;
	if(!*step)return ipcbus_view_type(supplier)==IPCBUS_TYPE_NULL;
	const char*property=ipcbus_view_string(ipcbus_view_get(supplier,"Property"),NULL);
	const char*path=ipcbus_view_string(ipcbus_view_get(supplier,"OfPath"),NULL);
	return !strcmp(step,"driver-probe")&&property&&path&&
		((!strcmp(property,"supplier-a")&&!strcmp(path,"/supplier"))||
		 (!strcmp(property,"supplier-b")&&!strcmp(path,"/consumer")));
}

static void diagnostic_race_test(void){
	static const driver drv={.id="kbus-diagnostic",.type=DRIVER_GENERIC,
		.data_size=sizeof(diagnostic_race),.probe=diagnostic_probe};
	device*dev=device_create_by_driver(&drv);
	if(!check(dev!=NULL,"allocate a diagnostic retry fixture"))return;
	strlcpy(dev->id,"kbus-diagnostic",sizeof(dev->id));
	diagnostic_race*r=dev->data;
	r->nodes[0]=(of_node){.fdt=&trees[0],.node=of_path_offset(trees[0],"/supplier")};
	r->nodes[1]=(of_node){.fdt=&trees[1],.node=of_path_offset(trees[1],"/consumer")};
	if(!check(!device_register(drv_system,dev),"register alternating deferred suppliers")){free(dev->data);free(dev);return;}
	device_bus_flush();
	static uint64_t buf[2048];
	size_t len;
	/* Retries can clear the completed reason before every racing read. */
	check(driver_call_probe(dev)==EPROBE_DEFER,"complete a diagnostic probe before retrying");
	int error=ipcbus_kproperty_get("/kernel/device/kbus-diagnostic","DeferReason",buf,sizeof(buf),&len,NULL);
	ipcbus_view reason=ipcbus_view_root(buf,error?0:len,NULL);
	check(!error&&valid_defer(reason)&&
		ipcbus_view_type(ipcbus_view_get(reason,"Supplier"))==IPCBUS_TYPE_MAP,
		"completed deferred probe reports its supplier");
	error=properties("/kernel/device/kbus-diagnostic",buf,sizeof(buf),&len);
	reason=ipcbus_view_get(ipcbus_view_root(buf,error?0:len,NULL),"DeferReason");
	check(!error&&valid_defer(reason)&&
		ipcbus_view_type(ipcbus_view_get(reason,"Supplier"))==IPCBUS_TYPE_MAP,
		"completed deferred probe reports its supplier in Properties");
	unsigned probes=r->probes;
	task*worker=task_create_kernel_ex("kbus-defer-retry",diagnostic_worker,dev,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker&&!task_start(worker),"start concurrent deferred retries")){
		if(worker)task_free(worker);
		free_device(dev);return;
	}
	unsigned reads=0,bulk=0,errors=0,deferred=0;
	unsigned read_errors=0,read_invalid=0,bulk_errors=0,bulk_invalid=0;
	int first_read_error=0,first_bulk_error=0;
	for(unsigned i=0;i<200;i++){
		int error=ipcbus_kproperty_get("/kernel/device/kbus-diagnostic","DeferReason",buf,sizeof(buf),&len,NULL);
		if(error){
			errors++;
			if(!read_errors++)first_read_error=error;
		}else if(!valid_defer(ipcbus_view_root(buf,len,NULL))){
			errors++;
			read_invalid++;
		}else reads++;
		const char*step=error?NULL:ipcbus_view_string(ipcbus_view_get(ipcbus_view_root(buf,len,NULL),"Step"),NULL);
		if(step&&*step)deferred++;
		error=properties("/kernel/device/kbus-diagnostic",buf,sizeof(buf),&len);
		if(error!=EBUSY){
			if(error){
				errors++;
				if(!bulk_errors++)first_bulk_error=error;
			}else if(!valid_defer(ipcbus_view_get(ipcbus_view_root(buf,len,NULL),"DeferReason"))){
				errors++;
				bulk_invalid++;
			}else bulk++;
		}
		task_msleep(1);
	}
	selftest_wait_while(__atomic_load_n(&r->probes,__ATOMIC_ACQUIRE)-probes<2)task_msleep(1);
	__atomic_store_n(&r->stop,true,__ATOMIC_RELEASE);
	check(!task_join(worker,NULL)&&r->probes-probes>1&&!r->errors,"repeated deferred probes complete concurrently");
	if(!reads||!bulk||errors)log_warning(
		"diagnostic race: reads=%u bulk=%u deferred=%u errors=%u "
		"read_errors=%u (first=%d) read_invalid=%u bulk_errors=%u (first=%d) "
		"bulk_invalid=%u probes=%u",reads,bulk,deferred,errors,
		read_errors,first_read_error,read_invalid,bulk_errors,first_bulk_error,bulk_invalid,r->probes);
	check(reads&&bulk&&!errors,"DeferReason and Properties decode coherent local diagnostic snapshots");
	free_device(dev);
}

static void removal_resources_test(void){
	device*dev=make_device(drv_system,"kbus-held-remove",0);
	if(!check(dev!=NULL,"register a resource teardown fixture"))return;
	completion_init(&remove_entered,"kbus-remove-entered");
	completion_init(&remove_release,"kbus-remove-release");
	held_device=dev;
	dev->res=zalloc(sizeof(*dev->res));
	if(!check(dev->res&&!driver_call_probe(dev),"start a fixture with removable resource metadata"))goto done;
	device_bus_flush();
	task*worker=task_create_kernel_ex("kbus-resources",resource_remover,dev,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker&&task_start(worker)==0,"start resource teardown concurrently")){
		if(worker)task_free(worker);
		goto done;
	}
	check(!selftest_wait_completion(&remove_entered),"remove owns resources before the getter runs");
	uint64_t value[64];
	size_t len;
	int r=ipcbus_kproperty_get("/kernel/device/kbus-held-remove","Resources",value,sizeof(value),&len,NULL);
	check(r==EBUSY,"resource reads refuse an active teardown instead of following freed metadata");
	check(properties("/kernel/device/kbus-held-remove",reply,1024*1024,&len)==EBUSY,
		"bulk Properties preserves teardown EBUSY");
	complete_all(&remove_release);
	int result=-1;
	check(!task_join(worker,&result)&&!result,"resource teardown drains before fixture release");
done:
	complete_all(&remove_release);
	held_device=NULL;
	free_device(dev);
}

typedef struct lifetime{
	kobject_bus*bus;
	completion entered,release,removing;
	completion*read_done;
	bool hold,done;
	unsigned reads;
	int read_result;
	int64_t value;
}lifetime;

static int held_get(ipcbus_writer*w,void*data,unsigned id){
	lifetime*t=data;
	(void)id;
	__atomic_add_fetch(&t->reads,1,__ATOMIC_RELAXED);
	if(t->hold){complete(&t->entered);wait_for_completion(&t->release);}
	return ipcbus_write_int(w,42);
}

static int held_call(ipcbus_kcall*call,void*data){
	lifetime*t=data;
	(void)call;
	complete(&t->entered);
	wait_for_completion(&t->release);
	return 0;
}

static int state_get(ipcbus_writer*w,void*data,unsigned id){
	(void)id;
	return ipcbus_write_int(w,((lifetime*)data)->value);
}

static int state_set(void*data,unsigned id,ipcbus_view value){
	(void)id;
	return ipcbus_view_int(value,&((lifetime*)data)->value)?0:EINVAL;
}

static int lifetime_reader(void*data){
	lifetime*t=data;
	uint64_t value[8];
	size_t len;
	t->read_result=ipcbus_kproperty_get("/kernel/kbus-test","Value",value,sizeof(value),&len,NULL);
	if(t->read_done)complete(t->read_done);
	return 0;
}

static int lifetime_caller(void*data){
	lifetime*t=data;
	int status;
	size_t len;
	t->read_result=selftest_wait_call(NULL,"/kernel/kbus-test","Hold",NULL,0,NULL,0,&len,&status,0);
	return 0;
}

static int lifetime_remover(void*data){
	lifetime*t=data;
	complete(&t->removing);
	kobject_bus_unregister(t->bus);
	__atomic_store_n(&t->done,true,__ATOMIC_RELEASE);
	return 0;
}

typedef struct blocked_work{
	work_struct work;
	completion entered,*release;
}blocked_work;

static void hold_system_worker(work_struct*work){
	blocked_work*held=container_of_work(work,blocked_work,work);
	complete(&held->entered);
	wait_for_completion(held->release);
}

typedef struct enumeration{completion done;int result;}enumeration;

static int enumeration_worker(void*data){
	enumeration*t=data;
	uint64_t*buf=malloc(IPCBUS_LIST_PAGE_BYTES);
	size_t len;
	int status=0;
	t->result=buf?selftest_wait_call(NULL,"/bus","ListPage",NULL,0,
		buf,IPCBUS_LIST_PAGE_BYTES,&len,&status,0):ENOMEM;
	if(!t->result&&status<0)t->result=-status;
	free(buf);
	complete(&t->done);
	return 0;
}

static int list_page_for(const char*prefix){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int status=0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");ipcbus_write_string(&w,prefix);
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=selftest_wait_call(NULL,"/bus","ListPage",data,len,reply,
		1024*1024,&reply_len,&status,0);
	ipcbus_writer_fini(&w);
	return r?r:status<0?-status:0;
}

static bool wait_publish_error(int error){
	selftest_wait_loop_state("device bus publication reports the expected error",
		"observed=%d expected=%d",device_bus_test_publish_error(),error){
		if(device_bus_test_publish_error()==error)return true;
		task_msleep(1);
	}
}

static void metadata_failure_tests(void){
	char idle[64]={0},path[IPCBUS_PATH_MAX];
	size_t n;
	device**devices=device_bus_snapshot(&n);
	FOREACH_INITDATA(INITDATA_DRIVER,item){
		const driver*drv=item.data->value;
		if(!drv||!drv->id[0])continue;
		bool used=false;
		for(size_t i=0;i<n;i++)if(!strcmp(devices[i]->driver->id,drv->id))used=true;
		if(!used){strlcpy(idle,drv->id,sizeof(idle));break;}
	}
	device_bus_snapshot_put(devices,n);
	if(!check(idle[0],"select a static driver with no device instance"))return;
	unsigned stages[]={DEVICE_BUS_FAIL_DRIVER,DEVICE_BUS_FAIL_SNAPSHOT,DEVICE_BUS_FAIL_DEVICE};
	for(unsigned i=0;i<ARRAY_SIZE(stages);i++){
		unsigned stage=stages[i];
		const char*id=stage==DEVICE_BUS_FAIL_DRIVER?idle:stage==DEVICE_BUS_FAIL_DEVICE?"kbus-publish-device":"kbus-publish-snapshot";
		device_bus_test_fail_publish(stage,id);
		device*dev=stage==DEVICE_BUS_FAIL_DRIVER?NULL:make_device(drv_system,id,0);
		(void)list_page_for("/kernel");
		check(wait_publish_error(ENOMEM)&&device_bus_test_fault_seen(),"inject a metadata allocation failure");
		int r=list_page_for("/kernel");
		ipcbus_view page=ipcbus_view_root(reply,r?0:reply_len,NULL);
		ipcbus_view issue=ipcbus_view_at(ipcbus_view_get(page,"unavailable"),0);
		int64_t error=0;
		ipcbus_view_int(ipcbus_view_get(issue,"error"),&error);
		const char*where=ipcbus_view_string(ipcbus_view_get(issue,"path"),NULL);
		const char*step=ipcbus_view_string(ipcbus_view_get(issue,"stage"),NULL);
		kobject_bus_path(path,sizeof(path),stage==DEVICE_BUS_FAIL_DRIVER?"/kernel/driver":"/kernel/device",id);
		check(!r&&error==ENOMEM&&where&&step&&ipcbus_view_count(ipcbus_view_get(page,"entries"))&&
			(stage==DEVICE_BUS_FAIL_SNAPSHOT?!strcmp(step,"snapshot"):!strcmp(where,path)),
			"failed metadata remains a diagnosed partial listing with healthy entries");
		check(!list_page_for(path)&&!ipcbus_view_count(ipcbus_view_get(ipcbus_view_root(reply,reply_len,NULL),"entries")),
			"the failed driver or device has not been silently treated as published");
		device_bus_test_resume();
		check(wait_publish_error(0)&&!list_page_for(path)&&
			ipcbus_view_count(ipcbus_view_get(ipcbus_view_root(reply,reply_len,NULL),"entries"))&&
			!ipcbus_view_count(ipcbus_view_get(ipcbus_view_root(reply,reply_len,NULL),"unavailable")),
			"automatic retry restores complete metadata without a device event");
		free_device(dev);
	}
}

static unsigned watch_values(ipcbus_kconn*conn,unsigned have,unsigned need){
	selftest_wait_loop_state("property watches report all expected values","have=%u need=%u",have,need){
		struct ipcbus_recv_ent entries[8];
		uint32_t handles[8];
		size_t n=0,nrelease=0;
		int r=ipcbus_kconn_recv(conn,NULL,0,entries,8,0,&n);
		if(r&&r!=EAGAIN&&r!=ETIMEDOUT)return have;
		for(size_t i=0;!r&&i<n;i++)if(entries[i].handle){
			handles[nrelease++]=entries[i].handle;
			const struct ipcbus_msg_hdr*h=ipcbus_kconn_msg(conn,entries[i].off);
			const char*value=ipcbus_view_string(ipcbus_kconn_value(conn,&entries[i]),NULL);
			if(h&&h->type==IPCBUS_MSG_CHANGED&&h->seq&&value&&*value)have|=1U<<(h->cookie-1);
		}
		ipcbus_kconn_recv(conn,handles,nrelease,NULL,0,0,&n);
		if((have&need)==need)return have;
		task_msleep(1);
	}
}

static void refresh_recovery_tests(void){
	for(unsigned commit=0;commit<2;commit++){
		const char*id=commit?"kbus-commit-retry":"kbus-reader-retry";
		char path[IPCBUS_PATH_MAX];
		kobject_bus_path(path,sizeof(path),"/kernel/device",id);
		completion entered,release,expired;
		completion_init(&entered,"publish-reader-entered");
		completion_init(&release,"publish-reader-release");
		completion_init(&expired,"publish-reader-expired");
		ipcbus_kconn*conn=NULL;
		ipcbus_ksub*name=NULL,*last=NULL;
		device*dev=NULL;
		if(!check(!ipcbus_kconn_create(65536,&conn)&&
			!ipcbus_kconn_watch(conn,path,"Name",1,&name)&&
			!ipcbus_kconn_watch(conn,path,"PowerState",2,&last),"watch a device before its first property refresh"))goto done;
		if(commit)device_bus_test_fail_publish(DEVICE_BUS_FAIL_COMMIT,id);
		else device_bus_test_hold_reader(id,&entered,&release,&expired);
		dev=make_device(drv_system,id,0);
		if(!check(dev!=NULL,"register a device whose initial refresh will fail"))goto done;
		if(commit){
			(void)list_page_for(path);
			selftest_wait_while(!device_bus_test_fault_seen())task_msleep(1);
			unsigned before=watch_values(conn,0,2);
			check(device_bus_test_fault_seen()&&before==2,"native commit failure preserves the pending member while healthy values publish");
			device_bus_test_resume();
			check(watch_values(conn,before,3)==3,"native property publication retries without a new device event");
		}else{
			check(!selftest_wait_completion(&entered)&&!selftest_wait_completion(&expired),
				"the real device publisher times out its first getter");
			complete_all(&release);
			check(watch_values(conn,0,3)==3,"recovered getter and remaining first values reach existing watches automatically");
		}
done:
		complete_all(&release);device_bus_test_resume();
		device_bus_test_hold_reader(NULL,NULL,NULL,NULL);
		ipcbus_ksub_destroy(name);ipcbus_ksub_destroy(last);ipcbus_kconn_destroy(conn);
		free_device(dev);
	}
}

static void remove_during_publish_test(void){
	const char*id="kbus-publish-remove";
	completion getter_entered,getter_release,remove_entered,remove_done,remove_release;
	completion update_entered,update_release,update_done;
	completion_init(&getter_entered,"publish-remove-getter-entered");
	completion_init(&getter_release,"publish-remove-getter-release");
	completion_init(&remove_entered,"publish-remove-entered");
	completion_init(&remove_done,"publish-remove-done");
	completion_init(&remove_release,"publish-remove-release");
	completion_init(&update_entered,"publish-remove-update-entered");
	completion_init(&update_release,"publish-remove-update-release");
	completion_init(&update_done,"publish-remove-update-done");
	device_bus_test_hold_remove(&remove_entered,&remove_done,&remove_release);
	device_bus_test_hold_update(id,&update_entered,&update_release,&update_done);
	device_bus_test_hold_reader(id,&getter_entered,&getter_release,NULL);
	device*dev=make_device(drv_system,id,0);
	if(!check(dev!=NULL,"register a device for removal during publication"))goto done;
	check(!selftest_wait_completion(&getter_entered),
		"publisher enters the production getter before unregister");
	task*worker=task_create_kernel_ex("kbus-publish-remove",device_unregisterer,dev,
		TASK_PRIORITY_DEFAULT,false);
	if(!check(worker&&!task_start(worker),"start unregister during publication")){
		if(worker)task_free(worker);
		goto done;
	}
	complete_all(&getter_release);
	check(!selftest_wait_completion(&update_entered),
		"publisher pauses after its pin before the next property update");
	check(!selftest_wait_completion(&remove_entered),
		"unregister reaches device_bus_remove during the refresh boundary");
	check(wait_for_completion_timeout(&remove_done,100)==ETIMEDOUT,
		"removal waits for the publisher pin before unregistering");
	complete_all(&update_release);
	check(!selftest_wait_completion(&update_done),
		"publisher reacquires the registry lock after the refresh");
	complete_all(&remove_release);
	if(check(!task_join(worker,NULL),"unregister completes after publication releases")){
		device_mem_free_all(dev);free(dev->data);free(dev);dev=NULL;
	}
done:
	complete_all(&getter_release);
	complete_all(&update_release);
	complete_all(&remove_release);
	device_bus_test_hold_reader(NULL,NULL,NULL,NULL);
	device_bus_test_hold_update(NULL,NULL,NULL,NULL);
	device_bus_test_hold_remove(NULL,NULL,NULL);
	if(dev)free_device(dev);
}

static void silent_namespace_test(void){
	ipcbus_kchannel*healthy=NULL;
	if(!check(!ipcbus_kchannel_create("/test/kbus-healthy","Events",&healthy),"publish a healthy object beside a silent namespace"))return;
	silent_namespace=true;
	int r=list_page_for("/test");
	ipcbus_view page=ipcbus_view_root(reply,r?0:reply_len,NULL);
	ipcbus_view unavailable=ipcbus_view_get(page,"unavailable");
	ipcbus_view issue=ipcbus_view_at(unavailable,0);
	int64_t error=0;
	ipcbus_view_int(ipcbus_view_get(issue,"error"),&error);
	const char*path=ipcbus_view_string(ipcbus_view_get(issue,"path"),NULL);
	const char*name=ipcbus_view_string(ipcbus_view_get(issue,"name"),NULL);
	check(!r&&ipcbus_view_count(ipcbus_view_get(page,"entries"))&&
		ipcbus_view_count(unavailable)==1&&error==ETIMEDOUT&&path&&name&&
		!strcmp(path,"/test/kbus-silent/object")&&!strcmp(name,"Ready"),
		"a namespace that never answers is diagnosed while healthy entries remain listed");
	silent_namespace=false;
	check(!list_page_for("/test")&&!ipcbus_view_count(ipcbus_view_get(ipcbus_view_root(reply,reply_len,NULL),"unavailable")),
		"namespace availability recovers after its owner becomes ready");
	ipcbus_kchannel_destroy(healthy);
}

static void prepare_test(void){
	blocked_work held[4];
	completion release;
	completion_init(&release,"kbus-workers-release");
	for(unsigned i=0;i<ARRAY_SIZE(held);i++){
		INIT_WORK(&held[i].work,hold_system_worker);
		completion_init(&held[i].entered,"kbus-worker-held");
		held[i].release=&release;
		queue_work(system_wq,&held[i].work);
	}
	bool occupied=true;
	for(unsigned i=0;i<ARRAY_SIZE(held);i++)
		if(selftest_wait_completion(&held[i].entered))occupied=false;
	check(occupied,"occupy every shared worker before the first device enumeration");
	enumeration t={0};
	completion_init(&t.done,"kbus-enumerated");
	task*reader=task_create_kernel_ex("kbus-enumerate",enumeration_worker,&t,TASK_PRIORITY_DEFAULT,false);
	bool started=reader&&!task_start(reader);
	check(started&&!selftest_wait_completion(&t.done)&&!t.result,
		"initial device namespace preparation progresses without shared workers");
	complete_all(&release);
	for(unsigned i=0;i<ARRAY_SIZE(held);i++)flush_work(&held[i].work);
	if(started)task_join(reader,NULL);
	else if(reader)task_free(reader);
}

static void blocking_reader_test(void){
	static const kobject_bus_property props[]={
		{.name="Value",.type=IPCBUS_TYPE_INTEGER,.get=held_get,.lazy=true},
		{.name="State",.type=IPCBUS_TYPE_INTEGER,.id=1,.get=state_get,.lazy=true},
	};
	static const kobject_bus_desc desc={.properties=props,.nproperties=ARRAY_SIZE(props)};
	lifetime t={0};
	completion done;
	completion_init(&done,"kbus-read-done");
	t.read_done=&done;
	completion_init(&t.entered,"kbus-blocked-reader");
	completion_init(&t.release,"kbus-reader-release");
	completion_init(&t.removing,"kbus-reader-removing");
	t.hold=true;t.value=17;
	ipcbus_kconn*observer=NULL;
	ipcbus_ksub*watch=NULL;
	if(!check(!ipcbus_kconn_create(0,&observer)&&!ipcbus_kconn_subscribe_ex(observer,
		"/kernel/kbus-test",NULL,IPCBUS_REG_PREFIX|IPCBUS_REG_PROPERTY,0,&watch),
		"watch property publication before the owner is ready"))goto done;
	if(!check(!kobject_bus_register("/kernel/kbus-test",&desc,&t,&t.bus),"register a blocking getter fixture"))goto done;
	check(!t.reads,"publishing typed metadata never invokes a silent getter");
	struct ipcbus_recv_ent events[4];
	size_t count=0;
	bool placeholder=false;
	int received=ipcbus_kconn_recv(observer,NULL,0,events,4,0,&count);
	uint32_t release[4];
	size_t released=0;
	for(size_t i=0;i<count;i++){
		if(events[i].type==IPCBUS_MSG_CHANGED)placeholder=true;
		if(events[i].handle)release[released++]=events[i].handle;
	}
	size_t ignored;
	ipcbus_kconn_recv(observer,release,released,NULL,0,0,&ignored);
	check((!received||received==EAGAIN)&&!placeholder,
		"uninitialized properties never announce a placeholder value");
	task*reader=task_create_kernel_ex("kbus-blocked-read",lifetime_reader,&t,TASK_PRIORITY_DEFAULT,false);
	if(!reader||!(reader->signals=signal_state_new())||task_start(reader)){
		check(false,"start blocking property reader");
		if(reader)task_free(reader);
		kobject_bus_unregister(t.bus);
		goto done;
	}
	check(!selftest_wait_completion(&t.entered),"property callback is blocked on its owner");
	lifetime second={0};
	completion other_done;
	completion_init(&other_done,"kbus-second-read-done");
	second.read_done=&other_done;
	task*other=task_create_kernel_ex("kbus-other-read",lifetime_reader,&second,TASK_PRIORITY_DEFAULT,false);
	bool other_started=other&&!task_start(other);
	check(other_started,"start a second client of the blocked property");
	enumeration walk={0};
	completion_init(&walk.done,"kbus-blocked-walk");
	enumeration_worker(&walk);
	check(!walk.result,"metadata enumeration completes while a property getter blocks");
	check(!kobject_bus_update(t.bus,1),"another property can refresh while a getter is silent");
	count=0;
	int64_t initial=0;
	check(!ipcbus_kconn_recv(observer,NULL,0,events,4,0,&count)&&count==1&&
		ipcbus_view_int(ipcbus_kconn_value(observer,&events[0]),&initial)&&initial==17,
		"the first committed value reaches existing property watchers");
	for(size_t i=0;i<count;i++)release[i]=events[i].handle;
	ipcbus_kconn_recv(observer,release,count,NULL,0,0,&ignored);
	signal_send(reader,SIGUSR1,SI_KERNEL,0);
	check(!selftest_wait_completion(&done)&&t.read_result==EINTR,"a signal releases a client while its getter remains blocked");
	if(other_started){
		check(!selftest_wait_completion(&other_done)&&second.read_result==ETIMEDOUT,
			"another client of the blocked getter returns a bounded timeout");
		check(__atomic_load_n(&t.reads,__ATOMIC_ACQUIRE)==1,"concurrent readers share one in-flight getter");
	}
	int listed=list_page_for("/kernel/kbus-test");
	ipcbus_view entries=ipcbus_view_get(ipcbus_view_root(reply,listed?0:reply_len,NULL),"entries");
	bool marked=false,healthy=false;
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		ipcbus_view row=ipcbus_view_at(entries,i);
		const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t error=0;
		ipcbus_view_int(ipcbus_view_get(row,"error"),&error);
		if(name&&!strcmp(name,"Value")&&error==ETIMEDOUT)marked=true;
		if(name&&!strcmp(name,"State")&&!error)healthy=true;
	}
	check(!listed&&marked&&healthy,"listing marks the timed-out property and continues with healthy members");
	task*remover=task_create_kernel_ex("kbus-read-remove",lifetime_remover,&t,TASK_PRIORITY_DEFAULT,false);
	bool removing=remover&&!task_start(remover);
	if(removing){
		wait_for_completion(&t.removing);
		task_msleep(5);
		check(!__atomic_load_n(&t.done,__ATOMIC_ACQUIRE),"owner removal drains a getter after all clients have left");
	}
	complete_all(&t.release);
	task_join(reader,NULL);
	if(other_started)task_join(other,NULL);
	else if(other)task_free(other);
	if(removing)task_join(remover,NULL);
	else{
		if(remover)task_free(remover);
		kobject_bus_unregister(t.bus);
	}
done:
	ipcbus_ksub_destroy(watch);
	ipcbus_kconn_destroy(observer);
}

static void lifetime_tests(void){
	static const kobject_bus_property props[]={
		{.name="Value",.type=IPCBUS_TYPE_INTEGER,.get=held_get},
		{.name="State",.type=IPCBUS_TYPE_INTEGER,.id=1,.get=state_get,.set=state_set},
	};
	static const kobject_bus_method methods[]={{.name="Hold",.call=held_call,.mode=0600}};
	static const kobject_bus_desc desc={.properties=props,.nproperties=ARRAY_SIZE(props),.methods=methods,.nmethods=1};
	for(unsigned method=0;method<2;method++){
		lifetime t={0};
		completion_init(&t.entered,"kbus-entered");
		completion_init(&t.release,"kbus-release");
		completion_init(&t.removing,"kbus-removing");
		if(!check(!kobject_bus_register("/kernel/kbus-test",&desc,&t,&t.bus),"register a typed helper object"))return;
		ipcbus_writer w;
		uint64_t encoded[8];
		const void*data;
		size_t len;
		int32_t status;
		ipcbus_writer_init(&w,encoded,sizeof(encoded));
		ipcbus_write_int(&w,17);
		ipcbus_writer_finish(&w,&data,&len);
		check(!ipcbus_kproperty_write("/kernel/kbus-test","State",data,len,0,&status)&&status>=0&&t.value==17,"typed state writes run the review callback");
		ipcbus_writer_reset(&w);
		ipcbus_write_string(&w,"invalid");
		ipcbus_writer_finish(&w,&data,&len);
		int invalid=ipcbus_kproperty_write("/kernel/kbus-test","State",data,len,0,&status);
		check((invalid==EINVAL||status==-EINVAL)&&t.value==17,"typed properties reject a mismatched value without changing state");
		ipcbus_writer_fini(&w);
		t.hold=true;
		task*reader=task_create_kernel_ex("kbus-read",method?lifetime_caller:lifetime_reader,&t,TASK_PRIORITY_DEFAULT,false);
		task*remover=task_create_kernel_ex("kbus-remove",lifetime_remover,&t,TASK_PRIORITY_DEFAULT,false);
		if(!reader||!remover){
			check(false,"create lifetime race workers");
			if(reader)task_free(reader);
			if(remover)task_free(remover);
			kobject_bus_unregister(t.bus);
			return;
		}
		if(task_start(reader)){task_free(reader);task_free(remover);kobject_bus_unregister(t.bus);return;}
		check(!selftest_wait_completion(&t.entered),"owner callback is active before removal");
		if(task_start(remover)){
			complete_all(&t.release);task_join(reader,NULL);task_free(remover);kobject_bus_unregister(t.bus);return;
		}
		wait_for_completion(&t.removing);
		task_msleep(5);
		check(!__atomic_load_n(&t.done,__ATOMIC_ACQUIRE),"helper teardown waits for an active getter or method");
		complete_all(&t.release);
		int reader_code=-1,remover_code=-1;
		int reader_join=task_join(reader,&reader_code);
		int remover_join=task_join(remover,&remover_code);
		log_debug("kobject bus lifetime iteration %u: joins=%d/%d results=%d/%d callback=%d",
			method,reader_join,remover_join,reader_code,remover_code,t.read_result);
		check(!reader_join&&!remover_join&&!t.read_result,"callbacks drain before owner storage is released");
	}
}

typedef struct link_events{
	uint64_t suppliers,consumers;
	bool supplier_up,supplier_gone,supplier_present,consumer_added,consumer_gone;
	bool suppliers_changed,consumers_changed;
}link_events;

static void receive_links(ipcbus_kconn*conn,link_events*state){
	struct ipcbus_recv_ent ents[16];
	uint32_t handles[16];
	size_t n,release=0;
	for(;;){
		if(ipcbus_kconn_recv(conn,handles,release,ents,ARRAY_SIZE(ents),0,&n)||!n)break;
		release=0;
		for(size_t i=0;i<n;i++){
			if(ents[i].off==IPCBUS_OFF_NONE)continue;
			handles[release++]=ents[i].handle;
			const struct ipcbus_msg_hdr*h=ipcbus_kconn_msg(conn,ents[i].off);
			if(!h)continue;
			ipcbus_view value=ipcbus_kconn_value(conn,&ents[i]);
			if(h->type==IPCBUS_MSG_EVENT){
				const char*name=ipcbus_view_string(value,NULL);
				if(name&&!strcmp(name,"Suppliers"))state->suppliers_changed=true;
				if(name&&!strcmp(name,"Consumers"))state->consumers_changed=true;
			}else if(h->type==IPCBUS_MSG_CHANGED&&h->cookie==1){
				state->suppliers=h->seq;
				for(size_t j=0;j<ipcbus_view_count(value);j++){
					ipcbus_view supplier=ipcbus_view_at(value,j);
					const char*status=ipcbus_view_string(ipcbus_view_get(supplier,"Status"),NULL);
					const char*id=ipcbus_view_string(ipcbus_view_get(supplier,"Id"),NULL);
					if(status&&!strcmp(status,"started"))state->supplier_up=true;
					if(id&&!*id)state->supplier_gone=true;
					if(id&&*id)state->supplier_present=true;
				}
			}else if(h->type==IPCBUS_MSG_CHANGED&&h->cookie==2){
				state->consumers=h->seq;
				if(ipcbus_view_count(value))state->consumer_added=true;
				else state->consumer_gone=true;
			}
		}
	}
}

static void link_watch_test(void){
	device*p=make_device(drv_system,"kbus-watch-supplier",0),*c=NULL;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*subs[4]={0};
	if(!check(p!=NULL,"register a supplier before its consumers"))goto done;
	p->of=(of_node){.fdt=&trees[0],.node=of_path_offset(trees[0],"/supplier")};
	device_bus_event(p,"change");device_bus_flush();
	if(!check(!ipcbus_kconn_create(256*1024,&conn)&&
		!ipcbus_kconn_watch(conn,"/kernel/device/kbus-watch-supplier","Consumers",2,&subs[0])&&
		!ipcbus_kconn_subscribe(conn,"/kernel/device/kbus-watch-supplier","Changed",0,&subs[1]),
		"watch a supplier's reverse dependencies and Changed channel"))goto done;
	link_events state={0};receive_links(conn,&state);
	uint64_t before=state.consumers;
	of_node of={.fdt=&trees[0],.node=of_path_offset(trees[0],"/consumer")};
	c=make_device_node(drv_system,"kbus-watch-consumer",0,&of);
	if(!check(c!=NULL,"register the watched consumer"))goto done;
	device_bus_flush();
	state=(link_events){0};receive_links(conn,&state);
	check(state.consumers>before&&state.consumer_added&&state.consumers_changed,
		"consumer addition advances Consumers watch and emits Changed");
	check(!ipcbus_kconn_watch(conn,"/kernel/device/kbus-watch-consumer","Suppliers",1,&subs[2])&&
		!ipcbus_kconn_subscribe(conn,"/kernel/device/kbus-watch-consumer","Changed",0,&subs[3]),
		"watch supplier identity and state from the consumer");
	receive_links(conn,&state);before=state.suppliers;
	check(!driver_call_probe(p),"change the watched supplier's status");
	device_bus_flush();state=(link_events){0};receive_links(conn,&state);
	check(state.suppliers>before&&state.supplier_up&&state.suppliers_changed,
		"supplier state advances Suppliers watch and emits Changed");
	before=state.suppliers;
	free_device(p);p=NULL;
	device_bus_flush();state=(link_events){0};receive_links(conn,&state);
	check(state.suppliers>before&&state.supplier_gone&&state.suppliers_changed,
		"supplier disappearance publishes the missing identity to existing watches");
	of=(of_node){.fdt=&trees[0],.node=of_path_offset(trees[0],"/supplier")};
	p=make_device_node(drv_system,"kbus-watch-supplier",0,&of);
	if(!check(p!=NULL,"register a replacement supplier"))goto done;
	before=state.suppliers;
	device_bus_flush();state=(link_events){0};receive_links(conn,&state);
	check(state.suppliers>before&&state.supplier_present&&state.suppliers_changed,
		"supplier registration updates existing identity watches");
	before=state.consumers;
	free_device(c);c=NULL;
	device_bus_flush();state=(link_events){0};receive_links(conn,&state);
	check(state.consumers>before&&state.consumer_gone&&state.consumers_changed,
		"consumer removal advances Consumers watch and emits Changed");
done:
	for(unsigned i=0;i<ARRAY_SIZE(subs);i++)ipcbus_ksub_destroy(subs[i]);
	ipcbus_kconn_destroy(conn);
	free_device(c);free_device(p);
}

static void binding_tests(void){
	for(unsigned extended=0;extended<2;extended++){
		fdt tree=tree_storage[extended];
		trees[extended]=tree;
		int r=fdt_create_empty_tree(tree,sizeof(tree_storage[0]));
		int provider=fdt_add_subnode(tree,0,"supplier");
		if(provider<0)r=EINVAL;
		if(!r)r=fdt_setprop_u32(tree,provider,"phandle",1);
		if(!r)r=fdt_setprop_u32(tree,provider,"#clock-cells",1);
		if(!r)r=fdt_setprop_u32(tree,provider,"#interrupt-cells",3);
		int consumer=fdt_add_subnode(tree,0,"consumer");
		if(consumer<0)r=EINVAL;
		fdt32_t clocks[]={cpu_to_fdt32(1),cpu_to_fdt32(7),cpu_to_fdt32(1),cpu_to_fdt32(8)};
		fdt32_t irq[]={cpu_to_fdt32(1),cpu_to_fdt32(0),cpu_to_fdt32(42),cpu_to_fdt32(4)};
		if(!r)r=fdt_setprop(tree,consumer,"clocks",clocks,sizeof(clocks));
		fdt32_t repeated[8];
		memcpy(repeated,irq,sizeof(irq));memcpy(repeated+4,irq,sizeof(irq));
		if(!r&&extended)r=fdt_setprop(tree,consumer,"interrupts-extended",repeated,sizeof(repeated));
		if(!r&&!extended)r=fdt_setprop_u32(tree,consumer,"interrupt-parent",1);
		if(!r&&!extended)r=fdt_setprop(tree,consumer,"interrupts",irq+1,sizeof(irq)-4);
		if(!r)r=fdt_setprop_u32(tree,0,"interrupt-parent",1);
		if(!r&&fdt_add_subnode(tree,0,"noirq")<0)r=EINVAL;
		if(!check(!r,"construct standard and extended firmware IRQ descriptions"))continue;
		device*p=make_device(drv_system,extended?"kbus-supplier-ext":"kbus-supplier",0);
		device*c=make_device(drv_system,extended?"kbus-consumer-ext":"kbus-consumer",0);
		if(!check(p&&c,"register firmware dependency fixtures")){free_device(c);free_device(p);continue;}
		p->of=(of_node){.fdt=&trees[extended],.node=of_path_offset(tree,"/supplier")};
		c->of=(of_node){.fdt=&trees[extended],.node=of_path_offset(tree,"/consumer")};
		device_bus_flush();
		char path[256];
		kobject_bus_path(path,sizeof(path),"/kernel/device",c->id);
		size_t len;
		uint64_t value[256];
		r=ipcbus_kproperty_get(path,"Resources",value,sizeof(value),&len,NULL);
		ipcbus_view resources=ipcbus_view_root(value,r?0:len,NULL);
		ipcbus_view irqs=ipcbus_view_get(resources,"IRQs");
		ipcbus_view cells=ipcbus_view_get(ipcbus_view_at(irqs,0),"Cells");
		int64_t number=0;
		ipcbus_view_int(ipcbus_view_at(cells,1),&number);
		check(!r&&ipcbus_view_count(irqs)==(extended?2:1)&&ipcbus_view_count(cells)==3&&number==42,"both IRQ bindings expose cells without allocating an IRQ mapping");
		r=ipcbus_kproperty_get(path,"Suppliers",value,sizeof(value),&len,NULL);
		ipcbus_view suppliers=ipcbus_view_root(value,r?0:len,NULL);
		bool found=false;
		for(size_t i=0;i<ipcbus_view_count(suppliers);i++){
			const char*id=ipcbus_view_string(ipcbus_view_get(ipcbus_view_at(suppliers,i),"Id"),NULL);
			if(id&&!strcmp(id,p->id))found=true;
		}
		check(!r&&found,"firmware phandles resolve to supplier device ids");
		check(!r&&ipcbus_view_count(suppliers)==2,"one IRQ controller relation is reported per binding");
		device*noirq=make_device(drv_system,extended?"kbus-noirq-ext":"kbus-noirq",0);
		if(check(noirq!=NULL,"register a node inheriting interrupt-parent without IRQ specifiers")){
			noirq->of=(of_node){.fdt=&trees[extended],.node=of_path_offset(tree,"/noirq")};
			device_bus_event(noirq,"change");device_bus_flush();
			kobject_bus_path(path,sizeof(path),"/kernel/device",noirq->id);
			r=ipcbus_kproperty_get(path,"Suppliers",value,sizeof(value),&len,NULL);
			check(!r&&!ipcbus_view_count(ipcbus_view_root(value,r?0:len,NULL)),
				"inherited interrupt-parent alone creates no IRQ supplier");
			check(!driver_call_probe(noirq)&&!driver_call_probe(p)&&!driver_call_remove(p),
				"a node with no IRQ does not block interrupt supplier teardown");
			free_device(noirq);
		}
		free_device(c);free_device(p);
	}
}

static void node_lookup_test(void){
	static uint64_t storage[128];
	static fdt tree;
	static const driver drv={.id="kbus-node",.features.describe_only=true};
	device*placeholder=NULL,*owner=NULL;
	tree=storage;
	if(!check(!fdt_create_empty_tree(tree,sizeof(storage)),"create node lookup tree"))return;
	placeholder=device_create_by_driver(&drv);
	owner=device_create_by_driver(&drv);
	if(!check(placeholder&&owner,"allocate node lookup devices"))goto done;
	strlcpy(placeholder->id,"kbus-node-placeholder",sizeof(placeholder->id));
	strlcpy(owner->id,"kbus-node-owner",sizeof(owner->id));
	placeholder->bus_unbound=placeholder->bus_unmatched=true;
	of_node node={.fdt=&tree,.node=0};
	if(!check(!device_fill_of_node(placeholder,&node)&&!device_fill_of_node(owner,&node)&&
		!device_register(drv_system,placeholder),"register node lookup placeholder"))goto done;
	check(device_find_by_node(tree,0)==placeholder,"node lookup preserves a lone placeholder");
	check(!device_find_owner_by_node(tree,0)&&errno==ENOENT,
		"provider lookup defers while only a descriptive placeholder exists");
	if(!check(!device_register(drv_system,owner),"register owner after placeholder"))goto done;
	check(device_find_by_node(tree,0)==owner,"placeholder never shadows a later owner");
	check(device_find_owner_by_node(tree,0)==owner,"provider lookup finds a later real owner");
	free_device(placeholder);placeholder=NULL;
	placeholder=device_create_by_driver(&drv);
	if(!check(placeholder!=NULL,"allocate a later placeholder"))goto done;
	strlcpy(placeholder->id,"kbus-node-placeholder",sizeof(placeholder->id));
	placeholder->bus_unbound=placeholder->bus_unmatched=true;
	if(!check(!device_fill_of_node(placeholder,&node)&&!device_register(drv_system,placeholder),
		"register placeholder after owner"))goto done;
	check(device_find_by_node(tree,0)==owner,"node lookup keeps an earlier owner");
	check(device_find_owner_by_node(tree,0)==owner,"provider lookup keeps an earlier real owner");
	free_device(owner);owner=NULL;
	check(device_find_by_node(tree,0)==placeholder,"node lookup falls back after owner removal");
	check(!device_find_owner_by_node(tree,0),"owner removal restores consumer deferral");
done:
	if(owner){if(owner->parent)free_device(owner);else free(owner->data),free(owner);}
	if(placeholder){if(placeholder->parent)free_device(placeholder);else free(placeholder->data),free(placeholder);}
	check(!device_find_by_node(tree,0),"node lookup forgets removed devices");
}

static void unmatched_mmio_test(void){
	static uint64_t storage[512];
	static fdt tree;
	static const driver drv={.id="kbus-unmatched",.features.describe_only=true};
	tree=storage;
	int r=fdt_create_empty_tree(tree,sizeof(storage));
	if(!r)r=fdt_setprop_u32(tree,0,"#address-cells",1);
	if(!r)r=fdt_setprop_u32(tree,0,"#size-cells",1);
	int bus=fdt_add_subnode(tree,0,"bus");
	if(bus<0)r=EINVAL;
	if(!r)r=fdt_setprop_u32(tree,bus,"#address-cells",1);
	if(!r)r=fdt_setprop_u32(tree,bus,"#size-cells",1);
	fdt32_t ranges[]={cpu_to_fdt32(0x1000),cpu_to_fdt32(0x20000000),cpu_to_fdt32(0x1000)};
	if(!r)r=fdt_setprop(tree,bus,"ranges",ranges,sizeof(ranges));
	int node=fdt_add_subnode(tree,bus,"unknown@1000");
	if(node<0)r=EINVAL;
	if(!r)r=fdt_setprop_string(tree,node,"compatible","test,unmatched-mmio");
	fdt32_t reg[]={cpu_to_fdt32(0x1000),cpu_to_fdt32(0x100),
		cpu_to_fdt32(0x1800),cpu_to_fdt32(0x80),cpu_to_fdt32(0x3000),cpu_to_fdt32(0x40)};
	if(!r)r=fdt_setprop(tree,node,"reg",reg,sizeof(reg));
	if(!check(!r&&!driver_find_by_node(tree,node,NULL),"construct an unmatched firmware MMIO device"))return;
	device*dev=device_create_by_driver(&drv);
	if(!check(dev!=NULL,"allocate a describe-only unmatched device"))return;
	strlcpy(dev->id,"kbus-unmatched-mmio",sizeof(dev->id));
	dev->bus_unbound=dev->bus_unmatched=true;
	of_node of={.fdt=&tree,.node=node};
	if(!check(!device_fill_of_node(dev,&of)&&!dev->res&&!device_register(drv_system,dev),
		"unmatched registration creates no MMIO mapping")){free(dev);return;}
	device_bus_flush();
	uint64_t*value=reply;
	size_t len;
	r=ipcbus_kproperty_get("/kernel/device/kbus-unmatched-mmio","Resources",value,1024*1024,&len,NULL);
	ipcbus_view mmio=ipcbus_view_get(ipcbus_view_root(value,r?0:len,NULL),"MMIO");
	int64_t base=0,size=0,error=0;
	ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(mmio,0),"Base"),&base);
	ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(mmio,1),"Size"),&size);
	ipcbus_view_int(ipcbus_view_get(ipcbus_view_at(mmio,2),"TranslationError"),&error);
	check(!r&&ipcbus_view_count(mmio)==3&&base==0x20000000&&size==0x80&&!dev->res,
		"unmatched reg tuples are translated and exposed without mapping");
	check(error==ENOENT&&ipcbus_view_type(ipcbus_view_get(ipcbus_view_at(mmio,2),"Base"))==IPCBUS_TYPE_NULL,
		"untranslatable firmware MMIO preserves bus address and reports its errno");
	free_device(dev);
}

#define REPLAY_ITEMS 1024
typedef struct replay_item{
	char name[128];
	const device*dev;
	bool seen;
}replay_item;

typedef struct event_state{
	uint64_t last;
	unsigned stage;
	bool ordered,lost,gap;
	replay_item*items;
	size_t nitems;
}event_state;

/* Devices first, then device nodes, which have no dev. */
static size_t replay_list(replay_item*items){
	size_t count,n=0;
	device**devices=device_bus_snapshot(&count);
	if(!devices||count>REPLAY_ITEMS){
		if(devices)device_bus_snapshot_put(devices,count);
		return 0;
	}
	for(;n<count;n++){
		items[n]=(replay_item){.dev=devices[n]};
		strlcpy(items[n].name,devices[n]->id,sizeof(items[n].name));
	}
	device_bus_snapshot_put(devices,count);
	for(size_t i=0;n<REPLAY_ITEMS;i++,n++){
		items[n]=(replay_item){0};
		if(!devfs_node_name(i,items[n].name,sizeof(items[n].name)))return n;
	}
	return 0;
}

static void replay_seen(event_state*state,const char*subsystem,const char*id){
	if(!subsystem||!id)return;
	bool is_device=!strcmp(subsystem,"device");
	if(!is_device&&strcmp(subsystem,"block")&&strcmp(subsystem,"char"))return;
	for(size_t i=0;i<state->nitems;i++)
		if(!!state->items[i].dev==is_device&&!strcmp(state->items[i].name,id))state->items[i].seen=true;
}

/* Whatever stayed registered across the replay has to be in it. */
static bool replay_covers(const event_state*state,const replay_item*after,size_t count){
	bool covered=state->nitems&&count;
	for(size_t i=0;i<state->nitems;i++){
		const replay_item*item=&state->items[i];
		if(item->seen)continue;
		for(size_t j=0;j<count;j++){
			if(after[j].dev!=item->dev||strcmp(after[j].name,item->name))continue;
			log_error("no add event for %s %s",item->dev?"device":"node",item->name);
			covered=false;
			break;
		}
	}
	return covered;
}

static void receive_events(ipcbus_kconn*conn,event_state*state,const char*id,int timeout_ms){
	struct ipcbus_recv_ent ents[16];
	uint32_t handles[16];
	size_t n=0,release=0;
	for(;;){
		int r=ipcbus_kconn_recv(conn,handles,release,ents,ARRAY_SIZE(ents),timeout_ms,&n);
		if(r||!n)break;
		release=0;
		for(size_t i=0;i<n;i++){
			if(ents[i].type==IPCBUS_MSG_LOST){state->lost=true;continue;}
			if(ents[i].off==IPCBUS_OFF_NONE)continue;
			handles[release++]=ents[i].handle;
			const struct ipcbus_msg_hdr*hdr=ipcbus_kconn_msg(conn,ents[i].off);
			if(!hdr)continue;
			if(hdr->type!=IPCBUS_MSG_EVENT)continue;
			ipcbus_view event=ipcbus_kconn_value(conn,&ents[i]);
			int64_t seq=0;
			ipcbus_view_int(ipcbus_view_get(event,"SEQNUM"),&seq);
			if(state->last&&(uint64_t)seq!=state->last+1)state->gap=true;
			if((uint64_t)seq<=state->last)state->ordered=false;
			state->last=seq;
			const char*action=ipcbus_view_string(ipcbus_view_get(event,"ACTION"),NULL);
			const char*device_id=ipcbus_view_string(ipcbus_view_get(event,"DEVICE"),NULL);
			if(action&&!strcmp(action,"add"))replay_seen(state,
				ipcbus_view_string(ipcbus_view_get(event,"SUBSYSTEM"),NULL),device_id);
			if(id&&action&&device_id&&!strcmp(id,device_id)){
				static const char*const actions[]={"add","bind","unbind","remove"};
				if(state->stage<ARRAY_SIZE(actions)&&!strcmp(action,actions[state->stage]))state->stage++;
			}
		}
	}
}

typedef struct{
	ipcbus_kconn*conn;
	event_state*state;
	bool stop;
}event_drain;

/* A subscriber reads while the replay is sent, the queue holds less than all of it. */
static int drain_events(void*arg){
	event_drain*drain=arg;
	while(!__atomic_load_n(&drain->stop,__ATOMIC_ACQUIRE))receive_events(drain->conn,drain->state,NULL,10);
	receive_events(drain->conn,drain->state,NULL,0);
	return 0;
}

static void event_tests(void){
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*sub=NULL;
	event_state state={.ordered=true};
	if(!check(!ipcbus_kconn_create(256*1024,&conn)&&!ipcbus_kconn_subscribe(conn,"/kernel/uevent","Events",0,&sub),"subscribe to the kernel event channel"))goto done;
	device_bus_flush();
	receive_events(conn,&state,NULL,0);
	device*dev=make_device(drv_system,"kbus-events",0);
	if(!check(dev!=NULL,"register an event fixture"))goto done;
	check(!driver_call_probe(dev),"bind event fixture");
	free_device(dev);
	kernel_uevent_flush();
	receive_events(conn,&state,"kbus-events",0);
	check(state.ordered&&state.stage==4,"events order add, bind, unbind, remove with increasing sequences");
	device_bus_flush();
	uint64_t value[16],before=0,after=0;
	size_t len,remaining=0;
	ipcbus_kproperty_get("/kernel/device/system","Name",value,sizeof(value),&len,&before);
	int triggered=EIO;
	bool whole=false;
	replay_item*items=calloc(2*REPLAY_ITEMS,sizeof(*items));
	if(!check(items!=NULL,"allocate the replay lists"))goto done;
	/* Told LOST, a subscriber asks for the replay again. */
	for(unsigned attempt=0;attempt<4&&!whole;attempt++){
		event_drain drain={.conn=conn,.state=&state};
		state.lost=false;
		state.items=items,state.nitems=replay_list(items);
		task*reader=task_create_kernel_ex("kbus-events-read",drain_events,&drain,TASK_PRIORITY_DEFAULT-1,false);
		if(!reader||task_start(reader)){
			if(reader)task_free(reader);
			break;
		}
		triggered=call("/kernel/uevent","Trigger",NULL);
		kernel_uevent_flush();
		__atomic_store_n(&drain.stop,true,__ATOMIC_RELEASE);
		if(task_join(reader,NULL))break;
		remaining=replay_list(items+REPLAY_ITEMS);
		whole=!state.lost;
	}
	check(!triggered,"Trigger replays existing device additions");
	check(whole&&replay_covers(&state,items+REPLAY_ITEMS,remaining),"coldplug replays every registered device");
	state.items=NULL,state.nitems=0;
	free(items);
	device_bus_flush();
	int r=ipcbus_kproperty_get("/kernel/device/system","Name",value,sizeof(value),&len,&after);
	check(!r&&before==after,"coldplug replay preserves device property versions");
	state.lost=state.gap=false;
	for(unsigned i=0;i<2048;i++)(void)kernel_uevent("change","/kernel/device/drop-test","test","drop-test","",0,NULL,0);
	kernel_uevent_flush();
	receive_events(conn,&state,NULL,0);
	(void)kernel_uevent("change","/kernel/device/drop-test","test","drop-test","",0,NULL,0);
	kernel_uevent_flush();
	receive_events(conn,&state,NULL,0);
	check(state.lost||state.gap,"overflow is visible through LOST or a global sequence gap");
done:
	ipcbus_ksub_destroy(sub);
	ipcbus_kconn_destroy(conn);
}

static void listener_interest_test(void){
	ipcbus_kchannel*channel=NULL;
	ipcbus_kconn*conn=NULL;
	ipcbus_ksub*other=NULL,*properties=NULL,*events=NULL;
	if(!check(!ipcbus_kchannel_create("/test/kbus-interest","Events",&channel)&&
		!ipcbus_kconn_create(0,&conn),"create a channel interest fixture"))goto done;
	bool initial=ipcbus_kchannel_listening(channel);
	check(!ipcbus_kconn_subscribe_ex(conn,"/test/kbus-other",NULL,IPCBUS_REG_PREFIX,0,&other)&&
		ipcbus_kchannel_listening(channel)==initial,"unrelated prefix listeners do not trigger event encoding");
	check(!ipcbus_kconn_subscribe_ex(conn,"/test/kbus-interest",NULL,IPCBUS_REG_PREFIX|IPCBUS_REG_PROPERTY,0,&properties)&&
		ipcbus_kchannel_listening(channel)==initial,"property prefix listeners do not request channel events");
	check(!ipcbus_kconn_subscribe_ex(conn,"/test/kbus-interest",NULL,IPCBUS_REG_PREFIX,0,&events)&&
		ipcbus_kchannel_listening(channel),"a matching event prefix requests event encoding");
	ipcbus_ksub_destroy(events);events=NULL;
	check(ipcbus_kchannel_listening(channel)==initial,"removing the event listener restores the idle channel path");
done:
	ipcbus_ksub_destroy(events);ipcbus_ksub_destroy(properties);ipcbus_ksub_destroy(other);
	ipcbus_kconn_destroy(conn);ipcbus_kchannel_destroy(channel);
}

static int kbus_selftest(void){
	passed=failed=0;
	reply=malloc(1024*1024);
	if(!reply)return ENOMEM;
	metadata_failure_tests();
	prepare_test();
	refresh_recovery_tests();
	remove_during_publish_test();
	silent_namespace_test();
	blocking_reader_test();
	lifetime_tests();
	device_tests();
	removal_resources_test();
	binding_tests();
	supplier_lookup_tests();
	wide_page_tests();
	scale_tests();
	supplier_race_test(false);
	supplier_race_test(true);
	diagnostic_race_test();
	link_watch_test();
	node_lookup_test();
	unmatched_mmio_test();
	listener_interest_test();
	event_tests();
	free(reply);reply=NULL;
	log_info("device bus self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(kbus,"kbus","Kernel object and device bus",kbus_selftest,SELFTEST_DEFAULT);
