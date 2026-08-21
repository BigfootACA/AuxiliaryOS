/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* X-Powers AXP209/AXP221 register, regulator, and ADC support. */

#define TAG "axp20x"
#include "axp20x.h"

#define AXP20X_LDO2_V_OUT_MASK 0xf0U
#define AXP20X_DCDC2_V_OUT_MASK 0x3fU
#define AXP20X_DCDC3_V_OUT_MASK 0xffU
#define AXP20X_LDO3_V_OUT_MASK 0x7fU
#define AXP20X_LDO4_V_OUT_MASK 0x0fU
#define AXP20X_LDO5_V_OUT_MASK 0xf0U
#define AXP20X_LINEAR(_name,_supply,_reg,_mask,_ereg,_emask,_emin,_step,_count) \
	{.name=(_name),.supply=(_supply),.voltage_reg=(_reg),.voltage_mask=(_mask), \
	.enable_reg=(_ereg),.enable_mask=(_emask),.enable_value=(_emask), \
	.disable_value=0,.n_voltages=(_count),.min_uV=(_emin),.step_uV=(_step)}

static const axp20x_voltage_range axp20x_ldo4_ranges[]={
	{.first=0,.last=0,.min_uV=1250000,.step_uV=0},
	{.first=1,.last=7,.min_uV=1300000,.step_uV=100000},
	{.first=9,.last=9,.min_uV=2500000,.step_uV=0},
	{.first=10,.last=11,.min_uV=2700000,.step_uV=100000},
	{.first=12,.last=15,.min_uV=3000000,.step_uV=100000},
};

static const axp20x_rail_info axp20x_rails[]={
	AXP20X_LINEAR("dcdc2","vin2",AXP20X_DCDC2_V_OUT,AXP20X_DCDC2_V_OUT_MASK,
		AXP20X_PWR_OUT_CTRL,AXP20X_PWR_OUT_DCDC2,700000,25000,64),
	AXP20X_LINEAR("dcdc3","vin3",AXP20X_DCDC3_V_OUT,AXP20X_DCDC3_V_OUT_MASK,
		AXP20X_PWR_OUT_CTRL,AXP20X_PWR_OUT_DCDC3,700000,25000,113),
	{.name="ldo1",.supply="acin",.fixed_uV=1300000,.n_voltages=1},
	AXP20X_LINEAR("ldo2","ldo24in",AXP20X_LDO24_V_OUT,AXP20X_LDO2_V_OUT_MASK,
		AXP20X_PWR_OUT_CTRL,AXP20X_PWR_OUT_LDO2,1800000,100000,16),
	AXP20X_LINEAR("ldo3","ldo3in",AXP20X_LDO3_V_OUT,AXP20X_LDO3_V_OUT_MASK,
		AXP20X_PWR_OUT_CTRL,AXP20X_PWR_OUT_LDO3,700000,25000,113),
	{.name="ldo4",.supply="ldo24in",.voltage_reg=AXP20X_LDO24_V_OUT,
		.voltage_mask=AXP20X_LDO4_V_OUT_MASK,.enable_reg=AXP20X_PWR_OUT_CTRL,
		.enable_mask=AXP20X_PWR_OUT_LDO4,.enable_value=AXP20X_PWR_OUT_LDO4,
		.n_voltages=16,.ranges=axp20x_ldo4_ranges,
		.range_count=ARRAY_SIZE(axp20x_ldo4_ranges)},
	{.name="ldo5",.supply="ldo5in",.voltage_reg=0x91U,
		.voltage_mask=AXP20X_LDO5_V_OUT_MASK,.enable_reg=0x90U,
		.enable_mask=0x0fU,.enable_value=0x03U,.disable_value=0x07U,
		.n_voltages=16,.min_uV=1800000,.step_uV=100000},
};

