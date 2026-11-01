/* SPDX-License-Identifier: GPL-2.0-only */
/* SMB1355 parallel charging, using the downstream register layout. */

#define TAG "qcom-smb1355"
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
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/core/regmap.h>
#include<kernel/power/power_supply.h>

#define SMB1355_REVID_MFG_ID_SPARE_REG 0x01ffU
#define SMB1355_CHGR_CHARGING_ENABLE_CMD_REG 0x1042U
#define SMB1355_CHARGING_ENABLE_CMD_BIT BIT(0)
#define SMB1355_BATTERY_STATUS_3_REG 0x100cU
#define SMB1355_BATTERY_STATUS_3_CHARGING_BIT BIT(3)
#define SMB1355_CHGR_CFG2_REG 0x1051U
#define SMB1355_CHG_EN_SRC_BIT BIT(7)
#define SMB1355_CHG_EN_POLARITY_BIT BIT(6)
#define SMB1355_CFG_REG 0x1053U
#define SMB1355_FAST_CHARGE_CURRENT_CFG_REG 0x1061U
/* 25 mA per fast-charge-current code. */
#define SMB1355_FAST_CHARGE_CURRENT_STEP_UA 25000U
#define SMB1355_CHGR_BATTOV_CFG_REG 0x1070U
/* Battery-overvoltage threshold: 2.45 V base, 10 mV per code. */
#define SMB1355_CHGR_BATTOV_MIN_UV 2450000U
#define SMB1355_CHGR_BATTOV_MAX_UV 5000000U
#define SMB1355_CHGR_BATTOV_STEP_UV 10000U
#define SMB1355_CHGR_PRE_TO_FAST_THRESHOLD_CFG_REG 0x1074U
#define SMB1355_BATIF_ENG_SMISC_CFG_REG 0x1272U
#define SMB1355_BATIF_CFG_SMISC_BATID_REG 0x1273U
#define SMB1355_ANA2_TR_SBQ_ICL_1X_REF_OFFSET_REG 0x11f5U
#define SMB1355_BATIF_ENG_SCMISC_CFG_REG 0x12c1U
#define SMB1355_BATIF_ENG_SCMISC_SPARE1_REG 0x12c2U
#define SMB1355_BATIF_ENG_SCMISC_SEC_ACCESS_REG 0x12d0U
#define SMB1355_BATIF_ENG_SCMISC_SEC_ACCESS_KEY 0xa5U
#define SMB1355_BATIF_ENG_SMISC_DIETEMP_REG 0x12c0U
#define SMB1355_USBIN_CURRENT_LIMIT_CFG_REG 0x1370U
/* USB input current: 100 mA base, 30 mA per code. */
#define SMB1355_USBIN_CURRENT_LIMIT_MIN_UA 100000U
#define SMB1355_USBIN_CURRENT_LIMIT_STEP_UA 30000U
#define SMB1355_USB_TR_SCPATH_ICL_1X_GAIN_REG 0x13f2U
#define SMB1355_ANA1_ENG_SREFGEN_CFG2_REG 0x14c1U
#define SMB1355_MISC_STATUS_REG 0x160bU
#define SMB1355_BANDGAP_ENABLE_REG 0x1642U
#define SMB1355_BANDGAP_ENABLE_CMD_BIT BIT(0)
#define SMB1355_BARK_BITE_WDOG_PET_REG 0x1643U
#define SMB1355_BARK_BITE_WDOG_PET_BIT BIT(0)
#define SMB1355_CLOCK_REQUEST_REG 0x1644U
#define SMB1355_CLOCK_REQUEST_CMD_BIT BIT(0)
#define SMB1355_WD_CFG_REG 0x1651U
#define SMB1355_WDOG_TIMER_EN_BIT BIT(0)
#define SMB1355_WDOG_TIMER_EN_ON_PLUGIN_BIT BIT(1)
#define SMB1355_BITE_WDOG_INT_EN_BIT BIT(5)
#define SMB1355_BARK_WDOG_INT_EN_BIT BIT(6)
#define SMB1355_SNARL_BARK_BITE_WD_CFG_REG 0x1653U
#define SMB1355_BITE_WDOG_TIMEOUT_MASK 3U
/* Downstream timeout code 3 is an 8-second bite. */
#define SMB1355_BITE_WDOG_TIMEOUT_8S 3U
#define SMB1355_BITE_WDOG_DISABLE_CHARGING_BIT BIT(7)
#define SMB1355_MISC_CHGR_TRIM_OPTIONS_REG 0x1655U
#define SMB1355_MISC_THERMREG_SRC_CFG_REG 0x1670U
#define SMB1355_MISC_CUST_SDCDC_CLK_CFG_REG 0x16a0U
#define SMB1355_MISC_CUST_SDCDC_ILIMIT_CFG_REG 0x16a1U
#define SMB1355_MISC_ENG_SDCDC_INPUT_CURRENT_CFG1_REG 0x16c8U
#define SMB1355_MISC_ENG_SDCDC_INPUT_CURRENT_CFG2_REG 0x16c9U
#define SMB1355_MISC_ENG_SDCDC_RESERVE3_REG 0x16cbU
#define SMB1355_SEC_ACCESS_OFFSET 0xd0U
#define SMB1355_SEC_ACCESS_KEY 0xa5U
#define SMB1355_BATT_OV_OFFSET_UV 100000U
#define SMB1355_WATCHDOG_PET_MS 4000U

