/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The /kernel/virt object tree: the provider's platform snapshot, VM
 * creation and the owner capability every later VM action names.
 *
 * The layout published here comes from the selected provider's
 * registered virt_platform; this file only validates and formats it.
 */

#define TAG "virt-bus"
#include<kernel/ns/capable.h>
#include"bus-private.h"
#include"vm-objects.h"
#include<kernel/virt/bus.h>
#include<kernel/virt/vm.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/mm/shmem.h>
#include<kernel/task/workqueue.h>
#include<kernel/task/sync.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

static mutex virt_bus_lock;
static workqueue*virt_bus_wq;
static bool virt_bus_prepared;
static bool virt_bus_provider_lost,virt_bus_unpreparing;
static int virt_bus_unprepare(void);
static uint64_t virt_bus_next_id;
static const virt_engine*virt_bus_engine;
static virt_engine_info virt_bus_engine_info;
static const virt_platform*virt_bus_platform;
static void*virt_bus_platform_value;
static size_t virt_bus_platform_len;
static virt_bus_vm*virt_bus_vms;
static ipcbus_kchannel*virt_bus_events;
static ipcbus_kproperty*virt_bus_version;
static ipcbus_kproperty*virt_bus_platform_prop;
static ipcbus_kmethod*virt_bus_create_method;
static ipcbus_kmethod*virt_bus_console_method;
unsigned virt_bus_test_create_failure;
/* Live capability files, so a self test can see a leaked or doubled one. */
static unsigned virt_bus_caps_live;
static unsigned virt_bus_events_outside_control;
static completion virt_bus_device_add_entered=
	completion_initiator("virt-device-add-entered");
static completion virt_bus_device_add_release=
	completion_initiator("virt-device-add-release");
static bool virt_bus_device_add_blocked;

static void*virt_bus_owner_ref(void*owner){
	return virt_bus_vm_get(owner);
}

void virt_bus_test_device_add_gate_enable(void){
	completion_reinit(&virt_bus_device_add_entered);
	completion_reinit(&virt_bus_device_add_release);
	__atomic_store_n(&virt_bus_device_add_blocked,true,__ATOMIC_RELEASE);
}

void virt_bus_test_device_add_gate_disable(void){
	__atomic_store_n(&virt_bus_device_add_blocked,false,__ATOMIC_RELEASE);
	complete_all(&virt_bus_device_add_release);
}

int virt_bus_test_device_add_gate_wait(void){
	return wait_for_completion_timeout(&virt_bus_device_add_entered,5000);
}

void virt_bus_test_device_add_gate(void){
	if(!__atomic_load_n(&virt_bus_device_add_blocked,__ATOMIC_ACQUIRE))return;
	complete(&virt_bus_device_add_entered);
	while(__atomic_load_n(&virt_bus_device_add_blocked,__ATOMIC_ACQUIRE))task_yield();
}

const char*virt_bus_state_name(virt_bus_state state){
	switch(state){
	case VIRT_BUS_CONFIGURED:return "configured";
	case VIRT_BUS_READY:return "ready";
	case VIRT_BUS_STARTING:return "starting";
	case VIRT_BUS_RUNNING:return "running";
	case VIRT_BUS_STOPPING:return "stopping";
	case VIRT_BUS_STOPPED:return "stopped";
	case VIRT_BUS_FAILED:return "failed";
	case VIRT_BUS_QUARANTINED:return "quarantined";
	case VIRT_BUS_DESTROYED:return "destroyed";
	}
	return "failed";
}

static int vm_reply_map(ipcbus_kcall*call,ipcbus_writer*w){
	const void*data;
	size_t len;
	int r=ipcbus_writer_finish(w,&data,&len);
	return r?r:ipcbus_kcall_reply(call,data,len);
}

static void wint(ipcbus_writer*w,const char*key,int64_t value){
	ipcbus_write_key(w,key);
	ipcbus_write_int(w,value);
}

static void wstr(ipcbus_writer*w,const char*key,const char*value){
	ipcbus_write_key(w,key);
	ipcbus_write_string(w,value);
}

static void wbool(ipcbus_writer*w,const char*key,bool value){
	ipcbus_write_key(w,key);
	ipcbus_write_bool(w,value);
}

static void wnull(ipcbus_writer*w,const char*key){
	ipcbus_write_key(w,key);
	ipcbus_write_null(w);
}

static int write_string_array(ipcbus_writer*w,const char*const*values,size_t count){
	int r=ipcbus_write_array_begin(w);
	for(size_t i=0;!r&&i<count;i++)r=ipcbus_write_string(w,values[i]);
	if(!r)r=ipcbus_write_array_end(w);
	return r;
}

static int write_int_array(ipcbus_writer*w,const int64_t*values,size_t count){
	int r=ipcbus_write_array_begin(w);
	for(size_t i=0;!r&&i<count;i++)r=ipcbus_write_int(w,values[i]);
	if(!r)r=ipcbus_write_array_end(w);
	return r;
}

static int write_gic(ipcbus_writer*w,const virt_platform_gic*gic){
	int r=ipcbus_write_map_begin(w);
	if(!r){ipcbus_write_key(w,"type");ipcbus_write_string(w,"gic");}
	if(!r){ipcbus_write_key(w,"version");ipcbus_write_int(w,gic->version);}
	if(!r){ipcbus_write_key(w,"dist-base");ipcbus_write_int(w,gic->dist_base);}
	if(!r){ipcbus_write_key(w,"dist-size");ipcbus_write_int(w,gic->dist_size);}
	if(!r){ipcbus_write_key(w,"redist-base");ipcbus_write_int(w,gic->redist_base);}
	if(!r){ipcbus_write_key(w,"redist-size");ipcbus_write_int(w,gic->redist_size);}
	if(!r){ipcbus_write_key(w,"redist-stride");ipcbus_write_int(w,gic->redist_stride);}
	if(!r){ipcbus_write_key(w,"cpuif-base");ipcbus_write_int(w,gic->cpuif_base);}
	if(!r){ipcbus_write_key(w,"cpuif-size");ipcbus_write_int(w,gic->cpuif_size);}
	if(!r)r=ipcbus_write_map_end(w);
	return r;
}

static int write_irq_flags(ipcbus_writer*w){
	/* Level-high, as the DT binding spells IRQ_TYPE_LEVEL_HIGH. */
	int64_t flags[]={4};
	return write_int_array(w,flags,1);
}

static int platform_encode(const virt_platform*p,void**data,size_t*len){
	int64_t timers[VIRT_PLATFORM_TIMERS],timer_flags[VIRT_PLATFORM_TIMERS];
	ipcbus_writer w;
	int r;
	for(unsigned i=0;i<VIRT_PLATFORM_TIMERS;i++){
		timers[i]=p->timer_ppis[i];
		timer_flags[i]=p->timer_flags[i];
	}
	*data=NULL;
	*len=0;
	ipcbus_writer_init(&w,NULL,0);
	r=ipcbus_write_map_begin(&w);
	if(!r)wint(&w,"version",1);
	if(!r)wint(&w,"generation",VM_PLATFORM_GENERATION);
	if(!r)wstr(&w,"provider",p->provider);
	if(!r)wstr(&w,"architecture",p->architecture);
	if(!r)wint(&w,"max-vcpus",p->max_vcpus);
	if(!r)wint(&w,"min-ipa-bits",p->min_ipa_bits);
	if(!r)wint(&w,"max-ipa-bits",p->max_ipa_bits);
	if(!r)wint(&w,"max-memory-size",p->max_memory_size);
	if(!r)wstr(&w,"run-model",p->run_model);
	if(!r)wint(&w,"max-budget-us",p->max_budget_us);
	if(!r){
		ipcbus_write_key(&w,"memory-models");
		r=write_string_array(&w,p->memory_models,p->memory_models_count);
	}
	if(!r)wstr(&w,"default-memory-model",p->default_memory_model);
	if(!r)wint(&w,"page-size",p->page_size);
	if(!r)wint(&w,"allocation-alignment",p->allocation_alignment);
	if(!r)wint(&w,"ram-base-min",p->ram_base_min);
	if(!r)wint(&w,"ram-base-max",p->ram_base_max);
	if(!r)wint(&w,"ram-base-default",p->ram_base_default);
	if(!r)wint(&w,"ram-alignment",p->ram_alignment);
	if(!r)wint(&w,"shared-alignment",p->shared_alignment);
	if(!r)wint(&w,"shared-min-size",p->shared_min_size);
	if(!r)wint(&w,"shared-max-size",p->shared_max_size);
	if(!r)wbool(&w,"strict-shared-dma",p->strict_shared_dma);
	if(!r)wbool(&w,"dma-coherent",p->dma_coherent);
	if(!r){
		ipcbus_write_key(&w,"device-types");
		r=write_string_array(&w,p->device_types,p->device_types_count);
	}
	if(!r)wint(&w,"max-devices",p->max_devices);
	if(!r)wint(&w,"mmio-base",p->mmio_base);
	if(!r)wint(&w,"mmio-size",p->mmio_size);
	if(!r)wint(&w,"mmio-alignment",p->mmio_alignment);
	if(!r){
		ipcbus_write_key(&w,"irqchip");
		r=write_gic(&w,&p->gic);
	}
	if(!r)wint(&w,"spi-first",p->spi_first);
	if(!r)wint(&w,"spi-count",p->spi_count);
	if(!r){
		ipcbus_write_key(&w,"irq-flags");
		r=write_irq_flags(&w);
	}
	if(!r)wstr(&w,"psci-conduit",p->psci_conduit);
	if(!r){
		ipcbus_write_key(&w,"timer-ppis");
		r=write_int_array(&w,timers,VIRT_PLATFORM_TIMERS);
	}
	if(!r){
		ipcbus_write_key(&w,"timer-flags");
		r=write_int_array(&w,timer_flags,VIRT_PLATFORM_TIMERS);
	}
	if(!r)wint(&w,"counter-hz",p->counter_hz);
	if(!r)wstr(&w,"cpu-id-scheme","affinity-linear16");
	if(!r){
		ipcbus_write_key(&w,"boot-formats");
		r=write_string_array(&w,p->boot_formats,p->boot_formats_count);
	}
	if(!r)wint(&w,"image-alignment",p->image_alignment);
	if(!r)wint(&w,"dtb-capacity",p->dtb_capacity);
	if(!r){
		ipcbus_write_key(&w,"features");
		r=write_string_array(&w,p->features,p->features_count);
	}
	if(!r)r=ipcbus_write_map_end(&w);
	if(!r)r=ipcbus_writer_finish(&w,(const void**)data,len);
	if(!r){
		void*copy=malloc(*len);
		if(!copy){
			ipcbus_writer_fini(&w);
			*data=NULL;
			*len=0;
			return ENOMEM;
		}
		memcpy(copy,*data,*len);
		*data=copy;
	}
	ipcbus_writer_fini(&w);
	return r;
}

