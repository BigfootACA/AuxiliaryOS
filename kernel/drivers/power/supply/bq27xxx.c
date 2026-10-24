/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* TI BQ27xxx/BQ28xxx/BQ34xxx/BQ78xxx gauges, adapted from Linux mainline. */

#define TAG "bq27xxx"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<time.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/core/irq.h>
#include<kernel/power/power_supply.h>

#define BQ_INVALID 0xff
#define BQ_OPT_ZERO BIT(0)
#define BQ_OPT_OTDC BIT(1)
#define BQ_OPT_UTOT BIT(2)
#define BQ_OPT_Z_BITS BIT(3)
#define BQ_OPT_SOC_BYTE BIT(4)
#define BQ_OPT_HAS_CI BIT(5)
#define BQ_OPT_MULTI_CHEM BIT(6)

enum bq_reg_index{
	BQ_TEMP,BQ_VOLT,BQ_CURRENT,BQ_FLAGS,BQ_TTE,BQ_TTF,BQ_TTECP,
	BQ_NAC,BQ_RC,BQ_FCC,BQ_CYCLE,BQ_ENERGY,BQ_SOC,BQ_DCAP,BQ_POWER,
	BQ_SEDVF,BQ_PKCFG,
	BQ_REG_COUNT,
};

typedef struct bq_profile{
	const uint8_t*regs;
	uint32_t options;
}bq_profile;

typedef struct bq_device{
	i2c_client*client;
	const bq_profile*profile;
	power_supply*psy;
	power_supply_desc desc;
	char supply_name[80];
	unsigned irq;
	bool irq_registered;
}bq_device;

#define R(_t,_v,_i,_f,_te,_tf,_tcp,_nac,_rc,_fcc,_cy,_en,_soc,_dc,_pw,_sed,_pk) \
	{(_t),(_v),(_i),(_f),(_te),(_tf),(_tcp),(_nac),(_rc),(_fcc),(_cy),(_en),(_soc),(_dc),(_pw),(_sed),(_pk)}

static const uint8_t bq27000_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,0x18,0x26,0x0c,BQ_INVALID,0x12,0x2a,0x22,0x0b,0x76,0x24,0x77,0x7c);
static const uint8_t bq27010_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,0x18,0x26,0x0c,BQ_INVALID,0x12,0x2a,BQ_INVALID,0x0b,0x76,BQ_INVALID,0x77,0x7c);
static const uint8_t bq2750x_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,BQ_INVALID,BQ_INVALID,0x0c,0x10,0x12,0x2a,BQ_INVALID,0x2c,0x3c,BQ_INVALID,BQ_INVALID,BQ_INVALID);
static const uint8_t bq27500_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,0x18,0x26,0x0c,0x10,0x12,0x2a,0x22,0x2c,0x3c,0x24,BQ_INVALID,BQ_INVALID);
static const uint8_t bq27510g3_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,BQ_INVALID,BQ_INVALID,0x0c,0x10,0x12,0x1e,BQ_INVALID,0x20,0x2e,BQ_INVALID,BQ_INVALID,BQ_INVALID);
static const uint8_t bq27520g1_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,0x18,0x26,0x0c,0x10,0x12,BQ_INVALID,0x22,0x2c,0x3c,0x24,BQ_INVALID,BQ_INVALID);
static const uint8_t bq27520g3_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,BQ_INVALID,0x26,0x0c,0x10,0x12,0x2a,0x22,0x2c,0x3c,0x24,BQ_INVALID,BQ_INVALID);
static const uint8_t bq27520g4_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,BQ_INVALID,BQ_INVALID,0x0c,0x10,0x12,0x1e,BQ_INVALID,0x20,BQ_INVALID,BQ_INVALID,BQ_INVALID,BQ_INVALID);
static const uint8_t bq27521_regs[BQ_REG_COUNT]=
	R(
		0x0a,0x0c,0x0e,0x08,BQ_INVALID,BQ_INVALID,BQ_INVALID,
		BQ_INVALID,BQ_INVALID,BQ_INVALID,BQ_INVALID,BQ_INVALID,
		BQ_INVALID,BQ_INVALID,BQ_INVALID,BQ_INVALID,BQ_INVALID
	);
