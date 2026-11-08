/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Guest interrupt routes and ioevent bindings: the two ways a VM's
 * interrupts and pure notifications leave the kernel without a device
 * model. Both are exclusive claims, drained before the VM is released.
 */

#define TAG "virt-irq"
#include"bus-private.h"
#include<kernel/core/log.h>
#include<kernel/mm/memory.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>

#define IRQ_READ_TRIES 4U

struct virt_irq_binding{
	virt_irq_binding*next;
	virt_bus_vm*vm;
	uint64_t id;
	unsigned irq;
	char path[80];
	file*event;
	file*state_file;
	shmem_kmapping*map;
	const aux_virt_irq_state*state;
	eventfd_listener listener;
	work_struct work;
	ipcbus_kproperty*error_prop;
	uint64_t applied_seq;
	bool asserted;
};

/* Whether a device model, or another binding, already routes this SPI. */
bool virt_bus_irq_claimed(virt_bus_vm*vm,unsigned irq){
	for(virt_device*dev=vm->devices;dev;dev=dev->next)
		if(dev->irq==irq)return true;
	for(virt_irq_binding*b=vm->irqs;b;b=b->next)
		if(b->irq==irq)return true;
	return false;
}

static bool spi_valid(virt_bus_vm*vm,int64_t irq){
	return irq>0&&irq<=(int64_t)UINT16_MAX&&
		irq>=(int64_t)vm->platform->spi_first&&
		irq<(int64_t)vm->platform->spi_first+vm->platform->spi_count;
}

static void binding_error(virt_irq_binding*b,int error){
	(void)virt_bus_set_property_int(b->error_prop,error);
	virt_bus_vm_event(b->vm,"device-error",error,b->path);
}

/* The caller writes the record under a seqlock: read a stable even pair. */
static int read_line(virt_irq_binding*b,uint64_t*want_seq,uint32_t*level){
	const aux_virt_irq_state*line=b->state;
	for(unsigned tries=0;tries<IRQ_READ_TRIES;tries++){
		uint64_t seq=__atomic_load_n(&line->seq,__ATOMIC_ACQUIRE);
		if(seq&1)continue;
		uint32_t value=__atomic_load_n(&line->level,__ATOMIC_RELAXED);
		uint64_t after=__atomic_load_n(&line->seq,__ATOMIC_ACQUIRE);
		if(seq!=after)continue;
		*want_seq=seq;
		*level=value;
		return 0;
	}
	return EAGAIN;
}

static int apply_level(virt_irq_binding*b,uint32_t level){
	int r=virt_vm_irq_level(b->vm->vm,b->irq,level!=0);
	if(!r)b->asserted=level!=0;
	return r;
}

static void irq_work(work_struct*work){
	virt_irq_binding*b=container_of(work,virt_irq_binding,work);
	uint64_t seq=0;
	uint32_t level=0;
	int r;
	if(b->state->version!=AUX_VIRT_IRQ_STATE_VERSION||
		b->state->size!=AUX_VIRT_IRQ_STATE_SIZE){
		binding_error(b,EINVAL);
		return;
	}
	if((r=read_line(b,&seq,&level))){
		binding_error(b,r);
		return;
	}
	if(seq==b->applied_seq)return;
	if((r=apply_level(b,level))){
		/* A provider without a line route is ENOTSUP, not a caller
		 * error: keep it visible on the binding all the same. */
		binding_error(b,r);
		return;
	}
	b->applied_seq=seq;
	(void)virt_bus_set_property_int(b->error_prop,0);
}

static void irq_notify(void*data){
	virt_irq_binding*b=data;
	(void)virt_bus_queue_work(&b->work);
}

static void binding_free(virt_irq_binding*b){
	eventfd_unsubscribe(b->event,&b->listener);
	cancel_work_sync(&b->work);
	if(b->asserted)apply_level(b,0);
	if(b->error_prop)ipcbus_kproperty_destroy(b->error_prop);
	if(b->map)shmem_kunmap(b->map);
	if(b->state_file)file_unref(b->state_file);
	if(b->event)file_unref(b->event);
	free(b);
}

