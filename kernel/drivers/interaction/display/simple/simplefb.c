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
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>
#include<kernel/interaction/display/display.h>
#include<kernel/soc/clock.h>
#include<kernel/power/regulator.h>

typedef struct simplefb_device{
	display_device display;
	display_mode mode;
	clk**clocks;
	size_t clock_count;
	regulator**regulators;
	size_t regulator_count;
	size_t regulator_enabled;
	device_mem*memory;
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
	.property="allwinner,pipeline",
	.values=allwinner_pipelines,
	.value_count=ARRAYLEN(allwinner_pipelines),
};

static int simplefb_validate_variant(device*dev,const simplefb_variant*variant){
	const char*value;
	if(!variant)return 0;
	if(unlikely(!(value=of_read_string(&dev->of,variant->property,NULL))))
		e_dev_err(EINVAL,dev,"missing %s",variant->property);
	for(size_t i=0;i<variant->value_count;i++)
		if(strcmp(value,variant->values[i])==0)return 0;
	e_dev_err(EINVAL,dev,"invalid %s value %s",variant->property,value);
	return EINVAL;
}

static void simplefb_disable_clocks(simplefb_device*fb){
	if(!fb)return;
	for(size_t i=fb->clock_count;i;i--){
		clk_disable_unprepare(fb->clocks[i-1]);
		clk_put(fb->clocks[i-1]);
	}
	free(fb->clocks);
	fb->clocks=NULL;
	fb->clock_count=0;
}

static void simplefb_disable_regulators(simplefb_device*fb){
	if(!fb)return;
	for(size_t i=fb->regulator_enabled;i;i--)
		(void)regulator_disable(fb->regulators[i-1]);
	for(size_t i=0;i<fb->regulator_count;i++)regulator_put(fb->regulators[i]);
	free(fb->regulators);
	fb->regulators=NULL;
	fb->regulator_count=0;
	fb->regulator_enabled=0;
}

static bool simplefb_supply_name(fdt tree,const struct fdt_property*property,char*name,size_t size){
	static const char suffix[]="-supply";
	const char*property_name;
	size_t length,suffix_length=sizeof(suffix)-1;
	if(unlikely(!tree||!property||!name||!size))return false;
	property_name=fdt_string(tree,(int)fdt32_to_cpu(property->nameoff));
	if(!property_name)return false;
	length=strlen(property_name);
	if(length<=suffix_length||strcmp(property_name+length-suffix_length,suffix))return false;
	length-=suffix_length;
	if(length>=size)return false;
	memcpy(name,property_name,length);
	name[length]='\0';
	return true;
}

