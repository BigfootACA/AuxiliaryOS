/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include"output-private.h"
#include"../core/bridge-chain.h"
#include<kernel/core/log.h>
#include<kernel/interaction/display/display-handoff.h>

#define DISPLAY_OUTPUT_INITIAL_MODE_CAPACITY 16U

const display_timing display_default_timings[]={
	{
		.id=0,
		.clock_khz=25175,
		.hdisplay=640,
		.hsync_start=656,
		.hsync_end=752,
		.htotal=800,
		.vdisplay=480,
		.vsync_start=490,
		.vsync_end=492,
		.vtotal=525,
		.flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC,
	},{
		.id=1,
		.clock_khz=40000,
		.hdisplay=800,
		.hsync_start=840,
		.hsync_end=968,
		.htotal=1056,
		.vdisplay=600,
		.vsync_start=601,
		.vsync_end=605,
		.vtotal=628,
		.flags=DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC,
	},{
		.id=2,
		.clock_khz=65000,
		.hdisplay=1024,
		.hsync_start=1048,
		.hsync_end=1184,
		.htotal=1344,
		.vdisplay=768,
		.vsync_start=771,
		.vsync_end=777,
		.vtotal=806,
		.flags=DISPLAY_TIMING_NHSYNC|DISPLAY_TIMING_NVSYNC|DISPLAY_TIMING_PREFERRED,
	},{
		.id=3,
		.clock_khz=74250,
		.hdisplay=1280,
		.hsync_start=1390,
		.hsync_end=1430,
		.htotal=1650,
		.vdisplay=720,
		.vsync_start=725,
		.vsync_end=730,
		.vtotal=750,
		.flags=DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC,
	},{
		.id=4,
		.clock_khz=148500,
		.hdisplay=1920,
		.hsync_start=2008,
		.hsync_end=2052,
		.htotal=2200,
		.vdisplay=1080,
		.vsync_start=1084,
		.vsync_end=1089,
		.vtotal=1125,
		.flags=DISPLAY_TIMING_PHSYNC|DISPLAY_TIMING_PVSYNC,
	},
};

const size_t display_default_timing_count=ARRAYLEN(display_default_timings);

static bool display_output_timing_valid(const display_timing*mode){
	return mode&&mode->clock_khz&&mode->hdisplay&&mode->vdisplay&&
		mode->hdisplay<=mode->hsync_start&&mode->hsync_start<=mode->hsync_end&&
		mode->hsync_end<=mode->htotal&&mode->vdisplay<=mode->vsync_start&&
		mode->vsync_start<=mode->vsync_end&&mode->vsync_end<=mode->vtotal;
}

int display_output_timing_check(const display_timing*mode){
	if(unlikely(!display_output_timing_valid(mode)))RET(EINVAL);
	return 0;
}

static int display_output_detect_timings(
	display_connector*connector,display_timing**timings,size_t*count
){
	display_timing*candidate;
	size_t capacity=DISPLAY_OUTPUT_INITIAL_MODE_CAPACITY,required;
	int r;
	if(unlikely(!connector||!timings||!count))RET(EINVAL);
	*timings=NULL,*count=0;
	if(!connector->ops||!connector->ops->get_modes)return 0;
	for(;;){
		if(unlikely(capacity>INT_MAX||capacity>SIZE_MAX/sizeof(*candidate)))RET(EOVERFLOW);
		if(unlikely(!(candidate=zalloc(capacity*sizeof(*candidate)))))RET(ENOMEM);
		r=connector->ops->get_modes(connector,candidate,capacity);
		if(!r||r==-ENODEV){
			free(candidate);
			return 0;
		}
		if(r<0){
			free(candidate);
			return -r;
		}
		required=(size_t)r;
		for(size_t i=0;i<MIN(required,capacity);i++)if(!display_output_timing_valid(&candidate[i])){
			free(candidate);
			return r==ENODEV?0:r;
		}
		if(required<capacity){
			*timings=candidate,*count=required;
			return 0;
		}
		free(candidate);
		if(required>capacity)capacity=required;
		else if(capacity<INT_MAX/2U)capacity*=2U;
		else if(capacity<(size_t)INT_MAX)capacity=INT_MAX;
		else RET(EOVERFLOW);
	}
}

static int display_output_copy_timings(
	const display_timing*source,size_t count,display_timing**timings
){
	if(unlikely(!source||!count||!timings))RET(EINVAL);
	if(unlikely(count>SIZE_MAX/sizeof(**timings)))RET(EOVERFLOW);
	if(unlikely(!(*timings=zalloc(count*sizeof(**timings)))))RET(ENOMEM);
	memcpy(*timings,source,count*sizeof(**timings));
	return 0;
}

int display_output_bridge_mode_valid(display_bridge*bridge,const display_timing*mode){
	size_t count;
	int r;
	CHKRET(display_bridge_chain_count(bridge,&count));
	for(size_t i=0;i<count;i++,bridge=bridge->next){
		if(bridge->ops&&bridge->ops->mode_valid){
			r=bridge->ops->mode_valid(bridge,mode);
			if(r)return r;
		}
	}
	return 0;
}

static int display_bridge_pre_enable(display_bridge*bridge,const display_timing*mode){
	display_bridge*entry;
	size_t count;
	int r;
	CHKRET(display_bridge_chain_count(bridge,&count));
	while(count--){
		entry=display_bridge_chain_at(bridge,count);
		if(!entry||!entry->ops||!entry->ops->atomic_pre_enable)continue;
		r=entry->ops->atomic_pre_enable(entry,mode);
		if(r)return r;
	}
	return 0;
}