/* IrqSet: one level on a route no device or binding owns. */
int virt_bus_irq_set_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","irq","level"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t irq;
	bool level;
	file*owner=NULL;
	int status,r;
	status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys));
	if(status)return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_int(request,"irq",&irq)))return -status;
	if((status=virt_bus_request_bool(request,"level",&level)))return -status;
	if(!spi_valid(vm,irq))return -EINVAL;
	if((r=virt_bus_vm_control_enter(vm)))return -r;
	if(virt_bus_irq_claimed(vm,(unsigned)irq))r=EEXIST;
	else r=virt_vm_irq_level(vm->vm,(unsigned)irq,level);
	if(!r)r=virt_bus_reply_empty(call);
	mutex_unlock(&vm->control);
	return r?-r:0;
}

/* IrqBind: a caller-published line record drives the SPI on its counter. */
int virt_bus_irq_bind_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","irq","event","state"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_view value;
	ipcbus_kshm shared={0};
	ipcbus_writer w;
	const void*data;
	size_t len;
	int64_t irq;
	file*owner=NULL;
	file*event=NULL;
	virt_irq_binding*b=NULL;
	void*addr=NULL;
	int status,r;
	status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys));
	if(status)return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_int(request,"irq",&irq)))return -status;
	if(!spi_valid(vm,irq))return -EINVAL;
	value=ipcbus_view_get(request,"event");
	if(!(event=ipcbus_kcall_file(call,value)))return -EBADF;
	if(!eventfd_is_file(event)){
		file_unref(event);
		return -EINVAL;
	}
	if((status=ipcbus_kcall_shm(call,ipcbus_view_get(request,"state"),&shared))){
		file_unref(event);
		return -status;
	}
	if(shared.size<AUX_VIRT_IRQ_STATE_SIZE){
		file_unref(shared.file);
		file_unref(event);
		return -EINVAL;
	}
	if(!(b=zalloc(sizeof(*b)))){
		file_unref(shared.file);
		file_unref(event);
		return -ENOMEM;
	}
	if((r=shmem_kmap(shared.file,shared.offset,AUX_VIRT_IRQ_STATE_SIZE,false,
		&b->map,&addr))){
		file_unref(shared.file);
		file_unref(event);
		free(b);
		return -r;
	}
	b->vm=vm;
	b->irq=(unsigned)irq;
	b->event=event;
	b->state_file=shared.file;
	b->state=addr;
	INIT_WORK(&b->work,irq_work);
	b->listener=(eventfd_listener){.notify=irq_notify,.data=b};
	if((r=virt_bus_vm_control_enter(vm)))goto fail;
	b->id=++vm->next_binding;
	snprintf(b->path,sizeof(b->path),"%s/irq/%016llx",vm->path,
		(unsigned long long)b->id);
	if(virt_bus_irq_claimed(vm,b->irq)||
		__atomic_load_n(&b->state->version,__ATOMIC_RELAXED)!=
			AUX_VIRT_IRQ_STATE_VERSION){
		mutex_unlock(&vm->control);
		r = virt_bus_irq_claimed(vm,b->irq) ? EEXIST : EINVAL;
		goto fail;
	}
	if((r=virt_bus_create_int_property(b->path,"Error",IPCBUS_PROP_READONLY,
		vm->uid,vm->gid,0,&b->error_prop))){
		mutex_unlock(&vm->control);
		goto fail;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"binding");ipcbus_write_int(&w,(int64_t)b->id);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply_stage(call,data,len,NULL,0);
	ipcbus_writer_fini(&w);
	/* Subscribe before the commit, so a failure still rolls back. */
	if(!r)r=eventfd_subscribe(b->event,&b->listener);
	if(r){
		ipcbus_kcall_reply_discard(call);
		ipcbus_kproperty_destroy(b->error_prop);
		b->error_prop=NULL;
		mutex_unlock(&vm->control);
		goto fail;
	}
	/* Commit point: publishing the route and the answer cannot fail. */
	b->next=vm->irqs;
	vm->irqs=b;
	ipcbus_kcall_reply_commit(call);
	mutex_unlock(&vm->control);
	return 0;
fail:
	shmem_kunmap(b->map);
	file_unref(b->state_file);
	file_unref(b->event);
	free(b);
	return -r;
}

