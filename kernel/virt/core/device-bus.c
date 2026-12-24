/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The device registry behind /kernel/virt: the models a VM holds, their
 * claimed intervals and the dispatch every run consults before an access
 * leaves for user space.
 */

#define TAG "virt-device"
#include"bus-private.h"
#include<kernel/virt/device.h>
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<kernel/time/timer.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

#define GUEST_ACCESS_MAX_NS UINT64_C(1000000)

const virt_device_type*virt_device_type_find(const char*name,size_t len){
	if(!name||!len)return NULL;
	FOREACH_INITDATA(INITDATA_VIRT_DEVICE,item){
		const virt_device_type*type=item.data->value;
		if(type&&type->name&&strlen(type->name)==len&&!strncmp(type->name,name,len))
			return type;
	}
	return NULL;
}

/* Stop holds control while waiting for run completion; MMIO needs its own lock. */
static int device_control_lock(virt_bus_vm *vm, bool checked)
{
	int r = checked ? virt_bus_vm_control_enter(vm) :
			  mutex_lock(&vm->control);
	if (r)
		return r;
	r = mutex_lock(&vm->devices_control);
	if (r)
		mutex_unlock(&vm->control);
	return r;
}

static void device_control_unlock(virt_bus_vm *vm)
{
	mutex_unlock(&vm->devices_control);
	mutex_unlock(&vm->control);
}

static virt_device*find_handle(virt_bus_vm*vm,uint64_t handle){
	for(virt_device*dev=vm->devices;dev;dev=dev->next)
		if(dev->handle==handle)return dev;
	return NULL;
}

static bool device_overlaps(uint64_t base,uint64_t size,
	uint64_t other_base,uint64_t other_size){
	return base<other_base+other_size&&other_base<base+size;
}

static bool claimed(virt_bus_vm*vm,uint64_t base,uint64_t size){
	for(virt_device*dev=vm->devices;dev;dev=dev->next)
		if(device_overlaps(base,size,dev->mmio_base,dev->mmio_size))return true;
	return false;
}

static bool irq_taken(virt_bus_vm*vm,unsigned irq){
	for(virt_device*dev=vm->devices;dev;dev=dev->next)
		if(dev->irq&&dev->irq==irq)return true;
	return false;
}

static const char*state_name(virt_device_state state){
	switch(state){
	case VIRT_DEVICE_CREATED:return "created";
	case VIRT_DEVICE_QUIESCED:return "quiesced";
	case VIRT_DEVICE_FAILED:return "failed";
	case VIRT_DEVICE_READY:return "ready";
	}
	return "failed";
}

/* The published Status map, rewritten from the kernel's own record. */
static void publish_status(virt_bus_vm*vm,virt_device*dev){
	virt_device_info info={
		.type=dev->type->name,
		.state=dev->state,
		.error=dev->error,
		.queues_ready=dev->queues_ready,
		.irq_level=dev->irq_level,
	};
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!dev->props[4])return;
	if(dev->type->status)(void)dev->type->status(dev,&info);
	dev->rx_bytes=info.rx_bytes;
	dev->tx_bytes=info.tx_bytes;
	dev->requests=info.requests;
	dev->errors=info.errors;
	dev->resets=info.resets;
	dev->queues_ready=info.queues_ready;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,dev->type->name);
	ipcbus_write_key(&w,"state");ipcbus_write_string(&w,state_name(info.state));
	ipcbus_write_key(&w,"error");ipcbus_write_int(&w,info.error);
	ipcbus_write_key(&w,"rx-bytes");ipcbus_write_int(&w,(int64_t)info.rx_bytes);
	ipcbus_write_key(&w,"tx-bytes");ipcbus_write_int(&w,(int64_t)info.tx_bytes);
	ipcbus_write_key(&w,"requests");ipcbus_write_int(&w,(int64_t)info.requests);
	ipcbus_write_key(&w,"errors");ipcbus_write_int(&w,(int64_t)info.errors);
	ipcbus_write_key(&w,"resets");ipcbus_write_int(&w,(int64_t)info.resets);
	ipcbus_write_key(&w,"queues-ready");
	ipcbus_write_int(&w,(int64_t)info.queues_ready);
	ipcbus_write_key(&w,"irq-level");ipcbus_write_bool(&w,info.irq_level);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kproperty_set(dev->props[4],data,len);
	ipcbus_writer_fini(&w);
	(void)vm;
}

