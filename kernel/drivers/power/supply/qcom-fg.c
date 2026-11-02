/* SPDX-License-Identifier: GPL-2.0-only */
/* Gen3 telemetry from Linux qcom_fg.c; the bootloader owns the SRAM profile. */

#define TAG "qcom-fg"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/spmi.h>
#include<kernel/soc/qcom/pmic.h>
#include<kernel/power/power_supply.h>

typedef struct qcom_fg{
	device*dev;
	spmi_device spmi;
	uint16_t soc,batt;
	power_supply*psy;
	power_supply_desc desc;
	unsigned irqs[2];
	unsigned irq_count;
}qcom_fg;

static int fg_sample(qcom_fg*chip,uint16_t base,unsigned offset,uint16_t*value){
	uint8_t data[2];
	int r=spmi_read(&chip->spmi,base+offset,data,sizeof(data));
	if(!r)*value=data[0]|((uint16_t)data[1]<<8);
	return r;
}

static int fg_capacity(qcom_fg*chip,int*value){
	uint16_t raw;
	int r=fg_sample(chip,chip->soc,9,&raw);
	if(r)return r;
	unsigned cap=MIN(raw&255,raw>>8);
	*value=cap==0?0:cap==255?100:((cap-1)*98+126)/253+1;
	return 0;
}

static int fg_current(qcom_fg*chip,int*value){
	uint16_t raw;
	int r=fg_sample(chip,chip->batt,0xa2,&raw);
	if(!r)*value=(int64_t)(int16_t)raw*488281/1000;
	return r;
}

static int fg_get_property(power_supply*psy,enum power_supply_property property,union power_supply_propval*value){
	qcom_fg*chip=power_supply_get_drvdata(psy);
	uint16_t raw;
	int r,current,capacity;
	switch(property){
		case POWER_SUPPLY_PROP_TECHNOLOGY:value->intval=POWER_SUPPLY_TECHNOLOGY_LION;return 0;
		case POWER_SUPPLY_PROP_CAPACITY:return fg_capacity(chip,&value->intval);
		case POWER_SUPPLY_PROP_CURRENT_NOW:return fg_current(chip,&value->intval);
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:
			if((r=fg_sample(chip,chip->batt,0xa0,&raw))!=0)return r;
			value->intval=(uint64_t)raw*122070/1000;
			return 0;
		case POWER_SUPPLY_PROP_TEMP:
			if((r=fg_sample(chip,chip->batt,0x50,&raw))!=0)return r;
			value->intval=((raw&0x7ff)*10+2)/4-2730;
			return 0;
		case POWER_SUPPLY_PROP_STATUS:
			if((r=fg_capacity(chip,&capacity))!=0)return r;
			if((r=fg_current(chip,&current))!=0)return r;
			value->intval=capacity==100?POWER_SUPPLY_STATUS_FULL:current<0?POWER_SUPPLY_STATUS_CHARGING:
				current>0?POWER_SUPPLY_STATUS_DISCHARGING:POWER_SUPPLY_STATUS_NOT_CHARGING;
			return 0;
		default:return EINVAL;
	}
}

static bool fg_irq(unsigned irq,void*arg){
	qcom_fg*chip=arg;
	(void)irq;
	power_supply_changed(chip->psy);
	return true;
}

static int fg_irq_get(qcom_fg*chip,of_node*node,const char*name){
	int index=fdt_stringlist_search(of_node_get_fdt(node),node->node,"interrupt-names",name);
	irq_type type;
	unsigned irq;
	int r;
	if(index==-FDT_ERR_NOTFOUND)return 0;
	if(index<0||chip->irq_count>=ARRAY_SIZE(chip->irqs))return EINVAL;
	if((r=of_irq_get(node,index,&irq,&type))!=0)return r;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0)return r;
	if((r=irq_register(irq,fg_irq,chip,"qcom-fg"))!=0)return r;
	chip->irqs[chip->irq_count++]=irq;
	irq_enable(irq);
	return 0;
}

