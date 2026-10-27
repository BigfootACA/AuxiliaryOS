/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "virt"
#include<assert.h>
#include"vm-objects.h"
#include<aux/virt.h>
#include<sys/stat.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/core/log.h>
#include<kernel/task/fd.h>
#include<kernel/task/eventfd.h>
#include<kernel/task/task-api.h>
#include<kernel/mm/vma.h>
#include<kernel/time/timer.h>
#include<errno.h>
#include<fcntl.h>
#include<stdlib.h>
#include<string.h>

#define VIRT_EVENTS 32U
typedef struct virt_file_vm virt_file_vm;
typedef struct virt_file_event{
	virt_file_vm*owner;
	file*counter;
	aux_virt_event config;
	eventfd_listener listener;
	completion ready;
	completion delivery;
	uint64_t delivered;
	task*worker;
	bool stopping;
	int error;
}virt_file_event;

struct virt_file_vm{
	unsigned refs;
	virt_vm*vm;
	mm_struct*owner;
	virt_engine_info info;
	mutex events_lock;
	virt_file_event*irqfds[VIRT_EVENTS];
	virt_file_event*ioevents[VIRT_EVENTS];
};

typedef struct virt_file_cpu{
	virt_file_vm*owner;
	virt_vcpu*cpu;
	mutex lock;
}virt_file_cpu;

static int no_map(file*fo,mm_struct*mm,uintn_t address,off_t offset,size_t length,uint32_t prot,uint32_t flags){
	(void)fo;(void)mm;(void)address;(void)offset;(void)length;(void)prot;(void)flags;
	return ENODEV;
}

static void event_wake(void*data){complete(&((virt_file_event*)data)->ready);}

static int event_worker(void*data){
	virt_file_event*event=data;
	while(!__atomic_load_n(&event->stopping,__ATOMIC_ACQUIRE)){
		if(wait_for_completion(&event->ready))continue;
		uint64_t value;
		if(__atomic_load_n(&event->stopping,__ATOMIC_ACQUIRE))break;
		if(eventfd_take(event->counter,&value))continue;
		uint64_t start=timer_read_milliseconds();
		int result;
		do{
			result=virt_vm_doorbell(event->owner->vm,event->config.label,1);
			if(result!=EAGAIN&&result!=EBUSY)break;
			task_yield();
		}while(!__atomic_load_n(&event->stopping,__ATOMIC_ACQUIRE)&&timer_read_milliseconds()-start<1000);
		if(result){
			__atomic_store_n(&event->error,result,__ATOMIC_RELEASE);
			(void)eventfd_signal(event->counter,value);
			complete_all(&event->delivery);
			break;
		}
		uint64_t delivered=__atomic_load_n(&event->delivered,__ATOMIC_RELAXED);
		if(value>UINT64_MAX-delivered){
			__atomic_store_n(&event->error,EOVERFLOW,__ATOMIC_RELEASE);
			complete_all(&event->delivery);
			break;
		}
		__atomic_store_n(&event->delivered,delivered+value,__ATOMIC_RELEASE);
		complete(&event->delivery);
	}
	return 0;
}

static void event_free(virt_file_event*event){
	if(!event)return;
	if(event->worker){
		eventfd_unsubscribe(event->counter,&event->listener);
		__atomic_store_n(&event->stopping,true,__ATOMIC_RELEASE);
		complete_all(&event->ready);
		while(task_join(event->worker,NULL))task_yield();
	}
	file_unref(event->counter);
	free(event);
}

static void vm_unref(virt_file_vm*vm){
	if(!vm||__atomic_sub_fetch(&vm->refs,1,__ATOMIC_ACQ_REL))return;
	for(unsigned i=0;i<VIRT_EVENTS;i++){
		event_free(vm->irqfds[i]);
		event_free(vm->ioevents[i]);
	}
	(void)virt_vm_stop(vm->vm);
	virt_vm_unref(vm->vm);
	mm_object_put(vm->owner);
	free(vm);
}

static int close_vm(file*fo){vm_unref(fo->private);fo->private=NULL;return 0;}
static int close_cpu(file*fo){
	virt_file_cpu*cpu=fo->private;
	virt_vcpu_unref(cpu->cpu);
	vm_unref(cpu->owner);
	free(cpu);
	fo->private=NULL;
	return 0;
}

