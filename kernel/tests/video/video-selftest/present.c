/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/tests/ipcbus-wait.h>
#include<kernel/tests/selftest.h>
#include"video-selftest-private.h"
#include<stdio.h>
#include"../../../drivers/interaction/display/core/display/frame-private.h"
#include<kernel/interaction/display/display-present.h>
#include<kernel/video/window-present.h>
#include"../../../video/window/device-private.h"
#include"../../../ipc/ipcbus/ipcbus-private.h"

typedef struct present_fixture{
	display_test_state display;
	device dev;
	completion entered,finish;
	unsigned commits;
	unsigned attempts,busy_count,checks,stops;
	int error,check_error,stop_error;
	bool delay;
	uint32_t pixels[4];
}present_fixture;

static int present_test_commit(device*dev,gfx_bo*bo,const area*dirty,display_frame_state*state,bool*retained){
	present_fixture*f=container_of((display_test_state*)dev->data,present_fixture,display);
	(void)dirty;
	f->attempts++;
	if(f->busy_count){f->busy_count--;return EAGAIN;}
	*retained=true;
	f->commits++;
	complete(&f->entered);
	if(f->delay)(void)wait_for_completion(&f->finish);
	if(f->error)return f->error;
	if(*(uint32_t*)bo->cpu!=f->commits)return EILSEQ;
	display_frame_done(dev,display_frame_now_ns(),0);
	(void)display_frame_get(dev,state);
	return 0;
}

static int present_test_check(device*dev,const gfx_bo*bo){
	present_fixture*f=container_of((display_test_state*)dev->data,present_fixture,display);
	(void)bo;
	f->checks++;
	return f->check_error;
}

static int present_test_stop(device*dev){
	present_fixture*f=container_of((display_test_state*)dev->data,present_fixture,display);
	f->stops++;
	return f->stop_error;
}

static const display_ops present_test_ops={.present_check=present_test_check,.present=present_test_commit};
static const display_driver present_test_driver={.driver={.type=DRIVER_DISPLAY},.ops=&present_test_ops};
static const display_ops present_stop_ops={
	.present_check=present_test_check,.present=present_test_commit,.present_stop=present_test_stop,
};
static const display_driver present_stop_driver={.driver={.type=DRIVER_DISPLAY},.ops=&present_stop_ops};

static void present_pulse(present_fixture*f,display_present_queue*q){
	display_present_queue_flush(q);
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	display_present_queue_flush(q);
}

static bool present_complete(display_present*p,bool release,int error){
	if(!p)return false;
	display_fence*fence=display_present_fence(p,release);
	display_fence_state state;
	display_fence_get_state(fence,&state);
	display_fence_put(fence);
	return state.complete&&state.error==error;
}

