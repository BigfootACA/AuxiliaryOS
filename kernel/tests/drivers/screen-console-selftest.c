/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "screen-console-test"
#include<kernel/tests/selftest.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/cpu.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/handoff.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serial.h>
#include<kernel/interaction/display/display.h>
#include"../../drivers/base/bus-private.h"
#include"../../drivers/serial/screen-private.h"
#include"../../kernel/log/log-private.h"
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>

typedef struct screen_console_test{
	display_device display;
	device parent;
	display_mode mode;
	completion flushed;
	completion stalled,release;
	bool atomic;
	bool stall;
	unsigned captured;
	uint32_t pixels[320*240];
}screen_console_test;

#ifdef CONFIG_FULL_SELFTEST
typedef struct screen_hook_test{
	device*console,*drain_target,*drain_other;
	completion drain_entered,drain_release,drain_remove_done;
	completion drain_race_started,drain_race_finished;
	void*drain_data;
	unsigned drain_invalid,drain_target_calls,drain_other_calls;
	uint32_t drain_selection;
	bool drain_race_stop,drain_blocking;
}screen_hook_test;

static void screen_hook_drain_hook(device*dev,void*arg){
	screen_hook_test*t=arg;
	if(!arg||!t->drain_data){__atomic_add_fetch(&t->drain_invalid,1,__ATOMIC_RELAXED);return;}
	if(dev==t->drain_other){__atomic_add_fetch(&t->drain_other_calls,1,__ATOMIC_RELAXED);return;}
	if(dev!=t->drain_target){__atomic_add_fetch(&t->drain_invalid,1,__ATOMIC_RELAXED);return;}
	uint32_t expected=0;
	if(!__atomic_compare_exchange_n(&t->drain_selection,&expected,1,false,
		__ATOMIC_ACQ_REL,__ATOMIC_RELAXED))return;
	__atomic_add_fetch(&t->drain_target_calls,1,__ATOMIC_RELAXED);
	if(t->drain_blocking){
		complete(&t->drain_entered);
		(void)wait_for_completion(&t->drain_release);
	}
}
static int screen_hook_drain_worker(void*arg){
	screen_hook_test*t=arg;
	complete(&t->drain_race_started);
	while(!__atomic_load_n(&t->drain_race_stop,__ATOMIC_ACQUIRE)){
		(void)serial_call_drain(t->drain_other);
		(void)serial_call_drain(t->drain_target);
		(void)serial_call_drain(t->drain_other);
		task_yield();
	}
	complete(&t->drain_race_finished);
	return 0;
}
static int screen_hook_remove_worker(void*arg){
	screen_hook_test*t=arg;
	serial_drain_test_remove_hook();
	complete(&t->drain_remove_done);
	return 0;
}
static log_backend**screen_hook_replay_slot(device*dev){
	static log_backend*slot;
	(void)dev;
	return &slot;
}
static int screen_hook_drain(device*dev){
	(void)dev;
	return 0;
}
static int screen_drain_hook_selftest(void){
	serial_driver driver={
		.driver={.id="screen-drain-hook-test",.name="Drain hook fixture",
			.type=DRIVER_SERIAL},
		.log_replay_slot=screen_hook_replay_slot,
		.tx_drain=screen_hook_drain,
	};
	device*target=zalloc(sizeof(*target)),*other=zalloc(sizeof(*other));
	screen_hook_test t={.drain_target=target,.drain_other=other,.drain_data=&t};
	const serial_drain_test_hook hook={.callback=screen_hook_drain_hook,
		.data=&t,.target=target};
	task*worker=NULL,*remover=NULL;
	unsigned passed=0,failed=0;
	int r=0;
	#define hook_check(c,m) do{if(c)passed++;else{failed++;log_error("FAIL: %s",m);}}while(0)
	if(!target||!other){r=ENOMEM;goto out;}
	*target=(device){.driver=&driver.driver,.data=&t,.status=DEVICE_STARTED};
	*other=(device){.driver=&driver.driver,.data=&t,.status=DEVICE_STARTED};
	completion_init(&t.drain_race_started,"drain-hook-started");
	completion_init(&t.drain_race_finished,"drain-hook-finished");
	completion_init(&t.drain_entered,"drain-hook-entered");
	completion_init(&t.drain_release,"drain-hook-release");
	completion_init(&t.drain_remove_done,"drain-hook-remove-done");
	worker=task_create_kernel_ex("screen-drain-hook",screen_hook_drain_worker,&t,
		TASK_PRIORITY_DEFAULT,false);
	if(!worker){r=ENOMEM;goto out;}
	if((r=task_start(worker))){task_free(worker);worker=NULL;goto out;}
	hook_check(!wait_for_completion_timeout(&t.drain_race_started,5000),
		"concurrent drain calls start");
	t.drain_blocking=true;
	serial_drain_test_set_hook(&hook);
	hook_check(!wait_for_completion_timeout(&t.drain_entered,5000),
		"active target hook reaches its lifetime rendezvous");
	remover=task_create_kernel_ex("screen-drain-hook-remove",screen_hook_remove_worker,
		&t,TASK_PRIORITY_DEFAULT,false);
	if(!remover){r=ENOMEM;goto out;}
	if((r=task_start(remover))){task_free(remover);remover=NULL;goto out;}
	hook_check(wait_for_completion_timeout(&t.drain_remove_done,1),
		"hook removal waits for the active callback");
	complete(&t.drain_release);
	hook_check(!wait_for_completion_timeout(&t.drain_remove_done,5000),
		"hook removal completes after callback quiescence");
	hook_check(!task_join(remover,NULL),"join hook remover");
	remover=NULL;
	t.drain_blocking=false;
	for(unsigned round=0;round<32;round++){
		unsigned before_target=__atomic_load_n(&t.drain_target_calls,__ATOMIC_ACQUIRE);
		unsigned before_other=__atomic_load_n(&t.drain_other_calls,__ATOMIC_ACQUIRE);
		unsigned before_invalid=__atomic_load_n(&t.drain_invalid,__ATOMIC_ACQUIRE);
		uint64_t deadline=timer_read_milliseconds()+1000;
		__atomic_store_n(&t.drain_selection,0,__ATOMIC_RELEASE);
		serial_drain_test_set_hook(&hook);
		while(__atomic_load_n(&t.drain_target_calls,__ATOMIC_ACQUIRE)==before_target &&
			timer_read_milliseconds()<deadline)task_yield();
		serial_drain_test_remove_hook();
		(void)serial_call_drain(target);
		hook_check(__atomic_load_n(&t.drain_target_calls,__ATOMIC_ACQUIRE)==before_target+1,
			"removed hook is not called after its registration clears");
		hook_check(__atomic_load_n(&t.drain_invalid,__ATOMIC_ACQUIRE)==before_invalid,
			"every round preserves immutable hook data");
		hook_check(__atomic_load_n(&t.drain_other_calls,__ATOMIC_ACQUIRE)==before_other,
			"every round excludes the non-target device");
	}
	__atomic_store_n(&t.drain_race_stop,true,__ATOMIC_RELEASE);
	hook_check(!wait_for_completion_timeout(&t.drain_race_finished,5000),
		"concurrent drain calls stop");
	hook_check(!task_join(worker,NULL),"join concurrent drain callers");
	worker=NULL;
	hook_check(!t.drain_invalid&&!t.drain_other_calls&&t.drain_target_calls,
		"hook dispatch keeps immutable data and target-scoped calls stable");
	hook_check(!serial_drain_test_active(),
		"removed hook is quiescent before data is reused");
out:
	__atomic_store_n(&t.drain_race_stop,true,__ATOMIC_RELEASE);
	complete_all(&t.drain_release);
	serial_drain_test_remove_hook();
	complete_all(&t.drain_race_finished);
	if(worker)(void)task_join(worker,NULL);
	if(remover)(void)task_join(remover,NULL);
	free(target);free(other);
	log_info("screen drain hook lifetime self test: %u passed, %u failed",
		passed,failed);
	return r?:failed?EIO:0;
	#undef hook_check
}
#endif

