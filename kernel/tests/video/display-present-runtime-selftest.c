/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "display-present-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-present.h>
#include<kernel/interaction/display/display-surface.h>
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/task/signal.h>
#include<kernel/task/task-api.h>
#include<kernel/task/wait-event.h>
#include"../../drivers/interaction/display/core/display/frame-private.h"

typedef struct native_present_fixture{
	display_device display;
	device dev;
	display_mode mode;
	uint32_t pixels[4];
	delayed_work tick;
	delayed_work late_frame;
	completion timeout_entered,timeout_release;
	bool ticking;
	bool timeout_next,late_frame_pending,timeout_wait,timeout_done_manual;
}native_present_fixture;

#define NATIVE_LATE_FRAME_MS 150U

static void native_present_tick(work_struct*work){
	native_present_fixture*fixture=container_of(to_delayed_work(work),
		native_present_fixture,tick);
	if(!fixture->ticking)return;
	display_frame_tick(&fixture->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	queue_delayed_work(system_wq,&fixture->tick,1);
}

static void native_present_grant(native_present_fixture*fixture,display_present_queue*queue){
	display_present_queue_flush(queue);
	display_frame_tick(&fixture->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&fixture->display.frame_clock->work);
}

static void native_present_pulse(native_present_fixture*fixture,display_present_queue*queue){
	native_present_grant(fixture,queue);
	display_present_queue_flush(queue);
}

static void native_present_late_frame(work_struct*work){
	native_present_fixture*fixture=container_of(to_delayed_work(work),
		native_present_fixture,late_frame);
	uint64_t now;
	if(!fixture->late_frame_pending)return;
	fixture->late_frame_pending=false;
	now=display_frame_now_ns();
	display_frame_tick(&fixture->dev,DISPLAY_FRAME_TE,now);
	display_frame_done(&fixture->dev,now,0);
}

static int native_present_check(device*dev,const gfx_bo*bo){
	native_present_fixture*fixture=dev?dev->data:NULL;
	if(!fixture||!bo)return EINVAL;
	return bo->width==fixture->mode.width&&bo->height==fixture->mode.height&&
		bo->stride==fixture->mode.stride?0:EINVAL;
}

static int native_present(device*dev,gfx_bo*bo,const area*damage,
	display_frame_state*state,bool*retained){
	uint64_t now;
	(void)bo;
	(void)damage;
	if(!retained||!state||native_present_check(dev,bo))return EINVAL;
	*retained=true;
	native_present_fixture*fixture=dev?dev->data:NULL;
	if(__atomic_exchange_n(&fixture->timeout_next,false,__ATOMIC_ACQ_REL)){
		if(fixture->timeout_wait){
			complete(&fixture->timeout_entered);
			while(wait_for_completion(&fixture->timeout_release)==EINTR);
		}
		if(!fixture->timeout_done_manual){
			fixture->late_frame_pending=true;
			queue_delayed_work(system_wq,&fixture->late_frame,NATIVE_LATE_FRAME_MS);
		}
		return ETIMEDOUT;
	}
	now=display_frame_now_ns();
	display_frame_tick(dev,DISPLAY_FRAME_TE,now);
	display_frame_done(dev,now,0);
	return display_frame_get(dev,state);
}

static int native_present_stop(device*dev){
	return dev&&dev->data?0:EINVAL;
}

static const display_ops native_present_ops={
	.present_check=native_present_check,
	.present=native_present,
	.present_stop=native_present_stop,
};

static display_driver native_present_driver={
	.driver={
		.id="display-native-fixture",
		.name="Native display fixture",
		.type=DRIVER_DISPLAY,
	},
	.ops=&native_present_ops,
};

static int native_present_fixture_register(native_present_fixture*fixture);

typedef struct present_writer_state{
	completion entered,release;
	bool gate;
}present_writer_state;

static int present_writer_exec(gfx2d_engine*engine,const gfx2d_op*op,void*src,void*dst){
	present_writer_state*state=engine?engine->private_data:NULL;
	if(!state||dst!=op->dst->cpu||(op->src&&src!=op->src->cpu))return EFAULT;
	if(__atomic_exchange_n(&state->gate,false,__ATOMIC_ACQ_REL)){
		complete(&state->entered);
		while(wait_for_completion(&state->release)==EINTR);
	}
	return gfx2d_cpu_exec(op);
}

static int present_writer_map(gfx2d_engine*engine,gfx_bo*bo,bool write,void**mapping){
	(void)engine;
	(void)write;
	if(!bo||!mapping)return EINVAL;
	*mapping=bo->cpu;
	return 0;
}

static void present_writer_unmap(gfx2d_engine*engine,gfx_bo*bo,bool write,void*mapping){
	(void)engine;
	(void)bo;
	(void)write;
	(void)mapping;
}

static const gfx2d_ops present_writer_ops={
	.exec=present_writer_exec,
	.map=present_writer_map,
	.unmap=present_writer_unmap,
};

typedef struct fenced_lock_fixture{
	display_device display;
	device dev;
	display_mode mode;
	uint32_t pixels[4];
	uint32_t surface_pixels[4];
	completion checked,done;
	display_surface*surface;
	int result;
}fenced_lock_fixture;

static int fenced_lock_compose(
	device*dev,const display_layer_view*views,size_t count,const area*dirty
){
	(void)dev;
	(void)views;
	(void)count;
	(void)dirty;
	return ENOTSUP;
}

static int fenced_lock_present_check(device*dev,const gfx_bo*bo){
	fenced_lock_fixture*fixture=dev?dev->data:NULL;
	if(!fixture||!bo)return EINVAL;
	complete(&fixture->checked);
	return bo->width==fixture->mode.width&&bo->height==fixture->mode.height&&
		bo->stride==fixture->mode.stride?0:EINVAL;
}

static int fenced_lock_present(device*dev,gfx_bo*bo,const area*damage,
	display_frame_state*state,bool*retained){
	(void)bo;
	(void)damage;
	if(!state||!retained)return EINVAL;
	*retained=true;
	display_frame_tick(dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	display_frame_done(dev,display_frame_now_ns(),0);
	return display_frame_get(dev,state);
}

static int fenced_lock_present_stop(device*dev){
	return dev&&dev->data?0:EINVAL;
}

static const display_ops fenced_lock_ops={
	.compose=fenced_lock_compose,
	.present_check=fenced_lock_present_check,
	.present=fenced_lock_present,
	.present_stop=fenced_lock_present_stop,
};

static display_driver fenced_lock_driver={
	.driver={
		.id="display-fenced-lock-fixture",
		.name="Fenced lock fixture",
		.type=DRIVER_DISPLAY,
	},
	.ops=&fenced_lock_ops,
};

static int fenced_lock_worker(void*data){
	fenced_lock_fixture*fixture=data;
	area full={{0,0},{2,2}};
	fixture->result=display_surface_refresh(fixture->surface,&full);
	complete(&fixture->done);
	return 0;
}

static fdt fenced_tree;

static int fenced_lock_teardown(fenced_lock_fixture*fixture){
	int r=0,error;
	if(fixture->surface){
		for(unsigned i=0;(error=display_surface_destroy(fixture->surface))==EBUSY&&i<5000;i++)
			task_msleep(1);
		if(error)r=error;
		else fixture->surface=NULL;
	}
	if(fixture->display.registered){
		for(unsigned i=0;(error=display_device_unregister(&fixture->display))==EBUSY&&i<5000;i++)
			task_msleep(1);
		if(error&&!r)r=error;
	}
	return r;
}

static int fenced_present_lock_run(fenced_lock_fixture*f){
	present_writer_state engine_state={0};
	gfx2d_engine engine={
		.name="fenced-lock-engine",
		.ops=&present_writer_ops,
		.caps=GFX2D_CAP_ALL,
		.formats=GFX2D_FORMATS,
		.private_data=&engine_state,
		.validated=true,
	};
	task*worker=NULL;
	bool interrupted=false;
	int r=0;
	f->mode=(display_mode){
		.id=0,.width=2,.height=2,.stride=8,.buffer_length=16,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000,
	};
	f->dev=(device){
		.id="display-fenced-lock-output",
		.driver=&fenced_lock_driver.driver,
		.data=f,
		.of={.fdt=&fenced_tree},
	};
	completion_init(&f->checked,"fenced-lock-checked");
	completion_init(&f->done,"fenced-lock-done");
	memset(f->surface_pixels,0x44,sizeof(f->surface_pixels));
	if((r=display_device_init(&f->display,&f->dev,f->pixels,
			sizeof(f->pixels),&f->mode,1,0)))return r;
	if((r=display_surface_create(f->display.endpoint,f->surface_pixels,
			sizeof(f->surface_pixels),2,2,8,FORMAT_BGRA8888,&f->surface)))goto out;
	if((r=display_surface_activate(f->surface)))goto out;
	if((r=gfx2d_engine_register(&engine)))goto out;
	worker=task_create_kernel_ex("fenced-lock-refresh",fenced_lock_worker,
			f,TASK_PRIORITY_DEFAULT,false);
	if(!worker||(r=task_start(worker))){
		r=worker? r:ENOMEM;
		goto out;
	}
	if(wait_for_completion_timeout(&f->checked,1000)){
		signal_send(worker,SIGUSR1,SI_KERNEL,0);
		interrupted=true;
		r=ETIMEDOUT;
	}else if(wait_for_completion_timeout(&f->done,1000)){
		signal_send(worker,SIGUSR1,SI_KERNEL,0);
		interrupted=true;
		r=ETIMEDOUT;
	}
	{
		int code=0;
		if(task_join(worker,&code))r=EIO;
		else if(!r&&code)r=code;
	}
	worker=NULL;
	if(r||f->result||interrupted){
		log_error("FAIL: fenced refresh returned %d after present validation (%d)",
			f->result,r);
		r=f->result?:r;
	}
out:
	if(engine.registered)gfx2d_engine_unregister(&engine);
	{
		int teardown=fenced_lock_teardown(f);
		if(teardown){
			log_error("FAIL: fenced lock fixture teardown returned %d",teardown);
			r=r?:teardown;
		}
	}
	if(!r)log_debug("PASS: fenced refresh completed while endpoint access was held");
	return r;
}

static int fenced_present_lock_selftest(void){
	fenced_lock_fixture*fixture=calloc(1,sizeof(*fixture));
	if(!fixture)return ENOMEM;
	int r=fenced_present_lock_run(fixture);
	if(!fixture->display.registered&&!fixture->surface)free(fixture);
	return r;
}

static int present_writer_reservation_selftest(void){
	static native_present_fixture fixture;
	present_writer_state state={0};
	gfx2d_engine engine={
		.name="present-writer-fixture",
		.ops=&present_writer_ops,
		.caps=GFX2D_CAP_ALL,
		.formats=GFX2D_FORMATS,
		.private_data=&state,
	};
	gfx2d_queue*queue=NULL;
	display_present_queue*present_queue=NULL;
	gfx_bo*bo=NULL;
	display_present*present=NULL;
	display_frame_state clock;
	area full={{0,0},{2,2}};
	gfx2d_op op;
	uint64_t sequence=0;
	memzero(&fixture,sizeof(fixture));
	int r=native_present_fixture_register(&fixture);
	if(r)return r;
	completion_init(&state.entered,"present-writer-entered");
	completion_init(&state.release,"present-writer-release");
	state.gate=true;
	if(!r)r=gfx2d_engine_register(&engine);
	if(!r)queue=gfx2d_queue_create();
	if(!r&&!queue)r=ENOMEM;
	if(!r)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&bo);
	op=(gfx2d_op){.dst=bo,.cmd={.op=GFX2D_FILL,.to={0,0,2,2},.argb=0xff13579b}};
	if(!r)r=gfx2d_submit(queue,&op,1,NULL,0,&sequence);
	if(!r)r=selftest_wait_completion(&state.entered);
	if(!r)present_queue=display_present_queue_get(fixture.display.endpoint);
	if(!r&&!present_queue)r=errno?:ENOMEM;
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)r=display_present_submit(present_queue,clock.generation,bo,&full,NULL,0,1,&present);
	if(r!=EINVAL){
		log_error("FAIL: fenced present rejects an unfinished GFX2D writer without acquire (got %d)",r);
		r=EIO;
	}else{
		log_debug("PASS: fenced present rejects an unfinished GFX2D writer without acquire");
		r=0;
	}
	if(present){
		(void)display_present_cancel(present);
		display_present_put(present);
	}
	complete(&state.release);
	if(queue&&sequence)(void)gfx2d_wait(queue,sequence,2000);
	if(present_queue)display_present_queue_put(present_queue);
	if(queue)gfx2d_queue_destroy(queue);
	if(engine.registered)gfx2d_engine_unregister(&engine);
	gfx_bo_put(bo);
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

static int native_present_fixture_register(native_present_fixture*fixture){
	fixture->mode=(display_mode){
		.id=0,.width=2,.height=2,.stride=8,.buffer_length=16,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000,
	};
	fixture->dev=(device){
		.id="display-native-fixture-output",
		.driver=&native_present_driver.driver,
		.data=&fixture->display,
	};
	INIT_DELAYED_WORK(&fixture->tick,native_present_tick);
	INIT_DELAYED_WORK(&fixture->late_frame,native_present_late_frame);
	int r=display_device_init(&fixture->display,&fixture->dev,fixture->pixels,
		sizeof(fixture->pixels),&fixture->mode,1,0);
	if(!r){
		fixture->ticking=true;
		queue_delayed_work(system_wq,&fixture->tick,1);
	}
	return r;
}

static int present_runtime_output(display_endpoint*endpoint){
	display_access access;
	display_mode mode;
	display_frame_state clock;
	display_present_queue*queue=NULL;
	gfx_bo*buffers[2]={0};
	display_present*presents[2]={0};
	display_fence*shown[2]={0},*released[2]={0};
	uint64_t previous=0;
	int r=display_endpoint_access_begin(endpoint,&access);
	if(r)return r;
	const display_driver*driver=(const display_driver*)access.device->driver;
	if(!driver->ops||!driver->ops->present)r=ENOTSUP;
	else r=display_mode_current(access.device,NULL,&mode);
	if(!r)r=display_frame_get(access.device,&clock);
	display_endpoint_access_end(&access);
	if(r)return r;
	if(!(queue=display_present_queue_get(endpoint)))return errno?:ENOMEM;
	area full={{0,0},{mode.width,mode.height}};
	for(unsigned i=0;i<2&&!r;i++){
		r=gfx_bo_create_cached(mode.width,mode.height,mode.stride,mode.format,&buffers[i]);
		if(r)break;
		memset(buffers[i]->cpu,i?0x60:0x20,buffers[i]->size);
		r=display_present_submit(queue,clock.generation,buffers[i],&full,NULL,0,i+1,&presents[i]);
		if(r)break;
		shown[i]=display_present_fence(presents[i],false);
		released[i]=display_present_fence(presents[i],true);
		r=display_fence_wait(shown[i],3000);
		if(!r&&display_fence_wait(released[i],0)!=EAGAIN)r=EIO;
		if(!r&&i)r=display_fence_wait(released[0],3000);
		display_fence_state state;
		(void)display_fence_get_state(shown[i],&state);
		if(!r&&(state.source!=DISPLAY_FRAME_TE&&state.source!=DISPLAY_FRAME_VBLANK))r=ENODATA;
		if(!r&&i&&state.sequence<=previous)r=EIO;
		previous=state.sequence;
		log_debug("native present: id=%llu sequence=%llu source=%u retirement_ns=%llu error=%d",
			(unsigned long long)display_present_id(presents[i]),(unsigned long long)state.sequence,
			(unsigned)state.source,(unsigned long long)state.timestamp_ns,r);
	}
	for(unsigned i=0;i<2;i++){
		display_fence_put(shown[i]),display_fence_put(released[i]);
		display_present_put(presents[i]);
		gfx_bo_put(buffers[i]);
	}
	display_present_queue_put(queue);
	return r;
}

/* A clock that lost its timing and found it again must not leave the present queue refusing every present. */
static int present_timing_recovery_selftest(void){
	static native_present_fixture fixture;
	display_present_queue*queue=NULL;
	display_present*present=NULL;
	display_fence*shown=NULL;
	display_frame_state clock;
	gfx_bo*bo=NULL;
	area full={{0,0},{2,2}};
	int r,lost=0,recovered=0;
	memzero(&fixture,sizeof(fixture));
	if((r=native_present_fixture_register(&fixture)))return r;
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&bo);
	if(!r&&!(queue=display_present_queue_get(fixture.display.endpoint)))r=errno?:ENOMEM;
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(r)goto out;
	display_frame_done(&fixture.dev,display_frame_now_ns(),ETIMEDOUT);
	flush_work(&fixture.display.frame_clock->work);
	lost=display_present_submit(queue,clock.generation,bo,&full,NULL,0,1,&present);
	display_frame_tick(&fixture.dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	recovered=display_present_submit(queue,clock.generation,bo,&full,NULL,0,2,&present);
	if(!recovered){
		shown=display_present_fence(present,false);
		fixture.ticking=true;
		queue_delayed_work(system_wq,&fixture.tick,1);
		r=display_fence_wait(shown,3000);
	}
	if(lost!=ETIMEDOUT||recovered||r){
		log_error("FAIL: a present after the clock recovered its timing: lost=%d recovered=%d shown=%d",lost,recovered,r);
		r=EIO;
	}else log_debug("PASS: a present goes through once the clock recovered its timing");
out:
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	display_fence_put(shown);
	if(present)display_present_put(present);
	if(queue)display_present_queue_put(queue);
	if(bo)gfx_bo_put(bo);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

/* A timed-out commit keeps its buffer until a later frame really completes. */
static int present_commit_timeout_selftest(void){
	static native_present_fixture fixture;
	display_present_queue*queue=NULL;
	display_present*presents[2]={0};
	display_fence*shown[2]={0},*released[2]={0};
	gfx_bo*buffers[2]={0};
	display_frame_state clock;
	display_fence_state state;
	area full={{0,0},{2,2}};
	int r=0,step=0;
	memzero(&fixture,sizeof(fixture));
	if((r=native_present_fixture_register(&fixture)))return r;
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	if(!(queue=display_present_queue_get(fixture.display.endpoint)))r=errno?:ENOMEM;
	for(unsigned i=0;!r&&i<2;i++)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&buffers[i]);
	fixture.timeout_done_manual=true;
	__atomic_store_n(&fixture.timeout_next,true,__ATOMIC_RELEASE);
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)step=1,r=display_present_submit(queue,clock.generation,buffers[0],&full,NULL,0,1,&presents[0]);
	if(!r)shown[0]=display_present_fence(presents[0],false),released[0]=display_present_fence(presents[0],true);
	if(!r){
		/* A wait returns the fence error. */
		int wait=display_fence_wait(shown[0],3000);
		step=2;
		if(wait&&wait!=ETIMEDOUT)r=wait;
	}
	if(!r){
		(void)display_fence_get_state(shown[0],&state);
		if(state.error!=ETIMEDOUT||display_fence_wait(released[0],0)!=EAGAIN)r=EFAULT;
	}
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)step=3,r=display_present_submit(queue,clock.generation,buffers[1],&full,NULL,0,2,&presents[1]);
	if(!r)shown[1]=display_present_fence(presents[1],false),released[1]=display_present_fence(presents[1],true);
	if(!r)step=4,r=display_fence_wait(shown[1],3000);
	if(!r){
		(void)display_fence_get_state(shown[1],&state);
		if(state.error)r=EFAULT;
		/* The replaced buffer is released with the error of its commit. */
		(void)display_fence_wait(released[0],3000);
		(void)display_fence_get_state(released[0],&state);
		if(!state.complete||state.error!=ETIMEDOUT)r=EFAULT;
	}
	if(r)log_error("FAIL: a later completed frame does not replace a timed-out commit (step %d, r %d)",step,r);
	fixture.timeout_next=false,fixture.timeout_done_manual=false,fixture.late_frame_pending=false;
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	for(unsigned i=0;i<2;i++){
		display_fence_put(shown[i]),display_fence_put(released[i]);
		display_present_put(presents[i]);
		gfx_bo_put(buffers[i]);
	}
	if(queue)display_present_queue_put(queue);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

