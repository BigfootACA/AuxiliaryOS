/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* The device bus as a client sees it: models registered by type, their
 * intervals and IRQs claimed exclusively, and the routes beside them. */

#define TAG "virt-device-bus-test"
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/virt/bus.h>
#include<kernel/virt/device.h>
#include<kernel/ipc/ipcbus.h>
#include "../../ipc/ipcbus/ipcbus-private.h"
#include<kernel/mm/shmem.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<kernel/task/eventfd.h>
#include<kernel/task/task-api.h>
#include<aux/ipcbus-virt.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

#define DEV_APERTURE 0x09000000ULL
#define DEV_RAM_BASE 0x40000000ULL
#define DEV_RAM_SIZE (2ULL<<20)
#define DEV_SPI 32U

static unsigned passed,failed;
static uint64_t request_words[64];
static uint64_t reply_words[256];
static uint64_t value_words[512];
static size_t last_reply_len;

static bool check(bool ok,const char*message){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",message);
	return ok;
}

static bool platform_int(const char*key,int64_t*value){
	size_t len=0;
	if(ipcbus_kproperty_get(VIRT_BUS_ROOT,"Platform",value_words,
		sizeof(value_words),&len,NULL))return false;
	return !ipcbus_view_int(ipcbus_view_get(
		ipcbus_view_root(value_words,len,NULL),key),value);
}

/* A provider may leave the MMIO and interrupt layout to the guest DT. */
static bool platform_gic_dist_size(int64_t*value){
	size_t len=0;
	if(ipcbus_kproperty_get(VIRT_BUS_ROOT,"Platform",value_words,
		sizeof(value_words),&len,NULL))return false;
	ipcbus_view gic=ipcbus_view_get(ipcbus_view_root(value_words,len,NULL),"irqchip");
	return !ipcbus_view_int(ipcbus_view_get(gic,"dist-size"),value);
}

static ipcbus_view reply_view(void){
	return ipcbus_view_root(reply_words,last_reply_len,NULL);
}

/* A minimal model: four bytes of register, counting the writes it sees. */
typedef struct testdev{
	virt_device dev;
	uint32_t reg;
	uint64_t writes;
}testdev;

static int testdev_create(const virt_device_open*open,virt_device**out){
	testdev*td=zalloc(sizeof(*td));
	if(!td)return ENOMEM;
	td->dev.private=td;
	*out=&td->dev;
	(void)open;
	return 0;
}

static void testdev_destroy(virt_device*dev){
	/* The model is embedded in the object that device cleanup frees. */
	(void)dev;
}

static int testdev_mmio(virt_device*dev,virt_mmio_access*access){
	testdev*td=dev->private;
	if(access->address-dev->mmio_base>=4)return ENODEV;
	if(access->width!=4)return EINVAL;
	if(access->write){td->reg=(uint32_t)access->data;td->writes++;}
	else access->data=td->reg;
	return 0;
}

static int testdev_status(virt_device*dev,virt_device_info*info){
	testdev*td=dev->private;
	info->rx_bytes=td->writes*4;
	return 0;
}

static int testdev_reset(virt_device*dev){
	testdev*td=dev->private;
	td->reg=0;
	return 0;
}

static const virt_device_type test_device={
	.name="test-device",
	.create=testdev_create,
	.destroy=testdev_destroy,
	.mmio=testdev_mmio,
	.status=testdev_status,
	.reset=testdev_reset,
};
REGISTER_VIRT_DEVICE(test_device);

typedef struct devvm{
	ipcbus_kconn*conn;
	char path[48];
	file*cap;
}devvm;

static int call(devvm*v,const char*name,int(*extra)(ipcbus_writer*),
	file*const*files,size_t nfiles){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int status=0,r;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	if(extra&&(r=extra(&w))){
		ipcbus_writer_fini(&w);
		return r;
	}
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_files(v->conn,v->path,name,data,len,files,nfiles,
		reply_words,sizeof(reply_words),&last_reply_len,&status,0);
	ipcbus_writer_fini(&w);
	return r?:status;
}

static int call_cap(devvm*v,const char*name,int(*extra)(ipcbus_writer*)){
	file*own[1]={v->cap};
	return call(v,name,extra,own,1);
}

