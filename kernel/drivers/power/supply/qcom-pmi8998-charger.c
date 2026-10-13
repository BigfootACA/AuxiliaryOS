/* SPDX-License-Identifier: GPL-2.0-only */
/* Qualcomm PMI8998/PM660 SMB2 charger, adapted from Linux qcom_smbx.c. */

#define TAG "qcom-smb2"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/spmi.h>
#include<kernel/sensors/adc.h>
#include<kernel/power/power_supply.h>

#define SMB_CHARGER_STATUS_1       0x006U
#define SMB_CHARGER_STATUS_2       0x007U
#define SMB_CHARGER_STATUS_MASK    0x07U
#define SMB_BAT_OV                 BIT(5)
#define SMB_BAT_TOO_COLD           BIT(0)
#define SMB_BAT_TOO_HOT            BIT(1)
#define SMB_BAT_COLD_SOFT          BIT(2)
#define SMB_BAT_HOT_SOFT           BIT(3)
#define SMB_CHARGING_ENABLE        0x042U
#define SMB_CHARGING_ENABLE_BIT    BIT(0)
#define SMB_CHGR_CFG2              0x051U
#define SMB_CHGR_CFG2_MASK         0xffU
#define SMB_CHARGER_INHIBIT        BIT(0)
#define SMB_PRECHARGE_CURRENT      0x060U
#define SMB_FASTCHARGE_CURRENT     0x061U
#define SMB_FLOAT_VOLTAGE          0x070U
#define SMB_FLOAT_VOLTAGE_MASK     0xffU
#define SMB_FG_UPDATE_CFG2         0x07dU
#define SMB_FG_RECHARGE_MASK       (BIT(2)|BIT(1))
#define SMB_FG_VBAT_RECHARGE       BIT(1)
#define SMB_INT_RT_STS             0x310U
#define SMB_USB_PLUGIN             BIT(4)
#define SMB_OTG_CFG                0x153U
#define SMB_OTG_EN_SRC             BIT(1)
#define SMB_APSD_STATUS            0x307U
#define SMB_APSD_DONE              BIT(0)
#define SMB_APSD_RESULT            0x308U
#define SMB_APSD_RESULT_MASK       0x7fU
#define SMB_APSD_QC3               BIT(6)
#define SMB_APSD_QC2               BIT(5)
#define SMB_APSD_FLOAT             BIT(4)
#define SMB_APSD_DCP               BIT(3)
#define SMB_APSD_CDP               BIT(2)
#define SMB_APSD_OCP               BIT(1)
#define SMB_USBIN_CMD_IL           0x340U
#define SMB_USBIN_SUSPEND          BIT(0)
#define SMB_CMD_APSD               0x341U
#define SMB_APSD_RERUN             BIT(0)
#define SMB_TYPEC_CFG              0x358U
#define SMB_FACTORY_MODE           BIT(5)
#define SMB_VCONN_OC_CFG           BIT(1)
#define SMB_TYPEC_SW_CTRL          0x368U
#define SMB_TYPEC_SW_CTRL_MASK     0x1fU
#define SMB_VCONN_EN_SRC           BIT(4)
#define SMB_USBIN_CURRENT_LIMIT    0x370U
#define SMB_USBIN_AICL_OPTIONS     0x380U
#define SMB_AICL_MASK              (BIT(7)|BIT(5)|BIT(3)|BIT(2)|BIT(1)|BIT(0))
#define SMB_AICL_VALUE             (BIT(2)|BIT(1)|BIT(0))
#define SMB_AICL_5V_THRESHOLD      0x381U
#define SMB_AICL_5V_THRESHOLD_MASK 0x07U
#define SMB_AICL_CONT_THRESHOLD    0x384U
#define SMB_AICL_CONT_THRESHOLD_MASK 0x3fU
#define SMB_AICL_RERUN_TIME        0x661U
#define SMB_AICL_RERUN_MASK        0x03U
#define SMB_USBIN_OPTIONS1         0x362U
#define SMB_HVDCP_ENABLE           BIT(2)
#define SMB_USBIN_OPTIONS          0x366U
#define SMB_USB51_MODE             BIT(1)
#define SMB_USBIN_MODE_CHG         BIT(0)
#define SMB_ICL_STATUS             0x607U
#define SMB_POWER_PATH_STATUS      0x60bU
#define SMB_PATH_USE_USBIN         BIT(4)
#define SMB_PATH_VALID_INPUT       BIT(0)
#define SMB_WDOG_PET               0x643U
#define SMB_WDOG_PET_BIT           BIT(0)
#define SMB_WDOG_CFG               0x651U
#define SMB_WDOG_CFG_MASK          (BIT(7)|BIT(6)|BIT(1))
#define SMB_WDOG_TIMEOUT_CFG       0x653U
#define SMB_STAT_CFG               0x690U
#define SMB_STAT_SW_OVERRIDE       BIT(6)
#define SMB_CURRENT_STEP_UA        25000U
#define SMB_CURRENT_MAX_UA         4800000U