static int query(virt_engine_info*info,mm_struct*mm,uint64_t address){
	aux_virt_info reply={.version=AUX_VIRT_VERSION,.engine=info->kind,.capabilities=info->capabilities,
		.run_model=info->run_model,.max_vcpus=info->max_vcpus,.ipa_bits=info->max_ipa_bits,
		.max_budget_us=info->max_budget_us,.state_size=info->state_size,.architecture=info->architecture,.max_memory_size=info->max_memory_size};
	return mm_copy_to_user(mm,address,&reply,sizeof(reply))?EFAULT:0;
}

static int event_config(virt_file_vm*vm,mm_struct*mm,uint64_t address,bool irq){
	if(virt_vm_capability(vm->vm,irq?VIRT_CAP_IRQFD:VIRT_CAP_IOEVENTFD))return ENOTSUP;
	aux_virt_event config;
	if(mm_copy_from_user(mm,&config,address,sizeof(config)))return EFAULT;
	if(config.fd<0||config.flags&~(AUX_VIRT_EVENT_REMOVE|(irq?0:AUX_VIRT_EVENT_MATCH)))return EINVAL;
	if(irq&&(config.address||config.data||config.size))return EINVAL;
	if(!irq&&(config.label||(config.size!=1&&config.size!=2&&config.size!=4&&config.size!=8)||
		config.address>UINT64_MAX-config.size))return EINVAL;
	if(!irq&&(config.flags&AUX_VIRT_EVENT_MATCH)&&config.size<8&&config.data>=(UINT64_C(1)<<(config.size*8)))return EINVAL;
	file*counter=fd_get(config.fd);
	if(!counter)return EBADF;
	if(!eventfd_is_file(counter)){file_unref(counter);return EINVAL;}
	int result=mutex_lock(&vm->events_lock);
	if(result){file_unref(counter);return result;}
	virt_file_event**events=irq?vm->irqfds:vm->ioevents;
	unsigned free_slot=VIRT_EVENTS;
	virt_file_event*removed=NULL;
	for(unsigned i=0;i<VIRT_EVENTS;i++){
		virt_file_event*event=events[i];
		if(!event){if(free_slot==VIRT_EVENTS)free_slot=i;continue;}
		bool match=irq?event->config.label==config.label:
			event->config.address==config.address&&event->config.size==config.size&&
			(event->config.flags&AUX_VIRT_EVENT_MATCH)==(config.flags&AUX_VIRT_EVENT_MATCH)&&
			(!(config.flags&AUX_VIRT_EVENT_MATCH)||event->config.data==config.data);
		if(!match)continue;
		if(config.flags&AUX_VIRT_EVENT_REMOVE){
			if(event->counter!=counter)continue;
			events[i]=NULL;
			removed=event;
			goto done;
		}
		result=EEXIST;
		goto done;
	}
	if(config.flags&AUX_VIRT_EVENT_REMOVE){result=ENOENT;goto done;}
	if(free_slot==VIRT_EVENTS){result=ENOSPC;goto done;}
	virt_file_event*event=zalloc(sizeof(*event));
	if(!event){result=ENOMEM;goto done;}
	event->owner=vm;
	event->counter=counter;
	event->config=config;
	if(irq){
		completion_init(&event->ready,"virt-irqfd");
		completion_init(&event->delivery,"virt-irqfd-delivery");
		event->listener=(eventfd_listener){.notify=event_wake,.data=event};
		event->worker=task_create_kernel_ex("virt-irqfd",event_worker,event,TASK_PRIORITY_DEFAULT,false);
		if(!event->worker){result=errno?:ENOMEM;free(event);goto done;}
		result=eventfd_subscribe(counter,&event->listener);
		if(!result)result=task_start(event->worker);
		if(result){
			eventfd_unsubscribe(counter,&event->listener);
			task_free(event->worker);
			free(event);
			goto done;
		}
	}
	events[free_slot]=event;
	counter=NULL;
done:
	mutex_unlock(&vm->events_lock);
	file_unref(counter);
	event_free(removed);
	return result;
}

