/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include"output-private.h"
#include"../core/bridge-chain.h"
#include<kernel/interaction/display/display-present.h>

int display_pipeline_present(device*dev,gfx_bo*bo,const area*damage,display_frame_state*state,bool*retained){
	display_output*output=dev?dev->data:NULL;
	display_frame_state before;
	int r;
	(void)damage;
	if(!output||!bo||!state||!retained)return EINVAL;
	*retained=false;
	CHKRET(mutex_lock(&output->commit_lock));
	if(!output->registered||output->unregistering||!output->active||output->stop_error){
		r=output->stop_error?:ENODEV;
		goto out;
	}
	if(!output->crtc->ops||!output->crtc->ops->atomic_wait||
		!output->crtc->ops->atomic_flush||!output->plane->ops->syncs_scanout){
		r=ENOTSUP;
		goto out;
	}
	const display_timing*timing=&output->timings[output->current_mode];
	if(bo->width!=timing->hdisplay||bo->height!=timing->vdisplay||!bo->cpu){
		r=EINVAL;
		goto out;
	}
	display_layer_view view={.bo=bo,.buffer=bo->cpu,.info={
		.width=bo->width,.height=bo->height,.stride=bo->stride,
		.buffer_size=bo->size,.format=bo->format,
		.state={.visible=true,.opaque=true,.opacity=255},
	}};
	r=output->plane->ops->check?output->plane->ops->check(output->plane,output->crtc,timing,&view,1):0;
	if(r)goto out;
	/* Retire an older legacy commit before measuring this specific submission. */
	r=output->crtc->ops->atomic_wait(output->crtc);
	if(!r)r=display_frame_get(dev,&before);
	if(!r){
		*retained=true;
		r=output->plane->ops->commit(output->plane,output->crtc,timing,&view,1);
	}
	if(!r)r=output->crtc->ops->atomic_flush(output->crtc);
	if(!r){
		display_bridge*bridge=output->connector->bridge;
		size_t count;
		r=display_bridge_chain_count(bridge,&count);
		for(size_t i=0;!r&&i<count;i++,bridge=bridge->next)
			if(bridge->ops&&bridge->ops->atomic_post_flush)r=bridge->ops->atomic_post_flush(bridge);
	}
	if(!r)r=output->crtc->ops->atomic_wait(output->crtc);
	if(!r)r=display_frame_get(dev,state);
	if(!r&&(state->generation!=before.generation||state->done_count==before.done_count||
		(state->source!=DISPLAY_FRAME_TE&&state->source!=DISPLAY_FRAME_VBLANK)))r=ENODATA;
out:
	mutex_unlock(&output->commit_lock);
	return r;
}
