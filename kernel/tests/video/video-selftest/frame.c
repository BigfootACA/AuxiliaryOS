/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include"video-selftest-private.h"
#include"../../../drivers/interaction/display/core/display/frame-private.h"
#include"../../../drivers/interaction/display/virtio-gpu-private.h"
#include<kernel/interaction/display/display-endpoint.h>
#include<kernel/ipc/ipcbus.h>
#include<stdio.h>
#include<string.h>
#include<kernel/core/irq.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task-api.h>

extern bool vgpu_complete_batch(
	virtio_gpu_output*output,const vgpu_present_batch*batch,int status
);

typedef struct frame_fixture{
	display_test_state display;
	device dev;
	display_frame_listener listener;
	display_frame_listener second_listener;
	display_frame_state state;
	uint64_t cookie;
	unsigned grants,done,changed,lost;
	unsigned second_grants;
	uint64_t second_cookie;
	uint32_t pixels[4];
	spinlock pipeline_lock;
	completion entered,release;
	bool slow,unsafe,irq_seen;
}frame_fixture;

 #ifdef VGPU_PRESENT_WORKER_TEST
static unsigned frame_provider_flushes;
static bool frame_provider_interleave;

static int frame_test_present(virtio_gpu_output*output,const area*dirty){
	(void)dirty;
	frame_provider_flushes++;
	if(frame_provider_interleave){
		check(display_commit_cancel(output->dev,702,9)&&
			display_commit_begin(output->dev,703,10)==0,
			"provider worker replaces Present A with B while A is flushing");
	}
	return memcmp(output->buffer,output->compose,output->buffer_size)?EILSEQ:0;
}
#endif

static void frame_test_event(display_frame_listener*listener,display_frame_event event,
	const display_frame_state*state,uint64_t cookie){
	frame_fixture*f=listener->private;
	if(cpu_get_current()->irq_frame||cpu_get_current()->atomic_depth)f->unsafe=true;
	if(__atomic_exchange_n(&f->slow,false,__ATOMIC_ACQ_REL)){
		complete(&f->entered);
		(void)selftest_wait_completion(&f->release);
	}
	f->state=*state,f->cookie=cookie;
	if(listener==&f->second_listener){
		if(event==DISPLAY_FRAME_GRANT)f->second_grants++,f->second_cookie=cookie;
		return;
	}
	if(event==DISPLAY_FRAME_GRANT)f->grants++;
	else if(event==DISPLAY_FRAME_DONE)f->done++;
	else if(event==DISPLAY_FRAME_CHANGED)f->changed++;
	else if(event==DISPLAY_FRAME_TIMING_LOST)f->lost++;
}