static const uint8_t bq27530_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,BQ_INVALID,BQ_INVALID,0x0c,0x10,0x12,0x2a,BQ_INVALID,0x2c,BQ_INVALID,0x24,BQ_INVALID,BQ_INVALID);
static const uint8_t bq27541_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,BQ_INVALID,BQ_INVALID,0x0c,0x10,0x12,0x2a,BQ_INVALID,0x2c,0x3c,0x24,BQ_INVALID,BQ_INVALID);
static const uint8_t bq27545_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,BQ_INVALID,BQ_INVALID,0x0c,0x10,0x12,0x2a,BQ_INVALID,0x2c,BQ_INVALID,0x24,BQ_INVALID,BQ_INVALID);
static const uint8_t bq27421_regs[BQ_REG_COUNT]=
	R(0x02,0x04,0x10,0x06,BQ_INVALID,BQ_INVALID,BQ_INVALID,0x08,0x0c,0x0e,BQ_INVALID,BQ_INVALID,0x1c,0x3c,0x18,BQ_INVALID,BQ_INVALID);
static const uint8_t bq27426_regs[BQ_REG_COUNT]=
	R(0x02,0x04,0x10,0x06,BQ_INVALID,BQ_INVALID,BQ_INVALID,0x08,0x0c,0x0e,BQ_INVALID,BQ_INVALID,0x1c,BQ_INVALID,0x18,BQ_INVALID,BQ_INVALID);
/*
 * On this gauge 0x22 reads back the voltage, so it serves neither energy nor
 * average power, and 0x16/0x18 stay 0 charging or not, so no time estimate.
 */
static const uint8_t bq27z561_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,BQ_INVALID,BQ_INVALID,BQ_INVALID,BQ_INVALID,0x10,0x12,0x2a,BQ_INVALID,0x2c,0x3c,BQ_INVALID,BQ_INVALID,BQ_INVALID);
static const uint8_t bq34z100_regs[BQ_REG_COUNT]=
	R(0x0c,0x08,0x0a,0x0e,0x18,0x1a,BQ_INVALID,BQ_INVALID,0x04,0x06,0x2c,0x24,0x02,0x3c,0x22,BQ_INVALID,BQ_INVALID);
static const uint8_t bq78z100_regs[BQ_REG_COUNT]=
	R(0x06,0x08,0x14,0x0a,0x16,0x18,BQ_INVALID,BQ_INVALID,0x10,0x12,0x2a,BQ_INVALID,0x2c,0x3c,0x22,BQ_INVALID,BQ_INVALID);

#define PROFILE(_name,_opts) static const bq_profile _name={_name##_regs,(_opts)}
PROFILE(bq27000,BQ_OPT_ZERO|BQ_OPT_SOC_BYTE|BQ_OPT_HAS_CI);
PROFILE(bq27010,BQ_OPT_ZERO|BQ_OPT_SOC_BYTE|BQ_OPT_HAS_CI);
PROFILE(bq2750x,BQ_OPT_OTDC);
PROFILE(bq27500,BQ_OPT_OTDC);
PROFILE(bq27510g3,BQ_OPT_OTDC);
PROFILE(bq27520g1,BQ_OPT_OTDC);
PROFILE(bq27520g3,BQ_OPT_OTDC);
PROFILE(bq27520g4,BQ_OPT_OTDC);
PROFILE(bq27521,0);
PROFILE(bq27530,BQ_OPT_UTOT);
PROFILE(bq27541,BQ_OPT_OTDC);
PROFILE(bq27545,BQ_OPT_OTDC);
PROFILE(bq27421,BQ_OPT_UTOT);
PROFILE(bq27426,BQ_OPT_UTOT);
PROFILE(bq27z561,BQ_OPT_Z_BITS);
PROFILE(bq34z100,BQ_OPT_OTDC|BQ_OPT_SOC_BYTE|BQ_OPT_HAS_CI|BQ_OPT_MULTI_CHEM);
PROFILE(bq78z100,BQ_OPT_Z_BITS);