/* Timing loss may accompany a quarantine; recovery must still admit a successor. */
static int present_quarantine_timing_recovery_selftest(void){
	static native_present_fixture fixture;
	display_present_queue*queue=NULL;
	display_present*presents[2]={0};
	display_fence*shown[2]={0},*released[2]={0};
	gfx_bo*buffers[2]={0};
	display_frame_state clock;
	display_fence_state state;
	area full={{0,0},{2,2}};
	int r=0,step=0;
	memzero(&fixture,sizeof(fixture));
	if((r=native_present_fixture_register(&fixture)))return r;
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	if(!(queue=display_present_queue_get(fixture.display.endpoint)))r=errno?:ENOMEM;
	for(unsigned i=0;!r&&i<2;i++)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&buffers[i]);
	fixture.timeout_done_manual=true;
	__atomic_store_n(&fixture.timeout_next,true,__ATOMIC_RELEASE);
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)step=1,r=display_present_submit(queue,clock.generation,buffers[0],&full,NULL,0,1,&presents[0]);
	if(!r)shown[0]=display_present_fence(presents[0],false),released[0]=display_present_fence(presents[0],true);
	if(!r){
		int wait=display_fence_wait(shown[0],3000);
		step=2;
		if(wait&&wait!=ETIMEDOUT)r=wait;
	}
	if(!r)display_frame_done(&fixture.dev,display_frame_now_ns(),ETIMEDOUT);
	if(!r)flush_work(&fixture.display.frame_clock->work);
	fixture.timeout_next=false,fixture.timeout_done_manual=false;
	if(!r)display_frame_tick(&fixture.dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	if(!r)flush_work(&fixture.display.frame_clock->work);
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)step=3,r=display_present_submit(queue,clock.generation,buffers[1],&full,NULL,0,2,&presents[1]);
	if(!r)shown[1]=display_present_fence(presents[1],false),released[1]=display_present_fence(presents[1],true);
	/* The clock now follows a hardware pulse, so the grant needs one. */
	if(!r)native_present_pulse(&fixture,queue);
	if(!r)step=4,r=display_fence_wait(shown[1],3000);
	if(!r){
		(void)display_fence_get_state(shown[0],&state);
		if(state.error!=ETIMEDOUT)r=EFAULT;
		(void)display_fence_get_state(shown[1],&state);
		if(state.error)r=EFAULT;
		(void)display_fence_wait(released[0],3000);
		(void)display_fence_get_state(released[0],&state);
		if(!state.complete||state.error!=ETIMEDOUT)r=EFAULT;
	}
	if(r)log_error("FAIL: timing recovery does not admit a quarantined successor (step %d, r %d)",step,r);
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	for(unsigned i=0;i<2;i++){
		display_fence_put(shown[i]),display_fence_put(released[i]);
		display_present_put(presents[i]);
		gfx_bo_put(buffers[i]);
	}
	if(queue)display_present_queue_put(queue);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