static int event_flush(virt_file_vm*vm,mm_struct*mm,uint64_t address){
	if(virt_vm_capability(vm->vm,VIRT_CAP_IRQFD))return ENOTSUP;
	aux_virt_event request;
	if(mm_copy_from_user(mm,&request,address,sizeof(request)))return EFAULT;
	if(request.fd<0||!request.data||request.address||request.size||request.flags)return EINVAL;
	file*counter=fd_get(request.fd);
	if(!counter)return EBADF;
	int result=mutex_lock(&vm->events_lock);
	if(result){file_unref(counter);return result;}
	result=ENOENT;
	for(unsigned i=0;i<VIRT_EVENTS;i++){
		virt_file_event*event=vm->irqfds[i];
		if(!event||event->counter!=counter||event->config.label!=request.label)continue;
		result=0;
		while(__atomic_load_n(&event->delivered,__ATOMIC_ACQUIRE)<request.data){
			result=__atomic_load_n(&event->error,__ATOMIC_ACQUIRE);
			if(result)break;
			result=wait_for_completion_timeout(&event->delivery,1000);
			if(result)break;
		}
		break;
	}
	mutex_unlock(&vm->events_lock);
	file_unref(counter);
	return result;
}

static int io_complete(virt_file_cpu*cpu,virt_exit*exit){
	if(exit->reason!=VIRT_EXIT_MMIO_DATA||!exit->mmio.write)return 0;
	virt_file_vm*vm=cpu->owner;
	int result=mutex_lock(&vm->events_lock);
	if(result)return result;
	bool handled=false;
	for(unsigned i=0;i<VIRT_EVENTS;i++){
		virt_file_event*event=vm->ioevents[i];
		if(!event||event->config.address!=exit->mmio.address||event->config.size!=exit->mmio.size||
			((event->config.flags&AUX_VIRT_EVENT_MATCH)&&event->config.data!=exit->mmio.data))continue;
		handled=!eventfd_signal(event->counter,1);
		break;
	}
	mutex_unlock(&vm->events_lock);
	if(!handled)return 0;
	result=virt_vcpu_complete_mmio(cpu->cpu,0,false);
	if(!result){exit->reason=VIRT_EXIT_INTERRUPT;memzero(&exit->arm64,sizeof(exit->arm64));}
	return result;
}

static int run_cpu(virt_file_cpu*cpu,mm_struct*mm,uint64_t address){
	aux_virt_run request;
	if(mm_copy_from_user(mm,&request,address,sizeof(request)))return EFAULT;
	if(request.reserved||request.flags&~(AUX_VIRT_RUN_COMPLETE|AUX_VIRT_RUN_FAULT)||
		((request.flags&AUX_VIRT_RUN_FAULT)&&!(request.flags&AUX_VIRT_RUN_COMPLETE)))return EINVAL;
	int result=0;
	if(request.flags&AUX_VIRT_RUN_COMPLETE)
		result=virt_vcpu_complete_mmio(cpu->cpu,request.data,request.flags&AUX_VIRT_RUN_FAULT);
	if(result)return result;
	result=mutex_lock(&cpu->owner->events_lock);
	if(result)return result;
	for(unsigned i=0;i<VIRT_EVENTS;i++)if(cpu->owner->irqfds[i]){
		result=__atomic_load_n(&cpu->owner->irqfds[i]->error,__ATOMIC_ACQUIRE);
		if(result)break;
	}
	mutex_unlock(&cpu->owner->events_lock);
	if(result)return result;
	virt_exit exit={0};
	result=virt_vcpu_run(cpu->cpu,request.budget_us,&exit);
	if(!result)result=io_complete(cpu,&exit);
	if(result)return result;
	aux_virt_run reply={.reason=exit.reason};
	if(exit.reason==VIRT_EXIT_MMIO_DATA){
		reply.address=exit.mmio.address;
		reply.data=exit.mmio.data;
		reply.size=exit.mmio.size;
		reply.write=exit.mmio.write;
	}else{
		reply.syndrome=exit.arm64.esr;
		reply.fault_address=exit.arm64.far;
		reply.fault_ipa=exit.arm64.hpfar;
	}
	return mm_copy_to_user(mm,address,&reply,sizeof(reply))?EFAULT:0;
}

static int cpu_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*out){
	(void)out;
	virt_file_cpu*cpu=fo->private;
	if(cpu->owner->owner!=mm)return EIO;
	if(action==AUX_VIRT_STOP){if(value)return EINVAL;virt_vcpu_stop(cpu->cpu);return 0;}
	int result=mutex_lock(&cpu->lock);
	if(result)return result;
	if(action==AUX_VIRT_RUN)result=run_cpu(cpu,mm,value);
	else if(action==AUX_VIRT_GET_STATE||action==AUX_VIRT_SET_STATE){
		aux_virt_state state;
		void*data=NULL;
		if(virt_vm_capability(cpu->owner->vm,VIRT_CAP_STATE))result=ENOTSUP;
		else if(mm_copy_from_user(mm,&state,value,sizeof(state)))result=EFAULT;
		else if(state.reserved||state.size!=cpu->owner->info.state_size||state.size>65536)result=EINVAL;
		else if(!(data=malloc(state.size)))result=ENOMEM;
		else if(action==AUX_VIRT_SET_STATE){
			if(mm_copy_from_user(mm,data,state.address,state.size))result=EFAULT;
			else result=virt_vcpu_set_state(cpu->cpu,data,state.size);
		}else{
			result=virt_vcpu_get_state(cpu->cpu,data,state.size);
			if(!result&&mm_copy_to_user(mm,state.address,data,state.size))result=EFAULT;
		}
		free(data);
	}else result=ENOTSUP;
	mutex_unlock(&cpu->lock);
	return result;
}