static const axp20x_rail_info axp22x_rails[]={
	AXP20X_LINEAR("dcdc1","vin1",AXP22X_DCDC1_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL1,AXP22X_PWR_OUT_DCDC1,1600000,100000,19),
	AXP20X_LINEAR("dcdc2","vin2",AXP22X_DCDC2_V_OUT,0x3fU,
		AXP22X_PWR_OUT_CTRL1,AXP22X_PWR_OUT_DCDC2,600000,20000,48),
	AXP20X_LINEAR("dcdc3","vin3",AXP22X_DCDC3_V_OUT,0x3fU,
		AXP22X_PWR_OUT_CTRL1,AXP22X_PWR_OUT_DCDC3,600000,20000,64),
	AXP20X_LINEAR("dcdc4","vin4",AXP22X_DCDC4_V_OUT,0x3fU,
		AXP22X_PWR_OUT_CTRL1,AXP22X_PWR_OUT_DCDC4,600000,20000,48),
	AXP20X_LINEAR("dcdc5","vin5",AXP22X_DCDC5_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL1,AXP22X_PWR_OUT_DCDC5,1000000,50000,32),
	{.name="dc1sw",.enable_reg=AXP22X_PWR_OUT_CTRL2,
		.enable_mask=BIT(7),.enable_value=BIT(7),.n_voltages=1},
	AXP20X_LINEAR("dc5ldo",NULL,AXP22X_DC5LDO_V_OUT,0x07U,
		AXP22X_PWR_OUT_CTRL1,AXP22X_PWR_OUT_DC5LDO,700000,100000,8),
	AXP20X_LINEAR("aldo1","aldoin",AXP22X_ALDO1_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL1,AXP22X_PWR_OUT_ALDO1,700000,100000,27),
	AXP20X_LINEAR("aldo2","aldoin",AXP22X_ALDO2_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL1,AXP22X_PWR_OUT_ALDO2,700000,100000,27),
	AXP20X_LINEAR("aldo3","aldoin",AXP22X_ALDO3_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL3,AXP22X_PWR_OUT_ALDO3,700000,100000,27),
	AXP20X_LINEAR("dldo1","dldoin",AXP22X_DLDO1_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL2,AXP22X_PWR_OUT_DLDO1,700000,100000,27),
	AXP20X_LINEAR("dldo2","dldoin",AXP22X_DLDO2_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL2,AXP22X_PWR_OUT_DLDO2,700000,100000,27),
	AXP20X_LINEAR("dldo3","dldoin",AXP22X_DLDO3_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL2,AXP22X_PWR_OUT_DLDO3,700000,100000,27),
	AXP20X_LINEAR("dldo4","dldoin",AXP22X_DLDO4_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL2,AXP22X_PWR_OUT_DLDO4,700000,100000,27),
	AXP20X_LINEAR("eldo1","eldoin",AXP22X_ELDO1_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL2,AXP22X_PWR_OUT_ELDO1,700000,100000,27),
	AXP20X_LINEAR("eldo2","eldoin",AXP22X_ELDO2_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL2,AXP22X_PWR_OUT_ELDO2,700000,100000,27),
	AXP20X_LINEAR("eldo3","eldoin",AXP22X_ELDO3_V_OUT,0x1fU,
		AXP22X_PWR_OUT_CTRL2,AXP22X_PWR_OUT_ELDO3,700000,100000,27),
	{.name="rtc_ldo",.supply="ips",.fixed_uV=3000000,.n_voltages=1},
};

static unsigned axp20x_mask_shift(uint8_t mask){
	unsigned shift=0;
	while(mask&&!(mask&1U))mask>>=1,shift++;
	return shift;
}

static int axp20x_read_unlocked(axp20x_data*data,uint8_t reg,uint8_t*value){
	return i2c_smbus_read_byte_data(data->client,reg,value);
}

static int axp20x_write_unlocked(axp20x_data*data,uint8_t reg,uint8_t value){
	return i2c_smbus_write_byte_data(data->client,reg,value);
}

int axp20x_read(axp20x_data*data,uint8_t reg,uint8_t*value){
	int r;
	if(unlikely(!data||!value))return EINVAL;
	if((r=mutex_lock(&data->lock))!=0)return r;
	r=axp20x_read_unlocked(data,reg,value);
	mutex_unlock(&data->lock);
	return r;
}

int axp20x_write(axp20x_data*data,uint8_t reg,uint8_t value){
	int r;
	if(unlikely(!data))return EINVAL;
	if((r=mutex_lock(&data->lock))!=0)return r;
	r=axp20x_write_unlocked(data,reg,value);
	mutex_unlock(&data->lock);
	return r;
}