static bool setup(devvm*v,const char*name){
	ipcbus_writer w;
	const void*data;
	const char*path;
	size_t len;
	int status=0;
	memset(v,0,sizeof(*v));
	if(ipcbus_kconn_create(64*1024,&v->conn))return false;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"version");ipcbus_write_int(&w,1);
	ipcbus_write_key(&w,"name");ipcbus_write_string(&w,name);
	ipcbus_write_key(&w,"platform-generation");ipcbus_write_int(&w,1);
	ipcbus_write_map_end(&w);
	if(ipcbus_writer_finish(&w,&data,&len))return false;
	if((status=selftest_wait_call(v->conn,VIRT_BUS_ROOT,"Create",data,len,
		reply_words,sizeof(reply_words),&last_reply_len,&status,0))||status){
		ipcbus_writer_fini(&w);
		return false;
	}
	ipcbus_writer_fini(&w);
	if(!(path=ipcbus_view_string(ipcbus_view_get(reply_view(),"path"),NULL)))
		return false;
	strlcpy(v->path,path,sizeof(v->path));
	if(!(v->cap=virt_bus_test_capability(v->path)))return false;
	{
		file*own[1]={v->cap};
		ipcbus_writer_init(&w,request_words,sizeof(request_words));
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
		ipcbus_write_key(&w,"cpus");ipcbus_write_int(&w,1);
		ipcbus_write_key(&w,"memory-model");ipcbus_write_string(&w,"host");
		ipcbus_write_key(&w,"ram-base");ipcbus_write_int(&w,(int64_t)DEV_RAM_BASE);
		ipcbus_write_key(&w,"ram-size");ipcbus_write_int(&w,(int64_t)DEV_RAM_SIZE);
		ipcbus_write_key(&w,"shared-base");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"shared-size");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"ipa-bits");ipcbus_write_int(&w,40);
		ipcbus_write_map_end(&w);
		if(ipcbus_writer_finish(&w,&data,&len)||
			ipcbus_kconn_call_files(v->conn,v->path,"Configure",data,len,own,1,
				reply_words,sizeof(reply_words),&last_reply_len,&status,0)||status){
			ipcbus_writer_fini(&w);
			return false;
		}
		ipcbus_writer_fini(&w);
	}
	return call_cap(v,"MemoryAllocate",NULL)==0;
}

static void release(devvm*v){
	if(v->cap)file_unref(v->cap);
	if(v->conn)ipcbus_kconn_destroy(v->conn);
	virt_bus_test_flush();
	memset(v,0,sizeof(*v));
}

/* The VM's Devices array, and its first entry. */
static size_t device_count(devvm*v,char*first,size_t first_size){
	static uint64_t words[128];
	size_t len=0,count=0;
	ipcbus_view root;
	if(ipcbus_kproperty_get(v->path,"Devices",words,sizeof(words),&len,NULL))
		return SIZE_MAX;
	root=ipcbus_view_root(words,len,NULL);
	count=ipcbus_view_count(root);
	if(first&&first_size&&count){
		const char*path=ipcbus_view_string(ipcbus_view_at(root,0),NULL);
		if(path)strlcpy(first,path,first_size);
	}
	return count;
}

typedef struct devargs{
	const char*id,*type;
	int64_t base,size,irq,irq_flags;
}devargs;

static devargs pass_args;

static devargs args_default(const char*id){
	return (devargs){.id=id,.type="test-device",.base=(int64_t)DEV_APERTURE,
		.size=0x10000,.irq=DEV_SPI,.irq_flags=4};
}

static int extra_device(ipcbus_writer*w){
	ipcbus_write_key(w,"id");ipcbus_write_string(w,pass_args.id);
	ipcbus_write_key(w,"type");ipcbus_write_string(w,pass_args.type);
	ipcbus_write_key(w,"mmio-base");ipcbus_write_int(w,pass_args.base);
	ipcbus_write_key(w,"mmio-size");ipcbus_write_int(w,pass_args.size);
	ipcbus_write_key(w,"irq");ipcbus_write_int(w,pass_args.irq);
	ipcbus_write_key(w,"irq-flags");ipcbus_write_int(w,pass_args.irq_flags);
	ipcbus_write_key(w,"backend");
	ipcbus_write_map_begin(w);ipcbus_write_map_end(w);
	ipcbus_write_key(w,"options");
	ipcbus_write_map_begin(w);ipcbus_write_map_end(w);
	return 0;
}

