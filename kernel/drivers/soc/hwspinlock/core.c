/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Linux-style hardware spinlock framework
 */

#define TAG "hwspinlock"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/soc/hwspinlock.h>
#include<kernel/core/irq.h>
#include<kernel/core/kernel.h>
#include<kernel/core/driver.h>
#include<kernel/time/timer.h>
#include<platform.h>

#define HWSPINLOCK_RETRY_US 100U

static spinlock hwspinlock_registry_lock=spinlock_initiator;
static hwspinlock_device*hwspinlock_banks;

static bool ranges_overlap(int base,unsigned count,int other,unsigned other_count){
	uint64_t end=(uint64_t)(unsigned)base+count;
	uint64_t other_end=(uint64_t)(unsigned)other+other_count;
	return (unsigned)base<other_end&&(unsigned)other<end;
}

static int find_dynamic_base(unsigned count,int*base){
	unsigned candidate=0;
	bool conflict;
	if(unlikely(!base))return EINVAL;
	do{
		hwspinlock_device*bank;
		conflict=false;
		for(bank=hwspinlock_banks;bank;bank=bank->next){
			uint64_t end=(uint64_t)(unsigned)bank->base_id+bank->num_locks;
			if(!ranges_overlap((int)candidate,count,bank->base_id,bank->num_locks))continue;
			if(end>(uint64_t)INT_MAX+1)return ENOSPC;
			candidate=(unsigned)end;
			conflict=true;
			break;
		}
		if((uint64_t)candidate+count>(uint64_t)INT_MAX+1)return ENOSPC;
	}while(conflict);
	*base=(int)candidate;
	return 0;
}

int hwspin_lock_register(
	hwspinlock_device*bank,device*dev,const hwspinlock_ops*ops,
	int base_id,unsigned num_locks
){
	hwspinlock_device*it;
	int r;
	unsigned i;
	if(unlikely(!bank||!dev||!ops||!ops->trylock||!ops->unlock||!num_locks||num_locks>(unsigned)INT_MAX))RET(EINVAL);
	if(base_id>=0&&(uint64_t)(unsigned)base_id+num_locks>(uint64_t)INT_MAX+1)RET(ERANGE);
	spinlock_lock(&hwspinlock_registry_lock);
	if(bank->registered){
		spinlock_unlock(&hwspinlock_registry_lock);
		RET(EALREADY);
	}
	if(base_id<0){
		r=find_dynamic_base(num_locks,&base_id);
		if(r){
			spinlock_unlock(&hwspinlock_registry_lock);
			RET(r);
		}
	}else for(it=hwspinlock_banks;it;it=it->next)
		if(ranges_overlap(base_id,num_locks,it->base_id,it->num_locks)){
			spinlock_unlock(&hwspinlock_registry_lock);
			RET(EEXIST);
		}
	bank->dev=dev,bank->ops=ops,bank->base_id=base_id;
	bank->num_locks=num_locks;
	for(i=0;i<num_locks;i++){
		bank->lock[i].bank=bank;
		bank->lock[i].requested=false;
		spinlock_init(&bank->lock[i].lock);
	}
	bank->next=hwspinlock_banks;
	hwspinlock_banks=bank;
	bank->registered=true;
	spinlock_unlock(&hwspinlock_registry_lock);
	return 0;
}

int hwspin_lock_unregister(hwspinlock_device*bank){
	hwspinlock_device**at;
	unsigned i;
	if(unlikely(!bank))RET(EINVAL);
	spinlock_lock(&hwspinlock_registry_lock);
	for(at=&hwspinlock_banks;*at&&*at!=bank;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&hwspinlock_registry_lock);
		RET(ENOENT);
	}
	for(i=0;i<bank->num_locks;i++)if(bank->lock[i].requested||spinlock_locked(&bank->lock[i].lock)){
		spinlock_unlock(&hwspinlock_registry_lock);
		RET(EBUSY);
	}
	*at=bank->next;
	bank->next=NULL,bank->registered=false;
	spinlock_unlock(&hwspinlock_registry_lock);
	return 0;
}

static hwspinlock*request_lock_locked(hwspinlock*lock){
	if(!lock||lock->requested)return NULL;
	lock->requested=true;
	return lock;
}

hwspinlock*hwspin_lock_request(void){
	hwspinlock_device*bank;
	hwspinlock*lock=NULL;
	unsigned i;
	spinlock_lock(&hwspinlock_registry_lock);
	for(bank=hwspinlock_banks;bank&&!lock;bank=bank->next)
		for(i=0;i<bank->num_locks;i++)
			if((lock=request_lock_locked(&bank->lock[i])))break;
	spinlock_unlock(&hwspinlock_registry_lock);
	if(!lock)SETERR(ENOSPC);
	return lock;
}

hwspinlock*hwspin_lock_request_specific(unsigned id){
	hwspinlock_device*bank;
	hwspinlock*lock=NULL;
	spinlock_lock(&hwspinlock_registry_lock);
	for(bank=hwspinlock_banks;bank;bank=bank->next){
		unsigned base=(unsigned)bank->base_id;
		if(id>=base&&id-base<bank->num_locks){
			lock=request_lock_locked(&bank->lock[id-base]);
			break;
		}
	}
	spinlock_unlock(&hwspinlock_registry_lock);
	if(!lock)SETERR(bank?EBUSY:ENOENT);
	return lock;
}