static int build_string(ipcbus_writer*w,void*value){
	return ipcbus_write_string(w,value);
}

static int build_int(ipcbus_writer*w,void*value){
	return ipcbus_write_int(w,*(int64_t*)value);
}

static int build_null(ipcbus_writer*w,void*value){
	(void)value;
	return ipcbus_write_null(w);
}

/* Publish one readonly property whose value one of the builders above,
 * or a caller's map writer, fills in. */
static int create_property(const char*path,const char*name,mode_t mode,uid_t uid,gid_t gid,
	int(*build)(ipcbus_writer*,void*),void*value,ipcbus_kproperty**out){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	if(!(r=build(&w,value)))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r){
		r=ipcbus_kproperty_create_mode(path,name,IPCBUS_PROP_READONLY,mode,data,len,NULL,NULL,out);
		if(!r)r=ipcbus_kproperty_set_perm(*out,uid,gid,mode,NULL,0);
	}
	ipcbus_writer_fini(&w);
	return r;
}

static int create_string_property(const char*path,const char*name,mode_t mode,uid_t uid,gid_t gid,
	const char*value,ipcbus_kproperty**out){
	return create_property(path,name,mode,uid,gid,build_string,(void*)value,out);
}

static int create_int_property(const char*path,const char*name,mode_t mode,uid_t uid,gid_t gid,
	int64_t value,ipcbus_kproperty**out){
	return create_property(path,name,mode,uid,gid,build_int,&value,out);
}

static int create_null_property(const char*path,const char*name,mode_t mode,uid_t uid,gid_t gid,
	ipcbus_kproperty**out){
	return create_property(path,name,mode,uid,gid,build_null,NULL,out);
}

static int create_map_property(const char*path,const char*name,mode_t mode,uid_t uid,gid_t gid,
	int(*writer)(ipcbus_writer*),ipcbus_kproperty**out){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	if(!(r=writer(&w)))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r){
		r=ipcbus_kproperty_create_mode(path,name,IPCBUS_PROP_READONLY,mode,data,len,NULL,NULL,out);
		if(!r)r=ipcbus_kproperty_set_perm(*out,uid,gid,mode,NULL,0);
	}
	ipcbus_writer_fini(&w);
	return r;
}

static int write_empty_array(ipcbus_writer*w){
	int r=ipcbus_write_array_begin(w);
	if(!r)r=ipcbus_write_array_end(w);
	return r;
}

static void write_counters(ipcbus_writer*w,virt_bus_vm*vm){
	int r=ipcbus_write_map_begin(w);
	if(!r){ipcbus_write_key(w,"runs");ipcbus_write_int(w,(int64_t)vm->runs);}
	if(!r){ipcbus_write_key(w,"mmio-exits");ipcbus_write_int(w,(int64_t)vm->mmio_exits);}
	if(!r){ipcbus_write_key(w,"active-accesses");ipcbus_write_int(w,(int64_t)vm->active_accesses);}
	if(!r)ipcbus_write_map_end(w);
}

/* A new VM has run nothing yet; later updates rewrite the same property. */
static int write_zero_counters(ipcbus_writer*w){
	int r=ipcbus_write_map_begin(w);
	if(!r){ipcbus_write_key(w,"runs");ipcbus_write_int(w,0);}
	if(!r){ipcbus_write_key(w,"mmio-exits");ipcbus_write_int(w,0);}
	if(!r){ipcbus_write_key(w,"active-accesses");ipcbus_write_int(w,0);}
	if(!r)r=ipcbus_write_map_end(w);
	return r;
}

static int set_property_string(ipcbus_kproperty*prop,const char*value){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!prop)return 0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_string(&w,value);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kproperty_set(prop,data,len);
	ipcbus_writer_fini(&w);
	return r;
}

static int set_property_null(ipcbus_kproperty*prop){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!prop)return 0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_null(&w);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kproperty_set(prop,data,len);
	ipcbus_writer_fini(&w);
	return r;
}

static int set_property_int(ipcbus_kproperty*prop,int64_t value){
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	if(!prop)return 0;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,value);
	if(!(r=ipcbus_writer_finish(&w,&data,&len)))r=ipcbus_kproperty_set(prop,data,len);
	ipcbus_writer_fini(&w);
	return r;
}

static void vm_event(virt_bus_vm*vm,const char*kind,int err,const char*device){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!vm->events)return;
	if(!mutex_is_locked(&vm->control))
		__atomic_add_fetch(&virt_bus_events_outside_control,1,__ATOMIC_RELAXED);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	wstr(&w,"kind",kind);
	wstr(&w,"state",virt_bus_state_name(vm->state));
	wint(&w,"generation",vm->generation);
	wint(&w,"errno",err);
	if(device)wstr(&w,"device",device);
	else wnull(&w,"device");
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&len))ipcbus_kchannel_send(vm->events,data,len);
	ipcbus_writer_fini(&w);
}

static void root_event(const char*kind,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t len;
	if(!virt_bus_events)return;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	wstr(&w,"kind",kind);
	wstr(&w,"path",path);
	ipcbus_write_map_end(&w);
	if(!ipcbus_writer_finish(&w,&data,&len))ipcbus_kchannel_send(virt_bus_events,data,len);
	ipcbus_writer_fini(&w);
}

static void vm_publish_state(virt_bus_vm*vm,virt_bus_state state,int err){
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	vm->state=state;
	vm->last_errno=err;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	set_property_string(vm->props[VM_PROP_STATE],virt_bus_state_name(state));
	if(err&&vm->props[VM_PROP_LAST_ERROR]){
		ipcbus_writer w;
		const void*data;
		size_t len;
		ipcbus_writer_init(&w,NULL,0);
		ipcbus_write_map_begin(&w);
		wstr(&w,"stage",vm->last_stage[0]?vm->last_stage:"state");
		wint(&w,"errno",err);
		wstr(&w,"message",vm->last_message[0]?vm->last_message:"error");
		ipcbus_write_map_end(&w);
		if(!ipcbus_writer_finish(&w,&data,&len))ipcbus_kproperty_set(vm->props[VM_PROP_LAST_ERROR],data,len);
		ipcbus_writer_fini(&w);
	}
	vm_event(vm,"state",err,NULL);
}

void virt_bus_vm_put(virt_bus_vm*vm){
	if(!vm||__atomic_sub_fetch(&vm->refs,1,__ATOMIC_ACQ_REL))return;
	if(vm->watch)ipcbus_kwatch_cancel(vm->watch);
	if(vm->vm)virt_vm_unref(vm->vm);
	if(vm->mm)mm_unref(vm->mm);
	free(vm->platform_value);
	free(vm);
}

virt_bus_vm*virt_bus_vm_get(virt_bus_vm*vm){
	if(vm)__atomic_add_fetch(&vm->refs,1,__ATOMIC_RELAXED);
	return vm;
}

static void vm_underlying_release(virt_bus_vm*vm){
	virt_bus_cpus_destroy(vm);
	virt_bus_bindings_destroy(vm);
	virt_bus_devices_destroy(vm);
	if(vm->vm){
		/* Stop new core callers from acquiring the registry owner before the
		 * provider and its owner pointer are released. */
		virt_vm_set_owner(vm->vm,NULL);
		int r=virt_vm_stop(vm->vm);
		if(!r)r=virt_vm_shutdown(vm->vm);
		if(r)log_warning("%s: VM teardown returned %d",vm->path,r);
		virt_vm_unref(vm->vm);
		vm->vm=NULL;
	}
}

