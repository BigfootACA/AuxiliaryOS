// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "display-compose-wait-test"
#include<errno.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<stdlib.h>
#include<kernel/interaction/display/display-core.h>
#include<kernel/interaction/display/display-frame.h>
#include<kernel/tests/selftest.h>

static display_device display;
static unsigned passed,failed;

static bool check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
	return ok;
}

static int poster(void*arg){
	(void)arg;
	display_compose_event(&display);
	return 0;
}

/*
 * Whatever kept a flush refused ends with an event: a flush told EBUSY waits
 * for the epoch to move, and sleeps to its deadline if nothing moves it.
 */
typedef struct compose_fixture{
	display_device display;
	device dev;
	display_mode modes[2];
	uint32_t pixels[4];
	uint32_t layer_pixels[4];
	uint32_t capture_pixels[4];
	completion entered,release;
	completion flush_entered,flush_release;
	bool gate_flush;
}compose_fixture;

static int compose_set_mode(device*dev,const display_mode*mode){
	compose_fixture*f=dev?dev->data:NULL;
	(void)mode;
	if(!f)return EINVAL;
	complete(&f->entered);
	while(wait_for_completion(&f->release)==EINTR);
	return 0;
}

/* A gated flush stays in the driver, holding the composition, and ends refused. */
static int compose_flush(device*dev,const area*dirty){
	compose_fixture*f=dev?dev->data:NULL;
	(void)dirty;
	if(f&&__atomic_exchange_n(&f->gate_flush,false,__ATOMIC_ACQ_REL)){
		complete(&f->flush_entered);
		while(wait_for_completion(&f->flush_release)==EINTR);
		return EBUSY;
	}
	return 0;
}

static const display_ops compose_ops={
	.set_mode=compose_set_mode,
	.flush=compose_flush,
};

static display_driver compose_driver={
	.driver={
		.id="display-compose-event-fixture",
		.name="Display compose event fixture",
		.type=DRIVER_DISPLAY,
	},
	.ops=&compose_ops,
};

static int compose_mode_worker(void*arg){
	compose_fixture*f=arg;
	return display_mode_set(&f->dev,1);
}

static int compose_flush_worker(void*arg){
	compose_fixture*f=arg;
	area dirty={{0,0},{2,2}};
	return screen_refresh_replace(&f->display.screen,&dirty);
}

/* Lets the held flush go a little later, from outside, as a driver's hardware would. */
static int compose_release_worker(void*arg){
	compose_fixture*f=arg;
	task_msleep(50);
	complete(&f->flush_release);
	return 0;
}

static int compose_try(compose_fixture*f,display_layer*layer,unsigned step){
	area dirty={{0,0},{2,2}};
	if(step==0)return screen_refresh_replace(&f->display.screen,&dirty);
	if(step==1)return display_capture(&f->dev,f->capture_pixels,sizeof(f->capture_pixels),2,2,8,FORMAT_BGRA8888);
	return display_layer_refresh_area(layer,&dirty);
}

/*
 * A flush that ends refused by its driver still held others off. Whatever
 * they were refused for, a flush, a capture or a layer's own flush, its end
 * wakes them: the caller retries as the window code does, and must succeed
 * soon after the held flush ends, not when its own timeout runs out. The
 * retry sleep is made long so that only an event can be what woke it.
 */
static void compose_refused_flush_test(compose_fixture*f,display_layer*layer){
	static const char*const woken[]={
		"the end of a flush the driver refused wakes the flush it held off",
		"the end of a flush the driver refused wakes the capture it held off",
		"the end of a flush the driver refused wakes the layer flush it held off",
	};
	unsigned saved=display_compose_retry_ms;
	display_compose_retry_ms=5000;
	for(unsigned step=0;step<3;step++){
		task*worker,*releaser;
		uint64_t started;
		unsigned looked=0;
		int code=-1,r;
		__atomic_store_n(&f->gate_flush,true,__ATOMIC_RELEASE);
		worker=task_create_kernel_ex("compose-flush",compose_flush_worker,f,TASK_PRIORITY_DEFAULT,false);
		if(!check(worker&&!task_start(worker),"start a flush that blocks in the driver")){
			if(worker)task_free(worker);
			break;
		}
		if(!check(!wait_for_completion_timeout(&f->flush_entered,2000),"the flush reaches the driver")){
			complete(&f->flush_release);
			(void)task_join(worker,&code);
			break;
		}
		releaser=task_create_kernel_ex("compose-release",compose_release_worker,f,TASK_PRIORITY_DEFAULT,false);
		if(!check(releaser&&!task_start(releaser),"start the hardware that ends the flush")){
			if(releaser)task_free(releaser);
			complete(&f->flush_release);
			(void)task_join(worker,&code);
			break;
		}
		started=timer_read_milliseconds();
		for(;;){
			uint64_t epoch=display_compose_epoch(&f->display);
			r=compose_try(f,layer,step);
			if(r!=EBUSY||timer_read_milliseconds()-started>=2000)break;
			display_compose_wait_refused(&f->display,epoch,&looked,(unsigned)(2000-(timer_read_milliseconds()-started)));
		}
		check(timer_read_milliseconds()-started<1000&&r!=EBUSY,woken[step]);
		(void)task_join(releaser,&code);
		check(!task_join(worker,&code)&&code==EBUSY,"the flush the driver refused returns EBUSY");
	}
	display_compose_retry_ms=saved;
}