void test_display_frame_events(void){
	frame_fixture*f=zalloc(sizeof(*f));
	display_frame_state before,after;
#ifdef VGPU_PRESENT_WORKER_TEST
	virtio_gpu_output provider;
	vgpu_present_batch batch_a,batch_b;
#endif
	int r;
	check(f!=NULL,"frame event fixture allocation");
	if(!f)return;
	f->dev=(device){.driver=&display_test_driver.driver,.data=&f->display};
	f->display.modes[0]=(display_mode){.id=0,.width=2,.height=2,.stride=8,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000};
	f->display.modes[1]=f->display.modes[0];
	f->display.modes[1].id=1,f->display.modes[1].refresh_millihz=120000;
	r=display_device_init_private(&f->display.display,&f->dev,f->pixels,sizeof(f->pixels),f->display.modes,2,0);
	check(!r,"frame clock initializes with a fixed display");
	if(r){free(f);return;}
	f->listener.notify=frame_test_event,f->listener.private=f;
	check(!display_frame_listen(&f->dev,&f->listener)&&!display_frame_get(&f->dev,&before),
		"frame listener observes a coherent initial snapshot");
	uintn_t rate_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.rate_millihz=0;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,rate_flags);
	int zero_rate=display_frame_request(&f->listener,before.generation,16,0);
	check(!zero_rate,"a zero refresh software output accepts a frame request");
	if(!zero_rate){
		/* due at once, it may have run already; the grant is told by the clock's other work */
		(void)flush_delayed_work(&f->display.display.frame_clock->fallback);
		flush_work(&f->display.display.frame_clock->work);
		check(!f->listener.pending&&f->grants==1&&f->cookie==16&&
			f->state.source==DISPLAY_FRAME_SOFTWARE,
			"a zero refresh output receives a core software grant");
		check(!display_frame_get(&f->dev,&before),
			"software grant publishes a current frame snapshot");
		f->grants=0,f->done=0,f->changed=0,f->lost=0;
	}
	rate_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.rate_millihz=60000;
	f->display.display.frame_clock->state.source=DISPLAY_FRAME_NONE;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,rate_flags);
	f->second_listener.notify=frame_test_event;
	f->second_listener.private=f;
	check(!display_frame_listen(&f->dev,&f->second_listener),
		"a second listener shares the software frame clock");
	uint64_t now=display_frame_now_ns();
	uint64_t early=now;
	uint64_t late=now>UINT64_MAX-1000000000ULL?UINT64_MAX:now+1000000000ULL;
	check(!display_frame_request(&f->listener,before.generation,31,early),
		"the first listener arms an early software deadline");
	uint64_t first_due=f->display.display.frame_clock->fallback.timer.due;
	check(!display_frame_request(&f->second_listener,before.generation,32,late),
		"a later listener arms a later software deadline");
	uint64_t second_due=f->display.display.frame_clock->fallback.timer.due;
	check(second_due<=first_due,
		"a later listener cannot postpone an earlier fallback deadline");
	flush_delayed_work(&f->display.display.frame_clock->fallback);
	flush_work(&f->display.display.frame_clock->work);
	check(f->grants==1&&f->cookie==31&&!f->second_grants,
		"the earliest listener is granted before the later listener");
	display_frame_cancel(&f->second_listener,32);
	display_frame_unlisten(&f->second_listener);
	check(!display_frame_get(&f->dev,&before),
		"the fairness grant publishes the current frame snapshot");
	f->grants=0;
	uint64_t interval=0,delay=0;
	check(!display_frame_interval_ns(0,&interval)&&interval==0,
		"an unknown refresh rate exposes an unknown interval");
	check(!display_frame_interval_ns(1,&interval)&&interval==1000000000000ULL,
		"one millihertz uses the exact nanosecond interval");
	check(!display_frame_interval_ns(UINT32_MAX,&interval)&&interval>0,
		"the maximum refresh rate has a positive bounded interval");
	check(!display_frame_delay_ms(1,false,&delay)&&delay==1000000,
		"one millihertz delay preserves the full rounded interval");
	check(display_frame_delay_ms(0,false,&delay)==EAGAIN,
		"an unknown refresh rate has no fabricated frame delay");
	check(!display_frame_delay_ms(60000,false,&delay)&&delay==17,
		"60 Hz software delay rounds the frame interval upward");
	check(!display_frame_delay_ms(120000,false,&delay)&&delay==9,
		"120 Hz software delay rounds the frame interval upward");
	check(!display_frame_delay_ms(UINT32_MAX,false,&delay)&&delay==1,
		"the maximum software rate keeps a one millisecond minimum");
	check(!display_frame_delay_ms(60000,true,&delay)&&delay==51,
		"60 Hz hardware delay keeps the checked multiplier after rounding");
	check(!display_frame_delay_ms(UINT32_MAX,true,&delay)&&delay==3,
		"hardware delay multiplication remains bounded at maximum rate");
	rate_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.source=DISPLAY_FRAME_TE;
	f->display.display.frame_clock->state.rate_millihz=0;
	f->listener.pending=false;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,rate_flags);
	check(display_frame_request(&f->listener,before.generation,22,0)==EAGAIN&&
		!f->listener.pending,
		"a zero-rate hardware source rejects a request without pending state");
	rate_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.source=DISPLAY_FRAME_NONE;
	f->display.display.frame_clock->state.rate_millihz=60000;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,rate_flags);
	rate_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.rate_millihz=60000;
	f->listener.pending=false;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,rate_flags);
	check(!display_frame_request(&f->listener,before.generation,17,0),"one-shot frame demand accepted");
	display_frame_done(&f->dev,display_frame_now_ns(),0);
	flush_work(&f->display.display.frame_clock->work);
	check(!f->grants&&f->done==1&&!display_frame_get(&f->dev,&after)&&
		after.sequence==before.sequence&&after.done_count==1,"transfer done does not create a TE opportunity");
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	check(f->grants==1&&f->cookie==17&&f->state.source==DISPLAY_FRAME_TE&&f->state.done_count==1,
		"TE grants one frame without inventing another consumption completion");
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	check(f->grants==1,"timing observers do not redraw without demand");
	check(!display_frame_request(&f->listener,before.generation,18,0)&&
		!display_frame_request(&f->listener,before.generation,19,0),"new demand replaces an unserved cookie");
	display_frame_tick(&f->dev,DISPLAY_FRAME_VBLANK,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	check(f->grants==2&&f->cookie==19&&f->state.source==DISPLAY_FRAME_VBLANK,
		"coalesced demand uses the latest cookie and actual source");
	check(!display_frame_request(&f->listener,before.generation,20,0),"cancel fixture demand");
	display_frame_cancel(&f->listener,20);
	display_frame_tick(&f->dev,DISPLAY_FRAME_VBLANK,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	check(f->grants==2,"canceled demand does not render");
	f->lost=0;
	f->display.display.screen.flush_complete(&f->display.display.screen,EBUSY);
	f->display.display.screen.flush_complete(&f->display.display.screen,EAGAIN);
	flush_work(&f->display.display.frame_clock->work);
	check(!f->lost&&!display_frame_get(&f->dev,&after)&&!after.error,
		"a refused flush leaves the frame clock without an error");
	check(!display_mode_set(&f->dev,1),"fake mode switches through the legacy synchronous API");
	flush_work(&f->display.display.frame_clock->work);
	check(!display_frame_get(&f->dev,&after)&&after.generation!=before.generation&&
		after.rate_millihz==120000&&f->changed==1,"mode change invalidates predictions and publishes the new budget");
	check(display_frame_request(&f->listener,before.generation,21,0)==ESTALE,
		"old generation demand is rejected");
	display_frame_done(&f->dev,display_frame_now_ns(),EIO);
	flush_work(&f->display.display.frame_clock->work);
	check(f->lost==1&&f->state.error==EIO,"consumption error remains observable without a fake frame");
	uintn_t rollback_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.timestamp_ns=0;
	f->display.display.frame_clock->state.source=DISPLAY_FRAME_TE;
	f->display.display.frame_clock->state.error=0;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,rollback_flags);
	check(!display_frame_request(&f->listener,after.generation,22,0),
		"a hardware clock arms a frame before TimingLost");
	check(flush_delayed_work(&f->display.display.frame_clock->fallback),
		"a missing hardware pulse reports TimingLost");
	flush_work(&f->display.display.frame_clock->work);
	check(!display_frame_get(&f->dev,&after)&&after.error==ETIMEDOUT&&f->lost>=2,
		"TimingLost exposes the hardware timeout");
	unsigned recovered_grants=f->grants;
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	check(!display_frame_get(&f->dev,&after)&&after.error==0,
		"a normal TE clears TimingLost after the clock recovers");
	check(f->grants==recovered_grants,
		"TimingLost recovery does not grant the stale pending frame");
	check(!display_frame_request(&f->listener,after.generation,23,0),
		"recovered timing accepts a new frame request");
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	check(f->grants==recovered_grants+1&&f->cookie==23,
		"a recovered clock grants the next pending frame");
	uintn_t flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.sequence=UINT64_MAX;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,flags);
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	flush_work(&f->display.display.frame_clock->work);
	check(!display_frame_get(&f->dev,&before)&&before.sequence==1&&before.generation!=after.generation,
		"counter wrap creates a new generation instead of signed sequence comparisons");
	rollback_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.timestamp_ns=UINT64_MAX-1;
	f->display.display.frame_clock->state.source=DISPLAY_FRAME_TE;
	f->display.display.frame_clock->state.error=0;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,rollback_flags);
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,UINT64_MAX-2);
	flush_work(&f->display.display.frame_clock->work);
	check(!display_frame_get(&f->dev,&after)&&after.error==ERANGE,
		"a clock rollback reports ERANGE instead of publishing a backwards timestamp");
	rollback_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.timestamp_ns=0;
	f->display.display.frame_clock->state.source=DISPLAY_FRAME_NONE;
	f->display.display.frame_clock->state.error=0;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,rollback_flags);
	#ifdef VGPU_PRESENT_WORKER_TEST
	provider=(virtio_gpu_output){.dev=&f->dev};
	{
		uint32_t compose[4]={0xA5A5A5A5U,0x5A5A5A5AU,0x11223344U,0x55667788U};
		uint32_t transfer[4]={0};
		device provider_dev={.driver=&display_test_driver.driver};
		area dirty={{0,0},{2,2}};
		provider=(virtio_gpu_output){
			.dev=&provider_dev,.gpu=(virtio_gpu_device*)1,
			.buffer=transfer,.compose=compose,.buffer_size=sizeof(transfer),
			.mode=(display_mode){.width=2,.height=2,.stride=8,.buffer_length=sizeof(transfer),
				.format=FORMAT_BGRA8888},
			.resource_ready=true,.present_lock=spinlock_initiator,
			.present_wait=wait_queue_initiator("frame-provider"),
			.test_present=frame_test_present,
		};
		provider_dev.data=&provider;
		r=display_device_init_private(
			&provider.display,&provider_dev,transfer,sizeof(transfer),
			&provider.mode,1,0
		);
		frame_provider_flushes=0;
		frame_provider_interleave=true;
		check(!r,"provider flush fixture registers a display output");
		check(!r&&display_commit_begin(&provider_dev,702,9)==0,
			"provider flush captures Present token before worker submission");
		check(!r&&vgpu_test_flush_worker(&provider,&dirty)==EIO&&
			frame_provider_flushes==1&&transfer[0]==compose[0]&&
			display_commit_take(&provider_dev,&(display_commit){
				.cookie=703,.generation=10,.valid=true
			}),
			"real display flush keeps an interleaved provider completion on Present B");
		frame_provider_interleave=false;
		display_test_release(&provider.display);
	}
	#else
	{
		display_commit zero={0};
		/* f519 has no worker test hook; exercise its public completion path. */
		check(display_commit_begin(&f->dev,702,9)==0&&
			display_commit_cancel(&f->dev,702,9)&&
			display_commit_begin(&f->dev,703,10)==0&&
			!display_commit_take(&f->dev,&zero),
			"display completion rejects a zero token for a pending Present");
		display_commit_cancel(&f->dev,703,10);
	}
	#endif
