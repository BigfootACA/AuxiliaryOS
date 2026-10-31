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
#include<kernel/video/color.h>
#include<kernel/video/area.h>
#include<kernel/video/font.h>
#include<kernel/video/screen.h>
#include<kernel/video/console.h>
#include<kernel/interaction/display/display.h>

struct screen_vconsole{
	vconsole con;
	int putc_fail;
};

static int screen_vconsole_putc(device*dev,bool nonblock,uint8_t c){
	int r;
	struct screen_vconsole*con;
	(void)nonblock;
	if(unlikely(!dev||!(con=dev->data)))RET(EINVAL);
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
	/* The log flush callback draws on the screen released below. */
	if((r=serial_logger_unregister(dev))!=0&&r!=ENOENT)return r;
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