static const enum power_supply_property bq_properties[]={
	POWER_SUPPLY_PROP_STATUS,POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CAPACITY,POWER_SUPPLY_PROP_CAPACITY_LEVEL,
	POWER_SUPPLY_PROP_TEMP,POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG,POWER_SUPPLY_PROP_TIME_TO_FULL_NOW,
	POWER_SUPPLY_PROP_TECHNOLOGY,POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_NOW,POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_CYCLE_COUNT,POWER_SUPPLY_PROP_ENERGY_NOW,
	POWER_SUPPLY_PROP_POWER_AVG,POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_MANUFACTURER,POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN,
	POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
};

static int bq_read(bq_device*bq,enum bq_reg_index index,bool byte,int*value){
	uint16_t word;
	uint8_t data,reg;
	int r;
	if(unlikely(!bq||!value||index>=BQ_REG_COUNT))return EINVAL;
	reg=bq->profile->regs[index];
	if(reg==BQ_INVALID)return ENOTSUP;
	if(byte){
		if((r=i2c_smbus_read_byte_data(bq->client,reg,&data))!=0)return r;
		*value=data;
	}else{
		if((r=i2c_smbus_read_word_data(bq->client,reg,&word))!=0)return r;
		*value=word;
	}
	return 0;
}

static int bq_flags(bq_device*bq,int*flags){
	return bq_read(bq,BQ_FLAGS,!!(bq->profile->options&BQ_OPT_ZERO),flags);
}

static int bq_current(bq_device*bq,int flags,int*current){
	int value,r;
	if((r=bq_read(bq,BQ_CURRENT,false,&value))!=0)return r;
	if(bq->profile->options&BQ_OPT_ZERO){
		value=value*3570/20;
		if(!(flags&BIT(7)))value=-value;
	}else value=(int16_t)(uint16_t)value*1000;
	*current=value;
	return 0;
}

static int bq_charge(bq_device*bq,enum bq_reg_index reg,int*charge){
	int value,r;
	if((r=bq_read(bq,reg,false,&value))!=0)return r;
	*charge=(bq->profile->options&BQ_OPT_ZERO)?value*3570/20:value*1000;
	return 0;
}

static bool bq_is_full(bq_device*bq,int flags){
	if(bq->profile->options&BQ_OPT_ZERO)return !!(flags&BIT(5));
	if(bq->profile->options&BQ_OPT_Z_BITS)return !!(flags&BIT(5));
	return !!(flags&BIT(9));
}

static int bq_status(bq_device*bq,int flags,int*status){
	int current,r;
	if(bq_is_full(bq,flags))*status=POWER_SUPPLY_STATUS_FULL;
	else if((r=bq_current(bq,flags,&current))!=0)return r;
	else if(current>0)*status=POWER_SUPPLY_STATUS_CHARGING;
	else if(current<0)*status=POWER_SUPPLY_STATUS_DISCHARGING;
	else *status=POWER_SUPPLY_STATUS_NOT_CHARGING;
	return 0;
}

static int bq_health(bq_device*bq,int flags){
	uint32_t opts=bq->profile->options;
	if((opts&BQ_OPT_OTDC)&&(flags&(BIT(14)|BIT(15))))
		return POWER_SUPPLY_HEALTH_OVERHEAT;
	if((opts&BQ_OPT_UTOT)&&(flags&BIT(15)))
		return POWER_SUPPLY_HEALTH_OVERHEAT;
	if((opts&BQ_OPT_UTOT)&&(flags&BIT(14)))
		return POWER_SUPPLY_HEALTH_COLD;
	if((opts&BQ_OPT_Z_BITS)&&(flags&BIT(4)))return POWER_SUPPLY_HEALTH_DEAD;
	if((opts&BQ_OPT_ZERO)&&(flags&(BIT(0)|BIT(1))))
		return POWER_SUPPLY_HEALTH_DEAD;
	if(!(opts&(BQ_OPT_ZERO|BQ_OPT_Z_BITS))&&(flags&(BIT(1)|BIT(2))))
		return POWER_SUPPLY_HEALTH_DEAD;
	if((opts&BQ_OPT_HAS_CI)&&(flags&BIT(4)))
		return POWER_SUPPLY_HEALTH_CALIBRATION_REQUIRED;
	return POWER_SUPPLY_HEALTH_GOOD;
}

