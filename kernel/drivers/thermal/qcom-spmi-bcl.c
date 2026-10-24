/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm PMIC battery current limit monitor, read-only. Channels follow the
 * downstream binding: battery current (mA) for 0-1, battery voltage (mV) for
 * 2-4 and the level 0-2 alarms (0 or 1) for 5-7. The firmware's thresholds
 * are left as they are.
 */

#define TAG "qcom-spmi-bcl"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>
#include<kernel/sensors/thermal.h>

#define BCL_REVISION2       0x01U
#define BCL_IRQ_STATUS      0x08U
#define BCL_PARAM_1         0x0eU
#define BCL_PARAM_HAS_ADC      BIT(0)
#define BCL_PARAM_HAS_IBAT_ADC BIT(2)
#define BCL_VBAT_READ       0x76U
#define BCL_IBAT_READ       0x86U
#define BCL_GEN3_MAJOR      4U
#define BCL_GEN4_MAJOR      5U
#define BCL_VBAT_NO_READING 0x7fU
#define BCL_VBAT_4G_NO_READING 0x7fffU
#define BCL_CHANNELS        8U

typedef struct bcl_variant{
	uint32_t ibat_gen4_na;
}bcl_variant;

typedef struct bcl_chip{
	device*dev;
	spmi_device spmi;
	thermal_device thermal;
	const bcl_variant*variant;
	uint16_t base;
	uint8_t major;
	bool has_vbat;
	bool has_ibat;
	int last_ibat;
	int last_vbat;
}bcl_chip;

static int bcl_read(bcl_chip*chip,uint8_t offset,unsigned length,unsigned*value){
	uint8_t raw[2]={0};
	int r;
	if((r=spmi_read(&chip->spmi,(uint16_t)(chip->base+offset),raw,length))!=0)return r;
	*value=raw[0]|(length>1U?(unsigned)raw[1]<<8:0U);
	return 0;
}

static int bcl_ibat(bcl_chip*chip,int*milliamp){
	bool wide=chip->major>=BCL_GEN4_MAJOR;
	unsigned raw;
	int value,r;
	if((r=bcl_read(chip,BCL_IBAT_READ,wide?2U:1U,&raw))!=0)return r;
	/* A zero reading can follow back-to-back conversions; keep the last one. */
	if(!raw){
		*milliamp=chip->last_ibat;
		return 0;
	}
	value=wide?(int16_t)raw:(int8_t)raw;
	if(wide)value=(int)((int64_t)value*chip->variant->ibat_gen4_na/1000000);
	else value=(int)((int64_t)value*(chip->major>=BCL_GEN3_MAJOR?93753:78127)/1000);
	*milliamp=chip->last_ibat=value;
	return 0;
}

static int bcl_vbat(bcl_chip*chip,int*millivolt){
	bool wide=chip->major>=BCL_GEN4_MAJOR;
	unsigned raw;
	int r;
	if((r=bcl_read(chip,BCL_VBAT_READ,wide?2U:1U,&raw))!=0)return r;
	if(raw==(wide?BCL_VBAT_4G_NO_READING:BCL_VBAT_NO_READING)){
		*millivolt=chip->last_vbat;
		return 0;
	}
	*millivolt=chip->last_vbat=wide?(int)((int64_t)raw*194637/1000000):(int)(raw*49827U/1000U);
	return 0;
}

static int bcl_get_value(thermal_device*thermal,unsigned channel,int*value){
	bcl_chip*chip=thermal?thermal->private:NULL;
	unsigned status;
	int r;
	if(!chip||!value)return EINVAL;
	if(channel<=1U)return chip->has_ibat?bcl_ibat(chip,value):ENODATA;
	if(channel<=4U)return chip->has_vbat?bcl_vbat(chip,value):ENODATA;
	if(channel>=BCL_CHANNELS)return EINVAL;
	if((r=bcl_read(chip,BCL_IRQ_STATUS,1U,&status))!=0)return r;
	*value=!!(status&BIT(channel-5U));
	return 0;
}

static const thermal_ops bcl_ops={
	.get_temp=bcl_get_value,
};

static int bcl_probe(device*dev){
	bcl_chip*chip;
	uint32_t base;
	unsigned major;
	int ibat,vbat,r;
	if(unlikely(!dev||!(chip=dev->data)||!dev->of.match))return EINVAL;
	memzero(chip,sizeof(*chip));
	chip->dev=dev;
	chip->variant=dev->of.match->data;
	if(of_read_u32(&dev->of,"reg",&base)!=0||base>UINT16_MAX)return EINVAL;
	chip->base=(uint16_t)base;
	if((r=spmi_device_init(dev,&chip->spmi))!=0)return r;
	if((r=bcl_read(chip,BCL_REVISION2,1U,&major))!=0)return r;
	chip->major=(uint8_t)major;
	/* Older blocks always convert; newer ones say which ADCs they carry. */
	chip->has_vbat=chip->has_ibat=true;
	if(chip->major>=BCL_GEN3_MAJOR){
		unsigned param;
		if((r=bcl_read(chip,BCL_PARAM_1,1U,&param))!=0)return r;
		chip->has_vbat=!!(param&BCL_PARAM_HAS_ADC);
		chip->has_ibat=!!(param&BCL_PARAM_HAS_IBAT_ADC);
	}
	if(chip->major>=BCL_GEN4_MAJOR&&!chip->variant->ibat_gen4_na)chip->has_ibat=false;
	chip->thermal=(thermal_device){
		.name=dev->id,
		.dev=dev,
		.ops=&bcl_ops,
		.private=chip,
		.channel_base=0,
		.channels=BCL_CHANNELS,
	};
	if((r=thermal_device_register(&chip->thermal))!=0)return r;
	if(chip->has_vbat&&chip->has_ibat&&!bcl_get_value(&chip->thermal,0,&ibat)&&!bcl_get_value(&chip->thermal,2,&vbat))
		dev_info(dev,"Qualcomm PMIC BCL revision %u: battery %d mV, %d mA",chip->major,vbat,ibat);
	else dev_info(dev,"Qualcomm PMIC BCL revision %u: level alarms%s%s",chip->major,
		chip->has_vbat?", battery voltage":"",chip->has_ibat?", battery current":"");
	return 0;
}

static int bcl_remove(device*dev){
	bcl_chip*chip=dev?dev->data:NULL;
	if(!chip)return EINVAL;
	return thermal_device_unregister(&chip->thermal);
}

static const bcl_variant bcl_pmih010x={.ibat_gen4_na=61037U};
static const bcl_variant bcl_pm8550={.ibat_gen4_na=0};

static of_match bcl_matches[]={
	{"qcom,bcl-v5",&bcl_pmih010x},
	{"qcom,pm8550-bcl-v5",&bcl_pm8550},
	{NULL,NULL},
};

static driver bcl_driver={
	.id="qcom-spmi-bcl",
	.name="Qualcomm PMIC battery current limit",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(bcl_chip),
	.probe=bcl_probe,
	.remove=bcl_remove,
	.of=bcl_matches,
};

REGISTER_DRIVER(bcl_driver);
