/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Simple Framebuffer video console
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<limits.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/driver/display.h>
#include<kernel/driver/clock.h>

typedef struct simplefb_device{
	display_device display;
	display_mode mode;
	clk**clocks;
	size_t clock_count;
}simplefb_device;

typedef struct simplefb_variant{
	const char*property;
	const char*const*values;
	size_t value_count;
}simplefb_variant;

static const struct{
	color_format fmt;
	const char*name;
}fmts[]={
	{FORMAT_BGR565,      "r5g6b5"},
	{FORMAT_ABGR1555,    "r5g5b5a1"},
	{FORMAT_BGRA5551,    "x1r5g5b5"},
	{FORMAT_BGRA5551,    "a1r5g5b5"},
	{FORMAT_BGR888,      "r8g8b8"},
	{FORMAT_BGRA8888,    "x8r8g8b8"},
	{FORMAT_BGRA8888,    "a8r8g8b8"},
	{FORMAT_RGBA8888,    "x8b8g8r8"},
	{FORMAT_RGBA8888,    "a8b8g8r8"},
	{FORMAT_BGRA1010102, "x2r10g10b10"},
	{FORMAT_BGRA1010102, "a2r10g10b10"},
};

static const char*const allwinner_pipelines[]={
	"de_be0-lcd0",
	"de_be0-lcd0-hdmi",
	"de_be0-lcd0-tve0",
	"de_be1-lcd0",
	"de_be1-lcd1-hdmi",
	"de_fe0-de_be0-lcd0",
	"de_fe0-de_be0-lcd0-hdmi",
	"de_fe0-de_be0-lcd0-tve0",
	"mixer0-lcd0",
	"mixer0-lcd0-hdmi",
	"mixer1-lcd1-hdmi",
	"mixer1-lcd1-tve",
};

static const simplefb_variant allwinner_simplefb={
	.property="allwinner,pipeline",.values=allwinner_pipelines,
	.value_count=ARRAYLEN(allwinner_pipelines),
};

static int simplefb_validate_variant(device*dev,
	const simplefb_variant*variant
){
	const char*value;
	if(!variant)return 0;
	if(unlikely(!(value=of_read_string(&dev->of,variant->property,NULL))))
		e_dev_err(EINVAL,dev,"missing %s",variant->property);
	for(size_t i=0;i<variant->value_count;i++)
		if(strcmp(value,variant->values[i])==0)return 0;
	e_dev_err(EINVAL,dev,"invalid %s value %s",variant->property,value);
}

static void simplefb_disable_clocks(simplefb_device*fb){
	if(!fb)return;
	for(size_t i=fb->clock_count;i;i--){
		clk_disable_unprepare(fb->clocks[i-1]);
		clk_put(fb->clocks[i-1]);
	}
	free(fb->clocks),fb->clocks=NULL,fb->clock_count=0;
}

static int simplefb_enable_clocks(device*dev,simplefb_device*fb){
	const void*property;
	fdt tree;
	int length,count,r;
	if(unlikely(!(tree=of_node_get_fdt(&dev->of))))RET(ENODEV);
	property=fdt_getprop(tree,dev->of.node,"clocks",&length);
	if(!property){
		if(length==-FDT_ERR_NOTFOUND)return 0;
		RET(EINVAL);
	}
	count=of_count_phandle_with_args(&dev->of,"clocks","#clock-cells");
	if(unlikely(count<=0||count>256))RET(count?:EINVAL);
	if(unlikely(!(fb->clocks=zalloc((size_t)count*sizeof(*fb->clocks)))))
		RET(ENOMEM);
	for(int i=0;i<count;i++){
		if(!(fb->clocks[i]=clk_get_index(dev,(unsigned)i))){r=errno?:ENODEV;goto fail;}
		if((r=clk_prepare_enable(fb->clocks[i]))!=0){
			clk_put(fb->clocks[i]),fb->clocks[i]=NULL;goto fail;
		}
		fb->clock_count++;
	}
	return 0;
fail:
	simplefb_disable_clocks(fb);
	return r;
}