void test_display_present(void){
	present_fixture*f=zalloc(sizeof(*f));
	gfx_bo*a=NULL,*b=NULL,*c=NULL;
	display_present_queue*q=NULL;
	display_present*p=NULL,*second=NULL,*rejected=NULL;
	display_fence*producer=NULL;
	display_frame_state clock;
	area full={{0,0},{2,2}};
	int r;
	check(f!=NULL,"fenced present fixture allocation");
	if(!f)return;
	f->dev=(device){.driver=&present_test_driver.driver,.data=&f->display};
	f->display.modes[0]=(display_mode){.id=0,.width=2,.height=2,.stride=8,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000};
	completion_init(&f->entered,"present-entered");
	completion_init(&f->finish,"present-finish");
	r=display_device_init_private(&f->display.display,&f->dev,f->pixels,sizeof(f->pixels),
		f->display.modes,1,0);
	check(!r,"fenced output initializes without changing legacy flushes");
	if(r){free(f);return;}
	q=display_present_queue_get(f->display.display.endpoint);
	producer=display_fence_create();
	r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&a);
	if(!r)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&b);
	if(!r)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&c);
	check(q&&producer&&!r,"two buffers and their producer fence allocate");
	if(!q||!producer||r)goto out;
	*(uint32_t*)a->cpu=1,*(uint32_t*)b->cpu=2;
	(void)display_frame_get(&f->dev,&clock);
	r=display_present_submit(q,clock.generation,a,&full,producer,0,11,&p);
	if(!r)r=display_present_submit(q,clock.generation,b,&full,NULL,0,12,&second);
	check(!r,"two-buffer FIFO accepts two immutable frames");
	check(display_present_submit(q,clock.generation,c,&full,NULL,0,13,&rejected)==EAGAIN&&!rejected,
		"exhausted credits reject without consuming a request");
	present_pulse(f,q);
	check(!f->commits&&!present_complete(p,false,0),"a delayed producer blocks FIFO and TE cannot present it");
	display_fence_state ready={0};
	f->delay=true;
	(void)display_fence_signal(producer,&ready);
	flush_workqueue(system_wq);
	display_present_queue_flush(q);
	check(!f->commits,"producer readiness still waits for the next timing opportunity");
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	check(!selftest_wait_completion(&f->entered)&&!present_complete(p,false,0)&&
		!present_complete(p,true,0),"backend acceptance cannot signal presentation or release before transfer done");
	f->delay=false;
	complete(&f->finish);
	display_present_queue_flush(q);
	check(f->commits==1&&present_complete(p,false,0)&&!present_complete(p,true,0),
		"the first presented source stays pinned until a distinct successor boundary");
	present_pulse(f,q);
	check(f->commits==2&&present_complete(p,false,0)&&present_complete(second,false,0),
		"producer readiness drains accepted FIFO in order");
	check(present_complete(p,true,0)&&!present_complete(second,true,0),
		"successor retirement releases the old source while the active source stays pinned");
	*(uint32_t*)a->cpu=0xdeadbeef;
	check(*(uint32_t*)b->cpu==2,"released-buffer poison does not overwrite active storage");
	display_present_quiesced(&f->dev);
	display_present_queue_flush(q);
	check(present_complete(second,true,0),"confirmed stop releases the active source");
	display_present_put(p),p=NULL;
	display_present_put(second),second=NULL;
	display_fence_put(producer);
	producer=display_fence_create();
	r=display_present_submit(q,clock.generation,a,&full,producer,0,14,&p);
	check(!r&&!display_present_cancel(p)&&present_complete(p,false,ECANCELED)&&
		!present_complete(p,true,0),"canceled unsubmitted work retains an unfinished producer");
	check(display_present_submit(q,clock.generation,a,&full,NULL,0,140,&rejected)==EBUSY,
		"cancellation cannot bypass an unfinished producer's immutable storage ownership");
	r=display_present_submit(q,clock.generation,b,&full,producer,0,141,&second);
	check(!r&&!display_present_cancel(second)&&
		display_present_submit(q,clock.generation,c,&full,NULL,0,142,&rejected)==EAGAIN,
		"canceled unfinished producers retain bounded admission credits");
	(void)display_fence_signal(producer,&ready);
	flush_workqueue(system_wq);
	check(present_complete(p,true,0),"canceled source releases only after producer retirement");
	display_present_put(second),second=NULL;
	display_present_put(p),p=NULL;
	display_fence_put(producer);
	producer=display_fence_create();
	r=display_present_submit(q,clock.generation,a,&full,producer,0,15,&p);
	ready.error=EIO;
	(void)display_fence_signal(producer,&ready);
	flush_workqueue(system_wq);
	display_present_queue_flush(q);
	check(!r&&present_complete(p,false,EIO)&&present_complete(p,true,EIO)&&f->commits==2,
		"producer failure never submits incomplete pixels");
	display_present_put(p),p=NULL;
	display_fence_put(producer);
	producer=display_fence_create();
	r=display_present_submit(q,clock.generation,a,&full,producer,0,150,&p);
	{
		unsigned commits=f->commits;
		int turned=display_set_rotation_override(&f->dev,true,90);
		ready.error=0;
		(void)display_fence_signal(producer,&ready);
		flush_workqueue(system_wq);
		present_pulse(f,q);
		check(!r&&!turned&&present_complete(p,false,ENOTSUP)&&f->commits==commits,
			"a present queued before its output turned is refused at commit");
		check(display_set_rotation_override(&f->dev,false,0)==0,"the present output turns back");
	}
	display_present_put(p),p=NULL;
	*(uint32_t*)c->cpu=3,f->error=ETIMEDOUT;
	r=display_present_submit(q,clock.generation,c,&full,NULL,0,16,&p);
	display_present_queue_flush(q);
	present_pulse(f,q);
	check(!r&&present_complete(p,false,ETIMEDOUT)&&!present_complete(p,true,0),
		"hardware timeout fails presentation but never promises safe release");
	display_present_quiesced(&f->dev);
	display_present_queue_flush(q);
	check(present_complete(p,true,ETIMEDOUT),"quiescence retires quarantined storage with its error");
	display_present_put(p),p=NULL;
	display_frame_mode_changed(&f->display.display);
	flush_work(&f->display.display.frame_clock->work);
	display_present_queue_flush(q);
	check(display_present_submit(q,clock.generation,c,&full,NULL,0,17,&rejected)==ESTALE,
		"configuration generation rejects old presentation tokens");
	(void)display_frame_get(&f->dev,&clock);
	display_fence_put(producer);
	producer=display_fence_create();
	area invalid={{UINT64_MAX,0},{2,2}};
	check(display_present_submit(q,clock.generation,a,&invalid,NULL,0,170,&rejected)==EINVAL,
		"wrapped damage origin cannot enter the presentation FIFO");
	f->error=0;
	r=display_present_submit(q,clock.generation,a,&full,producer,0,171,&p);
	*(uint32_t*)b->cpu=4;
	if(!r)r=display_present_submit(q,clock.generation,b,&full,NULL,0,172,&second);
	display_present_queue_flush(q);
	check(!r&&!display_present_cancel(p),"cancel the FIFO head with an unfinished producer");
	present_pulse(f,q);
	check(f->commits==4&&present_complete(second,false,0)&&!present_complete(p,true,0),
		"cancel wakes the ready successor without releasing the unfinished producer");
	display_present_quiesced(&f->dev);
	display_present_queue_flush(q);
	ready.error=0;
	(void)display_fence_signal(producer,&ready);
	flush_workqueue(system_wq);
	display_present_put(p),p=NULL;
	display_present_put(second),second=NULL;
	display_fence_put(producer);
	producer=display_fence_create();
	r=display_present_submit(q,clock.generation,c,&full,producer,0,18,&p);
	check(!r,"hotplug fixture accepts an unfinished producer");
out:
	display_present_put(second);
	display_present_quiesced(&f->dev);
	if(q)display_present_queue_flush(q);
	check(!display_device_unregister(&f->display.display),"presentation teardown preserves endpoint lifetime");
	if(q){
		check(display_present_submit(q,clock.generation,a,&full,NULL,0,19,&rejected)==ENODEV,
			"hot-unplug rejects new presentation on an old queue");
		if(p){
			check(present_complete(p,false,ENODEV)&&!present_complete(p,true,0),
				"hotplug cancels unsubmitted work without releasing its producer early");
			display_fence_state final={0};
			(void)display_fence_signal(producer,&final);
			flush_workqueue(system_wq);
			check(present_complete(p,true,0),"late producer retirement remains safe after output destruction");
		}
		display_present_queue_put(q);
	}
	display_present_put(p);
	display_fence_put(producer);
	gfx_bo_put(a),gfx_bo_put(b),gfx_bo_put(c);
	free(f);
}

static int present_edge_init(present_fixture*f){
	f->dev=(device){.driver=&present_stop_driver.driver,.data=&f->display};
	f->display.modes[0]=(display_mode){.id=0,.width=2,.height=2,.stride=8,
		.format=FORMAT_BGRA8888,.refresh_millihz=1};
	completion_init(&f->entered,"present-edge-entered");
	completion_init(&f->finish,"present-edge-finish");
	return display_device_init_private(&f->display.display,&f->dev,f->pixels,sizeof(f->pixels),
		f->display.modes,1,0);
}

static bool present_rejected(display_present_queue*q,uint64_t generation,gfx_bo*bo,
	display_fence*producer,int error){
	display_present*p=NULL;
	area full={{0,0},{2,2}};
	unsigned refs=bo->refs;
	int r=display_present_submit(q,generation,bo,&full,producer,0,1,&p);
	bool rejected=r==error&&!p&&bo->refs==refs;
	if(p){(void)display_present_cancel(p);display_present_put(p);}
	return rejected;
}

