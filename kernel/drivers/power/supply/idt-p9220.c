/* SPDX-License-Identifier: GPL-2.0-only */
/* P9220 receiver telemetry from downstream idtp9220.c. */
#define TAG "idt-p9220"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/initdata.h>
#include<kernel/connections/pinctrl.h>
#include"idt-p9220.h"

static int p9220_read(p9220*chip,unsigned reg,uint8_t*data,unsigned length){
	i2c_client*c=chip->bus.client;
	uint8_t address[]={reg>>8,reg&255};
	i2c_msg msgs[]={
		{.addr=c->addr,.len=2,.buf=address},
		{.addr=c->addr,.flags=I2C_M_RD,.len=length,.buf=data},
	};
	int done=0,r=i2c_transfer(c->adapter,msgs,ARRAY_SIZE(msgs),&done);
	return r?:done==2?0:EIO;
}

static int p9220_sample_read(p9220*chip,p9220_sample*sample){
	uint8_t status,voltage[2],current[2];
	int r;
	*sample=(p9220_sample){.health=POWER_SUPPLY_HEALTH_UNKNOWN,.status=POWER_SUPPLY_STATUS_NOT_CHARGING};
	r=p9220_read(chip,0x34,&status,1);
	/* A receiver without a transmitter field may not answer on I2C. */
	if(r==ENXIO||r==EREMOTEIO)return 0;
	if(r)return r;
	sample->online=!!(status&BIT(7));
	sample->health=status&BIT(2)?POWER_SUPPLY_HEALTH_OVERHEAT:
		status&BIT(1)?POWER_SUPPLY_HEALTH_OVERVOLTAGE:
		status&BIT(0)?POWER_SUPPLY_HEALTH_OVERCURRENT:POWER_SUPPLY_HEALTH_GOOD;
	if(!sample->online)return 0;
	if((r=p9220_read(chip,0x3c,voltage,2))!=0)return r;
	if((r=p9220_read(chip,0x44,current,2))!=0)return r;
	unsigned raw=voltage[0]|((voltage[1]&15)<<8);
	sample->voltage_uv=(uint64_t)raw*12600000/4095+35000;
	sample->current_ua=(current[0]|(current[1]<<8))*1000;
	if(sample->current_ua&&sample->health==POWER_SUPPLY_HEALTH_GOOD)sample->status=POWER_SUPPLY_STATUS_CHARGING;
	return 0;
}

static int p9220_get_property(power_supply*psy,enum power_supply_property property,union power_supply_propval*value){
	p9220*chip=power_supply_get_drvdata(psy);
	p9220_sample sample;
	int r;
	if(property==POWER_SUPPLY_PROP_MODEL_NAME){value->strval="P9220";return 0;}
	mutex_lock_uninterruptible(&chip->lock);
	r=chip->stopping?ENODEV:p9220_sample_read(chip,&sample);
	mutex_unlock(&chip->lock);
	if(r)return r;
	switch(property){
		case POWER_SUPPLY_PROP_PRESENT:
		case POWER_SUPPLY_PROP_ONLINE:value->intval=sample.online;return 0;
		case POWER_SUPPLY_PROP_STATUS:value->intval=sample.status;return 0;
		case POWER_SUPPLY_PROP_HEALTH:value->intval=sample.health;return 0;
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:value->intval=sample.voltage_uv;return 0;
		case POWER_SUPPLY_PROP_CURRENT_NOW:value->intval=sample.current_ua;return 0;
		default:return EINVAL;
	}
}

static const enum power_supply_property p9220_properties[]={
	POWER_SUPPLY_PROP_MODEL_NAME,POWER_SUPPLY_PROP_PRESENT,POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,POWER_SUPPLY_PROP_CURRENT_NOW,
};

const power_supply_desc p9220_supply_desc={
	.name="p9220",.type=POWER_SUPPLY_TYPE_WIRELESS,.properties=p9220_properties,
	.num_properties=ARRAY_SIZE(p9220_properties),.get_property=p9220_get_property,
};

void p9220_poll(work_struct*work){
	p9220*chip=container_of(to_delayed_work(work),p9220,poll);
	p9220_sample sample;
	mutex_lock_uninterruptible(&chip->lock);
	if(!chip->stopping){
		if(!p9220_sample_read(chip,&sample)&&memcmp(&sample,&chip->last,sizeof(sample))){
			chip->last=sample;
			power_supply_changed(chip->psy);
		}
		mod_delayed_work(system_wq,&chip->poll,2000);
	}
	mutex_unlock(&chip->lock);
}

static int p9220_remove(device*dev){
	p9220*chip=dev->data;
	int r;
	mutex_lock_uninterruptible(&chip->lock);
	chip->stopping=true;
	mutex_unlock(&chip->lock);
	cancel_delayed_work_sync(&chip->poll);
	if(chip->psy){
		if((r=power_supply_unregister(chip->psy))!=0)return r;
		chip->psy=NULL;
	}
	return chip->bus.client?i2c_device_release(&chip->bus):0;
}

static int p9220_probe(device*dev){
	p9220*chip=dev->data;
	int r,cleanup;
	mutex_init(&chip->lock,"p9220");
	INIT_DELAYED_WORK(&chip->poll,p9220_poll);
	if((r=i2c_device_init(dev,&chip->bus))!=0)return r;
	r=pinctrl_select_state(dev,"idt_active");
	if(r&&r!=ENOENT)goto fail;
	chip->desc=p9220_supply_desc;
	chip->desc.name=dev->id;
	power_supply_config config={.dev=dev,.of_node=&dev->of,.driver_data=chip};
	chip->psy=power_supply_register(dev,&chip->desc,&config);
	if(!chip->psy){r=errno?:ENOMEM;goto fail;}
	schedule_delayed_work(&chip->poll,0);
	return 0;
fail:
	cleanup=p9220_remove(dev);
	if(cleanup)dev->remove_pending=true;
	return cleanup?:r;
}

static of_match p9220_matches[]={{"idt,p9220",NULL},{NULL,NULL}};
static driver p9220_driver={
	.id="idt-p9220",.name="P9220 wireless power receiver",.type=DRIVER_GENERIC,
	.data_size=sizeof(p9220),.probe=p9220_probe,.remove=p9220_remove,.of=p9220_matches,
};
REGISTER_DRIVER(p9220_driver);
