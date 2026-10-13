/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC coincell/capacitor charger. */

#define TAG "qcom-coincell"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>

#define COINCELL_REG_RSET       0x44U
#define COINCELL_REG_VSET       0x45U
#define COINCELL_REG_ENABLE     0x46U
#define COINCELL_SETTING_MASK   0x03U
#define COINCELL_ENABLE         BIT(7)

static const uint32_t coincell_rset_map[]={2100,1700,1200,800};
static const uint32_t coincell_vset_map[]={2500,3200,3100,3000};

typedef struct qcom_coincell{
	device*dev;
	spmi_device spmi;
	uint16_t base;
}qcom_coincell;

static int coincell_selector(const uint32_t*table,size_t count,uint32_t value){
	for(size_t i=0;i<count;i++)if(table[i]==value)return (int)i;
	return -1;
}

static bool coincell_has_property(qcom_coincell*cell,const char*name){
	fdt tree=of_node_get_fdt(&cell->dev->of);
	return tree&&fdt_getprop(tree,cell->dev->of.node,name,NULL)!=NULL;
}

static int coincell_update(qcom_coincell*cell,unsigned offset,uint8_t mask,uint8_t value){
	if(unlikely(!cell||offset>UINT16_MAX-cell->base))return ERANGE;
	return spmi_update_bits(&cell->spmi,(uint16_t)(cell->base+offset),mask,value);
}

static int coincell_probe(device*dev){
	qcom_coincell*cell;
	uint32_t base,rset=0,vset=0;
	int r,rset_selector=-1,vset_selector=-1;
	bool have_rset,have_vset,disable;
	if(unlikely(!dev||!(cell=dev->data)||!dev->of.match))return EINVAL;
	memzero(cell,sizeof(*cell));
	cell->dev=dev;
	if((r=spmi_device_init(dev,&cell->spmi))!=0)return r;
	if((r=of_read_u32(&dev->of,"reg",&base))!=0)return r;
	if(base>UINT16_MAX-COINCELL_REG_ENABLE)return ERANGE;
	cell->base=(uint16_t)base;
	disable=coincell_has_property(cell,"qcom,charger-disable");
	if(disable)return coincell_update(cell,COINCELL_REG_ENABLE,COINCELL_ENABLE,0);
	have_rset=coincell_has_property(cell,"qcom,rset-ohms");
	have_vset=coincell_has_property(cell,"qcom,vset-millivolts");
	if(have_rset){
		if((r=of_read_u32(&dev->of,"qcom,rset-ohms",&rset))!=0)return r;
		rset_selector=coincell_selector(coincell_rset_map,ARRAY_SIZE(coincell_rset_map),rset);
		if(rset_selector<0)return EINVAL;
	}
	if(have_vset){
		if((r=of_read_u32(&dev->of,"qcom,vset-millivolts",&vset))!=0)return r;
		vset_selector=coincell_selector(coincell_vset_map,ARRAY_SIZE(coincell_vset_map),vset);
		if(vset_selector<0)return EINVAL;
	}
	if(have_rset&&(r=coincell_update(cell,COINCELL_REG_RSET,COINCELL_SETTING_MASK,(uint8_t)rset_selector))!=0)return r;
	if(have_vset&&(r=coincell_update(cell,COINCELL_REG_VSET,COINCELL_SETTING_MASK,(uint8_t)vset_selector))!=0)return r;
	if((r=coincell_update(cell,COINCELL_REG_ENABLE,COINCELL_ENABLE,COINCELL_ENABLE))!=0)return r;
	dev_info(dev,"Qualcomm coincell charger enabled%s%s",have_rset?" with configured resistance":"",have_vset?" and voltage":"");
	return 0;
}

static of_match coincell_matches[]={
	{"qcom,pm8998-coincell",NULL},
	{"qcom,pm8941-coincell",NULL},
	{NULL,NULL},
};

static driver coincell_driver={
	.id="qcom-coincell",
	.name="Qualcomm PMIC coincell charger",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_coincell),
	.probe=coincell_probe,
	.of=coincell_matches,
};

REGISTER_DRIVER(coincell_driver);