static void vm_unpublish(virt_bus_vm*vm,bool keep_method){
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool announced=vm->announced;
	bool remove_namespace;
	vm->announced=false;
	vm->published=false;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(announced)root_event("removed",vm->path);
	for(unsigned i=0;i<VM_METHOD_COUNT;i++){
		if(keep_method){vm->method_live=true;continue;}
		ipcbus_kmethod_destroy(vm->methods[i]);
		vm->methods[i]=NULL;
	}
	for(unsigned i=0;i<VM_PROP_COUNT;i++){
		ipcbus_kproperty_destroy(vm->props[i]);
		vm->props[i]=NULL;
	}
	ipcbus_kchannel_destroy(vm->events);
	vm->events=NULL;
	if(vm->watch){
		ipcbus_kwatch_cancel(vm->watch);
		vm->watch=NULL;
	}
	mutex_lock_uninterruptible(&virt_bus_lock);
	for(virt_bus_vm**link=&virt_bus_vms;*link;link=&(*link)->next)
		if(*link==vm){*link=vm->next;break;}
	vm->next=NULL;
	remove_namespace=virt_bus_provider_lost&&!virt_bus_vms&&
		!__atomic_load_n(&virt_bus_caps_live,__ATOMIC_ACQUIRE);
	mutex_unlock(&virt_bus_lock);
	if(vm->publish_ref){
		vm->publish_ref=false;
		virt_bus_vm_put(vm);
	}
	if(remove_namespace)(void)virt_bus_unprepare();
}

static void virt_bus_cleanup_work(work_struct*work){
	virt_bus_vm*vm=container_of(work,virt_bus_vm,cleanup);
	bool destroyed=virt_bus_vm_begin_destroy(vm);
	vm_underlying_release(vm);
	if(!destroyed)vm_publish_state(vm,VIRT_BUS_DESTROYED,0);
	vm_unpublish(vm,vm->cap_open);
	virt_bus_vm_put(vm);
}

/* Mark the VM dead, then take and release control as a barrier: no method
 * that already holds control is still running once this returns.  Control
 * stays free while the underlying objects are released, because cpu_free
 * joins the vCPU worker and that worker takes control in its dispatch path.
 * Returns the destroyed state seen before this teardown began. */
bool virt_bus_vm_begin_destroy(virt_bus_vm*vm){
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool destroyed=vm->destroyed;
	vm->destroyed=true;
	vm->destroying=false;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	mutex_lock_uninterruptible(&vm->control);
	mutex_unlock(&vm->control);
	return destroyed;
}

/* Admit a method only while the VM is live.  Cleanup marks destroyed before
 * taking control as a barrier, so a method arriving here afterwards must
 * refuse instead of touching objects teardown is about to release. */
int virt_bus_vm_control_enter(virt_bus_vm*vm){
	int r=mutex_lock(&vm->control);
	uintn_t flags;
	bool dead;
	if(r)return r;
	flags=spinlock_lock_irqsave(&vm->lock);
	dead=vm->destroying||vm->destroyed;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(dead){
		mutex_unlock(&vm->control);
		return ESHUTDOWN;
	}
	return 0;
}

static void vm_queue_cleanup(virt_bus_vm*vm){
	virt_bus_vm_get(vm);
	if(!queue_work(virt_bus_wq,&vm->cleanup))virt_bus_vm_put(vm);
}

/* Only a VM that finished Create may be torn down: a close or gone seen
 * during creation is remembered and acted on after publication. */
static void vm_schedule_cleanup(virt_bus_vm*vm){
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool queued=vm->published&&!vm->creating&&!vm->destroying&&!vm->destroyed;
	if(queued)vm->destroying=true;
	else vm->retire=true;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(queued)vm_queue_cleanup(vm);
}

static void virt_bus_gone(uint64_t bus,void*priv){
	(void)bus;
	if(priv)vm_schedule_cleanup(priv);
}

static void vm_destroy_objects(virt_bus_vm*vm){
	for(unsigned i=0;i<VM_METHOD_COUNT;i++){
		ipcbus_kmethod_destroy(vm->methods[i]);
		vm->methods[i]=NULL;
	}
	for(unsigned i=0;i<VM_PROP_COUNT;i++){
		ipcbus_kproperty_destroy(vm->props[i]);
		vm->props[i]=NULL;
	}
	ipcbus_kchannel_destroy(vm->events);
	vm->events=NULL;
	if(vm->watch){
		ipcbus_kwatch_cancel(vm->watch);
		vm->watch=NULL;
	}
}

static int request_keys(ipcbus_view req,const char*const*keys,size_t count);
static int request_int(ipcbus_view req,const char*key,int64_t*out);
static int request_string(ipcbus_view req,const char*key,const char**out,size_t*len);
static int request_bool(ipcbus_view req,const char*key,bool*out);
static virt_bus_vm*vm_from_owner(ipcbus_kcall*call,ipcbus_view req,
	const virt_bus_vm*expected,file**owner,int*status);
static int vm_configure_method(ipcbus_kcall*call,void*priv);
static int vm_memory_allocate_method(ipcbus_kcall*call,void*priv);
static int vm_memory_write_method(ipcbus_kcall*call,void*priv);
static int vm_memory_read_method(ipcbus_kcall*call,void*priv);
static int vm_doorbell_method(ipcbus_kcall*call,void*priv);
static int vm_destroy_method(ipcbus_kcall*call,void*priv);

/*
 * Create installs the VM's objects without letting anyone reach them: no
 * permission is granted until the reply has gone out and creation is
 * committed, so a half-created VM is never usable even by its creator.
 */
#define PUBLISHING_MODE 0000

static int pub_string(virt_bus_vm*vm,const char*name,const char*value,unsigned slot){
	return create_string_property(vm->path,name,PUBLISHING_MODE,0,0,value,&vm->props[slot]);
}

static int pub_int(virt_bus_vm*vm,const char*name,int64_t value,unsigned slot){
	return create_int_property(vm->path,name,PUBLISHING_MODE,0,0,value,&vm->props[slot]);
}

static int pub_null(virt_bus_vm*vm,const char*name,unsigned slot){
	return create_null_property(vm->path,name,PUBLISHING_MODE,0,0,&vm->props[slot]);
}

static int pub_map(virt_bus_vm*vm,const char*name,int(*writer)(ipcbus_writer*),unsigned slot){
	return create_map_property(vm->path,name,PUBLISHING_MODE,0,0,writer,&vm->props[slot]);
}

static int pub_platform(virt_bus_vm*vm){
	return ipcbus_kproperty_create_mode(vm->path,"Platform",IPCBUS_PROP_READONLY,
		PUBLISHING_MODE,vm->platform_value,vm->platform_len,NULL,NULL,
		&vm->props[VM_PROP_PLATFORM]);
}

static int write_devices(ipcbus_writer*w){
	/* A VM starts with no devices and gains them only before Boot. */
	return write_empty_array(w);
}

static int pub_channel(virt_bus_vm*vm){
	return ipcbus_kchannel_create(vm->path,"Events",&vm->events);
}

static int pub_method(virt_bus_vm*vm){
	struct{
		const char*name;
		ipcbus_kmethod_fn fn;
		unsigned slot;
	}methods[]={
		{"Configure",vm_configure_method,VM_METHOD_CONFIGURE},
		{"MemoryAllocate",vm_memory_allocate_method,VM_METHOD_MEMORY_ALLOCATE},
		{"MemoryWrite",vm_memory_write_method,VM_METHOD_MEMORY_WRITE},
		{"MemoryRead",vm_memory_read_method,VM_METHOD_MEMORY_READ},
		{"CreateCPU",virt_bus_cpu_create_method,VM_METHOD_CREATE_CPU},
		{"Boot",virt_bus_boot_method,VM_METHOD_BOOT},
		{"Stop",virt_bus_stop_method,VM_METHOD_STOP},
		{"Reset",virt_bus_reset_method,VM_METHOD_RESET},
		{"Reclaim",virt_bus_reclaim_method,VM_METHOD_RECLAIM},
		{"DeviceAdd",virt_bus_device_add_method,VM_METHOD_DEVICE_ADD},
		{"DeviceRemove",virt_bus_device_remove_method,VM_METHOD_DEVICE_REMOVE},
		{"DeviceStatus",virt_bus_device_status_method,VM_METHOD_DEVICE_STATUS},
		{"IrqSet",virt_bus_irq_set_method,VM_METHOD_IRQ_SET},
		{"IrqBind",virt_bus_irq_bind_method,VM_METHOD_IRQ_BIND},
		{"IrqUnbind",virt_bus_irq_unbind_method,VM_METHOD_IRQ_UNBIND},
		{"IoEventBind",virt_bus_ioevent_bind_method,VM_METHOD_IOEVENT_BIND},
		{"IoEventUnbind",virt_bus_ioevent_unbind_method,VM_METHOD_IOEVENT_UNBIND},
		{"Doorbell",vm_doorbell_method,VM_METHOD_DOORBELL},
		{"Destroy",vm_destroy_method,VM_METHOD_DESTROY},
	};
	for(unsigned i=0;i<ARRAY_SIZE(methods);i++){
		int r=ipcbus_kmethod_create_group(vm->path,methods[i].name,0,0,0,methods[i].fn,vm,
			&vm->methods[methods[i].slot]);
		if(r)return r;
	}
	return 0;
}

/* Hand the finished VM to its creator, once Create has committed it. */
static int vm_publish_permissions(virt_bus_vm*vm){
	int r;
	for(unsigned i=0;i<VM_PROP_COUNT;i++)
		if((r=ipcbus_kproperty_set_perm(vm->props[i],vm->uid,vm->gid,0500,NULL,0)))return r;
	if(virt_bus_test_create_failure==VIRT_BUS_TEST_FAIL_PERMISSIONS)return EIO;
	if((r=ipcbus_kchannel_set_perm(vm->events,vm->uid,vm->gid,0500,NULL,0)))return r;
	for(unsigned i=0;i<VM_METHOD_COUNT;i++)
		if((r=ipcbus_kmethod_set_perm(vm->methods[i],vm->uid,vm->gid,0700,NULL,0)))return r;
	return 0;
}