typedef struct smb1355{
	device*dev;
	regmap*map;
	power_supply*psy;
	power_supply_desc desc;
	unsigned irqs[3];
	unsigned irq_count,wdog_irq;
	mutex lock;
	delayed_work watchdog;
	unsigned fcc_max,icl_max,fv_max;
	bool enabled,stopping,initialized,available;
	bool usb_input;
}smb1355;

static int smb1355_update(smb1355*chip,unsigned reg,unsigned mask,unsigned value){
	int r;
	if((reg&255)>=0xa0||reg==SMB1355_CLOCK_REQUEST_REG)
		if((r=regmap_write(chip->map,(reg&0xff00)|SMB1355_SEC_ACCESS_OFFSET,
			SMB1355_SEC_ACCESS_KEY))!=0)return r;
	return regmap_update_bits(chip->map,reg,mask,value);
}

static int smb1355_enable(smb1355*chip,bool enable){
	int r,first=0;
	if(enable){
		uint32_t fcc;
		if(chip->stopping||!chip->available)return ENODEV;
		if((r=regmap_read(chip->map,SMB1355_FAST_CHARGE_CURRENT_CFG_REG,&fcc))!=0)return r;
		if(!fcc)return EINVAL;
		if((r=smb1355_update(chip,SMB1355_BANDGAP_ENABLE_REG,
			SMB1355_BANDGAP_ENABLE_CMD_BIT,SMB1355_BANDGAP_ENABLE_CMD_BIT))!=0)goto fail;
		if((r=regmap_write(chip->map,SMB1355_BARK_BITE_WDOG_PET_REG,
			SMB1355_BARK_BITE_WDOG_PET_BIT))!=0)goto fail;
		if((r=smb1355_update(chip,SMB1355_WD_CFG_REG,SMB1355_WDOG_TIMER_EN_BIT,
			SMB1355_WDOG_TIMER_EN_BIT))!=0)goto fail;
		if((r=regmap_write(chip->map,SMB1355_CHGR_CHARGING_ENABLE_CMD_REG,
			SMB1355_CHARGING_ENABLE_CMD_BIT))!=0)goto fail;
		chip->enabled=true;
		mod_delayed_work(system_wq,&chip->watchdog,SMB1355_WATCHDOG_PET_MS);
		return 0;
fail:
		first=r;
	}
	if((r=regmap_write(chip->map,SMB1355_CHGR_CHARGING_ENABLE_CMD_REG,0))!=0)return first?:r;
	chip->enabled=false;
	if((r=smb1355_update(chip,SMB1355_WD_CFG_REG,SMB1355_WDOG_TIMER_EN_BIT,0))!=0)first=first?:r;
	if((r=smb1355_update(chip,SMB1355_BANDGAP_ENABLE_REG,
		SMB1355_BANDGAP_ENABLE_CMD_BIT,0))!=0)first=first?:r;
	return first;
}

