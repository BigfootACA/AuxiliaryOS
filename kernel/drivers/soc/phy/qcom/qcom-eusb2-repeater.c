/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm PMIC eUSB2 repeater, adapted from Linux mainline. */

#define TAG "qcom-eusb2-repeater"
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
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/spmi.h>
#include<kernel/power/regulator.h>
#include<platform.h>

#define EUSB2_RPTR_STATUS             0x08U
#define EUSB2_RPTR_OK                 BIT(7)
#define EUSB2_EN_CTL1                 0x46U
#define EUSB2_RPTR_EN                 BIT(7)
#define EUSB2_FORCE_EN_5              0xe8U
#define EUSB2_FORCE_VAL_5             0xedU
#define EUSB2_CLK_19P2M_EN            BIT(6)
#define EUSB2_TUNE_IUSB2              0x51U
#define EUSB2_TUNE_RES_FSDIF          0x52U
#define EUSB2_TUNE_HSDISC             0x53U
#define EUSB2_TUNE_SQUELCH            0x54U
#define EUSB2_TUNE_USB2_SLEW          0x55U
#define EUSB2_TUNE_USB2_PREEM         0x57U

typedef struct qcom_eusb2_init{
	uint8_t reg;
	uint8_t value;
}qcom_eusb2_init;

typedef struct qcom_eusb2_cfg{
	const qcom_eusb2_init*init;
	unsigned init_count;
	const char*const*supplies;
	unsigned supply_count;
}qcom_eusb2_cfg;

typedef struct qcom_eusb2_repeater{
	device*dev;
	spmi_device spmi;
	const qcom_eusb2_cfg*cfg;
	regulator*supplies[2];
	uint32_t base;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	phy_mode mode;
	unsigned enabled_supplies;
	bool initialized;
}qcom_eusb2_repeater;

static const char*const qcom_eusb2_supplies[]={"vdd18","vdd3"};

static const qcom_eusb2_init pm8550b_init[]={
	{EUSB2_TUNE_IUSB2,0x08},
	{EUSB2_TUNE_SQUELCH,0x03},
	{EUSB2_TUNE_USB2_PREEM,0x05},
};

static const qcom_eusb2_init smb2360_init[]={
	{EUSB2_TUNE_IUSB2,0x05},
	{EUSB2_TUNE_SQUELCH,0x03},
	{EUSB2_TUNE_USB2_PREEM,0x02},
};

static const qcom_eusb2_init smb2370_init[]={
	{EUSB2_TUNE_IUSB2,0x04},
	{EUSB2_TUNE_SQUELCH,0x03},
	{EUSB2_TUNE_USB2_SLEW,0x07},
	{EUSB2_TUNE_USB2_PREEM,0x00},
};

static const qcom_eusb2_cfg pm8550b_cfg={
	.init=pm8550b_init,
	.init_count=ARRAY_SIZE(pm8550b_init),
	.supplies=qcom_eusb2_supplies,
	.supply_count=ARRAY_SIZE(qcom_eusb2_supplies),
};

static const qcom_eusb2_cfg pmiv0104_cfg={
	.supplies=qcom_eusb2_supplies,
	.supply_count=ARRAY_SIZE(qcom_eusb2_supplies),
};

static const qcom_eusb2_cfg pmic_override_cfg={
	.supplies=qcom_eusb2_supplies,
	.supply_count=ARRAY_SIZE(qcom_eusb2_supplies),
};

static const qcom_eusb2_cfg smb2360_cfg={
	.init=smb2360_init,
	.init_count=ARRAY_SIZE(smb2360_init),
	.supplies=qcom_eusb2_supplies,
	.supply_count=ARRAY_SIZE(qcom_eusb2_supplies),
};

static const qcom_eusb2_cfg smb2370_cfg={
	.init=smb2370_init,
	.init_count=ARRAY_SIZE(smb2370_init),
	.supplies=qcom_eusb2_supplies,
	.supply_count=ARRAY_SIZE(qcom_eusb2_supplies),
};

static void qcom_eusb2_disable_supplies(qcom_eusb2_repeater*rptr){
	while(rptr->enabled_supplies){
		unsigned i=--rptr->enabled_supplies;
		(void)regulator_disable(rptr->supplies[i]);
	}
}

static int qcom_eusb2_enable_supplies(qcom_eusb2_repeater*rptr){
	int r;
	for(unsigned i=0;i<rptr->cfg->supply_count;i++){
		if((r=regulator_enable(rptr->supplies[i]))!=0){
			qcom_eusb2_disable_supplies(rptr);
			return r;
		}
		rptr->enabled_supplies++;
	}
	return 0;
}

static int qcom_eusb2_write(qcom_eusb2_repeater*rptr,uint32_t reg,uint8_t value){
	if(reg>UINT16_MAX-rptr->base)return EOVERFLOW;
	return spmi_write(&rptr->spmi,(uint16_t)(rptr->base+reg),&value,1);
}