static int display_bridge_enable(display_bridge*bridge,const display_timing*mode){
	size_t count;
	int r;
	CHKRET(display_bridge_chain_count(bridge,&count));
	for(size_t i=0;i<count;i++,bridge=bridge->next){
		if(bridge->ops&&bridge->ops->atomic_enable){
			r=bridge->ops->atomic_enable(bridge,mode);
			if(r)return r;
		}
	}
	return 0;
}

static void display_bridge_disable(display_bridge*bridge){
	display_bridge*entry,*head=bridge;
	size_t count;
	if(display_bridge_chain_count(bridge,&count))return;
	for(size_t i=0;i<count;i++,bridge=bridge->next)if(bridge->ops&&bridge->ops->atomic_disable)
		bridge->ops->atomic_disable(bridge);
	while(count--){
		entry=display_bridge_chain_at(head,count);
		if(entry&&entry->ops&&entry->ops->atomic_post_disable)
			entry->ops->atomic_post_disable(entry);
	}
}

static int display_output_stop_locked(display_output *output, bool checked)
{
	display_bridge *bridge;
	bool changed;
	int r;

	if (!output)
		return EINVAL;
	if (checked && (!output->crtc || !output->crtc->ops ||
	    !output->crtc->ops->atomic_disable_checked || !output->plane ||
	    !output->plane->ops || !output->plane->ops->disable_checked))
		return ENOTSUP;
	bridge = output->connector ? output->connector->bridge : NULL;
	changed = output->active || output->hardware_composed ||
		(output->crtc && output->crtc->enabled) ||
		(output->encoder && output->encoder->enabled);
	if (output->crtc && output->crtc->ops && (checked || output->crtc->enabled)) {
		if (output->crtc->ops->atomic_disable_checked) {
			r = output->crtc->ops->atomic_disable_checked(output->crtc);
			if (r) {
				output->stop_error = r;
				return r;
			}
		} else if (output->crtc->ops->atomic_disable) {
			output->crtc->ops->atomic_disable(output->crtc);
		}
	}
	if ((checked || output->active || output->hardware_composed) &&
	    output->plane && output->plane->ops) {
		if (output->plane->ops->disable_checked) {
			r = output->plane->ops->disable_checked(output->plane, output->crtc);
			if (r) {
				output->stop_error = r;
				return r;
			}
		} else if (output->plane->ops->disable) {
			output->plane->ops->disable(output->plane, output->crtc);
		}
	}
	if (output->active)
		display_bridge_disable(bridge);
	if (output->encoder && output->encoder->enabled && output->encoder->ops &&
	    output->encoder->ops->atomic_disable)
		output->encoder->ops->atomic_disable(output->encoder);
	output->active = false;
	output->hardware_composed = false;
	output->stop_error = 0;
	if (output->crtc)
		output->crtc->enabled = false;
	if (output->encoder)
		output->encoder->enabled = false;
	if (changed)
		output->generation++;
	if(output->plane&&output->plane->ops&&output->plane->ops->disable_checked&&
		output->crtc&&output->crtc->ops&&output->crtc->ops->atomic_disable_checked)
		display_present_quiesced(output->dev);
	return 0;
}

int display_output_disable_locked(display_output *output)
{
	return display_output_stop_locked(output, false);
}

int display_output_quiesce_checked(display_output *output)
{
	int r;

	if (!output)
		return EINVAL;
	r = mutex_lock(&output->commit_lock);
	if (r)
		return r;
	if (!output->registered)
		r = ENODEV;
	else if (output->link_updating)
		r = EBUSY;
	else
		r = display_output_stop_locked(output, true);
	mutex_unlock(&output->commit_lock);
	return r;
}

static int display_output_detect_locked(
	display_output*output,display_connector_status*status
){
	display_connector_status detected;
	if(unlikely(!output||!output->connector))RET(EINVAL);
	detected=output->connector->status;
	if(output->connector->ops&&output->connector->ops->detect)
		detected=output->connector->ops->detect(output->connector);
	if(unlikely(detected>DISPLAY_CONNECTOR_STATUS_DISCONNECTED))RET(EINVAL);
	if(output->connector->status!=detected){
		output->connector->status=detected;
		output->generation++;
	}
	if (detected == DISPLAY_CONNECTOR_STATUS_DISCONNECTED) {
		int r = display_output_disable_locked(output);

		if (r)
			return r;
	}
	if(status)*status=detected;
	return 0;
}

int display_output_detect(display_output*output,display_connector_status*status){
	int r;
	if(unlikely(!output))RET(EINVAL);
	CHKRET(mutex_lock(&output->commit_lock));
	if(unlikely(!output->registered||output->unregistering))r=ENODEV;
	else r=display_output_detect_locked(output,status);
	mutex_unlock(&output->commit_lock);
	return r;
}

int display_output_disable(display_output*output){
	int r=0;
	if(unlikely(!output))RET(EINVAL);
	CHKRET(mutex_lock(&output->commit_lock));
	if(unlikely(!output->registered||output->unregistering))r=ENODEV;
	else
		r = display_output_disable_locked(output);
	mutex_unlock(&output->commit_lock);
	return r;
}