#ifdef VGPU_PRESENT_WORKER_TEST
	provider=(virtio_gpu_output){.dev=&f->dev};
	batch_a=(vgpu_present_batch){
		.commit={.cookie=700,.generation=7,.valid=true},.commit_valid=true,
	};
	batch_b=(vgpu_present_batch){
		.commit={.cookie=701,.generation=8,.valid=true},.commit_valid=true,
	};
	check(display_commit_begin(&f->dev,700,7)==0,
		"provider batch reserves Present A's completion token");
	check(display_commit_cancel(&f->dev,700,7)&&
		!vgpu_complete_batch(&provider,&batch_a,0),
		"canceling Present A prevents its provider worker from completing a later token");
	check(display_commit_begin(&f->dev,701,8)==0&&
		!display_commit_take(&f->dev,&(display_commit){0})&&
		!vgpu_complete_batch(&provider,&batch_a,0)&&
		vgpu_complete_batch(&provider,&batch_b,0),
		"generic commit completion cannot consume an interleaved provider batch");
#else
	{
		display_commit zero={0};
		check(display_commit_begin(&f->dev,700,7)==0&&
			display_commit_cancel(&f->dev,700,7)&&
			display_commit_begin(&f->dev,701,8)==0&&
			!display_commit_take(&f->dev,&zero),
			"canceled Present A cannot let a zero-token completion consume Present B");
		display_commit_cancel(&f->dev,701,8);
		zero=(display_commit){0};
		check(display_commit_begin(&f->dev,702,9)==0&&
			display_commit_cancel(&f->dev,702,9)&&
			display_commit_begin(&f->dev,703,10)==0&&
			!display_commit_take(&f->dev,&zero),
			"generic completion cannot consume an interleaved Present with no token");
		display_commit_cancel(&f->dev,703,10);
	}
