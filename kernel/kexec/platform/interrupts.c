/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/irq-retirement.h>
#include<kernel/core/irq.h>
#include<kernel/task/sync.h>
#include<errno.h>
#include<string.h>

static mutex retirement_lock=mutex_initiator("irq-retirement-providers");
static list*providers;

int irq_retirement_register(irq_retirement_provider*provider){
	if(!provider||!provider->name||!provider->capture)return EINVAL;
	mutex_lock_uninterruptible(&retirement_lock);
	int error=0;
	for(list*l=list_first(providers);l;l=list_next(l))if(l==&provider->node)error=EEXIST;
	if(!error&&(provider->node.prev||provider->node.next))error=EBUSY;
	if(!error)list_obj_add(&providers,&provider->node);
	mutex_unlock(&retirement_lock);
	return error;
}

int irq_retirement_unregister(irq_retirement_provider*provider){
	if(!provider)return EINVAL;
	mutex_lock_uninterruptible(&retirement_lock);
	int error=ENOENT;
	for(list*l=list_first(providers);l;l=list_next(l))if(l==&provider->node){
		list_obj_strip(&providers,l);
		error=0;
		break;
	}
	mutex_unlock(&retirement_lock);
	return error;
}

int irq_retirement_capture(irq_retirement_state*state){
	if(!state)return EINVAL;
	memset(state,0,sizeof(*state));
	mutex_lock_uninterruptible(&retirement_lock);
	int error=ENOTSUP;
	for(list*l=list_first(providers);l;l=list_next(l)){
		container_val(provider,l,irq_retirement_provider,node);
		irq_retirement_state captured={0};
		int result=provider->capture(&captured);
		if(result==ENODEV||result==ENOTSUP){
			irq_retirement_release(&captured);
			continue;
		}
		if(result){
			irq_retirement_release(&captured);
			error=result;
			break;
		}
		if(!captured.stop||captured.primary!=irq_get_primary_domain()){
			irq_retirement_release(&captured);
			error=EINVAL;
			break;
		}
		*state=captured;
		error=0;
		break;
	}
	mutex_unlock(&retirement_lock);
	return error;
}

void irq_retirement_release(irq_retirement_state*state){
	if(!state)return;
	if(state->release)state->release(state);
	memset(state,0,sizeof(*state));
}

int irq_retirement_stop(const irq_retirement_state*state){
	if(!state||!state->stop||irq_enabled())return EINVAL;
	if(state->primary!=irq_get_primary_domain())return EBUSY;
	return state->stop(state);
}