static const file_operations cpu_ops={.close=close_cpu,.ioctl=cpu_ioctl,.map_user=no_map};

static int publish(file*fo,intn_t*out){
	int fd=fd_reserve(0);
	if(fd<0){file_unref(fo);return -fd;}
	int result=fd_install_reserved(fd,fo,FD_CLOEXEC);
	if(result<0){fd_unreserve(fd);file_unref(fo);return -result;}
	*out=fd;
	return 0;
}

static int create_cpu(virt_file_vm*vm,unsigned id,intn_t*out){
	virt_file_cpu*cpu=zalloc(sizeof(*cpu));
	if(!cpu)return ENOMEM;
	cpu->cpu=virt_vcpu_create(vm->vm,id);
	if(!cpu->cpu){int result=errno?:ENOMEM;free(cpu);return result;}
	file*fo=file_new();
	if(!fo){virt_vcpu_unref(cpu->cpu);free(cpu);return ENOMEM;}
	cpu->owner=vm;
	__atomic_add_fetch(&vm->refs,1,__ATOMIC_RELAXED);
	mutex_init(&cpu->lock,"virt-cpu");
	fo->private=cpu;
	fo->ops=&cpu_ops;
	fo->flags=FILE_RW;
	strlcpy(fo->name,"virt-cpu",sizeof(fo->name));
	return publish(fo,out);
}

static int memory_copy(virt_file_vm*vm,mm_struct*mm,uint64_t address,bool write){
	aux_virt_memory request;
	if(mm_copy_from_user(mm,&request,address,sizeof(request)))return EFAULT;
	if(!request.size||request.size>UINT64_MAX-request.address||
		request.size>UINT64_MAX-request.offset)return EINVAL;
#if UINTPTR_MAX<UINT64_MAX
	if(request.size>SIZE_MAX||request.offset>SIZE_MAX)return EOVERFLOW;
#endif
	int checked=virt_vm_memory_range(vm->vm,request.offset,request.size);
	if(checked)return checked;
	uint8_t data[1024];
	while(request.size){
		size_t bytes=MIN(request.size,(uint64_t)sizeof(data));
		if(write&&mm_copy_from_user(mm,data,request.address,bytes))return EFAULT;
		int result=virt_vm_copy_memory(vm->vm,request.offset,data,bytes,write);
		if(result)return result;
		if(!write&&mm_copy_to_user(mm,request.address,data,bytes))return EFAULT;
		request.size-=bytes;
		request.address+=bytes;
		request.offset+=bytes;
	}
	return 0;
}