int display_output_enable_locked(display_output*output,size_t index){
	const display_timing*mode=&output->timings[index];
	display_bridge*bridge=output->connector->bridge;
	int r;
	if((r=display_bridge_pre_enable(bridge,mode))!=0){
		display_bridge_disable(bridge);
		return r;
	}
	if(output->encoder->ops&&output->encoder->ops->atomic_enable){
		r=output->encoder->ops->atomic_enable(output->encoder,mode);
		if(r)goto fail_bridge;
	}
	output->encoder->enabled=true;
	if(output->crtc->ops&&output->crtc->ops->atomic_enable){
		r=output->crtc->ops->atomic_enable(output->crtc,mode);
		if(r)goto fail_encoder;
	}
	output->crtc->enabled=true;
	if((r=display_bridge_enable(bridge,mode))!=0)goto fail_crtc;
	output->current_mode=index;
	output->active=true;
	output->generation++;
	return 0;
fail_crtc:
	if (output->crtc->ops && output->crtc->ops->atomic_disable_checked) {
		int stop = output->crtc->ops->atomic_disable_checked(output->crtc);

		if (stop) {
			output->stop_error = stop;
			return stop;
		}
	} else if (output->crtc->ops && output->crtc->ops->atomic_disable) {
		output->crtc->ops->atomic_disable(output->crtc);
	}
	output->crtc->enabled=false;
fail_encoder:
	if(output->encoder->ops&&output->encoder->ops->atomic_disable)
		output->encoder->ops->atomic_disable(output->encoder);
	output->encoder->enabled=false;
fail_bridge:
	display_bridge_disable(bridge);
	return r;
}

int display_output_set_timing(display_output*output,size_t index){
	const display_timing*mode;
	display_bridge*bridge;
	display_connector_status status;
	size_t previous;
	bool restore;
	bool invalid;
	int r,rollback;
	if(unlikely(!output))RET(EINVAL);
	CHKRET(mutex_lock(&output->commit_lock));
	invalid=!output->pipeline||!output->crtc||!output->encoder||!output->connector||
		!output->registered || output->unregistering || output->link_updating ||
		index >= output->mode_count;
	if(unlikely(invalid)){
		r=ENODEV;
		goto out;
	}
	mode=&output->timings[index],bridge=output->connector->bridge;
	if((r=display_output_timing_check(mode))!=0)goto out;
	if((r=display_output_detect_locked(output,&status))!=0)goto out;
	if(status==DISPLAY_CONNECTOR_STATUS_DISCONNECTED){
		r=ENODEV;
		goto out;
	}
	if(output->connector->ops&&output->connector->ops->mode_valid){
		r=output->connector->ops->mode_valid(output->connector,mode);
		if(r)goto out;
	}
	if(output->encoder->ops&&output->encoder->ops->mode_valid){
		r=output->encoder->ops->mode_valid(output->encoder,mode);
		if(r)goto out;
	}
	if(output->crtc->ops&&output->crtc->ops->mode_valid){
		r=output->crtc->ops->mode_valid(output->crtc,mode);
		if(r)goto out;
	}
	if((r=display_output_bridge_mode_valid(bridge,mode))!=0)goto out;
	if (output->active && !output->stop_error && output->current_mode == index) {
		r=0;
		goto out;
	}
	previous=output->current_mode;
	restore=output->active&&previous<output->mode_count;
	if (output->active || output->crtc->enabled || output->encoder->enabled) {
		r = display_output_disable_locked(output);
		if (r)
			goto out;
	}
	r=display_output_enable_locked(output,index);
	if (r && restore && !output->crtc->enabled && !output->encoder->enabled) {
		rollback=display_output_enable_locked(output,previous);
		if(rollback)dev_error(
			output->dev,"failed to restore display mode %zu: %s",
			previous,strerror(rollback)
		);
	}
out:
	mutex_unlock(&output->commit_lock);
	return r;
}

int display_output_update_link(display_output *output,
			       int (*update)(void *private), void *private)
{
	const display_timing *mode;
	display_connector_status status;
	int error;

	if (!output || !update)
		return EINVAL;
	error = mutex_lock(&output->commit_lock);
	if (error)
		return error;
	if (!output->registered || output->unregistering || output->link_updating) {
		error = ENODEV;
		goto out;
	}
	error = display_output_disable_locked(output);
	if (error)
		goto out;
	error = update(private);
	if (error)
		goto out;
	error = display_output_detect_locked(output, &status);
	if (error || status == DISPLAY_CONNECTOR_STATUS_DISCONNECTED)
		goto out;
	if (!output->mode_count)
		goto out;
	mode = &output->timings[output->current_mode];
	if (output->connector->ops && output->connector->ops->mode_valid)
		error = output->connector->ops->mode_valid(output->connector, mode);
	if (!error && output->encoder->ops && output->encoder->ops->mode_valid)
		error = output->encoder->ops->mode_valid(output->encoder, mode);
	if (!error && output->crtc->ops && output->crtc->ops->mode_valid)
		error = output->crtc->ops->mode_valid(output->crtc, mode);
	if (!error)
		error = display_output_bridge_mode_valid(output->connector->bridge, mode);
	if (!error)
		error = display_output_enable_locked(output, output->current_mode);
out:
	mutex_unlock(&output->commit_lock);
	return error;
}

struct display_link_modes {
	display_timing *timings;
	display_mode *modes;
	void *scanout;
	dma_addr_t dma;
	size_t size;
	size_t count;
	size_t selected;
};

static void display_link_modes_free(device *dev, struct display_link_modes *modes)
{
	if (modes->scanout)
		dma_free_coherent(dev, modes->size, modes->scanout, modes->dma);
	free(modes->timings);
	free(modes->modes);
	memzero(modes, sizeof(*modes));
	modes->dma = UINT64_MAX;
}

static bool display_link_timing_equal(display_timing a, display_timing b)
{
	a.id = b.id = 0;
	a.flags &= ~DISPLAY_TIMING_PREFERRED;
	b.flags &= ~DISPLAY_TIMING_PREFERRED;
	return !memcmp(&a, &b, sizeof(a));
}

