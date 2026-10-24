/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "p9220-test"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/power/supply/idt-p9220.h"

typedef struct p9220_fixture{
	p9220 chip;
	device dev;
	i2c_adapter adapter;
	i2c_client client;
	uint8_t regs[128];
	int error;
	unsigned fault,reads,writes;
	bool partial;
}p9220_fixture;

static int p9220_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	p9220_fixture*f=adapter->algo_data;
	*done=0;
	if(count!=2||msgs[0].len!=2||msgs[0].flags||msgs[1].flags!=I2C_M_RD){f->writes++;return EINVAL;}
	unsigned addr=(msgs[0].buf[0]<<8)|msgs[0].buf[1];
	f->reads++;
	if(f->error&&(!f->fault||f->fault==addr))return f->error;
	if(addr+msgs[1].len>sizeof(f->regs))return EINVAL;
	memcpy(msgs[1].buf,f->regs+addr,msgs[1].len);
	*done=f->partial?1:2;
	return 0;
}

static int p9220_value(p9220*chip,enum power_supply_property prop,int*value){
	union power_supply_propval val;
	int r=power_supply_get_property(chip->psy,prop,&val);
	if(!r)*value=val.intval;
	return r;
}

static int p9220_test(void){
	static const i2c_algorithm ops={.master_xfer=p9220_xfer};
	p9220_fixture*f=zalloc(sizeof(*f));
	unsigned passed=0,failed=0;
	int r=ENOMEM,value;
	if(!f)return r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	f->adapter=(i2c_adapter){.nr=-1,.algo=&ops,.algo_data=f};
	strcpy(f->adapter.name,"p9220-test");
	if((r=i2c_add_adapter(&f->adapter))!=0)goto out;
	f->client=(i2c_client){.adapter=&f->adapter,.addr=0x61};
	f->chip.bus.client=&f->client;
	mutex_init(&f->chip.lock,"p9220-test");
	INIT_DELAYED_WORK(&f->chip.poll,p9220_poll);
	f->chip.desc=p9220_supply_desc;
	f->chip.desc.name="p9220-test";
	power_supply_config config={.dev=&f->dev,.driver_data=&f->chip};
	f->chip.psy=power_supply_register(&f->dev,&f->chip.desc,&config);
	if(!f->chip.psy){r=errno?:ENOMEM;goto out;}
	check(f->chip.psy->desc->type==POWER_SUPPLY_TYPE_WIRELESS);
	check(!p9220_value(&f->chip,POWER_SUPPLY_PROP_ONLINE,&value)&&!value);
	check(!p9220_value(&f->chip,POWER_SUPPLY_PROP_VOLTAGE_NOW,&value)&&!value);
	f->regs[0x34]=128;f->regs[0x3c]=255;f->regs[0x3d]=0xaf;f->regs[0x44]=0xf4;f->regs[0x45]=1;
	check(!p9220_value(&f->chip,POWER_SUPPLY_PROP_VOLTAGE_NOW,&value)&&value==12635000);
	check(!p9220_value(&f->chip,POWER_SUPPLY_PROP_CURRENT_NOW,&value)&&value==500000);
	check(!p9220_value(&f->chip,POWER_SUPPLY_PROP_STATUS,&value)&&value==POWER_SUPPLY_STATUS_CHARGING);
	f->regs[0x34]|=4;
	check(!p9220_value(&f->chip,POWER_SUPPLY_PROP_HEALTH,&value)&&value==POWER_SUPPLY_HEALTH_OVERHEAT);
	check(!p9220_value(&f->chip,POWER_SUPPLY_PROP_STATUS,&value)&&value==POWER_SUPPLY_STATUS_NOT_CHARGING);
	f->error=ENXIO;
	check(!p9220_value(&f->chip,POWER_SUPPLY_PROP_ONLINE,&value)&&!value);
	f->error=EREMOTEIO;
	check(!p9220_value(&f->chip,POWER_SUPPLY_PROP_CURRENT_NOW,&value)&&!value);
	f->error=EIO;
	check(p9220_value(&f->chip,POWER_SUPPLY_PROP_VOLTAGE_NOW,&value)==EIO);
	f->fault=0x3c;
	check(p9220_value(&f->chip,POWER_SUPPLY_PROP_VOLTAGE_NOW,&value)==EIO);
	f->error=0;f->partial=true;
	check(p9220_value(&f->chip,POWER_SUPPLY_PROP_ONLINE,&value)==EIO);
	f->partial=false;
	p9220_poll(&f->chip.poll.work);
	check(f->chip.psy->change_generation==1&&delayed_work_pending(&f->chip.poll));
	flush_delayed_work(&f->chip.poll);
	check(f->chip.psy->change_generation==1);
	f->regs[0x34]=0;
	flush_delayed_work(&f->chip.poll);
	check(f->chip.psy->change_generation==2&&!f->chip.last.online);
	check(!f->writes&&!power_supply_property_is_writeable(f->chip.psy,POWER_SUPPLY_PROP_VOLTAGE_NOW));
	f->chip.stopping=true;
	cancel_delayed_work_sync(&f->chip.poll);
	check(p9220_value(&f->chip,POWER_SUPPLY_PROP_STATUS,&value)==ENODEV);
	r=0;
out:
	if(f->chip.psy){
		f->chip.stopping=true;
		cancel_delayed_work_sync(&f->chip.poll);
		check(!power_supply_unregister(f->chip.psy));
	}
	if(f->adapter.registered)check(!i2c_del_adapter(&f->adapter));
	free(f);
	log_info("P9220 self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(p9220,"p9220","Wireless receiver telemetry",p9220_test,SELFTEST_DEFAULT);