static int write_property_pair(const char*path,const char*name,const char*first,
	int64_t first_value,const char*second,int64_t second_value,
	ipcbus_kproperty**out){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,first);ipcbus_write_int(&w,first_value);
	ipcbus_write_key(&w,second);ipcbus_write_int(&w,second_value);
	ipcbus_write_map_end(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))
		r=ipcbus_kproperty_create_mode(path,name,IPCBUS_PROP_READONLY,0,data,len,
			NULL,NULL,out);
	ipcbus_writer_fini(&w);
	return r;
}

static int publish_device(virt_bus_vm*vm,virt_device*dev){
	int r;
	snprintf(dev->path,sizeof(dev->path),"%s/devices/d%016llx",vm->path,
		(unsigned long long)dev->handle);
	if((r=virt_bus_create_string_property(dev->path,"ID",0,vm->uid,vm->gid,dev->id,
		&dev->props[0])))return r;
	if((r=virt_bus_create_string_property(dev->path,"Type",0,vm->uid,vm->gid,
		dev->type->name,&dev->props[1])))return r;
	if((r=write_property_pair(dev->path,"MMIO","base",(int64_t)dev->mmio_base,
		"size",(int64_t)dev->mmio_size,&dev->props[2])))return r;
	if((r=write_property_pair(dev->path,"IRQ","number",(int64_t)dev->irq,
		"flags",(int64_t)dev->irq_flags,&dev->props[3])))return r;
	{
		ipcbus_writer w;
		const void*data;
		size_t len;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"type");ipcbus_write_string(&w,dev->type->name);
		ipcbus_write_key(&w,"state");ipcbus_write_string(&w,"created");
		ipcbus_write_key(&w,"error");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"rx-bytes");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"tx-bytes");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"requests");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"errors");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"resets");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"queues-ready");ipcbus_write_int(&w,0);
		ipcbus_write_key(&w,"irq-level");ipcbus_write_bool(&w,false);
		ipcbus_write_map_end(&w);
		if(!(r=ipcbus_writer_finish(&w,&data,&len)))
			r=ipcbus_kproperty_create_mode(dev->path,"Status",IPCBUS_PROP_READONLY,0,
				data,len,NULL,NULL,&dev->props[4]);
		ipcbus_writer_fini(&w);
	}
	if(r)return r;
	for(unsigned i=0;i<5;i++)
		if((r=ipcbus_kproperty_set_perm(dev->props[i],vm->uid,vm->gid,0500,NULL,0)))
			return r;
	return 0;
}

/* The VM's device paths, as the Devices property lists them. */
static void publish_device_list(virt_bus_vm*vm){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!vm->props[VM_PROP_DEVICES])return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_array_begin(&w);
	for(virt_device*dev=vm->devices;dev;dev=dev->next)
		ipcbus_write_string(&w,dev->path);
	ipcbus_write_array_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&len))
		(void)ipcbus_kproperty_set(vm->props[VM_PROP_DEVICES],data,len);
	ipcbus_writer_fini(&w);
}