static int add_device(devvm*v,const devargs*a,uint64_t*handle,char*path,
	size_t path_size){
	int64_t value;
	const char*name;
	int r;
	pass_args=*a;
	if((r=call_cap(v,"DeviceAdd",extra_device)))return r;
	if(!ipcbus_view_int(ipcbus_view_get(reply_view(),"handle"),&value))
		return EINVAL;
	if(!(name=ipcbus_view_string(ipcbus_view_get(reply_view(),"path"),NULL)))
		return EINVAL;
	if(handle)*handle=(uint64_t)value;
	if(path)strlcpy(path,name,path_size);
	return 0;
}

static uint64_t pass_handle;
static int extra_handle(ipcbus_writer*w){
	ipcbus_write_key(w,"handle");ipcbus_write_int(w,(int64_t)pass_handle);
	return 0;
}

/* Every model the registry knows, and every way to claim a bad interval. */
static void registry_test(void){
	devvm v;
	devargs a;
	uint64_t handle=0;
	char first[80]="";
	int64_t aperture=0,dist=0;
	int r;
	if(!check(setup(&v,"devreg"),"set up the registry VM"))return;
	check(device_count(&v,first,sizeof(first))==0,"a new VM lists no device");
	a=args_default("bogus");
	a.type="no-such-model";
	check(add_device(&v,&a,NULL,NULL,0)==(-ENOTSUP),
		"an unknown model type is refused");
	if(platform_int("mmio-size",&aperture)&&aperture>0){
		a=args_default("outside");
		a.base=(int64_t)DEV_APERTURE+0x02000000;
		check(add_device(&v,&a,NULL,NULL,0)==(-EINVAL),
			"an interval outside the aperture is refused");
	}
	a=args_default("ram");
	a.base=(int64_t)DEV_RAM_BASE;
	check(add_device(&v,&a,NULL,NULL,0)==(-EINVAL),
		"an interval over RAM is refused");
	if(platform_gic_dist_size(&dist)&&dist>0){
		a=args_default("gic");
		a.base=0x08000000;
		check(add_device(&v,&a,NULL,NULL,0)==(-EINVAL),
			"an interval over the irqchip is refused");
	}
	a=args_default("align");
	a.base=(int64_t)DEV_APERTURE+1;
	check(add_device(&v,&a,NULL,NULL,0)==(-EINVAL),
		"an unaligned interval is refused");
	a=args_default("badirq");
	a.irq=1;
	check(add_device(&v,&a,NULL,NULL,0)==(-EINVAL),
		"an IRQ outside the SPI range is refused");
	a=args_default("badflags");
	a.irq_flags=0;
	check(add_device(&v,&a,NULL,NULL,0)==(-EINVAL),
		"a device IRQ must be level-high flags 4");
	a=args_default("dev0");
	virt_bus_test_reset_event_control();
	r=add_device(&v,&a,&handle,first,sizeof(first));
	check(r==0,"a valid model is added");
	check(!virt_bus_test_events_outside_control(),
		"DeviceAdd sends its event under the teardown barrier");
	check(device_count(&v,first,sizeof(first))==1,
		"the VM lists exactly the new device");
	if(r)goto out;
	{
		char id[64]="",type[64]="";
		size_t len=0;
		uint64_t version;
		const char*value;
		int rr=ipcbus_kproperty_get(first,"ID",value_words,sizeof(value_words),
			&len,&version);
		if(rr)log_error("ID read %d path %s",rr,first);
		value=rr?NULL:ipcbus_view_string(ipcbus_view_root(value_words,len,NULL),NULL);
		if(value)strlcpy(id,value,sizeof(id));
		check(!rr&&value!=NULL,"the device publishes its ID");
		rr=ipcbus_kproperty_get(first,"Type",value_words,sizeof(value_words),
			&len,&version);
		if(rr)log_error("Type read %d path %s",rr,first);
		value=rr?NULL:ipcbus_view_string(ipcbus_view_root(value_words,len,NULL),NULL);
		if(value)strlcpy(type,value,sizeof(type));
		check(!rr&&value!=NULL,"the device publishes its type");
		check(!strcmp(id,"dev0")&&!strcmp(type,"test-device"),
			"the device names the request's ID and model type");
	}
	pass_handle=handle;
	check(call_cap(&v,"DeviceStatus",extra_handle)==0&&
		!strcmp(ipcbus_view_string(ipcbus_view_get(reply_view(),"state"),NULL),
			"ready"),"DeviceStatus reports the model ready");
	check(ipcbus_view_type(ipcbus_view_get(reply_view(),"requests"))==
		IPCBUS_TYPE_INTEGER,"DeviceStatus carries its counters");
	a=args_default("dev0");
	a.base=(int64_t)DEV_APERTURE+0x20000;
	check(add_device(&v,&a,NULL,NULL,0)==(-EEXIST),
		"a duplicate device ID is refused");
	a=args_default("devoverlap");
	a.base=(int64_t)DEV_APERTURE+0x1000;
	check(add_device(&v,&a,NULL,NULL,0)==(-EEXIST),
		"an overlapping interval is refused");
	a=args_default("devirq");
	a.base=(int64_t)DEV_APERTURE+0x10000;
	check(add_device(&v,&a,NULL,NULL,0)==(-EEXIST),
		"a device SPI is claimed exclusively");
	/* One access, exactly as the run path hands it over. */
	{
		virt_mmio_access access={.address=DEV_APERTURE,.width=4,.write=true,
			.data=0x11223344};
		check(!virt_bus_test_device_dispatch(v.path,&access),
			"a write inside the model is dispatched");
		access=(virt_mmio_access){.address=DEV_APERTURE,.width=4};
		check(!virt_bus_test_device_dispatch(v.path,&access)&&
			access.data==0x11223344,"the model answers the read");
		access=(virt_mmio_access){.address=DEV_APERTURE+0x30000,.width=4};
		check(virt_bus_test_device_dispatch(v.path,&access)==ENODEV,
			"an access outside every model falls through");
		access=(virt_mmio_access){.address=DEV_APERTURE,.width=2};
		check(virt_bus_test_device_dispatch(v.path,&access)==EINVAL,
			"a bad width inside a claimed interval is refused");
	}
	pass_handle=handle;
	check(call_cap(&v,"DeviceRemove",extra_handle)==0,
		"DeviceRemove releases the model");
	check(device_count(&v,first,sizeof(first))==0,"the VM lists no device again");
	check(call_cap(&v,"DeviceRemove",extra_handle)==(-ENOENT),
		"a second DeviceRemove is ENOENT");
out:
	release(&v);
}