static void present_admission_test(void){
	present_fixture*f=zalloc(sizeof(*f));
	display_present_queue*q=NULL;
	display_present*p=NULL;
	display_fence*producer=NULL;
	gfx_bo*a=NULL;
	display_frame_state clock;
	int r=f?present_edge_init(f):ENOMEM;
	check(!r,"present admission fixture initializes");
	if(r){free(f);return;}
	q=display_present_queue_get(f->display.display.endpoint);
	producer=display_fence_create();
	r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&a);
	check(!r&&q&&producer,"present admission storage allocates");
	if(r||!q||!producer)goto out;
	check(display_fence_wait(producer,-2)==EINVAL&&display_fence_wait(producer,0)==EAGAIN,
		"core fence wait accepts polling and rejects invalid negative bounds");
	(void)display_frame_get(&f->dev,&clock);
	a->format=FORMAT_A8;
	check(present_rejected(q,clock.generation,a,producer,ENOTSUP),
		"unsupported display format is rejected before taking producer ownership");
	a->format=FORMAT_BGRA8888,a->stride=4;
	check(present_rejected(q,clock.generation,a,producer,EINVAL),
		"short display stride is rejected before admission");
	a->stride=8;
	size_t size=a->size;
	a->size=15;
	check(present_rejected(q,clock.generation,a,producer,EINVAL),
		"undersized display backing is rejected before admission");
	a->size=size,a->stride=SIZE_MAX;
	check(present_rejected(q,clock.generation,a,producer,EOVERFLOW),
		"overflowing display backing size is rejected before admission");
	a->stride=8,a->width=1;
	check(present_rejected(q,clock.generation,a,producer,EINVAL),
		"source dimensions must match the active output before admission");
	a->width=2;
	void*cpu=a->cpu;
	a->cpu=NULL;
	check(present_rejected(q,clock.generation,a,producer,EINVAL),
		"missing CPU backing is rejected before admission");
	a->cpu=cpu;
	f->check_error=ENOTSUP;
	check(present_rejected(q,clock.generation,a,producer,ENOTSUP)&&f->checks==1,
		"backend limits reject a valid backing before taking queue credit");
	area empty={{0,0},{0,2}};
	check(display_present_submit(q,clock.generation,a,&empty,NULL,0,9,&p)==EINVAL&&!p,
		"zero-area damage is rejected before presentation ID allocation");
	f->check_error=0;
	area full={{0,0},{2,2}};
	r=display_present_submit(q,clock.generation,a,&full,producer,0,1,&p);
	check(!r&&display_present_id(p)==1&&!f->commits,
		"rejected validation consumes neither presentation IDs nor source reads");
out:
	if(p)(void)display_present_cancel(p);
	display_fence_state ready={0};
	if(producer)(void)display_fence_signal(producer,&ready);
	if(producer)check(!display_fence_wait(producer,-1),"core indefinite wait observes an already signaled fence");
	flush_workqueue(system_wq);
	check(!display_device_unregister(&f->display.display),"admission fixture drains");
	display_present_put(p);
	display_present_queue_put(q);
	display_fence_put(producer);
	gfx_bo_put(a);
	free(f);
}

static void present_sequence_test(bool retry){
	present_fixture*f=zalloc(sizeof(*f));
	display_present_queue*q=NULL;
	display_present*p=NULL,*second=NULL,*rejected=NULL;
	gfx_bo*a=NULL,*b=NULL;
	display_frame_state clock;
	area full={{0,0},{2,2}};
	int r=f?present_edge_init(f):ENOMEM;
	check(!r,"sequence boundary fixture initializes");
	if(r){free(f);return;}
	struct display_frame_clock*fc=f->display.display.frame_clock;
	uintn_t flags=spinlock_lock_irqsave(&fc->lock);
	fc->state.sequence=UINT64_MAX-(retry?1U:2U);
	spinlock_unlock_irqrestore(&fc->lock,flags);
	q=display_present_queue_get(f->display.display.endpoint);
	r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&a);
	if(!r)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&b);
	check(!r&&q,"sequence boundary storage allocates");
	if(r||!q)goto out;
	*(uint32_t*)a->cpu=1,*(uint32_t*)b->cpu=2;
	f->busy_count=retry?1U:0U;
	(void)display_frame_get(&f->dev,&clock);
	r=display_present_submit(q,clock.generation,a,&full,NULL,UINT64_MAX,1,&p);
	if(!r&&!retry)r=display_present_submit(q,clock.generation,b,&full,NULL,UINT64_MAX,2,&second);
	check(!r,"maximum target sequence is admitted before clock exhaustion");
	if(r)goto out;
	if(!retry){
		present_pulse(f,q);
		check(!f->attempts&&!present_complete(p,false,0),
			"maximum target cannot present at the preceding sequence");
	}
	present_pulse(f,q);
	if(retry)check(f->attempts==1&&!f->commits&&present_complete(p,false,EOVERFLOW)&&
		present_complete(p,true,0),"busy retry at maximum sequence fails instead of wrapping eligibility");
	else check(f->commits==1&&present_complete(p,false,0)&&!present_complete(p,true,0)&&
		present_complete(second,false,EOVERFLOW)&&present_complete(second,true,0),
		"maximum sequence presents once and fails its successor without wrapping");
	check(display_present_submit(q,clock.generation,b,&full,NULL,UINT64_MAX,3,&rejected)==EOVERFLOW,
		"an exhausted sequence cannot admit another target");
out:
	check(!display_device_unregister(&f->display.display),"sequence boundary teardown stops retained reads");
	display_present_put(rejected);
	display_present_put(p),display_present_put(second);
	display_present_queue_put(q);
	gfx_bo_put(a),gfx_bo_put(b);
	free(f);
}

/* Two frames wait for their producer: once the first is on, the second needs a beat only if a client drew it. */
static void present_successor_test(bool scene){
	present_fixture*f=zalloc(sizeof(*f));
	display_present_queue*q=NULL;
	display_present*p=NULL,*second=NULL;
	display_fence*producer=display_fence_create();
	gfx_bo*a=NULL,*b=NULL;
	display_frame_state clock;
	display_fence_state ready={0};
	area full={{0,0},{2,2}};
	int r=f&&producer?present_edge_init(f):ENOMEM;
	check(!r,"successor fixture initializes");
	if(r){display_fence_put(producer);free(f);return;}
	int(*submit)(display_present_queue*,uint64_t,gfx_bo*,const area*,display_fence*,uint64_t,uint64_t,
		display_present**)=scene?display_present_submit_scene:display_present_submit;
	q=display_present_queue_get(f->display.display.endpoint);
	r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&a);
	if(!r)r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&b);
	check(!r&&q,"successor storage allocates");
	if(r||!q)goto out;
	*(uint32_t*)a->cpu=1,*(uint32_t*)b->cpu=2;
	(void)display_frame_get(&f->dev,&clock);
	r=submit(q,clock.generation,a,&full,producer,0,1,&p);
	if(!r)r=submit(q,clock.generation,b,&full,producer,0,2,&second);
	check(!r,"two frames queue behind one producer");
	if(r)goto out;
	(void)display_fence_signal(producer,&ready);
	flush_workqueue(system_wq);
	display_present_queue_flush(q);
	if(!scene)present_pulse(f,q);
	check(present_complete(p,false,0),"the first frame is presented");
	check(f->commits==(scene?2U:1U)&&present_complete(second,false,0)==scene,scene?
		"a finished kernel scene follows the one before without waiting for a beat":
		"a client's frame waits for the beat after the one before");
	present_pulse(f,q);
	check(f->commits==2U&&present_complete(second,false,0)&&present_complete(p,true,0),
		"both frames are on by the next beat, each once");
