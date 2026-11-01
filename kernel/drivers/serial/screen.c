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
#include<kernel/video/color.h>
#include<kernel/video/area.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include<kernel/video/console.h>
#include<kernel/interaction/display/display.h>
#include"../../video/console/scrollback.h"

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

static int screen_vconsole_putc(device*dev,bool nonblock,uint8_t c){
	int r;
	struct screen_vconsole*con;
	bool live=true,queue=false,hidden;
	uintn_t flags;
	(void)nonblock;
	if(unlikely(!dev||!(con=dev->data)))RET(EINVAL);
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
	RET(0);
}

static int screen_vconsole_remove(device*dev){
	struct screen_vconsole*con=dev?dev->data:NULL;
	int r;
	if(!con)return EINVAL;
	/* The log flush callback draws on the screen released below. */
	if((r=serial_logger_unregister(dev))!=0&&r!=ENOENT)return r;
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
};

REGISTER_DRIVER(screen_vconsole);