int axp20x_update_bits(axp20x_data*data,uint8_t reg,uint8_t mask,uint8_t value){
	uint8_t old,new_value;
	int r;
	if(unlikely(!data||!mask))return EINVAL;
	if((r=mutex_lock(&data->lock))!=0)return r;
	r=axp20x_read_unlocked(data,reg,&old);
	if(!r){
		new_value=(old&~mask)|(value&mask);
		if(new_value!=old)r=axp20x_write_unlocked(data,reg,new_value);
	}
	mutex_unlock(&data->lock);
	return r;
}

static axp20x_rail*axp20x_rdev_to_rail(regulator_dev*rdev){
	return regulator_get_drvdata(rdev);
}

static int axp20x_enable(regulator_dev*rdev){
	axp20x_rail*rail=axp20x_rdev_to_rail(rdev);
	if(unlikely(!rail||!rail->info))return EINVAL;
	if(!rail->info->enable_mask)return 0;
	return axp20x_update_bits(rail->pmic,rail->info->enable_reg,
		rail->info->enable_mask,rail->info->enable_value);
}

static int axp20x_disable(regulator_dev*rdev){
	axp20x_rail*rail=axp20x_rdev_to_rail(rdev);
	if(unlikely(!rail||!rail->info))return EINVAL;
	if(!rail->info->enable_mask)return EPERM;
	return axp20x_update_bits(rail->pmic,rail->info->enable_reg,
		rail->info->enable_mask,rail->info->disable_value);
}

static int axp20x_is_enabled(regulator_dev*rdev){
	axp20x_rail*rail=axp20x_rdev_to_rail(rdev);
	uint8_t value;
	int r;
	if(unlikely(!rail||!rail->info))return EINVAL;
	if(!rail->info->enable_mask)return 1;
	if((r=axp20x_read(rail->pmic,rail->info->enable_reg,&value))!=0)return r;
	return (value&rail->info->enable_mask)==rail->info->enable_value;
}

static int axp20x_list_voltage(regulator_dev*rdev,unsigned selector){
	axp20x_rail*rail=axp20x_rdev_to_rail(rdev);
	const axp20x_rail_info*info;
	if(unlikely(!rail||!(info=rail->info)||selector>=info->n_voltages))return EINVAL;
	if(info->fixed_uV){
		if(selector)return EINVAL;
		return info->fixed_uV>INT_MAX?ERANGE:(int)info->fixed_uV;
	}
	if(info->ranges)for(unsigned i=0;i<info->range_count;i++){
		const axp20x_voltage_range*range=&info->ranges[i];
		if(selector<range->first||selector>range->last)continue;
		uint64_t uv=(uint64_t)range->min_uV+
			(uint64_t)(selector-range->first)*range->step_uV;
		return uv>INT_MAX?ERANGE:(int)uv;
	}
	{
		uint64_t uv=(uint64_t)info->min_uV+(uint64_t)selector*info->step_uV;
		return uv>INT_MAX?ERANGE:(int)uv;
	}
}

static int axp20x_get_voltage_sel(regulator_dev*rdev){
	axp20x_rail*rail=axp20x_rdev_to_rail(rdev);
	uint8_t value;
	int r;
	if(unlikely(!rail||!rail->info))return EINVAL;
	if(!rail->info->voltage_mask)return 0;
	if((r=axp20x_read(rail->pmic,rail->info->voltage_reg,&value))!=0)return r;
	value=(uint8_t)((value&rail->info->voltage_mask)>>
		axp20x_mask_shift(rail->info->voltage_mask));
	return value<rail->info->n_voltages?value:ERANGE;
}

static int axp20x_set_voltage_sel(regulator_dev*rdev,unsigned selector){
	axp20x_rail*rail=axp20x_rdev_to_rail(rdev);
	unsigned shift;
	if(unlikely(!rail||!rail->info||selector>=rail->info->n_voltages))return EINVAL;
	if(!rail->info->voltage_mask)return selector?EINVAL:0;
	shift=axp20x_mask_shift(rail->info->voltage_mask);
	return axp20x_update_bits(rail->pmic,rail->info->voltage_reg,
		rail->info->voltage_mask,(uint8_t)(selector<<shift));
}

const regulator_ops axp20x_regulator_ops={
	.enable=axp20x_enable,
	.disable=axp20x_disable,
	.is_enabled=axp20x_is_enabled,
	.list_voltage=axp20x_list_voltage,
	.get_voltage_sel=axp20x_get_voltage_sel,
	.set_voltage_sel=axp20x_set_voltage_sel,
};

