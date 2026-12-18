/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<errno.h>
#include"output-private.h"
#include"../core/bridge-chain.h"
#include<kernel/interaction/display/display-present.h>

static int present_check_locked(display_output*output,const gfx_bo*bo,display_layer_view*view){
	if(!output->registered||output->unregistering||!output->active||output->stop_error){
		return output->stop_error?:ENODEV;
	}
	if(!output->crtc||!output->crtc->ops||!output->crtc->ops->atomic_wait||
		!output->crtc->ops->atomic_flush||!output->plane||!output->plane->ops||
		!output->plane->ops->syncs_scanout||!output->plane->ops->check||
		!output->plane->ops->commit)return ENOTSUP;
	if(!output->timings||output->current_mode>=output->mode_count)return ENODEV;
	const display_timing*timing=&output->timings[output->current_mode];
	struct gfx2d_rect full={.w=bo->width,.h=bo->height};
	if(bo->width!=timing->hdisplay||bo->height!=timing->vdisplay||
		!gfx_bo_rect_valid(bo,&full))return EINVAL;
	*view=(display_layer_view){.bo=(gfx_bo*)bo,.buffer=bo->cpu,.info={
		.width=bo->width,.height=bo->height,.stride=bo->stride,
		.buffer_size=bo->size,.format=bo->format,
		.state={.visible=true,.opaque=true,.opacity=255},
	}};
	return output->plane->ops->check(output->plane,output->crtc,timing,view,1);
}

int display_pipeline_present_check(device*dev,const gfx_bo*bo){
	display_output*output=dev?dev->data:NULL;
	if(!output||!bo)return EINVAL;
	CHKRET(mutex_lock(&output->present_check_lock));
	display_layer_view view;
	int r=present_check_locked(output,bo,&view);
	mutex_unlock(&output->present_check_lock);
	return r;
}

int display_pipeline_present_stop(device*dev){
	return dev&&dev->data?display_output_quiesce_checked(dev->data):EINVAL;
}

int display_pipeline_present(device*dev,gfx_bo*bo,const area*damage,display_frame_state*state,bool*retained){
	display_output*output=dev?dev->data:NULL;
	display_frame_state before;
	(void)damage;
	if(!output||!bo||!state||!retained)return EINVAL;
	*retained=false;
	CHKRET(mutex_lock(&output->commit_lock));
	display_layer_view view;
	int r=present_check_locked(output,bo,&view);
	if(r)goto out;
	const display_timing*timing=&output->timings[output->current_mode];
	/* Retire an older legacy commit before measuring this specific submission. */
	r=output->crtc->ops->atomic_wait(output->crtc);
	if(!r)r=display_frame_get(dev,&before);
	if(!r){
		r=output->plane->ops->commit(output->plane,output->crtc,timing,&view,1);
		if(!r)*retained=true;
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
