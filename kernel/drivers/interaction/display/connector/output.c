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
#include<stdlib.h>
#include<string.h>
#include"output-private.h"
#include"../core/bridge-chain.h"
#include<kernel/core/log.h>
#include<kernel/soc/iommu.h>
#include<kernel/interaction/display/display-handoff.h>
#include<kernel/video/window-present.h>
#include<kernel/task/task-api.h>
#include<kernel/interaction/display/display-endpoint.h>

#define DISPLAY_OUTPUT_INITIAL_MODE_CAPACITY 16U

typedef struct display_rate_operation display_rate_operation;

struct display_rate_operation{
	display_output*output;
	display_rate_transaction transaction;
	completion done;
	atomic_t references;
	task*worker;
	volatile bool cancel_requested;
	volatile bool teardown;
	volatile bool recovery_pending;
	volatile bool finished;
};

static uint64_t display_output_rate_deadline(uint64_t timeout_ns);

static bool display_output_rate_expired(uint64_t deadline_ns){
	return deadline_ns&&display_frame_now_ns()>=deadline_ns;
}

static void display_output_rate_status_locked(display_output*output,
	const char*status,int error,bool pending){
	if(!output)return;
	output->rate_request_pending=pending;
	output->rate_error=error;
	memzero(output->rate_status,sizeof(output->rate_status));
	if(status)strlcpy(output->rate_status,status,sizeof(output->rate_status));
}

static bool display_output_rate_owner_valid_locked(display_output*output,
	display_rate_transaction*transaction){
	uint64_t epoch=0;
	if(!transaction||!transaction->owner_bus||!transaction->owner_epoch)return true;
	return window_display_manager_token(output->dev,transaction->owner_bus,&epoch)&&
		epoch==transaction->owner_epoch&&!output->rate_owner_cancel;
}

static void display_output_rate_operation_put(display_rate_operation*operation){
	if(operation&&atomic_dec_and_test(&operation->references)){
		display_output_put(operation->output);
		free(operation);
	}
}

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

/* Publish what the sink is along with its size; only external links can be televisions. */
static void display_output_set_sink(display_output*output){
	display_connector*connector=output->connector;
	display_device_set_physical_size(&output->display,connector->width_mm,connector->height_mm);
	switch(connector->type){
	case DISPLAY_CONNECTOR_VGA:case DISPLAY_CONNECTOR_DVII:
	case DISPLAY_CONNECTOR_DVID:case DISPLAY_CONNECTOR_HDMIA:
	case DISPLAY_CONNECTOR_HDMIB:case DISPLAY_CONNECTOR_DISPLAYPORT:
		output->display.sink_type=connector->tv_sink?DISPLAY_SINK_TELEVISION:DISPLAY_SINK_EXTERNAL;
		break;
	default:output->display.sink_type=DISPLAY_SINK_UNSPECIFIED;break;
	}
}