/* Nothing of a VM that could not be committed stays reachable. */
static void vm_revoke_permissions(virt_bus_vm*vm){
	for(unsigned i=0;i<VM_PROP_COUNT;i++)
		(void)ipcbus_kproperty_set_perm(vm->props[i],0,0,0,NULL,0);
	(void)ipcbus_kchannel_set_perm(vm->events,0,0,0,NULL,0);
	for(unsigned i=0;i<VM_METHOD_COUNT;i++)
		(void)ipcbus_kmethod_set_perm(vm->methods[i],0,0,0,NULL,0);
}

static int vm_publish_objects(virt_bus_vm*vm){
	unsigned step=0;
	int r;
	step++;
	if((r=pub_string(vm,"Name",vm->name,VM_PROP_NAME)))goto fail;
	if(virt_bus_test_create_failure==VIRT_BUS_TEST_FAIL_OBJECTS){r=ENOMEM;goto fail;}
	step++;
	if((r=pub_string(vm,"State",virt_bus_state_name(vm->state),VM_PROP_STATE)))goto fail;
	step++;
	if((r=pub_platform(vm)))goto fail;
	step++;
	if((r=pub_int(vm,"Generation",vm->generation,VM_PROP_GENERATION)))goto fail;
	step++;
	if((r=pub_null(vm,"Memory",VM_PROP_MEMORY)))goto fail;
	step++;
	if((r=pub_int(vm,"CPUs",0,VM_PROP_CPUS)))goto fail;
	step++;
	if((r=pub_map(vm,"Devices",write_devices,VM_PROP_DEVICES)))goto fail;
	step++;
	if((r=pub_null(vm,"LastError",VM_PROP_LAST_ERROR)))goto fail;
	step++;
	if((r=pub_map(vm,"Counters",write_zero_counters,VM_PROP_COUNTERS)))goto fail;
	step++;
	if((r=pub_channel(vm)))goto fail;
	step++;
	if((r=pub_method(vm)))goto fail;
	return 0;
fail:
	log_warning("virt: publishing %s stopped at %u (%d)",vm->path,step,r);
	vm_destroy_objects(vm);
	return r;
}

static int request_keys(ipcbus_view req,const char*const*keys,size_t count){
	if(ipcbus_view_type(req)!=IPCBUS_TYPE_MAP)return EINVAL;
	for(size_t i=0;i<ipcbus_view_count(req);i++){
		const char*key=ipcbus_view_key_at(req,i,NULL);
		bool known=false;
		for(size_t j=0;key&&j<count;j++)if(!strcmp(key,keys[j]))known=true;
		if(!known)return EINVAL;
		/* A repeated key has no single meaning, so refuse it. */
		for(size_t j=0;j<i;j++)
			if(!strcmp(key,ipcbus_view_key_at(req,j,NULL)))return EINVAL;
	}
	return 0;
}

static int request_int(ipcbus_view req,const char*key,int64_t*out){
	ipcbus_view v=ipcbus_view_get(req,key);
	return ipcbus_view_int(v,out)?0:EINVAL;
}

static int request_bool(ipcbus_view req,const char*key,bool*out){
	ipcbus_view v=ipcbus_view_get(req,key);
	return ipcbus_view_bool(v,out)?0:EINVAL;
}

static int request_string(ipcbus_view req,const char*key,const char**out,size_t*len){
	ipcbus_view v=ipcbus_view_get(req,key);
	const char*s=ipcbus_view_string(v,len);
	if(!s)return EINVAL;
	*out=s;
	return 0;
}

static bool valid_vm_name(const char*name,size_t len){
	if(!name||!len||len>=VM_NAME_MAX)return false;
	for(size_t i=0;i<len;i++){
		char c=name[i];
		bool ok=(c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='.'||c=='_'||c=='-';
		if(!ok)return false;
		if(i==0&&(c=='.'||c=='-'))return false;
	}
	return true;
}

/*
 * Resolve the owner capability of this request and confirm it names
 * exactly the VM whose path the call addressed, was made by the creator
 * with the creator's effective credentials, and stays open until the
 * caller drops the reference returned in owner.
 */
static const file_operations virt_bus_cap_ops;

static virt_bus_vm*vm_from_owner(ipcbus_kcall*call,ipcbus_view req,
	const virt_bus_vm*expected,file**owner,int*status){
	ipcbus_view v=ipcbus_view_get(req,"vm");
	file*fo;
	virt_bus_vm*vm;
	uid_t uid;
	gid_t gid;
	*owner=NULL;
	if(ipcbus_view_type(v)!=IPCBUS_TYPE_FD)return *status=EINVAL,NULL;
	if(!(fo=ipcbus_kcall_file(call,v)))return *status=EBADF,NULL;
	if(!fo->ops||fo->ops!=&virt_bus_cap_ops){
		file_unref(fo);
		return *status=EACCES,NULL;
	}
	virt_bus_cap*cap=fo->private;
	if(!cap||cap->vm!=expected){
		file_unref(fo);
		return *status=EACCES,NULL;
	}
	vm=cap->vm;
	ipcbus_kcall_creds(call,&uid,&gid);
	if(uid!=vm->uid||gid!=vm->gid||ipcbus_kcall_mm(call)!=vm->mm){
		file_unref(fo);
		return *status=EACCES,NULL;
	}
	*owner=fo;
	return vm;
}

static int vm_reply_empty(ipcbus_kcall*call){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_map_end(&w);
	r=vm_reply_map(call,&w);
	ipcbus_writer_fini(&w);
	return r;
}

static int write_memory_value(ipcbus_writer*w,const virt_bus_vm*vm){
	int r=ipcbus_write_map_begin(w);
	if(!r){ipcbus_write_key(w,"memory-model");ipcbus_write_string(w,vm->memory_model);}
	if(!r)wint(w,"ram-base",vm->ram_base);
	if(!r)wint(w,"ram-size",vm->ram_size);
	if(!r)wint(w,"shared-base",vm->shared_base);
	if(!r)wint(w,"shared-size",vm->shared_size);
	if(!r)wint(w,"ipa-bits",vm->ipa_bits);
	if(!r)r=ipcbus_write_map_end(w);
	return r;
}

static int vm_publish_memory(virt_bus_vm*vm,bool allocated){
	if(!allocated)return set_property_null(vm->props[VM_PROP_MEMORY]);
	ipcbus_writer w;
	const void*data;
	size_t len;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	if(!(r=write_memory_value(&w,vm)))r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kproperty_set(vm->props[VM_PROP_MEMORY],data,len);
	ipcbus_writer_fini(&w);
	return r;
}

/* Windows take no room when empty; both ends are exclusive. */
static bool ranges_overlap(uint64_t first,uint64_t first_size,uint64_t second,uint64_t second_size){
	if(!first_size||!second_size)return false;
	return first<second+second_size&&second<first+first_size;
}

static bool memory_model_listed(const virt_platform*p,const char*model,size_t len){
	for(size_t i=0;i<p->memory_models_count;i++){
		const char*name=p->memory_models[i];
		if(name&&strlen(name)==len&&!strncmp(name,model,len))return true;
	}
	return false;
}

static int vm_configure_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","cpus","memory-model","ram-base","ram-size",
		"shared-base","shared-size","ipa-bits"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	const char*model;
	size_t model_len;
	int64_t cpus,ram_base,ram_size,shared_base,shared_size,ipa_bits;
	file*owner=NULL;
	int status,r;
	if((status=request_keys(request,keys,ARRAY_SIZE(keys))))return -status;
	if(!vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=request_int(request,"cpus",&cpus))||
		(status=request_int(request,"ram-base",&ram_base))||
		(status=request_int(request,"ram-size",&ram_size))||
		(status=request_int(request,"shared-base",&shared_base))||
		(status=request_int(request,"shared-size",&shared_size))||
		(status=request_int(request,"ipa-bits",&ipa_bits))||
		(status=request_string(request,"memory-model",&model,&model_len)))return -status;
	if(!model_len||model_len>=sizeof(vm->memory_model))return -EINVAL;
	if(cpus<=0||cpus>(int64_t)vm->platform->max_vcpus)return -EINVAL;
	if(ipa_bits<(int64_t)vm->platform->min_ipa_bits||ipa_bits>(int64_t)vm->platform->max_ipa_bits)return -EINVAL;
	if(ram_base<=0||ram_size<=0||shared_base<0||shared_size<0)return -EINVAL;
	if((uint64_t)ram_base<vm->platform->ram_base_min||
		(uint64_t)ram_base>vm->platform->ram_base_max)return -EINVAL;
	if((uint64_t)ram_size>(uint64_t)vm->platform->max_memory_size)return -EINVAL;
	if((uint64_t)ram_base&(vm->platform->ram_alignment-1)||
		(uint64_t)ram_size&(vm->platform->page_size-1))return -EINVAL;
	if((uint64_t)ram_base+(uint64_t)ram_size<(uint64_t)ram_base)return -EINVAL;
	if(ipa_bits<64&&(uint64_t)ram_base+(uint64_t)ram_size>(UINT64_C(1)<<ipa_bits))return -EINVAL;
	if(!memory_model_listed(vm->platform,model,model_len))return -EINVAL;
	if(ranges_overlap((uint64_t)ram_base,(uint64_t)ram_size,
		vm->platform->mmio_base,vm->platform->mmio_size)||
		ranges_overlap((uint64_t)ram_base,(uint64_t)ram_size,
		vm->platform->gic.dist_base,vm->platform->gic.dist_size)||
		ranges_overlap((uint64_t)ram_base,(uint64_t)ram_size,
		vm->platform->gic.redist_base,vm->platform->gic.redist_size))return -EINVAL;
	/* Shared and lent ownership lands with the provider memory work; until
	 * then only fully private HOST memory is truthful. A malformed shared
	 * interval is still refused as such, before any state is applied. */
	if(shared_base||shared_size){
		uint64_t base=(uint64_t)shared_base,bytes=(uint64_t)shared_size;
		if(!bytes||(base&(vm->platform->shared_alignment-1))||
			(bytes&(vm->platform->shared_alignment-1))||
			bytes<vm->platform->shared_min_size||bytes>vm->platform->shared_max_size||
			base+bytes<base||(ipa_bits<64&&base+bytes>(UINT64_C(1)<<ipa_bits))||
			ranges_overlap(base,bytes,(uint64_t)ram_base,(uint64_t)ram_size))return -EINVAL;
		return -ENOTSUP;
	}
	if(model_len!=4||strncmp(model,"host",4))return -ENOTSUP;
	if((r=mutex_lock(&vm->control)))return -r;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool busy=vm->destroying||vm->destroyed||vm->configured||vm->allocated;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(busy){
		mutex_unlock(&vm->control);
		return -EBUSY;
	}
	vm->ram_base=(uint64_t)ram_base;
	vm->ram_size=(uint64_t)ram_size;
	vm->shared_base=(uint64_t)shared_base;
	vm->shared_size=(uint64_t)shared_size;
	vm->ipa_bits=(unsigned)ipa_bits;
	vm->cpu_count=(unsigned)cpus;
	memcpy(vm->memory_model,model,model_len);
	vm->memory_model[model_len]=0;
	vm->configured=true;
	vm->generation++;
	(void)set_property_int(vm->props[VM_PROP_GENERATION],(int64_t)vm->generation);
	vm_event(vm,"state",0,NULL);
	mutex_unlock(&vm->control);
	return 0;
}