static int simplefb_enable_regulators(device*dev,simplefb_device*fb){
	const struct fdt_property*property;
	fdt tree=of_node_get_fdt(&dev->of);
	char name[128];
	int offset,length,r,count=0;
	if(unlikely(!tree))return ENODEV;
	fdt_for_each_property_offset(offset,tree,dev->of.node){
		property=fdt_get_property_by_offset(tree,offset,&length);
		if(property&&simplefb_supply_name(tree,property,name,sizeof(name)))count++;
	}
	if(!count)return 0;
	if(count>256)return E2BIG;
	fb->regulators=zalloc((size_t)count*sizeof(*fb->regulators));
	if(!fb->regulators)return ENOMEM;
	fdt_for_each_property_offset(offset,tree,dev->of.node){
		property=fdt_get_property_by_offset(tree,offset,&length);
		if(!property||!simplefb_supply_name(tree,property,name,sizeof(name)))continue;
		if(!(fb->regulators[fb->regulator_count]=regulator_get(dev,name))){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
		fb->regulator_count++;
	}
	for(;fb->regulator_enabled<fb->regulator_count;fb->regulator_enabled++)
		if((r=regulator_enable(fb->regulators[fb->regulator_enabled]))!=0)goto fail;
	return 0;
fail:
	simplefb_disable_regulators(fb);
	return r;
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
	if(unlikely(count<0))RET(-count);
	if(unlikely(!count||count>256))RET(EINVAL);
	if(unlikely(!(fb->clocks=zalloc((size_t)count*sizeof(*fb->clocks)))))
		RET(ENOMEM);
	for(int i=0;i<count;i++){
		if(!(fb->clocks[fb->clock_count]=clk_get_index(dev,(unsigned)i))){
			r=errno?:ENODEV;
			if(r==EPROBE_DEFER)goto fail;
			dev_warn(dev,"clock %d unavailable: %s",i,strerror(r));
			continue;
		}
		fb->clock_count++;
	}
	/*
	 * As Linux simplefb_clocks_enable(): a clock that cannot be enabled
	 * (an orphan whose provider is gone) is dropped on its own; the ones
	 * already keeping the firmware scanout alive stay on.
	 */
	for(size_t i=0;i<fb->clock_count;){
		if((r=clk_prepare_enable(fb->clocks[i]))==0){
			i++;
			continue;
		}
		dev_warn(
			dev,"enable clock %s failed: %s",
			fb->clocks[i]->hw&&fb->clocks[i]->hw->name?fb->clocks[i]->hw->name:"?",strerror(r)
		);
		clk_put(fb->clocks[i]);
		fb->clock_count--;
		memmove(&fb->clocks[i],&fb->clocks[i+1],(fb->clock_count-i)*sizeof(*fb->clocks));
		fb->clocks[fb->clock_count]=NULL;
	}
	return 0;
fail:
	/* Nothing is enabled yet: only drop the references. */
	for(size_t i=0;i<fb->clock_count;i++)clk_put(fb->clocks[i]);
	free(fb->clocks);
	fb->clocks=NULL;
	fb->clock_count=0;
	return r;
}

static device_mem*simplefb_find_memory(device*dev,uint64_t physical,uint64_t length){
	device_mem*memory;
	if(unlikely(!dev||!length||physical>UINTN_MAX||length>UINTN_MAX))return NULL;
	for(memory=dev->res;memory;memory=memory->next)
		if(memory->real==physical&&memory->length==length)return memory;
	return device_mem_add_locked(dev,(uintptr_t)physical,(uintn_t)length);
}

static int simplefb_get_memory(device*dev,simplefb_device*fb){
	of_phandle_args args;
	uint64_t physical,length;
	int r;
	if((r=of_parse_phandle_with_fixed_args(&dev->of,"memory-region",0,0,&args))==0){
		if((r=of_reserved_memory_claim(&args.node)))return r;
		if(unlikely(of_address_to_resource(&args.node,0,&physical,&length)!=0||!length))return EINVAL;
		if(unlikely(of_get_reg(&args.node,1,NULL,NULL)))return EINVAL;
		if(!(fb->memory=simplefb_find_memory(dev,physical,length)))return errno?:ENOMEM;
		if(dev->res&&dev->res!=fb->memory)dev_warn(dev,"preferring memory-region over reg property");
		return 0;
	}
	if(r!=ENOENT)return r;
	if(unlikely(!dev->res||dev->res->length<=0))return ENODEV;
	if(unlikely(dev->res->next))return EINVAL;
	fb->memory=dev->res;
	return 0;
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
	/* The native display driver owns (and has reset) the scanout hardware. */
	if(display_firmware_framebuffers_retired())return ENODEV;
	variant=dev->of.match?dev->of.match->data:NULL;
	CHKRET(simplefb_validate_variant(dev,variant));
	CHKRET(simplefb_get_memory(dev,fb));
	if(unlikely(fb->memory->length<PAGE_SIZE))RET(ERANGE);
	if((r=of_read_u32(&dev->of,"width",&width))!=0)
		e_dev_err(EINVAL,dev,"read framebuffer width failed: %s",fdt_strerror(r));
	if((r=of_read_u32(&dev->of,"height",&height))!=0)
		e_dev_err(EINVAL,dev,"read framebuffer height failed: %s",fdt_strerror(r));
	if(!(format=of_read_string(&dev->of,"format",NULL)))
		e_dev_err(EINVAL,dev,"read framebuffer format failed");
	for(size_t i=0;i<ARRAYLEN(fmts);i++){
		if(strcmp(format,fmts[i].name)!=0)continue;
		fmt=fmts[i].fmt;
		found=true;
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
		.id=0,
		/* Firmware scanout has no pulse source; the core grants on demand. */
		.refresh_millihz=0,
		.width=width,
		.height=height,
		.stride=stride,
		.format=fmt,
		.flags=DISPLAY_MODE_PREFERRED,
	};
	if((r=display_mode_required_size(&fb->mode,&required))!=0)
		e_dev_err(r,dev,"invalid framebuffer mode: %s",strerror(r));
	fb->mode.buffer_length=required;
	if(required>fb->memory->length)
		e_dev_err(ENOSPC,dev,"framebuffer region too small");
	/* A boot console runs on the firmware's display state until providers exist. */
	if((r=simplefb_enable_clocks(dev,fb))!=0){
		if(!dev->features.early)return r;
		/* The boot clock handoff protects them from the moment their providers register. */
		if(r==EPROBE_DEFER)dev_info(dev,"clocks not registered yet, the boot clock handoff holds them");
		else dev_warn(dev,"clocks unavailable, keeping firmware state: %s",strerror(r));
	}
	if((r=simplefb_enable_regulators(dev,fb))!=0){
		if(!dev->features.early)goto fail_clocks;
		dev_warn(dev,"regulators unavailable, keeping firmware state: %s",strerror(r));
	}
	dev_info(
		dev,"Simple framebuffer %"FMT_U32"x%"FMT_U32" %s at 0x%"FMT_H64" (0x%"FMT_HN")",
		width,height,format,fb->memory->real,(uintn_t)fb->memory->base
	);
	if((r=display_device_init(
		&fb->display,dev,(void*)(uintptr_t)fb->memory->base,required,
		&fb->mode,1,0
	))!=0)goto fail_regulators;
	return 0;
fail_regulators:
	simplefb_disable_regulators(fb);
fail_clocks:
	simplefb_disable_clocks(fb);
	return r;
}

static int simplefb_remove(device*dev){
	simplefb_device*fb;
	int r;
	if(unlikely(!dev||!(fb=dev->data)))return EINVAL;
	if((r=display_device_unregister(&fb->display))!=0)return r;
	simplefb_disable_regulators(fb);
	simplefb_disable_clocks(fb);
	fb->memory=NULL;
	return 0;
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
		.remove    = simplefb_remove,
		.data_size = sizeof(simplefb_device),
		.of        = simplefb_of_match,
		.features  = {
			.mmio = true,
			.write_combine = true,
			.early = true,
			.console = true,
			.translatable = true,
		},
	},
	.ops = &simplefb_ops,
};

REGISTER_DRIVER(simplefb_driver);
