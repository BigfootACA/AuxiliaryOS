/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rtc-ds1307"
#include"ds1307-internal.h"

static int ds_clock_update(ds1307*ds,uint8_t reg,uint8_t mask,uint8_t value){
	int r;
	if(unlikely(!ds||!ds->client))return ENODEV;
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	r=ds_update_bits_locked(ds,reg,mask,value);
	mutex_unlock(&ds->op_lock);
	return r;
}

static uint64_t ds_sqw_rate(clk_hw*hw,uint64_t parent_rate){
	static const uint32_t rates[]={1,1024,4096,8192};
	ds1307*ds=hw?hw->private:NULL;
	uint8_t control;
	(void)parent_rate;
	if(!ds||mutex_lock(&ds->op_lock)!=0)return 0;
	if(ds_read_byte(ds,DS1337_REG_CONTROL,&control)!=0)control=0xff;
	mutex_unlock(&ds->op_lock);
	if(control==0xff)return 0;
	return rates[((control&DS1337_BIT_RS1)?1U:0U)+((control&DS1337_BIT_RS2)?2U:0U)];
}

static int64_t ds_sqw_round(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	static const uint32_t rates[]={1,1024,4096,8192};
	(void)hw,(void)parent_rate;
	for(int i=(int)ARRAY_SIZE(rates)-1;i>=0;i--)
		if(rates[i]<=rate)return rates[i];
	return 1;
}

static int ds_sqw_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	static const uint32_t rates[]={1,1024,4096,8192};
	ds1307*ds=hw?hw->private:NULL;
	uint8_t value=0;
	(void)parent_rate;
	if(!ds)return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(rates);i++)if(rate==rates[i]){
		if(i&1U)value|=DS1337_BIT_RS1;
		if(i&2U)value|=DS1337_BIT_RS2;
		return ds_clock_update(ds,DS1337_REG_CONTROL,DS1337_BIT_RS1|DS1337_BIT_RS2,value);
	}
	return EINVAL;
}

static int ds_sqw_prepare(clk_hw*hw){
	ds1307*ds=hw?hw->private:NULL;
	if(ds)return ds_clock_update(ds,DS1337_REG_CONTROL,DS1337_BIT_INTCN,0);
	return EINVAL;
}

static void ds_sqw_unprepare(clk_hw*hw){
	ds1307*ds=hw?hw->private:NULL;
	if(ds)(void)ds_clock_update(ds,DS1337_REG_CONTROL,DS1337_BIT_INTCN,DS1337_BIT_INTCN);
}

static int ds_sqw_enabled(clk_hw*hw){
	ds1307*ds=hw?hw->private:NULL;
	uint8_t value;
	int r;
	if(!ds)return EINVAL;
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	r=ds_read_byte(ds,DS1337_REG_CONTROL,&value);
	mutex_unlock(&ds->op_lock);
	return r?r:!(value&DS1337_BIT_INTCN);
}

static uint64_t ds_32k_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw,(void)parent_rate;
	return 32768;
}

static int ds_32k_prepare(clk_hw*hw){
	ds1307*ds=hw?hw->private:NULL;
	if(ds)return ds_clock_update(ds,DS1337_REG_STATUS,DS3231_BIT_EN32KHZ,DS3231_BIT_EN32KHZ);
	return EINVAL;
}

static void ds_32k_unprepare(clk_hw*hw){
	ds1307*ds=hw?hw->private:NULL;
	if(ds)(void)ds_clock_update(ds,DS1337_REG_STATUS,DS3231_BIT_EN32KHZ,0);
}

static int ds_32k_enabled(clk_hw*hw){
	ds1307*ds=hw?hw->private:NULL;
	uint8_t value;
	int r;
	if(!ds)return EINVAL;
	if((r=mutex_lock(&ds->op_lock))!=0)return r;
	r=ds_read_byte(ds,DS1337_REG_STATUS,&value);
	mutex_unlock(&ds->op_lock);
	return r?r:!!(value&DS3231_BIT_EN32KHZ);
}

static const clk_ops ds_sqw_ops={
	.prepare=ds_sqw_prepare,
	.unprepare=ds_sqw_unprepare,
	.is_enabled=ds_sqw_enabled,
	.recalc_rate=ds_sqw_rate,
	.round_rate=ds_sqw_round,
	.set_rate=ds_sqw_set_rate,
};

static const clk_ops ds_32k_ops={
	.prepare=ds_32k_prepare,
	.unprepare=ds_32k_unprepare,
	.is_enabled=ds_32k_enabled,
	.recalc_rate=ds_32k_rate,
};

int ds_register_clocks(ds1307*ds){
	static const char*defaults[]={"ds3231_clk_sqw","ds3231_clk_32khz"};
	uint32_t cells;
	int r;
	if(ds->type!=DS_3231||of_read_u32(&ds->client->of_node,"#clock-cells",&cells)<0)return 0;
	if(cells!=1)return EINVAL;
	for(unsigned i=0;i<2;i++){
		char*name;
		strlcpy(ds->clock_name[i],defaults[i],sizeof(ds->clock_name[i]));
		name=of_read_string_index(&ds->client->of_node,"clock-output-names",(int)i,NULL);
		if(name){
			strlcpy(ds->clock_name[i],name,sizeof(ds->clock_name[i]));
			free(name);
		}
		if(i==0&&ds->irq_claimed)continue;
		ds->clk_hw[i]=(clk_hw){
			.name=ds->clock_name[i],
			.ops=i?&ds_32k_ops:&ds_sqw_ops,
			.private=ds,
		};
		if((r=clk_hw_register(&ds->clk_hw[i]))!=0)goto fail;
		ds->clock_registered[i]=true,ds->clocks[i]=&ds->clk_hw[i];
	}
	ds->provider=(clk_provider){
		.dev=&ds->rtc_dev,
		.of_fdt=of_node_get_fdt(&ds->client->of_node),
		.of_node=ds->client->of_node.node,
		.of_node_valid=true,
		.clocks=ds->clocks,
		.num_clocks=2,
		.clock_cells=1,
	};
	if((r=clk_provider_register(&ds->provider))!=0)goto fail;
	ds->provider_registered=true;
	return 0;
fail:
	for(unsigned i=0;i<2;i++)if(ds->clock_registered[i]){
		(void)clk_hw_unregister(&ds->clk_hw[i]);
		ds->clock_registered[i]=false;
	}
	return r;
}