/* IrqUnbind: drain the work, deassert, then release the route. */
int virt_bus_irq_unbind_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","binding"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t id;
	file*owner=NULL;
	virt_irq_binding**link;
	virt_irq_binding*b=NULL;
	int status,r;
	status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys));
	if(status)return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_int(request,"binding",&id)))return -status;
	if(id<=0)return -EINVAL;
	if((r=virt_bus_vm_control_enter(vm)))return -r;
	for(link=&vm->irqs;*link;link=&(*link)->next)
		if((*link)->id==(uint64_t)id){b=*link;*link=b->next;break;}
	if(!b){
		mutex_unlock(&vm->control);
		return -ENOENT;
	}
	mutex_unlock(&vm->control);
	/* Unlocked: the drain waits for a work item that may take the mutex. */
	binding_free(b);
	return 0;
}

static bool interval_overlaps(uint64_t base,uint64_t size,uint64_t other,
	uint64_t other_size){
	return base<other+other_size&&other<base+size;
}

static bool ioevent_taken(virt_bus_vm*vm,uint64_t address,unsigned width){
	for(virt_ioevent_binding*b=vm->ioevents;b;b=b->next)
		if(interval_overlaps(address,width,b->address,b->width))return true;
	return false;
}

/* An ioevent may not shadow a model, the irqchip or RAM. */
static bool ioevent_clashes(virt_bus_vm*vm,uint64_t address,unsigned width){
	if(interval_overlaps(address,width,vm->ram_base,vm->ram_size))return true;
	if(interval_overlaps(address,width,vm->platform->gic.dist_base,
		vm->platform->gic.dist_size))return true;
	if(interval_overlaps(address,width,vm->platform->gic.redist_base,
		vm->platform->gic.redist_size))return true;
	for(virt_device*dev=vm->devices;dev;dev=dev->next)
		if(interval_overlaps(address,width,dev->mmio_base,dev->mmio_size))
			return true;
	return false;
}

int virt_bus_ioevent_bind_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","address","width","match","event"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	ipcbus_writer w;
	const void*data;
	size_t len;
	int64_t address,width,match=0;
	bool has_match=!ipcbus_view_is_null(ipcbus_view_get(request,"match"));
	file*owner=NULL;
	file*event=NULL;
	virt_ioevent_binding*b=NULL;
	int status,r;
	status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys));
	if(status)return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_int(request,"address",&address))||
		(status=virt_bus_request_int(request,"width",&width)))return -status;
	if(has_match&&(status=virt_bus_request_int(request,"match",&match)))
		return -status;
	if(address<0)return -EINVAL;
	if(width!=1&&width!=2&&width!=4&&width!=8)return -EINVAL;
	if(has_match&&match<0)return -EINVAL;
	if(has_match&&(uint64_t)match>=(UINT64_C(1)<<(width*8)))return -EINVAL;
	if((uint64_t)address+width<(uint64_t)address)return -EINVAL;
	event=ipcbus_kcall_file(call,ipcbus_view_get(request,"event"));
	if(!event)return -EBADF;
	if(!eventfd_is_file(event)){
		file_unref(event);
		return -EINVAL;
	}
	if(!(b=zalloc(sizeof(*b)))){
		file_unref(event);
		return -ENOMEM;
	}
	b->address=(uint64_t)address;
	b->width=(unsigned)width;
	b->has_match=has_match;
	b->match=has_match?(uint64_t)match:0;
	b->event=event;
	if((r=virt_bus_vm_control_enter(vm)))goto fail;
	{
		uintn_t flags=spinlock_lock_irqsave(&vm->ioevent_lock);
		b->id=++vm->next_binding;
		if(ioevent_taken(vm,b->address,b->width)||
			ioevent_clashes(vm,b->address,b->width))
			r=ioevent_clashes(vm,b->address,b->width)?EINVAL:EEXIST;
		spinlock_unlock_irqrestore(&vm->ioevent_lock,flags);
	}
	if(r){
		mutex_unlock(&vm->control);
		goto fail;
	}
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"binding");ipcbus_write_int(&w,(int64_t)b->id);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&len);
	if(!r)r=ipcbus_kcall_reply_stage(call,data,len,NULL,0);
	ipcbus_writer_fini(&w);
	if(r){
		ipcbus_kcall_reply_discard(call);
		mutex_unlock(&vm->control);
		goto fail;
	}
	/* Commit point: publishing the route and the answer cannot fail. */
	{
		uintn_t flags=spinlock_lock_irqsave(&vm->ioevent_lock);
		b->next=vm->ioevents;
		vm->ioevents=b;
		spinlock_unlock_irqrestore(&vm->ioevent_lock,flags);
	}
	ipcbus_kcall_reply_commit(call);
	mutex_unlock(&vm->control);
	return 0;
