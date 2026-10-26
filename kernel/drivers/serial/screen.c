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
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/video/color.h>
#include<kernel/video/area.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include<kernel/video/console.h>
#include<kernel/interaction/display/display.h>

struct screen_vconsole{
	vconsole con;
	int putc_fail;
	spinlock lock;
	completion ready;
	task*worker;
	bool stopping;
	unsigned head,count;
	uint8_t pending[32768];
};

static serial_driver screen_vconsole;
static bool screen_workers_ready;

static int screen_vconsole_worker(void*arg){
	struct screen_vconsole*con=arg;
	uint8_t bytes[64];
	unsigned count;
	for(;;){
		(void)wait_for_completion_handoff(&con->ready);
		for(;;){
			uintn_t flags=spinlock_lock_irqsave(&con->lock);
			if(con->stopping){spinlock_unlock_irqrestore(&con->lock,flags);return 0;}
			count=MIN(con->count,sizeof(bytes));
			for(unsigned i=0;i<count;i++)bytes[i]=con->pending[(con->head+i)%sizeof(con->pending)];
			con->head=(con->head+count)%sizeof(con->pending);
			con->count-=count;
			spinlock_unlock_irqrestore(&con->lock,flags);
			if(!count)break;
			for(unsigned i=0;i<count;i++)con->putc_fail=vconsole_putchar(&con->con,bytes[i]);
			task_yield();
		}
	}
}

static int screen_vconsole_start(device*dev){
	struct screen_vconsole*con=dev->data;
	int r;
	con->worker=task_create_kernel_ex("screen-console",screen_vconsole_worker,con,TASK_PRIORITY_DEFAULT,false);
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

static int screen_vconsole_putc(device*dev,bool nonblock,uint8_t c){
	struct screen_vconsole*con;
	task*current=task_current();
	uintn_t flags;
	bool wake;
	(void)nonblock;
	if(unlikely(!dev||!(con=dev->data)))RET(EINVAL);
	/* Display diagnostics must not feed the console rendering them. */
	if(current&&current->scope==TASK_KERN&&current->entrypoint==screen_vconsole_worker)return 1;
	flags=spinlock_lock_irqsave(&con->lock);
	if(con->stopping||con->count==sizeof(con->pending)){
		int r=con->stopping?ENODEV:EAGAIN;
		spinlock_unlock_irqrestore(&con->lock,flags);
		errno=r;
		return -r;
	}
	wake=!con->count;
	con->pending[(con->head+con->count)%sizeof(con->pending)]=c;
	con->count++;
	spinlock_unlock_irqrestore(&con->lock,flags);
	if(wake)complete(&con->ready);
	errno=0;
	return 1;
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
	if((r=screen_get_info(scr,&info))==0){
		/* Keep text legible on high-density panels: one step per 1000 lines. */
		scale=(uint16_t)(vconsole_scale?vconsole_scale:MAX(1U,info.height/1000U));
		if(scale>1&&(r=vconsole_set_scale(&con->con,scale))!=0)
			dev_warn(dev,"vconsole scale %u unavailable: %s",scale,strerror(r));
	}
	spinlock_init(&con->lock);
	completion_init(&con->ready,"screen-console");
	if(screen_workers_ready&&(r=screen_vconsole_start(dev))!=0){
		display_put_screen(con->con.screen);
		con->con.screen=NULL;
		free(con->con.glyph);
		con->con.glyph=NULL,con->con.glyph_size=0;
		return r;
	}
	dev_info(
		dev,"vconsole initialized with %"FMT_U64"x%"FMT_U64,
		con->con.cols_cnt,con->con.rows_cnt
	);
	RET(0);
}

static int screen_vconsole_remove(device*dev){
	struct screen_vconsole*con=dev?dev->data:NULL;
	int r;
	if(!con)return EINVAL;
	/* Stop log producers and the renderer before releasing the screen. */
	if((r=serial_logger_unregister(dev))!=0&&r!=ENOENT)return r;
	uintn_t flags=spinlock_lock_irqsave(&con->lock);
	con->stopping=true;
	spinlock_unlock_irqrestore(&con->lock,flags);
	if(con->worker){
		complete_all(&con->ready);
		do{r=task_join(con->worker,NULL);}while(r==EINTR);
		if(r)return r;
		con->worker=NULL;
	}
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