static int qcom_eusb2_read(
	qcom_eusb2_repeater*rptr,uint32_t reg,
	uint32_t*value
){
	uint8_t byte=0;
	int r;
	if(reg>UINT16_MAX-rptr->base)return EOVERFLOW;
	if((r=spmi_read(&rptr->spmi,(uint16_t)(rptr->base+reg),&byte,1))!=0)return r;
	*value=byte;
	return 0;
}

static int qcom_eusb2_read_tuning(qcom_eusb2_repeater*rptr){
	static const int32_t squelch_values[]={
		-6000,-5000,-4000,-3000,-2000,-1000,0,1000,
	};
	uint32_t raw;
	uint8_t value;
	int r;
	if(!of_read_u8(&rptr->dev->of,"qcom,tune-usb2-preem",&value)&&(r=qcom_eusb2_write(rptr,EUSB2_TUNE_USB2_PREEM,value))!=0)return r;
	if(!of_read_u8(&rptr->dev->of,"qcom,tune-usb2-disc-thres",&value)&&(r=qcom_eusb2_write(rptr,EUSB2_TUNE_HSDISC,value))!=0)return r;
	if(!of_read_u8(&rptr->dev->of,"qcom,tune-usb2-amplitude",&value)&&(r=qcom_eusb2_write(rptr,EUSB2_TUNE_IUSB2,value))!=0)return r;
	if(!of_read_u8(&rptr->dev->of,"qcom,tune-res-fsdif",&value)&&(r=qcom_eusb2_write(rptr,EUSB2_TUNE_RES_FSDIF,value))!=0)return r;
	if(!of_read_u32(&rptr->dev->of,"qcom,squelch-detector-bp",&raw))
		for(unsigned i=0;i<ARRAY_SIZE(squelch_values);i++)
			if((int32_t)raw==squelch_values[i])
				return qcom_eusb2_write(rptr,EUSB2_TUNE_SQUELCH,(uint8_t)i);
	return 0;
}

/* Downstream bindings carry per-mode tuning as <value register> pairs. */
static int qcom_eusb2_write_override(qcom_eusb2_repeater*rptr,bool host){
	const char*name=host?"qcom,host-param-override-seq":"qcom,param-override-seq";
	uint32_t value,reg;
	int count=of_count_u32(&rptr->dev->of,name),r;
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count<0||count%2)return EINVAL;
	for(int i=0;i<count;i+=2){
		if(of_read_u32_index(&rptr->dev->of,name,i,&value)||of_read_u32_index(&rptr->dev->of,name,i+1,&reg))return EINVAL;
		if(value>UINT8_MAX)return EINVAL;
		if((r=qcom_eusb2_write(rptr,reg,(uint8_t)value))!=0)return r;
	}
	return 0;
}

static bool qcom_eusb2_host_mode(phy_mode mode){
	return mode>=PHY_MODE_USB_HOST&&mode<=PHY_MODE_USB_HOST_SS;
}

static int qcom_eusb2_wait_ready(qcom_eusb2_repeater*rptr){
	uint32_t value;
	int r;
	for(unsigned elapsed=0;elapsed<=5000U;elapsed+=10U){
		if((r=qcom_eusb2_read(rptr,EUSB2_RPTR_STATUS,&value))!=0)
			return r;
		if(value&EUSB2_RPTR_OK)return 0;
		if(elapsed!=5000U)usleep(10);
	}
	return ETIMEDOUT;
}

static int qcom_eusb2_apply_mode(qcom_eusb2_repeater*rptr,phy_mode mode){
	bool host=qcom_eusb2_host_mode(mode);
	int r;
	if((r=qcom_eusb2_write_override(rptr,host))!=0)return r;
	if(host){
		if((r=qcom_eusb2_write(rptr,EUSB2_FORCE_EN_5,EUSB2_CLK_19P2M_EN))!=0)return r;
		return qcom_eusb2_write(rptr,EUSB2_FORCE_VAL_5,EUSB2_CLK_19P2M_EN);
	}
	if((r=qcom_eusb2_write(rptr,EUSB2_FORCE_EN_5,0))!=0)return r;
	return qcom_eusb2_write(rptr,EUSB2_FORCE_VAL_5,0);
}

static int qcom_eusb2_init_phy(phy*lane){
	qcom_eusb2_repeater*rptr=lane?lane->private:NULL;
	int r;
	if(unlikely(!rptr))return EINVAL;
	if(rptr->initialized)return 0;
	if((r=qcom_eusb2_enable_supplies(rptr))!=0)return r;
	if((r=qcom_eusb2_write(rptr,EUSB2_EN_CTL1,EUSB2_RPTR_EN))!=0)goto fail;
	for(unsigned i=0;i<rptr->cfg->init_count;i++)
		if((r=qcom_eusb2_write(rptr,rptr->cfg->init[i].reg,rptr->cfg->init[i].value))!=0)goto fail;
	if((r=qcom_eusb2_read_tuning(rptr))!=0)goto fail;
	if(rptr->mode==PHY_MODE_INVALID&&(r=qcom_eusb2_write_override(rptr,false))!=0)goto fail;
	if((r=qcom_eusb2_wait_ready(rptr))!=0)goto fail;
	if(rptr->mode!=PHY_MODE_INVALID&&(r=qcom_eusb2_apply_mode(rptr,rptr->mode))!=0)goto fail;
	rptr->initialized=true;
	return 0;
fail:
	(void)qcom_eusb2_write(rptr,EUSB2_EN_CTL1,0);
	qcom_eusb2_disable_supplies(rptr);
	return r;
}