fail:
	file_unref(b->event);
	free(b);
	return -r;
}

int virt_bus_ioevent_unbind_method(ipcbus_kcall*call,void*priv){
	static const char*const keys[]={"vm","binding"};
	virt_bus_vm*vm=priv;
	ipcbus_view request=ipcbus_kcall_request(call);
	int64_t id;
	file*owner=NULL;
	virt_ioevent_binding**link;
	virt_ioevent_binding*b=NULL;
	int status,r;
	status=virt_bus_request_keys(request,keys,ARRAY_SIZE(keys));
	if(status)return -status;
	if(!virt_bus_vm_from_owner(call,request,vm,&owner,&status))return -status;
	file_unref(owner);
	if((status=virt_bus_request_int(request,"binding",&id)))return -status;
	if(id<=0)return -EINVAL;
	if((r=virt_bus_vm_control_enter(vm)))return -r;
	{
		uintn_t flags=spinlock_lock_irqsave(&vm->ioevent_lock);
		for(link=&vm->ioevents;*link;link=&(*link)->next)
			if((*link)->id==(uint64_t)id){b=*link;*link=b->next;break;}
		spinlock_unlock_irqrestore(&vm->ioevent_lock,flags);
	}
	r=b?virt_bus_reply_empty(call):ENOENT;
	mutex_unlock(&vm->control);
	if(b){
		file_unref(b->event);
		free(b);
	}
	return r?-r:0;
}

/*
 * Look up a bound write under the ioevent lock and return a reference to its
 * counter.  The reference keeps the eventfd alive if Unbind or teardown frees
 * the binding before the caller signals it.  The run path never takes
 * vm->control here: Stop holds that mutex while it waits for the worker, so
 * taking it would stall the very answer Stop is waiting for.
 */
struct file*virt_bus_ioevent_event_ref(virt_bus_vm*vm,
	const virt_mmio_access*access){
	file*event=NULL;
	if(!vm||!access||!access->write)return NULL;
	uintn_t flags=spinlock_lock_irqsave(&vm->ioevent_lock);
	for(virt_ioevent_binding*b=vm->ioevents;b;b=b->next){
		if(access->address!=b->address||access->width!=b->width)continue;
		if(b->has_match){
			uint64_t mask=b->width>=8?UINT64_MAX:(UINT64_C(1)<<(b->width*8))-1;
			if((access->data&mask)!=b->match)continue;
		}
		event=file_ref(b->event);
		break;
	}
	spinlock_unlock_irqrestore(&vm->ioevent_lock,flags);
	return event;
}

/* An unclaimed write to a bound interval signals its counter and completes
 * in the kernel. 0 says the access was answered here, ENODEV that no
 * binding names it. */
int virt_bus_ioevent_dispatch(virt_bus_vm*vm,const virt_mmio_access*access){
	file*event;
	if(!vm||!access)return EINVAL;
	if(!access->write)return ENODEV;
	event=virt_bus_ioevent_event_ref(vm,access);
	if(!event)return ENODEV;
	(void)eventfd_signal(event,1);
	file_unref(event);
	return 0;
}

int virt_bus_test_ioevent_dispatch(const char*path,
	struct virt_mmio_access*access){
	virt_bus_vm*vm=virt_bus_test_vm(path);
	if(!vm)return ENOENT;
	return virt_bus_ioevent_dispatch(vm,access);
}

/* Drain every binding before the VM and its provider state go away. */
void virt_bus_bindings_destroy(virt_bus_vm*vm){
	virt_irq_binding*irq;
	virt_ioevent_binding*io;
	uintn_t flags;
	if(!vm)return;
	irq=vm->irqs;
	vm->irqs=NULL;
	flags=spinlock_lock_irqsave(&vm->ioevent_lock);
	io=vm->ioevents;
	vm->ioevents=NULL;
	spinlock_unlock_irqrestore(&vm->ioevent_lock,flags);
	while(irq){
		virt_irq_binding*next=irq->next;
		binding_free(irq);
		irq=next;
	}
	while(io){
		virt_ioevent_binding*next=io->next;
		file_unref(io->event);
		free(io);
		io=next;
	}
}