static int fg_remove(device*dev){
	qcom_fg*chip=dev->data;
	int r;
	while(chip->irq_count){
		unsigned irq=chip->irqs[chip->irq_count-1];
		irq_disable(irq);
		if((r=irq_unregister_handler(irq,fg_irq,chip))!=0&&r!=ENOENT)return r;
		chip->irq_count--;
	}
	if(chip->psy){
		if((r=power_supply_unregister(chip->psy))!=0)return r;
		chip->psy=NULL;
	}
	return 0;
}

static const enum power_supply_property fg_properties[]={
	POWER_SUPPLY_PROP_STATUS,POWER_SUPPLY_PROP_TECHNOLOGY,POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,POWER_SUPPLY_PROP_CURRENT_NOW,POWER_SUPPLY_PROP_TEMP,
};

static int fg_probe(device*dev){
	qcom_fg*chip=dev->data;
	of_node soc=dev->of,batt=dev->of;
	const qcom_spmi_pmic*pmic;
	uint32_t base;
	uint8_t subtype;
	int r;
	chip->dev=dev;
	if(!(pmic=qcom_pmic_get(dev)))return errno?:EPROBE_DEFER;
	if(pmic->subtype!=PMI8998_SUBTYPE&&pmic->subtype!=PM660_SUBTYPE)return ENODEV;
	if(of_is_compatible(&dev->of,"qcom,fg-gen3")){
		fdt tree=device_get_fdt(dev);
		int child;
		fdt_for_each_subnode(child,tree,dev->of.node){
			of_node node={.fdt=dev->of.fdt,.node=child};
			if(!of_is_enabled(&node))continue;
			if(of_read_u32_index(&node,"reg",0,&base)||base>0xff00)return EINVAL;
			if((r=spmi_device_init_at(dev,&chip->spmi,(uint16_t)base))!=0)return r;
			if((r=spmi_read(&chip->spmi,base+5,&subtype,1))!=0)return r;
			if(subtype==0x10){chip->soc=base;soc=node;}
			else if(subtype==0x11){chip->batt=base;batt=node;}
		}
	}else{
		if((r=spmi_device_init(dev,&chip->spmi))!=0)return r;
		if(of_read_u32_index(&dev->of,"reg",0,&base)||base>0xfe00)return EINVAL;
		chip->soc=base;
		chip->batt=base+0x100;
	}
	if(!chip->soc||!chip->batt)return ENODEV;
	if((r=spmi_read(&chip->spmi,chip->soc+5,&subtype,1))!=0)return r;
	if(subtype!=0x10)return ENODEV;
	chip->desc=(power_supply_desc){
		.name=dev->id,.type=POWER_SUPPLY_TYPE_BATTERY,.properties=fg_properties,
		.num_properties=ARRAY_SIZE(fg_properties),.get_property=fg_get_property,
	};
	power_supply_config config={.dev=dev,.of_node=&dev->of,.driver_data=chip};
	if(!(chip->psy=power_supply_register(dev,&chip->desc,&config)))return errno?:ENOMEM;
	if((r=fg_irq_get(chip,&soc,of_is_compatible(&dev->of,"qcom,fg-gen3")?"msoc-delta":"soc-delta"))!=0)goto fail;
	if(soc.node!=batt.node&&(r=fg_irq_get(chip,&batt,"batt-temp-delta"))!=0)goto fail;
	return 0;
fail:
	{
		int cleanup=fg_remove(dev);
		if(cleanup)dev->remove_pending=true;
		return cleanup?:r;
	}
}

static of_match fg_matches[]={
	{"qcom,fg-gen3",NULL},{"qcom,pmi8998-fg",NULL},{NULL,NULL},
};

static driver fg_driver={
	.id="qcom-fg",.name="Qualcomm Gen3 fuel gauge",.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_fg),.probe=fg_probe,.remove=fg_remove,.of=fg_matches,
};
REGISTER_DRIVER(fg_driver);