/* The failure injection leaves no model and no half-published object. */
static void failure_test(void){
	devvm v;
	devargs a=args_default("injected");
	if(!check(setup(&v,"devfail"),"set up the injection VM"))return;
	virt_bus_test_fail_create(VIRT_BUS_TEST_FAIL_DEVICE_PROPERTIES);
	check(add_device(&v,&a,NULL,NULL,0)==(-ENOMEM),
		"a failed property publish answers ENOMEM");
	check(device_count(&v,NULL,0)==0,"a failed property publish lists nothing");
	virt_bus_test_fail_create(VIRT_BUS_TEST_FAIL_DEVICE_REPLY);
	check(add_device(&v,&a,NULL,NULL,0)==(-EIO),
		"a failed answer answers EIO");
	check(device_count(&v,NULL,0)==0,"a failed answer lists nothing");
	virt_bus_test_fail_create(VIRT_BUS_TEST_FAIL_NONE);
	check(add_device(&v,&a,NULL,NULL,0)==0,
		"the next add succeeds after the injected failures");
	check(device_count(&v,NULL,0)==1,"exactly one model is listed after recovery");
	release(&v);
}

static int extra_irq_set(ipcbus_writer*w){
	ipcbus_write_key(w,"irq");ipcbus_write_int(w,DEV_SPI);
	ipcbus_write_key(w,"level");ipcbus_write_bool(w,true);
	return 0;
}