#endif
	display_frame_unlisten(&f->listener);
	check(!f->listener.clock,"unsubscribe drains callback lifetime");
	check(!display_device_unregister(&f->display.display),"frame clock tears down with the fake output");
	free(f);
}

static int frame_test_call_values_signed(ipcbus_kconn*conn,const char*path,const char*method,
		int64_t client,int64_t generation,int64_t cookie,int64_t earliest,
		void*reply,size_t capacity,size_t*length,int*status);

static int frame_test_call(ipcbus_kconn*conn,const char*path,const char*method,
	uint64_t client,uint64_t generation,void*reply,size_t capacity,size_t*length,int*status){
	return frame_test_call_values_signed(conn,path,method,(int64_t)client,(int64_t)generation,
		77,0,reply,capacity,length,status);
}

static int frame_test_call_values_signed(ipcbus_kconn*conn,const char*path,const char*method,
		int64_t client,int64_t generation,int64_t cookie,int64_t earliest,
		void*reply,size_t capacity,size_t*length,int*status){
	uint64_t storage[128];
	ipcbus_writer w;
	const void*data;
	size_t size;
	ipcbus_writer_init(&w,storage,sizeof(storage));
	ipcbus_write_map_begin(&w);
#define NUMBER(_key,_value) do{ipcbus_write_key(&w,_key);ipcbus_write_int(&w,(int64_t)(_value));}while(0)
	NUMBER("client",client);
	NUMBER("generation",generation);
	NUMBER("cookie",cookie);
	NUMBER("earliest_ns",earliest);
#undef NUMBER
	ipcbus_write_map_end(&w);
	int r=ipcbus_writer_finish(&w,&data,&size);
	if(!r)r=selftest_wait_call(conn,path,method,data,size,reply,capacity,length,status,0);
	ipcbus_writer_fini(&w);
	return r;
}

static bool frame_test_irq(unsigned irq,void*private){
	frame_fixture*f=private;
	(void)irq;
	uintn_t flags=spinlock_lock_irqsave(&f->pipeline_lock);
	f->irq_seen=cpu_get_current()->irq_frame&&!irq_enabled();
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	display_frame_done(&f->dev,display_frame_now_ns(),0);
	spinlock_unlock_irqrestore(&f->pipeline_lock,flags);
	return true;
}

static bool frame_test_raise(irq_domain*domain){
	cpu_context frame={0};
	uintn_t flags=irq_save();
	cpu*c=cpu_get_current();
	cpu_context*outer=c->irq_frame;
	c->irq_frame=&frame;
	bool handled=irq_dispatch_domain(domain,0,0);
	c->irq_frame=outer;
	irq_restore(flags);
	return handled;
}

