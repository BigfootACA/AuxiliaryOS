/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm RPMh RSC driver lifecycle. */

#define TAG "qcom-rpmh-rsc"
#include"rpmh-rsc.h"

static int rpmh_rsc_probe(device*dev){
	rpmh_rsc*rsc;
	device_mem*resource,*tcs_resource;
	uint32_t value,id,tcs_offset;
	char resource_name[16];
	bool legacy;
	int r;
	if(unlikely(!dev||(rsc=dev->data)==NULL))RET(EINVAL);
	*rsc=(rpmh_rsc){.dev=dev};
	if(of_read_u32(&dev->of,"qcom,drv-id",&value)!=0||value>5U)
		RET(EINVAL);
	rsc->driver_id=(uint8_t)value;
	legacy=of_is_compatible(&dev->of,"qcom,tcs-drv");
	if(legacy){
		resource=dev->res;
		if(!resource||!(tcs_resource=resource->next))RET(ENODEV);
		rsc->tcs_base=(uint8_t*)(uintptr_t)tcs_resource->base;
		rsc->tcs_size=tcs_resource->length;
	}else{
		snprintf(resource_name,sizeof(resource_name),"drv-%u",value);
		if(!(resource=rpmh_resource_by_name(dev,resource_name)))RET(ENODEV);
		if(of_read_u32(&dev->of,"qcom,tcs-offset",&tcs_offset)!=0)RET(EINVAL);
		if(tcs_offset>=resource->length)RET(ERANGE);
		rsc->tcs_base=(uint8_t*)(uintptr_t)(resource->base+tcs_offset);
		rsc->tcs_size=resource->length-tcs_offset;
	}
	rsc->base=(uint8_t*)(uintptr_t)resource->base;
	rsc->size=resource->length;
	if(rsc->size<0x10U||rsc->tcs_size<sizeof(uint32_t))RET(ERANGE);
	id=rpmh_read(rsc,RPMH_DRV_ID);
	rsc->major=(id>>16)&0xffU;
	rsc->minor=(id>>8)&0xffU;
	rsc->registers=rsc->major>=3?&rpmh_layout_v3:&rpmh_layout_v2;
	spinlock_init(&rsc->lock);
	if((r=rpmh_parse_tcs_config(rsc))!=0)return r;
	/* Completion is polled, so keep hardware IRQ delivery masked. Status and
	* command completion bits remain observable without a CPU interrupt. */
	if((r=rpmh_tcs_checked_write(rsc,rsc->registers->irq_enable,0))!=0)return r;
	if((r=rpmh_register_controller(rsc))!=0)return r;
	dev_info(dev,"Qualcomm RPMh RSC v%u.%u, drv %u, %u TCSes",rsc->major,rsc->minor,rsc->driver_id,rsc->total_tcs);
	return 0;
}

static int rpmh_rsc_remove(device*dev){
	rpmh_rsc*rsc=dev?dev->data:NULL;
	if(rsc)
		return rpmh_unregister_controller(rsc);
	return EINVAL;
}

static const of_match rpmh_rsc_of_match[]={
	{"qcom,rpmh-rsc",NULL},
	{"qcom,sdm845-rpmh-apps-rsc",NULL},
	{"qcom,tcs-drv",NULL},
	{NULL,NULL},
};

static driver rpmh_rsc_driver={
	.id="qcom-rpmh-rsc",
	.name="Qualcomm RPMh RSC",
	.type=DRIVER_BUS,
	.data_size=sizeof(rpmh_rsc),
	.probe=rpmh_rsc_probe,
	.remove=rpmh_rsc_remove,
	.of=(of_match*)rpmh_rsc_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(rpmh_rsc_driver);