/* Common checks the frontend and every model share. */
static int open_validate(virt_bus_vm*vm,const virt_device_open*open){
	if(!open->id||!*open->id||strlen(open->id)>=VIRT_DEVICE_ID_MAX)return EINVAL;
	if(open->mmio_size<vm->platform->page_size||
		(open->mmio_base&(vm->platform->page_size-1))||
		(open->mmio_size&(vm->platform->page_size-1)))return EINVAL;
	if(open->mmio_base+open->mmio_size<open->mmio_base)return EINVAL;
	/* A provider may leave the MMIO layout to the guest device tree; then
	 * there is no aperture to place the window in. */
	if(vm->platform->mmio_size&&(open->mmio_base<vm->platform->mmio_base||
		open->mmio_base+open->mmio_size>
			vm->platform->mmio_base+vm->platform->mmio_size))return EINVAL;
	if(device_overlaps(open->mmio_base,open->mmio_size,vm->ram_base,vm->ram_size)||
		device_overlaps(open->mmio_base,open->mmio_size,
			vm->platform->gic.dist_base,vm->platform->gic.dist_size)||
		device_overlaps(open->mmio_base,open->mmio_size,
			vm->platform->gic.redist_base,vm->platform->gic.redist_size))return EINVAL;
	if(open->irq&&(open->irq<vm->platform->spi_first||
		open->irq>=vm->platform->spi_first+vm->platform->spi_count))return EINVAL;
	if(open->irq&&open->irq_flags!=4)return EINVAL;
	for(virt_device*dev=vm->devices;dev;dev=dev->next)
		if(dev->id[0]&&!strcmp(dev->id,open->id))return EEXIST;
	if(claimed(vm,open->mmio_base,open->mmio_size))return EEXIST;
	if(open->irq&&irq_taken(vm,open->irq))return EEXIST;
	return 0;
}

/* Make one model and publish its own objects, without listing it yet. */
static int device_build(virt_bus_vm*vm,const virt_device_open*open,
	const virt_device_type*type,virt_device**out){
	virt_device*dev=NULL;
	uintn_t flags;
	bool busy;
	int r;
	flags=spinlock_lock_irqsave(&vm->lock);
	busy=vm->destroying||vm->destroyed||!vm->allocated||vm->booted;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(busy)return EBUSY;
	if(vm->device_count>=VIRT_DEVICE_MAX)return ENOSPC;
	if((r=open_validate(vm,open)))return r;
	if((r=type->create(open,&dev)))return r;
	dev->type=type;
	dev->core=vm->vm;
	dev->mmio_base=open->mmio_base;
	dev->mmio_size=open->mmio_size;
	dev->irq=open->irq;
	dev->irq_flags=open->irq_flags;
	dev->state=VIRT_DEVICE_READY;
	dev->handle=vm->next_device;
	spinlock_init(&dev->lock);
	memcpy(dev->id,open->id,strlen(open->id)+1);
	if(virt_bus_test_create_failure==VIRT_BUS_TEST_FAIL_DEVICE_PROPERTIES){
		type->destroy(dev);
		free(dev);
		return ENOMEM;
	}
	if((r=publish_device(vm,dev))){
		type->destroy(dev);
		free(dev);
		return r;
	}
	vm->next_device++;
	*out=dev;
	return 0;
}

/* The commit: list it, tell the VM, and only then can a caller see it. */
static void device_link(virt_bus_vm*vm,virt_device*dev){
	/* Sorted, so dispatch is one ordered walk. */
	virt_device**link=&vm->devices;
	while(*link&&(*link)->mmio_base<dev->mmio_base)link=&(*link)->next;
	dev->next=*link;
	*link=dev;
	vm->device_count++;
	publish_device_list(vm);
}

static void device_release(virt_device*dev){
	for(unsigned i=0;i<5;i++)ipcbus_kproperty_destroy(dev->props[i]);
	if(dev->type->quiesce)(void)dev->type->quiesce(dev);
	dev->type->destroy(dev);
	free(dev);
}