typedef struct smb_init_register{
	uint16_t offset;
	uint8_t mask;
	uint8_t value;
}smb_init_register;

typedef struct qcom_smb2{
	device*dev;
	spmi_device spmi;
	uint16_t base;
	adc_channel*usb_current;
	adc_channel*usb_voltage;
	power_supply*psy;
	power_supply_battery_info*battery;
	power_supply_desc desc;
	completion event;
	task*worker;
	unsigned irqs[4];
	bool irq_registered[4];
	bool worker_started;
	bool stopping;
}qcom_smb2;

static const enum power_supply_property smb2_properties[]={
	POWER_SUPPLY_PROP_MANUFACTURER,POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_CURRENT_MAX,POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_USB_TYPE,
};

static int smb2_read(qcom_smb2*chip,uint16_t offset,uint8_t*value){
	if(unlikely(!chip||!value||chip->base>UINT16_MAX-offset))return ERANGE;
	return spmi_read(&chip->spmi,(uint16_t)(chip->base+offset),value,1);
}

static int smb2_update(qcom_smb2*chip,uint16_t offset,uint8_t mask,uint8_t value){
	if(unlikely(!chip||chip->base>UINT16_MAX-offset))return ERANGE;
	return spmi_update_bits(&chip->spmi,(uint16_t)(chip->base+offset),mask,value);
}

static int smb2_online(qcom_smb2*chip,int*online){
	uint8_t status;
	int r=smb2_read(chip,SMB_POWER_PATH_STATUS,&status);
	if(!r)*online=!!((status&SMB_PATH_USE_USBIN)&&(status&SMB_PATH_VALID_INPUT));
	return r;
}

static int smb2_usb_type(qcom_smb2*chip,int*type){
	uint8_t done,result;
	int online,r;
	if((r=smb2_online(chip,&online))!=0)return r;
	if(!online){
		*type=POWER_SUPPLY_USB_TYPE_UNKNOWN;
		return 0;
	}
	if((r=smb2_read(chip,SMB_APSD_STATUS,&done))!=0)return r;
	if((r=smb2_read(chip,SMB_APSD_RESULT,&result))!=0)return r;
	if(!(done&SMB_APSD_DONE))return EAGAIN;
	result&=SMB_APSD_RESULT_MASK;
	if(result&SMB_APSD_CDP)*type=POWER_SUPPLY_USB_TYPE_CDP;
	else if(result&(SMB_APSD_DCP|SMB_APSD_OCP|SMB_APSD_FLOAT|
		SMB_APSD_QC2|SMB_APSD_QC3))*type=POWER_SUPPLY_USB_TYPE_DCP;
	else *type=POWER_SUPPLY_USB_TYPE_SDP;
	return 0;
}

static int smb2_status(qcom_smb2*chip,int*value){
	uint8_t status,error;
	int online,r;
	if((r=smb2_online(chip,&online))!=0)return r;
	if(!online){
		*value=POWER_SUPPLY_STATUS_DISCHARGING;
		return 0;
	}
	if((r=smb2_read(chip,SMB_CHARGER_STATUS_1,&status))!=0)return r;
	if((r=smb2_read(chip,SMB_CHARGER_STATUS_2,&error))!=0)return r;
	if(error&SMB_BAT_OV){
		*value=POWER_SUPPLY_STATUS_NOT_CHARGING;
		return 0;
	}
	switch(status&SMB_CHARGER_STATUS_MASK){
		case 0:case 1:case 2:case 3:case 4:
			*value=POWER_SUPPLY_STATUS_CHARGING;break;
		case 5:case 6:*value=POWER_SUPPLY_STATUS_FULL;break;
		case 7:*value=POWER_SUPPLY_STATUS_NOT_CHARGING;break;
		default:*value=POWER_SUPPLY_STATUS_UNKNOWN;break;
	}
	return 0;
}