#ifdef CONFIG_FULL_SELFTEST
REGISTER_DRIVER_SELFTEST(
	screen_drain_hook,"screen-drain-hook","Drain hook lifetime races",
	screen_drain_hook_selftest,SELFTEST_DEFAULT
);
#endif
static int screen_console_flush(device*dev,const area*dirty){
	screen_console_test*f=dev->data;
	(void)dirty;
	if(!irq_enabled()||cpu_get_current()->atomic_depth)
		__atomic_store_n(&f->atomic,true,__ATOMIC_RELEASE);
	if(__atomic_load_n(&f->stall,__ATOMIC_ACQUIRE)){
		complete(&f->stalled);
		(void)wait_for_completion(&f->release);
	}
	complete(&f->flushed);
	return 0;
}

static const display_ops screen_console_ops={.flush=screen_console_flush};
static const display_driver screen_console_display={
	.driver={.id="screen-console-test-display",.name="Console test display",.type=DRIVER_DISPLAY},
	.ops=&screen_console_ops,
};

typedef struct screen_log_writer{
	task*thread;
	completion done;
	unsigned cpu;
}screen_log_writer;

static int screen_console_prints(void*arg){
	screen_log_writer*w=arg;
	char text[192];
	memset(text,'x',sizeof(text)-1);
	text[sizeof(text)-1]=0;
	w->cpu=(unsigned)cpu_get_number();
	for(unsigned i=0;i<128;i++){
		char line[256];
		snprintf(line,sizeof(line),"screen-console-test: screen-console-stress %u %u %s",
			w->cpu,i,text);
		(void)log_test_write(LOG_DEBUG,line,strlen(line));
	}
	complete(&w->done);
	return 0;
}

static int screen_console_wait_completion(completion*c,uint64_t timeout){
	uint64_t deadline=timer_read_milliseconds()+timeout;
	for(;;){
		uint64_t now=timer_read_milliseconds();
		if(now>=deadline)return ETIMEDOUT;
		int result=wait_for_completion_timeout(c,deadline-now);
		if(result!=EINTR)return result;
	}
}

static bool screen_console_capture(log_level level,const char*text,size_t length,void*arg){
	screen_console_test*f=arg;
	(void)level;(void)length;
	if(strstr(text,"screen-console-stress"))__atomic_add_fetch(&f->captured,1,__ATOMIC_RELAXED);
	return true;
}