static int bq_capacity_level(bq_device*bq,int flags){
	uint32_t opts=bq->profile->options;
	if(bq_is_full(bq,flags))return POWER_SUPPLY_CAPACITY_LEVEL_FULL;
	if((opts&BQ_OPT_Z_BITS)&&(flags&BIT(4)))
		return POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL;
	if((opts&BQ_OPT_ZERO)&&(flags&BIT(0)))
		return POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL;
	if((opts&BQ_OPT_ZERO)&&(flags&BIT(1)))return POWER_SUPPLY_CAPACITY_LEVEL_LOW;
	if(!(opts&(BQ_OPT_ZERO|BQ_OPT_Z_BITS))&&(flags&BIT(1)))
		return POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL;
	if(!(opts&(BQ_OPT_ZERO|BQ_OPT_Z_BITS))&&(flags&BIT(2)))
		return POWER_SUPPLY_CAPACITY_LEVEL_LOW;
	return POWER_SUPPLY_CAPACITY_LEVEL_NORMAL;
}

static int bq_get_property(power_supply*psy,enum power_supply_property property,union power_supply_propval*val){
	bq_device*bq=power_supply_get_drvdata(psy);
	int raw,flags,r;
	if(unlikely(!bq||!val))return EINVAL;
	if(property==POWER_SUPPLY_PROP_MANUFACTURER){
		val->strval="Texas Instruments";
		return 0;
	}
	if(property==POWER_SUPPLY_PROP_TECHNOLOGY){
		val->intval=bq->profile->options&BQ_OPT_MULTI_CHEM?
			POWER_SUPPLY_TECHNOLOGY_UNKNOWN:POWER_SUPPLY_TECHNOLOGY_LION;
		return 0;
	}
	if((r=bq_flags(bq,&flags))!=0){
		if(property==POWER_SUPPLY_PROP_PRESENT){
			val->intval=0;
			return 0;
		}
		return r;
	}
	switch(property){
		case POWER_SUPPLY_PROP_PRESENT:val->intval=1;return 0;
		case POWER_SUPPLY_PROP_STATUS:return bq_status(bq,flags,&val->intval);
		case POWER_SUPPLY_PROP_HEALTH:
			val->intval=bq_health(bq,flags);return 0;
		case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
			val->intval=bq_capacity_level(bq,flags);return 0;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:
			if((r=bq_read(bq,BQ_VOLT,false,&raw))==0)val->intval=raw*1000;
			return r;
		case POWER_SUPPLY_PROP_CURRENT_NOW:
			return bq_current(bq,flags,&val->intval);
		case POWER_SUPPLY_PROP_CAPACITY:
			r=bq_read(bq,BQ_SOC,!!(bq->profile->options&BQ_OPT_SOC_BYTE),&raw);
			if(!r)val->intval=raw;
			return r;
		case POWER_SUPPLY_PROP_TEMP:
			if((r=bq_read(bq,BQ_TEMP,false,&raw))==0)
				val->intval=(bq->profile->options&BQ_OPT_ZERO?raw*5/2:raw)-2731;
			return r;
		case POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW:
		case POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG:
		case POWER_SUPPLY_PROP_TIME_TO_FULL_NOW:{
			enum bq_reg_index reg=property==POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW?
				BQ_TTE:(property==POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG?BQ_TTECP:BQ_TTF);
			if((r=bq_read(bq,reg,false,&raw))==0){
				if(raw==UINT16_MAX)return ENODATA;
				val->intval=raw*60;
			}
			return r;
		}
		case POWER_SUPPLY_PROP_CHARGE_NOW:
			return bq_charge(
				bq,
				bq->profile->regs[BQ_NAC]!=BQ_INVALID?BQ_NAC:BQ_RC,
				&val->intval
			);
		case POWER_SUPPLY_PROP_CHARGE_FULL:return bq_charge(bq,BQ_FCC,&val->intval);
		case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
			if((r=bq_read(bq,BQ_DCAP,false,&raw))==0)
				val->intval=(bq->profile->options&BQ_OPT_ZERO)?
					(raw<<8)*3570/20:raw*1000;
			return r;
		case POWER_SUPPLY_PROP_CYCLE_COUNT:
			if((r=bq_read(bq,BQ_CYCLE,false,&raw))==0)val->intval=raw;
			return r;
		case POWER_SUPPLY_PROP_ENERGY_NOW:
			if((r=bq_read(bq,BQ_ENERGY,false,&raw))==0)
				val->intval=(bq->profile->options&BQ_OPT_ZERO)?raw*29200/20:raw*1000;
			return r;
		case POWER_SUPPLY_PROP_POWER_AVG:
			if((r=bq_read(bq,BQ_POWER,false,&raw))==0)
				val->intval=(bq->profile->options&BQ_OPT_ZERO)?
					raw*29200/20:(int16_t)(uint16_t)raw*10000;
			return r;
		case POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN:
			if((r=bq_read(bq,BQ_SEDVF,true,&raw))==0)
				val->intval=raw*8000+2048000;
			return r;
		case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
			if((r=bq_read(bq,BQ_PKCFG,true,&raw))==0)
				val->intval=3968000+48000*((raw>>5)&3);
			return r;
		default:return ENOTSUP;
	}
}

