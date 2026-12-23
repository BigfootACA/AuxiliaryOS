/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Screen virtual console
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/tty/serial.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/task.h>
#include<kernel/task/handoff.h>
#include<kernel/task/wait-event.h>
#include<kernel/soc/cpu.h>
#include<kernel/video/color.h>
#include<kernel/video/area.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include<kernel/video/console.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-endpoint.h>
#include"../../video/console/scrollback.h"
#include"screen-private.h"
#ifdef CONFIG_FULL_SELFTEST
#include"../../kernel/log/log-private.h"
#endif

#define SCROLL_REPEAT_DELAY_MS 400U
#define SCROLL_REPEAT_PERIOD_MS 80U
#define SCROLL_LIVE_TIMEOUT_MS 10000U

typedef struct screen_vconsole_scroll_key{
	unsigned code;
	int direction;
}screen_vconsole_scroll_key;

static const screen_vconsole_scroll_key screen_vconsole_scroll_keys[]={
	{KEY_VOLUMEUP,-1},
	{KEY_VOLUMEDOWN,1},
};

struct screen_vconsole{
	vconsole con;
	vconsole_scrollback scroll;
	input_handler scroll_handler;
	delayed_work scroll_work;
	spinlock scroll_lock;
	device*display;
	struct screen_vconsole*next_output;
	display_endpoint*output;
	size_t back_rows;
	uint64_t next_repeat_ms;
	uint64_t live_deadline_ms;
	uint64_t scroll_generation;
	int putc_fail;
	bool scroll_ready;
	bool volume_up;
	bool volume_down;
	bool scrolled;
	bool redraw_pending;
	bool first_requested;
	bool console_hidden;
	spinlock lock;
	wait_queue changed;
	task*worker;
	log_backend*replay_backend;
	bool stopping;
	bool replay_blocked;
	unsigned head,count;
	uint8_t pending[32768];
	unsigned lock_cpu,render_cpu;
	void*lock_site,*render_site;
	uint64_t log_dropped;
	bool skip_noted;
	screen_panic_colors panic_colors;
};

static void screen_vconsole_scroll_work(work_struct*work);

static bool screen_vconsole_scroll_available(struct screen_vconsole*con){
	return con&&con->scroll_ready&&con->display&&con->con.screen&&
		display_console_available(con->display);
}

static void screen_vconsole_scroll_reset_locked(struct screen_vconsole*con){
	con->volume_up=false;
	con->volume_down=false;
	con->scrolled=false;
	con->redraw_pending=false;
	con->first_requested=false;
	con->back_rows=0;
	con->next_repeat_ms=0;
	con->live_deadline_ms=0;
	con->scroll_generation++;
}

static void screen_vconsole_scroll_step_locked(
	struct screen_vconsole*con,int direction
){
	size_t limit=vconsole_scrollback_back_limit(
		&con->scroll,con->con.rows_cnt
	);
	if(direction<0)
		con->back_rows=MIN(con->back_rows+con->con.rows_cnt,limit);
	else con->back_rows=con->back_rows>con->con.rows_cnt?
		con->back_rows-con->con.rows_cnt:0;
}

static void screen_vconsole_scroll_event(
	input_dev*dev,unsigned type,unsigned code,int value,void*data
){
	struct screen_vconsole*con=data;
	const screen_vconsole_scroll_key*key=NULL;
	bool queue=false;
	uint64_t now;
	uintn_t flags;
	(void)dev;
	if(type!=EV_KEY||value==2||!screen_vconsole_scroll_available(con))return;
	for(size_t i=0;i<ARRAY_SIZE(screen_vconsole_scroll_keys);i++)
		if(screen_vconsole_scroll_keys[i].code==code){
			key=&screen_vconsole_scroll_keys[i];
			break;
		}
	if(!key)return;
	now=timer_read_milliseconds();
	flags=spinlock_lock_irqsave(&con->scroll_lock);
	if(value==1){
		if(key->direction<0)con->volume_up=true;
		else con->volume_down=true;
		con->scrolled=true;
		con->redraw_pending=true;
		con->live_deadline_ms=now+SCROLL_LIVE_TIMEOUT_MS;
		con->next_repeat_ms=now+SCROLL_REPEAT_DELAY_MS;
		if(con->volume_up&&con->volume_down)con->first_requested=true;
		else screen_vconsole_scroll_step_locked(con,key->direction);
		con->scroll_generation++;
		queue=true;
	}else if(value==0){
		if(key->direction<0)con->volume_up=false;
		else con->volume_down=false;
		if(!con->volume_up&&!con->volume_down)con->next_repeat_ms=0;
		else{
			con->first_requested=false;
			con->next_repeat_ms=now+SCROLL_REPEAT_DELAY_MS;
		}
		queue=con->scrolled;
		con->scroll_generation++;
	}
	spinlock_unlock_irqrestore(&con->scroll_lock,flags);
	if(queue)(void)mod_delayed_work(system_wq,&con->scroll_work,0);
}