static __attribute__((noinline)) void frame_test_irq_delivery(frame_fixture*f,ipcbus_kconn*conn){
	enum{FRAME_QUEUE_SENDS=400,FRAME_BATCH=16};
	irq_chip chip={.name="display-frame-test"};
	irq_domain*domain=irq_domain_create("display-frame-test",f,0,1,&chip,NULL,f,NULL,0);
	unsigned irq=IRQ_SPURIOUS;
	bool registered=false;
	check(domain!=NULL,"create frame IRQ test domain");
	if(!domain)return;
	int r=irq_domain_create_mapping(domain,0,IRQ_TYPE_LEVEL_HIGH,&irq);
	if(!r){r=irq_register(irq,frame_test_irq,f,"display-frame-test");registered=!r;}
	check(!r,"register frame pulse IRQ action");
	if(r)goto out;
	irq_enable(irq);
	spinlock_init(&f->pipeline_lock);
	completion_init(&f->entered,"frame-slow-entered");
	completion_init(&f->release,"frame-slow-release");
	f->listener.notify=frame_test_event,f->listener.private=f;
	check(!display_frame_listen(&f->dev,&f->listener),"attach slow frame callback");
	f->slow=true;
	check(frame_test_raise(domain)&&f->irq_seen,"tick and done return from IRQ holding the pipeline lock");
	check(!selftest_wait_completion(&f->entered),"slow callback begins on a worker");
	unsigned calls=f->done+f->grants;
	check(frame_test_raise(domain)&&calls==f->done+f->grants,
		"second IRQ completes while callback sleeps without inline delivery");
	complete(&f->release);
	flush_work(&f->display.display.frame_clock->work);
	f->slow=false;
	check(!f->unsafe,"callback executes outside IRQ and atomic context");
	display_frame_unlisten(&f->listener);
	for(unsigned i=0;i<FRAME_QUEUE_SENDS;i++){
		(void)frame_test_raise(domain);
		flush_work(&f->display.display.frame_clock->work);
	}
	size_t events=0,lost_count=0;
	struct ipcbus_recv_ent entries[FRAME_BATCH];
	uint32_t releases[FRAME_BATCH];
	size_t count=0;
	for(;;){
		r=ipcbus_kconn_recv(conn,NULL,0,entries,FRAME_BATCH,0,&count);
		if(r||!count)break;
		size_t nrelease=0;
		for(size_t i=0;i<count;i++){
			if(entries[i].type==IPCBUS_MSG_EVENT)events++;
			if(entries[i].type==IPCBUS_MSG_LOST)lost_count+=(size_t)entries[i].arg;
			if(entries[i].handle)releases[nrelease++]=entries[i].handle;
		}
		if(nrelease)(void)ipcbus_kconn_recv(conn,releases,nrelease,NULL,0,0,&count);
	}
	check(r==EAGAIN&&events&&lost_count&&events+lost_count>=FRAME_QUEUE_SENDS,
		"non-reading display subscriber reports loss while IRQ and worker keep progressing");
	display_frame_state state;
	check(!display_frame_get(&f->dev,&state),"snapshot remains available after channel loss");
	f->listener.notify=frame_test_event,f->listener.private=f;
	check(!display_frame_listen(&f->dev,&f->listener)&&
		!display_frame_request(&f->listener,state.generation,99,0),"arm missing hardware timing timeout");
	uintn_t flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.timestamp_ns=0;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,flags);
	mod_delayed_work(system_wq,&f->display.display.frame_clock->fallback,1);
	selftest_wait_loop_state("display frame fallback reports its error",
		"error=%d generation=%llu",state.error,(unsigned long long)state.generation){
		if(display_frame_get(&f->dev,&state)||state.error)break;
		task_msleep(1);
	}
	flush_work(&f->display.display.frame_clock->work);
	check(state.error==ETIMEDOUT&&f->lost&&
		display_frame_request(&f->listener,state.generation,100,0)==ETIMEDOUT,
		"missing hardware pulses report timeout without fabricating a grant");
	display_frame_unlisten(&f->listener);
out:
	if(registered){irq_disable(irq);(void)irq_unregister_handler(irq,frame_test_irq,f);}
	if(irq!=IRQ_SPURIOUS)(void)irq_domain_dispose_mapping(irq);
	(void)irq_domain_remove(domain);
}

typedef struct frame_race{
	ipcbus_kconn*conn;
	char path[96];
	uint64_t client,generation;
	completion go,ready;
	unsigned failures,opens,requests,closes;
	bool loss;
}frame_race;

static bool frame_race_status(int r,int status){
	return !r?(!status||status==-ENODEV||status==-ENOENT||status==-ECONNRESET):
		r==ENODEV||r==ENOENT||r==ECONNRESET;
}

