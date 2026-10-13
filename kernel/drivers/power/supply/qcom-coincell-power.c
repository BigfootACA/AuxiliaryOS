/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PM8941-family coincell charger. */

#define TAG "qcom-coincell"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>

#define COINCELL_RSET   0x44U
#define COINCELL_VSET   0x45U
#define COINCELL_ENABLE 0x46U
#define COINCELL_ENABLE_BIT BIT(7)

typedef struct qcom_coincell{
	device*dev;
	spmi_device spmi;
	uint16_t base;
}qcom_coincell;

static int coincell_selector(const uint32_t*values,unsigned count,uint32_t value,uint8_t*selector){
	for(unsigned i=0;i<count;i++)if(values[i]==value){
		*selector=(uint8_t)i;
		return 0;
	}
	return EINVAL;
}

static bool coincell_property_present(device*dev,const char*name){
	fdt tree=device_get_fdt(dev);
	return tree&&fdt_getprop(tree,dev->of.node,name,NULL)!=NULL;
}

static int qcom_coincell_probe(device*dev){
	static const uint32_t rset_values[]={2100,1700,1200,800};
	static const uint32_t vset_values[]={2500,3200,3100,3000};
	qcom_coincell*cell;
	uint32_t base,value;
	uint8_t selector;
	bool disabled;
	int r;
	if(unlikely(!dev||!(cell=dev->data)))return EINVAL;
	cell->dev=dev;
	if((r=spmi_device_init(dev,&cell->spmi))!=0)return r;
	if(of_read_u32_index(&dev->of,"reg",0,&base)!=0||base>UINT16_MAX||base>UINT16_MAX-COINCELL_ENABLE)return EINVAL;
	cell->base=(uint16_t)base;
	disabled=coincell_property_present(dev,"qcom,charger-disable");
	if(disabled){
		r=spmi_update_bits(&cell->spmi,(uint16_t)(cell->base+COINCELL_ENABLE),COINCELL_ENABLE_BIT,0);
		if(!r)dev_info(dev,"Qualcomm coincell charger disabled");
		return r;
	}
	if(of_read_u32(&dev->of,"qcom,rset-ohms",&value)==0){
		if((r=coincell_selector(rset_values,ARRAY_SIZE(rset_values),value,&selector))!=0)return r;
		if((r=spmi_write(&cell->spmi,(uint16_t)(cell->base+COINCELL_RSET),&selector,1))!=0)return r;
	}
	if(of_read_u32(&dev->of,"qcom,vset-millivolts",&value)==0){
		if((r=coincell_selector(vset_values,ARRAY_SIZE(vset_values),value,&selector))!=0)return r;
		if((r=spmi_write(&cell->spmi,(uint16_t)(cell->base+COINCELL_VSET),&selector,1))!=0)return r;
	}
	r=spmi_update_bits(&cell->spmi,(uint16_t)(cell->base+COINCELL_ENABLE),COINCELL_ENABLE_BIT,COINCELL_ENABLE_BIT);
	if(!r)dev_info(dev,"Qualcomm coincell charger enabled at %#x",cell->base);
	return r;
}

static of_match qcom_coincell_matches[]={
	{"qcom,pm8998-coincell",NULL},
	{"qcom,pm8941-coincell",NULL},
	{NULL,NULL},
};

static driver qcom_coincell_driver={
	.id="qcom-coincell",
	.name="Qualcomm PMIC coincell charger",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_coincell),
	.probe=qcom_coincell_probe,
	.of=qcom_coincell_matches,
};

REGISTER_DRIVER(qcom_coincell_driver);