int virt_bus_device_add_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","id","type","mmio-base","mmio-size",
		"irq","irq-flags","backend","options"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_writer w;
	const void*data;
	size_t len;
	int64_t base,size,irq,irq_flags;
	const char*id,*type_name;
	size_t id_len,type_len;
	char name[VIRT_DEVICE_ID_MAX];
	file*owner=NULL;
	virt_device*dev=NULL;
	int status,r;
	status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys));
	if(status)return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_string(request,"id",&id,&id_len))||
		(status=virt_bus_request_string(request,"type",&type_name,&type_len))||
		(status=virt_bus_request_int(request,"mmio-base",&base))||
		(status=virt_bus_request_int(request,"mmio-size",&size))||
		(status=virt_bus_request_int(request,"irq",&irq))||
		(status=virt_bus_request_int(request,"irq-flags",&irq_flags)))return -status;
	if(base<0||size<0||irq<0||irq_flags<0||irq>UINT16_MAX)return -EINVAL;
	if(!id_len||id_len>=VIRT_DEVICE_ID_MAX)return -EINVAL;
	memcpy(name,id,id_len);
	name[id_len]=0;
	const virt_device_type*type=virt_device_type_find(type_name,type_len);
	if(!type)return -ENOTSUP;
	r = device_control_lock(vm, true);
	if (r)
		return -r;
	{
		virt_device_open open={
			.vm=vm->vm,
			.id=name,
			.mmio_base=(uint64_t)base,
			.mmio_size=(uint64_t)size,
			.ram_base=vm->ram_base,
			.ram_size=vm->ram_size,
			.irq=(unsigned)irq,
			.irq_flags=(unsigned)irq_flags,
			.request=request,
			.files=ipcbus_kcall_files(call),
			.nfiles=ipcbus_kcall_nfiles(call),
		};
		if((r=device_build(vm,&open,type,&dev))){
			device_control_unlock(vm);
			return -r;
		}
		/* Everything that can fail is done before the model is listed. */
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		ipcbus_write_key(&w,"handle");ipcbus_write_int(&w,(int64_t)dev->handle);
		ipcbus_write_key(&w,"path");ipcbus_write_string(&w,dev->path);
		ipcbus_write_map_end(&w);
		if(virt_bus_test_create_failure==VIRT_BUS_TEST_FAIL_DEVICE_REPLY)r=EIO;
		else if(!(r=ipcbus_writer_finish(&w,&data,&len)))
			r=ipcbus_kcall_reply_stage(call,data,len,NULL,0);
		ipcbus_writer_fini(&w);
		if(r){
			device_release(dev);
			device_control_unlock(vm);
			return -r;
		}
		device_link(vm,dev);
		ipcbus_kcall_reply_commit(call);
	}
	virt_bus_vm_event(vm,"state",0,NULL);
	device_control_unlock(vm);
	return 0;
}

int virt_bus_device_remove_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","handle"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t handle;
	file*owner=NULL;
	virt_device**link;
	virt_device*dev=NULL;
	int status,r;
	status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys));
	if(status)return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_int(request,"handle",&handle)))return -status;
	if(handle<0)return -EINVAL;
	r = device_control_lock(vm, false);
	if (r)
		return -r;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool busy=vm->destroying||vm->destroyed||vm->booted;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(busy){
		device_control_unlock(vm);
		return -EBUSY;
	}
	for(link=&vm->devices;*link;link=&(*link)->next)
		if((*link)->handle==(uint64_t)handle){dev=*link;*link=dev->next;break;}
	if(!dev){
		device_control_unlock(vm);
		return -ENOENT;
	}
	vm->device_count--;
	publish_device_list(vm);
	/* Unpublish, drain, deassert, release, in that order. */
	for(unsigned i=0;i<5;i++)ipcbus_kproperty_destroy(dev->props[i]);
	if(dev->type->quiesce)(void)dev->type->quiesce(dev);
	if(dev->irq)(void)virt_bus_device_irq(dev,false);
	dev->type->destroy(dev);
	free(dev);
	r=virt_bus_reply_empty(call);
	device_control_unlock(vm);
	return r?-r:0;
}

