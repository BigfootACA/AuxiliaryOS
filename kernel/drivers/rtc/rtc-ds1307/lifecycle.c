#define TAG "rtc-ds1307"
#include"ds1307-internal.h"

static bool ds_has_property(of_node*node,const char*name){
	fdt tree=of_node_get_fdt(node);
	int len;
	return tree&&fdt_getprop(tree,node->node,name,&len)!=NULL;
}

static int ds_setup_trickle_locked(ds1307*ds){
	uint32_t ohms,chargeable;
	uint8_t setup;
	bool diode=ds->desc->trickle_default;
	if(!ds->desc->trickle_reg)return 0;
	if(ds->type==RX8130){
		setup=RX8130_BIT_INIEN;
		if(of_read_u32(&ds->client->of_node,"aux-voltage-chargeable",&chargeable)==0&&chargeable==1)setup|=RX8130_BIT_CHGEN;
		return ds_update_bits_locked(ds,RX8130_REG_CONTROL1,RX8130_BIT_INIEN|RX8130_BIT_CHGEN,setup);
	}
	if(of_read_u32(&ds->client->of_node,"trickle-resistor-ohms",&ohms)<0)
		return 0;
	if(of_read_u32(&ds->client->of_node,"aux-voltage-chargeable",&chargeable)==0){
		if(chargeable<=1)diode=!!chargeable;
	}else if(ds_has_property(&ds->client->of_node,"trickle-diode-disable"))
		diode=false;
	setup=DS_TRICKLE_MAGIC|(diode?DS_TRICKLE_DIODE:DS_TRICKLE_NO_DIODE);
	switch(ohms){
		case 250:setup|=DS_TRICKLE_250_OHM;break;
		case 2000:setup|=DS_TRICKLE_2K_OHM;break;
		case 4000:setup|=DS_TRICKLE_4K_OHM;break;
		default:return EINVAL;
	}
	return ds_write_byte(ds,ds->desc->trickle_reg,setup);
}

static int ds_init_device_locked(ds1307*ds,bool want_irq){
	uint8_t regs[8],value;
	int r;
	if((r=ds_setup_trickle_locked(ds))!=0)return r;
	switch(ds->type){
		case DS_1337:case DS_1339:case DS_1341:case DS_3231:
			if((r=ds_read_block(ds,DS1337_REG_CONTROL,regs,2))!=0)return r;
			regs[0]&=(uint8_t)~DS1337_BIT_NEOSC;
			if(want_irq)regs[0]|=DS1337_BIT_INTCN|ds->desc->bbsqi;
			if((r=ds_write_byte(ds,DS1337_REG_CONTROL,regs[0]))!=0)return r;
			break;
		case RX8025:
			if((r=ds_read_block(ds,(RX8025_REG_CTRL1<<4)|8,regs,2))!=0)return r;
			if(!(regs[1]&RX8025_BIT_XST)){
				regs[1]|=RX8025_BIT_XST;
				if((r=ds_write_byte(ds,(RX8025_REG_CTRL2<<4)|8,regs[1]))!=0)return r;
			}
			if(regs[1]&(RX8025_BIT_PON|RX8025_BIT_VDET))
				if((r=ds_write_byte(ds,(RX8025_REG_CTRL2<<4)|8,regs[1]&~(RX8025_BIT_PON|RX8025_BIT_VDET)))!=0)return r;
			if(!(regs[0]&RX8025_BIT_2412))
				if((r=ds_write_byte(ds,(RX8025_REG_CTRL1<<4)|8,regs[0]|RX8025_BIT_2412))!=0)return r;
			break;
		case DS_1388:
			if((r=ds_read_byte(ds,DS1388_REG_CONTROL,&value))!=0)return r;
			if(value&DS1388_BIT_NEOSC)
				r=ds_write_byte(ds,DS1388_REG_CONTROL,value&~DS1388_BIT_NEOSC);
			if(r)return r;
			break;
		default:break;
	}
	if((r=ds_read_block(ds,ds->desc->offset,regs,7))!=0)return r;
	if(ds->type==MCP794XX&&!(regs[DS_REG_WDAY]&MCP_BIT_VBATEN))
		if((r=ds_write_byte(ds,DS_REG_WDAY,regs[DS_REG_WDAY]|MCP_BIT_VBATEN))!=0)return r;
	value=regs[DS_REG_HOUR];
	if(ds->type!=DS_1340&&ds->type!=M41T0&&ds->type!=M41T00&&ds->type!=M41T11&&ds->type!=RX8025&&(value&DS_BIT_12HR)){
		unsigned hour=ds_bin(value&0x1fU);
		if(hour==12)hour=0;
		if(value&DS_BIT_PM)hour+=12;
		if((r=ds_write_byte(ds,ds->desc->offset+DS_REG_HOUR,ds_bcd(hour)))!=0)return r;
	}
	return 0;
}