static int display_link_mode_valid(display_output *output,
				   const display_timing *timing)
{
	int r = display_output_timing_check(timing);

	if (!r && output->connector->ops && output->connector->ops->mode_valid)
		r = output->connector->ops->mode_valid(output->connector, timing);
	if (!r && output->encoder->ops && output->encoder->ops->mode_valid)
		r = output->encoder->ops->mode_valid(output->encoder, timing);
	if (!r && output->crtc->ops && output->crtc->ops->mode_valid)
		r = output->crtc->ops->mode_valid(output->crtc, timing);
	if (!r)
		r = display_output_bridge_mode_valid(output->connector->bridge, timing);
	return r;
}

static int display_link_modes_read(display_output *output,
				   const display_timing *retained,
				   struct display_link_modes *modes)
{
	size_t count, required;
	display_connector_status status;
	bool preferred = false, matched = false;
	int r;

	r = display_output_detect_timings(output->connector, &modes->timings, &count);
	if (r)
		return r;
	r = display_output_detect_locked(output, &status);
	if (r)
		return r;
	if (status == DISPLAY_CONNECTOR_STATUS_DISCONNECTED) {
		free(modes->timings);
		modes->timings = NULL;
		return 0;
	}
	if (!count) {
		if (output->connector->require_modes)
			return ENODATA;
		count = display_default_timing_count;
		r = display_output_copy_timings(display_default_timings, count,
						&modes->timings);
		if (r)
			return r;
	}
	if (count > SIZE_MAX / sizeof(*modes->modes))
		return EOVERFLOW;
	modes->modes = zalloc(count * sizeof(*modes->modes));
	if (!modes->modes)
		return ENOMEM;
	for (size_t i = 0; i < count; i++) {
		display_timing timing = modes->timings[i];
		display_mode *mode = &modes->modes[modes->count];
		uint64_t refresh;

		if (display_link_mode_valid(output, &timing))
			continue;
		refresh = (uint64_t)timing.clock_khz * 1000000 /
			((uint64_t)timing.htotal * timing.vtotal);
		if (timing.flags & DISPLAY_TIMING_INTERLACE)
			refresh *= 2;
		*mode = (display_mode) {
			.id = (uint32_t)modes->count,
			.width = timing.hdisplay,
			.height = timing.vdisplay,
			.stride = (size_t)timing.hdisplay * 4,
			.refresh_millihz = (uint32_t)MIN(refresh, UINT32_MAX),
			.format = FORMAT_BGRA8888,
			.flags = timing.flags & DISPLAY_TIMING_PREFERRED ?
				DISPLAY_MODE_PREFERRED : 0,
		};
		r = display_mode_required_size(mode, &required);
		if (r)
			return r;
		if (required > dma_max_coherent_size(output->dev))
			continue;
		mode->buffer_length = required;
		modes->size = MAX(modes->size, required);
		if (retained && display_link_timing_equal(timing, *retained)) {
			modes->selected = modes->count;
			matched = true;
		} else if (!matched && !preferred &&
			   (timing.flags & DISPLAY_TIMING_PREFERRED)) {
			modes->selected = modes->count;
			preferred = true;
		}
		timing.id = mode->id;
		modes->timings[modes->count++] = timing;
	}
	if (!modes->count)
		return ENOTSUP;
	modes->scanout = dma_alloc_coherent(output->dev, modes->size, &modes->dma);
	if (modes->scanout)
		return 0;
	r = errno ?: ENOMEM;
	dev_error(output->dev, "failed to allocate %zu-byte coherent scanout: %s",
		  modes->size, strerror(r));
	return r;
}

int display_output_refresh_link(display_output *output,
				int (*update)(void *private), void *private)
{
	struct display_link_modes next = { .dma = UINT64_MAX }, old;
	display_timing retained, *previous = NULL;
	display_connector_status status = DISPLAY_CONNECTOR_STATUS_UNKNOWN;
	bool old_owned;
	device *dev;
	int error, link_error;

	if (!output || !update)
		return EINVAL;
	error = mutex_lock(&output->commit_lock);
	if (error)
		return error;
	if (!output->registered || output->unregistering || output->link_updating) {
		error = EBUSY;
		goto out;
	}
	error = display_output_disable_locked(output);
	if (error)
		goto out;
	output->link_updating = true;
	dev = output->dev;
	if (output->current_mode < output->mode_count) {
		retained = output->timings[output->current_mode];
		previous = &retained;
	}
	link_error = update(private);
	if (!link_error)
		link_error = display_output_detect_locked(output, &status);
	if (!link_error && status != DISPLAY_CONNECTOR_STATUS_DISCONNECTED)
		link_error = display_link_modes_read(output, previous, &next);
	if (link_error)
		display_link_modes_free(dev, &next);
	mutex_unlock(&output->commit_lock);
	/* Client removal may enter display operations, so hold no commit lock. */
	if (output->display.registered) {
		error = display_device_unregister(&output->display);
		if (error) {
			display_link_modes_free(dev, &next);
			(void)mutex_lock_uninterruptible(&output->commit_lock);
			output->link_updating = false;
			goto out;
		}
	}
	(void)mutex_lock_uninterruptible(&output->commit_lock);
	old = (struct display_link_modes) {
		.timings = output->timings, .modes = output->modes,
		.scanout = output->scanout, .dma = output->scanout_dma,
		.size = output->scanout_size,
	};
	old_owned = output->owns_modes;
	output->timings = next.timings;
	output->modes = next.modes;
	output->mode_count = next.count;
	output->current_mode = next.selected;
	output->scanout = next.scanout;
	output->scanout_dma = next.dma;
	output->scanout_size = next.size;
	output->owns_modes = true;
	output->generation++;
	error = next.count ? display_output_enable_locked(output, next.selected) : 0;
	mutex_unlock(&output->commit_lock);
	if (!old_owned) {
		old.timings = NULL;
		old.modes = NULL;
	}
	display_link_modes_free(dev, &old);
	if (!error && next.count) {
		display_device_set_physical_size(&output->display, output->connector->width_mm,
						 output->connector->height_mm);
		error = display_device_init(&output->display, dev, next.scanout,
					    next.size, next.modes, next.count, next.selected);
	}
	(void)mutex_lock_uninterruptible(&output->commit_lock);
	if (error) {
		int stop = display_output_disable_locked(output);

		if (stop)
			error = stop;
	}
	output->link_updating = false;
	if (!error)
		error = link_error;
out:
	mutex_unlock(&output->commit_lock);
	return error;
}