static serial_driver screen_vconsole;
static spinlock console_outputs_lock=spinlock_initiator;
static struct screen_vconsole*console_outputs;
static bool screen_workers_ready;
static int screen_vconsole_worker(void*arg);
static int screen_vconsole_render(struct screen_vconsole*con,uint8_t c);

display_endpoint*screen_console_get_output(void){
	uintn_t flags=spinlock_lock_irqsave(&console_outputs_lock);
	display_endpoint*output=console_outputs?display_endpoint_ref(console_outputs->output):NULL;
	spinlock_unlock_irqrestore(&console_outputs_lock,flags);
	return output;
}

static void screen_console_publish(struct screen_vconsole*con){
	display_device*display=display_from_device(con->display);
	if(!display||!(con->output=display_endpoint_ref(display->endpoint)))return;
	uintn_t flags=spinlock_lock_irqsave(&console_outputs_lock);
	con->next_output=console_outputs;
	console_outputs=con;
	spinlock_unlock_irqrestore(&console_outputs_lock,flags);
}

static void screen_console_unpublish(struct screen_vconsole*con){
	uintn_t flags=spinlock_lock_irqsave(&console_outputs_lock);
	struct screen_vconsole**entry=&console_outputs;
	while(*entry&&*entry!=con)entry=&(*entry)->next_output;
	if(*entry)*entry=con->next_output;
	spinlock_unlock_irqrestore(&console_outputs_lock,flags);
	display_endpoint_put(con->output);
	con->output=NULL;
	con->next_output=NULL;
}

void screen_console_panic(const char*reason){
	if(spinlock_trylock(&console_outputs_lock)!=0)return;
	for(struct screen_vconsole*con=console_outputs;con;con=con->next_output){
		/* The scanout itself: a layer above it is never composed again. */
		display_device*display=display_from_device(con->display);
		if(display)(void)screen_panic_draw(&display->screen,con->con.f,con->con.scale,
			&con->panic_colors,&con->replay_backend,reason);
	}
	spinlock_unlock(&console_outputs_lock);
}

static uintn_t screen_console_lock(struct screen_vconsole*con){
	uintn_t flags=spinlock_lock_irqsave(&con->lock);
	__atomic_store_n(&con->lock_site,__builtin_return_address(0),__ATOMIC_RELAXED);
	__atomic_store_n(&con->lock_cpu,(unsigned)cpu_get_number(),__ATOMIC_RELEASE);
	return flags;
}

static void screen_console_unlock(struct screen_vconsole*con,uintn_t flags){
	__atomic_store_n(&con->lock_cpu,UINT_MAX,__ATOMIC_RELEASE);
	spinlock_unlock_irqrestore(&con->lock,flags);
}

static ssize_t screen_console_skip(device*dev,struct screen_vconsole*con,int error){
	uint64_t dropped=__atomic_add_fetch(&con->log_dropped,1,__ATOMIC_RELAXED);
	char line[256];
	if(!__atomic_load_n(&con->skip_noted,__ATOMIC_ACQUIRE)){
		int length=snprintf(line,sizeof(line),
			"screen-log skip %s cpu=%u site=%p owner=%u acquire=%p render=%u at=%p lost=%llu\n",
			dev->id,(unsigned)cpu_get_number(),__builtin_return_address(0),
			__atomic_load_n(&con->lock_cpu,__ATOMIC_ACQUIRE),
			__atomic_load_n(&con->lock_site,__ATOMIC_RELAXED),
			__atomic_load_n(&con->render_cpu,__ATOMIC_ACQUIRE),
			__atomic_load_n(&con->render_site,__ATOMIC_RELAXED),
			(unsigned long long)dropped);
		if(length>0&&ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U)))
			__atomic_store_n(&con->skip_noted,true,__ATOMIC_RELEASE);
	}
	return -error;
}