static int ds_cleanup(ds1307*ds,bool release){
	bool clocks_live=false;
	int r=0,cleanup;
	if(!ds)return EINVAL;
	ds_stop_irq(ds);
	if(ds->provider_registered){
		cleanup=clk_provider_unregister(&ds->provider);
		if(!cleanup)ds->provider_registered=false;
		else r=r?:cleanup;
	}
	for(unsigned i=0;i<2;i++)if(ds->clock_registered[i]){
		cleanup=clk_hw_unregister(&ds->clk_hw[i]);
		if(!cleanup)ds->clock_registered[i]=false;
		else r=r?:cleanup;
	}
	if(ds->watchdog_registered){
		(void)watchdog_stop(&ds->watchdog);
		cleanup=watchdog_unregister(&ds->watchdog);
		if(!cleanup)ds->watchdog_registered=false;
		else r=r?:cleanup;
	}
	if(ds->eeprom_registered){
		cleanup=eeprom_unregister_device(&ds->eeprom);
		if(!cleanup)ds->eeprom_registered=false;
		else r=r?:cleanup;
	}
	if(ds->rtc_registered){
		cleanup=rtc_unregister(&ds->rtc_dev);
		if(!cleanup)ds->rtc_registered=false;
		else r=r?:cleanup;
	}
	for(unsigned i=0;i<2;i++)clocks_live|=ds->clock_registered[i];
	if(release&&!ds->provider_registered&&!ds->watchdog_registered&&!ds->eeprom_registered&&!ds->rtc_registered&&!clocks_live)free(ds);
	return r;
}

void ds_init_alarm_ops(ds1307*ds){
	if(!ds||!ds->desc||!ds->desc->alarm)return;
	/*
	 * DS1337 and RX8130 match day-of-month while MCP794XX matches month
	 * and day; RX8130 has minute granularity. The horizons keep each
	 * alarm inside its next matching occurrence so the hardware cannot
	 * fire it a month or year early.
	 */
	ds->rtc_ops.read_alarm=ds_read_alarm;
	ds->rtc_ops.set_alarm=ds_set_alarm;
	ds->rtc_ops.alarm_enable=ds_alarm_enable;
	ds->rtc_ops.alarm_range_min_sec=946684800LL;
	ds->rtc_ops.alarm_range_max_sec=ds->desc->century_bit?
		7258118399LL:4102444799LL;
	switch(ds->desc->alarm){
		case DS_ALARM_1337:
			ds->rtc_ops.alarm_granularity_sec=1;
			ds->rtc_ops.alarm_horizon_sec=RTC_ALARM_HORIZON_MONTHLY;
			break;
		case DS_ALARM_MCP794XX:
			ds->rtc_ops.alarm_granularity_sec=1;
			ds->rtc_ops.alarm_horizon_sec=RTC_ALARM_HORIZON_YEARLY;
			break;
		case DS_ALARM_RX8130:
			ds->rtc_ops.alarm_granularity_sec=60;
			ds->rtc_ops.alarm_horizon_sec=RTC_ALARM_HORIZON_MONTHLY;
			break;
		default:break;
	}
}

int ds_probe(i2c_client*client,const i2c_device_id*id){
	ds1307*ds;
	uintptr_t match_data;
	irq_type irqtype;
	bool want_irq=false;
	int r;
	if(unlikely(!client||client->data||!client->adapter))return EINVAL;
	if(!(i2c_get_functionality(client->adapter)&I2C_FUNC_I2C))return ENOTSUP;
	match_data=client->of_match?(uintptr_t)client->of_match->data:
		id?id->driver_data:0;
	if(match_data<=DS_UNKNOWN||match_data>RX8130)return ENODEV;
	if(unlikely(!(ds=zalloc(sizeof(*ds)))))return ENOMEM;
	ds->client=client,ds->type=(ds_type)match_data;
	ds->desc=&ds_descs[ds->type];
	mutex_init(&ds->op_lock,"ds1307-ops");
	strlcpy(ds->rtc_dev.id,"rtc-ds1307",sizeof(ds->rtc_dev.id));
	ds->rtc_dev.data=ds,ds->rtc_dev.status=DEVICE_STARTED;
	if(ds->desc->alarm&&of_irq_get(&client->of_node,0,&ds->irq,&irqtype)==0)
		want_irq=true;
	if((r=mutex_lock(&ds->op_lock))!=0)goto fail;
	r=ds_init_device_locked(ds,want_irq);
	mutex_unlock(&ds->op_lock);
	if(r)goto fail;
	client->data=ds;
	if(want_irq){
		if(irqtype!=IRQ_TYPE_NONE&&(r=irq_set_type(ds->irq,irqtype))!=0&&r!=ENOTSUP)goto fail;
		if((r=ds_start_irq(ds))!=0)goto fail;
	}
	ds->rtc_ops=(rtc_ops){
		.read_time=ds_rtc_read_time,
		.set_time=ds_rtc_set_time,
	};
	ds_init_alarm_ops(ds);
	r=rtc_register_ops(&ds->rtc_dev,&ds->rtc_ops);
	if(!r)ds->rtc_registered=true;
	else if(r!=EEXIST)goto fail;
	if((r=ds_register_eeprom(ds))!=0)goto fail;
	if((r=ds_register_watchdog(ds))!=0)goto fail;
	if((r=ds_register_clocks(ds))!=0)goto fail;
	log_info("%s RTC registered for %s",client->name,client->of_match?client->of_match->compatible:client->name);
	return 0;
fail:
	client->data=NULL;
	if(ds_cleanup(ds,true)!=0)
		log_warn("keep failed %s state because provider rollback failed",client->name);
	return r;
}

int ds_remove(i2c_client*client){
	ds1307*ds=client?client->data:NULL;
	int r;
	if(!ds)return 0;
	if((r=ds_cleanup(ds,false))!=0)return r;
	client->data=NULL;
	if(mutex_lock(&ds->op_lock)==0){
		ds->client=NULL;
		mutex_unlock(&ds->op_lock);
	}
	free(ds);
	return 0;
}