out:
	(void)display_fence_signal(producer,&ready);
	check(!display_device_unregister(&f->display.display),"successor teardown stops retained reads");
	display_present_put(p),display_present_put(second);
	display_present_queue_put(q);
	display_fence_put(producer);
	gfx_bo_put(a),gfx_bo_put(b);
	free(f);
}

static void present_teardown_test(void){
	present_fixture*f=zalloc(sizeof(*f));
	display_present_queue*q=NULL;
	display_present*p=NULL;
	gfx_bo*a=NULL;
	display_frame_state clock;
	area full={{0,0},{2,2}};
	int r=f?present_edge_init(f):ENOMEM;
	check(!r,"quarantine teardown fixture initializes");
	if(r){free(f);return;}
	q=display_present_queue_get(f->display.display.endpoint);
	r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&a);
	check(!r&&q,"quarantine teardown storage allocates");
	if(r||!q)goto out;
	*(uint32_t*)a->cpu=1;
	f->delay=true,f->error=EIO;
	f->dev.driver=&present_test_driver.driver;
	(void)display_frame_get(&f->dev,&clock);
	r=display_present_submit(q,clock.generation,a,&full,NULL,0,1,&p);
	check(!r,"blocked commit is admitted for teardown");
	if(r)goto out;
	display_present_queue_flush(q);
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	r=selftest_wait_completion(&f->entered);
	check(!r&&display_device_unregister(&f->display.display)==EBUSY&&
		f->display.display.registered&&a->refs>1&&!present_complete(p,true,0),
		"unregister refuses a blocked commit without releasing its source");
	complete(&f->finish);
	display_present_queue_flush(q);
	check(present_complete(p,false,EIO)&&!present_complete(p,true,0),
		"failed entered commit remains quarantined until a verified stop");
	check(display_device_unregister(&f->display.display)==ENOTSUP&&
		f->display.display.registered&&a->refs>1&&!present_complete(p,true,EIO),
		"unregister preserves quarantine without backend stop support");
	f->dev.driver=&present_stop_driver.driver;
	f->stop_error=EBUSY;
	check(display_device_unregister(&f->display.display)==EBUSY&&f->stops==1&&
		f->display.display.registered&&a->refs>1,
		"failed stop preserves registration and quarantine references");
	f->stop_error=0;
	check(!display_device_unregister(&f->display.display)&&f->stops==2&&
		!f->display.display.present_queue&&present_complete(p,true,EIO)&&a->refs==1,
		"successful stop drains quarantine with an error before destruction");
out:
	complete(&f->finish);
	if(q)display_present_queue_flush(q);
	if(f->display.display.registered){
		display_present_quiesced(&f->dev);
		if(q)display_present_queue_flush(q);
		check(!display_device_unregister(&f->display.display),"quarantine fixture cleanup drains");
	}
	display_present_put(p);
	display_present_queue_put(q);
	gfx_bo_put(a);
	free(f);
}

static int present_plane_check(display_plane*plane,display_crtc*crtc,const display_timing*mode,
	const display_layer_view*layers,size_t count){
	(void)crtc;(void)mode;
	(*(unsigned*)plane->private)++;
	return count==1&&layers[0].info.format==FORMAT_BGRA8888?0:ENOTSUP;
}

static int present_plane_commit(display_plane*plane,display_crtc*crtc,const display_timing*mode,
	const display_layer_view*layers,size_t count){
	(void)plane;(void)crtc;(void)mode;(void)layers;(void)count;
	return EIO;
}

static int present_crtc_wait(display_crtc*crtc){(void)crtc;return 0;}

#undef check
static const display_plane_ops present_plane_ops={
	.check=present_plane_check,.commit=present_plane_commit,.syncs_scanout=true,
};
#define check video_check
static const display_crtc_ops present_crtc_ops={
	.atomic_wait=present_crtc_wait,.atomic_flush=present_crtc_wait,
};
static const display_driver present_pipeline_driver={
	.driver={.type=DRIVER_DISPLAY},.ops=&display_pipeline_ops,
};

static void present_backend_test(void){
	display_output*output=zalloc(sizeof(*output));
	display_present_queue*q=NULL;
	display_fence*producer=NULL;
	gfx_bo*bo=NULL;
	display_timing timing={.hdisplay=2,.vdisplay=2};
	display_mode mode={.width=2,.height=2,.stride=8,.format=FORMAT_BGRA8888,.refresh_millihz=1};
	display_frame_state clock;
	unsigned checks=0;
	uint32_t pixels[4]={0};
	display_plane plane={.ops=&present_plane_ops,.private=&checks};
	display_crtc crtc={.ops=&present_crtc_ops};
	device dev={.driver=&present_pipeline_driver.driver,.data=output};
	int r=output?display_device_init_private(&output->display,&dev,pixels,sizeof(pixels),&mode,1,0):ENOMEM;
	check(!r,"pipeline admission fixture initializes");
	if(r){free(output);return;}
	mutex_init(&output->commit_lock,"present-backend-check");
	mutex_init(&output->present_check_lock,"present-backend-check-lock");
	output->registered=true,output->active=true,output->plane=&plane,output->crtc=&crtc;
	output->timings=&timing,output->mode_count=1;
	q=display_present_queue_get(output->display.endpoint);
	producer=display_fence_create();
	r=gfx_bo_create_cached(2,2,8,FORMAT_RGBA8888,&bo);
	check(!r&&q&&producer,"pipeline admission source allocates");
	if(!r&&q&&producer){
		(void)display_frame_get(&dev,&clock);
		check(present_rejected(q,clock.generation,bo,producer,ENOTSUP)&&checks==1,
			"pipeline plane format check rejects before queue or producer ownership");
		bo->format=FORMAT_ARGB1555;
		check(present_rejected(q,clock.generation,bo,producer,ENOTSUP)&&checks==2,
			"pipeline rejects unsupported plane format before queue admission");
		bo->format=FORMAT_BGRA8888;
		check(!display_pipeline_ops.present_check(&dev,bo)&&checks==3,
			"pipeline preflight accepts a supported source without committing it");
		bool retained=true;
		display_frame_state state;
		r=display_pipeline_ops.present(&dev,bo,NULL,&state,&retained);
		check(r==EIO&&!retained,
			"a failed plane prepare does not quarantine an unsubmitted source");
	}
	display_fence_state ready={0};
	if(producer)(void)display_fence_signal(producer,&ready);
	flush_workqueue(system_wq);
	output->active=false;
	check(!display_device_unregister(&output->display),"pipeline admission fixture drains");
	display_present_queue_put(q);
	display_fence_put(producer);
	gfx_bo_put(bo);
	free(output);
}