static ssize_t screen_vconsole_log_write(device*dev,const char*str,size_t len){
	struct screen_vconsole*con=dev?dev->data:NULL;
	task*current=task_current();
	bool replay=current&&current->scope==TASK_KERN&&
		current->entrypoint==screen_vconsole_worker;
	size_t needed=len;
	unsigned count;
	uintn_t flags;
	if(!con||!str)return -EINVAL;
	if(len>sizeof(con->pending))return replay?-E2BIG:
		screen_console_skip(dev,con,E2BIG);
	for(size_t i=0;i<len;i++)if(str[i]=='\n'&&(!i||str[i-1]!='\r'))needed++;
	flags=irq_save();
	if(spinlock_trylock(&con->lock)!=0){
		irq_restore(flags);
		return replay?-EAGAIN:screen_console_skip(dev,con,EAGAIN);
	}
	__atomic_store_n(&con->lock_site,__builtin_return_address(0),__ATOMIC_RELAXED);
	__atomic_store_n(&con->lock_cpu,(unsigned)cpu_get_number(),__ATOMIC_RELEASE);
	if(con->stopping||needed>sizeof(con->pending)-con->count){
		int error=con->stopping?ENODEV:EAGAIN;
		screen_console_unlock(con,flags);
		return replay?-error:screen_console_skip(dev,con,error);
	}
	count=con->count;
	for(size_t i=0;i<len;i++){
		if(str[i]=='\n'&&(!i||str[i-1]!='\r')){
			con->pending[(con->head+count)%sizeof(con->pending)]='\r';
			count++;
		}
		con->pending[(con->head+count)%sizeof(con->pending)]=(uint8_t)str[i];
		count++;
	}
	__atomic_store_n(&con->count,count,__ATOMIC_RELEASE);
	screen_console_unlock(con,flags);
	(void)wait_queue_wake_all_context(&con->changed);
	if(__atomic_exchange_n(&con->skip_noted,false,__ATOMIC_ACQ_REL)){
		char line[160];
		int length=snprintf(line,sizeof(line),"screen-log resume %s cpu=%u lost=%llu\n",
			dev->id,(unsigned)cpu_get_number(),
			(unsigned long long)__atomic_load_n(&con->log_dropped,__ATOMIC_RELAXED));
		if(length>0)(void)ramoops_write_atomic(line,MIN((size_t)length,sizeof(line)-1U));
	}
	return (ssize_t)len;
}

static uint64_t screen_vconsole_log_dropped(device*dev){
	struct screen_vconsole*con=dev?dev->data:NULL;
	return con?__atomic_load_n(&con->log_dropped,__ATOMIC_RELAXED):0;
}

#ifdef CONFIG_FULL_SELFTEST
uintn_t screen_console_test_lock(device*dev,bool*empty){
	struct screen_vconsole*con=dev->data;
	uintn_t flags=screen_console_lock(con);
	*empty=con->count==0;
	return flags;
}

void screen_console_test_unlock(device*dev,uintn_t flags){
	screen_console_unlock(dev->data,flags);
}
#endif

static bool screen_vconsole_replay_pending(struct screen_vconsole*con){
	return log_backend_replay_pending(&con->replay_backend);
}