static int simplefb_probe(device*dev){
	int r;
	char*format;
	simplefb_device*fb;
	const simplefb_variant*variant;
	color_format fmt=FORMAT_NONE;
	bool found=false;
	uint32_t width,height,stride;
	size_t bits,bytes,min_stride,required;
	if(unlikely(!dev||!dev->driver||!(fb=dev->data)))RET(EINVAL);
	variant=dev->of.match?dev->of.match->data:NULL;
	CHKRET(simplefb_validate_variant(dev,variant));
	if(unlikely(!dev->res||dev->res->length<=0))RET(ENODEV);
	if(unlikely(dev->res->next||dev->res->length<PAGE_SIZE))RET(ERANGE);
	if((r=of_read_u32(&dev->of,"width",&width))!=0)
		e_dev_err(EINVAL,dev,"read framebuffer width failed: %s",fdt_strerror(r));
	if((r=of_read_u32(&dev->of,"height",&height))!=0)
		e_dev_err(EINVAL,dev,"read framebuffer height failed: %s",fdt_strerror(r));
	if(!(format=of_read_string(&dev->of,"format",NULL)))
		e_dev_err(EINVAL,dev,"read framebuffer format failed");
	for(size_t i=0;i<ARRAYLEN(fmts);i++){
		if(strcmp(format,fmts[i].name)!=0)continue;
		fmt=fmts[i].fmt,found=true;
		break;
	}
	if(!found)e_dev_err(EINVAL,dev,"unknown framebuffer format %s",format);
	bits=color_format_bits(fmt);
	if(unlikely(!bits||(bits%8)))e_dev_err(EINVAL,dev,"invalid framebuffer format");
	bytes=bits/8;
	if(unlikely(!width||!height||width>SIZE_MAX/bytes))
		e_dev_err(EOVERFLOW,dev,"invalid framebuffer dimensions");
	min_stride=(size_t)width*bytes;
	if((of_read_u32(&dev->of,"stride",&stride))!=0){
		if(unlikely(min_stride>UINT32_MAX))
			e_dev_err(EOVERFLOW,dev,"framebuffer stride overflow");
		stride=(uint32_t)min_stride;
	}
	fb->mode=(display_mode){
		.id=0,.width=width,.height=height,.stride=stride,.format=fmt,
		.flags=DISPLAY_MODE_PREFERRED,
	};
	if((r=display_mode_required_size(&fb->mode,&required))!=0)
		e_dev_err(r,dev,"invalid framebuffer mode: %s",strerror(r));
	fb->mode.buffer_length=required;
	if(required>dev->res->length)
		e_dev_err(ENOSPC,dev,"framebuffer region too small");
	CHKRET(simplefb_enable_clocks(dev,fb));
	dev_info(
		dev,"Simple framebuffer %"FMT_U32"x%"FMT_U32" %s at 0x%"FMT_H64" (0x%"FMT_HN")",
		width,height,format,dev->res->real,(uintn_t)dev->res->base
	);
	if((r=display_device_init(
		&fb->display,dev,(void*)(uintptr_t)dev->res->base,required,
		&fb->mode,1,0
	))!=0)goto fail_clocks;
	if((r=screen_clear(&fb->display.screen))!=0)
		dev_warn(dev,"clear framebuffer failed: %s",strerror(r));
	return 0;
fail_clocks:
	simplefb_disable_clocks(fb);
	return r;
}

static of_match simplefb_of_match[]={
	{"allwinner,simple-framebuffer",&allwinner_simplefb},
	{"simple-framebuffer",NULL},
	{NULL,NULL},
};

static const display_ops simplefb_ops={0};

static display_driver simplefb_driver={
	.driver = {
		.id        = "simplefb",
		.name      = "Simple framebuffer",
		.type      = DRIVER_DISPLAY,
		.probe     = simplefb_probe,
		.data_size = sizeof(simplefb_device),
		.of        = simplefb_of_match,
		.features  = {
			.mmio = true,
			.early = true,
			.console = true,
			.translatable = true,
		},
	},
	.ops = &simplefb_ops,
};

REGISTER_DRIVER(simplefb_driver);