void test_display_present_edges(void){
	present_admission_test();
	present_backend_test();
	present_sequence_test(false);
	present_sequence_test(true);
	present_successor_test(false);
	present_successor_test(true);
	present_teardown_test();
}

typedef struct present_bus_fixture{
	ipcbus_kconn*connection;
	ipcbus_writer writer;
	uint64_t storage[256],reply[512];
	size_t length;
	int status;
}present_bus_fixture;

static void present_bus_begin(present_bus_fixture*t,uint64_t client){
	ipcbus_writer_init(&t->writer,t->storage,sizeof(t->storage));
	ipcbus_write_map_begin(&t->writer);
	ipcbus_write_key(&t->writer,"client");
	ipcbus_write_int(&t->writer,(int64_t)client);
}

static void present_bus_number(present_bus_fixture*t,const char*key,uint64_t value){
	ipcbus_write_key(&t->writer,key);
	ipcbus_write_int(&t->writer,(int64_t)value);
}

static int present_bus_call(present_bus_fixture*t,const char*path,const char*method){
	const void*data;
	size_t length;
	ipcbus_write_map_end(&t->writer);
	int r=ipcbus_writer_finish(&t->writer,&data,&length);
	if(!r)r=selftest_wait_call(t->connection,path,method,data,length,t->reply,sizeof(t->reply),
		&t->length,&t->status,0);
	ipcbus_writer_fini(&t->writer);
	return r?:t->status<0?-t->status:t->status;
}

static uint64_t present_bus_result(present_bus_fixture*t,const char*key){
	int64_t value=0;
	(void)ipcbus_view_int(ipcbus_view_get(ipcbus_view_root(t->reply,t->length,NULL),key),&value);
	return (uint64_t)value;
}