static int display_pipeline_set_mode(device*dev,const display_mode*mode){
	display_output*output=dev?dev->data:NULL;
	if(unlikely(!output||!mode))RET(EINVAL);
	for(size_t i=0;i<output->mode_count;i++)
		if(output->modes[i].id==mode->id)return display_output_set_timing(output,i);
	RET(ENOENT);
}

static int display_compose_prefix(display_output*output,const display_timing*mode,
	const display_layer_view*layers,size_t count,size_t*software){
	display_plane*plane=output->plane;
	screen*scr=&output->display.screen;
	display_layer_view*views;
	area full={{0,0},{scr->width,scr->height}};
	int r=ENOTSUP;
	if(count<2||plane->max_layers<2||!plane->ops->check)return ENOTSUP;
	size_t capacity=MIN(count,plane->max_layers);
	if(!(views=calloc(capacity,sizeof(*views))))return ENOMEM;
	views[0]=(display_layer_view){.buffer=scr->buffer,.info={
		.state={.visible=true,.opaque=true,.opacity=255},
		.width=scr->width,.height=scr->height,.stride=scr->stride,
		.buffer_size=scr->buffer_size,.format=scr->format,
	}};
	for(size_t prefix=count-capacity+1;prefix<count;prefix++){
		size_t n=count-prefix+1;
		memcpy(views+1,layers+prefix,(n-1)*sizeof(*views));
		r=plane->ops->check(plane,output->crtc,mode,views,n);
		if(r==ENOTSUP||r==EBUSY)continue;
		if(r)break;
		/* A contiguous bottom group preserves alpha and z order above it. */
		r=display_software_compose(scr,layers,prefix,&full);
		if(!r)r=plane->ops->commit(plane,output->crtc,mode,views,n);
		if(!r)*software=prefix;
		break;
	}
	free(views);
	return r;
}

static int display_pipeline_compose(device*dev,const display_layer_view*layers,size_t layer_count,const area*dirty){
	display_output*output=dev?dev->data:NULL;
	const display_timing*mode;
	bool composed;
	bool invalid;
	size_t software=0;
	int r;
	(void)dirty;
	if(unlikely(!output))RET(ENODEV);
	r=display_flush_is_nonblocking(dev)?mutex_trylock(&output->commit_lock):
		mutex_lock(&output->commit_lock);
	if(r)return r==EBUSY?EAGAIN:r;
	if (output->stop_error) {
		r = output->stop_error;
		goto out;
	}
	invalid=!output->plane||!output->active||output->current_mode>=output->mode_count;
	if(unlikely(invalid)){
		r=ENODEV;
		goto out;
	}
	mode=&output->timings[output->current_mode];
	if(layer_count>output->plane->max_layers){
		r=ENOTSUP;
		goto fallback;
	}
	if(output->plane->ops->check){
		r=output->plane->ops->check(output->plane,output->crtc,mode,layers,layer_count);
		if(r){
			goto fallback;
		}
	}
	r=output->plane->ops->commit(output->plane,output->crtc,mode,layers,layer_count);
fallback:
	if(r==ENOTSUP||r==EBUSY)
		r=display_compose_prefix(output,mode,layers,layer_count,&software);
	if(r==EAGAIN)goto out;
	composed=r==0;
	if(output->hardware_composed!=composed)output->generation++;
	output->hardware_composed=composed;
	if(composed&&(!output->composition_logged||output->composition_layers!=layer_count||
		output->software_layers!=software)){
		dev_printf(dev,output->composition_logged?LOG_DEBUG:LOG_INFO,
			"display planes: hardware=%zu software=%zu",layer_count-software,software);
		output->composition_logged=true;
		output->composition_layers=layer_count,output->software_layers=software;
	}
out:
	mutex_unlock(&output->commit_lock);
	return r;
}

static int display_pipeline_flush(device*dev,const area*dirty){
	display_output*output=dev?dev->data:NULL;
	display_layer_view view;
	screen*scr;
	const display_timing*mode;
	bool invalid;
	int r;
	(void)dirty;
	if(unlikely(!output))RET(ENODEV);
	r=display_flush_is_nonblocking(dev)?mutex_trylock(&output->commit_lock):
		mutex_lock(&output->commit_lock);
	if(r)return r==EBUSY?EAGAIN:r;
	if (output->stop_error) {
		r = output->stop_error;
		goto out;
	}
	scr=&output->display.screen;
	invalid=!output->display.registered||!output->active||!output->plane||
		!screen_check(scr)||output->current_mode>=output->mode_count;
	if(unlikely(invalid)){
		r=ENODEV;
		goto out;
	}
	mode=&output->timings[output->current_mode];
	if(!output->display.layers_managed||!output->hardware_composed){
		view=(display_layer_view){
			.info={
				.id=0,
				.state={
					.opacity=255,
					.visible=true,
					.opaque=true,
				},
				.buffer_size=scr->buffer_size,
				.width=scr->width,
				.height=scr->height,
				.stride=scr->stride,
				.format=scr->format,
			},
			.buffer=scr->buffer,
		};
		r=output->plane->ops->commit(output->plane,output->crtc,mode,&view,1);
		if(r)goto out;
	}
	if(!output->plane->ops->syncs_scanout)
		dma_sync_single_for_device(dev,output->scanout_dma,
			output->scanout_size,DMA_TO_DEVICE);
	if(output->crtc->ops&&output->crtc->ops->atomic_flush)
		r=output->crtc->ops->atomic_flush(output->crtc);
	else r=0;
	if(!r){
		display_bridge*bridge=output->connector->bridge;
		size_t count;
		r=display_bridge_chain_count(bridge,&count);
		for(size_t i=0;!r&&i<count;i++,bridge=bridge->next)
			if(bridge->ops&&bridge->ops->atomic_post_flush)r=bridge->ops->atomic_post_flush(bridge);
	}
out:
	mutex_unlock(&output->commit_lock);
	return r;
}