static bool axp20x_node_name_equal(const char*node,size_t length,const char*name){
	size_t i,name_length=strlen(name);
	for(i=0;i<length&&node[i]!='@';i++);
	if(i!=name_length)return false;
	for(size_t j=0;j<i;j++){
		char a=node[j],b=name[j];
		if(a>='A'&&a<='Z')a=(char)(a-'A'+'a');
		if(b>='A'&&b<='Z')b=(char)(b-'A'+'a');
		if(a!=b)return false;
	}
	return true;
}

static int axp20x_find_regulator_node(axp20x_data*data,const char*name,of_node*out){
	fdt tree=of_node_get_fdt(&data->node);
	int regulators,child,length;
	const char*node_name;
	if(unlikely(!tree||!name||!out))return EINVAL;
	regulators=fdt_subnode_offset(tree,data->node.node,"regulators");
	if(regulators<0)return ENOENT;
	for(child=fdt_first_subnode(tree,regulators);child>=0;child=fdt_next_subnode(tree,child)){
		if(!fdt_is_enabled(tree,child))continue;
		node_name=fdt_get_name(tree,child,&length);
		if(node_name&&length>0&&axp20x_node_name_equal(node_name,(size_t)length,name)){
			*out=(of_node){.fdt=data->node.fdt,.node=child};
			return 0;
		}
	}
	return ENOENT;
}

static int axp20x_register_rail_set(axp20x_data*data,const axp20x_rail_info*infos,unsigned count){
	regulator_config config;
	of_node node;
	int r;
	for(unsigned i=0;i<count;i++){
		const axp20x_rail_info*info=&infos[i];
		axp20x_rail*rail;
		if(axp20x_find_regulator_node(data,info->name,&node)!=0)continue;
		if(data->rail_count>=ARRAY_SIZE(data->rails))return EOVERFLOW;
		rail=&data->rails[data->rail_count];
		rail->pmic=data,rail->info=info;
		rail->desc=(regulator_desc){
			.name=info->name,
			.supply_name=info->supply,
			.ops=&axp20x_regulator_ops,
			.n_voltages=info->n_voltages,
			.min_uV=info->min_uV,
			.uV_step=info->step_uV,
			.fixed_uV=info->fixed_uV,
		};
		memzero(&config,sizeof(config));
		config.dev=&data->dev;
		config.of_node=&node;
		config.supply_of_node=&data->node;
		config.driver_data=rail;
		rail->rdev=regulator_register(&rail->desc,&config);
		if(!rail->rdev){
			r=errno?:EIO;
			goto fail;
		}
		data->rail_count++;
	}
	return 0;
fail:
	{
		int cleanup=axp20x_unregister_rails(data);
		return cleanup?:r;
	}
}

int axp20x_register_rails(axp20x_data*data){
	if(unlikely(!data))return EINVAL;
	if(data->variant==AXP20X_VARIANT_209)
		return axp20x_register_rail_set(data,axp20x_rails,ARRAY_SIZE(axp20x_rails));
	return axp20x_register_rail_set(data,axp22x_rails,ARRAY_SIZE(axp22x_rails));
}

int axp20x_unregister_rails(axp20x_data*data){
	regulator_dev*rdevs[AXP20X_MAX_RAILS];
	int r;
	if(unlikely(!data))return EINVAL;
	for(unsigned i=0;i<data->rail_count;i++)rdevs[i]=data->rails[i].rdev;
	if(data->rail_count&&(r=regulator_bulk_unregister(rdevs,data->rail_count))!=0)return r;
	for(unsigned i=0;i<data->rail_count;i++)data->rails[i].rdev=NULL;
	data->rail_count=0;
	return 0;
}

static int axp20x_adc_read_raw(adc_device*adc,unsigned channel,uint32_t*value){
	axp20x_data*data=adc?adc->private:NULL;
	uint8_t high,low;
	int r;
	if(unlikely(!data||!value||channel>=adc->channels))return EINVAL;
	if((r=axp20x_read(data,data->adc_channels[channel].reg,&high))!=0)return r;
	if((r=axp20x_read(data,(uint8_t)(data->adc_channels[channel].reg+1U),&low))!=0)return r;
	*value=((uint32_t)high<<4)|(low>>4);
	return 0;
}

