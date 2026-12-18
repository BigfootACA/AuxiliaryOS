/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"endpoint-private.h"
#include<kernel/interaction/display/display-handoff.h>
#include<errno.h>
#include<stdlib.h>

typedef enum display_handoff_state{
	DISPLAY_HANDOFF_PREPARED,
	DISPLAY_HANDOFF_DRAINING,
	DISPLAY_HANDOFF_DRAINED,
	DISPLAY_HANDOFF_COMMITTING,
}display_handoff_state;

struct display_handoff{
	display_endpoint*endpoint;
	device*device;
	const display_handoff_ops*ops;
	display_handoff_frame frame;
	void*prepared;
	display_handoff_state state;
	bool abandoned;
};

static bool complete_ops(const display_handoff_ops*ops){
	return ops&&ops->prepare&&ops->drain&&ops->rollback&&ops->release&&ops->commit;
}

bool display_endpoint_handoff_supported(display_endpoint*endpoint){
	display_access access;
	if(display_endpoint_access_begin(endpoint,&access))return false;
	display_driver*driver=(display_driver*)access.device->driver;
	const display_handoff_ops*ops=driver&&driver->ops?driver->ops->handoff:NULL;
	bool supported=complete_ops(ops)&&(!ops->supported||ops->supported(access.device));
	display_endpoint_access_end(&access);
	return supported;
}

static int handoff_reservation(display_endpoint*endpoint,mm_pinned_region*memory,bool reserve){
	if(!endpoint||!memory)return EINVAL;
	display_access access;
	int error=display_endpoint_access_begin(endpoint,&access);
	if(error)return error;
	display_driver*driver=(display_driver*)access.device->driver;
	const display_handoff_ops*ops=driver&&driver->ops?driver->ops->handoff:NULL;
	int(*method)(device*,mm_pinned_region*)=!ops?NULL:reserve?ops->reserve:ops->unreserve;
	error=method?method(access.device,memory):0;
	display_endpoint_access_end(&access);
	return error;
}

int display_endpoint_handoff_reserve(display_endpoint*endpoint,mm_pinned_region*memory){
	return handoff_reservation(endpoint,memory,true);
}

int display_endpoint_handoff_unreserve(display_endpoint*endpoint,mm_pinned_region*memory){
	return handoff_reservation(endpoint,memory,false);
}

int display_handoff_prepare(display_endpoint*endpoint,const display_handoff_frame*frame,display_handoff**out){
	if(!endpoint||!frame||!frame->memory||!out)return EINVAL;
	*out=NULL;
	size_t required=0;
	int error=display_mode_required_size(&frame->mode,&required);
	if(error)return error;
	if(required>mm_pinned_size(frame->memory))return EINVAL;
	display_handoff*handoff=zalloc(sizeof(*handoff));
	if(!handoff)return ENOMEM;
	display_access access;
	error=display_endpoint_access_begin(endpoint,&access);
	if(error){
		free(handoff);
		return error;
	}
	display_driver*driver=(display_driver*)access.device->driver;
	const display_handoff_ops*ops=driver&&driver->ops?driver->ops->handoff:NULL;
	uintn_t flags=spinlock_lock_irqsave(&access.screen->lock);
	bool changing=access.screen->changing;
	if(endpoint->handoff_reserved)error=EBUSY;
	else if(changing)error=EBUSY;
	else if(!complete_ops(ops))error=ENOTSUP;
	else __atomic_store_n(&endpoint->handoff_reserved,true,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&access.screen->lock,flags);
	if(!error){
		handoff->endpoint=display_endpoint_ref(endpoint);
		handoff->device=access.device;
		handoff->ops=ops;
		handoff->frame=*frame;
		handoff->frame.memory=mm_pinned_ref(frame->memory);
		if(!handoff->endpoint||!handoff->frame.memory){
			error=EOVERFLOW;
			__atomic_store_n(&endpoint->handoff_reserved,false,__ATOMIC_RELEASE);
		}
		else{
			error=ops->prepare(access.device,&handoff->frame,&handoff->prepared);
			if(error){
				ops->release(access.device,handoff->prepared);
				__atomic_store_n(&endpoint->handoff_reserved,false,__ATOMIC_RELEASE);
			}else endpoint->handoff=handoff;
		}
	}
	display_endpoint_access_end(&access);
	if(error){
		mm_pinned_unref(handoff->frame.memory);
		display_endpoint_put(handoff->endpoint);
		free(handoff);
		return error;
	}
	*out=handoff;
	return 0;
}

int display_handoff_drain(display_handoff*handoff){
	if(!handoff||handoff->state!=DISPLAY_HANDOFF_PREPARED)return EINVAL;
	handoff->state=DISPLAY_HANDOFF_DRAINING;
	int error=handoff->ops->drain(handoff->device,handoff->prepared);
	if(!error)handoff->state=DISPLAY_HANDOFF_DRAINED;
	return error;
}

int display_handoff_rollback(display_handoff*handoff){
	if(!handoff)return EINVAL;
	if(handoff->state==DISPLAY_HANDOFF_COMMITTING)return EBUSY;
	if(handoff->state==DISPLAY_HANDOFF_PREPARED)return 0;
	int error=handoff->ops->rollback(handoff->device,handoff->prepared);
	if(error)return error;
	handoff->state=DISPLAY_HANDOFF_PREPARED;
	return 0;
}

int display_handoff_release(display_handoff*handoff){
	/* A commit failure is terminal too: hardware may already scan this
	 * memory. Keep both the device reservation and its storage pin intact. */
	if(!handoff)return 0;
	if(handoff->state==DISPLAY_HANDOFF_COMMITTING)return EBUSY;
	int error=display_handoff_rollback(handoff);
	if(error)return error;
	handoff->ops->release(handoff->device,handoff->prepared);
	mutex_lock_uninterruptible(&handoff->endpoint->access_lock);
	handoff->endpoint->handoff=NULL;
	__atomic_store_n(&handoff->endpoint->handoff_reserved,false,__ATOMIC_RELEASE);
	mutex_unlock(&handoff->endpoint->access_lock);
	mm_pinned_unref(handoff->frame.memory);
	display_endpoint_put(handoff->endpoint);
	free(handoff);
	return 0;
}

int display_handoff_commit(display_handoff*handoff){
	if(!handoff||handoff->state!=DISPLAY_HANDOFF_DRAINED)return EINVAL;
	handoff->state=DISPLAY_HANDOFF_COMMITTING;
	return handoff->ops->commit(handoff->device,handoff->prepared);
}

void display_handoff_abandon(display_handoff*handoff){
	if(!handoff||handoff->state==DISPLAY_HANDOFF_COMMITTING)return;
	mutex_lock_uninterruptible(&handoff->endpoint->access_lock);
	handoff->abandoned=true;
	mutex_unlock(&handoff->endpoint->access_lock);
}

int display_endpoint_handoff_recover(display_endpoint*endpoint){
	if(!endpoint)return EINVAL;
	mutex_lock_uninterruptible(&endpoint->access_lock);
	display_handoff*handoff=endpoint->handoff;
	int error=!handoff?ENOENT:!handoff->abandoned?EBUSY:0;
	if(!error)handoff->abandoned=false;
	mutex_unlock(&endpoint->access_lock);
	if(error)return error;
	error=display_handoff_release(handoff);
	if(error)display_handoff_abandon(handoff);
	return error;
}