int virt_bus_device_status_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","handle"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_writer w;
	const void*data;
	size_t len;
	int64_t handle;
	file*owner=NULL;
	virt_device*dev;
	int status,r;
	status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys));
	if(status)return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_int(request,"handle",&handle)))return -status;
	if(handle<0)return -EINVAL;
	r = device_control_lock(vm, true);
	if (r)
		return -r;
	if(!(dev=find_handle(vm,(uint64_t)handle))){
		device_control_unlock(vm);
		return -ENOENT;
	}
	virt_device_info info={
		.type=dev->type->name,.state=dev->state,.error=dev->error,
		.queues_ready=dev->queues_ready,.irq_level=dev->irq_level,
	};
	if(dev->type->status)(void)dev->type->status(dev,&info);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"type");ipcbus_write_string(&w,dev->type->name);
	ipcbus_write_key(&w,"state");ipcbus_write_string(&w,state_name(info.state));
	ipcbus_write_key(&w,"error");ipcbus_write_int(&w,info.error);
	ipcbus_write_key(&w,"rx-bytes");ipcbus_write_int(&w,(int64_t)info.rx_bytes);
	ipcbus_write_key(&w,"tx-bytes");ipcbus_write_int(&w,(int64_t)info.tx_bytes);
	ipcbus_write_key(&w,"requests");ipcbus_write_int(&w,(int64_t)info.requests);
	ipcbus_write_key(&w,"errors");ipcbus_write_int(&w,(int64_t)info.errors);
	ipcbus_write_key(&w,"resets");ipcbus_write_int(&w,(int64_t)info.resets);
	ipcbus_write_key(&w,"queues-ready");
	ipcbus_write_int(&w,(int64_t)info.queues_ready);
	ipcbus_write_key(&w,"irq-level");ipcbus_write_bool(&w,info.irq_level);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply(call,data,len);
	ipcbus_writer_fini(&w);
	device_control_unlock(vm);
	return r?-r:0;
}

int virt_bus_device_dispatch(virt_bus_vm*vm,virt_mmio_access*access){
	virt_device*dev;
	int r;
	if(!vm||!access)return EINVAL;
	if (mutex_lock(&vm->devices_control))
		return EBUSY;
	for(dev=vm->devices;dev;dev=dev->next){
		if(access->address<dev->mmio_base||
			access->address-dev->mmio_base>=dev->mmio_size)continue;
		if(access->address+access->width<access->address||
			access->address+access->width>dev->mmio_base+dev->mmio_size)r=EINVAL;
		else{
			dev->requests++;
			r=dev->type->mmio(dev,access);
			if(r==ENODEV)r=EINVAL;
			else if(r)dev->errors++;
		}
		publish_status(vm,dev);
		mutex_unlock(&vm->devices_control);
		return r;
	}
	mutex_unlock(&vm->devices_control);
	return ENODEV;
}

/* The provider routes a guest SPI; a device without one keeps no line. */
int virt_bus_device_irq(virt_device*dev,bool level){
	uint64_t seq;
	if(!dev)return EINVAL;
	seq=__atomic_add_fetch(&dev->level_seq,1,__ATOMIC_ACQ_REL);
	(void)seq;
	if(!dev->irq)return 0;
	int r=dev->route_irq?dev->route_irq(dev->irq_context,dev->irq,level):virt_vm_irq_level(dev->core,dev->irq,level);
	if(r)return r;
	dev->irq_level=level;
	__atomic_store_n(&dev->level_applied,seq,__ATOMIC_RELEASE);
	return 0;
}

int virt_device_irq_set(virt_device*dev,bool level){
	return virt_bus_device_irq(dev,level);
}

void virt_bus_devices_reset(virt_bus_vm*vm){
	if(!vm)return;
	mutex_lock_uninterruptible(&vm->devices_control);
	for(virt_device*dev=vm->devices;dev;dev=dev->next){
		if(dev->type->reset)(void)dev->type->reset(dev);
		dev->resets++;
		dev->state=VIRT_DEVICE_READY;
		publish_status(vm,dev);
	}
	mutex_unlock(&vm->devices_control);
}