static bool bq_irq(unsigned irq,void*arg){
	bq_device*bq=arg;
	if(!bq||irq!=bq->irq)return false;
	power_supply_changed(bq->psy);
	return true;
}

static int bq_probe(i2c_client*client,const i2c_device_id*id){
	bq_device*bq;
	power_supply_config config;
	const bq_profile*profile;
	irq_type type;
	int r;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	profile=client->of_match?client->of_match->data:
		(id?(const bq_profile*)id->driver_data:NULL);
	if(unlikely(!profile))return ENODEV;
	if(unlikely(!(bq=zalloc(sizeof(*bq)))))return ENOMEM;
	bq->client=client;
	bq->profile=profile;
	snprintf(bq->supply_name,sizeof(bq->supply_name),"%s-%d-%02x",client->name,client->adapter->nr,client->addr);
	bq->desc=(power_supply_desc){
		.name=bq->supply_name,
		.type=POWER_SUPPLY_TYPE_BATTERY,
		.properties=bq_properties,
		.num_properties=ARRAY_SIZE(bq_properties),
		.get_property=bq_get_property,
	};
	config=(power_supply_config){
		.dev=client->adapter->dev,
		.of_node=&client->of_node,
		.driver_data=bq,
	};
	if(!(bq->psy=power_supply_register(client->adapter->dev,&bq->desc,&config))){
		r=errno?:EIO;
		goto fail;
	}
	if(!of_irq_get(&client->of_node,0,&bq->irq,&type)){
		if(type!=IRQ_TYPE_NONE&&(r=irq_set_type(bq->irq,type))!=0&&r!=ENOTSUP)
			goto fail_psy;
		if((r=irq_register(bq->irq,bq_irq,bq,bq->supply_name))!=0)goto fail_psy;
		bq->irq_registered=true;
	}
	client->data=bq;
	dev_info(client->adapter->dev,"%s gauge registered%s",bq->supply_name,bq->irq_registered?" with IRQ":"");
	return 0;
fail_psy:
	(void)power_supply_unregister(bq->psy);
	bq->psy=NULL;
fail:
	free(bq);
	return r;
}

static int bq_remove(i2c_client*client){
	bq_device*bq=client?client->data:NULL;
	int r;
	if(!bq)return 0;
	if(bq->irq_registered&&(r=irq_unregister_handler(bq->irq,bq_irq,bq))!=0)return r;
	bq->irq_registered=false;
	if((r=power_supply_unregister(bq->psy))!=0)return r;
	bq->psy=NULL;
	client->data=NULL;
	bq->client=NULL;
	free(bq);
	return 0;
}