static void smb1355_watchdog(work_struct*work){
	smb1355*chip=container_of(to_delayed_work(work),smb1355,watchdog);
	mutex_lock_uninterruptible(&chip->lock);
	if(chip->enabled&&!chip->stopping){
		uint32_t status;
		int r=regmap_read(chip->map,SMB1355_MISC_STATUS_REG,&status);
		if(!r&&(status&3)==3)r=regmap_write(chip->map,SMB1355_BARK_BITE_WDOG_PET_REG,
			SMB1355_BARK_BITE_WDOG_PET_BIT);
		if(r||(status&3)!=3)(void)smb1355_enable(chip,false);
		if(chip->enabled)mod_delayed_work(system_wq,&chip->watchdog,SMB1355_WATCHDOG_PET_MS);
		power_supply_changed(chip->psy);
	}
	mutex_unlock(&chip->lock);
}

static int smb1355_limit(of_node*node,const char*name,unsigned min,unsigned max,unsigned*out){
	uint32_t value;
	int r=of_read_u32(node,name,&value);
	if(r==-FDT_ERR_NOTFOUND)return EINVAL;
	else if(r)return EINVAL;
	if(value<min||value>max)return ERANGE;
	*out=value;
	return 0;
}

static int smb1355_set_fv(smb1355*chip,unsigned fv){
	if(fv<SMB1355_CHGR_BATTOV_MIN_UV||fv>chip->fv_max||
		fv>SMB1355_CHGR_BATTOV_MAX_UV-SMB1355_BATT_OV_OFFSET_UV)return ERANGE;
	return regmap_write(chip->map,SMB1355_CHGR_BATTOV_CFG_REG,
		(fv+SMB1355_BATT_OV_OFFSET_UV-SMB1355_CHGR_BATTOV_MIN_UV)/
		SMB1355_CHGR_BATTOV_STEP_UV);
}

static int smb1355_set_charge_voltage(power_supply*psy,unsigned fv){
	smb1355*chip=power_supply_get_drvdata(psy);
	int r;
	mutex_lock_uninterruptible(&chip->lock);
	r=chip->stopping||!chip->available?ENODEV:smb1355_set_fv(chip,fv);
	mutex_unlock(&chip->lock);
	return r;
}

static int smb1355_init(smb1355*chip){
	of_node*node=&chip->dev->of;
	unsigned temp=90;
	bool ctm=of_read_bool(node,"qcom,enable-ctm");
	int r;
	if((r=of_read_u32(node,"qcom,die-temp-threshold-degc",&temp))==
		-FDT_ERR_NOTFOUND)temp=90;
	else if(r||temp<34||temp>97)return EINVAL;
	chip->initialized=true;
	if((r=smb1355_enable(chip,false))!=0)return r;
	const struct{unsigned reg,mask,value;}sequence[]={
		{SMB1355_CLOCK_REQUEST_REG,SMB1355_CLOCK_REQUEST_CMD_BIT,SMB1355_CLOCK_REQUEST_CMD_BIT},
		{SMB1355_WD_CFG_REG,SMB1355_WDOG_TIMER_EN_BIT|SMB1355_WDOG_TIMER_EN_ON_PLUGIN_BIT|
			SMB1355_BITE_WDOG_INT_EN_BIT|SMB1355_BARK_WDOG_INT_EN_BIT,
			SMB1355_BITE_WDOG_INT_EN_BIT|SMB1355_BARK_WDOG_INT_EN_BIT},
		{SMB1355_SNARL_BARK_BITE_WD_CFG_REG,SMB1355_BITE_WDOG_DISABLE_CHARGING_BIT|
			SMB1355_BITE_WDOG_TIMEOUT_MASK,SMB1355_BITE_WDOG_DISABLE_CHARGING_BIT|
			SMB1355_BITE_WDOG_TIMEOUT_8S},
		{SMB1355_CHGR_CFG2_REG,SMB1355_CHG_EN_SRC_BIT|SMB1355_CHG_EN_POLARITY_BIT,0},
		{SMB1355_FAST_CHARGE_CURRENT_CFG_REG,255,0},{SMB1355_BATIF_ENG_SMISC_CFG_REG,0x3f,0},
		{SMB1355_CFG_REG,1,1},{SMB1355_CHGR_PRE_TO_FAST_THRESHOLD_CFG_REG,7,0},
		{SMB1355_BATIF_ENG_SMISC_DIETEMP_REG,0x3f,temp-34},
		/* Hardware die mitigation remains active without a software thermal voter. */
		{SMB1355_MISC_THERMREG_SRC_CFG_REG,7,1|(ctm?2:0)},
		{SMB1355_BATIF_ENG_SCMISC_SPARE1_REG,6,2|(ctm?4:0)},
		{SMB1355_BATIF_CFG_SMISC_BATID_REG,4,0},{SMB1355_MISC_CHGR_TRIM_OPTIONS_REG,4,ctm?4:0},
		{SMB1355_ANA1_ENG_SREFGEN_CFG2_REG,1,1},
		{SMB1355_MISC_CUST_SDCDC_ILIMIT_CFG_REG,8,8},
	};
	for(unsigned i=0;i<ARRAY_SIZE(sequence);i++)
		if((r=smb1355_update(chip,sequence[i].reg,sequence[i].mask,sequence[i].value))!=0)return r;
	if(ctm&&(r=regmap_write(chip->map,SMB1355_BATIF_ENG_SCMISC_SEC_ACCESS_REG,
		SMB1355_BATIF_ENG_SCMISC_SEC_ACCESS_KEY))!=0)return r;
	if(ctm&&(r=regmap_write(chip->map,SMB1355_BATIF_ENG_SCMISC_CFG_REG,0))!=0)return r;
	if(chip->usb_input){
		const struct{unsigned reg,mask,value;}usb[]={
			{SMB1355_MISC_CUST_SDCDC_CLK_CFG_REG,15,3},
			{SMB1355_MISC_ENG_SDCDC_RESERVE3_REG,31,16},
			{SMB1355_MISC_ENG_SDCDC_INPUT_CURRENT_CFG1_REG,0xfc,0x30},
			{SMB1355_MISC_ENG_SDCDC_INPUT_CURRENT_CFG2_REG,0x8f,0x8c},
			{SMB1355_ANA2_TR_SBQ_ICL_1X_REF_OFFSET_REG,31,0},
			{SMB1355_USB_TR_SCPATH_ICL_1X_GAIN_REG,63,0x22},
			{SMB1355_USBIN_CURRENT_LIMIT_CFG_REG,255,0},
		};
		for(unsigned i=0;i<ARRAY_SIZE(usb);i++)
			if((r=smb1355_update(chip,usb[i].reg,usb[i].mask,usb[i].value))!=0)return r;
	}
	return 0;
}

