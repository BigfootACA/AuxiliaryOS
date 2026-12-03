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
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include"../../kernel/log/log-private.h"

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
		check(!wait_for_completion_timeout(&writers[i].done,10000),
			"log producer finishes while display remains stalled");
	log_flush_sync();
	check(f->captured==started*128U,"synchronous capture receives every concurrent producer record");
	check(serial->log_dropped(console)>0,
		"stalled display counts skipped records without blocking other backends");
	log_debug("screen console concurrent writers: %u, display lost records: %llu",started,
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
