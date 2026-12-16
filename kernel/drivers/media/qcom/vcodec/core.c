// SPDX-License-Identifier: GPL-2.0-only
/*
 * Driver entry. V1: probe identifies the SoC table and checks that the
 * device tree names every clock the table needs, then declines the device;
 * nothing is powered and no media device is registered. The driver is
 * registered only with VIDEO_QCOM_VCODEC_CORE, which stays off until the
 * firmware and session paths land (design §14).
 */
#define TAG "qcom-vcodec"
#include<errno.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/of-match.h>
#include<kernel/media/core.h>
#include"vcodec-internal.h"

/* Every name of list appears in the node's names property. */
static int names_present(fdt tree,int node,const char*prop,const char*const*list){
	for(;list&&*list;list++){
		if(fdt_stringlist_search(tree,node,prop,*list)<0)return ENOENT;
	}
	return 0;
}

int vcodec_core_start(vcodec_core*core){
	(void)core;
	return ENOSYS;		/* power on, firmware, boot, SYS_INIT: design §4, §7.1 */
}

void vcodec_core_fail(vcodec_core*core,int error){
	if(!core)return;
	core->state=VCODEC_CORE_FAILED;		/* recovery: design §8, work package F */
	core->error=error;
}

void vcodec_core_sys_error(vcodec_core*core,int error){
	if(!core)return;
	core->sys_errors++;
	/* One line per error; the SFR dump and the recovery come with work package F (design §8). */
	if(core->dev)dev_warn(core->dev,"firmware system error %d: video codec stopped",error);
	if(core->media)media_device_fail(core->media,ESHUTDOWN);
	vcodec_core_fail(core,error);
}

/* Unused until VIDEO_QCOM_VCODEC_CORE registers the driver; still type-checked. */
__attribute__((unused)) static int vcodec_probe(device*dev){
	struct vcodec_platform platform;
	fdt tree;
	int r;
	if(!dev||!(tree=device_get_fdt(dev)))return ENODEV;
	if((r=vcodec_of_parse(tree,dev->of.node,&platform)))return r;
	if(!platform.soc)return ENODEV;
	/* Upstream bindings name their clocks; downstream ones use a name map (work package C). */
	r=names_present(tree,dev->of.node,"clock-names",platform.soc->clocks);
	dev_debug(dev,"%s video codec (%s), firmware %s, clocks %s: core not enabled yet",
		platform.soc->name,platform.soc->hfi==VCODEC_HFI_GEN1?"HFI gen1":"HFI gen2",
		platform.firmware,r?"named differently":"present");
	return ENODEV;
}

#ifdef CONFIG_VIDEO_QCOM_VCODEC_CORE
static of_match vcodec_driver_matches[]={
	{"qcom,sdm845-venus",NULL},
	{"qcom,sdm845-venus-v2",NULL},
	{"qcom,sm8550-iris",NULL},
	{"qcom,sm8650-iris",NULL},
	{"qcom,sm8750-iris",NULL},
	{"qcom,sdm845-vidc",NULL},
	{"qcom,sm8750-vidc-v2",NULL},
	{NULL,NULL},
};

static driver vcodec_driver={
	.id="qcom-vcodec",
	.name="Qualcomm video codec (Venus/Iris)",
	.type=DRIVER_GENERIC,
	.of=vcodec_driver_matches,
	.features={.mmio=true,.irq=true},
	.probe=vcodec_probe,
};

REGISTER_DRIVER(vcodec_driver);
#endif