void virt_bus_devices_destroy(virt_bus_vm*vm){
	virt_device*dev;
	if(!vm)return;
	mutex_lock_uninterruptible(&vm->devices_control);
	dev=vm->devices;
	vm->devices=NULL;
	vm->device_count=0;
	publish_device_list(vm);
	while(dev){
		virt_device*next=dev->next;
		for(unsigned i=0;i<5;i++)ipcbus_kproperty_destroy(dev->props[i]);
		if(dev->type->quiesce)(void)dev->type->quiesce(dev);
		if(dev->irq)(void)virt_bus_device_irq(dev,false);
		dev->type->destroy(dev);
		free(dev);
		dev=next;
	}
	mutex_unlock(&vm->devices_control);
}

int virt_guest_access_begin(virt_vm*core,virt_guest_access*access){
	if(!core||!access)return EINVAL;
	virt_memory_view*view=virt_vm_memory(core);
	if(!view)return ESHUTDOWN;
	if(!virt_memory_view_valid(view)){
		virt_memory_view_unref(view);
		return EAGAIN;
	}
	access->vm=core;
	access->view=view;
	access->started_ns=timer_read_milliseconds();
	return 0;
}

static int guest_copy(virt_guest_access*access,uint64_t address,void*data,
	size_t size,bool write){
	uint8_t*bytes=data;
	if(!access||!access->view||(!data&&size))return EINVAL;
	if(!size)return 0;
	/* A lease is short: a device copy never spans a scheduling window. */
	if(timer_read_milliseconds()-access->started_ns>GUEST_ACCESS_MAX_NS)
		return ETIMEDOUT;
	while(size){
		uintn_t physical;
		size_t part=MIN(size,(size_t)PAGE_SIZE);
		int r=virt_memory_translate(access->view,address,part,
			write?VIRT_MEMORY_WRITE:VIRT_MEMORY_READ,&physical);
		if(r)return r;
		void*host=(void*)mm_phys_to_virt(physical);
		if(write)memcpy(host,bytes,part);
		else memcpy(bytes,host,part);
		bytes+=part;
		address+=part;
		size-=part;
	}
	return 0;
}

int virt_guest_read(virt_guest_access*access,uint64_t address,void*data,
	size_t size){
	return guest_copy(access,address,data,size,false);
}

int virt_guest_write(virt_guest_access*access,uint64_t address,
	const void*data,size_t size){
	return guest_copy(access,address,(void*)data,size,true);
}

void virt_guest_access_end(virt_guest_access*access){
	if(!access)return;
	if(access->view)virt_memory_view_unref(access->view);
	access->view=NULL;
}

/*
 * The engine-independent entry points of section 4.2: a kernel caller may
 * add, remove or inspect a model without an ipcbus request around it.
 */
static virt_bus_vm*bus_vm_of(virt_vm*core){
	virt_bus_vm*vm=core?virt_vm_owner_ref(core):NULL;
	if(vm&&vm->vm==core)return vm;
	if(vm)virt_bus_vm_put(vm);
	return NULL;
}

int virt_bus_test_device_dispatch(const char*path,
	struct virt_mmio_access*access){
	virt_bus_vm*vm=virt_bus_test_vm(path);
	if(!vm)return ENOENT;
	return virt_bus_device_dispatch(vm,access);
}

int virt_device_add(virt_vm*core,const virt_device_config*config,
	uint64_t*handle){
	virt_bus_vm*vm=bus_vm_of(core);
	const virt_device_type*type;
	virt_device_open open;
	virt_device*dev=NULL;
	char name[VIRT_DEVICE_ID_MAX];
	size_t len;
	int r;
	if(!vm)return EINVAL;
	if(!config||!config->id||!config->type){virt_bus_vm_put(vm);return EINVAL;}
	len=strlen(config->id);
	if(!len||len>=VIRT_DEVICE_ID_MAX){virt_bus_vm_put(vm);return EINVAL;}
	memcpy(name,config->id,len+1);
	if(!(type=virt_device_type_find(config->type,strlen(config->type))))
		goto out_put_unsupported;
	virt_bus_test_device_add_gate();
	r = device_control_lock(vm, true);
	if (r)
		goto out_put;
	open=(virt_device_open){
		.vm=core,
		.id=name,
		.mmio_base=config->mmio_base,
		.mmio_size=config->mmio_size,
		.ram_base=vm->ram_base,
		.ram_size=vm->ram_size,
		.irq=config->irq,
		.irq_flags=config->irq_flags,
		.request=config->request,
		.files=config->files,
		.nfiles=config->nfiles,
	};
	if(!(r=device_build(vm,&open,type,&dev))){
		device_link(vm,dev);
		if(handle)*handle=dev->handle;
		virt_bus_vm_event(vm,"state",0,NULL);
	}
	device_control_unlock(vm);
	virt_bus_vm_put(vm);
	return r;
	out_put_unsupported:
	r=ENOTSUP;
	out_put:
	virt_bus_vm_put(vm);
	return r;
}