typedef struct display_pipeline_handoff{
	display_crtc*crtc;
	void*prepared;
}display_pipeline_handoff;

static const display_crtc_handoff_ops*pipeline_handoff_ops(display_output*output){
	const display_crtc_handoff_ops*ops;
	if(!output||!output->crtc||!output->crtc->ops)return NULL;
	ops=output->crtc->ops->handoff;
	if(!ops||!ops->supported||!ops->prepare||!ops->drain)return NULL;
	if(!ops->rollback||!ops->release||!ops->commit)return NULL;
	return ops;
}

static bool display_pipeline_handoff_supported(device*dev){
	display_output*output=dev?dev->data:NULL;
	const display_crtc_handoff_ops*ops=pipeline_handoff_ops(output);
	bool supported=false;
	if(!ops)return false;
	mutex_lock_uninterruptible(&output->commit_lock);
	if(output->active&&!output->stop_error&&output->current_mode<output->mode_count){
		const display_timing*timing=&output->timings[output->current_mode];
		supported=ops->supported(output->crtc,timing);
	}
	mutex_unlock(&output->commit_lock);
	return supported;
}

static int display_pipeline_handoff_prepare(device*dev,const display_handoff_frame*frame,void**prepared){
	display_output*output=dev?dev->data:NULL;
	const display_crtc_handoff_ops*ops=pipeline_handoff_ops(output);
	display_pipeline_handoff*handoff;
	int r;
	*prepared=NULL;
	if(!ops)return ENOTSUP;
	if(!(handoff=zalloc(sizeof(*handoff))))return ENOMEM;
	mutex_lock_uninterruptible(&output->commit_lock);
	if(!output->active||output->stop_error||output->current_mode>=output->mode_count)r=ENODEV;
	else{
		const display_timing*timing=&output->timings[output->current_mode];
		r=ops->prepare(output->crtc,timing,frame,&handoff->prepared);
	}
	mutex_unlock(&output->commit_lock);
	handoff->crtc=output->crtc;
	*prepared=handoff;
	return r;
}

static int display_pipeline_handoff_drain(device*dev,void*prepared){
	display_pipeline_handoff*handoff=prepared;
	(void)dev;
	return handoff->crtc->ops->handoff->drain(handoff->crtc,handoff->prepared);
}

static int display_pipeline_handoff_rollback(device*dev,void*prepared){
	display_pipeline_handoff*handoff=prepared;
	(void)dev;
	return handoff->crtc->ops->handoff->rollback(handoff->crtc,handoff->prepared);
}

static void display_pipeline_handoff_release(device*dev,void*prepared){
	display_pipeline_handoff*handoff=prepared;
	(void)dev;
	if(!handoff)return;
	if(handoff->prepared)handoff->crtc->ops->handoff->release(handoff->crtc,handoff->prepared);
	free(handoff);
}

static int display_pipeline_handoff_commit(device*dev,void*prepared){
	display_pipeline_handoff*handoff=prepared;
	(void)dev;
	return handoff->crtc->ops->handoff->commit(handoff->crtc,handoff->prepared);
}

static const display_handoff_ops display_pipeline_handoff_ops={
	.supported=display_pipeline_handoff_supported,
	.prepare=display_pipeline_handoff_prepare,
	.drain=display_pipeline_handoff_drain,
	.rollback=display_pipeline_handoff_rollback,
	.release=display_pipeline_handoff_release,
	.commit=display_pipeline_handoff_commit,
};

static int display_pipeline_refresh_modes(device*dev,display_refresh_modes*modes){
	display_output*output=dev?dev->data:NULL;
	int r=ENOENT;
	if(!output||!modes)return EINVAL;
	CHKRET(mutex_lock(&output->commit_lock));
	if(output->unregistering)r=ENODEV;
	else if(output->connector->ops&&output->connector->ops->get_refresh_modes)
		r=output->connector->ops->get_refresh_modes(output->connector,modes);
	if(r==ENOENT&&output->connector->type!=DISPLAY_CONNECTOR_DSI){
		memzero(modes,sizeof(*modes));
		modes->link_count=1;
		r=output->mode_count>DISPLAY_REFRESH_MAX_MODES?E2BIG:0;
		if(!r)for(size_t i=0;i<output->mode_count;i++){
			display_refresh_mode*mode=&modes->modes[modes->count++];
			mode->timing=output->timings[i],mode->source=DISPLAY_REFRESH_DRIVER;
			mode->pixel_clock_hz=(uint64_t)mode->timing.clock_khz*1000U;
			mode->refresh_millihz=output->modes[i].refresh_millihz;
			bool found=false;
			for(size_t j=0;j<modes->rate_count;j++)if(modes->rates[j]==mode->refresh_millihz)found=true;
			if(!found&&mode->refresh_millihz)modes->rates[modes->rate_count++]=mode->refresh_millihz;
		}
	}
	if(!r)for(size_t i=0;i<modes->custom_count;i++){
		r=display_link_mode_valid(output,&modes->custom[i].timing);
		if(r)break;
	}
	mutex_unlock(&output->commit_lock);
	return r;
}