/* Two timed-out sources advance one and two completions through distinct recovery states. */
static int present_quarantine_done_recovery_selftest(void){
	static native_present_fixture fixture;
	display_present_queue*queue=NULL;
	display_present*presents[4]={0};
	display_fence*shown[4]={0},*released[4]={0};
	gfx_bo*buffers[4]={0};
	display_frame_state clock;
	display_fence_state state;
	area full={{0,0},{2,2}};
	int r=0,step=0;
	memzero(&fixture,sizeof(fixture));
	if((r=native_present_fixture_register(&fixture)))return r;
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	if(!(queue=display_present_queue_get(fixture.display.endpoint)))r=errno?:ENOMEM;
	for(unsigned i=0;!r&&i<4;i++)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&buffers[i]);
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)step=1,r=display_present_submit(queue,clock.generation,buffers[0],&full,NULL,0,1,&presents[0]);
	if(!r)shown[0]=display_present_fence(presents[0],false),released[0]=display_present_fence(presents[0],true);
	if(!r)step=2,r=display_fence_wait(shown[0],3000);
	fixture.timeout_done_manual=true;
	__atomic_store_n(&fixture.timeout_next,true,__ATOMIC_RELEASE);
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)step=3,r=display_present_submit(queue,clock.generation,buffers[1],&full,NULL,0,2,&presents[1]);
	if(!r)shown[1]=display_present_fence(presents[1],false),released[1]=display_present_fence(presents[1],true);
	if(!r){
		/* The first commit left a hardware pulse source, so each grant needs a pulse. */
		native_present_pulse(&fixture,queue);
		int wait=display_fence_wait(shown[1],3000);
		step=4;
		if(wait&&wait!=ETIMEDOUT)r=wait;
	}
	__atomic_store_n(&fixture.timeout_next,true,__ATOMIC_RELEASE);
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)step=5,r=display_present_submit(queue,clock.generation,buffers[2],&full,NULL,0,3,&presents[2]);
	if(!r)shown[2]=display_present_fence(presents[2],false),released[2]=display_present_fence(presents[2],true);
	if(!r){
		native_present_pulse(&fixture,queue);
		int wait=display_fence_wait(shown[2],3000);
		step=6;
		if(wait&&wait!=ETIMEDOUT)r=wait;
	}
	fixture.timeout_next=false,fixture.timeout_done_manual=false;
	if(!r){
		uint64_t now=display_frame_now_ns();
		display_frame_tick(&fixture.dev,DISPLAY_FRAME_TE,now);
		display_frame_done(&fixture.dev,now,0);
		display_frame_done(&fixture.dev,now,0);
		flush_work(&fixture.display.frame_clock->work);
		display_present_queue_flush(queue);
		(void)display_fence_get_state(shown[0],&state);
		if(state.error)r=EFAULT;
		(void)display_fence_get_state(shown[1],&state);
		if(state.error!=ETIMEDOUT||display_fence_wait(released[0],0))r=EFAULT;
		(void)display_fence_get_state(shown[2],&state);
		if(state.error!=ETIMEDOUT)r=EFAULT;
		/* Seen one done at a time it is released clean, both at once with its timeout. */
		(void)display_fence_get_state(released[1],&state);
		if(!state.complete||(state.error&&state.error!=ETIMEDOUT))r=EFAULT;
		if(display_fence_wait(released[2],0)!=EAGAIN)r=EFAULT;
	}
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)step=7,r=display_present_submit(queue,clock.generation,buffers[3],&full,NULL,0,4,&presents[3]);
	if(!r)shown[3]=display_present_fence(presents[3],false),released[3]=display_present_fence(presents[3],true);
	if(!r)native_present_pulse(&fixture,queue);
	if(!r)step=8,r=display_fence_wait(shown[3],3000);
	if(!r){
		(void)display_fence_get_state(shown[3],&state);
		if(state.error||display_fence_wait(released[2],3000))r=EFAULT;
	}
	display_present_quiesced(&fixture.dev);
	display_present_queue_flush(queue);
	if(!r&&display_fence_wait(released[3],0))r=EFAULT;
	if(r)log_error("FAIL: timed-out completion recovery (step %d, r %d)",step,r);
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	for(unsigned i=0;i<4;i++){
		display_fence_put(shown[i]),display_fence_put(released[i]);
		display_present_put(presents[i]);
		gfx_bo_put(buffers[i]);
	}
	if(queue)display_present_queue_put(queue);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

