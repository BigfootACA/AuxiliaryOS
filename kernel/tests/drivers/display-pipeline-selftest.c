/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Display pipeline framework regression tests.
 */

#define TAG "pipeline-selftest"
#include<defines.h>
#include<kernel/tests/selftest.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-edid.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/task-api.h>
#include <kernel/interaction/display/display-endpoint.h>
#include <kernel/soc/dma.h>
#include <kernel/video/window-present.h>
#include "../../video/window/device-private.h"
#include "../../drivers/interaction/display/qcom/dp/qcom-dp.h"

#define DISPLAY_PIPELINE_GROWTH_COUNT 40U
#define DISPLAY_PIPELINE_BRIDGE_CHAIN_COUNT 12U
#define DISPLAY_PIPELINE_MODE_GROWTH_COUNT 40U
#define RATE_TEST_TIMEOUT_NS 2000000000ULL

typedef struct display_pipeline_test_state{
	unsigned plane_commits;
	unsigned plane_disables;
	unsigned crtc_enables;
	unsigned crtc_disables;
	unsigned encoder_enables;
	unsigned encoder_disables;
	unsigned bridge_pre_enables;
	unsigned bridge_enables;
	unsigned bridge_disables;
	unsigned dsi_transfers;
	unsigned dp_transfers;
	unsigned dp_configures;
	unsigned dp_enables;
	unsigned dp_disables;
	size_t plane_layer_count;
	const void*plane_buffers[2];
	const void*reject_buffer;
	uint32_t fail_crtc_mode;
	display_connector_status connector_status[2];
	uint8_t dpcd[64];
}display_pipeline_test_state;

typedef struct rate_stop_race{
	display_output*output;
	task*worker;
	int result,start_result;
}rate_stop_race;

static int rate_stop_worker(void*arg);

typedef struct rate_abort_race{
	display_output*output;
	display_rate_transaction*transaction;
	task*worker;
	volatile bool done;
	int result,start_result;
}rate_abort_race;

typedef struct rate_commit_race{
	display_output*output;
	display_rate_transaction*transaction;
	task*worker;
	volatile bool done;
	int result,start_result;
}rate_commit_race;

static int rate_abort_worker(void*arg){
	rate_abort_race*race=arg;
	race->result=display_output_rate_abort(race->output,race->transaction);
	__atomic_store_n(&race->done,true,__ATOMIC_RELEASE);
	return 0;
}

static int rate_commit_worker(void*arg){
	rate_commit_race*race=arg;
	race->result=display_output_rate_commit(race->output,race->transaction);
	__atomic_store_n(&race->done,true,__ATOMIC_RELEASE);
	return 0;
}

static void rate_set_test_timeout(display_rate_transaction*transaction){
	transaction->timeout_ns=RATE_TEST_TIMEOUT_NS;
	transaction->deadline_ns=display_frame_now_ns()+RATE_TEST_TIMEOUT_NS;
}

static display_pipeline_test_state state;
static display_bridge pipeline_test_bridges[DISPLAY_PIPELINE_BRIDGE_CHAIN_COUNT];
static display_driver pipeline_test_display_driver={
	.driver={
		.id="pipeline-selftest-display",
		.name="Pipeline selftest display",
		.type=DRIVER_DISPLAY,
	},
	.ops=&display_pipeline_ops,
};
static device master_dev={.id="pipeline-selftest-master"};
static device crtc_dev[2]={{.id="pipeline-selftest-crtc0"},{.id="pipeline-selftest-crtc1"}};
static device output_dev[2]={
	{
		.id = "pipeline-selftest-output0",
		.driver = &pipeline_test_display_driver.driver,
	}, {
		.id = "pipeline-selftest-output1",
		.driver = &pipeline_test_display_driver.driver,
	},
};
static device dsi_dev={.id="pipeline-selftest-dsi"};
static device dp_dev={.id="pipeline-selftest-dp"};
static display_pipeline test_pipeline;
static display_plane test_plane[2];
static display_crtc test_crtc[2];
static display_encoder test_encoder[2];
static display_connector test_connector[2];
static display_bridge test_bridge[2];
static display_output test_output[2];
static display_timing test_output_timings[2][DISPLAY_PIPELINE_MODE_GROWTH_COUNT];
static display_mode test_output_modes[2][DISPLAY_PIPELINE_MODE_GROWTH_COUNT];
static device growth_master;
static device growth_dev[DISPLAY_PIPELINE_GROWTH_COUNT];
static display_pipeline growth_pipeline;
static display_plane growth_plane[DISPLAY_PIPELINE_GROWTH_COUNT];
static display_crtc growth_crtc[DISPLAY_PIPELINE_GROWTH_COUNT];
static display_encoder growth_encoder[DISPLAY_PIPELINE_GROWTH_COUNT];
static display_connector growth_connector[DISPLAY_PIPELINE_GROWTH_COUNT];
static display_bridge growth_bridge[DISPLAY_PIPELINE_GROWTH_COUNT];
static display_output growth_output[DISPLAY_PIPELINE_GROWTH_COUNT];
static display_timing growth_output_timings[DISPLAY_PIPELINE_GROWTH_COUNT];
static display_mode growth_output_modes[DISPLAY_PIPELINE_GROWTH_COUNT];

static const display_timing test_timings[2]={
	{
		.id=0,
		.clock_khz=1,
		.hdisplay=4,
		.hsync_start=5,
		.hsync_end=6,
		.htotal=8,
		.vdisplay=4,
		.vsync_start=5,
		.vsync_end=6,
		.vtotal=8,
		.flags=DISPLAY_TIMING_PREFERRED,
	},{
		.id=1,
		.clock_khz=1,
		.hdisplay=2,
		.hsync_start=3,
		.hsync_end=4,
		.htotal=5,
		.vdisplay=2,
		.vsync_start=3,
		.vsync_end=4,
		.vtotal=5,
	},
};

static int test_output_prepare(display_output*output,unsigned index){
	size_t required;
	if(unlikely(!output||index>=ARRAYLEN(test_output)))RET(EINVAL);
	memzero(output,sizeof(*output));
	output->pipeline=&test_pipeline;
	output->dev=&output_dev[index];
	output->plane=&test_plane[index];
	output->crtc=&test_crtc[index];
	output->encoder=&test_encoder[index];
	output->connector=&test_connector[index];
	output->timings=test_output_timings[index];
	output->modes=test_output_modes[index];
	output->mode_count=DISPLAY_PIPELINE_MODE_GROWTH_COUNT;
	output->current_mode=0;
	for(size_t i=0;i<output->mode_count;i++){
		output->timings[i]=test_timings[i%ARRAYLEN(test_timings)];
		output->timings[i].id=(uint32_t)i;
		if(i)output->timings[i].flags&=~DISPLAY_TIMING_PREFERRED;
		output->modes[i]=(display_mode){
			.id=output->timings[i].id,
			.width=output->timings[i].hdisplay,
			.height=output->timings[i].vdisplay,
			.stride=(size_t)output->timings[i].hdisplay*4U,
			.format=FORMAT_BGRA8888,
		};
		CHKRET(display_mode_required_size(&output->modes[i],&required));
		output->modes[i].buffer_length=required;
	}
	output_dev[index].data=output;
	state.connector_status[index]=DISPLAY_CONNECTOR_STATUS_CONNECTED;
	return display_output_register(output);
}

static int plane_commit(
	display_plane*plane,display_crtc*crtc,const display_timing*mode,
	const display_layer_view*layers,size_t count
){
	(void)plane;(void)crtc;(void)mode;
	state.plane_commits++;
	state.plane_layer_count=count;
	for(size_t i=0;i<ARRAYLEN(state.plane_buffers);i++)
		state.plane_buffers[i]=i<count?layers[i].buffer:NULL;
	return 0;
}

static int plane_check(display_plane*plane,display_crtc*crtc,const display_timing*mode,
	const display_layer_view*layers,size_t count){
	(void)plane;(void)crtc;(void)mode;
	for(size_t i=0;i<count;i++)if(layers[i].buffer==state.reject_buffer)return ENOTSUP;
	return 0;
}

static void plane_disable(display_plane*plane,display_crtc*crtc){
	(void)plane;(void)crtc;
	state.plane_disables++;
}

static int crtc_enable(display_crtc*crtc,const display_timing*mode){
	(void)crtc;
	state.crtc_enables++;
	if(mode->id==state.fail_crtc_mode)RET(EIO);
	return 0;
}

static void crtc_disable(display_crtc*crtc){
	(void)crtc;
	state.crtc_disables++;
}

static int crtc_flush(display_crtc*crtc){
	(void)crtc;
	return 0;
}

static int encoder_enable(display_encoder*encoder,const display_timing*mode){
	(void)encoder;(void)mode;
	state.encoder_enables++;
	return 0;
}

static void encoder_disable(display_encoder*encoder){
	(void)encoder;
	state.encoder_disables++;
}

static display_connector_status connector_detect(display_connector*connector){
	display_connector_status*status=connector?connector->private:NULL;
	return status?*status:DISPLAY_CONNECTOR_STATUS_UNKNOWN;
}

static int bridge_pre_enable(display_bridge*bridge,const display_timing*mode){
	(void)bridge;(void)mode;
	state.bridge_pre_enables++;
	return 0;
}

static int bridge_enable(display_bridge*bridge,const display_timing*mode){
	(void)bridge;(void)mode;
	state.bridge_enables++;
	return 0;
}

static void bridge_disable(display_bridge*bridge){
	(void)bridge;
	state.bridge_disables++;
}

static const display_plane_ops plane_ops={
	.check=plane_check,
	.commit=plane_commit,
	.disable=plane_disable,
};
static const display_crtc_ops crtc_ops={
	.atomic_enable=crtc_enable,
	.atomic_disable=crtc_disable,
	.atomic_flush=crtc_flush,
};
static const display_encoder_ops encoder_ops={
	.atomic_enable=encoder_enable,
	.atomic_disable=encoder_disable,
};
static const display_connector_ops connector_ops={.detect=connector_detect};
static const display_bridge_ops bridge_ops={
	.atomic_pre_enable=bridge_pre_enable,
	.atomic_enable=bridge_enable,
	.atomic_disable=bridge_disable,
};

typedef struct fake_rate_state{
	display_refresh_modes modes;
	unsigned check_calls,prepare_calls,commit_calls,rollback_calls,release_calls;
	unsigned wait_calls,cancel_calls,discard_calls;
	display_rate_safe_boundary boundary;
	uint32_t latched_rate;
	int commit_error,wait_error,cancel_error,rollback_error;
	bool commit_stall,wait_stall,disconnect_in_wait;
	bool release_stall;
	bool advance_generation_in_wait;
	bool abort_in_wait;
	rate_abort_race*abort_race;
	bool test_removal_on_collect;
	int collect_removal;
	bool race_request,stop_before_notify;
	int request_race_result,notify_stop_result;
	bool stop_in_wait;
	rate_stop_race*stop_race;
	completion commit_started,wait_started,wait_returned,release_started,
		release_release,stall_release,recovery_done;
}fake_rate_state;

static fake_rate_state*fake_rate_private(display_output*output){
	return output?(fake_rate_state*)output->rate_private:NULL;
}

static int fake_rate_check(display_output*output,uint32_t current,uint32_t target){
	fake_rate_state*state=fake_rate_private(output);
	if(!state)return EINVAL;
	state->check_calls++;
	(void)current;
	(void)target;
	return 0;
}

static int fake_rate_prepare(display_output*output,display_rate_transaction*transaction){
	fake_rate_state*state=fake_rate_private(output);
	if(!state||!transaction)return EINVAL;
	state->prepare_calls++,transaction->private=state;
	return 0;
}

static int fake_rate_commit(display_output*output,display_rate_transaction*transaction){
	fake_rate_state*state=fake_rate_private(output);
	if(!state||!transaction)return EINVAL;
	state->commit_calls++,state->boundary=transaction->boundary;
	if(state->commit_stall){
		complete(&state->commit_started);
		(void)wait_for_completion_timeout(&state->stall_release,5000);
	}
	if(state->commit_error)return state->commit_error;
	state->latched_rate=transaction->target_rate_millihz;
	return 0;
}

static int fake_rate_wait(display_output*output,display_rate_transaction*transaction,
	uint64_t deadline_ns){
	fake_rate_state*state=fake_rate_private(output);
	if(!state||!transaction||!deadline_ns)return EINVAL;
	state->wait_calls++;
	complete(&state->wait_started);
	rate_abort_race*race=state->abort_race;
	if(state->abort_in_wait&&race){
		state->abort_in_wait=false;
		race->worker=task_create_kernel_ex("rate-abort-owner",
			rate_abort_worker,race,TASK_PRIORITY_DEFAULT,false);
		race->start_result=(!race->worker||task_start(race->worker))?EIO:0;
		if(!race->start_result)for(unsigned i=0;i<100000&&!__atomic_load_n(
			&race->done,__ATOMIC_ACQUIRE);i++)task_yield();
	}
	rate_stop_race*stop=state->stop_race;
	if(state->stop_in_wait&&stop){
		state->stop_in_wait=false;
		stop->worker=task_create_kernel_ex("rate-stop-owner",
			rate_stop_worker,stop,TASK_PRIORITY_DEFAULT,false);
		stop->start_result=(!stop->worker||task_start(stop->worker))?EIO:0;
	}
	if(state->disconnect_in_wait){
		state->disconnect_in_wait=false;
		(void)display_output_disable(output);
	}
	if(state->advance_generation_in_wait){
		state->advance_generation_in_wait=false;
		if(!mutex_lock(&output->commit_lock)){
			if(output->generation!=UINT64_MAX)output->generation++;
			mutex_unlock(&output->commit_lock);
		}
	}
	if(state->wait_stall)
		(void)wait_for_completion_timeout(&state->stall_release,5000);
	if(state->wait_error==EINPROGRESS)
		(void)wait_for_completion_timeout(&state->stall_release,1);
	complete(&state->wait_returned);
	return state->wait_error;
}