static int screen_vconsole_worker(void*arg){
	struct screen_vconsole*con=arg;
	uint8_t bytes[64];
	unsigned count;
	for(;;){
		sched_handoff_checkpoint();
		int r;
		if(__atomic_exchange_n(&con->replay_blocked,false,__ATOMIC_ACQ_REL)){
			r=wait_event_timeout(&con->changed,
				__atomic_load_n(&con->stopping,__ATOMIC_ACQUIRE)||
				__atomic_load_n(&con->count,__ATOMIC_ACQUIRE),20);
#ifdef CONFIG_FULL_SELFTEST
			log_test_replay_window(&con->replay_backend,LOG_TEST_REPLAY_TIMEOUT,NULL,r);
#endif
			if(r==ETIMEDOUT)r=0;
		}else r=wait_event(&con->changed,
			__atomic_load_n(&con->stopping,__ATOMIC_ACQUIRE)||
			__atomic_load_n(&con->count,__ATOMIC_ACQUIRE)||
			screen_vconsole_replay_pending(con)
		);
		if(r)return r;
		uintn_t flags=screen_console_lock(con);
		if(con->stopping){screen_console_unlock(con,flags);return 0;}
		count=MIN(con->count,sizeof(bytes));
		for(unsigned i=0;i<count;i++)bytes[i]=con->pending[(con->head+i)%sizeof(con->pending)];
		con->head=(con->head+count)%sizeof(con->pending);
		__atomic_store_n(&con->count,con->count-count,__ATOMIC_RELEASE);
		screen_console_unlock(con,flags);
		/* Log producers may hold the scheduler lock, so only the worker sleeps. */
		__atomic_store_n(&con->render_site,(void*)screen_vconsole_render,__ATOMIC_RELAXED);
		__atomic_store_n(&con->render_cpu,(unsigned)cpu_get_number(),__ATOMIC_RELEASE);
		for(unsigned i=0;i<count;i++){
			int r=screen_vconsole_render(con,bytes[i]);
			con->putc_fail=r<0?-r:0;
		}
		__atomic_store_n(&con->render_site,(void*)screen_flush,__ATOMIC_RELAXED);
		(void)screen_flush(con->con.screen);
		__atomic_store_n(&con->render_cpu,UINT_MAX,__ATOMIC_RELEASE);
		if(log_backend_replay_one(&con->replay_backend)==-EAGAIN)
			__atomic_store_n(&con->replay_blocked,true,__ATOMIC_RELEASE);
		task_yield();
	}
}

static log_backend**screen_vconsole_replay_slot(device*dev){
	struct screen_vconsole*con=dev?dev->data:NULL;
	return con?&con->replay_backend:NULL;
}

static int screen_vconsole_tx_drain(device*dev){
	struct screen_vconsole*con=dev?dev->data:NULL;
	if(!con)return EINVAL;
	return log_backend_drain(&con->replay_backend);
}

static void screen_vconsole_replay_wake(device*dev){
	struct screen_vconsole*con=dev?dev->data:NULL;
	if(con)(void)wait_queue_wake_all_context(&con->changed);
}

static int screen_vconsole_start(device*dev){
	struct screen_vconsole*con=dev->data;
	int r;
	con->worker=task_create_kernel_ex(
		"screen-console",screen_vconsole_worker,con,TASK_PRIORITY_DEFAULT,false
	);
	if(!con->worker)return errno?:ENOMEM;
	if((r=task_start(con->worker))!=0){
		task_free(con->worker);
		con->worker=NULL;
	}
	return r;
}

static void screen_vconsole_workers_init(void){
	list_ext*l;
	screen_workers_ready=true;
	if((l=list_first_ext(drv_devices)))do{
		LIST_DATA_DECLARE(dev,l,device*);
		if(!dev||dev->driver!=&screen_vconsole.driver||dev->status!=DEVICE_STARTED)continue;
		int r=screen_vconsole_start(dev);
		if(r)dev_err(dev,"console worker: %s",strerror(r));
	}while((l=list_next_ext(l)));
}
KERNEL_CONSTRUCTOR(screen_vconsole_workers_init);

static bool screen_vconsole_scroll_match(input_dev*dev,void*data){
	(void)data;
	if(!dev)return false;
	for(size_t i=0;i<ARRAY_SIZE(screen_vconsole_scroll_keys);i++)
		if(input_test_capability(dev,EV_KEY,screen_vconsole_scroll_keys[i].code))
			return true;
	return false;
}