static int extra_irq_set_free(ipcbus_writer*w){
	ipcbus_write_key(w,"irq");ipcbus_write_int(w,DEV_SPI+8);
	ipcbus_write_key(w,"level");ipcbus_write_bool(w,false);
	return 0;
}

static uint64_t pass_binding;
static int extra_binding(ipcbus_writer*w){
	ipcbus_write_key(w,"binding");ipcbus_write_int(w,(int64_t)pass_binding);
	return 0;
}

static int bind_irq(devvm*v,file*event,file*state,unsigned irq,
	uint64_t*binding){
	ipcbus_writer w;
	file*own[3]={v->cap,event,state};
	const void*data;
	size_t len;
	int status=0,r;
	int64_t id=0;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	ipcbus_write_key(&w,"irq");ipcbus_write_int(&w,(int64_t)irq);
	ipcbus_write_key(&w,"event");ipcbus_write_fd(&w,1);
	ipcbus_write_key(&w,"state");ipcbus_write_shm(&w,2,0,
		AUX_VIRT_IRQ_STATE_SIZE,true);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_files(v->conn,v->path,"IrqBind",data,len,own,3,
		reply_words,sizeof(reply_words),&last_reply_len,&status,0);
	ipcbus_writer_fini(&w);
	if(r||status)return r?:status;
	if(!ipcbus_view_int(ipcbus_view_get(reply_view(),"binding"),&id))return EINVAL;
	if(binding)*binding=(uint64_t)id;
	return 0;
}

/* IrqSet is exclusive with models; a binding drives its own line record. */
static void irq_test(void){
	devvm v;
	devargs a=args_default("irqdev");
	aux_virt_irq_state*line=NULL;
	shmem_kmapping*map=NULL;
	file*shm=NULL,*event=NULL;
	uint64_t binding=0;
	void*addr=NULL;
	char irq_path[96];
	size_t len=0;
	uint64_t version;
	int64_t error=-1;
	if(!check(setup(&v,"devirqvm"),"set up the IRQ VM"))return;
	check(call_cap(&v,"IrqSet",extra_irq_set_free)==(-ENOTSUP),
		"a provider without a line route answers ENOTSUP");
	if(!check(!shmem_file_create("virt-irq",4096,FILE_READ|FILE_WRITE,&shm)&&
		(shmem_allow_sealing(shm),true)&&
		!shmem_add_seals(shm,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW)&&
		!shmem_kmap(shm,0,4096,true,&map,&addr),"make a line record"))
		goto out;
	line=addr;
	line->version=AUX_VIRT_IRQ_STATE_VERSION;
	line->size=AUX_VIRT_IRQ_STATE_SIZE;
	if(!check((event=eventfd_file_new(0))!=NULL,"make a line counter"))goto out;
	if(!check(!bind_irq(&v,event,shm,DEV_SPI+1,&binding),
		"a free SPI binds to the caller's record"))goto out;
	snprintf(irq_path,sizeof(irq_path),"%s/irq/%016llx",v.path,
		(unsigned long long)binding);
	/* Publish level 1 and ring it: the provider refuses, visibly. */
	__atomic_store_n(&line->level,1,__ATOMIC_RELAXED);
	__atomic_store_n(&line->seq,2,__ATOMIC_RELEASE);
	(void)eventfd_signal(event,1);
	virt_bus_test_flush();
	check(!ipcbus_kproperty_get(irq_path,"Error",value_words,
		sizeof(value_words),&len,&version)&&
		ipcbus_view_int(ipcbus_view_root(value_words,len,NULL),&error)&&
		error==ENOTSUP,"the binding reports the provider's ENOTSUP");
	/* A model's SPI is taken, by the device and by the binding. */
	if(check(!add_device(&v,&a,NULL,NULL,0),"add the IRQ owner")){
		check(call_cap(&v,"IrqSet",extra_irq_set)==(-EEXIST),
			"a model's SPI cannot also be set by hand");
		check(bind_irq(&v,event,shm,DEV_SPI,NULL)==(-EEXIST),
			"a model's SPI cannot also be bound");
	}
	pass_binding=binding;
	check(call_cap(&v,"IrqUnbind",extra_binding)==0,
		"IrqUnbind releases the route");
	check(call_cap(&v,"IrqUnbind",extra_binding)==(-ENOENT),
		"a second IrqUnbind is ENOENT");
out:
	if(map)shmem_kunmap(map);
	if(shm)file_unref(shm);
	if(event)file_unref(event);
	release(&v);
}