/* A late done must release the old scanout and let a later present proceed. */
static int present_late_completion_selftest(void){
	static native_present_fixture fixture;
	display_present_queue*queue=NULL;
	display_present*presents[3]={0};
	display_fence*shown[3]={0},*released[2]={0};
	gfx_bo*buffers[3]={0};
	display_frame_state clock;
	display_fence_state fence_state;
	area full={{0,0},{2,2}};
	int r=0,step=0;
	memzero(&fixture,sizeof(fixture));
	if((r=native_present_fixture_register(&fixture)))return r;
	if(!(queue=display_present_queue_get(fixture.display.endpoint)))r=errno?:ENOMEM;
	for(unsigned i=0;!r&&i<3;i++)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&buffers[i]);
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)step=1,r=display_present_submit(queue,clock.generation,buffers[0],&full,NULL,0,1,&presents[0]);
	if(!r)shown[0]=display_present_fence(presents[0],false),released[0]=display_present_fence(presents[0],true);
	if(!r)step=2,r=display_fence_wait(shown[0],3000);
	__atomic_store_n(&fixture.timeout_next,true,__ATOMIC_RELEASE);
	if(!r)step=3,r=display_frame_get(&fixture.dev,&clock);
	if(!r)r=display_present_submit(queue,clock.generation,buffers[1],&full,NULL,0,2,&presents[1]);
	if(!r)shown[1]=display_present_fence(presents[1],false),released[1]=display_present_fence(presents[1],true);
	if(!r){
		int wait=display_fence_wait(shown[1],3000);
		step=4;
		if(wait&&wait!=ETIMEDOUT)r=wait;
	}
	if(!r){
		(void)display_fence_get_state(shown[1],&fence_state);
		if(fence_state.error!=ETIMEDOUT||display_fence_wait(released[0],0)!=EAGAIN)r=EFAULT;
	}
	if(!r)step=5,r=display_fence_wait(released[0],3000);
	if(!r){
		(void)display_fence_get_state(released[0],&fence_state);
		if(fence_state.error)r=fence_state.error;
	}
	if(!r)step=6,r=display_frame_get(&fixture.dev,&clock);
	if(!r)r=display_present_submit(queue,clock.generation,buffers[2],&full,NULL,0,3,&presents[2]);
	if(!r)shown[2]=display_present_fence(presents[2],false);
	if(!r)step=7,r=display_fence_wait(shown[2],3000);
	if(!r){
		(void)display_fence_get_state(released[1],&fence_state);
		if(!fence_state.complete)r=EFAULT;
	}
	if(r)log_error("FAIL: late frame completion does not resume presents (step %d, r %d)",step,r);
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	for(unsigned i=0;i<3;i++){
		display_fence_put(shown[i]);
		if(i<2)display_fence_put(released[i]);
		display_present_put(presents[i]);
		gfx_bo_put(buffers[i]);
	}
	if(queue)display_present_queue_put(queue);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