void test_display_present_bus(void){
	present_fixture*f=zalloc(sizeof(*f));
	present_bus_fixture*t=zalloc(sizeof(*t));
	window_device*portal=calloc(1,sizeof(*portal));
	ipcbus_kconn *owner = NULL, *foreign = NULL, *untrusted = NULL;
	uint64_t client=0,other=0,manager=0,buffer=0,present=0,present_fence=0,release=0,bo=0;
	char path[96],window_path[32];
	display_record record;
	display_frame_state clock;
	gfx_bo*source=NULL;
	int r=ENOMEM;
	check(f&&t&&portal,"present bus fixture allocation");
	if(!f||!t||!portal){free(f);free(t);free(portal);return;}
	f->dev=(device){.driver=&present_test_driver.driver,.data=&f->display,.status=DEVICE_STARTED};
	f->display.modes[0]=(display_mode){.id=0,.width=2,.height=2,.stride=8,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000};
	completion_init(&f->entered,"bus-present-entered");
	completion_init(&f->finish,"bus-present-finish");
	r=display_device_init(&f->display.display,&f->dev,f->pixels,sizeof(f->pixels),f->display.modes,1,0);
	check(!r,"public fake output exposes fenced output methods");
	if(r){free(f);free(t);free(portal);return;}
	(void)display_endpoint_record_get(f->display.display.endpoint,&record);
	snprintf(path,sizeof(path),"/kernel/display/output%llu",(unsigned long long)record.id);
	window_device*output=window_device_acquire_display(&f->dev);
	if(output){strlcpy(window_path,output->path,sizeof(window_path));window_device_release_output(output);}
	r = output ? ipcbus_kconn_create_window(65536, &t->connection) : ENODEV;
	owner = t->connection;
	if (!r)
		r = ipcbus_kconn_create_window(65536, &foreign);
	if (!r)
		r = ipcbus_kconn_create(65536, &untrusted);
	check(!r, "present transport and window ownership fixture starts");
	if (r)
		goto out;
	mutex_init(&portal->lock, "portal-window-test");
	mutex_init(&portal->clipboard_lock, "portal-window-clipboard");
	mutex_init(&portal->clipboard_update_lock, "portal-window-clipboard-update");
	spinlock_init(&portal->clients_lock);
	window_device_clipboard_init(portal);
	portal->display=&f->dev;
	memcpy(portal->path, "/system/portal", sizeof("/system/portal"));
	portal->registered = true;
	r = window_bus_register(portal);
	check(!r, "portal window negative fixture registers");
	if (r)
		goto out;
	t->connection = untrusted;
	present_bus_begin(t, 0);
	check(present_bus_call(t, "/system/portal", "Open") == EACCES,
		"an untrusted kernel-origin caller cannot open the portal window bus");
	present_bus_begin(t, 0);
	check(present_bus_call(t, window_path, "Open") == EACCES,
		"an untrusted kernel-origin caller cannot open a non-portal window bus");
	window_bus_unregister(portal);
	portal->registered = false;
	t->connection = owner;
	present_bus_begin(t,0);
	r=present_bus_call(t,path,"Open");
	client=present_bus_result(t,"client");
	check(!r&&client,"fenced bus client opens");
	present_bus_begin(t,client);
	r=present_bus_call(t,path,"ImportBuffer");
	check(r==EPERM,"an observer cannot import a compositor buffer");
	present_bus_begin(t,0);
	r=present_bus_call(t,window_path,"Open");
	manager=present_bus_result(t,"client");
	present_bus_begin(t,manager);
	if(!r)r=present_bus_call(t,window_path,"ManagerClaim");
	check(!r&&manager,"only the output manager is authorized to present");
	if(r)goto out;
	present_bus_begin(t,manager);
	present_bus_number(t,"width",2);
	present_bus_number(t,"height",2);
	present_bus_number(t,"stride",8);
	present_bus_number(t,"format",FORMAT_BGRA8888);
	r=present_bus_call(t,window_path,"BoCreate");
	bo=present_bus_result(t,"bo");
	check(!r&&bo,"existing window BO transport supplies immutable output storage");
	if(r)goto out;
	present_bus_begin(t,client);
	ipcbus_write_key(&t->writer,"bo");
	ipcbus_write_map_begin(&t->writer);
	ipcbus_write_key(&t->writer,"window_path");
	ipcbus_write_string(&t->writer,window_path);
	present_bus_number(t,"client",manager);
	present_bus_number(t,"id",bo);
	ipcbus_write_map_end(&t->writer);
	r=present_bus_call(t,path,"ImportBuffer");
	buffer=present_bus_result(t,"buffer");
	check(!r&&buffer,"ImportBuffer resolves a same-bus BO without exposing DMA addresses");
	if(r)goto out;
	r=window_display_bo(&f->dev,t->connection->id,window_path,(uint32_t)manager,(uint32_t)bo,&source);
	check(!r&&source,"kernel fixture references imported producer storage");
	if(r)goto out;
	*(uint32_t*)source->cpu=1;
	(void)display_frame_get(&f->dev,&clock);
	const char*keys[]={"generation","buffer","acquire","target_sequence","cookie"};
	uint64_t values[]={clock.generation,buffer,0,0,101};
	for(unsigned i=0;i<ARRAY_SIZE(keys);i++){
		present_bus_begin(t,client);
		for(unsigned j=0;j<ARRAY_SIZE(keys);j++)present_bus_number(t,keys[j],i==j?UINT64_MAX:values[j]);
		check(present_bus_call(t,path,"PresentBuffer")==EINVAL,
			"PresentBuffer rejects every negative signed numeric field");
	}
	for(unsigned i=0;i<2;i++){
		present_bus_begin(t,client);
		for(unsigned j=0;j<ARRAY_SIZE(keys);j++)present_bus_number(t,keys[j],values[j]);
		ipcbus_write_key(&t->writer,"damage");
		ipcbus_write_map_begin(&t->writer);
		present_bus_number(t,"x",0),present_bus_number(t,"y",0);
		present_bus_number(t,"width",i?2:0),present_bus_number(t,"height",i?0:2);
		ipcbus_write_map_end(&t->writer);
		check(present_bus_call(t,path,"PresentBuffer")==EINVAL,"PresentBuffer rejects zero-area damage");
	}
	for(unsigned i=0;i<4;i++){
		present_bus_begin(t,client);
		for(unsigned j=0;j<ARRAY_SIZE(keys);j++)present_bus_number(t,keys[j],values[j]);
		ipcbus_write_key(&t->writer,"damage");
		ipcbus_write_map_begin(&t->writer);
		present_bus_number(t,"x",i==0?UINT64_MAX:0);
		present_bus_number(t,"y",i==1?UINT64_MAX:0);
		present_bus_number(t,"width",i==2?UINT64_MAX:2);
		present_bus_number(t,"height",i==3?UINT64_MAX:2);
		ipcbus_write_map_end(&t->writer);
		check(present_bus_call(t,path,"PresentBuffer")==EINVAL,"PresentBuffer rejects negative damage fields");
	}
	present_bus_begin(t,client);
	present_bus_number(t,"generation",clock.generation);
	present_bus_number(t,"buffer",buffer);
	present_bus_number(t,"acquire",0);
	present_bus_number(t,"target_sequence",0);
	present_bus_number(t,"cookie",101);
	r=present_bus_call(t,path,"PresentBuffer");
	present=present_bus_result(t,"present_id"),present_fence=present_bus_result(t,"present_fence");
	release=present_bus_result(t,"release_fence");
	check(!r&&present&&present_fence==buffer+2&&release==buffer+3,
		"transport rejections consume no result handles before valid presentation");
	if(r)goto out;
	present_bus_begin(t,client);
	present_bus_number(t,"buffer",buffer);
	check(!present_bus_call(t,path,"ReleaseBuffer"),"dropping the import handle preserves accepted ownership");
	t->connection=foreign;
	present_bus_begin(t,0);
	r=present_bus_call(t,path,"Open");
	other=present_bus_result(t,"client");
	present_bus_begin(t,other);
	present_bus_number(t,"fence",release);
	check(!r&&present_bus_call(t,path,"GetFence")==ENOENT,"foreign bus cannot resolve an existing fence token");
	t->connection = owner;
	present_pulse(f,f->display.display.present_queue);
	present_bus_begin(t,client);
	present_bus_number(t,"present_id",present);
	r=present_bus_call(t,path,"GetPresent");
	bool completed=false;
	(void)ipcbus_view_bool(ipcbus_view_get(ipcbus_view_root(t->reply,t->length,NULL),"complete"),&completed);
	check(!r&&completed&&!present_bus_result(t,"error")&&f->commits==1,
		"fence queries remain authoritative without reading advisory events");
	for(unsigned i=0;i<2;i++){
		present_bus_begin(t,client);
		present_bus_number(t,"fence",release);
		present_bus_number(t,"timeout_ms",i?1001:UINT64_MAX);
		check(present_bus_call(t,path,"WaitFence")==EINVAL,"bus fence waits reject unbounded timeouts");
	}
	present_bus_begin(t,client);
	present_bus_number(t,"fence",release);
	present_bus_number(t,"timeout_ms",0);
	r=present_bus_call(t,path,"WaitFence");
	completed=true;
	(void)ipcbus_view_bool(ipcbus_view_get(ipcbus_view_root(t->reply,t->length,NULL),"complete"),&completed);
	check(!r&&!completed,"presented active buffer has an unsignaled release fence");
out:
	gfx_bo_put(source);
	t->connection = owner;
	ipcbus_kconn_destroy(t->connection);
	ipcbus_kconn_destroy(foreign);
	ipcbus_kconn_destroy(untrusted);
	display_present_quiesced(&f->dev);
	if(f->display.display.present_queue)display_present_queue_flush(f->display.display.present_queue);
	check(!display_device_unregister(&f->display.display),"bus client death and output teardown drain accepted references");
	free(t),free(f),free(portal);
}

extern int display_fenced_invalidate(display_device*display);

typedef struct fenced_scanout_exec_ctl{
	completion entered;
	completion release;
	bool block;
	int error;
}fenced_scanout_exec_ctl;

static int fenced_scanout_release_worker(void*arg){
	fenced_scanout_exec_ctl*ctl=arg;
	task_msleep(10);
	complete(&ctl->release);
	return 0;
}