static void put_ioevent(ipcbus_writer*w,uint64_t address,uint64_t width,
	const char*match){
	ipcbus_write_key(w,"address");ipcbus_write_int(w,(int64_t)address);
	ipcbus_write_key(w,"width");ipcbus_write_int(w,(int64_t)width);
	ipcbus_write_key(w,"match");
	if(match){ipcbus_write_int(w,(int64_t)strtoull(match,NULL,10));}
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"event");ipcbus_write_fd(w,1);
}

static int extra_ioevent(ipcbus_writer*w){
	put_ioevent(w,DEV_APERTURE+0x10000,4,NULL);
	return 0;
}

static int extra_ioevent_ram(ipcbus_writer*w){
	put_ioevent(w,DEV_RAM_BASE,4,NULL);
	return 0;
}

static int extra_ioevent_width(ipcbus_writer*w){
	put_ioevent(w,DEV_APERTURE+0x10000,3,NULL);
	return 0;
}

static int bind_ioevent(devvm*v,file*event,int(*extra)(ipcbus_writer*),
	uint64_t*binding){
	ipcbus_writer w;
	file*own[2]={v->cap,event};
	const void*data;
	size_t len;
	int status=0,r;
	int64_t id=0;
	ipcbus_writer_init(&w,request_words,sizeof(request_words));
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	extra(&w);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kconn_call_files(v->conn,v->path,"IoEventBind",data,len,own,2,
		reply_words,sizeof(reply_words),&last_reply_len,&status,0);
	ipcbus_writer_fini(&w);
	if(r||status)return r?:status;
	if(!ipcbus_view_int(ipcbus_view_get(reply_view(),"binding"),&id))return EINVAL;
	if(binding)*binding=(uint64_t)id;
	return 0;
}

/* A bound write is a signal and a completed access, never a device. */
static void ioevent_test(void){
	devvm v;
	file*event=NULL;
	uint64_t binding=0;
	const uint64_t address=DEV_APERTURE+0x10000;
	if(!check(setup(&v,"devio"),"set up the ioevent VM"))return;
	if(!check((event=eventfd_file_new(0))!=NULL,
		"make an ioevent counter"))goto out;
	{int rr=bind_ioevent(&v,event,extra_ioevent,&binding);
	if(rr)log_error("ioevent bind %d",rr);
	if(!check(!rr,"IoEventBind answers a binding id"))goto out;}
	check(bind_ioevent(&v,event,extra_ioevent,NULL)==(-EEXIST),
		"an overlapping ioevent is refused");
	check(bind_ioevent(&v,event,extra_ioevent_ram,NULL)==(-EINVAL),
		"an ioevent over RAM is refused");
	check(bind_ioevent(&v,event,extra_ioevent_width,NULL)==(-EINVAL),
		"an ioevent width must be 1,2,4 or 8");
	{
		virt_mmio_access access={.address=address,.width=4,.write=true,
			.data=0xdeadbeef};
		uint64_t value=0;
			check(!virt_bus_test_ioevent_dispatch(v.path,&access),
			"a bound write is answered in the kernel");
		check(!eventfd_take(event,&value)&&value==1,
			"the bound write signals its counter once");
		access=(virt_mmio_access){.address=address,.width=4};
		check(virt_bus_test_ioevent_dispatch(v.path,&access)==ENODEV,
			"a bound read is not a notification");
		access=(virt_mmio_access){.address=address+4,.width=4,.write=true};
		check(virt_bus_test_ioevent_dispatch(v.path,&access)==ENODEV,
			"an unbound address falls through");
	}
	pass_binding=binding;
	check(call_cap(&v,"IoEventUnbind",extra_binding)==0,
		"IoEventUnbind releases the route");
	check(call_cap(&v,"IoEventUnbind",extra_binding)==(-ENOENT),
		"a second IoEventUnbind is ENOENT");
out:
	if(event)file_unref(event);
	release(&v);
}