#define BQ_ID(_name,_profile) {_name,(uintptr_t)&_profile}
#define BQ_OF(_compatible,_profile) {_compatible,&_profile}
static const i2c_device_id bq_ids[]={
	BQ_ID("bq27200",bq27000),
	BQ_ID("bq27210",bq27010),
	BQ_ID("bq27500",bq2750x),
	BQ_ID("bq27510",bq27510g3),
	BQ_ID("bq27520",bq27510g3),
	BQ_ID("bq27500-1",bq27500),
	BQ_ID("bq27510g1",bq27500),
	BQ_ID("bq27510g2",bq27500),
	BQ_ID("bq27510g3",bq27510g3),
	BQ_ID("bq27520g1",bq27520g1),
	BQ_ID("bq27520g2",bq27500),
	BQ_ID("bq27520g3",bq27520g3),
	BQ_ID("bq27520g4",bq27520g4),
	BQ_ID("bq27521",bq27521),
	BQ_ID("bq27530",bq27530),
	BQ_ID("bq27531",bq27530),
	BQ_ID("bq27541",bq27541),
	BQ_ID("bq27542",bq27541),
	BQ_ID("bq27546",bq27541),
	BQ_ID("bq27742",bq27541),
	BQ_ID("bq27545",bq27545),
	BQ_ID("bq27411",bq27421),
	BQ_ID("bq27421",bq27421),
	BQ_ID("bq27425",bq27421),
	BQ_ID("bq27426",bq27426),
	BQ_ID("bq27441",bq27421),
	BQ_ID("bq27621",bq27421),
	BQ_ID("bq27z561",bq27z561),
	BQ_ID("bq28z610",bq27z561),
	BQ_ID("bq34z100",bq34z100),
	BQ_ID("bq78z100",bq78z100),
	{{0},0},
};
static const of_match bq_matches[]={
	BQ_OF("ti,bq27200",bq27000),
	BQ_OF("ti,bq27210",bq27010),
	BQ_OF("ti,bq27500",bq2750x),
	BQ_OF("ti,bq27510",bq27510g3),
	BQ_OF("ti,bq27520",bq27510g3),
	BQ_OF("ti,bq27500-1",bq27500),
	BQ_OF("ti,bq27510g1",bq27500),
	BQ_OF("ti,bq27510g2",bq27500),
	BQ_OF("ti,bq27510g3",bq27510g3),
	BQ_OF("ti,bq27520g1",bq27520g1),
	BQ_OF("ti,bq27520g2",bq27500),
	BQ_OF("ti,bq27520g3",bq27520g3),
	BQ_OF("ti,bq27520g4",bq27520g4),
	BQ_OF("ti,bq27521",bq27521),
	BQ_OF("ti,bq27530",bq27530),
	BQ_OF("ti,bq27531",bq27530),
	BQ_OF("ti,bq27541",bq27541),
	BQ_OF("ti,bq27542",bq27541),
	BQ_OF("ti,bq27546",bq27541),
	BQ_OF("ti,bq27742",bq27541),
	BQ_OF("ti,bq27545",bq27545),
	BQ_OF("ti,bq27411",bq27421),
	BQ_OF("ti,bq27421",bq27421),
	BQ_OF("ti,bq27425",bq27421),
	BQ_OF("ti,bq27426",bq27426),
	BQ_OF("ti,bq27441",bq27421),
	BQ_OF("ti,bq27621",bq27421),
	BQ_OF("ti,bq27z561",bq27z561),
	BQ_OF("ti,bq27z561_master",bq27z561),
	BQ_OF("ti,bq27z561_slave",bq27z561),
	BQ_OF("ti,bq28z610",bq27z561),
	BQ_OF("ti,bq34z100",bq34z100),
	BQ_OF("ti,bq78z100",bq78z100),
	{NULL,NULL},
};
static i2c_driver bq_driver={
	.name="bq27xxx-battery",
	.id_table=bq_ids,
	.of_match_table=bq_matches,
	.probe=bq_probe,
	.remove=bq_remove,
};

static void bq_init(void){
	int r=i2c_register_driver(&bq_driver);
	if(r&&r!=EEXIST)log_warn("I2C registration failed: %s",strerror(r));
}
KERNEL_CONSTRUCTOR(bq_init);