static int fenced_scanout_test_exec(
	gfx2d_engine*engine,const gfx2d_op*op,void*src_priv,void*dst_priv
){
	fenced_scanout_exec_ctl*ctl=engine?engine->private_data:NULL;
	(void)op,(void)src_priv,(void)dst_priv;
	if(ctl&&ctl->block){
		complete(&ctl->entered);
		(void)wait_for_completion(&ctl->release);
	}
	return ctl?ctl->error:0;
}

static const gfx2d_ops fenced_scanout_gfx_ops={.exec=fenced_scanout_test_exec};

/* Stands for another flush of the screen, begun or ended. */
static void fenced_scanout_hold(screen*scr,bool held){
	uintn_t flags=spinlock_lock_irqsave(&scr->lock);
	screen_set_flushing_locked(scr,held);
	spinlock_unlock_irqrestore(&scr->lock,flags);
}

static int fenced_scanout_present_commit(
	device*dev,gfx_bo*bo,const area*dirty,display_frame_state*state,bool*retained
){
	present_fixture*f=container_of((display_test_state*)dev->data,present_fixture,display);
	(void)bo,(void)dirty;
	*retained=true;
	f->commits++;
	display_frame_done(dev,display_frame_now_ns(),0);
	(void)display_frame_get(dev,state);
	return 0;
}

static int fenced_scanout_compose(
	device*dev,const display_layer_view*layers,size_t layer_count,const area*dirty
){
	(void)dev,(void)layers,(void)layer_count,(void)dirty;
	return 0;
}

static const display_ops fenced_scanout_ops={
	.compose=fenced_scanout_compose,
	.present_check=present_test_check,
	.present=fenced_scanout_present_commit,
	.present_stop=present_test_stop,
};
static const display_driver fenced_scanout_driver={
	.driver={.type=DRIVER_DISPLAY},
	.ops=&fenced_scanout_ops,
};