const display_ops display_pipeline_ops={
	.set_mode=display_pipeline_set_mode,
	.compose=display_pipeline_compose,
	.flush=display_pipeline_flush,
	.get_refresh_modes=display_pipeline_refresh_modes,
	.present_check=display_pipeline_present_check,
	.present=display_pipeline_present,
	.present_stop=display_pipeline_present_stop,
	.handoff=&display_pipeline_handoff_ops,
};

int display_output_deinit(display_output*output){
	display_pipeline*pipeline;
	display_plane*plane;
	display_crtc*crtc;
	display_encoder*encoder;
	device*dev;
	void*scanout;
	display_timing*timings;
	display_mode*modes;
	dma_addr_t scanout_dma;
	size_t scanout_size;
	bool display_registered,route_owned,owns_modes;
	int r=0;
	if(unlikely(!output))RET(EINVAL);
	pipeline=output->pipeline,dev=output->dev;
	if(unlikely(!pipeline||!dev))RET(EINVAL);
	CHKRET(mutex_lock(&output->commit_lock));
	if((r=display_output_begin_unregister_locked(output))!=0){
		mutex_unlock(&output->commit_lock);
		return r;
	}
	r = display_output_disable_locked(output);
	if (r) {
		display_output_cancel_unregister_locked(output);
		mutex_unlock(&output->commit_lock);
		return r;
	}
	display_registered=output->display.registered;
	mutex_unlock(&output->commit_lock);
	if(display_registered&&(r=display_device_unregister(&output->display))!=0){
		(void)mutex_lock_uninterruptible(&output->commit_lock);
		display_output_cancel_unregister_locked(output);
		mutex_unlock(&output->commit_lock);
		return r;
	}
	(void)mutex_lock_uninterruptible(&output->commit_lock);
	if((r=display_output_unregister_locked(output))!=0){
		if(!display_registered)display_output_cancel_unregister_locked(output);
		goto out;
	}
	scanout=output->scanout,scanout_dma=output->scanout_dma;
	scanout_size=output->scanout_size;
	timings=output->timings,modes=output->modes;
	owns_modes=output->owns_modes;
	plane=output->plane,crtc=output->crtc,encoder=output->encoder;
	route_owned=output->route_owned;
	if(route_owned)(void)display_pipeline_route_remove(plane,crtc,encoder);
	output->scanout=NULL,output->scanout_dma=UINT64_MAX,output->scanout_size=0;
	output->timings=NULL,output->modes=NULL,output->owns_modes=false;
	output->mode_count=0,output->current_mode=0;
	output->registered=false,output->unregistering=false;
	output->route_owned=false;
	atomic_set(&output->references,0);
	output->plane=NULL,output->crtc=NULL,output->encoder=NULL;
	output->connector=NULL,output->pipeline=NULL,output->dev=NULL;
	output->display.dev=NULL,output->display.modes=NULL;
	output->display.screen.buffer=NULL,output->display.screen.buffer_size=0;
	if(scanout)dma_free_coherent(dev,scanout_size,scanout,scanout_dma);
	if(owns_modes){
		free(timings);
		free(modes);
	}
out:
	mutex_unlock(&output->commit_lock);
	return r;
}