static void screen_vconsole_scroll_work(work_struct*work){
	struct screen_vconsole*con=container_of(
		to_delayed_work(work),struct screen_vconsole,scroll_work
	);
	uint64_t now=timer_read_milliseconds(),delay=UINT64_MAX,generation;
	bool active=screen_vconsole_scroll_available(con);
	bool draw=false,live=false;
	size_t back=0;
	int result=0;
	uintn_t flags=spinlock_lock_irqsave(&con->scroll_lock);
	if(!con->scroll_ready){
		spinlock_unlock_irqrestore(&con->scroll_lock,flags);
		return;
	}
	if(!active){
		/* A hidden console comes back through its next line, so keep its state. */
		if(!con->console_hidden)screen_vconsole_scroll_reset_locked(con);
		spinlock_unlock_irqrestore(&con->scroll_lock,flags);
		return;
	}
	if(con->console_hidden){
		con->console_hidden=false;
		con->scrolled=false;
		con->redraw_pending=true;
		con->scroll_generation++;
	}
	if(con->volume_up&&con->volume_down){
		con->first_requested=true;
		con->redraw_pending=true;
	}
	if(con->scrolled&&con->first_requested){
		con->back_rows=vconsole_scrollback_back_limit(
			&con->scroll,con->con.rows_cnt
		);
		con->scroll_generation++;
	}else if(con->scrolled&&(con->volume_up||con->volume_down)&&
		con->next_repeat_ms&&now>=con->next_repeat_ms){
		screen_vconsole_scroll_step_locked(
			con,con->volume_up?-1:1
		);
		con->next_repeat_ms=now+SCROLL_REPEAT_PERIOD_MS;
		con->live_deadline_ms=now+SCROLL_LIVE_TIMEOUT_MS;
		con->redraw_pending=true;
		con->scroll_generation++;
	}
	if(con->scrolled&&con->live_deadline_ms&&now>=con->live_deadline_ms){
		con->scrolled=false;
		con->redraw_pending=true;
		con->scroll_generation++;
	}
	if(con->scrolled){
		size_t limit=vconsole_scrollback_back_limit(
			&con->scroll,con->con.rows_cnt
		);
		con->back_rows=MIN(con->back_rows,limit);
		if(!con->back_rows){
			con->scrolled=false;
			con->redraw_pending=true;
			con->scroll_generation++;
		}
	}
	if(con->redraw_pending){
		draw=true;
		live=!con->scrolled;
		back=con->back_rows;
	}
	generation=con->scroll_generation;
	if(con->scrolled&&(con->volume_up||con->volume_down)&&!con->first_requested)
		delay=con->next_repeat_ms>now?con->next_repeat_ms-now:1;
	if(con->scrolled&&con->live_deadline_ms){
		uint64_t timeout=con->live_deadline_ms>now?con->live_deadline_ms-now:1;
		delay=MIN(delay,timeout);
	}
	spinlock_unlock_irqrestore(&con->scroll_lock,flags);
	if(!draw)goto schedule;
	result=live?vconsole_scrollback_draw_live(&con->con,&con->scroll):
		vconsole_scrollback_draw(&con->con,&con->scroll,back,true);
	flags=spinlock_lock_irqsave(&con->scroll_lock);
	if(generation==con->scroll_generation){
		if(!result)con->redraw_pending=false;
		else delay=MIN(delay,100U);
	}else delay=0;
	spinlock_unlock_irqrestore(&con->scroll_lock,flags);
schedule:
	if(delay!=UINT64_MAX)(void)mod_delayed_work(system_wq,&con->scroll_work,delay);
}

static int screen_vconsole_render(struct screen_vconsole*con,uint8_t c){
	int r;
	bool live=true,queue=false,hidden;
	uintn_t flags;
	if(unlikely(!con))RET(EINVAL);
	hidden=con->display&&!display_console_available(con->display);
	flags=spinlock_lock_irqsave(&con->scroll_lock);
	if(con->scroll_ready){
		vconsole_scrollback_putc(&con->scroll,c);
		if(hidden){
			con->console_hidden=true;
			con->scrolled=false;
			con->scroll_generation++;
			live=false;
		}else if(con->console_hidden){
			con->console_hidden=false;
			con->scrolled=false;
			con->redraw_pending=true;
			con->scroll_generation++;
			live=false,queue=true;
		}else if(con->scrolled){
			live=false;
			if(c=='\n'){
				con->scrolled=false;
				con->redraw_pending=true;
				con->scroll_generation++;
				queue=true;
			}
		}else if(con->redraw_pending){
			live=false;
			con->scroll_generation++;
		}
	}
	spinlock_unlock_irqrestore(&con->scroll_lock,flags);
	if(queue)(void)mod_delayed_work(system_wq,&con->scroll_work,0);
	if(!live)RET(1);
	r=vconsole_putchar(&con->con,c);
	if(unlikely(r!=0)){
		int err=r<0?-r:r;
		con->putc_fail=err;
		errno=err;
		return -err;
	}
	con->putc_fail=0;
	errno=0;
	return 1;
}