void test_display_fenced_scanout_bo(void){
	present_fixture*f=zalloc(sizeof(*f));
	device dma_dev={0};
	fenced_scanout_exec_ctl exec_ctl={0};
	gfx2d_engine engine={
		.name="fenced-scanout-test",
		.ops=&fenced_scanout_gfx_ops,
		.caps=GFX2D_CAP_ALL,
		.formats=GFX2D_FORMATS,
		.private_data=&exec_ctl,
		.validated=true,
	};
	gfx_bo*src_bo=NULL;
	display_layer*layer=NULL;
	display_layer_state layer_state={.visible=true,.opaque=true,.opacity=255};
	area full={{0,0},{2,2}};
	bool engine_registered=false;
	int r;
	check(f!=NULL,"fenced scanout BO test fixture allocation");
	if(!f)return;
	completion_init(&exec_ctl.entered,"fenced-scanout-entered");
	completion_init(&exec_ctl.release,"fenced-scanout-release");
	f->dev=(device){
		.driver=&fenced_scanout_driver.driver,
		.data=&f->display,
	};
	f->display.modes[0]=(display_mode){
		.id=0,.width=2,.height=2,.stride=8,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000,
	};
	r=gfx2d_engine_register(&engine);
	engine_registered=(r==0);
	check(engine_registered,"fenced scanout test registers hardware gfx2d engine");
	if(!engine_registered)goto out;
	f->display.display.dma_dev=&dma_dev;
	r=display_device_init_private(&f->display.display,&f->dev,f->pixels,sizeof(f->pixels),
		f->display.modes,1,0);
	check(!r,"fenced scanout test initializes display");
	if(r)goto out;
	f->dev.of.fdt=(fdt)(uintptr_t)1;
	r=gfx_bo_create_cached(2,2,8,FORMAT_BGRA8888,&src_bo);
	if(!r){
		memset(src_bo->cpu,0xff,src_bo->size);
		r=display_layer_create_bo(&f->dev,&layer,1,src_bo,&layer_state);
	}
	check(!r&&layer!=NULL,"fenced scanout test creates visible layer");
	if(r)goto out;
	r=screen_refresh_replace(&f->display.display.screen,&full);
	check(!r&&f->display.display.fenced_bo[0]&&f->display.display.fenced_bo[1]&&
		gfx_bo_scanout_eligible(f->display.display.fenced_bo[0],&dma_dev)&&
		gfx_bo_scanout_eligible(f->display.display.fenced_bo[1],&dma_dev)&&
		f->display.display.fenced_bo[0]->scanout_immutable&&
		f->display.display.fenced_bo[1]->scanout_immutable,
		"fenced compose allocates scanout-eligible immutable DMA BOs when display exposes dma_dev");
	if(f->display.display.present_queue)
		present_pulse(f,f->display.display.present_queue);
	if(f->display.display.present_queue){
		/* The frame before may be presented late: it must not count for the one that fails. */
		unsigned commits=UINT_MAX;
		for(unsigned i=0;i<200&&(!f->commits||commits!=f->commits);i++){
			commits=f->commits;
			present_pulse(f,f->display.display.present_queue);
			flush_workqueue(system_wq);
			task_msleep(1);
		}
		/* Nothing else changes afterwards: the failed frame has to be drawn again on its own. */
		commits=f->commits;
		bool managed=true,drawn=false;
		for(unsigned i=0;i<ARRAY_SIZE(f->display.display.fenced_bo);i++){
			gfx_bo*bo=f->display.display.fenced_bo[i];
			managed&=bo->cpu_managed;
			memset(bo->cpu,0,bo->size);
			bo->cpu_error=EIO,bo->gpu_dirty=true;
		}
		check(managed,"the caches of the output wait until the CPU takes it");
		exec_ctl.error=EIO;
		r=screen_refresh_replace(&f->display.display.screen,&full);
		for(unsigned i=0;!r&&i<200&&f->commits==commits;i++){
			present_pulse(f,f->display.display.present_queue);
			flush_workqueue(system_wq);
			task_msleep(1);
		}
		check(!r&&f->commits==commits+1U,"a frame whose drawing failed is drawn again and presented");
		for(unsigned i=0;i<ARRAY_SIZE(f->display.display.fenced_bo);i++){
			gfx_bo*bo=f->display.display.fenced_bo[i];
			const uint8_t*pixels=bo->cpu;
			drawn|=!bo->cpu_error&&!bo->gpu_dirty&&pixels[0]==0xff&&pixels[bo->size-2]==0xff;
			bo->cpu_error=0;
		}
		check(drawn,"into an output the CPU took first, whatever the GPU left there");
		/* The same while another flush holds the screen: nothing is drawn until that one ends. */
		commits=f->commits;
		r=screen_refresh_replace(&f->display.display.screen,&full);
		fenced_scanout_hold(&f->display.display.screen,true);
		for(unsigned i=0;!r&&i<200&&!f->display.display.fenced_redraw_owed;i++){
			present_pulse(f,f->display.display.present_queue);
			flush_workqueue(system_wq);
			task_msleep(1);
		}
		check(!r&&f->display.display.fenced_redraw_owed&&f->commits==commits,
			"a redraw which finds the screen busy stays owed");
		fenced_scanout_hold(&f->display.display.screen,false);
		for(unsigned i=0;!r&&i<200&&f->commits==commits;i++){
			flush_workqueue(system_wq);
			present_pulse(f,f->display.display.present_queue);
			task_msleep(1);
		}
		check(!r&&f->commits==commits+1U,"and is drawn once the screen is idle");
		exec_ctl.error=0;
	}
	check(!display_fenced_invalidate(&f->display.display),
		"fenced scanout DMA buffers invalidate cleanly");
	{
		void*bo0_cpu=NULL;
		dma_addr_t bo0_dma=UINT64_MAX;
		size_t bo0_size=0;
		task*worker=NULL;
		int inv_r,leak_r;
		exec_ctl.block=true;
		r=screen_refresh_replace(&f->display.display.screen,&full);
		if(!r&&wait_for_completion_timeout(&exec_ctl.entered,2000)!=0){
			log_error("fenced-inv-test: exec_entered timed out (r=%d)",r);
			exec_ctl.block=false;
		}
		if(!r&&f->display.display.fenced_bo[0]){
			bo0_cpu=f->display.display.fenced_bo[0]->cpu;
			bo0_dma=f->display.display.fenced_bo[0]->dma_address;
			bo0_size=f->display.display.fenced_bo[0]->size;
		}
		worker=task_create_kernel_ex("fenced-inv-rel",
			fenced_scanout_release_worker,&exec_ctl,TASK_PRIORITY_DEFAULT,false);
		if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
		if(!worker)complete(&exec_ctl.release);
		inv_r=display_fenced_invalidate(&f->display.display);
		if(worker)(void)task_join(worker,NULL);
		flush_workqueue(system_wq);
		if(f->display.display.present_queue)
			display_present_queue_flush(f->display.display.present_queue);
		leak_r=bo0_cpu?dma_free_coherent_checked(&dma_dev,bo0_size,bo0_cpu,bo0_dma):EINVAL;
		exec_ctl.block=false;
		log_info("fenced-inv-test: r=%d inv_r=%d leak_r=%d",r,inv_r,leak_r);
		check(!r&&!inv_r&&!f->display.display.fenced_bo[0]&&!f->display.display.fenced_bo[1]&&
			leak_r==ENOENT,
			"fenced invalidate waits for pending acquire fence and frees DMA backing without leak");
	}
	{
		gfx_bo*held=NULL;
		void*bo0_cpu=NULL;
		dma_addr_t bo0_dma=UINT64_MAX;
		size_t bo0_size=0;
		int busy_r,retry_r,leak_r;
		r=screen_refresh_replace(&f->display.display.screen,&full);
		if(f->display.display.present_queue)
			present_pulse(f,f->display.display.present_queue);
		if(!r&&f->display.display.fenced_bo[0]){
			held=f->display.display.fenced_bo[0];
			gfx_bo_get(held);
			bo0_cpu=held->cpu;
			bo0_dma=held->dma_address;
			bo0_size=held->size;
		}
		busy_r=display_fenced_invalidate(&f->display.display);
		check(!r&&held&&busy_r==EBUSY&&f->display.display.fenced_bo[0]==held,
			"fenced invalidate returns EBUSY and retains BO when external ref holds DMA backing");
		gfx_bo_put(held);
		retry_r=display_fenced_invalidate(&f->display.display);
		leak_r=bo0_cpu?dma_free_coherent_checked(&dma_dev,bo0_size,bo0_cpu,bo0_dma):EINVAL;
		check(!retry_r&&!f->display.display.fenced_bo[0]&&leak_r==ENOENT,
			"fenced invalidate frees retained DMA BO once external ref drops");
	}
	dma_dev.dma_stopped=true;
	r=screen_refresh_replace(&f->display.display.screen,&full);
	check(!r&&f->display.display.fenced_bo[0]&&!f->display.display.fenced_bo[0]->dma,
		"fenced compose falls back to private BO when DMA allocation is unavailable");
	if(f->display.display.present_queue)
		present_pulse(f,f->display.display.present_queue);
	check(!display_fenced_invalidate(&f->display.display),
		"fenced fallback buffers invalidate cleanly");
	f->display.display.dma_dev=NULL;
	r=screen_refresh_replace(&f->display.display.screen,&full);
	check(!r&&f->display.display.fenced_bo[0]&&!f->display.display.fenced_bo[0]->dma,
		"fenced compose uses private BO on displays without dma_dev");
	if(f->display.display.present_queue)
		present_pulse(f,f->display.display.present_queue);
	check(!display_fenced_invalidate(&f->display.display),
		"non-DMA fenced buffers invalidate cleanly");
	if(f->display.display.present_queue){
		/* The display goes while a redraw is owed, and with compose events still to come. */
		screen*scr=&f->display.display.screen;
		exec_ctl.error=EIO;
		r=screen_refresh_replace(scr,&full);
		fenced_scanout_hold(scr,true);
		for(unsigned i=0;!r&&i<200&&!f->display.display.fenced_redraw_owed;i++){
			present_pulse(f,f->display.display.present_queue);
			flush_workqueue(system_wq);
			task_msleep(1);
		}
		check(!r&&f->display.display.fenced_redraw_owed,"a redraw is owed as the display goes away");
		/* Let go without the notification, so that only the removal raises events. */
		uintn_t flags=spinlock_lock_irqsave(&scr->lock);
		scr->flushing=false;
		spinlock_unlock_irqrestore(&scr->lock,flags);
		exec_ctl.error=0;
	}
out:
	f->dev.of.fdt=NULL;
	if(layer)(void)display_layer_destroy(layer);
	gfx_bo_put(src_bo);
	display_present_quiesced(&f->dev);
	if(f->display.display.present_queue)
		display_present_queue_flush(f->display.display.present_queue);
	if(f->display.display.registered)
		(void)display_device_unregister(&f->display.display);
	if(engine_registered)gfx2d_engine_unregister(&engine);
	free(f);
}