static void qcom_eusb2_exit_phy(phy*lane){
	qcom_eusb2_repeater*rptr=lane?lane->private:NULL;
	if(!rptr||!rptr->initialized)return;
	(void)qcom_eusb2_write(rptr,EUSB2_EN_CTL1,0);
	qcom_eusb2_disable_supplies(rptr);
	rptr->initialized=false;
}

static int qcom_eusb2_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_eusb2_repeater*rptr=lane?lane->private:NULL;
	bool host,device_mode;
	(void)submode;
	if(unlikely(!rptr))return EINVAL;
	host=qcom_eusb2_host_mode(mode);
	device_mode=mode>=PHY_MODE_USB_DEVICE&&mode<=PHY_MODE_USB_DEVICE_SS;
	if(!host&&!device_mode&&mode!=PHY_MODE_USB_OTG)return ENOTSUP;
	rptr->mode=mode;
	if(rptr->initialized)return qcom_eusb2_apply_mode(rptr,mode);
	return 0;
}

static const phy_ops qcom_eusb2_ops={
	.init=qcom_eusb2_init_phy,
	.exit=qcom_eusb2_exit_phy,
	.set_mode=qcom_eusb2_set_mode,
};

static void qcom_eusb2_put_resources(qcom_eusb2_repeater*rptr){
	for(unsigned i=0;i<ARRAY_SIZE(rptr->supplies);i++){
		regulator_put(rptr->supplies[i]);
		rptr->supplies[i]=NULL;
	}
}

static int qcom_eusb2_probe(device*dev){
	qcom_eusb2_repeater*rptr;
	int r;
	if(unlikely(!dev||!(rptr=dev->data)||!dev->of.match||!(rptr->cfg=dev->of.match->data)||!dev->parent))return EINVAL;
	if(rptr->cfg->supply_count>ARRAY_SIZE(rptr->supplies))return EOVERFLOW;
	rptr->dev=dev;
	if((r=of_read_u32(&dev->of,"reg",&rptr->base))!=0)return r;
	if(rptr->base>UINT16_MAX)return EINVAL;
	/* The SPMI PMIC node exports no regmap; its children address the bus directly. */
	if((r=spmi_device_init(dev,&rptr->spmi))!=0)return r;
	for(unsigned i=0;i<rptr->cfg->supply_count;i++){
		rptr->supplies[i]=regulator_get(dev,rptr->cfg->supplies[i]);
		if(!rptr->supplies[i]){
			r=errno?:EPROBE_DEFER;
			goto fail;
		}
	}
	rptr->lane=(phy){.dev=dev,.ops=&qcom_eusb2_ops,.private=rptr};
	rptr->lanes[0]=&rptr->lane;
	rptr->provider=(phy_provider){
		.dev=dev,
		.phys=rptr->lanes,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&rptr->provider))!=0)goto fail;
	dev_info(dev,"Qualcomm PMIC eUSB2 repeater registered");
	return 0;
fail:
	qcom_eusb2_put_resources(rptr);
	return r;
}

static int qcom_eusb2_remove(device*dev){
	qcom_eusb2_repeater*rptr=dev?dev->data:NULL;
	int r;
	if(!rptr)return EINVAL;
	if(rptr->provider.registered&&(r=phy_provider_unregister(&rptr->provider))!=0)return r;
	qcom_eusb2_exit_phy(&rptr->lane);
	qcom_eusb2_put_resources(rptr);
	return 0;
}

static const of_match qcom_eusb2_of_match[]={
	{"qcom,pm8550b-eusb2-repeater",&pm8550b_cfg},
	{"qcom,pmiv0104-eusb2-repeater",&pmiv0104_cfg},
	{"qcom,smb2360-eusb2-repeater",&smb2360_cfg},
	{"qcom,smb2370-eusb2-repeater",&smb2370_cfg},
	{"qcom,pmic-eusb2-repeater",&pmic_override_cfg},
	{NULL,NULL},
};

static driver qcom_eusb2_driver={
	.id="qcom-eusb2-repeater",
	.name="Qualcomm PMIC eUSB2 repeater",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(qcom_eusb2_repeater),
	.probe=qcom_eusb2_probe,
	.remove=qcom_eusb2_remove,
	.of=(of_match*)qcom_eusb2_of_match,
};

REGISTER_DRIVER(qcom_eusb2_driver);
