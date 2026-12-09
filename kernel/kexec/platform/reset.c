/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<kernel/core/reset-handoff.h>
#include<kernel/task/sync.h>
#include<errno.h>
#include<string.h>

static mutex reset_lock=mutex_initiator("reset-handoff-providers");
static list*providers;

int reset_handoff_register(reset_handoff_provider*provider){
	if(!provider||!provider->name||!provider->snapshot)return EINVAL;
	mutex_lock_uninterruptible(&reset_lock);
	int error=0;
	for(list*l=list_first(providers);l;l=list_next(l))if(l==&provider->node)error=EEXIST;
	if(!error&&((provider->node.prev)||(provider->node.next)))error=EBUSY;
	if(!error)list_obj_insert(&providers,&provider->node);
	mutex_unlock(&reset_lock);
	return error;
}

int reset_handoff_unregister(reset_handoff_provider*provider){
	if(!provider)return EINVAL;
	mutex_lock_uninterruptible(&reset_lock);
	int error=ENOENT;
	for(list*l=list_first(providers);l;l=list_next(l))if(l==&provider->node){
		list_obj_strip(&providers,l);
		error=0;
		break;
	}
	mutex_unlock(&reset_lock);
	return error;
}

int reset_handoff_capture(reset_handoff_state*state){
	if(!state)return EINVAL;
	memset(state,0,sizeof(*state));
	mutex_lock_uninterruptible(&reset_lock);
	int error=ENOTSUP;
	for(list*l=list_first(providers);l;l=list_next(l)){
		container_val(provider,l,reset_handoff_provider,node);
		reset_handoff_state captured={0};
		int result=provider->snapshot(&captured);
		if(result==ENODEV||result==ENOTSUP)continue;
		if(result){
			error=result;
			break;
		}
		if((captured.conduit!=RESET_HANDOFF_SMC&&captured.conduit!=RESET_HANDOFF_HVC)||!captured.cold||!captured.power_off){
			error=EINVAL;
			break;
		}
		*state=captured;
		error=0;
		break;
	}
	mutex_unlock(&reset_lock);
	return error;
}