/* Undo an allocation whose answer could not be delivered. Quarantine the
 * VM instead when the provider cannot confirm that it released the pages. */
static void vm_release_allocation(virt_bus_vm*vm,int error){
	if(!virt_vm_reclaim_memory(vm->vm)){
		vm->allocated=false;
		(void)vm_publish_memory(vm,false);
		return;
	}
	log_warning("%s: memory release failed (%d), quarantining",vm->path,error);
	vm_publish_state(vm,VIRT_BUS_QUARANTINED,error);
}

static int vm_memory_allocate_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	file*owner=NULL;
	int status,r;
	if((status=request_keys(request,keys,ARRAY_SIZE(keys))))return -status;
	if(!vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((r=mutex_lock(&vm->control)))return -r;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool usable=!vm->destroying&&!vm->destroyed;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(!usable)r=ESHUTDOWN;
	else if(!vm->configured||vm->allocated)r=EBUSY;
	else if((r=virt_vm_alloc_memory(vm->vm,vm->ram_size))){ }
	else{
		vm->allocated=true;
		if((r=vm_publish_memory(vm,true)))vm_release_allocation(vm,r);
	}
	mutex_unlock(&vm->control);
	if(r)return -r;
	ipcbus_writer w;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"shared");
	ipcbus_write_null(&w);
	ipcbus_write_map_end(&w);
	r=vm_reply_map(call,&w);
	ipcbus_writer_fini(&w);
	if(r){
		/* The allocation stands: a pending signal must not skip its undo. */
		mutex_lock_uninterruptible(&vm->control);
		uintn_t after=spinlock_lock_irqsave(&vm->lock);
		bool live=!vm->destroying&&!vm->destroyed;
		spinlock_unlock_irqrestore(&vm->lock,after);
		if(live)vm_release_allocation(vm,r);
		mutex_unlock(&vm->control);
		return r;
	}
	return 0;
}

static int vm_memory_write_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","address","data"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_kshm shared={0};
	shmem_kmapping*mapping=NULL;
	int64_t address;
	file*owner=NULL;
	void*data;
	int status,r;
	if((status=request_keys(request,keys,ARRAY_SIZE(keys))))return -status;
	if(!vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=request_int(request,"address",&address)))return -status;
	if(address<0)return -EINVAL;
	if((status=ipcbus_kcall_shm(call,ipcbus_view_get(request,"data"),&shared)))return -status;
	if(!shared.size||shared.size>(1U<<20)||shared.size>SIZE_MAX){r=EINVAL;goto out;}
	uint64_t offset=(uint64_t)address<vm->ram_base?UINT64_MAX:(uint64_t)address-vm->ram_base;
	if((r=mutex_lock(&vm->control)))goto out;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool usable=!vm->destroying&&!vm->destroyed;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(!usable)r=ESHUTDOWN;
	else if(!vm->configured||!vm->allocated)r=EBUSY;
	else if((r=virt_vm_memory_range(vm->vm,offset,(size_t)shared.size))){ }
	else if((r=shmem_kmap(shared.file,shared.offset,(size_t)shared.size,false,&mapping,&data)))
		{ }
	else{
		r=virt_vm_copy_memory(vm->vm,offset,data,(size_t)shared.size,true);
		shmem_kunmap(mapping);
		mapping=NULL;
	}
	mutex_unlock(&vm->control);
out:
	if(mapping)shmem_kunmap(mapping);
	if(shared.file)file_unref(shared.file);
	return r?-r:0;
}

/* Copy guest RAM into a caller buffer without publishing a live alias. */
static int vm_memory_snapshot(virt_bus_vm*vm,uint64_t offset,size_t size,void*buf){
	int r=mutex_lock(&vm->control);
	if(r)return r;
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool usable=!vm->destroying&&!vm->destroyed;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(!usable)r=ESHUTDOWN;
	else if(!vm->configured||!vm->allocated)r=EBUSY;
	else if((r=virt_vm_memory_range(vm->vm,offset,size))){ }
	else r=virt_vm_copy_memory(vm->vm,offset,buf,size,false);
	mutex_unlock(&vm->control);
	return r;
}

/*
 * A sealed, write-protected memfd holding a copy of guest RAM. The
 * recipient gets a snapshot it can only read, never an alias of RAM.
 */
static int vm_memory_read_snapshot(virt_bus_vm*vm,uint64_t offset,size_t size,file**out){
	shmem_kmapping*mapping=NULL;
	file*memfd=NULL;
	void*data;
	void*snapshot;
	int r;
	*out=NULL;
	if(!(snapshot=malloc(size)))return ENOMEM;
	if((r=vm_memory_snapshot(vm,offset,size,snapshot)))goto out;
	if((r=shmem_file_create("virt-memory",size,FILE_READ|FILE_WRITE,&memfd)))goto out;
	shmem_allow_sealing(memfd);
	if((r=shmem_add_seals(memfd,SHMEM_SEAL_SHRINK|SHMEM_SEAL_GROW)))
		goto out;
	if((r=shmem_kmap(memfd,0,size,true,&mapping,&data)))goto out;
	memcpy(data,snapshot,size);
	/* The recipient gets a write-protected descriptor, not just a reply flag. */
	memfd->flags&=~FILE_WRITE;
	*out=memfd;
	memfd=NULL;
out:
	if(mapping)shmem_kunmap(mapping);
	if(memfd)file_unref(memfd);
	free(snapshot);
	return r;
}

static int vm_memory_read_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","address","size"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_writer w;
	const void*reply_data;
	int64_t address,size;
	file*owner=NULL;
	file*memfd=NULL;
	size_t len;
	int status,r;
	if((status=request_keys(request,keys,ARRAY_SIZE(keys))))return -status;
	if(!vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=request_int(request,"address",&address))||
		(status=request_int(request,"size",&size)))return -status;
	if(address<0||size<=0||size>(1<<20)||(uint64_t)size>SIZE_MAX)return -EINVAL;
	uint64_t offset=(uint64_t)address<vm->ram_base?UINT64_MAX:(uint64_t)address-vm->ram_base;
	if((r=vm_memory_read_snapshot(vm,offset,(size_t)size,&memfd)))return -r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"data");
	ipcbus_write_shm(&w,0,0,(uint64_t)size,false);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&reply_data,&len);
	if(!r){
		file*files[1]={memfd};
		r=ipcbus_kcall_reply_files(call,reply_data,len,files,1);
	}
	ipcbus_writer_fini(&w);
	file_unref(memfd);
	return r?-r:0;
}

static int vm_doorbell_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","label","flags"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t label,flags;
	file*owner=NULL;
	int status,r;
	if((status=request_keys(request,keys,ARRAY_SIZE(keys))))return -status;
	if(!vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=request_int(request,"label",&label))||
	   (status=request_int(request,"flags",&flags)))return -status;
	if(label<=0||label>UINT_MAX||flags<=0)return -EINVAL;
	if((r=virt_bus_vm_control_enter(vm)))return -r;
	r=virt_vm_doorbell(vm->vm,(unsigned)label,(uint64_t)flags);
	if(!r)r=virt_bus_reply_empty(call);
	mutex_unlock(&vm->control);
	return r?-r:0;
}

