/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Simple BUS driver
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<libfdt.h>
#include<stdbool.h>
#include<list.h>
#include<readable.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/bus/bus.h>

struct simple_bus_range_entry{
	uint64_t base;
	uint64_t target;
	uint64_t length;
};

static int simple_bus_translate(device*dev,uint64_t input,uint64_t*output){
	int length;
	if(unlikely(!dev||!dev->driver||!output))RET(EINVAL);
	list_ext**entries=(list_ext**)&dev->data,*l;
	*output=input;
	/* An empty ranges property maps the whole child space onto the parent's. */
	if(fdt_getprop(of_node_get_fdt(&dev->of),dev->of.node,"ranges",&length)&&!length)RET(0);
	if((l=list_first_ext(*entries)))do{
		LIST_DATA_DECLARE(ent,l,struct simple_bus_range_entry*);
		if(unlikely(!ent))continue;
		if(input<ent->base||input>ent->base+ent->length)continue;
		*output=(input-ent->base)+ent->target;
		RET(0);
	}while((l=list_next_ext(l)));
	RET(ENOENT);
}

static int simple_bus_probe(device*dev){
	int i;
	char buff[64];
	if(unlikely(!dev||!dev->driver))RET(EINVAL);
	struct simple_bus_range_entry ent;
	list_ext**entries=(list_ext**)&dev->data;
	for(i=0;of_get_ranges(
		&dev->of,i,&ent.base,
		&ent.target,&ent.length
	);i++){
		if(unlikely(ent.length<=0))continue;
		/* An identity window maps nothing, but a nested bus's addresses still pass through it. */
		if(ent.base==ent.target){
			if(unlikely(list_obj_add_new_dup(entries,&ent,sizeof(ent))!=0))EXRET(ENOMEM);
			continue;
		}
		dev_dbg(dev,"add translate entry %d: ",i);
		dev_dbg(
			dev,"    from 0x%08"FMT_H64" - 0x%08"FMT_H64"",
			ent.base,ent.base+ent.length
		);
		dev_dbg(
			dev,"    to   0x%08"FMT_H64" - 0x%08"FMT_H64,
			ent.target,ent.target+ent.length
		);
		dev_dbg(
			dev,"    size 0x%08"FMT_H64" / %"FMT_U64" bytes / %s",
			ent.length,ent.length,readable_float(buff,ent.length)
		);
		device_mem_add_locked(dev,ent.target,ent.length);
		if(unlikely(list_obj_add_new_dup(
			entries,&ent,sizeof(ent)
		)!=0))EXRET(ENOMEM);
	}
	RET(0);
}

static of_match simple_bus_of_match[]={
	{"simple-bus",NULL},
	/* Downstream IMEM: its children's addresses go through its ranges. */
	{"qcom,msm-imem",NULL},
	{NULL,NULL},
};

static struct bus_driver simple_bus={
	.driver = {
		.id        = "simple-bus",
		.name      = "Simple BUS",
		.type      = DRIVER_BUS,
		.probe     = simple_bus_probe,
		.of        = simple_bus_of_match,
		.features  = {
			.translatable = true,
			.bus_translate = true,
		},
	},
	.translate=simple_bus_translate,
};

REGISTER_DRIVER(simple_bus);