static int smb1355_configure(smb1355*chip){
	power_supply_battery_info*info=NULL;
	unsigned fcc,icl;
	bool usb_input=chip->usb_input;
	int r;
	r=smb1355_limit(&chip->dev->of,"qcom,fcc-max-ua",SMB1355_FAST_CHARGE_CURRENT_STEP_UA,
		SMB1355_FAST_CHARGE_CURRENT_STEP_UA*255U,&fcc);
	if(r==EINVAL)return 0;
	if(r)return r;
	if(usb_input){
		r=smb1355_limit(&chip->dev->of,"qcom,usb-icl-ua",SMB1355_USBIN_CURRENT_LIMIT_MIN_UA,
			SMB1355_USBIN_CURRENT_LIMIT_MIN_UA+SMB1355_USBIN_CURRENT_LIMIT_STEP_UA*255U,&icl);
		if(r==EINVAL)return 0;
		if(r)return r;
	}else icl=0;
	if((r=power_supply_get_battery_info(chip->psy,&info))!=0)return 0;
	if(info->constant_charge_voltage_max_uv<SMB1355_CHGR_BATTOV_MIN_UV){
		power_supply_put_battery_info(chip->psy,info);
		return 0;
	}
	chip->fcc_max=fcc;
	chip->icl_max=icl;
	chip->fv_max=(unsigned)info->constant_charge_voltage_max_uv;
	power_supply_put_battery_info(chip->psy,info);
	if(chip->fv_max<SMB1355_CHGR_BATTOV_MIN_UV)return ERANGE;
	chip->available=true;
	return 0;
}