static int vm_destroy_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	file*owner=NULL;
	int status;
	if((status=request_keys(request,keys,1)))return -status;
	if(!vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	uintn_t flags=spinlock_lock_irqsave(&vm->lock);
	bool destroyed=vm->destroyed;
	spinlock_unlock_irqrestore(&vm->lock,flags);
	if(!destroyed)vm_schedule_cleanup(vm);
	int r=vm_reply_empty(call);
	return r?-r:0;
}

static int virt_bus_cap_close(file*fo){
	virt_bus_cap*cap=fo->private;
	fo->private=NULL;
	__atomic_sub_fetch(&virt_bus_caps_live,1,__ATOMIC_RELAXED);
	if(cap&&!cap->client){
		virt_bus_vm_put(cap->vm);
		free(cap);
		return 0;
	}
	if(cap){
		virt_bus_vm*vm=cap->vm;
		free(cap);
		uintn_t flags=spinlock_lock_irqsave(&vm->lock);
		bool published=vm->published;
		bool second=vm->method_live;
		vm->cap_open=false;
		/* Destroy may already have kept the method for this capability. */
		if(second)vm->destroying=false;
		else if(!published)vm->retire=true;
		spinlock_unlock_irqrestore(&vm->lock,flags);
		if(published)vm_schedule_cleanup(vm);
		else if(second)vm_queue_cleanup(vm);
		virt_bus_vm_put(vm);
	}
	return 0;
}

static const file_operations virt_bus_cap_ops={
	.close=virt_bus_cap_close,
};

static file*virt_bus_cap_create(virt_bus_vm*vm,bool client){
	file*fo=file_new();
	virt_bus_cap*cap;
	if(!fo)EPRET(ENOMEM);
	if(!(cap=zalloc(sizeof(*cap)))){
		file_unref(fo);
		EPRET(ENOMEM);
	}
	*cap=(virt_bus_cap){.vm=virt_bus_vm_get(vm),.client=client};
	fo->private=cap;
	fo->ops=&virt_bus_cap_ops;
	fo->flags=FILE_RW;
	strlcpy(fo->name,"anon_inode:[virt-vm]",sizeof(fo->name));
	__atomic_add_fetch(&virt_bus_caps_live,1,__ATOMIC_RELAXED);
	return fo;
}

static virt_bus_vm*vm_alloc(uint64_t id,const char*name,size_t name_len,
	uid_t uid,gid_t gid,struct mm_struct*mm,const virt_engine*engine,
	const virt_engine_info*info,const virt_platform*platform,
	const void*platform_value,size_t platform_len){
	virt_bus_vm*vm=zalloc(sizeof(*vm));
	if(!vm)return NULL;
	vm->refs=1;
	vm->id=id;
	vm->creating=true;
	snprintf(vm->path,sizeof(vm->path),VIRT_BUS_VMS "/v%016llx",(unsigned long long)id);
	memcpy(vm->name,name,name_len);
	vm->name[name_len]=0;
	vm->uid=uid;
	vm->gid=gid;
	vm->generation=1;
	vm->state=VIRT_BUS_CONFIGURED;
	mutex_init(&vm->control,"virt-bus-vm");
	mutex_init(&vm->devices_control, "virt-bus-devices");
	vm->platform=platform;
	spinlock_init(&vm->lock);
	spinlock_init(&vm->ioevent_lock);
	INIT_WORK(&vm->cleanup,virt_bus_cleanup_work);
	if(!engine||!info||!platform||!platform_value){free(vm);errno=ENODEV;return NULL;}
	vm->platform_value=virt_bus_test_create_failure==VIRT_BUS_TEST_FAIL_PLATFORM?NULL:
		malloc(platform_len);
	if(!vm->platform_value){free(vm);errno=ENOMEM;return NULL;}
	memcpy(vm->platform_value,platform_value,platform_len);
	vm->platform_len=platform_len;
	if(mm)vm->mm=mm_ref(mm);
	vm->vm=virt_vm_create_selected(engine,info,platform->min_ipa_bits);
	if(vm->vm){
		virt_vm_set_owner(vm->vm,vm);
		virt_vm_set_owner_ref(vm->vm,virt_bus_owner_ref);
	}
	if(!vm->vm){
		free(vm->platform_value);
		if(vm->mm)mm_unref(vm->mm);
		free(vm);
		return NULL;
	}
	if(virt_vm_get_info(vm->vm,&vm->engine)){
		virt_vm_unref(vm->vm);
		free(vm->platform_value);
		if(vm->mm)mm_unref(vm->mm);
		free(vm);
		errno=EIO;
		return NULL;
	}
	return vm;
}

static void vm_create_rollback(virt_bus_vm*vm,file*cap){
	if(cap)file_unref(cap);
	vm_revoke_permissions(vm);
	vm_unpublish(vm,false);
	vm_underlying_release(vm);
	virt_bus_vm_put(vm);
}

static int virt_bus_unprepare(void){
	ipcbus_kmethod*console,*create;
	ipcbus_kchannel*events;
	ipcbus_kproperty*platform,*version;
	void*platform_value;
	mutex_lock_uninterruptible(&virt_bus_lock);
	if(virt_bus_vms||__atomic_load_n(&virt_bus_caps_live,__ATOMIC_ACQUIRE)){
		virt_bus_provider_lost=true;
		mutex_unlock(&virt_bus_lock);
		return EBUSY;
	}
	if(virt_bus_unpreparing){
		mutex_unlock(&virt_bus_lock);
		return EAGAIN;
	}
	if(!virt_bus_prepared){
		virt_bus_provider_lost=false;
		virt_bus_engine=NULL;
		memset(&virt_bus_engine_info,0,sizeof(virt_bus_engine_info));
		virt_bus_platform=NULL;
		platform_value=virt_bus_platform_value;
		virt_bus_platform_value=NULL;
		virt_bus_platform_len=0;
		mutex_unlock(&virt_bus_lock);
		free(platform_value);
		return 0;
	}
	virt_bus_unpreparing=true;
	virt_bus_prepared=false;
	virt_bus_provider_lost=false;
	console=virt_bus_console_method;
	create=virt_bus_create_method;
	events=virt_bus_events;
	platform=virt_bus_platform_prop;
	version=virt_bus_version;
	platform_value=virt_bus_platform_value;
	virt_bus_console_method=NULL;
	virt_bus_create_method=NULL;
	virt_bus_events=NULL;
	virt_bus_platform_prop=NULL;
	virt_bus_version=NULL;
	virt_bus_platform_value=NULL;
	virt_bus_platform_len=0;
	virt_bus_engine=NULL;
	memset(&virt_bus_engine_info,0,sizeof(virt_bus_engine_info));
	virt_bus_platform=NULL;
	mutex_unlock(&virt_bus_lock);
	if(console)ipcbus_kmethod_destroy(console);
	if(create)ipcbus_kmethod_destroy(create);
	if(events)ipcbus_kchannel_destroy(events);
	if(platform)ipcbus_kproperty_destroy(platform);
	if(version)ipcbus_kproperty_destroy(version);
	free(platform_value);
	mutex_lock_uninterruptible(&virt_bus_lock);
	virt_bus_unpreparing=false;
	mutex_unlock(&virt_bus_lock);
	return 0;
}

static int virt_bus_provider_unavailable(int error){
	if(error==EPERM)error=ENOTSUP;
	int cleanup=virt_bus_unprepare();
	if(cleanup==EBUSY)return 0;
	return cleanup?:error;
}

static int virt_bus_provider_lost_error(int error){
	if(error==EPERM)error=ENOTSUP;
	mutex_lock_uninterruptible(&virt_bus_lock);
	virt_bus_provider_lost=true;
	mutex_unlock(&virt_bus_lock);
	/* Create cannot revoke its active method; the next lookup re-probes and retires it. */
	return error;
}

static bool virt_bus_same_provider(const virt_engine*engine,
	const virt_engine_info*info,const void*platform_value,size_t platform_len){
	return virt_bus_prepared&&engine==virt_bus_engine&&
		info->platform==virt_bus_engine_info.platform&&
		info->kind==virt_bus_engine_info.kind&&
		info->architecture==virt_bus_engine_info.architecture&&
		info->features==virt_bus_engine_info.features&&
		info->capabilities==virt_bus_engine_info.capabilities&&
		info->run_model==virt_bus_engine_info.run_model&&
		info->max_vcpus==virt_bus_engine_info.max_vcpus&&
		info->min_ipa_bits==virt_bus_engine_info.min_ipa_bits&&
		info->max_ipa_bits==virt_bus_engine_info.max_ipa_bits&&
		info->max_budget_us==virt_bus_engine_info.max_budget_us&&
		info->state_size==virt_bus_engine_info.state_size&&
		info->max_memory_size==virt_bus_engine_info.max_memory_size&&
		platform_len==virt_bus_platform_len&&
		(!platform_len||!memcmp(platform_value,virt_bus_platform_value,platform_len));
}

