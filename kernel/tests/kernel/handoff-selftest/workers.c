/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"handoff-test-private.h"

static int counting_worker(void*context){
	handoff_worker*worker=context;
	while(!__atomic_load_n(&worker->stop,__ATOMIC_ACQUIRE)){
		if(worker->cooperate)sched_handoff_checkpoint();
		__atomic_add_fetch(&worker->counter,1,__ATOMIC_RELEASE);
		task_msleep(1);
	}
	return 0;
}

bool handoff_worker_start(handoff_worker*worker,bool cooperate,int cpu_index){
	*worker=(handoff_worker){.cooperate=cooperate};
	worker->thread=task_create_kernel_ex("handoff-count",counting_worker,worker,TASK_PRIORITY_DEFAULT,false);
	if(!worker->thread)return false;
	if(task_bind_cpu(worker->thread,cpu_index)||task_start(worker->thread)){
		task_free(worker->thread);
		worker->thread=NULL;
		return false;
	}
	worker->started=true;
	return true;
}

void handoff_worker_stop(handoff_worker*worker){
	__atomic_store_n(&worker->stop,1,__ATOMIC_RELEASE);
	if(worker->started){
		handoff_check(!task_join(worker->thread,NULL),"join the counting worker after thaw");
		worker->started=false;
		worker->thread=NULL;
	}
}

bool handoff_wait_counter(const uint32_t*counter,uint32_t previous,uint64_t milliseconds){
	uint64_t deadline=timer_read_milliseconds()+milliseconds;
	while(__atomic_load_n(counter,__ATOMIC_ACQUIRE)==previous){
		if(timer_read_milliseconds()>=deadline)return false;
		task_msleep(1);
	}
	return true;
}

static int user_worker(void*context){
#if defined(HAVE_cpu_context_aarch64)
	handoff_user*user=context;
	cpu_context frame;
	uint64_t base=mm_pinned_phys(user->memory);
	arch_task_init_context(&frame);
	frame.arm64.elr=base;
	frame.arm64.sp=base+2*PAGE_SIZE;
	frame.arm64.spsr=0;
	frame.arm64.x0=base+PAGE_SIZE;
	mm_activate(task_current()->mm);
	arch_user_return(&frame);
#else
	(void)context;
	return ENOTSUP;
#endif
}

bool handoff_user_start_probe(handoff_user*user,const uint8_t*probe,size_t code_size){
	*user=(handoff_user){0};
#if defined(HAVE_cpu_context_aarch64)
	user->memory=mm_pinned_alloc(1);
	mm_struct*mm=mm_new();
	if(!user->memory||!mm){
		mm_unref(mm);
		goto fail;
	}
	uintn_t base=mm_pinned_phys(user->memory);
	if(
		code_size>PAGE_SIZE||mm_map_pinned(mm,base,user->memory,0,PAGE_SIZE,VM_READ|VM_EXEC)||
		mm_map_pinned(mm,base+PAGE_SIZE,user->memory,PAGE_SIZE,PAGE_SIZE,VM_READ|VM_WRITE)
	){
		mm_unref(mm);
		goto fail;
	}
	memcpy(mm_pinned_data(user->memory),probe,code_size);
	cache_inv_ins(mm_pinned_data(user->memory),code_size);
	user->thread=task_create_kernel_ex("handoff-el0",user_worker,user,TASK_PRIORITY_DEFAULT,false);
	if(!user->thread){
		mm_unref(mm);
		goto fail;
	}
	user->thread->mm=mm;
	user->thread->scope=TASK_USER;
	user->thread->signals=signal_state_new();
	if(!user->thread->signals||task_start(user->thread)){
		task_free(user->thread);
		user->thread=NULL;
		goto fail;
	}
	user->started=true;
	return true;
fail:
	mm_pinned_unref(user->memory);
	user->memory=NULL;
#else
	(void)user_worker;
	(void)probe;
	(void)code_size;
#endif
	return false;
}

bool handoff_user_start(handoff_user*user){
#if defined(HAVE_cpu_context_aarch64)
	return handoff_user_start_probe(user,handoff_user_probe_start,handoff_user_probe_end-handoff_user_probe_start);
#else
	*user=(handoff_user){0};
	return false;
#endif
}

void handoff_user_stop(handoff_user*user){
	if(user->memory){
		uint32_t*stop=mm_pinned_data(user->memory)+PAGE_SIZE;
		__atomic_store_n(stop,1,__ATOMIC_RELEASE);
	}
	if(user->started){
		handoff_check(!task_join(user->thread,NULL),"the thawed EL0 spinner exits through its real syscall");
		user->started=false;
		user->thread=NULL;
	}
	mm_pinned_unref(user->memory);
	user->memory=NULL;
}

uint32_t handoff_user_count(handoff_user*user){
	const uint32_t*counter=mm_pinned_data(user->memory)+PAGE_SIZE+sizeof(uint32_t);
	return __atomic_load_n(counter,__ATOMIC_ACQUIRE);
}