/* A done counted while the driver is returning a timeout must still retire the old scanout. */
static int present_inline_completion_selftest(void){
	static native_present_fixture fixture;
	display_present_queue*queue=NULL;
	display_present*presents[3]={0};
	display_fence*shown[3]={0},*released[3]={0};
	gfx_bo*buffers[3]={0};
	display_frame_state clock;
	display_fence_state fence_state;
	area full={{0,0},{2,2}};
	int r=0,step=0;
	memzero(&fixture,sizeof(fixture));
	if((r=native_present_fixture_register(&fixture)))return r;
	completion_init(&fixture.timeout_entered,"present-timeout-entered");
	completion_init(&fixture.timeout_release,"present-timeout-release");
	cancel_delayed_work_sync(&fixture.late_frame);
	if(!(queue=display_present_queue_get(fixture.display.endpoint)))r=errno?:ENOMEM;
	for(unsigned i=0;!r&&i<3;i++)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&buffers[i]);
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)step=1,r=display_present_submit(queue,clock.generation,buffers[0],&full,NULL,0,1,&presents[0]);
	if(!r)shown[0]=display_present_fence(presents[0],false),released[0]=display_present_fence(presents[0],true);
	if(!r)step=2,r=display_fence_wait(shown[0],3000);
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	fixture.timeout_wait=true,fixture.timeout_done_manual=true;
	__atomic_store_n(&fixture.timeout_next,true,__ATOMIC_RELEASE);
	if(!r)step=3,r=display_frame_get(&fixture.dev,&clock);
	if(!r)r=display_present_submit(queue,clock.generation,buffers[1],&full,NULL,0,2,&presents[1]);
	if(!r)shown[1]=display_present_fence(presents[1],false),released[1]=display_present_fence(presents[1],true);
	if(!r)native_present_grant(&fixture,queue);
	if(!r)step=4,r=selftest_wait_completion(&fixture.timeout_entered);
	if(!r){
		display_frame_tick(&fixture.dev,DISPLAY_FRAME_TE,display_frame_now_ns());
		display_frame_done(&fixture.dev,display_frame_now_ns(),0);
		display_frame_done(&fixture.dev,display_frame_now_ns(),EIO);
		flush_work(&fixture.display.frame_clock->work);
		complete(&fixture.timeout_release);
		display_present_queue_flush(queue);
	}
	if(!r){
		int wait=display_fence_wait(shown[1],3000);
		step=5;
		if(wait&&wait!=ETIMEDOUT)r=wait;
	}
	if(!r){
		(void)display_fence_get_state(shown[1],&fence_state);
		if(fence_state.error!=ETIMEDOUT||display_fence_wait(released[0],0))r=EFAULT;
	}
	if(!r){
		display_frame_tick(&fixture.dev,DISPLAY_FRAME_TE,display_frame_now_ns());
		flush_work(&fixture.display.frame_clock->work);
	}
	if(!r)step=6,r=display_frame_get(&fixture.dev,&clock);
	if(!r)r=display_present_submit(queue,clock.generation,buffers[2],&full,NULL,0,3,&presents[2]);
	if(!r)shown[2]=display_present_fence(presents[2],false),released[2]=display_present_fence(presents[2],true);
	if(!r)native_present_pulse(&fixture,queue);
	if(!r){
		step=7,r=display_fence_wait(shown[2],3000);
	}
	if(!r){
		(void)display_fence_get_state(released[1],&fence_state);
		if(!fence_state.complete||fence_state.error)r=EFAULT;
	}
	if(r)log_error("FAIL: an in-flight done is lost across timeout (step %d, r %d)",step,r);
	fixture.timeout_wait=false,fixture.timeout_done_manual=false,fixture.timeout_next=false;
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	for(unsigned i=0;i<3;i++){
		display_fence_put(shown[i]),display_fence_put(released[i]);
		display_present_put(presents[i]);
		gfx_bo_put(buffers[i]);
	}
	if(queue)display_present_queue_put(queue);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