static int screen_console_selftest(void){
	screen_console_test*f=zalloc(sizeof(*f));
	const driver*drv=driver_find_by_id("screen-vconsole");
	device*console=NULL;
	log_backend*capture=NULL;
	screen_log_writer writers[4]={0};
	unsigned passed=0,failed=0;
	unsigned started=0;
	uint64_t dropped_before;
	bool initialized=false,probed=false,logger=false;
	int r=0,cleanup;
	static const char pending[]="pending output";
	size_t pending_written,pending_length;
	uint64_t deadline,now;
	ssize_t pending_result;
	if(!f)return ENOMEM;
	#define check(c,m) do{if(c)passed++;else{failed++;log_error("FAIL: %s",m);}}while(0)
	completion_init(&f->flushed,"console-test-flush");
	completion_init(&f->stalled,"console-test-stall");
	completion_init(&f->release,"console-test-release");
	if(!drv){r=ENODEV;goto out;}
	f->parent=(device){.driver=&screen_console_display.driver,.data=f,.status=DEVICE_STARTED};
	strcpy(f->parent.id,"screen-console-test-display");
	f->mode=(display_mode){.width=320,.height=240,.stride=1280,
		.buffer_length=sizeof(f->pixels),.format=FORMAT_RGBA8888};
	r=display_device_init_private(
		&f->display,&f->parent,f->pixels,sizeof(f->pixels),&f->mode,1,0
	);
	if(r)goto out;
	initialized=true;
	if(!(console=device_create_by_driver(drv))){r=ENOMEM;goto out;}
	console->parent=&f->parent;
	strcpy(console->id,"screen-console-test");
	if((r=drv->probe(console))!=0)goto out;
	probed=true;
	console->status=DEVICE_STARTED;
	log_debug("testing console output under scheduler lock");
	sched_lock_acquire();
	ssize_t written=serial_print(console,"A");
	sched_lock_release();
	check(written==1,"accept console output with scheduler lock held and interrupts masked");
	check(!wait_for_completion_timeout(&f->flushed,3000),"render queued output in a worker");
	check(!__atomic_load_n(&f->atomic,__ATOMIC_ACQUIRE),
		"render with interrupts enabled and without serial spinlocks");
	const serial_driver*serial=(const serial_driver*)drv;
	check(serial->log_write&&serial->log_dropped,
		"console supplies bounded log output and a lost-record counter");
	check(!serial->log_write_panic_safe,
		"screen console is excluded from panic-safe log backends");
	if(!serial->log_write||!serial->log_dropped)goto out;
	__atomic_store_n(&f->stall,true,__ATOMIC_RELEASE);
	check(serial_print(console,"stall")==5,"queue a stalled display commit");
	if(!wait_for_completion_timeout(&f->stalled,3000)){
		check(true,"renderer reaches the stalled display backend");
	}else{check(false,"renderer reaches the stalled display backend");goto out;}
	/* Logging must bypass a serial writer that owns tx_lock. */
	spinlock_lock(&console->tx_lock);
	ssize_t bounded=serial->log_write(console,"bounded\n",8);
	spinlock_unlock(&console->tx_lock);
	check(bounded==8,"log write bypasses the serial transmit lock");
	dropped_before=serial->log_dropped(console);
	capture=log_register_flush_cb("screen-console-capture",LOG_DEBUG,screen_console_capture,f);
	if(!capture){r=errno?:ENOMEM;goto out;}
	if((r=serial_logger_register(console,LOG_DEBUG))!=0)goto out;
	logger=true;
	for(unsigned i=0;i<ARRAY_SIZE(cpus_virt_map)&&started<ARRAY_SIZE(writers);i++){
		if(!cpus_virt_map[i]||cpus_virt_map[i]->status!=CPU_RUNNING)continue;
		screen_log_writer*w=&writers[started];
		completion_init(&w->done,"console-test-writer");
		w->thread=task_create_kernel_ex(
			"console-log-test",screen_console_prints,w,TASK_PRIORITY_DEFAULT,false
		);
		if(!w->thread){r=errno?:ENOMEM;goto out;}
		if((r=task_bind_cpu(w->thread,(int)i))!=0||(r=task_start(w->thread))!=0){
			task_free(w->thread);w->thread=NULL;goto out;
		}
		started++;
	}
	for(unsigned i=0;i<started;i++)
		check(!screen_console_wait_completion(&writers[i].done,10000),
			"log producer finishes while display remains stalled");
	log_flush_sync();
	check(f->captured==started*128U,"synchronous capture receives every concurrent producer record");
	check(serial->log_dropped(console)==dropped_before,
		"stalled display retries retained records without counting them lost");
	log_debug("screen console concurrent writers: %u, display permanently lost records: %llu",started,
		(unsigned long long)serial->log_dropped(console));
	__atomic_store_n(&f->stall,false,__ATOMIC_RELEASE);
	completion_reinit(&f->flushed);
	complete_all(&f->release);
	check(!wait_for_completion_timeout(&f->flushed,3000),
		"renderer resumes after display progress returns");
	deadline=timer_read_milliseconds()+10000;
	for(;;){
		bounded=serial->log_write(console,"resume\n",7);
		if(bounded==7)break;
		now=timer_read_milliseconds();
		if(now>=deadline||wait_for_completion_timeout(&f->flushed,deadline-now))break;
	}
	check(bounded==7,"bounded log output resumes when queue space returns");
	pending_written=0,pending_length=sizeof(pending)-1U;
	deadline=timer_read_milliseconds()+10000;
	while(pending_written<pending_length){
		completion_reinit(&f->flushed);
		pending_result=serial_print(console,pending+pending_written);
		if(pending_result>0){pending_written+=(size_t)pending_result;continue;}
		if(pending_result<0&&errno!=EAGAIN)break;
		now=timer_read_milliseconds();
		if(now>=deadline||wait_for_completion_timeout(&f->flushed,deadline-now))break;
	}
	check(pending_written==pending_length,"queue output before removing its console");
out:
	__atomic_store_n(&f->stall,false,__ATOMIC_RELEASE);
	complete_all(&f->release);
	for(unsigned i=0;i<started;i++)
		check(!task_join(writers[i].thread,NULL),"join concurrent log producer");
	if(logger)check(!serial_logger_unregister(console),"unregister the display log backend");
	if(capture)check(!log_unregister_flush_cb(capture),"unregister synchronous capture");
	if(probed){
		cleanup=drv->remove(console);
		check(!cleanup,"join the renderer before releasing its display");
		if(cleanup)return cleanup;
	}
	if(console){free(console->data);free(console);}
	if(initialized&&(cleanup=display_device_unregister(&f->display))!=0)return cleanup;
	free(f);
	log_info("screen console self test: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
	#undef check
}

REGISTER_DRIVER_SELFTEST(
	screen_console,"screen-console","Deferred framebuffer console",
	screen_console_selftest,SELFTEST_DEFAULT
);

#define SCREEN_PANIC_COLS 40U
#define SCREEN_PANIC_ROWS 15U
#define SCREEN_PANIC_STRIDE (320U*4U+16U)

typedef struct screen_panic_test{
	screen scr;
	font*f;
	screen_panic_colors colors;
	log_backend*slot;
	uint8_t pixels[240U*SCREEN_PANIC_STRIDE] cdecl_attr(aligned(8));
	char text[SCREEN_PANIC_COLS*SCREEN_PANIC_ROWS+1U];
}screen_panic_test;

/* Match each cell against the font to get the painted text back. */
static void screen_panic_read(screen_panic_test*t,size_t bytes){
	for(size_t cell=0;cell<sizeof(t->text)-1U;cell++){
		uint8_t glyph[16]={0};
		for(size_t y=0;y<16U;y++)for(size_t x=0;x<8U;x++){
			const uint8_t*at=t->pixels+(cell/SCREEN_PANIC_COLS*16U+y)*SCREEN_PANIC_STRIDE+
				(cell%SCREEN_PANIC_COLS*8U+x)*bytes;
			if(!memcmp(at,&t->colors.white,bytes))glyph[y]|=(uint8_t)(0x80U>>x);
		}
		t->text[cell]=0x7F;
		for(char c=' ';c<=0x7E;c++){
			void*bitmap=NULL;
			if(font_direct_get_bitmap(t->f,(uint8_t)c,&bitmap)!=0||memcmp(bitmap,glyph,sizeof(glyph)))continue;
			t->text[cell]=c;
			break;
		}
	}
}

static int screen_panic_paint(screen_panic_test*t){
	uintn_t flags=irq_save();
	int r=screen_panic_draw(&t->scr,t->f,1,&t->colors,&t->slot,"unused reason");
	irq_restore(flags);
	return r;
}

static bool screen_panic_accept(log_level level,const char*text,size_t length,void*arg){
	(void)level;(void)text;(void)length;(void)arg;
	return true;
}

static void screen_panic_wake(void*arg){
	(void)arg;
}

static int screen_panic_selftest(void){
	static const color_format formats[]={FORMAT_ARGB8888,FORMAT_RGB888,FORMAT_RGB565};
	screen_panic_test*t=zalloc(sizeof(*t));
	unsigned passed=0,failed=0;
	int r=0;
	if(!t)return ENOMEM;
	#define check(c,m) do{if(c)passed++;else{failed++;log_error("FAIL: %s",m);}}while(0)
	if(!(t->f=font_new_by_id("thin-ascii"))){r=errno?:ENOMEM;goto out;}
	t->slot=NULL;
	if(!log_register_flush_cb_async("screen-panic-test",LOG_WARNING,
		screen_panic_accept,screen_panic_wake,t,&t->slot)){r=errno?:ENOMEM;goto out;}
	for(size_t i=0;i<ARRAY_SIZE(formats);i++){
		size_t bytes=color_format_bits(formats[i])/8U;
		bool padding=true;
		memset(t->pixels,0x5A,sizeof(t->pixels));
		if((r=screen_init(&t->scr,t->pixels,sizeof(t->pixels),320,240,SCREEN_PANIC_STRIDE,formats[i]))!=0)goto unregister;
		screen_panic_colors_init(&t->colors,formats[i]);
		check(t->colors.format==formats[i],"convert the panic colors ahead of time");
		log_warn("panic-view-old %zu",i);
		for(unsigned line=0;line<SCREEN_PANIC_ROWS;line++)log_warn("panic-view-fill");
		log_info("panic-view-hidden %zu",i);
		log_warn("panic-view-last %zu",i);
		/* A stopped CPU never gives the screen lock back. */
		uintn_t flags=spinlock_lock_irqsave(&t->scr.lock);
		r=screen_panic_paint(t);
		spinlock_unlock_irqrestore(&t->scr.lock,flags);
		check(!r,"paint while another owner holds the screen lock");
		screen_panic_read(t,bytes);
		check(strstr(t->text,"panic-view-last")!=NULL,"the newest line is on the screen");
		check(!strstr(t->text,"panic-view-old"),"lines above the last screenful are left out");
		check(!strstr(t->text,"panic-view-hidden"),"the console level still filters");
		check(!strchr(t->text,0x7F),"every cell holds a clean glyph");
		for(size_t y=0;y<240U;y++)for(size_t x=320U*bytes;x<SCREEN_PANIC_STRIDE;x++)
			if(t->pixels[y*SCREEN_PANIC_STRIDE+x]!=0x5A)padding=false;
		check(padding,"pixels stay inside the visible rows");
	}
	memset(t->pixels,0x5A,sizeof(t->pixels));
	t->scr.changing=true;
	check(screen_panic_paint(t)==EBUSY,"a buffer being replaced is refused");
	t->scr.changing=false;
	t->scr.buffer_size=SCREEN_PANIC_STRIDE*239U;
	check(screen_panic_paint(t)==ENOSPC,"a short buffer is refused");
	check(t->pixels[0]==0x5A&&!memcmp(t->pixels,t->pixels+1,sizeof(t->pixels)-1U),
		"a refused screen is left alone");
	r=0;
unregister:
	while(log_backend_replay_one(&t->slot)>0);
	check(!log_unregister_flush_cb_by_name("screen-panic-test"),"unregister the panic test backend");
out:
	free(t->f);
	free(t);
	log_info("screen panic self test: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
	#undef check
}

REGISTER_DRIVER_SELFTEST(
	screen_panic,"screen-panic","Panic report painted by the panicking CPU",
	screen_panic_selftest,SELFTEST_DEFAULT
);

typedef struct screen_replay_test{
	device*console;
	log_backend**slot,*loaded;
	completion paused,release,refused,delivered,timeout,detached,removed,waiting;
	completion drain_entered,drain_release;
	device*drain_device;
	completion drain_race_entered,drain_race_release,drain_race_started,drain_race_finished;
	device*drain_race_target,*drain_race_other;
	bool drain_race_stop;
	unsigned drain_race_invalid,drain_race_target_calls,drain_race_other_calls;
	uint32_t drain_race_selection;
	void*drain_race_data;
	bool pause_get,pause_callback,pause_after_first,contend,locked,empty,finished,reset;
	uintn_t flags;
	const char*first,*second;
	unsigned order[4],accepted,lost_events;
	uint64_t offered_lost,accepted_lost;
	int removal;
	unsigned operation,warnings,async_warnings;
	bool wait_atomic,append_wait;
	uint64_t elapsed;
}screen_replay_test;

static void screen_replay_drain_hook(device*dev,void*arg){
	screen_replay_test*t=arg;
	if(!arg||!t->drain_race_data){
		__atomic_add_fetch(&t->drain_race_invalid,1,__ATOMIC_RELAXED);
		return;
	}
	if(dev==t->drain_device&&
		__atomic_exchange_n(&t->drain_device,NULL,__ATOMIC_ACQ_REL)){
		complete(&t->drain_entered);
		(void)wait_for_completion(&t->drain_release);
		return;
	}
	if(dev==t->drain_race_other){
		__atomic_add_fetch(&t->drain_race_other_calls,1,__ATOMIC_RELAXED);
		return;
	}
	if(dev==t->drain_race_target){
		uint32_t expected=0;
		if(t->drain_race_data&&
			__atomic_compare_exchange_n(&t->drain_race_selection,&expected,1,false,
				__ATOMIC_ACQ_REL,__ATOMIC_RELAXED)){
			__atomic_add_fetch(&t->drain_race_target_calls,1,__ATOMIC_RELAXED);
			complete(&t->drain_race_entered);
		}
		return;
	}
	__atomic_add_fetch(&t->drain_race_invalid,1,__ATOMIC_RELAXED);
}

static void screen_replay_hook(unsigned stage,const char*line,int result,void*arg){
	screen_replay_test*t=arg;
	if(stage==LOG_TEST_REPLAY_GET&&__atomic_load_n(t->slot,__ATOMIC_ACQUIRE)&&
		__atomic_exchange_n(&t->pause_get,false,__ATOMIC_ACQ_REL)){
		/* Model the old load-to-get window; acquisition must reload the slot. */
		t->loaded=__atomic_load_n(t->slot,__ATOMIC_ACQUIRE);
		complete(&t->paused);
		(void)wait_for_completion(&t->release);
	}
	if(stage==LOG_TEST_REPLAY_DETACHED){complete(&t->detached);return;}
	if(stage==LOG_TEST_REPLAY_WAIT){
		t->wait_atomic=!irq_enabled()||cpu_get_current()->atomic_depth;
		if(__atomic_exchange_n(&t->append_wait,false,__ATOMIC_ACQ_REL))
			log_printf_buffered_for_test(LOG_INFO,"%s",t->second);
		complete(&t->waiting);
		return;
	}
	if(stage==LOG_TEST_REPLAY_TIMEOUT&&result==ETIMEDOUT){complete(&t->timeout);return;}
	if(!line)return;
	if(stage==LOG_TEST_REPLAY_CALLBACK&&strstr(line,"drain timed out"))t->async_warnings++;
	bool first=t->first&&strstr(line,t->first),second=t->second&&strstr(line,t->second);
	const char*loss=strstr(line,"screen log: ");
	if(stage==LOG_TEST_REPLAY_CALLBACK){
		if(first&&__atomic_exchange_n(&t->pause_callback,false,__ATOMIC_ACQ_REL)){
			complete(&t->paused);
			(void)wait_for_completion(&t->release);
		}
		if(t->contend&&(first||loss)){
			t->flags=screen_console_test_lock(t->console,&t->empty);
			t->locked=true;
		}
		return;
	}
	if(stage!=LOG_TEST_REPLAY_RESULT)return;
	bool refused=false;
	if(t->locked){
		screen_console_test_unlock(t->console,t->flags);
		t->locked=false,t->contend=false;
		if(loss)t->pause_get=true;
		refused=result==-EAGAIN;
	}
	if(loss){
		uint64_t count=0;
		for(loss+=strlen("screen log: ");*loss>='0'&&*loss<='9';loss++)
			count=count*10+(uint64_t)(*loss-'0');
		t->offered_lost=count;
		if(result>0){
			t->accepted_lost=count,t->lost_events++;
			complete(&t->delivered);
		}
	}
	if(refused)complete(&t->refused);
	if(result>0&&(first||second)){
		if(t->accepted<ARRAY_SIZE(t->order))t->order[t->accepted]=second?1:0;
		t->accepted++;
		if(first&&t->pause_after_first){t->pause_after_first=false;t->pause_get=true;}
		if(second||!t->second)complete(&t->delivered);
	}
}

static void screen_replay_reinit(screen_replay_test*t){
	completion_reinit(&t->paused);
	completion_reinit(&t->release);
	completion_reinit(&t->refused);
	completion_reinit(&t->delivered);
	completion_reinit(&t->timeout);
	completion_reinit(&t->detached);
	completion_reinit(&t->removed);
	completion_reinit(&t->waiting);
	completion_reinit(&t->drain_entered);
	completion_reinit(&t->drain_release);
	t->drain_device=NULL;
}

static bool screen_replay_warning(log_level level,const char*line,size_t len,void*arg){
	screen_replay_test*t=arg;
	(void)len;
	if(level==LOG_WARNING&&strstr(line,t->console->id)&&strstr(line,"drain timed out"))t->warnings++;
	return true;
}

static int screen_replay_sync(void*arg){
	screen_replay_test*t=arg;
	uint64_t start=timer_read_milliseconds();
	t->removal=0;
	if(t->operation==1)t->removal=serial_logger_unregister(t->console);
	else if(t->operation==2)serial_drain_all();
	else{
		log_flush_sync();
		if(!t->operation)t->removal=serial_logger_unregister(t->console);
	}
	t->elapsed=timer_read_milliseconds()-start;
	__atomic_store_n(&t->finished,true,__ATOMIC_RELEASE);
	complete(&t->removed);
	return 0;
}

static int screen_replay_remove(void*arg){
	screen_replay_test*t=arg;
	t->removal=t->reset?log_test_reset_replay(t->slot):
		log_unregister_flush_cb_by_name(t->console->id);
	__atomic_store_n(&t->finished,true,__ATOMIC_RELEASE);
	complete(&t->removed);
	return 0;
}

typedef struct screen_drain_device{
	device*dev;
	completion done;
	unsigned drained,reclaimed;
	int result;
	bool finished;
}screen_drain_device;

static log_backend**screen_drain_replay_slot(device*dev){
	static log_backend*slot;
	(void)dev;
	return &slot;
}

static int screen_drain_neighbor(device*dev){
	screen_drain_device*t=dev->data;
	t->drained++;
	return 0;
}

static int screen_drain_reclaim(device*dev){
	screen_drain_device*t=dev->data;
	__atomic_add_fetch(&t->reclaimed,1,__ATOMIC_RELEASE);
	return 0;
}

static const serial_driver screen_drain_driver={
	.driver={.id="screen-drain-test",.name="Drain lifetime fixture",.type=DRIVER_SERIAL,.remove=screen_drain_reclaim},
	.log_replay_slot=screen_drain_replay_slot,
	.tx_drain=screen_drain_neighbor,
};

static int screen_drain_race_worker(void*arg){
	screen_replay_test*t=arg;
	complete(&t->drain_race_started);
	while(!__atomic_load_n(&t->drain_race_stop,__ATOMIC_ACQUIRE)){
		(void)serial_call_drain(t->drain_race_other);
		(void)serial_call_drain(t->drain_race_target);
		(void)serial_call_drain(t->drain_race_other);
		task_yield();
	}
	complete(&t->drain_race_finished);
	return 0;
}

static int screen_drain_unregister(void*arg){
	screen_drain_device*t=arg;
	t->result=device_unregister(t->dev);
	if(!t->result){
		/* Retain the caller-owned allocation, but poison reclaimed backing. */
		if(t->dev->driver->data_size)memset(t->dev->data,0xa5,t->dev->driver->data_size);
		__atomic_add_fetch(&t->reclaimed,1,__ATOMIC_RELEASE);
	}
	__atomic_store_n(&t->finished,true,__ATOMIC_RELEASE);
	complete(&t->done);
	return 0;
}

static int screen_replay_selftest(void){
	screen_console_test*f=zalloc(sizeof(*f));
	const driver*drv=driver_find_by_id("screen-vconsole");
	const serial_driver*serial=(const serial_driver*)drv;
	screen_replay_test t={.first="replay-worker-A"};
	serial_drain_test_hook hook={.callback=screen_replay_drain_hook,
		.data=&t};
	log_state before,after,overwritten;
	task*remover=NULL;
	task*unregisterers[2]={0};
	task*drain_race_thread=NULL;
	screen_drain_device draining[3]={0};
	device*console=NULL;
	log_backend*warning=NULL;
	unsigned passed=0,failed=0;
	bool initialized=false,probed=false,listed=false;
	bool publisher_paused=false;
	int r=0,cleanup;
	#define check(c,m) do{if(c)passed++;else{failed++;log_error("FAIL: %s",m);}}while(0)
	#define await(c,m) do{if(wait_for_completion_timeout(&(c),5000)){check(false,m);goto out;}check(true,m);}while(0)
	if(!f)return ENOMEM;
	completion_init(&f->flushed,"replay-flush");
	completion_init(&f->stalled,"replay-stall");
	completion_init(&f->release,"replay-render-release");
	completion_init(&t.paused,"replay-paused");
	completion_init(&t.release,"replay-release");
	completion_init(&t.refused,"replay-refused");
	completion_init(&t.delivered,"replay-delivered");
	completion_init(&t.timeout,"replay-timeout");
	completion_init(&t.detached,"replay-detached");
	completion_init(&t.removed,"replay-removed");
	completion_init(&t.waiting,"replay-waiting");
	completion_init(&t.drain_entered,"replay-drain-entered");
	completion_init(&t.drain_release,"replay-drain-release");
	completion_init(&t.drain_race_entered,"replay-drain-race-entered");
	completion_init(&t.drain_race_release,"replay-drain-race-release");
	completion_init(&t.drain_race_started,"replay-drain-race-started");
	completion_init(&t.drain_race_finished,"replay-drain-race-finished");
	for(unsigned i=0;i<ARRAY_SIZE(draining);i++)completion_init(&draining[i].done,"drain-unregistered");
	if(!drv){r=ENODEV;goto out;}
	f->parent=(device){.driver=&screen_console_display.driver,.data=f,.status=DEVICE_STARTED};
	strcpy(f->parent.id,"screen-replay-test-display");
	f->mode=(display_mode){.width=320,.height=240,.stride=1280,
		.buffer_length=sizeof(f->pixels),.format=FORMAT_RGBA8888};
	if((r=display_device_init_private(&f->display,&f->parent,f->pixels,sizeof(f->pixels),&f->mode,1,0)))goto out;
	initialized=true;
	if(!(console=device_create_by_driver(drv))){r=ENOMEM;goto out;}
	console->parent=&f->parent;
	strcpy(console->id,"screen-replay-test");
	if((r=drv->probe(console)))goto out;
	probed=true;
	console->status=DEVICE_STARTED;
	hook.target=console;
	t.console=console,t.slot=serial->log_replay_slot(console);
	t.drain_race_target=draining[2].dev;
	t.drain_race_other=console;
	t.drain_race_data=&t;
	log_test_set_replay_hook(t.slot,screen_replay_hook,&t);

	log_clear();
	log_printf_buffered_for_test(LOG_INFO,"%s",t.first);
	t.contend=true;
	if((r=serial_logger_register(console,LOG_INFO)))goto out;
	await(t.refused,"real worker encounters console lock contention");
	check(t.empty,"the contended console queue is empty");
	await(t.timeout,"blocked worker reaches its retry timeout");
	await(t.delivered,"worker delivers the record after the timeout");
	check(t.accepted==1&&!serial->log_dropped(console),"retry delivers exactly once without a permanent drop");
	check(!serial_logger_unregister(console),"detach after timeout regression");

	screen_replay_reinit(&t);
	t.accepted=t.lost_events=0,t.second="replay-worker-B",t.pause_after_first=true;
	log_test_replay_padding(t.first,t.second);
	log_state_get(&before);
	if((r=serial_logger_register(console,LOG_INFO)))goto out;
	await(t.paused,"worker consumes A and pauses before wrap padding");
	log_test_evict_padding();
	log_state_get(&after);
	check(after.oldest_sequence==before.next_sequence-1,"eviction retains B immediately after padding");
	complete(&t.release);
	await(t.delivered,"worker delivers B after padding eviction");
	check(t.accepted==2&&t.order[0]==0&&t.order[1]==1&&!t.lost_events,
		"padding eviction preserves order and exactly-once delivery without a loss marker");

	screen_replay_reinit(&t);
	t.pause_get=true;
	log_printf_buffered_for_test(LOG_INFO,"replay-worker-life");
	serial->log_replay_wake(console);
	await(t.paused,"worker pauses between a published pointer snapshot and acquisition");
	check(t.loaded&&!log_unregister_flush_cb(t.loaded),"unregister frees the unacquired snapshot");
	check(!__atomic_load_n(t.slot,__ATOMIC_ACQUIRE),"unregister clears the published cursor");
	completion_reinit(&f->flushed);
	complete(&t.release);
	check(serial_print(console,"L")==1,"queue output after cursor teardown");
	await(f->flushed,"worker reloads the cleared slot and continues normal output");

	for(unsigned reset=0;reset<2;reset++){
		screen_replay_reinit(&t);
		t.first="replay-worker-life",t.second=NULL,t.pause_callback=true;
		t.finished=false,t.reset=reset!=0;
		log_clear();
		log_printf_buffered_for_test(LOG_INFO,"%s",t.first);
		if((r=serial_logger_register(console,LOG_INFO)))goto out;
		await(t.paused,"real worker holds a reference across its callback");
		check(log_backend_replay_one(t.slot)==-EBUSY,"serialize concurrent replay consumers");
		remover=task_create_kernel_ex("replay-unregister",screen_replay_remove,&t,TASK_PRIORITY_DEFAULT,false);
		if(!remover){r=ENOMEM;goto out;}
		if((r=task_start(remover))){task_free(remover);remover=NULL;goto out;}
		await(t.detached,"teardown unpublishes before waiting for the callback");
		check(!__atomic_load_n(t.slot,__ATOMIC_ACQUIRE)&&!__atomic_load_n(&t.finished,__ATOMIC_ACQUIRE),
			"unregister/reset cannot finish while the acquired callback is paused");
		complete(&t.release);
		await(t.removed,"teardown finishes after the callback releases its reference");
		check(!task_join(remover,NULL)&&!t.removal,"join unregister/reset after the reader exits");
		remover=NULL;
	}

	screen_replay_reinit(&t);
	t.first=t.second=NULL,t.pause_get=true,t.contend=true,t.lost_events=0;
	log_clear();
	log_state_get(&before);
	if((r=serial_logger_register(console,LOG_INFO)))goto out;
	log_test_fill_records(400,512);
	serial->log_replay_wake(console);
	await(t.paused,"worker pauses before the first overwrite loss report");
	log_state_get(&after);
	complete(&t.release);
	await(t.refused,"real console refuses the first loss delivery");
	check(t.offered_lost==after.oldest_sequence-before.next_sequence,
		"first refused loss report equals the independently observed sequence gap");
	/* The refusal arms another pre-get pause after the real retry wait. */
	await(t.paused,"worker pauses before retrying its loss report");
	log_test_fill_records(100,512);
	log_state_get(&overwritten);
	check(overwritten.oldest_sequence>after.oldest_sequence,"more records are overwritten before retry");
	complete(&t.release);
	await(t.delivered,"worker accepts the retried loss report");
	check(t.lost_events==1&&t.accepted_lost==overwritten.oldest_sequence-before.next_sequence,
		"retry reports the exact combined sequence gap once");
	check(!serial_logger_unregister(console),"detach before synchronous boundary tests");

	/* Each operation starts with the real worker blocked before cursor acquisition. */
	for(unsigned operation=0;operation<3;operation++){
		screen_replay_reinit(&t);
		t.first="replay-sync-marker",t.second=NULL,t.accepted=0,t.pause_get=true;
		t.finished=false,t.operation=operation,t.wait_atomic=false;
		log_clear();
		log_printf_buffered_for_test(LOG_INFO,"%s",t.first);
		if((r=serial_logger_register(console,LOG_INFO)))goto out;
		await(t.paused,"pause real worker before the synchronous marker");
		if(operation==2){
			if((r=device_register(&f->parent,console)))goto out;
			listed=true;
			check(serial->tx_drain!=NULL,"display console participates in shutdown serial drains");
		}
		remover=task_create_kernel_ex("replay-sync",screen_replay_sync,&t,TASK_PRIORITY_DEFAULT,false);
		if(!remover){r=ENOMEM;goto out;}
		if((r=task_start(remover))){task_free(remover);remover=NULL;goto out;}
		check(!wait_for_completion_timeout(&t.waiting,5000),"synchronous boundary waits for the worker cursor");
		check(!__atomic_load_n(&t.finished,__ATOMIC_ACQUIRE)&&
			__atomic_load_n(t.slot,__ATOMIC_ACQUIRE)&&!t.wait_atomic,
			"flush, unregister and shutdown drain wait without locks before detach");
		uintn_t flags=irq_save();
		log_flush_sync();
		irq_restore(flags);
		check(!t.accepted,"atomic flush only queues while the worker is paused");
		complete(&t.release);
		await(t.removed,"synchronous boundary completes after worker release");
		check(!task_join(remover,NULL)&&!t.removal,"join the synchronous boundary caller");
		remover=NULL;
		check(t.accepted==1,"marker reaches its registration before synchronous teardown or shutdown drain returns");
		if(operation==2)check(!serial_logger_unregister(console),"detach after shutdown drain");
		else check(!__atomic_load_n(t.slot,__ATOMIC_ACQUIRE),"synchronous teardown clears its slot after marker delivery");
	}

	/* Append B after unregister snapshots A, then stop the worker between them. */
	screen_replay_reinit(&t);
	t.first="replay-drain-A",t.second="replay-drain-B",t.accepted=0;
	t.pause_get=t.pause_after_first=t.append_wait=true,t.finished=false,t.operation=1;
	log_clear();
	log_printf_buffered_for_test(LOG_INFO,"%s",t.first);
	if((r=serial_logger_register(console,LOG_INFO)))goto out;
	await(t.paused,"pause before unregister snapshots its first marker");
	remover=task_create_kernel_ex("replay-head-change",screen_replay_sync,&t,TASK_PRIORITY_DEFAULT,false);
	if(!remover){r=ENOMEM;goto out;}
	if((r=task_start(remover))){task_free(remover);remover=NULL;goto out;}
	await(t.waiting,"append a second marker after the unregister snapshot");
	complete(&t.release);
	await(t.paused,"pause the worker after delivering only the first marker");
	await(t.waiting,"unregister rechecks the newer head before detach");
	check(!__atomic_load_n(&t.finished,__ATOMIC_ACQUIRE)&&__atomic_load_n(t.slot,__ATOMIC_ACQUIRE),
		"newer head remains attached until delivery");
	complete(&t.release);
	await(t.removed,"unregister finishes after the second marker");
	check(!task_join(remover,NULL)&&!t.removal,"join unregister after its head recheck");
	remover=NULL;
	check(t.accepted==2&&t.order[0]==0&&t.order[1]==1,"unregister delivers both snapshot generations in order");

	/* Hold the renderer permanently until both bounded flush attempts return. */
	screen_replay_reinit(&t);
	t.first="replay-timeout-marker",t.second=NULL,t.accepted=0,t.operation=3,t.finished=false;
	warning=log_register_flush_cb_no_replay("screen-drain-warning",LOG_WARNING,screen_replay_warning,&t);
	if(!warning){r=ENOMEM;goto out;}
	t.warnings=t.async_warnings=0;
	__atomic_store_n(&f->stall,true,__ATOMIC_RELEASE);
	check(serial_print(console,"stalled drain")==13,"queue output to stall the renderer");
	await(f->stalled,"renderer is held until bounded flush returns");
	log_clear();
	log_printf_buffered_for_test(LOG_INFO,"%s",t.first);
	if((r=serial_logger_register(console,LOG_INFO)))goto out;
	remover=task_create_kernel_ex("replay-timeout",screen_replay_sync,&t,TASK_PRIORITY_DEFAULT,false);
	if(!remover){r=ENOMEM;goto out;}
	if((r=task_start(remover))){task_free(remover);remover=NULL;goto out;}
	await(t.removed,"flush returns with a renderer that cannot make progress");
	check(!task_join(remover,NULL),"join bounded flush caller");
	remover=NULL;
	check(t.elapsed>=1000&&t.elapsed<5000&&!t.accepted&&t.warnings==1,
		"stalled console reaches the one-second bound and names the console in a synchronous WARN");
	log_flush_sync();
	check(t.warnings==1,"repeat stalled drain warnings are rate limited");
	__atomic_store_n(&f->stall,false,__ATOMIC_RELEASE);
	complete_all(&f->release);
	await(t.delivered,"timed-out marker remains queued for later delivery");
	check(t.accepted==1&&!t.async_warnings,"timeout warnings bypass asynchronous backends");
	if(warning){(void)log_unregister_flush_cb(warning);warning=NULL;}
	check(!serial_logger_unregister(console),"detach before shutdown lifetime race");

	/* The listed screen is followed by a removed neighbor and a live survivor. */
	draining[0].dev=console;
	for(unsigned i=1;i<ARRAY_SIZE(draining);i++){
		device*dev=device_create_by_driver(&screen_drain_driver.driver);
		if(!dev){r=ENOMEM;goto out;}
		draining[i].dev=dev,dev->data=&draining[i];
		snprintf(dev->id,sizeof(dev->id),"screen-drain-test-%u",i);
		if((r=device_register(drv_system,dev)))goto out;
		dev->status=DEVICE_STARTED;
	}
	t.drain_race_target=draining[2].dev;
	t.drain_race_other=console;
	t.drain_race_data=&t;
	drain_race_thread=task_create_kernel_ex("drain-hook-race",screen_drain_race_worker,&t,
		TASK_PRIORITY_DEFAULT,false);
	if(!drain_race_thread){r=ENOMEM;goto out;}
	if((r=task_start(drain_race_thread))){
		task_free(drain_race_thread);drain_race_thread=NULL;goto out;
	}
	await(t.drain_race_started,"hook lifetime race starts its drain callers");
	const serial_drain_test_hook race_hook={
		.callback=screen_replay_drain_hook,.data=&t,.target=t.drain_race_target
	};
	for(unsigned round=0;round<32;round++){
		unsigned before_target=__atomic_load_n(&t.drain_race_target_calls,__ATOMIC_ACQUIRE);
		unsigned before_other=__atomic_load_n(&t.drain_race_other_calls,__ATOMIC_ACQUIRE);
		unsigned before_invalid=__atomic_load_n(&t.drain_race_invalid,__ATOMIC_ACQUIRE);
		uint64_t deadline=timer_read_milliseconds()+1000;
		__atomic_store_n(&t.drain_race_selection,0,__ATOMIC_RELEASE);
		serial_drain_test_set_hook(&race_hook);
		while(__atomic_load_n(&t.drain_race_target_calls,__ATOMIC_ACQUIRE)==before_target &&
			timer_read_milliseconds()<deadline)task_yield();
		serial_drain_test_remove_hook();
		check(__atomic_load_n(&t.drain_race_target_calls,__ATOMIC_ACQUIRE)>before_target,
			"every replay hook round observes its target call");
		check(__atomic_load_n(&t.drain_race_other_calls,__ATOMIC_ACQUIRE)==before_other,
			"every replay hook round rejects its non-target device");
		check(__atomic_load_n(&t.drain_race_invalid,__ATOMIC_ACQUIRE)==before_invalid,
			"every replay hook round preserves its hook data");
	}
	__atomic_store_n(&t.drain_race_stop,true,__ATOMIC_RELEASE);
	complete_all(&t.drain_race_release);
	await(t.drain_race_finished,"hook lifetime race stops its drain callers");
	check(!task_join(drain_race_thread,NULL),"join concurrent drain hook callers");
	drain_race_thread=NULL;
	log_info("hook race calls target=%u invalid=%u active=%u",
		t.drain_race_target_calls,t.drain_race_invalid,serial_drain_test_active());
	check(!t.drain_race_invalid&&t.drain_race_target_calls,
		"hook sees its data and target device consistently");
	check(!serial_drain_test_active(),"hook lifetime registration reaches zero before data is reused");
	draining[2].drained=0;
	screen_replay_reinit(&t);
	t.first="replay-device-lifetime",t.accepted=0,t.pause_get=true,t.operation=2,t.finished=false;
	t.drain_device=console;
	log_clear();
	log_printf_buffered_for_test(LOG_INFO,"%s",t.first);
	if((r=serial_logger_register(console,LOG_INFO)))goto out;
	await(t.paused,"hold the listed screen worker before shutdown drain");
	device_bus_test_pause_publisher(true);
	publisher_paused=true;
	check(!__atomic_load_n(&console->bus_users,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&draining[1].dev->bus_users,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&draining[2].dev->bus_users,__ATOMIC_ACQUIRE),
		"a paused publisher leaves the drain fixtures without bus references");
	serial_drain_test_set_hook(&hook);
	remover=task_create_kernel_ex("replay-device-drain",screen_replay_sync,&t,TASK_PRIORITY_DEFAULT,false);
	if(!remover){r=ENOMEM;goto out;}
	if((r=task_start(remover))){task_free(remover);remover=NULL;goto out;}
	await(t.drain_entered,"shutdown drain waits at the selftest rendezvous");
	check(__atomic_load_n(&console->bus_users,__ATOMIC_ACQUIRE)==1,
		"the drain snapshot is the sole reference to the current console");
	check(__atomic_load_n(&draining[1].dev->bus_users,__ATOMIC_ACQUIRE)==1,
		"the drain snapshot is the sole reference to the adjacent device");
	check(__atomic_load_n(&draining[2].dev->bus_users,__ATOMIC_ACQUIRE)==1,
		"the drain snapshot is the sole reference to the surviving device");
	complete(&t.release);
	await(t.delivered,"the paused screen worker delivers before unregister");
	for(unsigned i=0;i<ARRAY_SIZE(unregisterers);i++){
		unregisterers[i]=task_create_kernel_ex("replay-device-unregister",screen_drain_unregister,&draining[i],TASK_PRIORITY_DEFAULT,false);
		if(!unregisterers[i]){r=ENOMEM;goto out;}
		if((r=task_start(unregisterers[i]))){task_free(unregisterers[i]);unregisterers[i]=NULL;goto out;}
	}
	selftest_wait_while(__atomic_load_n(&console->bus_registered,__ATOMIC_ACQUIRE)||
		__atomic_load_n(&draining[1].dev->bus_registered,__ATOMIC_ACQUIRE))task_yield();
	check(!console->bus_registered&&!draining[1].dev->bus_registered,
		"unregister unpublishes the sleeping console and its next neighbor");
	for(unsigned i=0;i<ARRAY_SIZE(unregisterers);i++)
		selftest_wait_while(!__atomic_load_n(&draining[i].finished,__ATOMIC_ACQUIRE)&&
			!__atomic_load_n(&draining[i].dev->bus_users,__ATOMIC_ACQUIRE))task_yield();
	check(__atomic_load_n(&console->bus_users,__ATOMIC_ACQUIRE)==1&&
		__atomic_load_n(&draining[1].dev->bus_users,__ATOMIC_ACQUIRE)==1,
		"unregister waits on the drain's per-device references");
	check(!__atomic_load_n(&draining[0].reclaimed,__ATOMIC_ACQUIRE)&&
		!__atomic_load_n(&draining[1].reclaimed,__ATOMIC_ACQUIRE),
		"device teardown cannot reclaim or poison backing during a sleeping drain");
	complete(&t.drain_release);
	await(t.removed,"shutdown traversal finishes after concurrent list removals");
	check(!task_join(remover,NULL),"join shutdown traversal after the registry race");
	remover=NULL;
	for(unsigned i=0;i<ARRAY_SIZE(unregisterers);i++){
		await(draining[i].done,"device unregister completes after the shutdown pins are released");
		check(!task_join(unregisterers[i],NULL)&&!draining[i].result,"join concurrent device unregister");
		check(!__atomic_load_n(&draining[i].dev->bus_users,__ATOMIC_ACQUIRE),
			"shutdown drops each device reference before unregister completes");
		unregisterers[i]=NULL;
	}
	listed=probed=false;
	check(!__atomic_load_n(&console->bus_users,__ATOMIC_ACQUIRE),
		"shutdown drops the surviving console reference");
	check(t.accepted==1&&draining[0].reclaimed==1,"screen delivers before its backing is poisoned exactly once");
	check(!draining[1].drained&&draining[1].reclaimed==2,
		"skip the unregistering neighbor and reclaim it exactly once");
	check(draining[2].drained==1&&!draining[2].reclaimed,
		"shutdown still drains the surviving device after both removed nodes");
out:
	complete_all(&t.drain_release);
	serial_drain_test_remove_hook();
	complete_all(&t.release);
	__atomic_store_n(&f->stall,false,__ATOMIC_RELEASE);
	complete_all(&f->release);
	if(remover)(void)task_join(remover,NULL);
	if(drain_race_thread)(void)task_join(drain_race_thread,NULL);
	for(unsigned i=0;i<ARRAY_SIZE(unregisterers);i++)if(unregisterers[i]){
		(void)task_join(unregisterers[i],NULL);
		if(!i&&!draining[i].result)listed=probed=false;
	}
	for(unsigned i=1;i<ARRAY_SIZE(draining);i++)if(draining[i].dev){
		if(draining[i].dev->bus_registered)(void)device_unregister(draining[i].dev);
		free(draining[i].dev);
	}
	if(publisher_paused)device_bus_test_pause_publisher(false);
	if(warning)(void)log_unregister_flush_cb(warning);
	log_test_set_replay_hook(NULL,NULL,NULL);
	if(listed){
		if((cleanup=device_unregister(console)))return cleanup;
		probed=false;
	}else if(probed)(void)serial_logger_unregister(console);
	if(probed){
		cleanup=drv->remove(console);
		check(!cleanup,"join replay regression worker");
		if(cleanup)return cleanup;
	}
	if(console){free(console->data);free(console);}
	if(initialized&&(cleanup=display_device_unregister(&f->display)))return cleanup;
	free(f);
	log_info("screen replay worker self test: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
	#undef await
	#undef check
}

REGISTER_DRIVER_SELFTEST(screen_replay,"screen-replay","Display replay worker races",screen_replay_selftest,SELFTEST_DEFAULT);