int virt_device_remove(virt_vm*core,uint64_t handle){
	virt_bus_vm*vm=bus_vm_of(core);
	virt_device**link;
	virt_device*dev=NULL;
	int r;
	if(!vm)return EINVAL;
	r = device_control_lock(vm, true);
	if (r)
		goto out;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool busy=vm->destroying||vm->destroyed||vm->booted;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(busy)r=EBUSY;
	else{
		for(link=&vm->devices;*link;link=&(*link)->next)
			if((*link)->handle==handle){dev=*link;*link=dev->next;break;}
		if(!dev)r=ENOENT;
		else{
			vm->device_count--;
			publish_device_list(vm);
			device_release(dev);
		}
	}
	device_control_unlock(vm);
	out:
	virt_bus_vm_put(vm);
	return r;
}

int virt_device_status(virt_vm*core,uint64_t handle,virt_device_info*out){
	virt_bus_vm*vm=bus_vm_of(core);
	virt_device*dev;
	int r;
	if(!vm)return EINVAL;
	if(!out){virt_bus_vm_put(vm);return EINVAL;}
	r = device_control_lock(vm, true);
	if (r)
		goto out;
	if(!(dev=find_handle(vm,handle)))r=ENOENT;
	else{
		*out=(virt_device_info){
			.type=dev->type->name,.state=dev->state,.error=dev->error,
			.queues_ready=dev->queues_ready,.irq_level=dev->irq_level,
		};
		if(dev->type->status)(void)dev->type->status(dev,out);
	}
	device_control_unlock(vm);
	out:
	virt_bus_vm_put(vm);
	return r;
}

int virt_device_dispatch(virt_vcpu*vcpu,virt_mmio_access*access){
	virt_bus_vm*vm=bus_vm_of(vcpu?virt_vcpu_vm(vcpu):NULL);
	if(!vm)return EINVAL;
	if(!access){virt_bus_vm_put(vm);return EINVAL;}
	int r=virt_bus_device_dispatch(vm,access);
	virt_bus_vm_put(vm);
	return r;
}

int virt_devices_quiesce(virt_vm*core){
	virt_bus_vm*vm=bus_vm_of(core);
	int r;
	if(!vm)return EINVAL;
	r = device_control_lock(vm, true);
	if (r)
		goto out;
	for(virt_device*dev=vm->devices;dev;dev=dev->next){
		if(dev->type->quiesce)(void)dev->type->quiesce(dev);
		dev->state=VIRT_DEVICE_QUIESCED;
	}
	device_control_unlock(vm);
	out:
	virt_bus_vm_put(vm);
	return r;
}

int virt_devices_reset(virt_vm*core){
	virt_bus_vm*vm=bus_vm_of(core);
	int r;
	if(!vm)return EINVAL;
	if((r=virt_bus_vm_control_enter(vm)))goto out;
	virt_bus_devices_reset(vm);
	mutex_unlock(&vm->control);
	out:
	virt_bus_vm_put(vm);
	return r;
}

int virt_devices_destroy(virt_vm*core){
	virt_bus_vm*vm=bus_vm_of(core);
	int r;
	if(!vm)return EINVAL;
	if((r=virt_bus_vm_control_enter(vm)))goto out;
	virt_bus_devices_destroy(vm);
	mutex_unlock(&vm->control);
	out:
	virt_bus_vm_put(vm);
	return r;
}