static int frame_race_worker(void*private){
	frame_race*race=private;
	uint64_t reply[256];
	size_t length;
	int status=0,r;
	complete(&race->ready);
	(void)wait_for_completion(&race->go);
	if(race->loss){ipcbus_kconn_destroy(race->conn);return 0;}
	r=frame_test_call(race->conn,race->path,"RequestFrame",race->client,race->generation,
		reply,sizeof(reply),&length,&status);
	if(!frame_race_status(r,status))race->failures++;
	else race->requests++;
	r=frame_test_call(race->conn,race->path,"Close",race->client,race->generation,
		reply,sizeof(reply),&length,&status);
	if(!frame_race_status(r,status))race->failures++;
	else race->closes++;
	for(unsigned i=0;i<8;i++){
		ipcbus_kconn*conn=NULL;
		if (ipcbus_kconn_create_window(IPCBUS_POOL_MIN, &conn)) {
			race->failures++;
			break;
		}
		r=frame_test_call(conn,race->path,"Open",0,0,reply,sizeof(reply),&length,&status);
		if(!frame_race_status(r,status))race->failures++;
		else race->opens++;
		ipcbus_kconn_destroy(conn);
	}
	return 0;
}

static task*frame_race_start(frame_race*race){
	completion_init(&race->go,"frame-race-go");
	completion_init(&race->ready,"frame-race-ready");
	task*worker=task_create_kernel_ex("frame-client-race",frame_race_worker,race,TASK_PRIORITY_DEFAULT,false);
	if(worker&&task_start(worker)){task_free(worker);worker=NULL;}
	return worker;
}

void test_display_frame_unplug(void){
	unsigned completed=0;
	for(unsigned round=0;round<24;round++){
		frame_fixture*f=zalloc(sizeof(*f));
		ipcbus_kconn*conn=NULL;
		ipcbus_ksub*sub=NULL;
		task*workers[2]={0};
		frame_race race[2]={0};
		display_record record;
		uint64_t*reply=NULL;
		size_t length=0;
		int status=0,r;
		bool registered=false;
		if(!f){check(false,"allocate hot-unplug race output");break;}
		if(!(reply=malloc(256*sizeof(*reply)))){r=ENOMEM;goto cleanup;}
		f->dev=(device){.driver=&display_test_driver.driver,.data=&f->display};
		f->display.modes[0]=(display_mode){.id=0,.width=2,.height=2,.stride=8,
			.format=FORMAT_BGRA8888,.refresh_millihz=60000};
		r=display_device_init(&f->display.display,&f->dev,f->pixels,sizeof(f->pixels),f->display.modes,1,0);
		if(r)goto cleanup;
		registered=true;
		r=display_endpoint_record_get(f->display.display.endpoint,&record);
		snprintf(race[0].path,sizeof(race[0].path),"/kernel/display/output%llu",(unsigned long long)record.id);
		if (!r)
			r = ipcbus_kconn_create_window(IPCBUS_POOL_MIN, &conn);
		/* The subscription pins the connection until both racing users join. */
		if(!r)r=ipcbus_kconn_subscribe(conn,race[0].path,"events",1,&sub);
		if(!r)r=frame_test_call(conn,race[0].path,"Open",0,0,reply,256*sizeof(*reply),&length,&status);
		int64_t client=0,generation=0;
		ipcbus_view value=ipcbus_view_root(reply,length,NULL);
		if(!r&&(status||!ipcbus_view_int(ipcbus_view_get(value,"client"),&client)||
			!ipcbus_view_int(ipcbus_view_get(value,"generation"),&generation)))r=EIO;
		if(r)goto cleanup;
		race[0].conn=conn,race[0].client=(uint64_t)client,race[0].generation=(uint64_t)generation;
		r=frame_test_call(conn,race[0].path,"RequestFrame",(uint64_t)client,(uint64_t)generation,
			reply,256*sizeof(*reply),&length,&status);
		if(r||status){r=r?:EIO;goto cleanup;}
		display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
		display_frame_done(&f->dev,display_frame_now_ns(),0);
		race[1]=race[0],race[1].loss=true;
		for(unsigned i=0;i<2;i++){
			workers[i]=frame_race_start(&race[i]);
			if(!workers[i]||selftest_wait_completion(&race[i].ready)){r=EIO;break;}
		}
		for(unsigned i=0;i<2;i++)if(workers[i])complete(&race[i].go);
		if(round&1U)task_yield();
		r=display_device_unregister(&f->display.display)?:r;
		registered=f->display.display.registered;
cleanup:
		for(unsigned i=0;i<2;i++)if(workers[i]){
			complete(&race[i].go);
			int joined;
			do{joined=task_join(workers[i],NULL);}while(joined==EINTR);
			if(joined)r=joined;
		}
		if(!workers[1])ipcbus_kconn_destroy(conn);
		ipcbus_ksub_destroy(sub);
		if(registered)(void)display_device_unregister(&f->display.display);
		if(!r&&!race[0].failures&&race[0].opens==8&&race[0].requests&&race[0].closes&&
			!f->display.display.frame_clock&&!f->display.display.endpoint)completed++;
		else check(false,"hot-unplug drains request close bus-loss and open racers");
		memset(f,0xa5,sizeof(*f));
		free(f);
		free(reply);
	}
	check(completed==24,"repeated hot-unplug drains every client and callback before freeing output");
}