int hwspin_lock_free(hwspinlock*lock){
	hwspinlock_device*bank;
	bool found=false;
	if(unlikely(!lock))RET(EINVAL);
	spinlock_lock(&hwspinlock_registry_lock);
	for(bank=hwspinlock_banks;bank;bank=bank->next){
		if(lock>=bank->lock&&lock<bank->lock+bank->num_locks){
			found=true;
			break;
		}
	}
	if(!found||!lock->requested){
		spinlock_unlock(&hwspinlock_registry_lock);
		RET(EINVAL);
	}
	if(spinlock_locked(&lock->lock)){
		spinlock_unlock(&hwspinlock_registry_lock);
		RET(EBUSY);
	}
	lock->requested=false;
	spinlock_unlock(&hwspinlock_registry_lock);
	return 0;
}

int hwspin_lock_to_id(const hwspinlock*lock){
	ptrdiff_t local;
	if(unlikely(!lock||!lock->bank))return -EINVAL;
	local=lock-lock->bank->lock;
	if(local<0||(unsigned)local>=lock->bank->num_locks)return -EINVAL;
	return lock->bank->base_id+(int)local;
}

int hwspin_lock_bust(hwspinlock*lock,unsigned id){
	if(unlikely(!lock||!lock->bank||!lock->bank->ops||!lock->bank->ops->bust))RET(ENOTSUP);
	return lock->bank->ops->bust(lock,id);
}

int __hwspin_trylock(hwspinlock*lock,int mode,uintn_t*flags){
	uintn_t irq_flags=0;
	int acquired;
	if(unlikely(!lock||!lock->bank||!lock->bank->registered||!lock->requested||!lock->bank->ops||(mode==HWLOCK_IRQSTATE&&!flags)))RET(EINVAL);
	if(mode!=0&&mode!=HWLOCK_IRQSTATE)RET(EINVAL);
	if(mode==HWLOCK_IRQSTATE)irq_flags=irq_save();
	/* This kernel's spinlock_trylock returns zero on success. */
	if(spinlock_trylock(&lock->lock)!=0){
		if(mode==HWLOCK_IRQSTATE)irq_restore(irq_flags);
		RET(EBUSY);
	}
	acquired=lock->bank->ops->trylock(lock);
	if(!acquired){
		spinlock_unlock(&lock->lock);
		if(mode==HWLOCK_IRQSTATE)irq_restore(irq_flags);
		RET(EBUSY);
	}
	mem_barrier();
	if(mode==HWLOCK_IRQSTATE)*flags=irq_flags;
	return 0;
}

int __hwspin_lock_timeout(
	hwspinlock*lock,unsigned timeout_ms,int mode,uintn_t*flags
){
	uint64_t start=timer_read_milliseconds(),waited_us=0;
	bool timed=timer_is_initialized();
	int r;
	for(;;){
		r=__hwspin_trylock(lock,mode,flags);
		if(r!=EBUSY)return r;
		if(timed){
			if(timer_read_milliseconds()-start>=timeout_ms)RET(ETIMEDOUT);
		}else if(waited_us>=(uint64_t)timeout_ms*1000)RET(ETIMEDOUT);
		if(lock->bank->ops->relax)lock->bank->ops->relax(lock);
		else cpu_relax();
		usleep(HWSPINLOCK_RETRY_US);
		waited_us+=HWSPINLOCK_RETRY_US;
	}
}

void __hwspin_unlock(hwspinlock*lock,int mode,uintn_t*flags){
	if(unlikely(!lock||!lock->bank||!lock->bank->ops||!lock->bank->ops->unlock||(mode==HWLOCK_IRQSTATE&&!flags)))return;
	mem_barrier();
	lock->bank->ops->unlock(lock);
	spinlock_unlock(&lock->lock);
	if(mode==HWLOCK_IRQSTATE)irq_restore(*flags);
}

static hwspinlock*default_xlate(
	hwspinlock_device*bank,const uint32_t*args,unsigned count
){
	if(!bank||!args||count!=1||args[0]>=bank->num_locks)return NULL;
	return &bank->lock[args[0]];
}

static int of_hwspin_lock_get_id_args(const of_phandle_args*args){
	hwspinlock_device*bank;
	hwspinlock*lock=NULL;
	if(unlikely(!args))return -EINVAL;
	spinlock_lock(&hwspinlock_registry_lock);
	for(bank=hwspinlock_banks;bank;bank=bank->next){
		if(!bank->registered||!bank->dev)continue;
		if(of_node_get_fdt(&bank->dev->of)!=of_node_get_fdt(
			(of_node*)&args->node)||bank->dev->of.node!=args->node.node)continue;
		if(bank->of_xlate)
			lock=bank->of_xlate(bank,args->args,(unsigned)args->args_count);
		else lock=default_xlate(bank,args->args,(unsigned)args->args_count);
		break;
	}
	spinlock_unlock(&hwspinlock_registry_lock);
	return lock?hwspin_lock_to_id(lock):bank?-EINVAL:-EPROBE_DEFER;
}

static int of_hwspin_lock_resolve(of_node*node,const of_phandle_args*args){
	int r=of_hwspin_lock_get_id_args(args);
	if(r==-EPROBE_DEFER)
		device_defer_supplier(device_find_by_node(of_node_get_fdt(node),node->node),&args->node,"hwlocks");
	return r;
}

int of_hwspin_lock_get_id(of_node*node,int index){
	of_phandle_args args;
	int r=of_parse_phandle_with_args(node,"hwlocks","#hwlock-cells",index,&args);
	return r?(r>0?-r:r):of_hwspin_lock_resolve(node,&args);
}

int of_hwspin_lock_get_id_by_name(of_node*node,const char*name){
	of_phandle_args args;
	int r;
	if(unlikely(!name||!name[0]))return -EINVAL;
	r=of_parse_phandle_with_args_by_name(node,"hwlocks","#hwlock-cells","hwlock-names",name,&args);
	return r?(r>0?-r:r):of_hwspin_lock_resolve(node,&args);
}

int of_hwspin_lock_get_id_byname(of_node*node,const char*name){
	return of_hwspin_lock_get_id_by_name(node,name);
}