static int smb1355_set_property(power_supply*psy,enum power_supply_property property,const union power_supply_propval*value){
	smb1355*chip=power_supply_get_drvdata(psy);
	int ua=value->intval,r=EINVAL;
	mutex_lock_uninterruptible(&chip->lock);
	if(chip->stopping){r=ENODEV;goto out;}
	switch(property){
		case POWER_SUPPLY_PROP_INPUT_SUSPEND:
			if(ua==0||ua==1)r=smb1355_enable(chip,!ua);
			break;
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
			if(!chip->available){r=ENODEV;break;}
			if(ua<0||(unsigned)ua>chip->fcc_max){r=ERANGE;break;}
			if(!ua&&(r=smb1355_enable(chip,false))!=0)break;
			r=regmap_write(chip->map,SMB1355_FAST_CHARGE_CURRENT_CFG_REG,
				(unsigned)ua/SMB1355_FAST_CHARGE_CURRENT_STEP_UA);
			break;
		case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
			if(!chip->available||!chip->usb_input){r=ENOTSUP;break;}
			if(ua<0||(unsigned)ua>chip->icl_max){r=ERANGE;break;}
			if(ua<(int)SMB1355_USBIN_CURRENT_LIMIT_MIN_UA){r=smb1355_enable(chip,false);break;}
			r=regmap_write(chip->map,SMB1355_USBIN_CURRENT_LIMIT_CFG_REG,
				((unsigned)ua-SMB1355_USBIN_CURRENT_LIMIT_MIN_UA)/SMB1355_USBIN_CURRENT_LIMIT_STEP_UA);
			break;
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
			r=ERANGE;
			break;
		default:break;
	}
out:
	mutex_unlock(&chip->lock);
	if(!r)power_supply_changed(psy);
	return r;
}

static int smb1355_writable(power_supply*psy,enum power_supply_property property){
	smb1355*chip=power_supply_get_drvdata(psy);
	return property==POWER_SUPPLY_PROP_INPUT_SUSPEND||
		property==POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT||
		(property==POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT&&chip->usb_input);
}

static int smb1355_get_property(power_supply*psy,enum power_supply_property property,union power_supply_propval*value){
	smb1355*chip=power_supply_get_drvdata(psy);
	uint32_t raw;
	int r;
	switch(property){
		case POWER_SUPPLY_PROP_INPUT_SUSPEND:
			if((r=regmap_read(chip->map,SMB1355_CHGR_CHARGING_ENABLE_CMD_REG,&raw))!=0)return r;
			value->intval=!(raw&1);return 0;
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:value->intval=chip->fcc_max;return 0;
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
			value->intval=chip->fv_max;return 0;
		case POWER_SUPPLY_PROP_MODEL_NAME:value->strval="SMB1355";return 0;
		case POWER_SUPPLY_PROP_ONLINE:
			if((r=regmap_read(chip->map,SMB1355_MISC_STATUS_REG,&raw))!=0)return r;
			value->intval=(raw&3)==3;
			return 0;
		case POWER_SUPPLY_PROP_STATUS:
			if((r=regmap_read(chip->map,SMB1355_MISC_STATUS_REG,&raw))!=0)return r;
			if((raw&3)!=3){value->intval=POWER_SUPPLY_STATUS_NOT_CHARGING;return 0;}
			if((r=regmap_read(chip->map,SMB1355_BATTERY_STATUS_3_REG,&raw))!=0)return r;
			value->intval=raw&SMB1355_BATTERY_STATUS_3_CHARGING_BIT?
				POWER_SUPPLY_STATUS_CHARGING:POWER_SUPPLY_STATUS_NOT_CHARGING;
			return 0;
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
			if((r=regmap_read(chip->map,SMB1355_FAST_CHARGE_CURRENT_CFG_REG,&raw))!=0)return r;
			value->intval=raw*SMB1355_FAST_CHARGE_CURRENT_STEP_UA;
			return 0;
		case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
			if(!chip->usb_input){value->intval=0;return 0;}
			if((r=regmap_read(chip->map,SMB1355_USBIN_CURRENT_LIMIT_CFG_REG,&raw))!=0)return r;
			value->intval=SMB1355_USBIN_CURRENT_LIMIT_MIN_UA+raw*SMB1355_USBIN_CURRENT_LIMIT_STEP_UA;
			return 0;
		default:return EINVAL;
	}
}

static bool smb1355_irq(unsigned irq,void*arg){
	smb1355*chip=arg;
	if(irq==chip->wdog_irq)
		(void)regmap_write(chip->map,SMB1355_BARK_BITE_WDOG_PET_REG,
			SMB1355_BARK_BITE_WDOG_PET_BIT);
	power_supply_changed(chip->psy);
	mod_delayed_work(system_wq,&chip->watchdog,0);
	return true;
}