static int vm_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*out){
	virt_file_vm*vm=fo->private;
	if(vm->owner!=mm)return EIO;
	switch(action){
		case AUX_VIRT_QUERY:return query(&vm->info,mm,value);
		case AUX_VIRT_CAPABILITY:return value>UINT32_MAX?EINVAL:virt_vm_capability(vm->vm,value);
#if UINTPTR_MAX<UINT64_MAX
		case AUX_VIRT_ALLOC:return value>SIZE_MAX?EOVERFLOW:virt_vm_alloc_memory(vm->vm,value);
#else
		case AUX_VIRT_ALLOC:return virt_vm_alloc_memory(vm->vm,value);
#endif
		case AUX_VIRT_READ:case AUX_VIRT_WRITE:return memory_copy(vm,mm,value,action==AUX_VIRT_WRITE);
		case AUX_VIRT_CPU:return value>=vm->info.max_vcpus?EINVAL:create_cpu(vm,value,out);
		case AUX_VIRT_STOP:return value?EINVAL:virt_vm_stop(vm->vm);
		case AUX_VIRT_RESET:return value?EINVAL:virt_vm_reset(vm->vm);
		case AUX_VIRT_RECLAIM:return value?EINVAL:virt_vm_reclaim_memory(vm->vm);
		case AUX_VIRT_DESTROY:return value?EINVAL:virt_vm_shutdown(vm->vm);
		case AUX_VIRT_BOOT:{
			aux_virt_boot request;
			if(mm_copy_from_user(mm,&request,value,sizeof(request)))return EFAULT;
			if(request.reserved||request.flags&~AUX_VIRT_BOOT_LEND)return EINVAL;
			uint64_t maximum=vm->info.max_memory_size;
			if(!request.dtb_size||request.dtb_size>maximum||request.dtb_offset>maximum||
				request.dtb_size>maximum-request.dtb_offset)return EINVAL;
			if(virt_vm_capability(vm->vm,request.flags&AUX_VIRT_BOOT_LEND?VIRT_CAP_MEMORY_LEND:VIRT_CAP_MEMORY_SHARE))return ENOTSUP;
			virt_boot boot={.address=request.address,.entry=request.entry,.dtb_offset=request.dtb_offset,
				.dtb_size=request.dtb_size,.lend=request.flags&AUX_VIRT_BOOT_LEND};
			return virt_vm_boot(vm->vm,&boot);
		}
		case AUX_VIRT_DOORBELL:{
			aux_virt_event request;
			if(mm_copy_from_user(mm,&request,value,sizeof(request)))return EFAULT;
			if(request.address||request.fd||request.size||request.flags)return EINVAL;
			return virt_vm_doorbell(vm->vm,request.label,request.data);
		}
		case AUX_VIRT_IRQFD:return event_config(vm,mm,value,true);
		case AUX_VIRT_IOEVENTFD:return event_config(vm,mm,value,false);
		case AUX_VIRT_IRQFD_FLUSH:return event_flush(vm,mm,value);
		default:return ENOTSUP;
	}
}

static const file_operations vm_ops={.close=close_vm,.ioctl=vm_ioctl,.map_user=no_map};

static int device_ioctl(file*fo,uint64_t action,uint64_t value,mm_struct*mm,intn_t*out){
	(void)fo;
	if(!mm)return EFAULT;
	if(action==AUX_VIRT_QUERY){
		aux_virt_info request;
		if(mm_copy_from_user(mm,&request,value,sizeof(request)))return EFAULT;
		if(request.version&&request.version!=AUX_VIRT_VERSION)return ENOTSUP;
		virt_engine_info info;
		int result=virt_engine_query(request.engine,&info);
		return result?:query(&info,mm,value);
	}
	if(action!=AUX_VIRT_CREATE)return ENOTSUP;
	aux_virt_create request;
	if(mm_copy_from_user(mm,&request,value,sizeof(request)))return EFAULT;
	virt_vm*core=virt_vm_create(request.engine,request.ipa_bits);
	if(!core)return errno?:ENODEV;
	if(!mm_object_get(mm)){virt_vm_unref(core);return ESRCH;}
	virt_file_vm*vm=zalloc(sizeof(*vm));
	file*file=NULL;
	if(!vm||!(file=file_new())){free(vm);virt_vm_unref(core);mm_object_put(mm);return ENOMEM;}
	vm->refs=1;
	vm->vm=core;
	vm->owner=mm;
	virt_vm_get_info(core,&vm->info);
	mutex_init(&vm->events_lock,"virt-events");
	file->private=vm;
	file->ops=&vm_ops;
	file->flags=FILE_RW;
	strlcpy(file->name,"virt-vm",sizeof(file->name));
	return publish(file,out);
}

static const file_operations device_ops={.ioctl=device_ioctl,.map_user=no_map};

static void register_virt(void){
	int result=devfs_register("virt",FILE_CHAR,makedev(10,233),0600,&device_ops,NULL);
	if(result)log_warn("register device failed: %s",strerror(result));
}

static_assert(AUX_VIRT_EXIT_MMIO==VIRT_EXIT_MMIO_DATA,"virt exit ABI");
static_assert(AUX_VIRT_EXIT_SHUTDOWN==VIRT_EXIT_SHUTDOWN,"virt exit ABI");
static_assert(AUX_VIRT_ENGINE_GUNYAH==VIRT_ENGINE_GUNYAH_UPSTREAM,"virt engine ABI");
static_assert(AUX_VIRT_CAP_STATE==VIRT_CAP_STATE&&AUX_VIRT_CAP_IOEVENTFD==VIRT_CAP_IOEVENTFD,"virt capability ABI");
KERNEL_CONSTRUCTOR(register_virt);