static int screen_vconsole_putc(device*dev,bool nonblock,uint8_t c){
	struct screen_vconsole*con;
	task*current=task_current();
	uintn_t flags;
	if(unlikely(!dev||!(con=dev->data)))RET(EINVAL);
	if(current&&current->scope==TASK_KERN&&current->entrypoint==screen_vconsole_worker)return 1;
	if(nonblock){
		flags=irq_save();
		if(spinlock_trylock(&con->lock)!=0){
			irq_restore(flags);
			errno=EAGAIN;
			return -EAGAIN;
		}
		__atomic_store_n(&con->lock_site,__builtin_return_address(0),__ATOMIC_RELAXED);
		__atomic_store_n(&con->lock_cpu,(unsigned)cpu_get_number(),__ATOMIC_RELEASE);
	}else flags=screen_console_lock(con);
	if(con->stopping||con->count==sizeof(con->pending)){
		int r=con->stopping?ENODEV:EAGAIN;
		screen_console_unlock(con,flags);
		errno=r;
		return -r;
	}
	con->pending[(con->head+con->count)%sizeof(con->pending)]=c;
	__atomic_store_n(&con->count,con->count+1U,__ATOMIC_RELEASE);
	screen_console_unlock(con,flags);
	(void)wait_queue_wake_all_context(&con->changed);
	errno=0;
	return 1;
}

static void screen_vconsole_preload(struct screen_vconsole*con){
	char*line;
	uint64_t cursor=0;
	size_t length=0;
	if(unlikely(!(line=malloc(LOG_LINE_MAX))))return;
	while(log_read(&cursor,line,LOG_LINE_MAX,&length)==0){
		uintn_t flags=spinlock_lock_irqsave(&con->scroll_lock);
		for(size_t i=0;i<length;i++)
			vconsole_scrollback_putc(&con->scroll,(uint8_t)line[i]);
		spinlock_unlock_irqrestore(&con->scroll_lock,flags);
		if(!cursor)break;
	}
	free(line);
}

static uint32_t vconsole_scale;

REGISTER_EARLY_CMDLINE(vconsole_scale){
	.key="vconsole_scale=",
	.type=cmd_cb_unsigned,
	.target.ptr=&vconsole_scale,
	.val_len=sizeof(vconsole_scale),
	.min.uint32=1,
	.max.uint32=8,
};

