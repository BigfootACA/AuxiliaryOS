/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Simple Framebuffer video console
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<errno.h>
#include<stdbool.h>
#include<stddef.h>
#include<limits.h>
#include<libfdt.h>
#include<kernel/fdt.h>
#include<kernel/of.h>
#include<kernel/log.h>
#include<kernel/sections.h>
#include<kernel/initdata.h>
#include<kernel/driver.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>

static struct{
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

static int simplefb_probe(device*dev){
	int r;
	char*format;
	screen*scr;
	color_format fmt;
	bool found=false;
	uint32_t width,height,stride;
	size_t bits,bytes,min_stride,required;
	if(unlikely(!dev||!dev->driver||!(scr=dev->data)))RET(EINVAL);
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
	if(width<=0||height<=0)e_dev_err(EINVAL,dev,"invalid framebuffer size");
	bits=color_format_bits(fmt);
	if(unlikely(!bits||(bits%8)))e_dev_err(EINVAL,dev,"invalid framebuffer format");
	bytes=bits/8;
	if(unlikely(width>SIZE_MAX/bytes))
		e_dev_err(EOVERFLOW,dev,"framebuffer stride overflow");
	min_stride=(size_t)width*bytes;
	if((of_read_u32(&dev->of,"stride",&stride))!=0){
		if(unlikely(min_stride>UINT32_MAX))
			e_dev_err(EOVERFLOW,dev,"framebuffer stride overflow");
		stride=(uint32_t)min_stride;
	}
	if(stride<min_stride)e_dev_err(EINVAL,dev,"framebuffer stride too small");
	if(unlikely(height>SIZE_MAX/stride))
		e_dev_err(EOVERFLOW,dev,"framebuffer size overflow");
	required=(size_t)stride*height;
	if(required>dev->res->length)e_dev_err(EINVAL,dev,"framebuffer region too small");
	dev_info(
		dev,"Simple framebuffer %"FMT_U32"x%"FMT_U32" %s at 0x%"FMT_H64" (0x%"FMT_HN")",
		width,height,format,dev->res->real,(uintn_t)dev->res->base
	);
	scr->buffer=(void*)(uintptr_t)dev->res->base;
	scr->buffer_size=required;
	scr->stride=stride,scr->format=fmt;
	scr->width=width,scr->height=height;
	RET(screen_clear(scr));
}

static of_match simplefb_of_match[]={
	{"simple-framebuffer",NULL},
	{NULL,NULL},
};

static driver simplefb={
	.id        = "simplefb",
	.name      = "Simple framebuffer",
	.type      = DRIVER_DISPLAY,
	.probe     = simplefb_probe,
	.data_size = sizeof(screen),
	.of        = simplefb_of_match,
	.features  = {
		.mmio = true,
		.early = true,
		.console = true,
		.translatable = true,
	},
};

REGISTER_DRIVER(simplefb);