static int virt_bus_create(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"version","name","platform-generation"};
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_writer w;
	const void*data;
	size_t len;
	const char*name;
	size_t name_len;
	int64_t version,since,generation;
	bool retire;
	uid_t uid;
	gid_t gid;
	const virt_engine*engine;
	virt_engine_info engine_info;
	const virt_platform*platform;
	void*platform_value;
	size_t platform_len;
	file*cap=NULL;
	virt_bus_vm*vm=NULL;
	int r;
	(void)priv;
	if (!ipcbus_kcall_capable(call, NS_CAP_SYS_ADMIN))
		return -EACCES;
	if((r=request_keys(request,keys,3)))return -r;
	ipcbus_kcall_creds(call,&uid,&gid);
	if((r=request_int(request,"version",&version)))return -r;
	if((r=request_int(request,"platform-generation",&since)))return -r;
	if((r=request_string(request,"name",&name,&name_len)))return -r;
	if(version!=1)return -ENOTSUP;
	if(since!=VM_PLATFORM_GENERATION)return -EAGAIN;
	if(!valid_vm_name(name,name_len))return -EINVAL;
	engine=virt_engine_select(VIRT_ENGINE_AUTO,0,&engine_info);
	if(!engine)return -virt_bus_provider_lost_error(errno?:ENOTSUP);
	platform=engine_info.platform;
	if(!platform)return -virt_bus_provider_lost_error(ENOTSUP);
	if((r=virt_platform_validate(platform)))
		return -virt_bus_provider_lost_error(r);
	if((r=platform_encode(platform,&platform_value,&platform_len)))return -r;
	if((r=mutex_lock(&virt_bus_lock))!=0){
		free(platform_value);
		return -r;
	}
	if(!virt_bus_prepared||!virt_bus_engine||!virt_bus_platform||
		!virt_bus_platform_value||!virt_bus_platform_len||virt_bus_provider_lost){
		r=virt_bus_provider_lost?ENOTSUP:ENODEV;
		mutex_unlock(&virt_bus_lock);
		free(platform_value);
		return -r;
	}
	if(!virt_bus_same_provider(engine,&engine_info,platform_value,platform_len)){
		virt_bus_provider_lost=true;
		mutex_unlock(&virt_bus_lock);
		free(platform_value);
		return -virt_bus_provider_lost_error(EAGAIN);
	}
	generation=++virt_bus_next_id;
	mutex_unlock(&virt_bus_lock);
	vm=vm_alloc((uint64_t)generation,name,name_len,uid,gid,
		ipcbus_kcall_mm(call),engine,&engine_info,platform,platform_value,platform_len);
	free(platform_value);
	if(!vm)return -(errno?:ENOMEM);
	/* Not published yet: a close or bus loss here cannot start cleanup. */
	if((r=vm_publish_objects(vm)))goto rollback;
	if(ipcbus_kcall_bus(call)){
		if(virt_bus_test_create_failure==VIRT_BUS_TEST_FAIL_WATCH)r=EIO;
		else r=ipcbus_kcall_watch_bus(call,virt_bus_gone,vm,&vm->watch);
		if(r)goto rollback;
	}
	if(virt_bus_test_create_failure==VIRT_BUS_TEST_FAIL_CAPABILITY)r=ENOMEM;
	else if(!(cap=virt_bus_cap_create(vm,ipcbus_kcall_mm(call)!=NULL)))r=errno?:ENOMEM;
	if(r)goto rollback;
	vm->cap_open=ipcbus_kcall_mm(call)!=NULL;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"path");ipcbus_write_string(&w,vm->path);
	ipcbus_write_key(&w,"vm");ipcbus_write_fd(&w,0);
	ipcbus_write_map_end(&w);
	if((r=ipcbus_writer_finish(&w,&data,&len)))goto reply_done;
	/*
	 * Everything that can fail happens before anything is visible: the
	 * answer is staged into the caller with its descriptor number taken,
	 * then the permissions are granted. The commit below only links the
	 * VM, announces it and installs the staged descriptor, so a caller
	 * never sees a VM that rolls back and a subscriber never sees one
	 * whose answer could not be delivered.
	 */
	{
		file*files[1]={cap};
		if(virt_bus_test_create_failure==VIRT_BUS_TEST_FAIL_REPLY)r=EIO;
		else r=ipcbus_kcall_reply_stage(call,data,len,files,1);
	}
	if(r)goto reply_done;
	if((r=vm_publish_permissions(vm)))goto reply_done;
	/* The last step that may fail is a kernel caller's prepared answer. */
	if(virt_bus_test_create_failure==VIRT_BUS_TEST_FAIL_COMMIT)r=EIO;
	if(r)goto reply_done;
	virt_bus_vm_get(vm);
	vm->publish_ref=true;
	mutex_lock_uninterruptible(&virt_bus_lock);
	vm->next=virt_bus_vms;
	virt_bus_vms=vm;
	mutex_unlock(&virt_bus_lock);
	{
		uintn_t flags=spinlock_lock_irqsave(&vm->lock);
		vm->published=true;
		vm->announced=true;
		spinlock_unlock_irqrestore(&vm->lock,flags);
	}
	root_event("created",vm->path);
	/*
	 * The commit point's last act: the descriptor numbers are already the
	 * caller's and the files prepared, so installing them cannot fail.
	 * Nothing below may be able to fail either.
	 */
	ipcbus_kcall_reply_commit(call);
reply_done:
	ipcbus_writer_fini(&w);
	if(r)goto rollback;
	file_unref(cap);
	{
		uintn_t flags=spinlock_lock_irqsave(&vm->lock);
		vm->creating=false;
		retire=vm->retire;
		spinlock_unlock_irqrestore(&vm->lock,flags);
	}
	if(retire)vm_schedule_cleanup(vm);
	virt_bus_vm_put(vm);
	return 0;
rollback:
	vm_create_rollback(vm,cap);
	return -r;
}

static int virt_bus_prepare(void){
	virt_engine_info info={0};
	const virt_engine*engine;
	const virt_platform*platform;
	void*platform_value=NULL;
	size_t platform_len=0;
	int r;
	engine=virt_engine_select(VIRT_ENGINE_AUTO,0,&info);
	if(!engine)return virt_bus_provider_unavailable(errno?:ENOTSUP);
	if(!(platform=info.platform))return virt_bus_provider_unavailable(ENOTSUP);
	if((r=virt_platform_validate(platform)))return virt_bus_provider_unavailable(r);
	/* The description and the probed engine must agree, or the published
	 * layout would promise what the engine cannot do. */
	if(platform->max_vcpus>info.max_vcpus||platform->min_ipa_bits<info.min_ipa_bits||
		platform->max_ipa_bits>info.max_ipa_bits||
		(platform->max_memory_size>info.max_memory_size&&info.max_memory_size)||
		(!strcmp(platform->run_model,"proxy")!=(info.run_model==VIRT_RUN_PROXY)))
		return virt_bus_provider_unavailable(EPROTO);
	if((r=platform_encode(platform,&platform_value,&platform_len)))
		return virt_bus_provider_unavailable(r);

retry:
	mutex_lock_uninterruptible(&virt_bus_lock);
	if(virt_bus_unpreparing){
		mutex_unlock(&virt_bus_lock);
		free(platform_value);
		return EAGAIN;
	}
	if(virt_bus_prepared){
		if(virt_bus_same_provider(engine,&info,platform_value,platform_len)){
			virt_bus_provider_lost=false;
			mutex_unlock(&virt_bus_lock);
			free(platform_value);
			return 0;
		}
		if(virt_bus_vms||__atomic_load_n(&virt_bus_caps_live,__ATOMIC_ACQUIRE)){
			virt_bus_provider_lost=true;
			mutex_unlock(&virt_bus_lock);
			free(platform_value);
			return 0;
		}
		mutex_unlock(&virt_bus_lock);
		if((r=virt_bus_unprepare())){free(platform_value);return r;}
		goto retry;
	}
	if(!virt_bus_wq&&!(virt_bus_wq=alloc_ordered_workqueue("virt-bus",0))){r=ENOMEM;goto fail;}
	virt_bus_engine=engine;
	virt_bus_engine_info=info;
	virt_bus_platform=platform;
	virt_bus_platform_value=platform_value;
	virt_bus_platform_len=platform_len;
	if((r=create_int_property(VIRT_BUS_ROOT,"Version",0444,0,0,1,
		&virt_bus_version)))goto fail;
	r=ipcbus_kproperty_create_mode(VIRT_BUS_ROOT,"Platform",IPCBUS_PROP_READONLY,0444,
		platform_value,platform_len,NULL,NULL,&virt_bus_platform_prop);
	if(r)goto fail;
	if((r=ipcbus_kchannel_create(VIRT_BUS_ROOT,"Events",&virt_bus_events)))goto fail;
	if((r=ipcbus_kchannel_set_perm(virt_bus_events,0,0,0500,NULL,0)))goto fail;
	r=ipcbus_kmethod_create_group(VIRT_BUS_ROOT,"Create",0,0,0700,virt_bus_create,NULL,&virt_bus_create_method);
	if(r)goto fail;
	/* Console endpoints serve every model, so they hang off the root. */
	r=ipcbus_kmethod_create_group(VIRT_BUS_ROOT,"ConsoleOpen",0,0,0700,
		virt_console_open_method,NULL,&virt_bus_console_method);
	if(r)goto fail;
	virt_bus_prepared=true;
	virt_bus_provider_lost=false;
	mutex_unlock(&virt_bus_lock);
	return 0;
fail:
	if(virt_bus_console_method){
		ipcbus_kmethod_destroy(virt_bus_console_method);
		virt_bus_console_method=NULL;
	}
	if(virt_bus_create_method){
		ipcbus_kmethod_destroy(virt_bus_create_method);
		virt_bus_create_method=NULL;
	}
	if(virt_bus_events){
		ipcbus_kchannel_destroy(virt_bus_events);
		virt_bus_events=NULL;
	}
	if(virt_bus_platform_prop){
		ipcbus_kproperty_destroy(virt_bus_platform_prop);
		virt_bus_platform_prop=NULL;
	}
	if(virt_bus_version){
		ipcbus_kproperty_destroy(virt_bus_version);
		virt_bus_version=NULL;
	}
	virt_bus_engine=NULL;
	memset(&virt_bus_engine_info,0,sizeof(virt_bus_engine_info));
	virt_bus_platform=NULL;
	virt_bus_platform_value=NULL;
	virt_bus_platform_len=0;
	virt_bus_prepared=false;
	virt_bus_provider_lost=false;
	free(platform_value);
	mutex_unlock(&virt_bus_lock);
	return r;
}