static int axp20x_adc_get_type(adc_device*adc,unsigned channel,adc_channel_type*type){
	if(unlikely(!adc||!type||channel>=adc->channels))return EINVAL;
	*type=((axp20x_data*)adc->private)->adc_channels[channel].type;
	return 0;
}

static const adc_ops axp20x_adc_ops={
	.read_raw=axp20x_adc_read_raw,
	.get_type=axp20x_adc_get_type,
};

static void axp20x_set_adc_channel(axp20x_data*data,unsigned index,uint8_t reg,adc_channel_type type){
	data->adc_channels[index]=(axp20x_adc_channel){.reg=reg,.type=type};
}

int axp20x_register_adc(axp20x_data*data){
	unsigned count=0;
	int r;
	if(unlikely(!data))return EINVAL;
	if(data->variant==AXP20X_VARIANT_209){
		axp20x_set_adc_channel(data,count++,AXP20X_ACIN_V_ADC_H,ADC_CHANNEL_VOLTAGE);
		axp20x_set_adc_channel(data,count++,AXP20X_VBUS_V_ADC_H,ADC_CHANNEL_VOLTAGE);
		axp20x_set_adc_channel(data,count++,AXP20X_TEMP_ADC_H,ADC_CHANNEL_TEMPERATURE);
		axp20x_set_adc_channel(data,count++,AXP20X_TS_ADC_H,ADC_CHANNEL_VOLTAGE);
		axp20x_set_adc_channel(data,count++,AXP20X_GPIO0_V_ADC_H,ADC_CHANNEL_VOLTAGE);
		axp20x_set_adc_channel(data,count++,AXP20X_GPIO1_V_ADC_H,ADC_CHANNEL_VOLTAGE);
		axp20x_set_adc_channel(data,count++,AXP20X_IPSOUT_V_HIGH_H,ADC_CHANNEL_VOLTAGE);
		axp20x_set_adc_channel(data,count++,AXP20X_BATT_V_H,ADC_CHANNEL_VOLTAGE);
		axp20x_set_adc_channel(data,count++,AXP20X_BATT_CHRG_I_H,ADC_CHANNEL_CURRENT);
		axp20x_set_adc_channel(data,count++,AXP20X_BATT_DISCHRG_I_H,ADC_CHANNEL_CURRENT);
		if((r=axp20x_write(data,AXP20X_ADC_ENABLE_1,0xffU))!=0)return r;
		if((r=axp20x_write(data,AXP20X_ADC_ENABLE_2,0x8cU))!=0)return r;
	}else{
		axp20x_set_adc_channel(data,count++,AXP20X_TEMP_ADC_H,ADC_CHANNEL_TEMPERATURE);
		axp20x_set_adc_channel(data,count++,AXP20X_TS_ADC_H,ADC_CHANNEL_VOLTAGE);
		axp20x_set_adc_channel(data,count++,AXP20X_BATT_V_H,ADC_CHANNEL_VOLTAGE);
		axp20x_set_adc_channel(data,count++,AXP20X_BATT_CHRG_I_H,ADC_CHANNEL_CURRENT);
		axp20x_set_adc_channel(data,count++,AXP20X_BATT_DISCHRG_I_H,ADC_CHANNEL_CURRENT);
		if((r=axp20x_write(data,AXP20X_ADC_ENABLE_1,0xe1U))!=0)return r;
	}
	data->adc=(adc_device){
		.name=data->dev.id,
		.dev=&data->dev,
		.ops=&axp20x_adc_ops,
		.private=data,
		.channels=count,
		.resolution=12,
	};
	if((r=adc_device_register(&data->adc))!=0){
		(void)axp20x_write(data,AXP20X_ADC_ENABLE_1,0);
		if(data->variant==AXP20X_VARIANT_209)
			(void)axp20x_write(data,AXP20X_ADC_ENABLE_2,0);
		return r;
	}
	data->adc_registered=true;
	return 0;
}

int axp20x_unregister_adc(axp20x_data*data){
	int r;
	if(!data||!data->adc_registered)return 0;
	if((r=adc_device_unregister(&data->adc))!=0)return r;
	(void)axp20x_write(data,AXP20X_ADC_ENABLE_1,0);
	if(data->variant==AXP20X_VARIANT_209)
		(void)axp20x_write(data,AXP20X_ADC_ENABLE_2,0);
	data->adc_registered=false;
	return 0;
}