/* Two timed-out submissions must keep both possible scanout buffers until quiescence. */
static int present_quarantine_admission_selftest(void){
	static native_present_fixture fixture;
	display_present_queue*queue=NULL;
	display_present*presents[3]={0};
	display_fence*shown[3]={0},*released[3]={0};
	gfx_bo*buffers[3]={0};
	display_frame_state clock;
	display_fence_state fence_state;
	area full={{0,0},{2,2}};
	int r=0,step=0,submit=EINVAL,alias_submit=EINVAL;
	memzero(&fixture,sizeof(fixture));
	if((r=native_present_fixture_register(&fixture)))return r;
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	if(!(queue=display_present_queue_get(fixture.display.endpoint)))r=errno?:ENOMEM;
	for(unsigned i=0;!r&&i<3;i++)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&buffers[i]);
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	fixture.timeout_done_manual=true;
	__atomic_store_n(&fixture.timeout_next,true,__ATOMIC_RELEASE);
	if(!r)step=1,r=display_present_submit(queue,clock.generation,buffers[0],&full,NULL,0,1,&presents[0]);
	if(!r)shown[0]=display_present_fence(presents[0],false),released[0]=display_present_fence(presents[0],true);
	if(!r){
		native_present_pulse(&fixture,queue);
		int wait=display_fence_wait(shown[0],3000);
		step=2;
		if(wait&&wait!=ETIMEDOUT)r=wait;
	}
	if(!r){
		(void)display_fence_get_state(shown[0],&fence_state);
		if(fence_state.error!=ETIMEDOUT||display_fence_wait(released[0],0)!=EAGAIN)r=EFAULT;
	}
	if(!r){
		alias_submit=display_present_submit(queue,clock.generation,buffers[0],&full,NULL,0,99,&presents[2]);
		if(alias_submit!=EBUSY)r=EFAULT;
	}
	__atomic_store_n(&fixture.timeout_next,true,__ATOMIC_RELEASE);
	if(!r){
		step=3;
		submit=display_present_submit(queue,clock.generation,buffers[1],&full,NULL,0,2,&presents[1]);
		if(!submit)shown[1]=display_present_fence(presents[1],false),released[1]=display_present_fence(presents[1],true);
		if(submit)r=EFAULT;
	}
	if(!r){
		/* The clock follows a hardware pulse by now: the grant needs one. */
		native_present_pulse(&fixture,queue);
		int wait=display_fence_wait(shown[1],3000);
		if(wait&&wait!=ETIMEDOUT)r=wait;
	}
	if(!r){
		(void)display_fence_get_state(shown[1],&fence_state);
		if(fence_state.error!=ETIMEDOUT||display_fence_wait(released[0],0)!=EAGAIN||
			display_fence_wait(released[1],0)!=EAGAIN)r=EFAULT;
	}
	if(!r){
		step=4;
		submit=display_present_submit(queue,clock.generation,buffers[2],&full,NULL,0,3,&presents[2]);
		if(submit!=EAGAIN)r=EFAULT;
	}
	fixture.timeout_next=false,fixture.timeout_done_manual=false,fixture.late_frame_pending=false;
	if(fixture.display.frame_clock){
		uint64_t now=display_frame_now_ns();
		display_frame_tick(&fixture.dev,DISPLAY_FRAME_TE,now);
		display_frame_done(&fixture.dev,now,0);
		flush_work(&fixture.display.frame_clock->work);
	}
	display_present_queue_flush(queue);
	if(!r){
		(void)display_fence_get_state(released[0],&fence_state);
		if(fence_state.complete||display_fence_wait(released[1],0)!=EAGAIN)r=EFAULT;
	}
	if(!r){
		step=5;
		submit=display_present_submit(queue,clock.generation,buffers[2],&full,NULL,0,3,&presents[2]);
		if(submit)r=EFAULT;
		else shown[2]=display_present_fence(presents[2],false),released[2]=display_present_fence(presents[2],true);
	}
	if(!r){
		native_present_pulse(&fixture,queue);
		if(display_fence_wait(shown[2],3000))r=EFAULT;
		(void)display_fence_get_state(shown[2],&fence_state);
		if(fence_state.error||display_fence_wait(released[0],0))r=EFAULT;
		/* The replaced buffer is released with the error of its commit. */
		(void)display_fence_get_state(released[1],&fence_state);
		if(!fence_state.complete||fence_state.error!=ETIMEDOUT)r=EFAULT;
	}
	display_present_quiesced(&fixture.dev);
	display_present_queue_flush(queue);
	if(!r){
		(void)display_fence_get_state(released[0],&fence_state);
		if(!fence_state.complete||fence_state.error)r=EFAULT;
		(void)display_fence_get_state(released[1],&fence_state);
		if(!fence_state.complete||fence_state.error!=ETIMEDOUT)r=EFAULT;
		if(display_fence_wait(released[2],0))r=EFAULT;
	}
	if(r)log_error("FAIL: a quarantined scanout stays protected (step %d, r %d)",step,r);
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	for(unsigned i=0;i<3;i++){
		display_fence_put(shown[i]),display_fence_put(released[i]);
		display_present_put(presents[i]);
		gfx_bo_put(buffers[i]);
	}
	if(queue)display_present_queue_put(queue);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