static int display_output_detect_timings(
	display_connector*connector,display_timing**timings,size_t*count
){
	display_timing*candidate;
	size_t capacity=DISPLAY_OUTPUT_INITIAL_MODE_CAPACITY,required;
	int r;
	if(unlikely(!connector||!timings||!count))RET(EINVAL);
	connector->tv_sink=false;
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

static void display_output_rate_invalidate_capabilities_locked(
	display_output*output){
	if(!output)return;
	free(output->rate_modes);
	output->rate_modes=NULL;
}

static int display_output_stop_locked(display_output *output, bool checked)
{
	display_bridge *bridge;
	bool changed;
	int r;

	if (!output)
		return EINVAL;
	(void)mutex_lock_uninterruptible(&output->present_check_lock);
	if (checked && (!output->crtc || !output->crtc->ops ||
	    !output->crtc->ops->atomic_disable_checked || !output->plane ||
	    !output->plane->ops || !output->plane->ops->disable_checked)) {
		r = ENOTSUP;
		goto out;
	}
	bridge = output->connector ? output->connector->bridge : NULL;
	changed = output->active || output->hardware_composed ||
		(output->crtc && output->crtc->enabled) ||
		(output->encoder && output->encoder->enabled);
	if (output->crtc && output->crtc->ops && (checked || output->crtc->enabled)) {
		if (output->crtc->ops->atomic_disable_checked) {
			r = output->crtc->ops->atomic_disable_checked(output->crtc);
			if (r) {
				output->stop_error = r;
				goto out;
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
				goto out;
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
	output->rate_millihz = 0;
	if(output->rate_operation){
		display_rate_operation*operation=output->rate_operation;
		operation->teardown=true;
		operation->cancel_requested=true;
		if(operation->recovery_pending){
			operation->recovery_pending=false;
			output->rate_recovery_pending=false;
		}
	}
	else if(output->rate_request_pending){
		display_output_rate_status_locked(output,"failed",ENODEV,false);
		output->rate_owner_bus=0,output->rate_owner_epoch=0;
	}
	display_output_rate_invalidate_capabilities_locked(output);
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
	r = 0;
out:
	mutex_unlock(&output->present_check_lock);
	return r;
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

static int display_output_panel_brightness(
	display_device*display,unsigned*level,unsigned*maximum,bool write
){
	display_output*output=container_of(display,display_output,display);
	display_bridge*bridge;
	int r=ENOTSUP;

	CHKRET(mutex_lock(&output->commit_lock));
	if(!output->active||output->unregistering||output->link_updating)r=ENODEV;
	else for(bridge=output->connector->bridge;bridge;bridge=bridge->next){
		if(!bridge->ops||!bridge->ops->panel_brightness)continue;
		r=bridge->ops->panel_brightness(bridge,level,maximum,write);
		break;
	}
	mutex_unlock(&output->commit_lock);
	return r;
}

static int display_output_panel_power(display_device*display,bool on){
	display_output*output=container_of(display,display_output,display);
	display_bridge*bridge;
	int r=ENOTSUP;

	CHKRET(mutex_lock(&output->commit_lock));
	if(!output->active||output->unregistering||output->link_updating)r=ENODEV;
	else for(bridge=output->connector->bridge;bridge;bridge=bridge->next){
		if(!bridge->ops||!bridge->ops->panel_power)continue;
		r=bridge->ops->panel_power(bridge,on);
		break;
	}
	mutex_unlock(&output->commit_lock);
	return r;
}

int display_output_enable_locked(display_output*output,size_t index){
	const display_timing*mode=&output->timings[index];
	display_bridge*bridge=output->connector->bridge;
	int r;
	(void)mutex_lock_uninterruptible(&output->present_check_lock);
	if((r=display_bridge_pre_enable(bridge,mode))!=0){
		display_bridge_disable(bridge);
		mutex_unlock(&output->present_check_lock);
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
	output->rate_millihz=output->modes[index].refresh_millihz;
	output->active=true;
	output->generation++;
	mutex_unlock(&output->present_check_lock);
	return 0;
fail_crtc:
	if (output->crtc->ops && output->crtc->ops->atomic_disable_checked) {
		int stop = output->crtc->ops->atomic_disable_checked(output->crtc);

		if (stop) {
			output->stop_error = stop;
			mutex_unlock(&output->present_check_lock);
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
	mutex_unlock(&output->present_check_lock);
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

static uint32_t display_output_rate_locked(display_output*output){
	if(!output->active)return 0;
	if(output->rate_millihz)return output->rate_millihz;
	if(output->modes&&output->current_mode<output->mode_count)
		return output->modes[output->current_mode].refresh_millihz;
	return 0;
}

static uint64_t display_output_rate_deadline(uint64_t timeout_ns){
	uint64_t now=display_frame_now_ns();
	if(!timeout_ns)timeout_ns=DISPLAY_RATE_DEFAULT_TIMEOUT_NS;
	if(now>UINT64_MAX-timeout_ns)return UINT64_MAX;
	return now+timeout_ns;
}

static bool display_output_rate_supported_locked(display_output*output,
	uint32_t current,uint32_t target){
	if(current==target)return true;
	return output->rate_modes&&display_refresh_rate_supported(
		output->rate_modes,target);
}

static void display_output_rate_release_locked(display_rate_transaction*transaction){
	display_output*output=transaction?transaction->output:NULL;
	if(!output||transaction->released)return;
	transaction->released=true;
	if(transaction->prepared&&output->rate_ops){
		if(transaction->discarded&&output->rate_ops->discard)
			output->rate_ops->discard(output,transaction);
		else if(output->rate_ops->release)
			output->rate_ops->release(output,transaction);
	}
	if(transaction->held_reference){transaction->held_reference=false;display_output_put(output);}
}

static void display_output_rate_recovery_failed(display_output*output,
	display_rate_transaction*transaction,int error){
	(void)mutex_lock_uninterruptible(&output->present_check_lock);
	transaction->rollback_error=error;
	output->stop_error=error;
	if(output->generation!=UINT64_MAX)output->generation++;
	mutex_unlock(&output->present_check_lock);
}

static int display_output_rate_rollback_locked(display_output*output,
	display_rate_transaction*transaction){
	int r;
	if(!transaction->prepared||transaction->rollback_attempted)
		return transaction->rollback_error;
	transaction->rollback_attempted=true;
	transaction->deadline_ns=display_output_rate_deadline(transaction->timeout_ns);
	if(!output->rate_ops||!output->rate_ops->rollback)r=ENOTSUP;
	else if(transaction->started&&output->rate_ops->cancel)
		r=output->rate_ops->cancel(output,transaction,
		transaction->deadline_ns);
	else r=0;
	if(!r)
		r=output->rate_ops->rollback(output,transaction,transaction->deadline_ns);
	if(r){
		display_output_rate_recovery_failed(output,transaction,r);
		return r;
	}
	transaction->rolled_back=true;
	return 0;
}

static bool display_output_rate_can_restore_locked(display_output*output,
	display_rate_transaction*transaction){
	return transaction->started&&!transaction->discarded&&
		output->registered&&!output->unregistering&&output->active&&
		output->generation==transaction->generation&&
		display_output_rate_locked(output)==transaction->previous_rate_millihz;
}

static int display_output_rate_fail_locked(display_output*output,
	display_rate_transaction*transaction,int error,bool aborted){
	int rollback=0;
	transaction->error=error;
	if(transaction->prepared){
		if(display_output_rate_can_restore_locked(output,transaction))
			rollback=display_output_rate_rollback_locked(output,transaction);
		else transaction->discarded=true;
	}
	if(rollback)transaction->error=rollback;
	transaction->state=aborted&&!rollback?DISPLAY_RATE_TRANSACTION_ABORTED:
		DISPLAY_RATE_TRANSACTION_FAILED;
	if(transaction->rate_id&&output->rate_id==transaction->rate_id)
		display_output_rate_status_locked(output,aborted?"aborted":"failed",
			transaction->error,false);
	display_output_rate_release_locked(transaction);
	return transaction->error;
}

static int display_output_rate_operation_worker(void*arg){
	display_rate_operation*operation=arg;
	display_output*output=operation->output;
	const display_rate_ops*ops=output->rate_ops;
	device*notify_dev=NULL;
	uint32_t notify_rate=0;
	bool started=false,teardown=false,can_restore=false;
	bool owner_valid;
	int error=EINVAL,recovery;
	(void)mutex_lock_uninterruptible(&output->commit_lock);
	owner_valid=!operation->teardown&&display_output_rate_owner_valid_locked(
		output,&operation->transaction);
	mutex_unlock(&output->commit_lock);
	if(operation->cancel_requested||display_output_rate_expired(
		operation->transaction.deadline_ns))
		error=operation->cancel_requested?ECANCELED:ETIMEDOUT;
	else if(owner_valid)
		error=ops->commit_at_boundary(output,&operation->transaction);
	else{
		operation->cancel_requested=true;
		error=ECANCELED;
	}
	/* A backend may have latched hardware before returning an error. */
	started=operation->transaction.started;
	if(!error){
		started=true;
		operation->transaction.started=true;
		if(operation->cancel_requested)error=ECANCELED;
		else if(display_output_rate_expired(operation->transaction.deadline_ns))
			error=ETIMEDOUT;
		else error=ops->wait(output,&operation->transaction,
			operation->transaction.deadline_ns);
	}
	if(!error&&operation->cancel_requested)error=ECANCELED;
	if(!error&&display_output_rate_expired(operation->transaction.deadline_ns))
		error=ETIMEDOUT;
	if(error==EINPROGRESS)error=ETIMEDOUT;
	(void)mutex_lock_uninterruptible(&output->commit_lock);
	if(!error&&(operation->cancel_requested||display_output_rate_expired(
		operation->transaction.deadline_ns)))
		error=operation->cancel_requested?ECANCELED:ETIMEDOUT;
	teardown=operation->teardown||!output->registered||!output->active;
	can_restore=started&&!teardown&&
		output->generation==operation->transaction.generation&&
		display_output_rate_locked(output)==
			operation->transaction.previous_rate_millihz;
	if(!error&&(teardown||!can_restore))
		error=teardown?ENODEV:ESTALE;
	if(error&&started&&!teardown){
		/*
		 * Give stop a handoff point.  If it wins this pending phase, it
		 * tears the sink down and this operation never calls into it.
		 */
		operation->recovery_pending=true;
		output->rate_recovery_pending=true;
		mutex_unlock(&output->commit_lock);
		for(unsigned handoff=0;handoff<50U&&!operation->teardown;handoff++){
			if(display_output_rate_expired(operation->transaction.deadline_ns))break;
			task_msleep(1);
		}
		(void)mutex_lock_uninterruptible(&output->commit_lock);
		if(!error&&(operation->cancel_requested||display_output_rate_expired(
			operation->transaction.deadline_ns)))
			error=operation->cancel_requested?ECANCELED:ETIMEDOUT;
		operation->recovery_pending=false;
		output->rate_recovery_pending=false;
		teardown=operation->teardown||!output->registered||!output->active;
		can_restore=started&&!teardown&&
			output->generation==operation->transaction.generation&&
			display_output_rate_locked(output)==
				operation->transaction.previous_rate_millihz;
		if(teardown){
			error=ENODEV;
			goto recovery_done;
		}
		recovery=0;
		if(ops->cancel){
			uint64_t cancel_deadline=display_output_rate_deadline(
				operation->transaction.timeout_ns);
			recovery=ops->cancel(output,&operation->transaction,
				cancel_deadline);
		}
		if(!recovery&&can_restore&&ops->rollback){
			uint64_t rollback_deadline=display_output_rate_deadline(
				operation->transaction.timeout_ns);
			operation->transaction.rollback_attempted=true;
			recovery=ops->rollback(output,&operation->transaction,
				rollback_deadline);
			if(!recovery)operation->transaction.rolled_back=true;
		}
		if(recovery){
			error=recovery;
			display_output_rate_recovery_failed(output,&operation->transaction,recovery);
		}
	}
	recovery_done:
	operation->recovery_pending=false;
	output->rate_recovery_pending=false;
	if(!error&&(operation->cancel_requested||display_output_rate_expired(
		operation->transaction.deadline_ns)))
		error=operation->cancel_requested?ECANCELED:ETIMEDOUT;
	operation->transaction.error=error;
	/* A started latch must be released/reconciled, never discarded. */
	operation->transaction.discarded=!started;
	if(!error){
		output->rate_millihz=operation->transaction.target_rate_millihz;
		if(output->generation!=UINT64_MAX)output->generation++;
		operation->transaction.committed=true;
		operation->transaction.state=DISPLAY_RATE_TRANSACTION_COMMITTED;
		if(operation->transaction.rate_id&&output->rate_id==operation->transaction.rate_id)
			display_output_rate_status_locked(output,"applied",0,false);
		notify_dev=output->dev;
		notify_rate=output->rate_millihz;
	}else{
		bool aborted=operation->cancel_requested&&error!=ETIMEDOUT&&
			!operation->transaction.rollback_error;
		operation->transaction.state=aborted?
			DISPLAY_RATE_TRANSACTION_ABORTED:DISPLAY_RATE_TRANSACTION_FAILED;
		if(operation->transaction.rate_id&&output->rate_id==operation->transaction.rate_id)
			display_output_rate_status_locked(output,
				aborted?"aborted":"failed",error,false);
	}
	display_output_rate_release_locked(&operation->transaction);
	if(notify_dev){
		if(ops->notify_window){
			mutex_unlock(&output->commit_lock);
			ops->notify_window(output);
			(void)mutex_lock_uninterruptible(&output->commit_lock);
		}
		/* Stop can retire the committed rate before it reaches the frame clock. */
		if(!operation->teardown&&output->registered&&!output->unregistering&&
			output->active&&!output->stop_error&&output->rate_millihz==notify_rate)
			display_frame_rate_changed(notify_dev,notify_rate);
	}
	operation->transaction.operation_pending=false;
	if(output->rate_operation==operation)output->rate_operation=NULL;
	/* Publish the terminal transaction before dropping the serialization lock. */
	__atomic_store_n(&operation->finished,true,__ATOMIC_RELEASE);
	complete_all(&operation->done);
	mutex_unlock(&output->commit_lock);
	display_output_rate_operation_put(operation);
	return 0;
}

static int display_output_rate_operation_start(display_output*output,
	display_rate_transaction*transaction,display_rate_operation**result){
	display_rate_operation*operation;
	task*worker;
	int r;
	if(!output||!transaction||!result)return EINVAL;
	operation=calloc(1,sizeof(*operation));
	if(!operation)return ENOMEM;
	operation->output=output;
	operation->transaction=*transaction;
	operation->transaction.owner=operation;
	operation->transaction.cancel_requested=&operation->cancel_requested;
	operation->transaction.operation_pending=true;
	operation->transaction.held_reference=false;
	completion_init(&operation->done,"display-rate-operation");
	atomic_set(&operation->references,2);
	/* Keep the output pinned until both the worker and collector finish. */
	atomic_inc(&output->references);
	worker=task_create_kernel_ex("display-rate-rate",
		display_output_rate_operation_worker,operation,
		TASK_PRIORITY_DEFAULT,true);
	if(!worker){
		display_output_rate_operation_put(operation);
		display_output_rate_operation_put(operation);
		return ENOMEM;
	}
	operation->worker=worker;
	output->rate_operation=operation;
	r=task_start(worker);
	if(r){
		output->rate_operation=NULL;
		display_output_rate_operation_put(operation);
		display_output_rate_operation_put(operation);
		return r;
	}
	*result=operation;
	return 0;
}

static int display_output_rate_operation_collect(display_rate_transaction*transaction,
	display_rate_operation*operation){
	display_output*output;
	uint64_t now,delta,ms;
	bool wait_completed=false;
	int r;
	if(!transaction||!operation)return EINVAL;
	output=transaction->output;
	now=display_frame_now_ns();
	if(now>=transaction->deadline_ns)r=ETIMEDOUT;
	else{
		delta=transaction->deadline_ns-now;
		ms=delta/1000000ULL+(delta%1000000ULL!=0);
		r=wait_for_completion_timeout(&operation->done,ms);
		wait_completed=r==0;
	}
	if(wait_completed||__atomic_load_n(&operation->finished,__ATOMIC_ACQUIRE)){
		if(output&&output->rate_ops&&output->rate_ops->collect_window)
			output->rate_ops->collect_window(output,transaction);
	}
	if(!output||mutex_lock_uninterruptible(&output->commit_lock)){
		display_output_rate_operation_put(operation);
		return EIO;
	}
	*transaction=operation->transaction;
	bool terminal=__atomic_load_n(&operation->finished,__ATOMIC_ACQUIRE)||
		!transaction->operation_pending||
		transaction->state==DISPLAY_RATE_TRANSACTION_COMMITTED||
		transaction->state==DISPLAY_RATE_TRANSACTION_FAILED||
		transaction->state==DISPLAY_RATE_TRANSACTION_ABORTED;
	if(!terminal){
		operation->cancel_requested=true;
		output->rate_owner_cancel=true;
		transaction->error=r?:ETIMEDOUT;
		transaction->state=DISPLAY_RATE_TRANSACTION_FAILED;
	}
	transaction->owner=NULL;
	transaction->operation_pending=false;
	if(terminal&&transaction->error==0)r=0;
	mutex_unlock(&output->commit_lock);
	display_output_rate_operation_put(operation);
	return transaction->error?:r;
}

int display_output_rate_set_capabilities(display_output*output,
	const struct display_refresh_modes*modes){
	struct display_refresh_modes*copy,*old;
	if(!output||!modes)return EINVAL;
	if(modes->capability_count>DISPLAY_REFRESH_MAX_CAPABILITIES)return E2BIG;
	if(!(copy=malloc(sizeof(*copy))))return ENOMEM;
	memcpy(copy,modes,sizeof(*copy));
	{
		int r=mutex_lock(&output->commit_lock);
		if(r){free(copy);return r;}
	}
	if(!output->registered||output->unregistering||
		__atomic_load_n(&output->references.counter,__ATOMIC_ACQUIRE)!=1){
		mutex_unlock(&output->commit_lock);
		free(copy);
		return output->registered?EBUSY:ENODEV;
	}
	old=output->rate_modes;
	output->rate_modes=copy;
	mutex_unlock(&output->commit_lock);
	free(old);
	return 0;
}

int display_output_rate_get(display_output*output,uint32_t*rate_millihz,
	uint64_t*generation){
	int r=0;
	if(!output||(!rate_millihz&&!generation))return EINVAL;
	CHKRET(mutex_lock(&output->commit_lock));
	if(!output->registered)r=ENODEV;
	else if(output->stop_error)r=output->stop_error;
	else{
		if(rate_millihz)*rate_millihz=display_output_rate_locked(output);
		if(generation)*generation=output->generation;
	}
	mutex_unlock(&output->commit_lock);
	return r;
}

int display_output_rate_begin(display_output*output,uint64_t generation,
	uint32_t target_rate_millihz,display_rate_safe_boundary boundary,
	display_rate_transaction*transaction){
	uint32_t current;
	int r=0;
	if(!output||!transaction||!target_rate_millihz||
		(boundary!=DISPLAY_RATE_BOUNDARY_TE&&boundary!=DISPLAY_RATE_BOUNDARY_VBLANK))
		return EINVAL;
	memzero(transaction,sizeof(*transaction));
	CHKRET(mutex_lock(&output->commit_lock));
	if(!output->registered||!output->active)r=ENODEV;
	else if(output->stop_error)r=output->stop_error;
	else if(generation!=output->generation)r=ESTALE;
	else{
		current=display_output_rate_locked(output);
		if(!display_output_rate_supported_locked(output,current,
			target_rate_millihz))r=ENOTSUP;
		if(r){
			mutex_unlock(&output->commit_lock);
			return r;
		}
		*transaction=(display_rate_transaction){
			.output=output,.generation=generation,
			.previous_rate_millihz=current,
			.target_rate_millihz=target_rate_millihz,.boundary=boundary,
			.timeout_ns=DISPLAY_RATE_DEFAULT_TIMEOUT_NS,
			.deadline_ns=display_output_rate_deadline(
				DISPLAY_RATE_DEFAULT_TIMEOUT_NS),
			.state=current==target_rate_millihz?DISPLAY_RATE_TRANSACTION_NO_CHANGE:
				DISPLAY_RATE_TRANSACTION_EMPTY,
		};
		if(current==target_rate_millihz)transaction->no_change=true;
		else if(!output->rate_ops||!output->rate_ops->check||
			!output->rate_ops->prepare||!output->rate_ops->commit_at_boundary||
			!output->rate_ops->wait||!output->rate_ops->cancel||
			!output->rate_ops->rollback)r=ENOTSUP;
		else if((r=output->rate_ops->check(output,current,target_rate_millihz))==0){
			r=output->rate_ops->prepare(output,transaction);
			if(!r)transaction->prepared=true,
				transaction->state=DISPLAY_RATE_TRANSACTION_PREPARED;
		}
		if(!r){atomic_inc(&output->references);transaction->held_reference=true;}
	}
	mutex_unlock(&output->commit_lock);
	return r;
}

int display_output_rate_commit(display_output*output,
	display_rate_transaction*transaction){
	display_rate_operation*operation=NULL;
	int r;
	if(!output||!transaction)return EINVAL;
	CHKRET(mutex_lock(&output->commit_lock));
	if(transaction->output!=output)r=EINVAL;
	else if(transaction->state==DISPLAY_RATE_TRANSACTION_COMMITTED)r=0;
	else if(transaction->state==DISPLAY_RATE_TRANSACTION_FAILED||
		transaction->state==DISPLAY_RATE_TRANSACTION_ABORTED)
		r=transaction->error?:EINVAL;
	else if(transaction->operation_pending||transaction->owner)r=EBUSY;
	else if(transaction->released||!transaction->held_reference)r=EINVAL;
	else if(output->stop_error)
		r=display_output_rate_fail_locked(output,transaction,output->stop_error,false);
	else if(transaction->no_change){
		if(!output->registered||!output->active)
			r=display_output_rate_fail_locked(output,transaction,ENODEV,false);
		else if(output->generation!=transaction->generation||
			display_output_rate_locked(output)!=transaction->previous_rate_millihz)
			r=display_output_rate_fail_locked(output,transaction,ESTALE,false);
		else{
			transaction->committed=true;
			transaction->state=DISPLAY_RATE_TRANSACTION_COMMITTED;
			if(transaction->rate_id&&output->rate_id==transaction->rate_id)
				display_output_rate_status_locked(output,"applied",0,false);
			display_output_rate_release_locked(transaction);
			r=0;
		}
	}
	else if(!transaction->prepared)r=EINVAL;
	else if(!output->rate_ops||!output->rate_ops->commit_at_boundary||
		!output->rate_ops->wait||!output->rate_ops->cancel||
		!output->rate_ops->rollback)
		r=display_output_rate_fail_locked(output,transaction,ENOTSUP,false);
	else if(!output->registered||!output->active)
		r=display_output_rate_fail_locked(output,transaction,ENODEV,false);
	else if(output->generation!=transaction->generation||
		display_output_rate_locked(output)!=transaction->previous_rate_millihz){
		r=display_output_rate_fail_locked(output,transaction,ESTALE,false);
	}else if(!display_output_rate_supported_locked(output,
		transaction->previous_rate_millihz,transaction->target_rate_millihz)){
		r=display_output_rate_fail_locked(output,transaction,ENOTSUP,false);
	}else if(output->rate_operation)
		r=display_output_rate_fail_locked(output,transaction,EBUSY,false);
	else{
		if(!transaction->deadline_ns)transaction->deadline_ns=
			display_output_rate_deadline(transaction->timeout_ns);
		if(display_frame_now_ns()>=transaction->deadline_ns)
			r=display_output_rate_fail_locked(output,transaction,ETIMEDOUT,false);
		else if((r=display_output_rate_operation_start(output,transaction,&operation))!=0)
			r=display_output_rate_fail_locked(output,transaction,r,false);
		else{
			/* The worker owns the prepared state and its output reference. */
			transaction->prepared=false;
			transaction->held_reference=false;
			transaction->owner=operation;
			transaction->operation_pending=true;
			display_output_put(output);
			mutex_unlock(&output->commit_lock);
			return display_output_rate_operation_collect(transaction,operation);
		}
	}
	mutex_unlock(&output->commit_lock);
	return r;
}

int display_output_rate_abort(display_output*output,
	display_rate_transaction*transaction){
	display_rate_operation*operation;
	int r;
	if(!output||!transaction)return EINVAL;
	CHKRET(mutex_lock(&output->commit_lock));
	if(transaction->output!=output){r=EINVAL;goto out;}
	if(transaction->state==DISPLAY_RATE_TRANSACTION_COMMITTED||
		transaction->state==DISPLAY_RATE_TRANSACTION_ABORTED){r=0;goto out;}
	if(transaction->state==DISPLAY_RATE_TRANSACTION_FAILED){
		r=transaction->error?:EINVAL;
		goto out;
	}
	operation=transaction->operation_pending?transaction->owner:NULL;
	if(operation){
		if(output->rate_ops&&output->rate_ops->abort_window)
			output->rate_ops->abort_window(output,transaction);
		/* Pin the operation before publishing cancellation beyond this lock. */
		atomic_inc(&operation->references);
		operation->cancel_requested=true;
		transaction->error=ECANCELED;
		transaction->state=DISPLAY_RATE_TRANSACTION_ABORTED;
		transaction->owner=NULL;
		transaction->operation_pending=false;
		mutex_unlock(&output->commit_lock);
		display_output_rate_operation_put(operation);
		return 0;
	}else if(transaction->released||!transaction->held_reference)r=EINVAL;
	else if(transaction->no_change){
		transaction->error=ECANCELED;
		transaction->state=DISPLAY_RATE_TRANSACTION_ABORTED;
		display_output_rate_release_locked(transaction);
		r=0;
	}else if(!transaction->prepared)r=EINVAL;
	else{
		r=display_output_rate_fail_locked(output,transaction,ECANCELED,true);
		/* Cancellation succeeds when the prepared state was restored. */
		if(transaction->state==DISPLAY_RATE_TRANSACTION_ABORTED)r=0;
	}
out:
	mutex_unlock(&output->commit_lock);
	return r;
}

int display_pipeline_request_rate(device*dev,uint64_t owner_bus,
	uint64_t owner_epoch,uint64_t generation,uint32_t target_rate_millihz,
	display_rate_safe_boundary boundary,uint64_t*rate_id,
	uint64_t*accepted_generation){
	display_output*output=dev?dev->data:NULL;
	display_rate_transaction transaction;
	uint64_t id,epoch=0;
	int r;
	if(!output||!owner_bus||!owner_epoch||!target_rate_millihz||!rate_id||
		!accepted_generation)return EINVAL;
	if(!window_display_manager_token(dev,owner_bus,&epoch)||epoch!=owner_epoch)
		return EPERM;
	r=display_output_rate_begin(output,generation,target_rate_millihz,boundary,
		&transaction);
	if(r)return r;
	transaction.owner_bus=owner_bus,transaction.owner_epoch=owner_epoch;
	if(mutex_lock(&output->commit_lock)){
		(void)display_output_rate_abort(output,&transaction);
		return EBUSY;
	}
	if(output->rate_request_pending||output->rate_operation||!output->rate_id_next){
		mutex_unlock(&output->commit_lock);
		(void)display_output_rate_abort(output,&transaction);
		return output->rate_request_pending||output->rate_operation?EBUSY:EOVERFLOW;
	}
	id=output->rate_id_next++;
	output->rate_id=id;
	output->rate_owner_bus=owner_bus,output->rate_owner_epoch=owner_epoch;
	output->rate_owner_cancel=false;
	output->requested_rate_millihz=target_rate_millihz;
	output->rate_error=0;
	display_output_rate_status_locked(output,"pending",0,true);
	transaction.rate_id=id;
	mutex_unlock(&output->commit_lock);
	if(output->rate_ops&&output->rate_ops->request_ready)
		output->rate_ops->request_ready(output,&transaction);
	r=display_output_rate_commit(output,&transaction);
	if(r)display_pipeline_rate_abort_owner(dev,owner_bus,owner_epoch);
	*rate_id=id;
	if(display_output_rate_get(output,NULL,accepted_generation))
		*accepted_generation=generation;
	return r;
}

int display_pipeline_rate_state(device*dev,uint64_t*rate_id,
	uint32_t*requested_rate_millihz,const char**status,int*error){
	display_output*output=dev?dev->data:NULL;
	int r=0;
	if(!output||(!rate_id&&!requested_rate_millihz&&!status&&!error))return EINVAL;
	if(mutex_lock(&output->commit_lock))return EBUSY;
	if(!output->registered)r=ENODEV;
	else{
		if(rate_id)*rate_id=output->rate_id;
		if(requested_rate_millihz)*requested_rate_millihz=output->requested_rate_millihz;
		if(status)*status=output->rate_status;
		if(error)*error=output->rate_error;
	}
	mutex_unlock(&output->commit_lock);
	return r;
}

void display_pipeline_rate_abort_owner(device*dev,uint64_t owner_bus,
	uint64_t owner_epoch){
	display_output*output=dev?dev->data:NULL;
	if(!output||!owner_bus||!owner_epoch||mutex_lock(&output->commit_lock))return;
	if(output->rate_request_pending&&output->rate_owner_bus==owner_bus&&
		output->rate_owner_epoch==owner_epoch){
		output->rate_owner_cancel=true;
		if(output->rate_operation)
			((display_rate_operation*)output->rate_operation)->cancel_requested=true;
	}
	mutex_unlock(&output->commit_lock);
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

/*
 * As Linux msm: scanout memory comes from the device that scans it out.
 * Only a translated one is taken, which maps scattered pages, so a large
 * scanout needs no contiguous run; otherwise the output's own device.
 */
static device *display_output_dma_device(device *dev, display_plane *plane)
{
	device *scanner = plane && plane->ops && plane->ops->dma_device ?
		plane->ops->dma_device(plane) : NULL;

	if (scanner && iommu_device_is_attached(scanner) && !iommu_device_dma_direct(scanner))
		return scanner;
	return dev;
}

#ifdef CONFIG_FULL_SELFTEST
device *display_test_output_dma_device(device *dev, display_plane *plane)
{
	return display_output_dma_device(dev, plane);
}
#endif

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
		if (required > dma_max_coherent_size(output->dma_dev))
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
	modes->scanout = dma_alloc_coherent(output->dma_dev, modes->size, &modes->dma);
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
		display_link_modes_free(output->dma_dev, &next);
	mutex_unlock(&output->commit_lock);
	/* Client removal may enter display operations, so hold no commit lock. */
	if (output->display.registered) {
		if(output->display.endpoint)
			(void)display_endpoint_invalidate(output->display.endpoint);
		error = display_device_unregister(&output->display);
		if (error) {
			display_link_modes_free(output->dma_dev, &next);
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
	(void)mutex_lock_uninterruptible(&output->present_check_lock);
	output->timings = next.timings;
	output->modes = next.modes;
	output->mode_count = next.count;
	output->current_mode = next.selected;
	output->scanout = next.scanout;
	output->scanout_dma = next.dma;
	output->scanout_size = next.size;
	output->owns_modes = true;
	output->generation++;
	mutex_unlock(&output->present_check_lock);
	error = next.count ? display_output_enable_locked(output, next.selected) : 0;
	mutex_unlock(&output->commit_lock);
	if (!old_owned) {
		old.timings = NULL;
		old.modes = NULL;
	}
	display_link_modes_free(output->dma_dev, &old);
	if (!error && next.count) {
		display_output_set_sink(output);
		display_device_set_safe_area(&output->display, &output->connector->safe_area);
		(void)display_device_set_rotation(&output->display, output->connector->rotation);
		output->display.panel = output->connector->panel;
		output->display.mirror_x = output->connector->mirror_x;
		output->display.mirror_y = output->connector->mirror_y;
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
	/*
	 * Scan the screen buffer out when the frame is in it: no layers, a frame the
	 * core composed itself (a rotated output), or no hardware composition yet.
	 * A hardware composition left from an earlier frame no longer applies then.
	 */
	if(!output->display.layers_managed||!output->hardware_composed||output->display.scanout_frame){
		if(output->hardware_composed){
			output->hardware_composed=false;
			output->generation++;
			/* The next hardware composition is announced again at INFO. */
			output->composition_logged=false;
			dev_info(dev,"display planes: scanning the screen buffer the core composed");
		}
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
		dma_sync_single_for_device(output->dma_dev,output->scanout_dma,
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

static int display_pipeline_handoff_reservation(device*dev,mm_pinned_region*memory,bool reserve){
	display_output*output=dev?dev->data:NULL;
	const display_crtc_handoff_ops*ops=pipeline_handoff_ops(output);
	int(*method)(display_crtc*,mm_pinned_region*);
	int r;
	if(!ops)return 0;
	method=reserve?ops->reserve:ops->unreserve;
	if(!method)return 0;
	mutex_lock_uninterruptible(&output->commit_lock);
	r=method(output->crtc,memory);
	mutex_unlock(&output->commit_lock);
	return r;
}

static int display_pipeline_handoff_reserve(device*dev,mm_pinned_region*memory){
	return display_pipeline_handoff_reservation(dev,memory,true);
}

static int display_pipeline_handoff_unreserve(device*dev,mm_pinned_region*memory){
	return display_pipeline_handoff_reservation(dev,memory,false);
}

static const display_handoff_ops display_pipeline_handoff_ops={
	.supported=display_pipeline_handoff_supported,
	.prepare=display_pipeline_handoff_prepare,
	.drain=display_pipeline_handoff_drain,
	.rollback=display_pipeline_handoff_rollback,
	.release=display_pipeline_handoff_release,
	.commit=display_pipeline_handoff_commit,
	.reserve=display_pipeline_handoff_reserve,
	.unreserve=display_pipeline_handoff_unreserve,
};

static void display_refresh_drop_custom(display_refresh_modes*modes,size_t at){
	uint32_t rate=modes->custom[at].rate;
	bool kept=false;
	memmove(&modes->custom[at],&modes->custom[at+1],(modes->custom_count-at-1)*sizeof(modes->custom[0]));
	modes->custom_count--;
	for(size_t i=0;i<modes->count;i++)if(modes->modes[i].refresh_millihz==rate)kept=true;
	for(size_t i=0;i<modes->custom_count;i++)if(modes->custom[i].rate==rate)kept=true;
	if(kept)return;
	for(size_t i=0;i<modes->rate_count;)
		if(modes->rates[i]==rate){
			memmove(&modes->rates[i],&modes->rates[i+1],(modes->rate_count-i-1)*sizeof(modes->rates[0]));
			modes->rate_count--;
		}else i++;
	for(size_t i=0;i<modes->capability_count;)
		if(modes->capabilities[i].kind==DISPLAY_REFRESH_DISCRETE&&
			modes->capabilities[i].bounds.min_millihz==rate){
			memmove(&modes->capabilities[i],&modes->capabilities[i+1],
				(modes->capability_count-i-1)*sizeof(modes->capabilities[0]));
			modes->capability_count--;
		}else i++;
}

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
	if(!r)for(size_t i=0;i<modes->custom_count;){
		int valid=display_link_mode_valid(output,&modes->custom[i].timing);
		if(!valid){i++;continue;}
		dev_printf(dev,LOG_DEBUG,"%u mHz dynamic timing is not offered: %s",
			modes->custom[i].rate,strerror(valid));
		display_refresh_drop_custom(modes,i);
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
	struct display_refresh_modes*rate_modes;
	dma_addr_t scanout_dma;
	size_t scanout_size;
	device*dma_dev;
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
	if(display_registered&&output->display.endpoint)
		(void)display_endpoint_invalidate(output->display.endpoint);
	if(display_registered&&(r=display_device_unregister(&output->display))!=0){
		(void)mutex_lock_uninterruptible(&output->commit_lock);
		display_output_cancel_unregister_locked(output);
		mutex_unlock(&output->commit_lock);
		return r;
	}
	(void)mutex_lock_uninterruptible(&output->commit_lock);
	if((r=display_output_unregister_locked(output))!=0){
		/* The display device is gone even when the registry entry stays busy;
		 * let a later deinit retry the remaining teardown. */
		display_output_cancel_unregister_locked(output);
		goto out;
	}
	scanout=output->scanout,scanout_dma=output->scanout_dma;
	scanout_size=output->scanout_size;
	dma_dev=output->dma_dev;
	timings=output->timings,modes=output->modes;
	owns_modes=output->owns_modes;
	plane=output->plane,crtc=output->crtc,encoder=output->encoder;
	route_owned=output->route_owned;
	if(route_owned)(void)display_pipeline_route_remove(plane,crtc,encoder);
	(void)mutex_lock_uninterruptible(&output->present_check_lock);
	output->scanout=NULL,output->scanout_dma=UINT64_MAX,output->scanout_size=0;
	output->timings=NULL,output->modes=NULL,output->owns_modes=false;
	rate_modes=output->rate_modes,output->rate_modes=NULL;
	output->mode_count=0,output->current_mode=0;
	output->registered=false,output->unregistering=false;
	output->route_owned=false;
	atomic_set(&output->references,0);
	output->plane=NULL,output->crtc=NULL,output->encoder=NULL;
	output->connector=NULL,output->pipeline=NULL,output->dev=NULL;
	output->dma_dev=NULL;
	output->display.dev=NULL,output->display.modes=NULL;
	output->display.dma_dev=NULL;
	output->display.screen.buffer=NULL,output->display.screen.buffer_size=0;
	mutex_unlock(&output->present_check_lock);
	if(scanout)dma_free_coherent(dma_dev,scanout_size,scanout,scanout_dma);
	if(owns_modes){
		free(timings);
		free(modes);
	}
	free(rate_modes);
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
	output->dma_dev=display_output_dma_device(dev,plane);
	/* Fenced/client scanout buffers belong to the plane's DMA device for zero-copy bind. */
	output->display.dma_dev=(plane&&plane->ops&&plane->ops->dma_device?
		plane->ops->dma_device(plane):NULL)?:output->dma_dev;
	output->encoder=encoder,output->connector=connector;
	output->timings=owned_timings,output->modes=owned_modes;
	output->scanout_dma=UINT64_MAX;
	output->scanout = NULL;
	output->stop_error = 0;
	output->link_updating = false;
	output->active=false,output->hardware_composed=false;
	output->rate_millihz=0;
	output->rate_id_next=1,output->rate_id=0;
	output->rate_owner_bus=0,output->rate_owner_epoch=0;
	output->requested_rate_millihz=0,output->rate_error=0;
	output->rate_request_pending=false,output->rate_owner_cancel=false;
	memcpy(output->rate_status,"idle",5);
	output->rate_modes=NULL;
	output->rate_operation=NULL;
	output->composition_logged=false;
	output->registered=false,output->unregistering=false,output->route_owned=false,output->owns_modes=true;
	atomic_set(&output->references,0);
	mutex_init(&output->commit_lock,"pipeline-output-commit");
	mutex_init(&output->present_check_lock,"pipeline-output-present-check");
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
		if (required > dma_max_coherent_size(output->dma_dev))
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
	output->rate_millihz=count?owned_modes[preferred].refresh_millihz:0;
	if (!count)
		goto route;
	output->scanout=dma_alloc_coherent(output->dma_dev,max_size,&output->scanout_dma);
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
	output->display.panel_brightness=display_output_panel_brightness;
	output->display.panel_power=display_output_panel_power;
	if((r=display_output_register(output))!=0)goto fail_dma;
	if (count && connector->status != DISPLAY_CONNECTOR_STATUS_DISCONNECTED) {
		r=display_output_set_timing(output,preferred);
		if(r)goto fail_output;
	}
	if (count) {
		display_output_set_sink(output);
		display_device_set_safe_area(&output->display, &connector->safe_area);
		(void)display_device_set_rotation(&output->display, connector->rotation);
		output->display.panel = connector->panel;
		output->display.mirror_x = connector->mirror_x;
		output->display.mirror_y = connector->mirror_y;
		r = display_device_init(&output->display, dev, output->scanout,
					max_size, output->modes, count, preferred);
		if (r)
			goto fail_output;
	}
	return 0;
fail_output:
	{
		int cleanup=display_output_deinit(output);
		if(cleanup){
			/* The output is still published with its backing. Keep that
			 * ownership intact so a later deinit can finish the teardown. */
			return cleanup;
		}
	}
	return r;
fail_dma:
	if(route_added)(void)display_pipeline_route_remove(plane,crtc,encoder);
	if (output->scanout)
		dma_free_coherent(output->dma_dev, max_size, output->scanout, output->scanout_dma);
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
	output->dma_dev=NULL;
	output->display.dma_dev=NULL;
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