REGISTER_IPCBUS_NAMESPACE_OPTIONAL(virt,"/kernel/virt",virt_bus_prepare);

/* The CPU objects answer their own methods with the same conventions. */
void virt_bus_vm_event(virt_bus_vm*vm,const char*kind,int err,const char*device){
	vm_event(vm,kind,err,device);
}

void virt_bus_vm_publish_state(virt_bus_vm*vm,virt_bus_state state,int err){
	vm_publish_state(vm,state,err);
}

int virt_bus_request_keys(ipcbus_view req,const char*const*keys,size_t count){
	return request_keys(req,keys,count);
}

int virt_bus_request_int(ipcbus_view req,const char*key,int64_t*out){
	return request_int(req,key,out);
}

int virt_bus_request_string(ipcbus_view req,const char*key,const char**out,size_t*len){
	return request_string(req,key,out,len);
}

int virt_bus_request_bool(ipcbus_view req,const char*key,bool*out){
	return request_bool(req,key,out);
}

int virt_bus_queue_work(work_struct*work){
	if (!virt_bus_wq)
		return ENODEV;
	return queue_work(virt_bus_wq, work) ? 0 : EALREADY;
}

virt_bus_vm*virt_bus_vm_from_owner(ipcbus_kcall*call,ipcbus_view req,
	const virt_bus_vm*expected,file**owner,int*status){
	return vm_from_owner(call,req,expected,owner,status);
}

int virt_bus_reply_map(ipcbus_kcall*call,ipcbus_writer*w){
	return vm_reply_map(call,w);
}

int virt_bus_reply_empty(ipcbus_kcall*call){
	return vm_reply_empty(call);
}

int virt_bus_set_property_string(ipcbus_kproperty*prop,const char*value){
	return set_property_string(prop,value);
}

int virt_bus_set_property_int(ipcbus_kproperty*prop,int64_t value){
	return set_property_int(prop,value);
}

int virt_bus_create_string_property(const char*path,const char*name,mode_t mode,
	uid_t uid,gid_t gid,const char*value,ipcbus_kproperty**out){
	return create_string_property(path,name,mode,uid,gid,value,out);
}

int virt_bus_create_int_property(const char*path,const char*name,mode_t mode,
	uid_t uid,gid_t gid,int64_t value,ipcbus_kproperty**out){
	return create_int_property(path,name,mode,uid,gid,value,out);
}

int virt_bus_create_null_property(const char*path,const char*name,mode_t mode,
	uid_t uid,gid_t gid,ipcbus_kproperty**out){
	return create_null_property(path,name,mode,uid,gid,out);
}

int virt_bus_create_map_property(const char*path,const char*name,mode_t mode,
	uid_t uid,gid_t gid,int(*writer)(ipcbus_writer*),ipcbus_kproperty**out){
	return create_map_property(path,name,mode,uid,gid,writer,out);
}

int virt_bus_write_empty_array(ipcbus_writer*w){
	return write_empty_array(w);
}

void virt_bus_counters(ipcbus_writer*w,virt_bus_vm*vm){
	write_counters(w,vm);
}

/* Self-test support, see the header. */
virt_bus_vm*virt_bus_test_vm(const char*path){
	virt_bus_vm*found=NULL;
	if(!path)return NULL;
	mutex_lock_uninterruptible(&virt_bus_lock);
	for(virt_bus_vm*vm=virt_bus_vms;vm;vm=vm->next)
		if(!strcmp(vm->path,path)){found=vm;break;}
	mutex_unlock(&virt_bus_lock);
	return found;
}

file*virt_bus_test_capability(const char*path){
	virt_bus_vm*found=NULL;
	file*cap=NULL;
	if(!path)EPRET(EINVAL);
	mutex_lock_uninterruptible(&virt_bus_lock);
	for(virt_bus_vm*vm=virt_bus_vms;vm;vm=vm->next){
		uintn_t flags=spinlock_lock_irqsave(&vm->lock);
		bool live=vm->published;
		spinlock_unlock_irqrestore(&vm->lock,flags);
		if(live&&!strcmp(vm->path,path)){found=vm;break;}
	}
	if(found){
		/* Emulate a client holding the capability, which a kernel-side
		 * caller of Create has no descriptor table for. */
		uintn_t flags=spinlock_lock_irqsave(&found->lock);
		found->cap_open=true;
		spinlock_unlock_irqrestore(&found->lock,flags);
		cap=virt_bus_cap_create(found,true);
	}
	mutex_unlock(&virt_bus_lock);
	if(!found)EPRET(ENOENT);
	return cap;
}

void virt_bus_test_flush(void){
	if(virt_bus_wq)flush_workqueue(virt_bus_wq);
}

#ifdef CONFIG_FULL_SELFTEST
const char*virt_bus_test_provider_name(void){
	const char*name=NULL;
	mutex_lock_uninterruptible(&virt_bus_lock);
	if(virt_bus_engine)name=virt_bus_engine->name;
	mutex_unlock(&virt_bus_lock);
	return name;
}

void virt_bus_test_scope_begin(virt_bus_test_scope*scope){
	if(!scope)return;
	scope->fake_enabled=virt_bus_test_fake_engine_enabled();
	mutex_lock_uninterruptible(&virt_bus_lock);
	scope->namespace_prepared=virt_bus_prepared;
	scope->engine=virt_bus_engine;
	mutex_unlock(&virt_bus_lock);
	virt_bus_test_enable_fake_engine();
}

int virt_bus_test_scope_end(virt_bus_test_scope*scope){
	const char*provider;
	bool restored;
	uint8_t value[32];
	size_t len;
	int result;
	if(!scope)return EINVAL;
	result=virt_bus_unprepare();
	if(result){
		provider=virt_bus_test_provider_name();
		if(scope->fake_enabled||
			(provider&&!strcmp(provider,"virt-selftest")))
			virt_bus_test_enable_fake_engine();
		else virt_bus_test_disable_fake_engine();
		return result;
	}
	if(scope->fake_enabled)virt_bus_test_enable_fake_engine();
	else virt_bus_test_disable_fake_engine();
	if(virt_bus_test_fake_engine_enabled()!=scope->fake_enabled)return EIO;
	if(!scope->namespace_prepared){
		mutex_lock_uninterruptible(&virt_bus_lock);
		restored=!virt_bus_prepared;
		mutex_unlock(&virt_bus_lock);
		return restored?0:EBUSY;
	}
	if((result=ipcbus_kproperty_get(VIRT_BUS_ROOT,"Version",value,
		sizeof(value),&len,NULL)))return result;
	mutex_lock_uninterruptible(&virt_bus_lock);
	restored=virt_bus_prepared&&virt_bus_engine==scope->engine;
	mutex_unlock(&virt_bus_lock);
	if(restored)return 0;
	result=virt_bus_unprepare();
	return result?:EAGAIN;
}
#endif

void virt_bus_test_fail_create(virt_bus_test_failure failure){
	virt_bus_test_create_failure=failure;
}

struct virt_vm*virt_bus_test_core(const char*path){
	virt_bus_vm*vm=virt_bus_test_vm(path);
	return vm?vm->vm:NULL;
}

unsigned virt_bus_test_cap_count(void){
	return __atomic_load_n(&virt_bus_caps_live,__ATOMIC_RELAXED);
}

unsigned virt_bus_test_vm_count(void){
	unsigned count=0;
	mutex_lock_uninterruptible(&virt_bus_lock);
	for(virt_bus_vm*vm=virt_bus_vms;vm;vm=vm->next)count++;
	mutex_unlock(&virt_bus_lock);
	return count;
}

int virt_bus_test_alloc_with_mm(struct mm_struct*mm){
	virt_bus_vm*vm;
	virt_bus_test_failure saved=virt_bus_test_create_failure;
	uint64_t id;
	int error;
	if(!mm)return EINVAL;
	mutex_lock_uninterruptible(&virt_bus_lock);
	id=++virt_bus_next_id;
	mutex_unlock(&virt_bus_lock);
	virt_bus_test_create_failure=VIRT_BUS_TEST_FAIL_PLATFORM;
	vm=vm_alloc(id,"mm-failure",10,0,0,mm,virt_bus_engine,
		&virt_bus_engine_info,virt_bus_platform,virt_bus_platform_value,
		virt_bus_platform_len);
	error=errno?:ENOMEM;
	virt_bus_test_create_failure=saved;
	if(vm){virt_bus_vm_put(vm);return EPROTO;}
	return error;
}

void virt_bus_test_reset_event_control(void){
	__atomic_store_n(&virt_bus_events_outside_control,0,__ATOMIC_RELAXED);
}

unsigned virt_bus_test_events_outside_control(void){
	return __atomic_load_n(&virt_bus_events_outside_control,__ATOMIC_RELAXED);
}