static int fake_rate_cancel(display_output*output,display_rate_transaction*transaction,
	uint64_t deadline_ns){
	fake_rate_state*state=fake_rate_private(output);
	if(!state||!transaction||!deadline_ns)return EINVAL;
	state->cancel_calls++;
	if(state->cancel_error)return state->cancel_error;
	state->latched_rate=output->rate_millihz;
	complete(&state->stall_release);
	return 0;
}

static int fake_rate_rollback(display_output*output,display_rate_transaction*transaction,
	uint64_t deadline_ns){
	fake_rate_state*state=fake_rate_private(output);
	if(!state||!transaction||!deadline_ns)return EINVAL;
	state->rollback_calls++;
	if(state->rollback_error){
		complete(&state->recovery_done);
		return state->rollback_error;
	}
	state->latched_rate=transaction->previous_rate_millihz;
	complete(&state->recovery_done);
	return 0;
}

static void fake_rate_release(display_output*output,display_rate_transaction*transaction){
	fake_rate_state*state=fake_rate_private(output);
	(void)transaction;
	if(state){
		state->release_calls++;
		if(state->release_stall){
			complete(&state->release_started);
			(void)wait_for_completion_timeout(&state->release_release,5000);
		}
	}
}

static void fake_rate_collect_window(display_output*output,
	display_rate_transaction*transaction){
	fake_rate_state*state=fake_rate_private(output);
	(void)transaction;
	if(state&&state->test_removal_on_collect)
		state->collect_removal=display_output_deinit(output);
}

static void fake_rate_discard(display_output*output,display_rate_transaction*transaction){
	fake_rate_state*state=fake_rate_private(output);
	(void)transaction;
	if(state)state->discard_calls++,complete(&state->recovery_done);
}

static void fake_rate_request_ready(display_output*output,
	display_rate_transaction*transaction);

static void fake_rate_notify_window(display_output*output){
	fake_rate_state*state=fake_rate_private(output);
	if(state->stop_before_notify)
		state->notify_stop_result=display_output_disable(output);
}

static const display_rate_ops fake_rate_ops={
	.check=fake_rate_check,
	.prepare=fake_rate_prepare,
	.commit_at_boundary=fake_rate_commit,
	.wait=fake_rate_wait,
	.cancel=fake_rate_cancel,
	.rollback=fake_rate_rollback,
	.discard=fake_rate_discard,
	.release=fake_rate_release,
	.collect_window=fake_rate_collect_window,
	.request_ready=fake_rate_request_ready,
	.notify_window=fake_rate_notify_window,
};

static int rate_stop_worker(void*arg){
	rate_stop_race*race=arg;
	while(!__atomic_load_n(&race->output->rate_recovery_pending,
		__ATOMIC_ACQUIRE)){
		if(!race->output->rate_operation){race->result=EAGAIN;return 0;}
		task_msleep(1);
	}
	race->result=display_output_disable(race->output);
	return 0;
}

static int rate_wait_mutex_waiters(mutex*lock,size_t count){
	uint64_t deadline=display_frame_now_ns()+5000000000ULL;
	do{
		sched_lock_acquire();
		bool ready=lock->wait.waiters.count==count;
		sched_lock_release();
		if(ready)return 0;
		task_msleep(1);
	}while(display_frame_now_ns()<deadline);
	return ETIMEDOUT;
}

static int race_rate_abort_before_commit(display_output*output,
	display_rate_transaction*transaction,fake_rate_state*state){
	static rate_abort_race abort;
	static rate_commit_race commit;
	unsigned commits=state->commit_calls,discards=state->discard_calls;
	int r,abort_join=EIO,commit_join=EIO;
	abort=(rate_abort_race){.output=output,.transaction=transaction,.start_result=EIO};
	commit=(rate_commit_race){.output=output,.transaction=transaction,.start_result=EIO};
	if(!transaction->rate_id||!transaction->owner_bus||!transaction->owner_epoch)
		return EINVAL;
	transaction->deadline_ns=display_frame_now_ns()+3000000000ULL;
	CHKRET(mutex_lock(&output->commit_lock));
	abort.worker=task_create_kernel_ex("rate-abort-first",rate_abort_worker,
		&abort,TASK_PRIORITY_DEFAULT,false);
	if(abort.worker)abort.start_result=task_start(abort.worker);
	r=abort.start_result?:rate_wait_mutex_waiters(&output->commit_lock,1);
	if(!r){
		commit.worker=task_create_kernel_ex("rate-commit-second",rate_commit_worker,
			&commit,TASK_PRIORITY_DEFAULT,false);
		if(commit.worker)commit.start_result=task_start(commit.worker);
		r=commit.start_result?:rate_wait_mutex_waiters(&output->commit_lock,2);
	}
	mutex_unlock(&output->commit_lock);
	if(!abort.start_result)abort_join=task_join(abort.worker,NULL);
	if(!commit.start_result)commit_join=task_join(commit.worker,NULL);
	if(abort.start_result)(void)display_output_rate_abort(output,transaction);
	if(r||abort_join||commit_join)return r?:EIO;
	if(abort.result||commit.result!=ECANCELED||!transaction->released||
		transaction->state!=DISPLAY_RATE_TRANSACTION_ABORTED||
		state->commit_calls!=commits||state->discard_calls!=discards+1||
		output->rate_millihz!=60000||output->references.counter!=1)
		return EFAULT;
	return 0;
}

static void fake_rate_request_ready(display_output*output,
	display_rate_transaction*transaction){
	fake_rate_state*state=fake_rate_private(output);
	if(state->race_request)
		state->request_race_result=race_rate_abort_before_commit(output,transaction,state);
}

static int test_rate_abort_before_commit(display_output*output,fake_rate_state*state){
	window_device*windowdev=window_device_acquire_display(output->dev);
	window_client*client=NULL;
	uint64_t id=0,epoch=0,reported=0,generation;
	uint32_t requested=0;
	const uint64_t bus=1;
	const char*status=NULL;
	int r,error=0;
	if(!windowdev)return ENODEV;
	r=window_client_create(windowdev,bus,1000,1000,0,0,AUX_ROLE_NONE,NULL,&client);
	if(r)goto out;
	window_request claim={.device=windowdev,.client=client};
	r=window_method_manager_claim(&claim);
	if(claim.replying)ipcbus_writer_fini(&claim.reply);
	if(!r&&!window_display_manager_token(output->dev,bus,&epoch))r=EPERM;
	if(r)goto out;
	state->race_request=true;
	state->request_race_result=EIO;
	r=display_pipeline_request_rate(output->dev,bus,epoch,output->generation,90000,
		DISPLAY_RATE_BOUNDARY_TE,&id,&generation);
	state->race_request=false;
	if(r!=ECANCELED||state->request_race_result||!id||
		display_pipeline_rate_state(output->dev,&reported,&requested,&status,&error)||
		reported!=id||requested!=90000||!status||strcmp(status,"aborted")||error!=ECANCELED||
		output->rate_request_pending||generation!=output->generation)
		r=EFAULT;
	else r=0;
out:
	if(client)window_client_close_held(client);
	window_device_release_output(windowdev);
	return r;
}

static int rate_check_snapshot(device*dev,const char*path,uint32_t rate){
	static uint8_t buffer[8192] __attribute__((aligned(8)));
	display_frame_state frame;
	display_mode mode,advertised;
	size_t length;
	int64_t current,allowed,mode_id;
	CHKRET(display_mode_current(dev,NULL,&mode));
	CHKRET(display_mode_get(dev,0,&advertised));
	CHKRET(display_frame_get(dev,&frame));
	CHKRET(ipcbus_kproperty_get(path,"State",buffer,sizeof(buffer),&length,NULL));
	ipcbus_view snapshot=ipcbus_view_root(buffer,length,NULL);
	ipcbus_view rates=ipcbus_view_get(snapshot,"allowed_rates");
	if(mode.refresh_millihz!=rate||frame.rate_millihz!=rate||
		advertised.refresh_millihz!=60000||
		!ipcbus_view_int(ipcbus_view_get(snapshot,"current_rate"),&current)||current!=rate||
		!ipcbus_view_int(ipcbus_view_get(snapshot,"current_mode"),&mode_id)||mode_id!=mode.id||
		ipcbus_view_count(rates)!=1||!ipcbus_view_int(ipcbus_view_at(rates,0),&allowed)||allowed!=rate)
		return EFAULT;
	return 0;
}