static int smb2_health(qcom_smb2*chip,int*value){
	uint8_t status;
	int r=smb2_read(chip,SMB_CHARGER_STATUS_2,&status);
	if(r)return r;
	if(status&SMB_BAT_OV)*value=POWER_SUPPLY_HEALTH_OVERVOLTAGE;
	else if(status&SMB_BAT_TOO_COLD)*value=POWER_SUPPLY_HEALTH_COLD;
	else if(status&SMB_BAT_TOO_HOT)*value=POWER_SUPPLY_HEALTH_OVERHEAT;
	else if(status&SMB_BAT_COLD_SOFT)*value=POWER_SUPPLY_HEALTH_COOL;
	else if(status&SMB_BAT_HOT_SOFT)*value=POWER_SUPPLY_HEALTH_WARM;
	else *value=POWER_SUPPLY_HEALTH_GOOD;
	return 0;
}

static int smb2_current_limit(qcom_smb2*chip,int*value){
	uint8_t raw;
	int r=smb2_read(chip,SMB_ICL_STATUS,&raw);
	if(!r)*value=(int)raw*(int)SMB_CURRENT_STEP_UA;
	return r;
}

static int smb2_set_current_limit(qcom_smb2*chip,unsigned value){
	uint8_t raw;
	if(value>SMB_CURRENT_MAX_UA)return ERANGE;
	raw=(uint8_t)(value/SMB_CURRENT_STEP_UA);
	return smb2_update(chip,SMB_USBIN_CURRENT_LIMIT,UINT8_MAX,raw);
}

static int smb2_adc_value(qcom_smb2*chip,adc_channel*channel,int*value){
	int status,r;
	if((r=smb2_status(chip,&status))!=0)return r;
	if(status!=POWER_SUPPLY_STATUS_CHARGING){
		*value=0;
		return 0;
	}
	if(channel)return adc_read_processed(channel,value);
	return ENODEV;
}

static int smb2_get_property(power_supply*psy,enum power_supply_property property,union power_supply_propval*value){
	qcom_smb2*chip=power_supply_get_drvdata(psy);
	if(unlikely(!chip||!value))return EINVAL;
	switch(property){
		case POWER_SUPPLY_PROP_MANUFACTURER:
			value->strval="Qualcomm";return 0;
		case POWER_SUPPLY_PROP_MODEL_NAME:
			value->strval=chip->desc.name;return 0;
		case POWER_SUPPLY_PROP_CURRENT_MAX:
			return smb2_current_limit(chip,&value->intval);
		case POWER_SUPPLY_PROP_CURRENT_NOW:
			return smb2_adc_value(chip,chip->usb_current,&value->intval);
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:
			return smb2_adc_value(chip,chip->usb_voltage,&value->intval);
		case POWER_SUPPLY_PROP_STATUS:
			return smb2_status(chip,&value->intval);
		case POWER_SUPPLY_PROP_HEALTH:
			return smb2_health(chip,&value->intval);
		case POWER_SUPPLY_PROP_ONLINE:
			return smb2_online(chip,&value->intval);
		case POWER_SUPPLY_PROP_USB_TYPE:
			return smb2_usb_type(chip,&value->intval);
		default:return ENOTSUP;
	}
}

static int smb2_set_property(power_supply*psy,enum power_supply_property property,const union power_supply_propval*value){
	qcom_smb2*chip=power_supply_get_drvdata(psy);
	if(unlikely(!chip||!value))return EINVAL;
	switch(property){
		case POWER_SUPPLY_PROP_STATUS:
			return smb2_update(chip,SMB_USBIN_CMD_IL,SMB_USBIN_SUSPEND,value->intval?0:SMB_USBIN_SUSPEND);
		case POWER_SUPPLY_PROP_CURRENT_MAX:
			if(value->intval<0)return EINVAL;
			return smb2_set_current_limit(chip,(unsigned)value->intval);
		default:return ENOTSUP;
	}
}

static int smb2_writable(power_supply*psy,enum power_supply_property property){
	(void)psy;
	return property==POWER_SUPPLY_PROP_STATUS||
		property==POWER_SUPPLY_PROP_CURRENT_MAX;
}

static int smb2_detect(qcom_smb2*chip){
	int type=POWER_SUPPLY_USB_TYPE_UNKNOWN,r=0;
	for(unsigned i=0;i<3;i++){
		r=smb2_usb_type(chip,&type);
		if(r!=EAGAIN)break;
		task_msleep(100);
	}
	if(r==EAGAIN){
		(void)smb2_update(chip,SMB_CMD_APSD,SMB_APSD_RERUN,SMB_APSD_RERUN);
		return r;
	}
	if(r)return r;
	switch(type){
		case POWER_SUPPLY_USB_TYPE_CDP:
		case POWER_SUPPLY_USB_TYPE_DCP:return smb2_set_current_limit(chip,1500000);
		case POWER_SUPPLY_USB_TYPE_SDP:return smb2_set_current_limit(chip,500000);
		default:return 0;
	}
}