void test_display_frame_bus(void){
	frame_fixture*f=zalloc(sizeof(*f));
	ipcbus_kconn*conn=NULL,*foreign=NULL;
	ipcbus_ksub*subscription=NULL;
	static display_record record;
	uint64_t reply[256];
	char path[96];
	size_t length=0,count=0;
	int r,status=0;
	int64_t client=0,generation=0;
	check(f!=NULL,"frame bus fixture allocation");
	if(!f)return;
	memzero(&record,sizeof(record));
	f->dev=(device){.driver=&display_test_driver.driver,.data=&f->display};
	f->display.modes[0]=(display_mode){.id=0,.width=2,.height=2,.stride=8,
		.format=FORMAT_BGRA8888,.refresh_millihz=60000};
	r=display_device_init(&f->display.display,&f->dev,f->pixels,sizeof(f->pixels),f->display.modes,1,0);
	check(!r,"public fake output publishes its display bus object");
	if(r){free(f);return;}
	r=display_endpoint_record_get(f->display.display.endpoint,&record);
	snprintf(path,sizeof(path),"/kernel/display/output%llu",(unsigned long long)record.id);
	if (!r)
		r = ipcbus_kconn_create_window(IPCBUS_POOL_MIN, &conn);
	if (!r)
		r = ipcbus_kconn_create_window(65536, &foreign);
	if(!r)r=ipcbus_kconn_subscribe(conn,path,"events",1,&subscription);
	check(!r,"frame event channel uses the ipcbus transport");
	if(r)goto out;
	r=frame_test_call(conn,path,"Open",0,0,reply,sizeof(reply),&length,&status);
	ipcbus_view value=ipcbus_view_root(reply,length,NULL);
	check(!r&&!status&&ipcbus_view_int(ipcbus_view_get(value,"client"),&client)&&
		ipcbus_view_int(ipcbus_view_get(value,"generation"),&generation),"Open returns scoped client and generation");
	if(r||status)goto out;
	r=frame_test_call(foreign,path,"GetState",(uint64_t)client,(uint64_t)generation,
		reply,sizeof(reply),&length,&status);
	check(!r&&status==-ENOENT,"another bus cannot use a frame client handle");
	r=frame_test_call(conn,path,"GetState",(uint64_t)client,(uint64_t)generation,
		reply,sizeof(reply),&length,&status);
	value=ipcbus_view_root(reply,length,NULL);
	int64_t rate=0;
	check(!r&&!status&&ipcbus_view_int(ipcbus_view_get(value,"current_rate"),&rate)&&rate==60000,
		"GetState exposes actual fixed rate through ipcbus");
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
	r=frame_test_call(conn,path,"RequestFrame",(uint64_t)client,(uint64_t)generation,
		reply,sizeof(reply),&length,&status);
	check(!r&&!status,"RequestFrame accepts demand on its own bus");
	bool cookies_ok=true;
	r=frame_test_call_values_signed(conn,path,"RequestFrame",client,generation,0,0,
		reply,sizeof(reply),&length,&status);
	cookies_ok&=!r&&status==-EINVAL;
	check(cookies_ok,"RequestFrame rejects a zero cookie");
	r=frame_test_call_values_signed(conn,path,"RequestFrame",client,generation,-1,0,
		reply,sizeof(reply),&length,&status);
	cookies_ok&=!r&&status==-EINVAL;
	check(!r&&status==-EINVAL,"RequestFrame rejects a negative cookie");
	if(cookies_ok){
		r=frame_test_call_values_signed(conn,path,"CancelFrame",client,generation,0,0,
			reply,sizeof(reply),&length,&status);
		cookies_ok&=!r&&status==-EINVAL;
		check(!r&&status==-EINVAL,"CancelFrame rejects a zero cookie");
		r=frame_test_call_values_signed(conn,path,"CancelFrame",client,generation,-1,0,
			reply,sizeof(reply),&length,&status);
		cookies_ok&=!r&&status==-EINVAL;
		check(!r&&status==-EINVAL,"CancelFrame rejects a negative cookie");
	}else{
		check(false,"CancelFrame rejects a zero cookie");
		check(false,"CancelFrame rejects a negative cookie");
	}
	struct ipcbus_recv_ent ent;
	if(cookies_ok){
		display_frame_tick(&f->dev,DISPLAY_FRAME_TE,display_frame_now_ns());
		flush_work(&f->display.display.frame_clock->work);
	}else{
		(void)frame_test_call_values_signed(conn,path,"CancelFrame",client,generation,77,0,
			reply,sizeof(reply),&length,&status);
	}
	if(cookies_ok){
		for(unsigned i=0;i<4;i++){
			r=selftest_wait_recv(conn,NULL,0,&ent,1,&count);
			if(r||!count||ent.type==IPCBUS_MSG_EVENT)break;
			uint32_t release=ent.handle;
			(void)ipcbus_kconn_recv(conn,&release,1,NULL,0,0,&count);
		}
		check(!r&&count==1&&ent.type==IPCBUS_MSG_EVENT,"TE scheduling grant reaches the events channel");
		if(!r&&count){
			value=ipcbus_kconn_value(conn,&ent);
			int64_t cookie=0;
			check(ipcbus_view_int(ipcbus_view_get(value,"cookie"),&cookie)&&cookie==77,
				"event preserves its one-shot demand cookie");
			uint32_t release=ent.handle;
			(void)ipcbus_kconn_recv(conn,&release,1,NULL,0,0,&count);
		}
	}
	r=frame_test_call(conn,path,"GetState",(uint64_t)client,(uint64_t)generation,
		reply,sizeof(reply),&length,&status);
	value=ipcbus_view_root(reply,length,NULL);
	if(!r&&!status)ipcbus_view_int(ipcbus_view_get(value,"generation"),&generation);
	check(!r&&!status,"GetState provides a generation for timestamp ceiling checks");
	r=frame_test_call(conn,path,"RequestFrame",(uint64_t)client,(uint64_t)generation,
		reply,sizeof(reply),&length,&status);
	check(!r&&!status,"timestamp ceiling fixture queues a frame request");
	uintn_t ceiling_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.timestamp_ns=UINT64_MAX-1;
	f->display.display.frame_clock->state.source=DISPLAY_FRAME_TE;
	f->display.display.frame_clock->state.error=0;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,ceiling_flags);
	display_frame_done(&f->dev,UINT64_MAX,0);
	ceiling_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.timestamp_ns=UINT64_MAX;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,ceiling_flags);
	flush_work(&f->display.display.frame_clock->work);
	display_frame_state ceiling_state;
	check(!display_frame_get(&f->dev,&ceiling_state)&&!ceiling_state.error&&
		ceiling_state.timestamp_ns==UINT64_MAX,
		"frame source reaches the timestamp ceiling without losing timing");
	count=0;
	for(unsigned i=0;i<8;i++){
		r=selftest_wait_recv(conn,NULL,0,&ent,1,&count);
		if(r||!count||ent.type==IPCBUS_MSG_EVENT)break;
		uint32_t release=ent.handle;
		(void)ipcbus_kconn_recv(conn,&release,1,NULL,0,0,&count);
	}
	check(!r&&count&&ent.type==IPCBUS_MSG_EVENT,
		"timestamp ceiling grant reaches the events channel");
	if(!r&&count&&ent.type==IPCBUS_MSG_EVENT){
		value=ipcbus_kconn_value(conn,&ent);
		int64_t target=0;
		check(ipcbus_view_int(ipcbus_view_get(value,"target_ns"),&target)&&
			target==INT64_MAX,
			"frame event clamps target time at the timestamp ceiling");
		uint32_t release=ent.handle;
		(void)ipcbus_kconn_recv(conn,&release,1,NULL,0,0,&count);
	}
	ceiling_flags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
	f->display.display.frame_clock->state.timestamp_ns=UINT64_MAX;
	f->display.display.frame_clock->state.source=DISPLAY_FRAME_TE;
	f->display.display.frame_clock->state.error=0;
	spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,ceiling_flags);
	display_frame_tick(&f->dev,DISPLAY_FRAME_TE,UINT64_MAX);
	flush_work(&f->display.display.frame_clock->work);
	check(!display_frame_get(&f->dev,&ceiling_state)&&ceiling_state.error==ERANGE,
		"frame source rollback after UINT64_MAX is rejected");
	{
		display_frame_stats stats;
		uint64_t now=display_frame_now_ns();
		uint64_t base=now>200000000ULL?now-200000000ULL:1000000ULL;
		uintn_t sflags=spinlock_lock_irqsave(&f->display.display.frame_clock->lock);
		f->display.display.frame_clock->done_head=0;
		f->display.display.frame_clock->done_samples=0;
		f->display.display.frame_clock->state.rate_millihz=60000;
		spinlock_unlock_irqrestore(&f->display.display.frame_clock->lock,sflags);
		check(!display_frame_stats_get(&f->dev,&stats)&&stats.fps_millihz==0&&!stats.window_frames,
			"frame stats reports 0 FPS when idle");
		for(unsigned i=0;i<10;i++)
			display_frame_done(&f->dev,base+(uint64_t)i*16666667ULL,0);
		display_frame_done(&f->dev,base+9ULL*16666667ULL+40000000ULL,0);
		check(!display_frame_stats_get(&f->dev,&stats)&&stats.window_frames==11&&
			stats.fps_millihz>=40000&&stats.fps_millihz<=65000&&
			stats.max_frame_ns>=39000000ULL&&stats.jank_frames==1,
			"frame stats tracks rolling FPS, max frame time, and jank count");
	}
	frame_test_irq_delivery(f,conn);
out:
	ipcbus_ksub_destroy(subscription);
	ipcbus_kconn_destroy(conn);
	ipcbus_kconn_destroy(foreign);
	check(!display_device_unregister(&f->display.display),"bus disconnect and hotplug drain their listener lifetime");
	free(f);
}