static int test_rate_publication(display_output*output,const char*path){
	display_rate_transaction transaction;
	display_frame_state before,after;
	CHKRET(display_frame_get(output->dev,&before));
	CHKRET(rate_check_snapshot(output->dev,path,60000));
	CHKRET(display_output_rate_begin(output,output->generation,90000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	transaction.deadline_ns=display_frame_now_ns()+1000000000ULL;
	CHKRET(display_output_rate_commit(output,&transaction));
	CHKRET(display_frame_get(output->dev,&after));
	if(after.generation!=before.generation+1)return EFAULT;
	return rate_check_snapshot(output->dev,path,90000);
}

static int test_rate_cancel_failure(display_output*output,fake_rate_state*state){
	display_rate_transaction transaction;
	gfx_bo*bo;
	uint64_t generation=output->generation;
	uint32_t target=output->rate_millihz==60000?90000:60000;
	unsigned cancels=state->cancel_calls,rollbacks=state->rollback_calls;
	int r,present;
	CHKRET(gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&bo));
	r=display_pipeline_ops.present_check(output->dev,bo);
	if(!r)r=display_output_rate_begin(output,generation,target,
		DISPLAY_RATE_BOUNDARY_TE,&transaction);
	if(r){gfx_bo_put(bo);return r;}
	transaction.deadline_ns=display_frame_now_ns()+1000000000ULL;
	state->wait_error=ETIMEDOUT,state->cancel_error=EIO;
	r=display_output_rate_commit(output,&transaction);
	state->wait_error=0,state->cancel_error=0;
	present=display_pipeline_ops.present_check(output->dev,bo);
	gfx_bo_put(bo);
	if(r!=EIO||state->cancel_calls!=cancels+1||state->rollback_calls!=rollbacks||
		transaction.state!=DISPLAY_RATE_TRANSACTION_FAILED||
		!transaction.started||!transaction.released||transaction.rolled_back||
		!output->active||output->stop_error!=EIO||output->generation!=generation+1||
		present!=EIO)return EFAULT;
	return 0;
}

static int rate_fixture_crtc_op(display_crtc*crtc){
	(void)crtc;
	return 0;
}

static int test_rate_stop_before_notification(display_output*output,fake_rate_state*state){
	display_rate_transaction transaction;
	display_frame_state before,after;
	CHKRET(display_frame_get(output->dev,&before));
	CHKRET(display_output_rate_begin(output,output->generation,90000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	transaction.deadline_ns=display_frame_now_ns()+1000000000ULL;
	state->stop_before_notify=true;
	state->notify_stop_result=EIO;
	int r=display_output_rate_commit(output,&transaction);
	state->stop_before_notify=false;
	if(r)return r;
	CHKRET(display_frame_get(output->dev,&after));
	if(state->notify_stop_result||output->active||output->rate_millihz||
		!transaction.committed||!transaction.released||output->references.counter!=1||
		before.generation!=after.generation||before.rate_millihz!=after.rate_millihz)
		return EFAULT;
	return 0;
}

static int test_rate_review_regressions(bool stop){
	static fake_rate_state fake;
	static display_output output;
	static uint8_t pixels[64];
	static display_timing timing={.id=1,.hdisplay=2,.vdisplay=2};
	static display_mode mode={.id=1,.width=2,.height=2,.stride=8,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000};
	static const display_plane_ops plane_ops={
		.check=plane_check,.commit=plane_commit,.syncs_scanout=true,
	};
	static const display_crtc_ops crtc_ops={
		.atomic_wait=rate_fixture_crtc_op,.atomic_flush=rate_fixture_crtc_op,
	};
	static display_plane plane;
	static display_crtc crtc;
	static display_connector connector;
	static device dev;
	static display_record record;
	char path[64];
	int abort,publish,cancel,r,remove;

	memzero(&fake,sizeof(fake));
	plane=(display_plane){.ops=&plane_ops,.max_layers=1};
	crtc=(display_crtc){.ops=&crtc_ops};
	memzero(&connector,sizeof(connector));
	dev=(device){.id="pipeline-rate-review",.driver=&pipeline_test_display_driver.driver,
		.data=&output,.status=DEVICE_STARTED};
	memzero(&record,sizeof(record));
	completion_init(&fake.wait_started,"rate-review-wait");
	completion_init(&fake.wait_returned,"rate-review-return");
	completion_init(&fake.stall_release,"rate-review-stall-release");
	completion_init(&fake.recovery_done,"rate-review-recovery");
	fake.modes.capability_count=1;
	fake.modes.vrr_capable=true;
	fake.modes.allowed_bounds=(display_refresh_bounds){60000,120000,true};
	fake.modes.capabilities[0]=(display_refresh_capability){
		.kind=DISPLAY_REFRESH_CONTINUOUS,.bounds={60000,120000,true},
		.validated=true,.transition_supported=true,.allowed=true};
	output=(display_output){.registered=true,.active=true,.generation=1,
		.rate_millihz=60000,.rate_ops=&fake_rate_ops,.rate_private=&fake,
		.rate_id_next=1,.rate_status="idle",
		.dev=&dev,.plane=&plane,.crtc=&crtc,.connector=&connector,
		.timings=&timing,.modes=&mode,.mode_count=1};
	mutex_init(&output.commit_lock,"rate-review-output");
	atomic_set(&output.references,1);
	CHKRET(display_device_init(&output.display,&dev,pixels,sizeof(pixels),&mode,1,0));
	r=display_endpoint_record_get(output.display.endpoint,&record);
	if(!r)r=display_output_rate_set_capabilities(&output,&fake.modes);
	if(!r&&stop){
		r=test_rate_stop_before_notification(&output,&fake);
		if(r)log_error("rate review: disable before notification failed: %s",strerror(r));
		else log_debug("rate review: disable before notification passed");
	}else if(!r){
		abort=test_rate_abort_before_commit(&output,&fake);
		if(abort)log_error("rate review: owned abort before commit failed: %s",strerror(abort));
		else log_debug("rate review: owned abort before commit passed");
		snprintf(path,sizeof(path),"/kernel/display/output%llu",(unsigned long long)record.id);
		publish=test_rate_publication(&output,path);
		if(publish)log_error("rate review: coherent publication failed: %s",strerror(publish));
		else log_debug("rate review: coherent publication passed");
		cancel=test_rate_cancel_failure(&output,&fake);
		if(cancel)log_error("rate review: cancel failure blocks presentation failed: %s",strerror(cancel));
		else log_debug("rate review: cancel failure blocks presentation passed");
		r=abort?:publish?:cancel;
	}
	remove=display_device_unregister(&output.display);
	free(output.rate_modes);
	return r?:remove;
}

static int test_rate_transaction(void){
	static fake_rate_state state;
	static display_output output;
	static display_rate_transaction transaction;
	static rate_abort_race tx_abort;
	static rate_commit_race tx_commit;
	static rate_stop_race tx_stop;
	memzero(&state,sizeof(state));
	completion_init(&state.commit_started,"rate-commit-started");
	completion_init(&state.wait_started,"rate-wait-started");
	completion_init(&state.wait_returned,"rate-wait-returned");
	completion_init(&state.release_started,"rate-release-started");
	completion_init(&state.release_release,"rate-release-release");
	completion_init(&state.stall_release,"rate-stall-release");
	completion_init(&state.recovery_done,"rate-recovery-done");
	memzero(&output,sizeof(output));
	output=(display_output){
		.registered=true,.active=true,.generation=11,.rate_millihz=60000,
		.rate_ops=&fake_rate_ops,.rate_private=&state,
	};
	uint32_t rate;
	uint64_t generation;
	mutex_init(&output.commit_lock,"pipeline-rate-output");
	atomic_set(&output.references,1);
	state.modes.capability_count=3;
	state.modes.capabilities[0]=(display_refresh_capability){
		.kind=DISPLAY_REFRESH_DISCRETE,.bounds={60000,60000,true},
		.validated=true,.transition_supported=true};
	state.modes.capabilities[1]=(display_refresh_capability){
		.kind=DISPLAY_REFRESH_DISCRETE,.bounds={120000,120000,true},
		.validated=true,.transition_supported=true};
	state.modes.capabilities[2]=(display_refresh_capability){
		.kind=DISPLAY_REFRESH_CONTINUOUS,.bounds={30000,144000,true},
		.validated=true,.transition_supported=true};
	CHKRET(display_refresh_intersect(&state.modes,
		(display_refresh_bounds){60000,165000,true},
		(display_refresh_bounds){48000,144000,true},
		(display_refresh_bounds){60000,120000,true}));
	CHKRET(display_output_rate_set_capabilities(&output,&state.modes));
	CHKRET(display_output_rate_get(&output,&rate,&generation));
	if(rate!=60000||generation!=11)RET(EFAULT);
	CHKRET(display_output_rate_begin(&output,generation,60000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	if(!transaction.no_change||transaction.committed||state.check_calls||
		display_output_rate_commit(&output,&transaction))
		RET(EFAULT);
	CHKRET(display_output_rate_begin(&output,generation,120000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	rate_set_test_timeout(&transaction);
	CHKRET(display_output_rate_commit(&output,&transaction));
	if(output.rate_millihz!=120000||state.boundary!=DISPLAY_RATE_BOUNDARY_TE||
		state.latched_rate!=120000||output.generation!=12)RET(EFAULT);
	CHKRET(display_output_rate_begin(&output,output.generation,90000,
		DISPLAY_RATE_BOUNDARY_VBLANK,&transaction));
	rate_set_test_timeout(&transaction);
	CHKRET(display_output_rate_commit(&output,&transaction));
	if(output.rate_millihz!=90000||state.boundary!=DISPLAY_RATE_BOUNDARY_VBLANK||
		state.latched_rate!=90000||output.generation!=13)RET(EFAULT);
	CHKRET(display_output_rate_begin(&output,output.generation,120000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	output.rate_modes->capabilities[1].allowed=false;
	output.rate_modes->capabilities[2].transition_supported=false;
	if(display_output_rate_commit(&output,&transaction)!=ENOTSUP||
		output.rate_millihz!=90000||state.latched_rate!=90000)
		RET(EFAULT);
	output.rate_modes->capabilities[1].allowed=true;
	output.rate_modes->capabilities[2].transition_supported=true;
	{
		display_rate_transaction other;
		CHKRET(display_output_rate_begin(&output,output.generation,120000,
			DISPLAY_RATE_BOUNDARY_TE,&transaction));
		rate_set_test_timeout(&transaction);
		CHKRET(display_output_rate_begin(&output,output.generation,120000,
			DISPLAY_RATE_BOUNDARY_TE,&other));
		CHKRET(display_output_rate_commit(&output,&transaction));
		if(display_output_rate_commit(&output,&other)!=ESTALE||
			other.rolled_back||output.rate_millihz!=120000||
			state.latched_rate!=120000)
			RET(EFAULT);
		CHKRET(display_output_rate_begin(&output,output.generation,120000,
			DISPLAY_RATE_BOUNDARY_TE,&transaction));
		rate_set_test_timeout(&transaction);
		CHKRET(display_output_rate_begin(&output,output.generation,120000,
			DISPLAY_RATE_BOUNDARY_TE,&other));
		CHKRET(display_output_rate_commit(&output,&transaction));
		if(display_output_rate_abort(&output,&other)||other.rolled_back||
			output.rate_millihz!=120000||state.latched_rate!=120000)
			RET(EFAULT);
	}
	if(display_output_rate_begin(&output,output.generation,144001,
		DISPLAY_RATE_BOUNDARY_TE,&transaction)!=ENOTSUP)
		RET(EFAULT);
	CHKRET(display_output_rate_begin(&output,output.generation,90000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	rate_set_test_timeout(&transaction);
	state.commit_error=0,state.wait_error=EINPROGRESS;
	completion_reinit(&state.recovery_done);
	if(display_output_rate_commit(&output,&transaction)!=ETIMEDOUT)RET(EFAULT);
	if(wait_for_completion_timeout(&state.recovery_done,200)!=0)
		RET(EFAULT);
	{
		uint64_t started,elapsed;
		unsigned cancels=state.cancel_calls;
		state.wait_error=0,state.commit_stall=true;
		completion_reinit(&state.stall_release);
		CHKRET(display_output_rate_begin(&output,output.generation,90000,
			DISPLAY_RATE_BOUNDARY_TE,&transaction));
		started=display_frame_now_ns();
		if(display_output_rate_commit(&output,&transaction)!=ETIMEDOUT)
			RET(EFAULT);
		complete(&state.stall_release);
		if(wait_for_completion_timeout(&state.recovery_done,200)!=0)
			RET(EFAULT);
		elapsed=display_frame_now_ns()-started;
		if(elapsed>250000000ULL||state.latched_rate!=120000||
			state.cancel_calls<=cancels)
			RET(EFAULT);
		state.commit_stall=false;
	}
	{
		tx_commit=(rate_commit_race){.output=&output,.transaction=&transaction,
			.start_result=EIO};
		uint32_t rate_before=output.rate_millihz;
		uint64_t generation_before=output.generation;
		int join;
		log_debug("rate-test commit/timeout lock ordering begin");
		state.wait_error=0,state.wait_stall=true;
		completion_reinit(&state.wait_started);
		completion_reinit(&state.wait_returned);
		completion_reinit(&state.stall_release);
		CHKRET(display_output_rate_begin(&output,output.generation,90000,
			DISPLAY_RATE_BOUNDARY_TE,&transaction));
		state.wait_stall=false,state.release_stall=true;
		completion_reinit(&state.release_started);
		completion_reinit(&state.release_release);
		transaction.timeout_ns=1000000000ULL;
		transaction.deadline_ns=display_frame_now_ns()+transaction.timeout_ns;
		tx_commit.worker=task_create_kernel_ex("rate-commit-order",rate_commit_worker,
			&tx_commit,TASK_PRIORITY_DEFAULT,false);
		tx_commit.start_result=(!tx_commit.worker||task_start(tx_commit.worker))?EIO:0;
		if(tx_commit.start_result){
			complete(&state.stall_release);
			RET(EIO);
		}
		if(wait_for_completion_timeout(&state.release_started,5000)!=0){
			complete(&state.release_release);
			(void)task_join(tx_commit.worker,NULL);
			tx_commit.worker=NULL;
			state.release_stall=false;
			RET(EIO);
		}
		task_msleep(1200);
		complete(&state.release_release);
		join=task_join(tx_commit.worker,NULL);
		tx_commit.worker=NULL;
		state.release_stall=false;
		if(join||tx_commit.result||
			output.rate_millihz==rate_before||output.generation==generation_before)
			RET(EFAULT);
		log_debug("rate-test commit/timeout lock ordering passed");
		output.rate_millihz=120000,state.latched_rate=120000;
	}
	{
		uint64_t started,elapsed;
		uint64_t generation_before=output.generation;
		unsigned cancels=state.cancel_calls;
		log_debug("rate-test deadline rejects a late successful backend");
		state.wait_stall=true;
		completion_reinit(&state.stall_release);
		completion_reinit(&state.recovery_done);
		CHKRET(display_output_rate_begin(&output,output.generation,90000,
			DISPLAY_RATE_BOUNDARY_TE,&transaction));
		started=display_frame_now_ns();
		if(display_output_rate_commit(&output,&transaction)!=ETIMEDOUT)
			RET(EFAULT);
		complete(&state.stall_release);
		if(wait_for_completion_timeout(&state.recovery_done,200)!=0)
			RET(EFAULT);
		elapsed=display_frame_now_ns()-started;
		if(elapsed>250000000ULL||state.latched_rate!=120000||
			state.cancel_calls<=cancels||output.rate_millihz!=120000||
			output.generation!=generation_before)
			RET(EFAULT);
		state.wait_stall=false;
	}
	{
		log_debug("rate-test concurrent abort begin");
		tx_abort=(rate_abort_race){.output=&output,.transaction=&transaction,
			.start_result=EIO};
		state.wait_error=0;
		completion_reinit(&state.wait_started);
		{
			int begin=display_output_rate_begin(&output,output.generation,90000,
				DISPLAY_RATE_BOUNDARY_TE,&transaction);
			if(begin){log_error("rate-test concurrent abort begin: %s",strerror(begin));RET(begin);}
		}
		rate_set_test_timeout(&transaction);
		state.abort_in_wait=true,state.abort_race=&tx_abort;
		{
			bool started;
			int join=0;
			(void)display_output_rate_commit(&output,&transaction);
			state.abort_in_wait=false,state.abort_race=NULL;
			started=tx_abort.worker&&!tx_abort.start_result;
			if(started){join=task_join(tx_abort.worker,NULL);tx_abort.worker=NULL;}
			if(!started||join||output.references.counter!=1)
			{log_error("rate-test concurrent abort assertion");RET(EFAULT);}
		}
		log_debug("rate-test concurrent abort passed");
	}
	{
		log_debug("rate-test generation handoff begin");
		unsigned cancels=state.cancel_calls,rollbacks=state.rollback_calls;
		int r;
		state.wait_error=0;
		CHKRET(display_output_rate_begin(&output,output.generation,90000,
			DISPLAY_RATE_BOUNDARY_TE,&transaction));
		rate_set_test_timeout(&transaction);
		state.advance_generation_in_wait=true;
		r=display_output_rate_commit(&output,&transaction);
		state.advance_generation_in_wait=false;
		if(r!=ESTALE||
			!transaction.started||transaction.rolled_back||transaction.discarded||
			state.cancel_calls!=cancels+1||state.rollback_calls!=rollbacks||
			state.latched_rate!=output.rate_millihz)
			{log_error("rate-test generation handoff assertion");RET(EFAULT);}
		log_debug("rate-test generation handoff passed");
	}
	state.wait_error=0,state.commit_error=ETIMEDOUT;
	{
		log_debug("rate-test recovery teardown begin");
	CHKRET(display_output_rate_begin(&output,output.generation,90000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	rate_set_test_timeout(&transaction);
	if(display_output_rate_commit(&output,&transaction)!=ETIMEDOUT)
		RET(EFAULT);
	}
	state.commit_error=0;
	CHKRET(display_output_rate_begin(&output,output.generation,90000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	output.generation++;
	{
	if(display_output_rate_commit(&output,&transaction)!=ESTALE||
		transaction.rolled_back||output.rate_millihz!=120000||
		state.latched_rate!=120000)
		RET(EFAULT);
	if(display_output_rate_abort(&output,&transaction)!=ESTALE||
		display_output_rate_commit(&output,&transaction)!=ESTALE)
		RET(EFAULT);
	}
	output.generation=15;
	CHKRET(display_output_rate_begin(&output,output.generation,90000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	rate_set_test_timeout(&transaction);
	state.commit_error=0,state.wait_error=ETIMEDOUT,state.rollback_error=EIO;
	if(display_output_rate_commit(&output,&transaction)!=EIO)
		RET(EFAULT);
	if(display_output_rate_abort(&output,&transaction)!=EIO)
		RET(EFAULT);
	state.wait_error=0,state.rollback_error=0,output.stop_error=0;
	CHKRET(display_output_rate_begin(&output,output.generation,90000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	CHKRET(display_output_rate_abort(&output,&transaction));
	if(output.rate_millihz!=120000)
		RET(EFAULT);
	if(output.references.counter!=1||display_output_rate_abort(&output,&transaction)||
		output.references.counter!=1)
		RET(EFAULT);
	{
		tx_stop=(rate_stop_race){.output=&output,.start_result=EIO};
		unsigned cancels=state.cancel_calls,rollbacks=state.rollback_calls;
		unsigned discards=state.discard_calls;
		int commit_result,stop_join;
		state.wait_error=ETIMEDOUT;
		CHKRET(display_output_rate_begin(&output,output.generation,90000,
			DISPLAY_RATE_BOUNDARY_TE,&transaction));
		rate_set_test_timeout(&transaction);
		state.stop_in_wait=true,state.stop_race=&tx_stop;
		commit_result=display_output_rate_commit(&output,&transaction);
		state.stop_in_wait=false,state.stop_race=NULL;
		stop_join=(tx_stop.worker&&!tx_stop.start_result)?task_join(tx_stop.worker,NULL):EIO;
		tx_stop.worker=NULL;
		if(commit_result!=ENODEV||tx_stop.start_result||stop_join||tx_stop.result||
			state.cancel_calls!=cancels||state.rollback_calls!=rollbacks||
			state.discard_calls!=discards||transaction.discarded||output.active||
			output.rate_millihz)
			{log_error("rate-test recovery teardown assertion");RET(EFAULT);}
		log_debug("rate-test recovery teardown handoff passed");
	}
	free(output.rate_modes);
	output.rate_modes=NULL;
	return 0;
}

static int test_rate_transaction_lifetime(void){
	static fake_rate_state state;
	static device master;
	static device dev;
	static display_pipeline pipeline;
	static display_plane plane;
	static display_crtc crtc;
	static display_encoder encoder;
	static display_connector_status status;
	static display_connector connector;
	static display_output output;
	static display_rate_transaction transaction,refreshed;
	static rate_commit_race race;
	display_output*client=NULL;
	uint64_t generation;
	int remove_while_waiting,wait,join;

	memzero(&state,sizeof(state));
	master=(device){.id="pipeline-rate-lifetime-master"};
	dev=(device){.id="pipeline-rate-lifetime-output",
		.driver=&pipeline_test_display_driver.driver};
	memzero(&pipeline,sizeof(pipeline));
	plane=(display_plane){.dev=&dev,.ops=&plane_ops,
		.type=DISPLAY_PLANE_PRIMARY,.max_layers=1};
	crtc=(display_crtc){.dev=&dev,.ops=&crtc_ops,.primary=&plane};
	encoder=(display_encoder){.dev=&dev,.ops=&encoder_ops,
		.type=DISPLAY_ENCODER_TMDS};
	status=DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	connector=(display_connector){.dev=&dev,.ops=&connector_ops,
		.type=DISPLAY_CONNECTOR_HDMIA,.encoder=&encoder,.private=&status};
	memzero(&output,sizeof(output));
	memzero(&transaction,sizeof(transaction));
	memzero(&refreshed,sizeof(refreshed));
	race=(rate_commit_race){.output=&output,.transaction=&transaction};
	completion_init(&state.wait_started,"rate-removal-wait");
	completion_init(&state.wait_returned,"rate-removal-return");
	completion_init(&state.stall_release,"rate-removal-release");
	state.modes.capability_count=2;
	state.modes.capabilities[0]=(display_refresh_capability){
		.kind=DISPLAY_REFRESH_DISCRETE,.bounds={60000,60000,true},
		.validated=true,.transition_supported=true};
	state.modes.capabilities[1]=(display_refresh_capability){
		.kind=DISPLAY_REFRESH_DISCRETE,.bounds={120000,120000,true},
		.validated=true,.transition_supported=true};
	CHKRET(display_refresh_intersect(&state.modes,
		(display_refresh_bounds){60000,120000,true},
		(display_refresh_bounds){60000,120000,true},
		(display_refresh_bounds){60000,120000,true}));
	dev.data=&output;
	CHKRET(display_pipeline_init(&pipeline,&master,"pipeline-rate-lifetime"));
	CHKRET(display_plane_register(&pipeline,&plane));
	CHKRET(display_crtc_register(&pipeline,&crtc));
	CHKRET(display_encoder_register(&pipeline,&encoder));
	CHKRET(display_connector_register(&pipeline,&connector));
	CHKRET(display_output_init(&output,&dev,&pipeline,&plane,&crtc,
		&encoder,&connector,NULL,0));
	output.active=true;
	output.rate_millihz=60000;
	output.rate_ops=&fake_rate_ops;
	output.rate_private=&state;
	CHKRET(display_output_rate_set_capabilities(&output,&state.modes));
	generation=output.generation;
	client=display_pipeline_output_get(&pipeline,0);
	if(client!=&output)RET(EFAULT);
	CHKRET(display_output_rate_begin(&output,generation,120000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	log_debug("rate-test lifetime prepared");
	if(output.references.counter!=3||display_output_deinit(&output)!=EBUSY||
		!output.registered||state.release_calls)
		RET(EFAULT);
	status=DISPLAY_CONNECTOR_STATUS_CONNECTED;
	CHKRET(display_output_detect(&output,NULL));
	status=DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	CHKRET(display_output_detect(&output,NULL));
	display_output_put(client);
	client=NULL;
	{
		unsigned rollbacks=state.rollback_calls;
	CHKRET(display_output_rate_abort(&output,&transaction));
	if(state.rollback_calls!=rollbacks)
		RET(EFAULT);
	}
	status=DISPLAY_CONNECTOR_STATUS_CONNECTED;
	CHKRET(display_output_detect(&output,NULL));
	output.active=true;
	output.rate_millihz=60000;
	if(display_output_rate_begin(&output,output.generation,120000,
		DISPLAY_RATE_BOUNDARY_TE,&refreshed)!=ENOTSUP)
		RET(EFAULT);
	state.modes.capability_count=2;
	state.modes.capabilities[0].bounds=(display_refresh_bounds){60000,60000,true};
	state.modes.capabilities[1].bounds=(display_refresh_bounds){90000,90000,true};
	CHKRET(display_output_rate_set_capabilities(&output,&state.modes));
	if(display_output_rate_begin(&output,output.generation,120000,
		DISPLAY_RATE_BOUNDARY_TE,&refreshed)!=ENOTSUP)
		RET(EFAULT);
	CHKRET(display_output_rate_begin(&output,output.generation,90000,
		DISPLAY_RATE_BOUNDARY_TE,&refreshed));
	CHKRET(display_output_rate_abort(&output,&refreshed));
	CHKRET(display_output_rate_begin(&output,output.generation,90000,
		DISPLAY_RATE_BOUNDARY_TE,&transaction));
	rate_set_test_timeout(&transaction);
	state.wait_stall=true;
	state.test_removal_on_collect=true;
	state.collect_removal=EINPROGRESS;
	race.worker=task_create_kernel_ex("rate-removal",rate_commit_worker,
		&race,TASK_PRIORITY_DEFAULT,false);
	if(!race.worker)RET(ENOMEM);
	CHKRET(task_start(race.worker));
	wait=wait_for_completion_timeout(&state.wait_started,5000);
	remove_while_waiting=wait?:display_output_deinit(&output);
	bool valid_while_waiting=output.registered&&output.dev==&dev;
	complete(&state.stall_release);
	join=task_join(race.worker,NULL);
	race.worker=NULL;
	if(wait||join||race.result||remove_while_waiting!=EBUSY||
		!valid_while_waiting||state.collect_removal!=EBUSY||!output.registered){
		log_error("rate removal while waiting=%d while collecting=%d commit=%d registered=%d",
			remove_while_waiting,state.collect_removal,race.result,output.registered);
		RET(EFAULT);
	}
	status=DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	CHKRET(display_output_detect(&output,NULL));
	if(output.references.counter!=1||output.active||output.rate_millihz)
		RET(EFAULT);
	log_debug("rate-test lifetime aborted");
	CHKRET(display_output_deinit(&output));
	log_debug("rate removal blocked until the operation was collected");
	CHKRET(display_connector_unregister(&connector));
	CHKRET(display_encoder_unregister(&encoder));
	CHKRET(display_crtc_unregister(&crtc));
	CHKRET(display_plane_unregister(&plane));
	return display_pipeline_deinit(&pipeline);
}

static int test_registry_growth(void){
	display_output*held;
	size_t required,last=DISPLAY_PIPELINE_GROWTH_COUNT-1U;
	bool valid;
	int r;
	memzero(&growth_pipeline,sizeof(growth_pipeline));
	memzero(growth_dev,sizeof(growth_dev));
	memzero(growth_plane,sizeof(growth_plane));
	memzero(growth_crtc,sizeof(growth_crtc));
	memzero(growth_encoder,sizeof(growth_encoder));
	memzero(growth_connector,sizeof(growth_connector));
	memzero(growth_bridge,sizeof(growth_bridge));
	memzero(growth_output,sizeof(growth_output));
	memzero(growth_output_timings,sizeof(growth_output_timings));
	memzero(growth_output_modes,sizeof(growth_output_modes));
	growth_master=(device){.id="pipeline-selftest-growth-master"};
	CHKRET(display_pipeline_init(&growth_pipeline,&growth_master,"pipeline-growth"));
	for(unsigned i=0;i<DISPLAY_PIPELINE_GROWTH_COUNT;i++){
		growth_dev[i]=(device){.id="pipeline-selftest-growth-output"};
		growth_plane[i]=(display_plane){
			.dev=&growth_dev[i],
			.name="growth-plane",
			.ops=&plane_ops,
			.type=DISPLAY_PLANE_PRIMARY,
			.max_layers=1,
		};
		CHKRET(display_plane_register(&growth_pipeline,&growth_plane[i]));
		growth_crtc[i]=(display_crtc){
			.dev=&growth_dev[i],
			.name="growth-crtc",
			.ops=&crtc_ops,
			.primary=&growth_plane[i],
		};
		CHKRET(display_crtc_register(&growth_pipeline,&growth_crtc[i]));
		growth_encoder[i]=(display_encoder){
			.dev=&growth_dev[i],
			.name="growth-encoder",
			.ops=&encoder_ops,
			.type=DISPLAY_ENCODER_TMDS,
		};
		CHKRET(display_encoder_register(&growth_pipeline,&growth_encoder[i]));
		growth_connector[i]=(display_connector){
			.dev=&growth_dev[i],
			.name="growth-connector",
			.ops=&connector_ops,
			.type=DISPLAY_CONNECTOR_HDMIA,
			.encoder=&growth_encoder[i],
			.status=DISPLAY_CONNECTOR_STATUS_CONNECTED,
		};
		CHKRET(display_connector_register(&growth_pipeline,&growth_connector[i]));
		growth_bridge[i]=(display_bridge){
			.dev=&growth_dev[i],
			.name="growth-bridge",
			.ops=&bridge_ops,
		};
		CHKRET(display_bridge_register(&growth_pipeline,&growth_bridge[i]));
		CHKRET(display_pipeline_route_add(&growth_plane[i],&growth_crtc[i],&growth_encoder[i]));
		growth_output[i]=(display_output){
			.pipeline=&growth_pipeline,
			.dev=&growth_dev[i],
			.plane=&growth_plane[i],
			.crtc=&growth_crtc[i],
			.encoder=&growth_encoder[i],
			.connector=&growth_connector[i],
			.timings=&growth_output_timings[i],
			.modes=&growth_output_modes[i],
			.mode_count=1,
		};
		growth_output[i].timings[0]=test_timings[0];
		growth_output[i].modes[0]=(display_mode){
			.id=test_timings[0].id,
			.width=test_timings[0].hdisplay,
			.height=test_timings[0].vdisplay,
			.stride=(size_t)test_timings[0].hdisplay*4U,
			.format=FORMAT_BGRA8888,
		};
		CHKRET(display_mode_required_size(&growth_output[i].modes[0],&required));
		growth_output[i].modes[0].buffer_length=required;
		growth_dev[i].data=&growth_output[i];
		mutex_init(&growth_output[i].commit_lock,"pipeline-growth-output");
		CHKRET(display_output_register(&growth_output[i]));
	}
	if(
		growth_pipeline.registry_capacity<DISPLAY_PIPELINE_GROWTH_COUNT||
		growth_pipeline.plane_count!=DISPLAY_PIPELINE_GROWTH_COUNT||
		growth_pipeline.crtc_count!=DISPLAY_PIPELINE_GROWTH_COUNT||
		growth_pipeline.encoder_count!=DISPLAY_PIPELINE_GROWTH_COUNT||
		growth_pipeline.connector_count!=DISPLAY_PIPELINE_GROWTH_COUNT||
		growth_pipeline.bridge_count!=DISPLAY_PIPELINE_GROWTH_COUNT||
		growth_pipeline.route_count!=DISPLAY_PIPELINE_GROWTH_COUNT||
		growth_pipeline.route_capacity<DISPLAY_PIPELINE_GROWTH_COUNT||
		display_pipeline_output_count(&growth_pipeline)!=DISPLAY_PIPELINE_GROWTH_COUNT
	)RET(EFAULT);
	valid=display_pipeline_route_valid(
		&growth_plane[last],&growth_crtc[last],&growth_encoder[last]
	);
	if(
		!valid||display_plane_find_crtc(&growth_pipeline,(unsigned)last)!=&growth_plane[last]||
		display_crtc_find_encoder(&growth_pipeline,(unsigned)last)!=&growth_crtc[last]
	)RET(EFAULT);
	r=display_pipeline_route_remove(
		&growth_plane[last],&growth_crtc[last],&growth_encoder[last]
	);
	if(r!=EBUSY)RET(EFAULT);
	held=display_pipeline_output_get(&growth_pipeline,last);
	if(held!=&growth_output[last])RET(EFAULT);
	display_output_put(held);
	for(size_t i=DISPLAY_PIPELINE_GROWTH_COUNT;i>0;i--){
		size_t index=i-1U;
		CHKRET(display_output_unregister(&growth_output[index]));
		if(index)CHKRET(display_pipeline_route_remove(&growth_plane[index],&growth_crtc[index],&growth_encoder[index]));
		CHKRET(display_connector_unregister(&growth_connector[index]));
		CHKRET(display_bridge_unregister(&growth_bridge[index]));
		CHKRET(display_encoder_unregister(&growth_encoder[index]));
		CHKRET(display_crtc_unregister(&growth_crtc[index]));
		CHKRET(display_plane_unregister(&growth_plane[index]));
	}
	CHKRET(display_pipeline_deinit(&growth_pipeline));
	if(
		growth_pipeline.registry_capacity||growth_pipeline.route_capacity||
		growth_pipeline.route_count||growth_pipeline.routes||growth_pipeline.planes||
		growth_pipeline.crtcs||growth_pipeline.encoders||growth_pipeline.connectors||
		growth_pipeline.bridges||
		growth_pipeline.outputs
	)RET(EFAULT);
	return 0;
}

static int test_bridge_chain(void){
	device master={.id="pipeline-selftest-chain-master"};
	device dev={.id="pipeline-selftest-chain-output"};
	display_pipeline pipeline;
	display_plane plane;
	display_crtc crtc;
	display_encoder encoder;
	display_connector connector;
	display_output output;
	display_timing output_timing;
	display_mode output_mode;
	display_connector_status status=DISPLAY_CONNECTOR_STATUS_CONNECTED;
	size_t required;
	unsigned pre_enables=state.bridge_pre_enables;
	unsigned enables=state.bridge_enables;
	unsigned disables=state.bridge_disables;
	int r;
	memzero(&pipeline,sizeof(pipeline));
	memzero(&plane,sizeof(plane));
	memzero(&crtc,sizeof(crtc));
	memzero(&encoder,sizeof(encoder));
	memzero(&connector,sizeof(connector));
	memzero(pipeline_test_bridges,sizeof(pipeline_test_bridges));
	memzero(&output,sizeof(output));
	CHKRET(display_pipeline_init(&pipeline,&master,"pipeline-bridge-chain"));
	plane=(display_plane){
		.dev=&dev,
		.name="chain-plane",
		.ops=&plane_ops,
		.type=DISPLAY_PLANE_PRIMARY,
		.max_layers=1,
	};
	CHKRET(display_plane_register(&pipeline,&plane));
	crtc=(display_crtc){
		.dev=&dev,
		.name="chain-crtc",
		.ops=&crtc_ops,
		.primary=&plane,
	};
	CHKRET(display_crtc_register(&pipeline,&crtc));
	encoder=(display_encoder){
		.dev=&dev,
		.name="chain-encoder",
		.ops=&encoder_ops,
		.type=DISPLAY_ENCODER_TMDS,
	};
	CHKRET(display_encoder_register(&pipeline,&encoder));
	CHKRET(display_pipeline_route_add(&plane,&crtc,&encoder));
	for(size_t i=0;i<ARRAYLEN(pipeline_test_bridges);i++){
		pipeline_test_bridges[i]=(display_bridge){
			.dev=&dev,
			.name="chain-bridge",
			.ops=&bridge_ops,
		};
		CHKRET(display_bridge_register(&pipeline,&pipeline_test_bridges[i]));
	}
	for(size_t i=1;i<ARRAYLEN(pipeline_test_bridges);i++)
		pipeline_test_bridges[i-1U].next=&pipeline_test_bridges[i];
	connector=(display_connector){
		.dev=&dev,
		.name="chain-connector",
		.ops=&connector_ops,
		.type=DISPLAY_CONNECTOR_HDMIA,
		.status=DISPLAY_CONNECTOR_STATUS_CONNECTED,
		.encoder=&encoder,
		.bridge=&pipeline_test_bridges[0],
		.private=&status,
	};
	pipeline_test_bridges[ARRAYLEN(pipeline_test_bridges)-1U].next=
		&pipeline_test_bridges[0];
	if(display_connector_register(&pipeline,&connector)!=ELOOP)RET(EFAULT);
	pipeline_test_bridges[ARRAYLEN(pipeline_test_bridges)-1U].next=NULL;
	CHKRET(display_connector_register(&pipeline,&connector));
	CHKRET(display_bridge_attach(&encoder,&pipeline_test_bridges[0]));
	for(size_t i=0;i<ARRAYLEN(pipeline_test_bridges);i++)
		if(pipeline_test_bridges[i].encoder!=&encoder)RET(EFAULT);
	output=(display_output){
		.pipeline=&pipeline,
		.dev=&dev,
		.plane=&plane,
		.crtc=&crtc,
		.encoder=&encoder,
		.connector=&connector,
		.timings=&output_timing,
		.modes=&output_mode,
		.mode_count=1,
	};
	output.timings[0]=test_timings[0];
	output.modes[0]=(display_mode){
		.id=test_timings[0].id,
		.width=test_timings[0].hdisplay,
		.height=test_timings[0].vdisplay,
		.stride=(size_t)test_timings[0].hdisplay*4U,
		.format=FORMAT_BGRA8888,
	};
	CHKRET(display_mode_required_size(&output.modes[0],&required));
	output.modes[0].buffer_length=required;
	dev.data=&output;
	mutex_init(&output.commit_lock,"pipeline-bridge-chain-output");
	CHKRET(display_output_register(&output));
	CHKRET(display_output_set_timing(&output,0));
	if(
		state.bridge_pre_enables!=pre_enables+ARRAYLEN(pipeline_test_bridges)||
		state.bridge_enables!=enables+ARRAYLEN(pipeline_test_bridges)
	)RET(EFAULT);
	CHKRET(display_output_disable(&output));
	if(state.bridge_disables!=disables+ARRAYLEN(pipeline_test_bridges))RET(EFAULT);
	CHKRET(display_output_unregister(&output));
	for(size_t i=0;i<ARRAYLEN(pipeline_test_bridges);i++)
		if(pipeline_test_bridges[i].encoder)RET(EFAULT);
	CHKRET(display_pipeline_route_remove(&plane,&crtc,&encoder));
	CHKRET(display_connector_unregister(&connector));
	for(size_t i=ARRAYLEN(pipeline_test_bridges);i>0;i--)
		CHKRET(display_bridge_unregister(&pipeline_test_bridges[i-1U]));
	CHKRET(display_encoder_unregister(&encoder));
	CHKRET(display_crtc_unregister(&crtc));
	CHKRET(display_plane_unregister(&plane));
	if((r=display_pipeline_deinit(&pipeline))!=0)return r;
	return 0;
}

static int dsi_transfer(
	display_mipi_dsi_host*host,uint8_t channel,uint8_t type,
	const void*tx,size_t tx_len,void*rx,size_t rx_len
){
	(void)host;(void)channel;(void)type;(void)tx;(void)rx;
	state.dsi_transfers++;
	return (int)(tx_len+rx_len);
}

static const display_mipi_dsi_host_ops dsi_ops={.transfer=dsi_transfer};

static int dp_transfer(
	display_dp_aux*aux,uint8_t request,uint32_t address,void*buffer,size_t size
){
	(void)aux;
	if(address>sizeof(state.dpcd)||size>sizeof(state.dpcd)-address)RET(ERANGE);
	state.dp_transfers++;
	if(request==DISPLAY_DP_AUX_NATIVE_READ)memcpy(buffer,state.dpcd+address,size);
	else if(request==DISPLAY_DP_AUX_NATIVE_WRITE)
		memcpy(state.dpcd+address,buffer,size);
	else RET(ENOTSUP);
	return (int)size;
}

static int dp_configure(display_dp_aux*aux,uint32_t rate,unsigned lanes,bool enhanced){
	(void)aux;(void)rate;(void)lanes;(void)enhanced;
	state.dp_configures++;
	return 0;
}

static int dp_enable(display_dp_aux*aux,const display_timing*mode){
	(void)aux;(void)mode;
	state.dp_enables++;
	return 0;
}

static void dp_disable(display_dp_aux*aux){
	(void)aux;
	state.dp_disables++;
}

static const display_dp_aux_ops dp_ops={
	.transfer=dp_transfer,
	.configure_link=dp_configure,
	.enable_stream=dp_enable,
	.disable_stream=dp_disable,
};

static int test_objects(void){
	for(unsigned i=0;i<2;i++){
		test_plane[i]=(display_plane){
			.dev=&crtc_dev[i],
			.name="test-plane",
			.ops=&plane_ops,
			.type=DISPLAY_PLANE_PRIMARY,
			.possible_crtcs=BIT(i),
			.max_layers=1,
		};
		test_crtc[i]=(display_crtc){
			.dev=&crtc_dev[i],
			.name="test-crtc",
			.ops=&crtc_ops,
			.primary=&test_plane[i],
			.possible_encoders=BIT(i),
		};
		test_encoder[i]=(display_encoder){
			.dev=&output_dev[i],
			.name="test-encoder",
			.ops=&encoder_ops,
			.type=DISPLAY_ENCODER_TMDS,
			.possible_crtcs=BIT(i),
		};
		test_bridge[i]=(display_bridge){
			.dev=&output_dev[i],
			.name="test-bridge",
			.ops=&bridge_ops,
		};
		test_connector[i]=(display_connector){
			.dev=&output_dev[i],
			.name="test-connector",
			.ops=&connector_ops,
			.type=DISPLAY_CONNECTOR_HDMIA,
			.encoder=&test_encoder[i],
			.bridge=&test_bridge[i],
			.private=&state.connector_status[i],
		};
		CHKRET(display_plane_register(&test_pipeline,&test_plane[i]));
		CHKRET(display_crtc_register(&test_pipeline,&test_crtc[i]));
		CHKRET(display_encoder_register(&test_pipeline,&test_encoder[i]));
		CHKRET(display_bridge_register(&test_pipeline,&test_bridge[i]));
		CHKRET(display_connector_register(&test_pipeline,&test_connector[i]));
		CHKRET(display_bridge_attach(&test_encoder[i],&test_bridge[i]));
	}
	if(
		display_plane_find_crtc(&test_pipeline,0)!=&test_plane[0]||display_plane_find_crtc(&test_pipeline,1)!=&test_plane[1]||
		display_crtc_find_encoder(&test_pipeline,0)!=&test_crtc[0]||
		display_crtc_find_encoder(&test_pipeline,1)!=&test_crtc[1]
	)RET(EFAULT);
	display_crtc_handle_vblank(&test_crtc[0]);
	display_crtc_handle_vblank(&test_crtc[0]);
	if(display_crtc_vblank_count(&test_crtc[0])!=2||display_crtc_vblank_count(&test_crtc[1])!=0)RET(EFAULT);
	return 0;
}

static int test_surface_commits(void){
	uint8_t scanout[64]={0};
	uint8_t background_buffer[64]={0};
	uint8_t top_buffer[4]={0};
	uint8_t overlay_buffer[4]={0};
	display_layer*background=NULL,*top=NULL,*overlay=NULL,*alias=NULL;
	display_layer_state background_state={
		.z=INT32_MIN,
		.opacity=255,
		.visible=true,
		.opaque=true,
	};
	display_layer_state top_state={
		.z=0,
		.opacity=255,
		.visible=true,
		.opaque=true,
	};
	display_layer_state overlay_state={
		.z=1,
		.opacity=255,
		.visible=true,
		.overlay=true,
	};
	size_t commits;
	bool initialized=false;
	int owner=0;
	int r=0,cleanup;
	if((r=display_device_init(
		&test_output[1].display,&output_dev[1],scanout,sizeof(scanout),
		test_output[1].modes,test_output[1].mode_count,0
	))!=0)return r;
	initialized=true;
	{
		display_layer*failed=(display_layer*)(uintptr_t)1;
		test_output[1].display.next_layer_sequence=UINT64_MAX;
		if(
			display_layer_create_with_state(
				&output_dev[1],&failed,DISPLAY_LAYER_ID_AUTO,
				top_buffer,sizeof(top_buffer),1,1,4,FORMAT_BGRA8888,&top_state
			)!=EOVERFLOW||failed
		){
			r=EFAULT;
			goto out;
		}
		test_output[1].display.next_layer_sequence=0;
	}
	if((r=display_layer_create_owned_with_state(
		&output_dev[1],&background,DISPLAY_LAYER_ID_AUTO,
		background_buffer,sizeof(background_buffer),4,4,16,
		FORMAT_BGRA8888,&background_state,&owner
	))!=0)goto out;
	if((r=display_layer_create_with_state(
		&output_dev[1],&top,DISPLAY_LAYER_ID_AUTO,
		top_buffer,sizeof(top_buffer),1,1,4,FORMAT_BGRA8888,&top_state
	))!=0)goto out;
	state.plane_layer_count=0;
	state.plane_buffers[0]=state.plane_buffers[1]=NULL;
	if((r=display_refresh(&output_dev[1]))!=0)goto out;
	if(
		test_output[1].hardware_composed||state.plane_layer_count!=1||
		state.plane_buffers[0]!=scanout
	){
		r=EFAULT;
		goto out;
	}
	top_state.visible=false;
	if((r=display_layer_set_state(top,&top_state))!=0||
		(r=display_refresh(&output_dev[1]))!=0)goto out;
	if(
		!test_output[1].hardware_composed||state.plane_layer_count!=1||
		state.plane_buffers[0]!=background_buffer
	){
		r=EFAULT;
		goto out;
	}
	if((r=display_layer_destroy(top))!=0)goto out;
	top=NULL;
	test_plane[1].max_layers=2;
	if((r=display_layer_create_with_state(
		&output_dev[1],&overlay,DISPLAY_LAYER_ID_AUTO,
		overlay_buffer,sizeof(overlay_buffer),1,1,4,
		FORMAT_BGRA8888,&overlay_state
	))!=0)goto out;
	if((r=display_refresh(&output_dev[1]))!=0)goto out;
	if(
		!test_output[1].hardware_composed||state.plane_layer_count!=2||
		state.plane_buffers[0]!=background_buffer||
		state.plane_buffers[1]!=overlay_buffer
	){
		r=EFAULT;
		goto out;
	}
	commits=state.plane_commits;
	if((r=display_overlay_move(overlay,1,0))!=0)goto out;
	if(
		state.plane_commits!=commits+1||state.plane_layer_count!=2||
		state.plane_buffers[1]!=overlay_buffer
	){
		r=EFAULT;
		goto out;
	}
	state.reject_buffer=background_buffer;
	if((r=display_layer_refresh_owned_area(background,&(area){{0,0},{4,4}},&owner))!=0)goto out;
	if(!test_output[1].hardware_composed||test_output[1].software_layers!=1||
		state.plane_layer_count!=2||state.plane_buffers[0]!=scanout||
		state.plane_buffers[1]!=overlay_buffer){r=EFAULT;goto out;}
	state.reject_buffer=overlay_buffer;
	if((r=display_layer_refresh_owned_area(background,&(area){{0,0},{4,4}},&owner))!=0)goto out;
	if(test_output[1].hardware_composed||state.plane_layer_count!=1||
		state.plane_buffers[0]!=scanout){r=EFAULT;goto out;}
	state.reject_buffer=NULL;
	if((r=display_layer_destroy(overlay))!=0)goto out;
	overlay=NULL;
	if((r=display_layer_destroy_owned(background,&owner))!=0)goto out;
	background=NULL;
	test_plane[1].max_layers=1;
	top_state.visible=true;
	if((r=display_layer_create_with_state(
		&output_dev[1],&alias,DISPLAY_LAYER_ID_AUTO,
		scanout,sizeof(scanout),4,4,16,FORMAT_BGRA8888,&top_state
	))!=0)goto out;
	if((r=display_refresh(&output_dev[1]))!=0)goto out;
	if(
		!test_output[1].hardware_composed||state.plane_layer_count!=1||
		state.plane_buffers[0]!=scanout
	)r=EFAULT;
out:
	state.reject_buffer=NULL;
	test_plane[1].max_layers=1;
	if(alias){
		cleanup=display_layer_destroy(alias);
		if(!r&&cleanup)r=cleanup;
	}
	if(overlay){
		cleanup=display_layer_destroy(overlay);
		if(!r&&cleanup)r=cleanup;
	}
	if(top){
		cleanup=display_layer_destroy(top);
		if(!r&&cleanup)r=cleanup;
	}
	if(background){
		cleanup=display_layer_destroy_owned(background,&owner);
		if(!r&&cleanup)r=cleanup;
	}
	if(initialized){
		cleanup=display_device_unregister(&test_output[1].display);
		if(!r&&cleanup)r=cleanup;
	}
	return r;
}

#define PIPELINE_EXPECT(cond,name) do{ \
	if(!(cond)){log_error("FAIL: %s",(name));r=EFAULT;goto out;} \
	log_debug("PASS: %s",(name)); \
}while(0)

/*
 * An output already scanning a layer buffer by hardware composition turns at
 * runtime: its frames are then composed by the core into the scanout buffer,
 * so the plane must scan that buffer until the output is upright again.
 */
static __attribute__((noinline)) int test_rotated_commits(void){
	uint8_t scanout[64]={0};
	uint8_t background_buffer[64];
	display_layer*background=NULL;
	display_layer_state background_state={.z=INT32_MIN,.opacity=255,.visible=true,.opaque=true};
	bool initialized=false;
	int owner=0;
	int r=0,cleanup;
	for(size_t i=0;i<sizeof(background_buffer);i++)background_buffer[i]=(uint8_t)(i*29U+3U);
	if((r=display_device_init(
		&test_output[1].display,&output_dev[1],scanout,sizeof(scanout),
		test_output[1].modes,test_output[1].mode_count,0
	))!=0)return r;
	initialized=true;
	test_plane[1].max_layers=1;
	if((r=display_layer_create_owned_with_state(
		&output_dev[1],&background,DISPLAY_LAYER_ID_AUTO,
		background_buffer,sizeof(background_buffer),4,4,16,
		FORMAT_BGRA8888,&background_state,&owner
	))!=0)goto out;
	state.plane_layer_count=0;
	state.plane_buffers[0]=NULL;
	PIPELINE_EXPECT(display_refresh(&output_dev[1])==0&&test_output[1].hardware_composed&&
		state.plane_layer_count==1&&state.plane_buffers[0]==background_buffer,
		"an upright output scans its one layer by hardware composition");
	state.plane_buffers[0]=NULL;
	PIPELINE_EXPECT(display_set_rotation_override(&output_dev[1],true,90)==0&&
		!test_output[1].hardware_composed&&state.plane_layer_count==1&&state.plane_buffers[0]==scanout,
		"turning a hardware-composed output scans the turned frame from the scanout buffer");
	/* Logical (0,0) of the layer lands at scanout (3,0) when turned 90 degrees. */
	PIPELINE_EXPECT(!memcmp(scanout+3U*4U,background_buffer,4),
		"the scanout buffer holds the layer turned 90 degrees");
	state.plane_buffers[0]=NULL;
	PIPELINE_EXPECT(display_layer_refresh_owned_area(background,&(area){{0,0},{4,4}},&owner)==0&&
		!test_output[1].hardware_composed&&state.plane_buffers[0]==scanout,
		"a layer update on the turned output still scans the scanout buffer");
	state.plane_buffers[0]=NULL;
	PIPELINE_EXPECT(display_set_rotation_override(&output_dev[1],false,0)==0&&
		display_refresh(&output_dev[1])==0&&test_output[1].hardware_composed&&
		state.plane_buffers[0]==background_buffer,
		"turning back upright returns the layer to hardware composition");
	/*
	 * Turned 90, logical (0,0) is scanout (3,0); turned 270 it is (0,3). Each
	 * turn must leave the plane on the scanout buffer with the new picture.
	 */
	for(unsigned cycle=1;cycle<=3;cycle++){
		char name[112];
		state.plane_buffers[0]=NULL;
		snprintf(name,sizeof(name),"cycle %u: turning 90 scans the turned frame from the scanout buffer",cycle);
		PIPELINE_EXPECT(display_set_rotation_override(&output_dev[1],true,90)==0&&
			!test_output[1].hardware_composed&&state.plane_buffers[0]==scanout&&
			!memcmp(scanout+3U*4U,background_buffer,4),name);
		state.plane_buffers[0]=NULL;
		snprintf(name,sizeof(name),"cycle %u: turning 90 to 270 scans the frame turned the other way",cycle);
		PIPELINE_EXPECT(display_set_rotation_override(&output_dev[1],true,270)==0&&
			!test_output[1].hardware_composed&&state.plane_buffers[0]==scanout&&
			!memcmp(scanout+3U*16U,background_buffer,4),name);
		state.plane_buffers[0]=NULL;
		snprintf(name,sizeof(name),"cycle %u: turning upright returns the layer to hardware composition",cycle);
		PIPELINE_EXPECT(display_set_rotation_override(&output_dev[1],false,0)==0&&
			display_refresh(&output_dev[1])==0&&test_output[1].hardware_composed&&
			state.plane_buffers[0]==background_buffer,name);
	}
	/* A mode change while turned keeps the frame in the scanout buffer. */
	state.plane_buffers[0]=NULL;
	PIPELINE_EXPECT(display_set_rotation_override(&output_dev[1],true,90)==0&&
		display_mode_set(&output_dev[1],1)==0&&display_refresh(&output_dev[1])==0&&
		!test_output[1].hardware_composed&&state.plane_buffers[0]==scanout,
		"a mode change while turned keeps scanning the scanout buffer");
	state.plane_buffers[0]=NULL;
	PIPELINE_EXPECT(display_mode_set(&output_dev[1],0)==0&&display_refresh(&output_dev[1])==0&&
		!test_output[1].hardware_composed&&state.plane_buffers[0]==scanout&&
		!memcmp(scanout+3U*4U,background_buffer,4),
		"changing back to the first mode while turned scans the turned frame");
	state.plane_buffers[0]=NULL;
	PIPELINE_EXPECT(display_set_rotation_override(&output_dev[1],false,0)==0&&
		display_refresh(&output_dev[1])==0&&test_output[1].hardware_composed&&
		state.plane_buffers[0]==background_buffer,
		"upright after the mode changes the layer is composed in hardware again");
	/* A stopped output keeps no composition; started again it turns like a new one. */
	PIPELINE_EXPECT(display_output_disable(&test_output[1])==0&&
		!test_output[1].hardware_composed&&!test_output[1].active,
		"stopping a hardware-composed output forgets its composition");
	PIPELINE_EXPECT(display_output_set_timing(&test_output[1],0)==0&&test_output[1].active,
		"the stopped output starts again");
	state.plane_buffers[0]=NULL;
	PIPELINE_EXPECT(display_set_rotation_override(&output_dev[1],true,90)==0&&
		!test_output[1].hardware_composed&&state.plane_buffers[0]==scanout&&
		!memcmp(scanout+3U*4U,background_buffer,4),
		"turning the restarted output scans the turned frame");
	state.plane_buffers[0]=NULL;
	PIPELINE_EXPECT(display_set_rotation_override(&output_dev[1],false,0)==0&&
		display_refresh(&output_dev[1])==0&&test_output[1].hardware_composed&&
		state.plane_buffers[0]==background_buffer,
		"turning the restarted output upright composes it in hardware again");
out:
	(void)display_set_rotation_override(&output_dev[1],false,0);
	if(background){
		cleanup=display_layer_destroy_owned(background,&owner);
		if(!r&&cleanup)r=cleanup;
	}
	if(initialized){
		cleanup=display_device_unregister(&test_output[1].display);
		if(!r&&cleanup)r=cleanup;
	}
	return r;
}

struct link_update_test {
	display_output *output;
	unsigned int calls;
	int error;
};

static unsigned int checked_stop_order;
static int checked_crtc_error, checked_plane_error;

static int crtc_disable_checked(display_crtc *crtc)
{
	(void)crtc;
	checked_stop_order = 1;
	return checked_crtc_error;
}

static int plane_disable_checked(display_plane *plane, display_crtc *crtc)
{
	(void)plane;
	(void)crtc;
	if (checked_stop_order != 1)
		return EFAULT;
	checked_stop_order = 2;
	return checked_plane_error;
}

static const display_plane_ops checked_plane_ops = {
	.commit = plane_commit,
	.disable_checked = plane_disable_checked,
};

static const display_crtc_ops checked_crtc_ops = {
	.atomic_enable = crtc_enable,
	.atomic_disable_checked = crtc_disable_checked,
	.atomic_flush = crtc_flush,
};

static int test_link_quiesced(void *private)
{
	struct link_update_test *test = private;

	if (test->output->active || test->output->crtc->enabled ||
	    test->output->encoder->enabled)
		return EFAULT;
	test->calls++;
	return test->error;
}

static int test_checked_stops(display_output *output)
{
	struct link_update_test test = { .output = output };
	unsigned int disables = state.bridge_disables;
	int error = EFAULT;

	if (display_output_quiesce_checked(output) != ENOTSUP || !output->active)
		return EFAULT;
	output->plane->ops = &checked_plane_ops;
	output->crtc->ops = &checked_crtc_ops;
	checked_stop_order = 0;
	checked_crtc_error = EIO;
	checked_plane_error = 0;
	if (display_output_quiesce_checked(output) != EIO ||
	    checked_stop_order != 1 || !output->active ||
	    !output->crtc->enabled || !output->encoder->enabled)
		goto out;
	checked_crtc_error = 0;
	checked_plane_error = ENOSPC;
	if (display_output_update_link(output, test_link_quiesced, &test) != ENOSPC ||
	    checked_stop_order != 2 || test.calls || !output->active ||
	    display_output_set_timing(output, output->current_mode) != ENOSPC ||
	    display_output_set_timing(output, 1) != ENOSPC ||
	    display_output_deinit(output) != ENOSPC || !output->registered ||
	    output->unregistering || state.bridge_disables != disables)
		goto out;
	checked_plane_error = 0;
	if (display_output_quiesce_checked(output) || output->active ||
	    output->crtc->enabled || output->encoder->enabled ||
	    checked_stop_order != 2 || state.bridge_disables != disables + 1)
		goto out;
	error = 0;
out:
	output->plane->ops = &plane_ops;
	output->crtc->ops = &crtc_ops;
	checked_crtc_error = checked_plane_error = 0;
	if (!error)
		error = display_output_set_timing(output, 0);
	return error;
}

static display_timing hotplug_timings[2];
static size_t hotplug_count;
static unsigned int hotplug_reads;
static int hotplug_error;
static uint32_t hotplug_max_width;
static bool hotplug_disconnect_read;

static int hotplug_mode_valid(display_connector *connector,
			      const display_timing *mode)
{
	(void)connector;
	return hotplug_max_width && mode->hdisplay > hotplug_max_width ? ERANGE : 0;
}

static int hotplug_get_modes(display_connector *connector,
			     display_timing *modes, size_t capacity)
{
	hotplug_reads++;
	if (hotplug_disconnect_read && connector->private)
		*(display_connector_status *)connector->private =
			DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	if (hotplug_error)
		return -hotplug_error;
	memcpy(modes, hotplug_timings,
	       MIN(capacity, hotplug_count) * sizeof(*modes));
	return (int)hotplug_count;
}

static const display_connector_ops hotplug_connector_ops = {
	.detect = connector_detect,
	.get_modes = hotplug_get_modes,
	.mode_valid = hotplug_mode_valid,
};

static int test_mode_catalogues(display_output *output)
{
	struct link_update_test test = { .output = output };
	display_endpoint *old_endpoint = NULL;
	display_record record;
	display_mode mode;
	uint32_t height;
	bool require_modes = output->connector->require_modes;
	int error = EFAULT;

	output->connector->ops = &hotplug_connector_ops;
	hotplug_error = 0;
	hotplug_max_width = 0;
	hotplug_timings[0] = test_timings[1];
	hotplug_timings[0].flags |= DISPLAY_TIMING_PREFERRED;
	hotplug_timings[1] = test_timings[0];
	hotplug_timings[1].flags &= ~DISPLAY_TIMING_PREFERRED;
	hotplug_count = 2;
	if (display_output_refresh_link(output, test_link_quiesced, &test) ||
	    output->mode_count != 2 || output->current_mode != 1 ||
	    !output->active || !output->display.registered ||
	    display_mode_current(output->dev, NULL, &mode) || mode.width != 4)
		goto out;
	height = dma_max_coherent_size(output->dev) / (4096U * 4U) + 1U;
	hotplug_timings[0] = (display_timing) {
		.clock_khz = 148500, .hdisplay = 4096,
		.hsync_start = 4100, .hsync_end = 4108, .htotal = 4120,
		.vdisplay = height, .vsync_start = height + 1,
		.vsync_end = height + 2, .vtotal = height + 3,
		.flags = DISPLAY_TIMING_PREFERRED,
	};
	if (display_output_refresh_link(output, test_link_quiesced, &test) ||
	    output->mode_count != 1 || !output->active || !output->display.registered ||
	    display_mode_current(output->dev, NULL, &mode) || mode.width != 4 ||
	    output->scanout_size > dma_max_coherent_size(output->dev))
		goto out;
	hotplug_timings[0] = test_timings[1];
	hotplug_timings[0].flags |= DISPLAY_TIMING_PREFERRED;
	if (display_output_refresh_link(output, test_link_quiesced, &test) ||
	    output->mode_count != 2 || !output->active)
		goto out;
	old_endpoint = display_endpoint_ref(output->display.endpoint);
	if (!old_endpoint)
		goto out;
	hotplug_max_width = 2;
	if (display_output_refresh_link(output, test_link_quiesced, &test) ||
	    output->mode_count != 1 || output->current_mode ||
	    display_mode_current(output->dev, NULL, &mode) || mode.width != 2 ||
	    display_endpoint_record_get(old_endpoint, &record) || record.connected)
		goto out;
	hotplug_count = 1;
	hotplug_error = EBADMSG;
	if (display_output_refresh_link(output, test_link_quiesced, &test) != EBADMSG ||
	    output->active || output->display.registered || output->mode_count ||
	    output->scanout)
		goto out;
	hotplug_error = 0;
	if (display_output_refresh_link(output, test_link_quiesced, &test) ||
	    !output->active || !output->display.registered || output->mode_count != 1)
		goto out;
	hotplug_count = 0;
	hotplug_max_width = 0;
	output->connector->require_modes = false;
	if (display_output_refresh_link(output, test_link_quiesced, &test) ||
	    !output->active || !output->display.registered || !output->mode_count ||
	    display_mode_current(output->dev, NULL, &mode) ||
	    mode.width != 1024 || mode.height != 768)
		goto out;
	output->connector->require_modes = true;
	if (display_output_refresh_link(output, test_link_quiesced, &test) != ENODATA ||
	    output->active || output->display.registered || output->mode_count)
		goto out;
	output->connector->require_modes = false;
	hotplug_disconnect_read = true;
	if (display_output_refresh_link(output, test_link_quiesced, &test) ||
	    output->active || output->display.registered || output->mode_count ||
	    output->connector->status != DISPLAY_CONNECTOR_STATUS_DISCONNECTED)
		goto out;
	hotplug_disconnect_read = false;
	state.connector_status[1] = DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	if (display_output_refresh_link(output, test_link_quiesced, &test) ||
	    output->active || output->display.registered || output->mode_count ||
	    output->scanout)
		goto out;
	error = 0;
out:
	if (old_endpoint)
		display_endpoint_put(old_endpoint);
	hotplug_disconnect_read = false;
	output->connector->require_modes = require_modes;
	output->connector->ops = &connector_ops;
	return error;
}

static uint8_t edid_tv_test_data[2*DISPLAY_EDID_BLOCK_SIZE];

static void edid_tv_test_checksum(uint8_t*block){
	uint8_t sum=0;
	block[DISPLAY_EDID_BLOCK_SIZE-1]=0;
	for(size_t i=0;i<DISPLAY_EDID_BLOCK_SIZE;i++)sum+=block[i];
	block[DISPLAY_EDID_BLOCK_SIZE-1]=(uint8_t)-sum;
}

static void edid_tv_test_dtd(
	uint8_t*d,uint16_t clock_10khz,uint16_t hactive,uint16_t hblank,
	uint16_t vactive,uint16_t vblank,uint8_t hoff,uint8_t hwidth,
	uint8_t voff,uint8_t vwidth,uint8_t flags
){
	d[0]=(uint8_t)clock_10khz;
	d[1]=(uint8_t)(clock_10khz>>8);
	d[2]=(uint8_t)hactive;
	d[3]=(uint8_t)hblank;
	d[4]=(uint8_t)((hactive>>8)<<4|(hblank>>8));
	d[5]=(uint8_t)vactive;
	d[6]=(uint8_t)vblank;
	d[7]=(uint8_t)((vactive>>8)<<4|(vblank>>8));
	d[8]=hoff;
	d[9]=hwidth;
	d[10]=(uint8_t)(voff<<4|(vwidth&0xfU));
	d[11]=(uint8_t)(((hoff>>2)&0xc0U)|((hwidth>>4)&0x30U)|
		((voff>>2)&0x0cU)|((vwidth>>4)&0x03U));
	d[17]=flags;
}

static void edid_tv_test_build(bool television){
	static const uint8_t header[8]={0,255,255,255,255,255,255,0};
	uint8_t*base=edid_tv_test_data;
	uint8_t*extension=edid_tv_test_data+DISPLAY_EDID_BLOCK_SIZE;
	memzero(edid_tv_test_data,sizeof(edid_tv_test_data));
	memcpy(base,header,sizeof(header));
	base[18]=1;
	base[19]=4;
	base[126]=1;
	edid_tv_test_dtd(base+54,2517,640,160,480,45,16,96,10,2,0x18);
	edid_tv_test_checksum(base);
	extension[0]=0x70;
	extension[1]=0x20;
	extension[2]=0;
	extension[3]=television?3:4;
	extension[4]=0;
	extension[5]=(uint8_t)-(extension[1]+extension[3]);
	edid_tv_test_checksum(extension);
}

static device edid_tv_test_aux_dev={.id="pipeline-edid-tv-aux"};
static size_t edid_tv_test_aux_offset;

static int edid_tv_test_aux_transfer(
	display_dp_aux*aux,uint8_t request,uint32_t address,
	void*buffer,size_t size
){
	uint8_t*bytes=buffer;
	(void)aux;
	if(request&DISPLAY_DP_AUX_I2C_READ){
		if(address!=0x50U||edid_tv_test_aux_offset+size>sizeof(edid_tv_test_data))
			return -EIO;
		memcpy(bytes,edid_tv_test_data+edid_tv_test_aux_offset,size);
		edid_tv_test_aux_offset+=size;
		return (int)size;
	}
	if(address==0x50U&&size==1U){
		edid_tv_test_aux_offset=bytes[0];
		return 1;
	}
	return -EIO;
}

static const display_dp_aux_ops edid_tv_test_aux_ops={
	.transfer=edid_tv_test_aux_transfer,
};

static int edid_tv_test_get_modes(
	display_connector*connector,display_timing*modes,size_t capacity
){
	static qcom_dp dp;
	int r;
	memzero(&dp,sizeof(dp));
	edid_tv_test_aux_offset=0;
	dp.aux=(display_dp_aux){
		.dev=&edid_tv_test_aux_dev,
		.name="pipeline-edid-tv",
		.ops=&edid_tv_test_aux_ops,
	};
	if(display_dp_aux_register(&dp.aux)<0)return -EIO;
	r=qcom_dp_read_modes(&dp,0,connector,modes,capacity);
	(void)display_dp_aux_unregister(&dp.aux);
	return r;
}

static const display_connector_ops edid_tv_test_connector_ops={
	.detect=connector_detect,
	.get_modes=edid_tv_test_get_modes,
	.mode_valid=hotplug_mode_valid,
};

static int edid_tv_test_caps(display_output*output,uint32_t*features){
	window_device windowdev={.display=output->dev};
	window_request request={.device=&windowdev};
	const void*data;
	size_t length;
	ipcbus_view value;
	int64_t value_int;
	int r=window_method_caps(&request);
	if(!r&&request.replying){
		ipcbus_write_map_end(&request.reply);
		r=ipcbus_writer_finish(&request.reply,&data,&length);
		if(!r){
			value=ipcbus_view_root(data,length,NULL);
			r=ipcbus_view_int(ipcbus_view_get(value,"features"),&value_int)?0:EINVAL;
			if(!r)*features=(uint32_t)value_int;
		}
		ipcbus_writer_fini(&request.reply);
	}
	return r;
}

static int test_edid_television_caps(display_output*output){
	struct link_update_test test={.output=output};
	const display_connector_ops*old_ops=output->connector->ops;
	bool require_modes=output->connector->require_modes;
	uint32_t features=0;
	int error=EFAULT;
	state.connector_status[1]=DISPLAY_CONNECTOR_STATUS_CONNECTED;
	hotplug_max_width=0;
	output->connector->require_modes=true;
	output->connector->ops=&edid_tv_test_connector_ops;
	edid_tv_test_build(true);
	if(display_output_refresh_link(output,test_link_quiesced,&test)||
		!output->active||!output->display.registered||
		output->mode_count!=1||!output->connector->tv_sink||
		output->display.sink_type!=DISPLAY_SINK_TELEVISION){
		log_error("EDID TV producer: refresh did not publish a television sink");
		goto out;
	}
	if(edid_tv_test_caps(output,&features)||
		!(features&WINDOW_FEATURE_EXTERNAL_OUTPUT)||
		!(features&WINDOW_FEATURE_TV_SINK)){
		log_error("EDID TV producer: Caps did not advertise a television sink");
		goto out;
	}
	edid_tv_test_build(false);
	if(display_output_refresh_link(output,test_link_quiesced,&test)||
		!output->active||output->connector->tv_sink||
		output->display.sink_type!=DISPLAY_SINK_EXTERNAL){
		log_error("EDID TV producer: non-TV refresh did not reset the sink");
		goto out;
	}
	features=0;
	if(edid_tv_test_caps(output,&features)||
		!(features&WINDOW_FEATURE_EXTERNAL_OUTPUT)||
		(features&WINDOW_FEATURE_TV_SINK)){
		log_error("EDID TV producer: non-TV Caps kept the television sink");
		goto out;
	}
	state.connector_status[1]=DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	if(display_output_refresh_link(output,test_link_quiesced,&test)||
		output->active||output->display.registered){
		log_error("EDID TV producer: disconnect did not release the output");
		goto out;
	}
	error=0;
out:
	output->connector->require_modes=require_modes;
	output->connector->ops=old_ops;
	return error;
}

static display_refresh_modes custom_refresh_modes;

static int custom_refresh_get(display_connector *connector,
			      display_refresh_modes *modes)
{
	(void)connector;
	memzero(modes, sizeof(*modes));
	modes->link_count = 1;
	modes->custom_count = 2;
	modes->custom[0].rate = 60000;
	modes->custom[0].timing = test_timings[0];
	modes->custom[1].rate = 90000;
	modes->custom[1].timing = test_timings[0];
	modes->custom[1].timing.hdisplay = 8;
	modes->custom[1].timing.hsync_start = 9;
	modes->custom[1].timing.hsync_end = 10;
	modes->custom[1].timing.htotal = 12;
	modes->rates[0] = 60000;
	modes->rates[1] = 90000;
	modes->rate_count = 2;
	return 0;
}

static const display_connector_ops custom_refresh_ops = {
	.detect = connector_detect,
	.mode_valid = hotplug_mode_valid,
	.get_refresh_modes = custom_refresh_get,
};

static int test_custom_timing_link_check(display_output *output)
{
	const display_connector_ops *old_ops = output->connector->ops;
	int error = EFAULT;

	output->connector->ops = &custom_refresh_ops;
	hotplug_max_width = 4;
	if (display_pipeline_ops.get_refresh_modes(output->dev, &custom_refresh_modes))
		goto out;
	if (custom_refresh_modes.custom_count != 1 ||
	    custom_refresh_modes.custom[0].rate != 60000 ||
	    custom_refresh_modes.rate_count != 1 ||
	    custom_refresh_modes.rates[0] != 60000)
		goto out;
	error = 0;
out:
	hotplug_max_width = 0;
	output->connector->ops = old_ops;
	return error;
}

static int test_dormant_output(void)
{
	device master = { .id = "pipeline-dormant-master" };
	device dev = { .id = "pipeline-dormant-output",
		.driver = &pipeline_test_display_driver.driver };
	display_pipeline pipeline = { 0 };
	display_plane plane = { .dev = &dev, .ops = &plane_ops };
	display_crtc crtc = { .dev = &dev, .ops = &crtc_ops, .primary = &plane };
	display_encoder encoder = { .dev = &dev, .ops = &encoder_ops };
	display_connector_status status = DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	display_connector connector = { .dev = &dev, .ops = &hotplug_connector_ops,
		.encoder = &encoder, .private = &status };
	display_output output = { 0 };
	display_output_info info;
	unsigned int reads = hotplug_reads;

	dev.data = &output;
	CHKRET(display_pipeline_init(&pipeline, &master, "pipeline-dormant"));
	CHKRET(display_plane_register(&pipeline, &plane));
	CHKRET(display_crtc_register(&pipeline, &crtc));
	CHKRET(display_encoder_register(&pipeline, &encoder));
	CHKRET(display_connector_register(&pipeline, &connector));
	CHKRET(display_output_init(&output, &dev, &pipeline, &plane, &crtc,
				  &encoder, &connector, NULL, 0));
	CHKRET(display_output_get_info(&output, &info));
	if (info.mode_count || info.active || output.scanout ||
	    output.display.registered || hotplug_reads != reads)
		return EFAULT;
	CHKRET(display_output_deinit(&output));
	status = DISPLAY_CONNECTOR_STATUS_CONNECTED;
	connector.require_modes = true;
	hotplug_count = 0;
	hotplug_error = 0;
	reads = hotplug_reads;
	CHKRET(display_output_init(&output, &dev, &pipeline, &plane, &crtc,
				  &encoder, &connector, NULL, 0));
	if (output.mode_count || output.active || output.display.registered ||
	    hotplug_reads != reads + 1)
		return EFAULT;
	CHKRET(display_output_deinit(&output));
	CHKRET(display_connector_unregister(&connector));
	CHKRET(display_encoder_unregister(&encoder));
	CHKRET(display_crtc_unregister(&crtc));
	CHKRET(display_plane_unregister(&plane));
	return display_pipeline_deinit(&pipeline);
}

static display_output*retry_output;
static bool retry_held;

static void retry_crtc_disable(display_crtc*crtc){
	(void)crtc;
	if(retry_output&&!retry_held){
		atomic_inc(&retry_output->references);
		retry_held=true;
	}
}

static const display_crtc_ops retry_crtc_ops={
	.atomic_enable=crtc_enable,
	.atomic_disable=retry_crtc_disable,
	.atomic_flush=crtc_flush,
};

static int test_deinit_retry(void){
	device master={.id="pipeline-retry-master"};
	device dev={.id="pipeline-retry-output",
		.driver=&pipeline_test_display_driver.driver};
	display_pipeline pipeline={0};
	display_plane plane={.dev=&dev,.ops=&plane_ops};
	display_crtc crtc={.dev=&dev,.ops=&retry_crtc_ops,.primary=&plane};
	display_encoder encoder={.dev=&dev,.ops=&encoder_ops};
	display_connector_status status=DISPLAY_CONNECTOR_STATUS_CONNECTED;
	display_connector connector={.dev=&dev,.ops=&connector_ops,
		.encoder=&encoder,.private=&status};
	display_output output={0};
	int r;
	dev.data=&output;
	CHKRET(display_pipeline_init(&pipeline,&master,"pipeline-deinit-retry"));
	CHKRET(display_plane_register(&pipeline,&plane));
	CHKRET(display_crtc_register(&pipeline,&crtc));
	CHKRET(display_encoder_register(&pipeline,&encoder));
	CHKRET(display_connector_register(&pipeline,&connector));
	CHKRET(display_output_init(&output,&dev,&pipeline,&plane,&crtc,
		&encoder,&connector,NULL,0));
	retry_output=&output;
	retry_held=false;
	r=display_output_deinit(&output);
	retry_output=NULL;
	if(r!=EBUSY||!retry_held||!output.registered||output.unregistering||
		!output.pipeline||!output.scanout||output.display.registered)
		goto fail;
	display_output_put(&output);
	CHKRET(display_output_deinit(&output));
	if(output.pipeline||output.registered||output.scanout||output.display.registered)
		goto fail;
	CHKRET(display_connector_unregister(&connector));
	CHKRET(display_encoder_unregister(&encoder));
	CHKRET(display_crtc_unregister(&crtc));
	CHKRET(display_plane_unregister(&plane));
	return display_pipeline_deinit(&pipeline);
fail:
	(void)display_output_deinit(&output);
	(void)display_connector_unregister(&connector);
	(void)display_encoder_unregister(&encoder);
	(void)display_crtc_unregister(&crtc);
	(void)display_plane_unregister(&plane);
	(void)display_pipeline_deinit(&pipeline);
	return EFAULT;
}

static int test_link_updates(display_output *output)
{
	struct link_update_test test = { .output = output };
	int error;

	error = display_output_update_link(output, test_link_quiesced, &test);
	if (error || test.calls != 1 || !output->active)
		return EFAULT;
	test.error = EIO;
	if (display_output_update_link(output, test_link_quiesced, &test) != EIO ||
	    output->active)
		return EFAULT;
	test.error = 0;
	state.connector_status[1] = DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	error = display_output_update_link(output, test_link_quiesced, &test);
	if (error || output->active)
		return EFAULT;
	state.connector_status[1] = DISPLAY_CONNECTOR_STATUS_CONNECTED;
	error = display_output_update_link(output, test_link_quiesced, &test);
	return error || !output->active || test.calls != 4 ? EFAULT : 0;
}

static int test_mode_commit(void){
	static display_output conflict;
	static device conflict_dev={.id="pipeline-selftest-conflict"};
	display_output_info info;
	display_output*held;
	display_bridge extra_bridge;
	display_timing timing;
	display_mode mode;
	display_connector_status status;
	device bridge_dev={.id="pipeline-selftest-extra-bridge"};
	uint64_t generation;
	unsigned bridge_disables,bridge_enables;
	int r;
	CHKRET(test_output_prepare(&test_output[0],0));
	if(display_pipeline_output_count(&test_pipeline)!=1)RET(EFAULT);
	CHKRET(display_output_set_timing(&test_output[0],0));
	if(
		!test_output[0].active||test_output[0].current_mode!=0||
		!test_output[0].crtc->enabled||!test_output[0].encoder->enabled
	)RET(EFAULT);
	CHKRET(display_output_set_timing(&test_output[0],1));
	if(
		test_output[0].current_mode!=1||state.crtc_enables!=2||state.encoder_enables!=2||state.bridge_pre_enables!=2||
		state.bridge_enables!=2||state.plane_disables!=1||
		state.crtc_disables!=1||state.encoder_disables!=1||
		state.bridge_disables!=1
	)RET(EFAULT);
	state.fail_crtc_mode=test_timings[0].id;
	if(display_output_set_timing(&test_output[0],0)!=EIO)RET(EFAULT);
	state.fail_crtc_mode=UINT32_MAX;
	if(!test_output[0].active||test_output[0].current_mode!=1)RET(EFAULT);
	conflict=test_output[0];
	conflict_dev.data=&conflict;
	conflict.dev=&conflict_dev;
	conflict.active=false,conflict.hardware_composed=false;
	conflict.registered=false,conflict.unregistering=false;
	atomic_set(&conflict.references,0);
	mutex_init(&conflict.commit_lock,"pipeline-selftest-conflict");
	if(display_output_register(&conflict)!=EBUSY)RET(EFAULT);
	CHKRET(test_output_prepare(&test_output[1],1));
	CHKRET(display_output_set_timing(&test_output[1],0));
	generation=display_pipeline_output_generation(&test_pipeline);
	if(display_pipeline_output_count(&test_pipeline)!=2||generation!=2)RET(EFAULT);
	held=display_pipeline_output_get(&test_pipeline,1);
	if(held!=&test_output[1])RET(EFAULT);
	CHKRET(display_output_get_info(held,&info));
	CHKRET(display_output_mode_get(held,1,&timing,&mode));
	if(
		info.index!=1||info.mode_count!=DISPLAY_PIPELINE_MODE_GROWTH_COUNT||!info.active||
		info.crtc_index!=1||info.encoder_index!=1||info.connector_index!=1||
		info.connector_status!=DISPLAY_CONNECTOR_STATUS_CONNECTED||
		timing.id!=test_timings[1].id||mode.id!=timing.id
	)RET(EFAULT);
	CHKRET(display_output_mode_get(held,DISPLAY_PIPELINE_MODE_GROWTH_COUNT-1U,&timing,&mode));
	if(timing.id!=DISPLAY_PIPELINE_MODE_GROWTH_COUNT-1U||mode.id!=timing.id)RET(EFAULT);
	display_output_put(held);
	extra_bridge=(display_bridge){
		.dev=&bridge_dev,
		.name="test-extra-bridge",
		.ops=&bridge_ops,
	};
	bridge_disables=state.bridge_disables,bridge_enables=state.bridge_enables;
	CHKRET(display_bridge_attach_output(&test_output[1],&extra_bridge));
	if(
		!test_output[1].active||extra_bridge.pipeline!=&test_pipeline||
		extra_bridge.encoder!=&test_encoder[1]||test_bridge[1].next!=&extra_bridge||
		state.bridge_disables!=bridge_disables+1||state.bridge_enables!=bridge_enables+2
	)RET(EFAULT);
	bridge_disables=state.bridge_disables,bridge_enables=state.bridge_enables;
	CHKRET(display_bridge_detach_output(&test_output[1],&extra_bridge));
	if(
		!test_output[1].active||extra_bridge.pipeline||extra_bridge.encoder||
		test_bridge[1].next||state.bridge_disables!=bridge_disables+2||
		state.bridge_enables!=bridge_enables+1
	)RET(EFAULT);
	held=display_pipeline_output_get(&test_pipeline,0);
	if(held!=&test_output[0])RET(EFAULT);
	CHKRET(display_output_disable(&test_output[0]));
	if(display_output_unregister(&test_output[0])!=EBUSY)RET(EFAULT);
	display_output_put(held);
	CHKRET(display_output_unregister(&test_output[0]));
	if(display_pipeline_output_count(&test_pipeline)!=1)RET(EFAULT);
	held=display_pipeline_output_get(&test_pipeline,0);
	if(held!=&test_output[1])RET(EFAULT);
	CHKRET(display_output_get_info(held,&info));
	display_output_put(held);
	if(info.index!=0)RET(EFAULT);
	state.connector_status[1]=DISPLAY_CONNECTOR_STATUS_DISCONNECTED;
	CHKRET(display_output_detect(&test_output[1],&status));
	if(status!=DISPLAY_CONNECTOR_STATUS_DISCONNECTED||test_output[1].active)RET(EFAULT);
	if(display_output_set_timing(&test_output[1],0)!=ENODEV)RET(EFAULT);
	state.connector_status[1]=DISPLAY_CONNECTOR_STATUS_CONNECTED;
	CHKRET(display_output_detect(&test_output[1],&status));
	CHKRET(display_output_set_timing(&test_output[1],0));
	CHKRET(test_surface_commits());
	CHKRET(test_rotated_commits());
	CHKRET(test_link_updates(&test_output[1]));
	CHKRET(test_checked_stops(&test_output[1]));
	CHKRET(test_mode_catalogues(&test_output[1]));
	CHKRET(test_edid_television_caps(&test_output[1]));
	CHKRET(test_custom_timing_link_check(&test_output[1]));
	CHKRET(display_output_disable(&test_output[1]));
	CHKRET(display_output_unregister(&test_output[1]));
	if(display_pipeline_output_count(&test_pipeline)||display_pipeline_output_generation(&test_pipeline)!=4)RET(EFAULT);
	for(size_t i=ARRAYLEN(test_plane);i>0;i--){
		size_t index=i-1U;
		CHKRET(display_connector_unregister(&test_connector[index]));
		CHKRET(display_bridge_unregister(&test_bridge[index]));
		CHKRET(display_encoder_unregister(&test_encoder[index]));
		CHKRET(display_crtc_unregister(&test_crtc[index]));
		CHKRET(display_plane_unregister(&test_plane[index]));
	}
	if((r=display_pipeline_deinit(&test_pipeline))!=0)return r;
	return 0;
}

static int test_links(void){
	fdt tree=NULL;
	of_node node;
	display_mipi_dsi_host host={.dev=&dsi_dev,.ops=&dsi_ops};
	display_dp_aux aux={.dev=&dp_dev,.name="test-dp-aux",.ops=&dp_ops};
	display_dp_link link;
	uint8_t payload[20];
	dsi_dev.of.fdt=&tree,dsi_dev.of.node=7,node=dsi_dev.of;
	CHKRET(display_mipi_dsi_host_register(&host));
	if(display_mipi_dsi_host_find(&node)!=&host||host.ops->transfer(&host,0,0,NULL,0,NULL,0)!=0)RET(EFAULT);
	CHKRET(display_mipi_dsi_host_unregister(&host));
	state.dpcd[0]=0x14,state.dpcd[1]=0x14,state.dpcd[2]=0xc4;
	CHKRET(display_dp_aux_register(&aux));
	CHKRET(display_dp_link_probe(&aux,&link));
	if(link.revision!=0x14||link.max_rate_khz!=540000||link.max_lanes!=4||!link.enhanced_framing||!link.tps3_supported)RET(EFAULT);
	memset(payload,0xa5,sizeof(payload));
	CHKRET(display_dp_dpcd_write(&aux,16,payload,sizeof(payload)));
	memzero(payload,sizeof(payload));
	CHKRET(display_dp_dpcd_read(&aux,16,payload,sizeof(payload)));
	for(size_t i=0;i<sizeof(payload);i++)if(payload[i]!=0xa5)RET(EFAULT);
	CHKRET(display_dp_link_configure(&aux,&link,270000,2));
	CHKRET(display_dp_stream_enable(&aux,&link,&display_default_timings[0]));
	display_dp_stream_disable(&aux,&link);
	if(state.dp_transfers!=5||state.dp_configures!=1||state.dp_enables!=1||state.dp_disables!=1)RET(EFAULT);
	CHKRET(display_dp_aux_unregister(&aux));
	return 0;
}

static int display_pipeline_selftest(void)
{
	int r;

	memzero(&state, sizeof(state));
	state.fail_crtc_mode = UINT32_MAX;
	r = test_rate_transaction();
	if (r){
		goto fail;
	}
		log_debug("rate transaction passed");
	r = test_rate_transaction_lifetime();
	if (r){
		goto fail;
	}
		log_debug("rate lifetime passed");
	r = test_rate_review_regressions(false);
	int rate_stop = test_rate_review_regressions(true);
	if (!r)
		r = rate_stop;
	if (r)
		goto fail;
	r = test_registry_growth();
	if (!r)
		r = test_bridge_chain();
	if (r)
		goto fail;
	memzero(&state, sizeof(state));
	state.fail_crtc_mode = UINT32_MAX;
	for (size_t i = 0; i < ARRAYLEN(state.connector_status); i++)
		state.connector_status[i] = DISPLAY_CONNECTOR_STATUS_CONNECTED;
	r = display_pipeline_init(&test_pipeline, &master_dev, "pipeline-selftest");
	if (!r)
		r = test_objects();
	if (!r)
		r = test_mode_commit();
	if (!r)
		r = test_links();
	if (!r)
		r = test_dormant_output();
	if (!r)
		r = test_deinit_retry();
	if (r)
		goto fail;
	log_info("Display pipeline self test passed");
	return 0;
fail:
	log_error("Display pipeline self test failed: %s", strerror(r));
	return r;
}

REGISTER_DRIVER_SELFTEST(display,"display","display pipeline self test",display_pipeline_selftest,SELFTEST_DEFAULT);