static int screen_vconsole_probe(device*dev){
	int r;
	device*p;
	screen*scr;
	screen_info info;
	uint16_t scale;
	struct screen_vconsole*con;
	if(unlikely(!dev||!dev->driver||!(con=dev->data)))RET(EINVAL);
	if(unlikely(!(p=dev->parent)||!p->driver))RET(EINVAL);
	if(unlikely(p->driver->type!=DRIVER_DISPLAY))RET(ENOTSUP);
	if(unlikely(!(scr=display_get_screen(p))))RET(ENOTSUP);
	if(!screen_check(scr)){
		display_put_screen(scr);
		RET(ENOTSUP);
	}
	if((r=vconsole_init(&con->con,scr,font_new_by_id("thin-ascii")))!=0){
		display_put_screen(scr);
		con->con.screen=NULL;
		return r;
	}
	spinlock_init(&con->scroll_lock);
	spinlock_init(&con->lock);
	con->changed=(wait_queue)wait_queue_initiator("screen-console");
	con->lock_cpu=con->render_cpu=UINT_MAX;
	INIT_DELAYED_WORK(&con->scroll_work,screen_vconsole_scroll_work);
	con->display=p;
	if((r=vconsole_scrollback_init(
		&con->scroll,con->con.cols_cnt,LOG_MAX_USAGE,VCONSOLE_SCROLLBACK_ROWS
	))!=0){
		display_put_screen(scr);
		con->con.screen=NULL;
		return r;
	}
	if((r=screen_get_info(scr,&info))==0){
		/* Keep text legible on high-density panels: one step per 1000 lines. */
		scale=(uint16_t)(vconsole_scale?vconsole_scale:MAX(1U,info.height/1000U));
		if(scale>1&&(r=vconsole_set_scale(&con->con,scale))!=0)
			dev_warn(dev,"vconsole scale %u unavailable: %s",scale,strerror(r));
		screen_panic_colors_init(&con->panic_colors,info.format);
	}
	dev_info(
		dev,"vconsole initialized with %"FMT_U64"x%"FMT_U64,
		con->con.cols_cnt,con->con.rows_cnt
	);
	con->scroll_ready=true;
	screen_vconsole_preload(con);
	con->scroll_handler=(input_handler){
		.match=screen_vconsole_scroll_match,
		.event=screen_vconsole_scroll_event,
		.data=con,
	};
	if((r=input_register_handler(&con->scroll_handler))!=0&&r!=ENODEV)
		dev_warn(dev,"register console scroll keys failed: %s",strerror(r));
	if(screen_workers_ready&&(r=screen_vconsole_start(dev))!=0){
		(void)input_unregister_handler(&con->scroll_handler);
		(void)cancel_delayed_work_sync(&con->scroll_work);
		con->scroll_ready=false;
		vconsole_scrollback_free(&con->scroll);
		display_put_screen(con->con.screen);
		con->con.screen=NULL;
		free(con->con.glyph);
		con->con.glyph=NULL,con->con.glyph_size=0;
		return r;
	}
	screen_console_publish(con);
	RET(0);
}

static int screen_vconsole_remove(device*dev){
	struct screen_vconsole*con=dev?dev->data:NULL;
	int r;
	if(!con)return EINVAL;
	/* Keep the worker alive through the bounded delivery boundary. */
	if((r=serial_logger_unregister(dev))!=0&&r!=ENOENT)return r;
	screen_console_unpublish(con);
	uintn_t flags=screen_console_lock(con);
	__atomic_store_n(&con->stopping,true,__ATOMIC_RELEASE);
	screen_console_unlock(con,flags);
	(void)wait_queue_wake_all_context(&con->changed);
	if(con->worker){
		do{r=task_join(con->worker,NULL);}while(r==EINTR);
		if(r)return r;
		con->worker=NULL;
	}
	if((r=input_unregister_handler(&con->scroll_handler))!=0&&r!=ENOENT)return r;
	(void)cancel_delayed_work_sync(&con->scroll_work);
	con->scroll_ready=false;
	vconsole_scrollback_free(&con->scroll);
	if(con->con.screen){
		display_put_screen(con->con.screen);
		con->con.screen=NULL;
	}
	free(con->con.glyph);
	con->con.glyph=NULL,con->con.glyph_size=0;
	return 0;
}

static serial_driver screen_vconsole={
	.driver = {
		.id        = "screen-vconsole",
		.name      = "Screen virtual console serial",
		.type      = DRIVER_SERIAL,
		.probe     = screen_vconsole_probe,
		.remove    = screen_vconsole_remove,
		.data_size = sizeof(struct screen_vconsole),
		.features  = {
			.early = true,
			.console = true,
			.logger = true,
		},
	},
	.tty = {
		.name_prefix = "tty",
		.index = 1,
		.major = 4,
		.minor = 1,
		.count = 7,
	},
	.putc = screen_vconsole_putc,
	.log_write = screen_vconsole_log_write,
	.log_dropped = screen_vconsole_log_dropped,
	.log_replay_slot = screen_vconsole_replay_slot,
	.log_replay_wake = screen_vconsole_replay_wake,
	.tx_drain = screen_vconsole_tx_drain,
};

REGISTER_DRIVER(screen_vconsole);
