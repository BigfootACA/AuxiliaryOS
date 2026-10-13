/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rtc-ds1307"
#include"ds1307-internal.h"

static int ds_eeprom_read(eeprom_device*eeprom,uint32_t offset,void*buf,size_t len){
	ds1307*ds=eeprom?eeprom->priv:NULL;
	int r;
	if(unlikely(!ds||!ds->client))return ENODEV;
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	r=ds_read_block(ds,(uint8_t)(ds->desc->nvram_offset+offset),buf,len);
	mutex_unlock(&ds->op_lock);
	return r;
}

static int ds_eeprom_write(eeprom_device*eeprom,uint32_t offset,const void*buf,size_t len){
	ds1307*ds=eeprom?eeprom->priv:NULL;
	int r;
	if(unlikely(!ds||!ds->client))return ENODEV;
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	r=ds_write_block(ds,(uint8_t)(ds->desc->nvram_offset+offset),buf,len);
	mutex_unlock(&ds->op_lock);
	return r;
}

static const eeprom_ops ds_eeprom_ops={
	.read=ds_eeprom_read,
	.write=ds_eeprom_write,
};

int ds_register_eeprom(ds1307*ds){
	int r;
	if(!ds->desc->nvram_size)return 0;
	snprintf(ds->eeprom_name,sizeof(ds->eeprom_name),"ds1307-nvram-%d-%02x",ds->client->adapter->nr,ds->client->addr);
	ds->eeprom=(eeprom_device){
		.name=ds->eeprom_name,
		.dev=&ds->rtc_dev,
		.ops=&ds_eeprom_ops,
		.priv=ds,
		.of_fdt=of_node_get_fdt(&ds->client->of_node),
		.of_node=ds->client->of_node.node,
		.size=ds->desc->nvram_size,
		.write_size=1,
		.of_node_valid=true,
	};
	if((r=eeprom_register_device(&ds->eeprom))==0)ds->eeprom_registered=true;
	return r;
}

static int ds_wdt_stop(watchdog_device*watchdog){
	ds1307*ds=watchdog&&watchdog->dev?watchdog->dev->data:NULL;
	int r;
	if(unlikely(!ds||!ds->client))return ENODEV;
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	r=ds_update_bits_locked(ds,DS1388_REG_CONTROL,DS1388_BIT_WDE|DS1388_BIT_RST,0);
	mutex_unlock(&ds->op_lock);
	return r;
}

static int ds_wdt_program(watchdog_device*watchdog,bool enable){
	ds1307*ds=watchdog&&watchdog->dev?watchdog->dev->data:NULL;
	uint8_t regs[2]={0};
	int r;
	if(unlikely(!ds||!ds->client||watchdog->timeout>99))return EINVAL;
	regs[1]=ds_bcd(watchdog->timeout);
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	if(enable&&(r=ds_update_bits_locked(ds,DS1388_REG_FLAG,DS1388_BIT_WF,0))!=0)goto done;
	if((r=ds_update_bits_locked(ds,DS1388_REG_CONTROL,DS1388_BIT_WDE|DS1388_BIT_RST,0))!=0)goto done;
	if((r=ds_write_block(ds,DS1388_REG_WDOG,regs,sizeof(regs)))!=0)goto done;
	if(enable)r=ds_update_bits_locked(ds,DS1388_REG_CONTROL,DS1388_BIT_WDE|DS1388_BIT_RST,DS1388_BIT_WDE|DS1388_BIT_RST);
done:
	mutex_unlock(&ds->op_lock);
	return r;
}

static int ds_wdt_start(watchdog_device*watchdog){
	return ds_wdt_program(watchdog,true);
}

static int ds_wdt_ping(watchdog_device*watchdog){
	ds1307*ds=watchdog&&watchdog->dev?watchdog->dev->data:NULL;
	uint8_t regs[2];
	int r;
	if(unlikely(!ds||!ds->client))return ENODEV;
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	r=ds_read_block(ds,DS1388_REG_WDOG,regs,sizeof(regs));
	mutex_unlock(&ds->op_lock);
	return r;
}

static int ds_wdt_set_timeout(watchdog_device*watchdog,uint32_t seconds){
	uint32_t old;
	int r=0;
	if(unlikely(!watchdog||seconds<1||seconds>99))return EINVAL;
	old=watchdog->timeout,watchdog->timeout=seconds;
	if(watchdog->running&&(r=ds_wdt_program(watchdog,true))!=0)watchdog->timeout=old;
	return r;
}

static const watchdog_ops ds_wdt_ops={
	.start=ds_wdt_start,
	.stop=ds_wdt_stop,
	.ping=ds_wdt_ping,
	.set_timeout=ds_wdt_set_timeout,
};

int ds_register_watchdog(ds1307*ds){
	int r;
	if(ds->type!=DS_1388)return 0;
	snprintf(ds->watchdog_name,sizeof(ds->watchdog_name),"ds1388-%d-%02x",ds->client->adapter->nr,ds->client->addr);
	ds->watchdog=(watchdog_device){
		.name=ds->watchdog_name,
		.dev=&ds->rtc_dev,
		.ops=&ds_wdt_ops,
		.timeout=99,
		.min_timeout=1,
		.max_timeout=99,
	};
	if((r=watchdog_register(&ds->watchdog))==0)ds->watchdog_registered=true;
	return r;
}