/* The core entry points of section 4.2 work without an ipcbus request. */
static void core_api_test(void){
	devvm v;
	struct virt_vm*core;
	virt_device_config config;
	virt_device_info info;
	uint64_t handle=0;
	if(!check(setup(&v,"devcore"),"set up the core API VM"))return;
	if(!check((core=virt_bus_test_core(v.path))!=NULL,
		"find the VM's core"))goto out;
	config=(virt_device_config){.vm=core,.id="coredev",.type="test-device",
		.mmio_base=DEV_APERTURE,.mmio_size=0x10000,.irq=DEV_SPI,.irq_flags=4};
	{int rr=virt_device_add(core,&config,&handle);
	if(rr)log_error("core add %d",rr);
	check(!rr,"virt_device_add publishes a model");}
	check(!virt_device_status(core,handle,&info)&&info.state==VIRT_DEVICE_READY&&
		!strcmp(info.type,"test-device"),"virt_device_status reports it");
	check(!virt_devices_quiesce(core),"virt_devices_quiesce walks the models");
	check(!virt_devices_reset(core),"virt_devices_reset walks the models");
	check(!virt_device_remove(core,handle),"virt_device_remove releases it");
	check(virt_device_remove(core,handle)==ENOENT,"a second removal is ENOENT");
	check(device_count(&v,NULL,0)==0,"the VM lists no device again");
out:
	release(&v);
}

typedef struct core_add_race{
	virt_vm*core;
	virt_device_config config;
	int result;
}core_add_race;

static int core_add_race_worker(void*data){
	core_add_race*race=data;
	race->result=virt_device_add(race->core,&race->config,NULL);
	return 0;
}

/* A managed core caller admitted before Destroy must be refused after the
 * teardown barrier, while its owner reference keeps the registry record live. */
static void core_add_destroy_race_test(void){
	devvm v;
	core_add_race race={.result=EINPROGRESS};
	task*worker=NULL;
	if(!check(setup(&v,"devcore-race"),"set up the core teardown VM"))return;
	if(!check((race.core=virt_bus_test_core(v.path))!=NULL,
		"find the teardown VM's core"))goto out;
	virt_vm_ref(race.core);
	race.config=(virt_device_config){.vm=race.core,.id="racing",
		.type="test-device",.mmio_base=DEV_APERTURE,.mmio_size=0x10000,
		.irq=DEV_SPI,.irq_flags=4};
	virt_bus_test_device_add_gate_enable();
	worker=task_create_kernel_ex("virt-device-add-race",
		core_add_race_worker,&race,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker&&task_start(worker)==0,"start the managed DeviceAdd")){
		virt_bus_test_device_add_gate_disable();
		if(worker)task_free(worker);
		virt_vm_unref(race.core);
		goto out;
	}
	check(!virt_bus_test_device_add_gate_wait(),
		"managed DeviceAdd reaches the admission gate");
	check(!call_cap(&v,"Destroy",NULL),
		"Destroy starts while managed DeviceAdd is paused");
	virt_bus_test_flush();
	virt_bus_test_device_add_gate_disable();
	selftest_task_join(worker,NULL);
	check(race.result==ESHUTDOWN,
		"managed DeviceAdd is refused after the teardown barrier");
	virt_vm_unref(race.core);
	worker=NULL;
out:
	if(worker){virt_bus_test_device_add_gate_disable();selftest_task_join(worker,NULL);}
	virt_bus_test_device_add_gate_disable();
	release(&v);
}

static int selftest(void){
	virt_bus_test_scope scope;
	int error,restore;
	virt_bus_test_scope_begin(&scope);
	error = ipcbus_namespace_prepare(VIRT_BUS_ROOT);
	if(error)goto out;
	registry_test();
	failure_test();
	irq_test();
	ioevent_test();
	core_api_test();
	core_add_destroy_race_test();
out:
	virt_bus_test_flush();
	restore=virt_bus_test_scope_end(&scope);
	if(restore){
		check(false,"restore the virtual bus provider and namespace");
		error=restore;
	}
	if(error==ENODEV||error==ENOTSUP)return error;
	log_info("virt device bus self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:error;
}

REGISTER_DRIVER_SELFTEST(virt_device_bus,"virt-device-bus",
	"device registry, intervals, exclusive IRQs and ioevent routes",
	selftest,SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP);