static int smb2_worker(void*argument){
	qcom_smb2*chip=argument;
	for(;;){
		int r;
		do{
			r=wait_for_completion(&chip->event);
		}while(r==EINTR);
		if(r&&r!=ENOTSUP)return r;
		if(__atomic_load_n(&chip->stopping,__ATOMIC_ACQUIRE))break;
		r=smb2_detect(chip);
		if(r&&r!=EAGAIN)dev_warn(chip->dev,"charger detection failed: %s",strerror(r));
		if(chip->psy)power_supply_changed(chip->psy);
	}
	return 0;
}

static bool smb2_irq(unsigned irq,void*argument){
	qcom_smb2*chip=argument;
	if(unlikely(!chip))return false;
	if(irq==chip->irqs[2])
		(void)smb2_update(chip,SMB_WDOG_PET,SMB_WDOG_PET_BIT,SMB_WDOG_PET_BIT);
	if(chip->psy)power_supply_changed(chip->psy);
	complete(&chip->event);
	return true;
}

static int smb2_init_hw(qcom_smb2*chip){
	static const smb_init_register sequence[]={
		{SMB_AICL_RERUN_TIME,SMB_AICL_RERUN_MASK,0},
		{SMB_TYPEC_SW_CTRL,SMB_TYPEC_SW_CTRL_MASK,SMB_VCONN_EN_SRC},
		{SMB_TYPEC_CFG,SMB_FACTORY_MODE|SMB_VCONN_OC_CFG,0},
		{SMB_OTG_CFG,SMB_OTG_EN_SRC,0},
		{SMB_FG_UPDATE_CFG2,SMB_FG_RECHARGE_MASK,SMB_FG_VBAT_RECHARGE},
		{SMB_USBIN_OPTIONS1,SMB_HVDCP_ENABLE,0},
		{SMB_CHARGING_ENABLE,SMB_CHARGING_ENABLE_BIT,SMB_CHARGING_ENABLE_BIT},
		{SMB_CHGR_CFG2,SMB_CHGR_CFG2_MASK,SMB_CHARGER_INHIBIT},
		{SMB_STAT_CFG,SMB_STAT_SW_OVERRIDE,SMB_STAT_SW_OVERRIDE},
		{SMB_USBIN_OPTIONS,SMB_USB51_MODE|SMB_USBIN_MODE_CHG,SMB_USB51_MODE},
		{SMB_WDOG_TIMEOUT_CFG,UINT8_MAX,0},
		{SMB_WDOG_CFG,SMB_WDOG_CFG_MASK,0},
		{SMB_AICL_5V_THRESHOLD,SMB_AICL_5V_THRESHOLD_MASK,3U},
		{SMB_AICL_CONT_THRESHOLD,SMB_AICL_CONT_THRESHOLD_MASK,3U},
		{SMB_USBIN_AICL_OPTIONS,SMB_AICL_MASK,SMB_AICL_VALUE},
		{SMB_PRECHARGE_CURRENT,0x3fU,20U},
		{SMB_FASTCHARGE_CURRENT,UINT8_MAX,40U},
	};
	for(unsigned i=0;i<ARRAY_SIZE(sequence);i++){
		int r=smb2_update(chip,sequence[i].offset,sequence[i].mask,sequence[i].value);
		if(r)return r;
	}
	return 0;
}

static int smb2_register_irq(qcom_smb2*chip,unsigned slot,const char*name){
	fdt tree=device_get_fdt(chip->dev);
	irq_type type;
	int index,r;
	if(!tree||(index=fdt_stringlist_search(tree,chip->dev->of.node,"interrupt-names",name))<0)return ENOENT;
	if((r=of_irq_get(&chip->dev->of,index,&chip->irqs[slot],&type))!=0)return r;
	if((r=irq_register(chip->irqs[slot],smb2_irq,chip,name))!=0)return r;
	chip->irq_registered[slot]=true;
	if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(chip->irqs[slot],type))!=0)return r;
	irq_enable(chip->irqs[slot]);
	return 0;
}