#define FRAME_STALL_MS 150U

typedef struct frame_stall_state{
	completion granted;
	bool lost;
}frame_stall_state;

static void frame_stall_notify(display_frame_listener*listener,display_frame_event event,
	const display_frame_state*state,uint64_t cookie){
	frame_stall_state*stall=listener->private;
	(void)state;
	(void)cookie;
	if(event==DISPLAY_FRAME_TIMING_LOST)__atomic_store_n(&stall->lost,true,__ATOMIC_RELEASE);
	else if(event==DISPLAY_FRAME_GRANT)complete(&stall->granted);
}

/* A pulse that comes late after a stall of some frames is late, not lost: the request keeps waiting and is granted. */
static int frame_stall_selftest(void){
	static native_present_fixture fixture;
	static frame_stall_state stall;
	display_frame_listener listener={.notify=frame_stall_notify,.private=&stall};
	display_frame_state clock;
	bool listening=false;
	int r;
	memzero(&fixture,sizeof(fixture));
	memzero(&stall,sizeof(stall));
	if((r=native_present_fixture_register(&fixture)))return r;
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	completion_init(&stall.granted,"frame-stall-granted");
	if(!(r=display_frame_listen(&fixture.dev,&listener)))listening=true;
	if(!r)display_frame_tick(&fixture.dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)r=display_frame_request(&listener,clock.generation,1,0);
	if(r)goto out;
	task_msleep(FRAME_STALL_MS);
	if(!(r=display_frame_get(&fixture.dev,&clock))&&(clock.error||__atomic_load_n(&stall.lost,__ATOMIC_ACQUIRE))){
		log_error("FAIL: a pulse %u ms late is reported as lost timing: error=%d",FRAME_STALL_MS,clock.error);
		r=EIO;
	}
	if(!r){
		display_frame_tick(&fixture.dev,DISPLAY_FRAME_TE,display_frame_now_ns());
		if((r=wait_for_completion_timeout(&stall.granted,3000))!=0)
			log_error("FAIL: the request is not granted by the pulse that ends the stall: %d",r);
	}
out:
	if(listening)display_frame_unlisten(&listener);
	cancel_delayed_work_sync(&fixture.late_frame);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

/* The producer of a present finishes after its output is gone, and the memory of the device has a new user. */
static int present_late_producer_selftest(void){
	static native_present_fixture fixture;
	static display_device reused;
	display_present_queue*queue=NULL;
	display_present*present=NULL;
	display_fence*acquire=NULL,*released=NULL;
	display_fence_state state={0};
	display_frame_state clock;
	gfx_bo*bo=NULL;
	area full={{0,0},{2,2}};
	int r;
	memzero(&fixture,sizeof(fixture));
	memzero(&reused,sizeof(reused));
	if((r=native_present_fixture_register(&fixture)))return r;
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	if(!(queue=display_present_queue_get(fixture.display.endpoint)))r=errno?:ENOMEM;
	if(!r&&!(acquire=display_fence_create()))r=ENOMEM;
	if(!r)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&bo);
	if(!r)r=display_frame_get(&fixture.dev,&clock);
	if(!r)r=display_present_submit(queue,clock.generation,bo,&full,acquire,0,1,&present);
	if(!r&&!(released=display_present_fence(present,true)))r=EFAULT;
	if(!r)r=display_device_unregister(&fixture.display);
	if(!r){
		reused.compose_wait=wait_queue_initiator("reused-compose");
		reused.registered=true,reused.dev=&fixture.dev;
		fixture.dev.data=&reused;
		if(display_fence_wait(released,0)!=EAGAIN)r=EFAULT;
		(void)display_fence_signal(acquire,&state);
		if(!r)r=display_fence_wait(released,3000);
		/* The event comes after the fence, in the same work. */
		flush_workqueue(system_wq);
		if(!r&&__atomic_load_n(&reused.compose_events,__ATOMIC_ACQUIRE))r=EIO;
		fixture.dev.data=&fixture.display;
	}
	if(r)log_error("FAIL: a late producer leaves the device of a removed output alone (%d)",r);
	else log_debug("PASS: a late producer leaves the device of a removed output alone");
	if(acquire)(void)display_fence_signal(acquire,&state);
	flush_workqueue(system_wq);
	display_fence_put(released),display_fence_put(acquire);
	display_present_put(present);
	if(queue)display_present_queue_put(queue);
	gfx_bo_put(bo);
	cancel_delayed_work_sync(&fixture.late_frame);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

static int display_present_runtime_selftest(void){
	static native_present_fixture fixture;
	display_record*records;
	size_t written=0,total=0,checked=0;
	int first_error=0;
	memzero(&fixture,sizeof(fixture));
	int r=fenced_present_lock_selftest();
	if(r&&!first_error)first_error=r;
	r=present_writer_reservation_selftest();
	if(r&&!first_error)first_error=r;
	r=present_timing_recovery_selftest();
	if(r&&!first_error)first_error=r;
	r=present_commit_timeout_selftest();
	if(r&&!first_error)first_error=r;
	r=present_quarantine_timing_recovery_selftest();
	if(r&&!first_error)first_error=r;
	r=present_quarantine_done_recovery_selftest();
	if(r&&!first_error)first_error=r;
	r=present_late_completion_selftest();
	if(r&&!first_error)first_error=r;
	r=present_inline_completion_selftest();
	if(r&&!first_error)first_error=r;
	r=present_quarantine_admission_selftest();
	if(r&&!first_error)first_error=r;
	r=frame_stall_selftest();
	if(r&&!first_error)first_error=r;
	r=present_late_producer_selftest();
	if(r&&!first_error)first_error=r;
	if(first_error)return first_error;
	r=native_present_fixture_register(&fixture);
	if(r)return r;
	r=display_inventory_snapshot(NULL,0,&written,&total);
	if(r&&r!=ENOSPC)goto out_fixture;
	if(!total){
		r=ENODEV;
		goto out_fixture;
	}
	if(!(records=calloc(total,sizeof(*records)))){
		r=ENOMEM;
		goto out_fixture;
	}
	r=display_inventory_snapshot(records,total,&written,&total);
	for(size_t i=0;!r&&i<written;i++){
		display_endpoint*endpoint=display_endpoint_get_by_id(records[i].id);
		if(!endpoint){r=ENODEV;break;}
		r=present_runtime_output(endpoint);
		display_endpoint_put(endpoint);
		if(r==ENOTSUP)r=0;
		else if(!r)checked++;
	}
	log_info("native fenced presentation self test: %zu passed, %u failed",checked,r?1U:0U);
	free(records);
	r=r?:checked?0:ENOTSUP;
out_fixture:
	fixture.ticking=false;
	cancel_delayed_work_sync(&fixture.tick);
	cancel_delayed_work_sync(&fixture.late_frame);
	if(fixture.display.registered)(void)display_device_unregister(&fixture.display);
	return r;
}

REGISTER_DRIVER_SELFTEST(display_present_runtime,"display-present",
	"Native fenced presentation",display_present_runtime_selftest,
	SELFTEST_ALLOW_ENODEV|SELFTEST_ALLOW_ENOTSUP);
