/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Rockchip display-subsystem component coordinator. */

#define TAG "rockchip-display-subsystem"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/interaction/display/display.h>
#include"rockchip.h"

typedef struct rockchip_display_subsystem{
	device*dev;
	display_pipeline*pipeline;
	unsigned vop_count;
}rockchip_display_subsystem;

static int rockchip_display_subsystem_probe(device*dev){
	rockchip_display_subsystem*subsystem;
	of_phandle_args args;
	fdt tree;
	unsigned total=0,enabled=0,started=0;
	int r;
	if(unlikely(!dev||!(subsystem=dev->data)))RET(EINVAL);
	for(int index=0;;index++){
		device*vop;
		int parent;
		r=of_parse_phandle_with_fixed_args(&dev->of,"ports",0,index,&args);
		if(r==ENOENT)break;
		if(r)return r;
		total++;
		tree=of_node_get_fdt(&args.node);
		if(!tree)RET(ENODEV);
		parent=fdt_parent_offset(tree,args.node.node);
		if(parent<0)RET(ENODEV);
		if(!fdt_is_enabled(tree,parent))continue;
		enabled++;
		vop=device_find_by_node(tree,parent);
		if(!vop||!vop->driver)return EPROBE_DEFER;
		if(vop->status!=DEVICE_STARTED)return EPROBE_DEFER;
		started++;
	}
	if(!total||!enabled||started!=enabled)RET(ENODEV);
	if(!(subsystem->pipeline=rockchip_display_pipeline()))RET(EPROBE_DEFER);
	subsystem->dev=dev,subsystem->vop_count=started;
	dev_info(dev,"display subsystem ready: %u VOP, %zu CRTC(s)",started,subsystem->pipeline->crtc_count);
	return 0;
}

static int rockchip_display_subsystem_remove(device*dev){
	rockchip_display_subsystem*subsystem=dev?dev->data:NULL;
	if(unlikely(!subsystem))RET(EINVAL);
	subsystem->pipeline=NULL,subsystem->vop_count=0,subsystem->dev=NULL;
	return 0;
}

static const of_match rockchip_display_subsystem_of_match[]={
	{"rockchip,display-subsystem",NULL},
	{NULL,NULL},
};

static driver rockchip_display_subsystem_driver={
	.id="rockchip-display-subsystem",
	.name="Rockchip display subsystem",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(rockchip_display_subsystem),
	.probe=rockchip_display_subsystem_probe,
	.remove=rockchip_display_subsystem_remove,
	.of=(of_match*)rockchip_display_subsystem_of_match,
};

REGISTER_DRIVER(rockchip_display_subsystem_driver);