static void smb2_cleanup(qcom_smb2*chip){
	if(!chip)return;
	for(unsigned i=0;i<ARRAY_SIZE(chip->irqs);i++)if(chip->irq_registered[i]){
		irq_disable(chip->irqs[i]);
		(void)irq_unregister_handler(chip->irqs[i],smb2_irq,chip);
		chip->irq_registered[i]=false;
	}
	if(chip->worker){
		if(chip->worker_started){
			int r;
			__atomic_store_n(&chip->stopping,true,__ATOMIC_RELEASE);
			complete_all(&chip->event);
			do{
				r=task_join(chip->worker,NULL);
			}while(r==EINTR);
		}else task_free(chip->worker);
		chip->worker=NULL;
		chip->worker_started=false;
	}
	if(chip->battery){
		power_supply_put_battery_info(chip->psy,chip->battery);
		chip->battery=NULL;
	}
	if(chip->psy){
		(void)power_supply_unregister(chip->psy);
		chip->psy=NULL;
	}
	if(chip->usb_current)adc_put(chip->usb_current);
	chip->usb_current=NULL;
	if(chip->usb_voltage)adc_put(chip->usb_voltage);
	chip->usb_voltage=NULL;
}

static int smb2_probe(device*dev){
	static const char*const irq_names[]={
		"usb-plugin","bat-ov","wdog-bark","usbin-icl-change",
	};
	qcom_smb2*chip;
	power_supply_config config;
	uint32_t base;
	int r;
	if(unlikely(!dev||!(chip=dev->data)||!dev->of.match))return EINVAL;
	memzero(chip,sizeof(*chip));
	chip->dev=dev;
	if((r=spmi_device_init(dev,&chip->spmi))!=0)return r;
	if(of_read_u32_index(&dev->of,"reg",0,&base)!=0||base>UINT16_MAX||base>UINT16_MAX-SMB_STAT_CFG)return EINVAL;
	chip->base=(uint16_t)base;
	chip->usb_current=adc_get(dev,"usbin_i");
	if(!chip->usb_current)return errno?:EPROBE_DEFER;
	chip->usb_voltage=adc_get(dev,"usbin_v");
	if(!chip->usb_voltage){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=smb2_init_hw(chip))!=0)goto fail;
	chip->desc=(power_supply_desc){
		.name=dev->of.match->data?:"pmi8998-charger",
		.type=POWER_SUPPLY_TYPE_USB,
		.properties=smb2_properties,
		.num_properties=ARRAY_SIZE(smb2_properties),
		.usb_types=BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN)|
			BIT(POWER_SUPPLY_USB_TYPE_SDP)|BIT(POWER_SUPPLY_USB_TYPE_CDP)|
			BIT(POWER_SUPPLY_USB_TYPE_DCP),
		.get_property=smb2_get_property,
		.set_property=smb2_set_property,
		.property_is_writeable=smb2_writable,
	};
	config=(power_supply_config){
		.dev=dev,
		.of_node=&dev->of,
		.driver_data=chip,
	};
	chip->psy=power_supply_register(dev,&chip->desc,&config);
	if(!chip->psy){
		r=errno?:EIO;
		goto fail;
	}
	if(power_supply_get_battery_info(chip->psy,&chip->battery)==0&&chip->battery->voltage_max_design_uv>=3487500){
		unsigned raw=((unsigned)chip->battery->voltage_max_design_uv-
			3487500U)/7500U+1U;
		if((r=smb2_update(chip,SMB_FLOAT_VOLTAGE,SMB_FLOAT_VOLTAGE_MASK,(uint8_t)MIN(raw,255U)))!=0)goto fail;
	}
	completion_init(&chip->event,"qcom-smb2-event");
	chip->worker=task_create_kernel_ex("qcom-smb2",smb2_worker,chip,TASK_PRIORITY_DEFAULT,false);
	if(!chip->worker){
		r=errno?:ENOMEM;
		goto fail;
	}
	if((r=task_start(chip->worker))!=0)goto fail;
	chip->worker_started=true;
	for(unsigned i=0;i<ARRAY_SIZE(irq_names);i++)
		if((r=smb2_register_irq(chip,i,irq_names[i]))!=0)goto fail;
	complete(&chip->event);
	dev_info(dev,"Qualcomm %s SMB2 charger at SID %u base %#x",chip->desc.name,chip->spmi.sid,chip->base);
	return 0;
fail:
	smb2_cleanup(chip);
	return r;
}

static int smb2_remove(device*dev){
	qcom_smb2*chip=dev?dev->data:NULL;
	if(!chip)return EINVAL;
	smb2_cleanup(chip);
	return 0;
}

static of_match smb2_matches[]={
	{"qcom,pmi8998-charger","pmi8998-charger"},
	{"qcom,pm660-charger","pm660-charger"},
	{NULL,NULL},
};

static driver smb2_driver={
	.id="qcom-smb2",
	.name="Qualcomm SMB2 charger",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_smb2),
	.probe=smb2_probe,
	.remove=smb2_remove,
	.of=smb2_matches,
	.features={
		.irq=true,
	},
};

REGISTER_DRIVER(smb2_driver);