/* A pulse of the hardware is an event: a flush the driver refused is retried on it. */
static void compose_hardware_event_test(compose_fixture*f){
	uint64_t epoch=display_compose_epoch(&f->display);
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	check(display_compose_epoch(&f->display)!=epoch,"a frame pulse of the hardware is an event");
	epoch=display_compose_epoch(&f->display);
	display_frame_done(&f->dev,display_frame_now_ns(),0);
	check(display_compose_epoch(&f->display)!=epoch,"a frame done of the hardware is an event");
}

/* A refusal whose own flags moved the epoch looks again once at once, then waits instead of spinning. */
static void compose_wait_refused_test(compose_fixture*f){
	uint64_t epoch=display_compose_epoch(&f->display),started;
	unsigned looked=0;
	display_compose_event(&f->display);
	started=timer_read_milliseconds();
	display_compose_wait_refused(&f->display,epoch,&looked,2000);
	check(looked==1&&timer_read_milliseconds()-started<5,"a moved epoch is looked at again at once");
	started=timer_read_milliseconds();
	display_compose_wait_refused(&f->display,epoch,&looked,2000);
	check(looked==2&&timer_read_milliseconds()-started>=10&&timer_read_milliseconds()-started<500,
		"and then waits a frame instead of spinning");
}

static void compose_clear_events_test(void){
	compose_fixture*f=calloc(1,sizeof(*f));
	area dirty={{0,0},{2,2}};
	display_layer*layer=NULL;
	task*worker;
	uint64_t epoch,started;
	int code=-1,r;
	if(!check(f!=NULL,"allocate the compose event fixture"))return;
	f->modes[0]=(display_mode){.id=0,.width=2,.height=2,.stride=8,.buffer_length=16,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000};
	f->modes[1]=f->modes[0];
	f->modes[1].id=1;
	f->dev=(device){.id="display-compose-event-output",.driver=&compose_driver.driver,.data=f};
	completion_init(&f->entered,"compose-entered");
	completion_init(&f->release,"compose-release");
	completion_init(&f->flush_entered,"compose-flush-entered");
	completion_init(&f->flush_release,"compose-flush-release");
	r=display_device_init(&f->display,&f->dev,f->pixels,sizeof(f->pixels),f->modes,2,0);
	if(!check(!r,"register the compose event display"))goto out;
	/* A mode change holds the screen refused until set_mode returns. */
	worker=task_create_kernel_ex("compose-mode",compose_mode_worker,f,TASK_PRIORITY_DEFAULT,false);
	if(!check(worker&&!task_start(worker),"start a mode change that blocks in the driver")){
		if(worker)task_free(worker);
		goto out;
	}
	if(check(!wait_for_completion_timeout(&f->entered,2000),"the mode change reaches the driver")){
		epoch=display_compose_epoch(&f->display);
		check(screen_refresh_replace(&f->display.screen,&dirty)==EBUSY,"a flush during a mode change is refused");
		complete(&f->release);
		started=timer_read_milliseconds();
		check(display_compose_wait(&f->display,epoch,2000)==0&&timer_read_milliseconds()-started<1000,
			"the end of a mode change wakes the refused flush before its deadline");
	}else complete(&f->release);
	check(!task_join(worker,&code)&&!code,"the mode change completes");
	/* A surface replacement holds both screens changing while it copies. */
	r=display_layer_create(&f->dev,&layer,1,f->layer_pixels,sizeof(f->layer_pixels),2,2,8,FORMAT_BGRA8888);
	if(check(!r&&layer,"create a layer")){
		epoch=display_compose_epoch(&f->display);
		r=display_layer_set_surface(layer,f->layer_pixels,sizeof(f->layer_pixels),2,2,8,FORMAT_BGRA8888,false);
		check(!r&&display_compose_epoch(&f->display)!=epoch,"a surface replacement wakes refused flushes");
		epoch=display_compose_epoch(&f->display);
		r=display_capture(&f->dev,f->capture_pixels,sizeof(f->capture_pixels),2,2,8,FORMAT_BGRA8888);
		check(!r&&display_compose_epoch(&f->display)!=epoch,"a capture wakes flushes it held off");
		compose_refused_flush_test(f,layer);
		compose_hardware_event_test(f);
		compose_wait_refused_test(f);
	}
out:
	if(layer)(void)display_layer_destroy(layer);
	if(f->display.registered)(void)display_device_unregister(&f->display);
	free(f);
}

static int display_compose_wait_test(void){
	uint64_t epoch;
	task*worker;
	int code=-1;
	passed=failed=0;
	display.compose_wait=(wait_queue)wait_queue_initiator("display-compose-test");
	epoch=display_compose_epoch(&display);
	check(display_compose_wait(&display,epoch,20)==ETIMEDOUT,"a wait with no event ends at its deadline");
	display_compose_event(&display);
	check(display_compose_epoch(&display)!=epoch,"an event moves the epoch");
	check(display_compose_wait(&display,epoch,20)==0,"an event after the epoch was read is not lost");
	epoch=display_compose_epoch(&display);
	worker=task_create_kernel_ex("compose-event",poster,NULL,TASK_PRIORITY_DEFAULT,false);
	if(check(worker&&!task_start(worker),"start the task that posts the event")){
		check(display_compose_wait(&display,epoch,5000)==0,"a posted event wakes the waiter before its deadline");
		check(!task_join(worker,&code)&&!code,"the poster ends cleanly");
	}else if(worker)task_free(worker);
	check(display_compose_wait(NULL,0,1)==EINVAL,"a missing display is refused");
	compose_clear_events_test();
	log_debug("display compose wait: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(display_compose_wait,"display-compose-wait",
	"Waiting for the output to compose again",display_compose_wait_test,SELFTEST_DEFAULT);