static int smb1355_remove(device*dev){
	smb1355*chip=dev->data;
	int r;
	mutex_lock_uninterruptible(&chip->lock);
	chip->stopping=true;
	r=chip->initialized?smb1355_enable(chip,false):0;
	mutex_unlock(&chip->lock);
	if(r)return r;
	while(chip->irq_count){
		unsigned irq=chip->irqs[chip->irq_count-1];
		irq_disable(irq);
		if((r=irq_unregister_handler(irq,smb1355_irq,chip))!=0&&r!=ENOENT)return r;
		chip->irq_count--;
	}
	cancel_delayed_work_sync(&chip->watchdog);
	if(chip->psy){
		if((r=power_supply_unregister(chip->psy))!=0)return r;
		chip->psy=NULL;
	}
	return 0;
}

static const enum power_supply_property smb1355_properties[]={
	POWER_SUPPLY_PROP_MODEL_NAME,POWER_SUPPLY_PROP_ONLINE,POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_INPUT_SUSPEND,POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE,
};

static int smb1355_probe(device*dev){
	smb1355*chip=dev->data;
	fdt tree=device_get_fdt(dev);
	uint32_t value,base;
	int child,r,cleanup;
	chip->dev=dev;
	mutex_init(&chip->lock,"smb1355");
	INIT_DELAYED_WORK(&chip->watchdog,smb1355_watchdog);
	if(!dev->parent)return ENODEV;
	if(!(chip->map=regmap_lookup_by_device(dev->parent)))return EPROBE_DEFER;
	if(of_read_u32_index(&dev->of,"reg",0,&base)||base!=0x1000)return EINVAL;
	if((r=regmap_read(chip->map,SMB1355_REVID_MFG_ID_SPARE_REG,&value))!=0)return r;
	if(value!=255)return ENODEV;
	value=3;
	r=of_read_u32(&dev->of,"qcom,parallel-mode",&value);
	if(r==-FDT_ERR_NOTFOUND)value=3;
	else if(r)return EINVAL;
	if(value<1||value>3)return ENOTSUP;
	chip->usb_input=value==1||value==2;
	if((r=smb1355_init(chip))!=0)goto fail;
	chip->desc=(power_supply_desc){
		.name=dev->id,.type=POWER_SUPPLY_TYPE_USB,.properties=smb1355_properties,
		.num_properties=ARRAY_SIZE(smb1355_properties),.get_property=smb1355_get_property,
		.set_property=smb1355_set_property,.set_charge_voltage=smb1355_set_charge_voltage,
		.property_is_writeable=smb1355_writable,
	};
	power_supply_config config={.dev=dev,.of_node=&dev->of,.driver_data=chip};
	if(!(chip->psy=power_supply_register(dev,&chip->desc,&config))){r=errno?:ENOMEM;goto fail;}
	if((r=smb1355_configure(chip))!=0)goto fail;
	fdt_for_each_subnode(child,tree,dev->of.node){
		of_node node={.fdt=dev->of.fdt,.node=child};
		static const char*const names[]={"chg-state-change","wdog-bark","temperature-change"};
		if(!of_is_enabled(&node))continue;
		for(unsigned i=0;i<ARRAY_SIZE(names);i++){
			int index=fdt_stringlist_search(tree,child,"interrupt-names",names[i]);
			unsigned irq;
			irq_type type;
			if(index==-FDT_ERR_NOTFOUND)continue;
			if(index<0||chip->irq_count>=ARRAY_SIZE(chip->irqs)){r=EINVAL;goto fail;}
			if((r=of_irq_get(&node,index,&irq,&type))!=0)goto fail;
			if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(irq,type))!=0)goto fail;
			if((r=irq_register(irq,smb1355_irq,chip,"smb1355"))!=0)goto fail;
			chip->irqs[chip->irq_count++]=irq;
			if(!strcmp(names[i],"wdog-bark"))chip->wdog_irq=irq;
			irq_enable(irq);
		}
	}
	return 0;
fail:
	cleanup=smb1355_remove(dev);
	if(cleanup)dev->remove_pending=true;
	return cleanup?:r;
}

static of_match smb1355_matches[]={{"qcom,smb1355",NULL},{NULL,NULL}};
static driver smb1355_driver={
	.id="qcom-smb1355",.name="Qualcomm SMB1355 parallel charger",.type=DRIVER_GENERIC,
	.data_size=sizeof(smb1355),.probe=smb1355_probe,.remove=smb1355_remove,.of=smb1355_matches,
};
REGISTER_DRIVER(smb1355_driver);