int display_output_init(
	display_output*output,device*dev,display_pipeline*pipeline,
	display_plane*plane,display_crtc*crtc,display_encoder*encoder,
	display_connector*connector,const display_timing*modes,size_t mode_count
){
	display_timing*owned_timings=NULL,*detected=NULL;
	display_mode*owned_modes=NULL;
	size_t count=0,detected_count=0,preferred=0,max_size=0,required,bridge_count=0;
	uint64_t refresh;
	uintn_t flags;
	bool bridge_attached_here=false,invalid,preferred_found=false,route_added=false;
	int r;
	invalid=!output||!dev||dev->data!=output||!pipeline||!pipeline->initialized||
		!plane||!crtc||!encoder||!connector||output->pipeline||output->registered;
	if(unlikely(invalid))RET(EINVAL);
	if (connector->ops && connector->ops->detect)
		connector->status = connector->ops->detect(connector);
	if (connector->status == DISPLAY_CONNECTOR_STATUS_DISCONNECTED) {
		modes = NULL;
		mode_count = 0;
		goto initialize;
	}
	if(connector->ops&&connector->ops->get_modes){
		if((r=display_output_detect_timings(connector,&detected,&detected_count))!=0)return r;
		if (connector->ops->detect)
			connector->status = connector->ops->detect(connector);
		if (connector->status == DISPLAY_CONNECTOR_STATUS_DISCONNECTED ||
		    (connector->require_modes && !detected_count)) {
			free(detected);
			detected = NULL;
			modes = NULL;
			mode_count = 0;
			goto initialize;
		}
		if(detected_count){
			modes=detected;
			mode_count=detected_count;
		}
	}
	if(!modes||!mode_count){
		modes=display_default_timings;
		mode_count=display_default_timing_count;
	}
	if(detected)owned_timings=detected;
	else if((r=display_output_copy_timings(modes,mode_count,&owned_timings))!=0)return r;
	if(unlikely(mode_count>SIZE_MAX/sizeof(*owned_modes))){
		free(owned_timings);
		RET(EOVERFLOW);
	}
	if(unlikely(!(owned_modes=zalloc(mode_count*sizeof(*owned_modes))))){
		free(owned_timings);
		RET(ENOMEM);
	}
initialize:
	output->pipeline=pipeline,output->dev=dev,output->plane=plane,output->crtc=crtc;
	output->encoder=encoder,output->connector=connector;
	output->timings=owned_timings,output->modes=owned_modes;
	output->scanout_dma=UINT64_MAX;
	output->scanout = NULL;
	output->stop_error = 0;
	output->link_updating = false;
	output->active=false,output->hardware_composed=false;
	output->composition_logged=false;
	output->registered=false,output->unregistering=false,output->route_owned=false,output->owns_modes=true;
	atomic_set(&output->references,0);
	mutex_init(&output->commit_lock,"pipeline-output-commit");
	for(size_t i=0;i<mode_count;i++){
		if((r=display_output_timing_check(&owned_timings[i]))!=0)goto fail_uninitialized;
		if (display_link_mode_valid(output, &owned_timings[i]))
			continue;
		if(unlikely((size_t)owned_timings[i].hdisplay>SIZE_MAX/4U)){
			r=EOVERFLOW;
			goto fail_uninitialized;
		}
		for(size_t j=0;j<i;j++)if(owned_timings[j].id==owned_timings[i].id){
			r=EEXIST;
			goto fail_uninitialized;
		}
		refresh=(uint64_t)owned_timings[i].clock_khz*1000000ULL/
			((uint64_t)owned_timings[i].htotal*owned_timings[i].vtotal);
		if(owned_timings[i].flags&DISPLAY_TIMING_INTERLACE)refresh*=2;
		owned_modes[count]=(display_mode){
			.id=owned_timings[i].id,
			.refresh_millihz=(uint32_t)MIN(refresh,UINT32_MAX),
			.width=owned_timings[i].hdisplay,
			.height=owned_timings[i].vdisplay,
			.stride=(size_t)owned_timings[i].hdisplay*4,
			.format=FORMAT_BGRA8888,
			.flags=(owned_timings[i].flags&DISPLAY_TIMING_PREFERRED)?
				DISPLAY_MODE_PREFERRED:0,
		};
		if((r=display_mode_required_size(&owned_modes[count],&required))!=0)
			goto fail_uninitialized;
		if (required > dma_max_coherent_size(dev))
			continue;
		owned_modes[count].buffer_length=required;
		if(required>max_size)max_size=required;
		if(!preferred_found&&(owned_timings[i].flags&DISPLAY_TIMING_PREFERRED)){
			preferred=count;
			preferred_found=true;
		}
		owned_timings[count] = owned_timings[i];
		count++;
	}
	if (mode_count && !count) {
		r = ENOTSUP;
		goto fail_uninitialized;
	}
	output->mode_count=count,output->scanout_size=max_size;
	output->current_mode=preferred;
	if (!count)
		goto route;
	output->scanout=dma_alloc_coherent(dev,max_size,&output->scanout_dma);
	if(unlikely(!output->scanout)){
		r=errno?:ENOMEM;
		dev_error(dev,"failed to allocate %zu-byte coherent scanout: %s",max_size,strerror(r));
		goto fail_uninitialized;
	}
route:
	r=display_pipeline_route_add(plane,crtc,encoder);
	if(r!=0&&r!=EEXIST)goto fail_dma;
	route_added=r==0,output->route_owned=route_added;
	if(connector->ops&&connector->ops->detect)
		connector->status=connector->ops->detect(connector);
	if(connector->bridge){
		if((r=display_bridge_chain_count(connector->bridge,&bridge_count))!=0)goto fail_dma;
		display_bridge*bridge=connector->bridge;
		for(size_t i=0;i<bridge_count;i++,bridge=bridge->next){
			if(bridge->encoder){
				r=EBUSY;
				goto fail_dma;
			}
		}
		if((r=display_bridge_attach(encoder,connector->bridge))!=0)goto fail_dma;
		bridge_attached_here=true;
	}
	if((r=display_output_register(output))!=0)goto fail_dma;
	if (count && connector->status != DISPLAY_CONNECTOR_STATUS_DISCONNECTED) {
		r=display_output_set_timing(output,preferred);
		if(r)goto fail_output;
	}
	if (count) {
		display_device_set_physical_size(&output->display, connector->width_mm,
						 connector->height_mm);
		r = display_device_init(&output->display, dev, output->scanout,
					max_size, output->modes, count, preferred);
		if (r)
			goto fail_output;
	}
	return 0;
fail_output:
	(void)display_output_deinit(output);
	return r;
fail_dma:
	if(route_added)(void)display_pipeline_route_remove(plane,crtc,encoder);
	if (output->scanout)
		dma_free_coherent(dev, max_size, output->scanout, output->scanout_dma);
	output->scanout=NULL,output->scanout_dma=UINT64_MAX;
	if(bridge_attached_here){
		display_bridge*bridge=connector->bridge;
		flags=spinlock_lock_irqsave(&pipeline->lock);
		for(size_t i=0;i<bridge_count&&bridge;i++,bridge=bridge->next)
			if(bridge->encoder==encoder)bridge->encoder=NULL;
		spinlock_unlock_irqrestore(&pipeline->lock,flags);
	}
	goto fail_uninitialized;
fail_uninitialized:
	if(output->owns_modes){
		free(output->timings);
		free(output->modes);
	}
	output->pipeline=NULL;
	output->dev=NULL;
	output->plane=NULL;
	output->crtc=NULL;
	output->encoder=NULL;
	output->connector=NULL;
	output->timings=NULL;
	output->modes=NULL;
	output->scanout=NULL;
	output->scanout_dma=UINT64_MAX;
	output->scanout_size=0;
	output->mode_count=0;
	output->registered=false;
	output->unregistering=false;
	output->route_owned=false;
	output->owns_modes=false;
	atomic_set(&output->references,0);
	return r;
}
