#define TAG "rk8xx-charger-register"
#include "rk8xx-charger.h"
#include<kernel/core/of.h>

#define RK817_GG_RELAX_THRE_H 0x58
#define RK817_GG_SLEEP_CUR_H 0x8f

int rk817_register_charger(rk8xx_data*data){
	power_supply_battery_info*info=NULL;
	power_supply_config config;
	rk817_charger*charger;
	fdt tree;
	uint32_t sense,sleep_enter,sleep_filter,value;
	int child,r;
	if(!data||(data->variant!=RK809&&data->variant!=RK817))return 0;
	if(unlikely(!(tree=of_node_get_fdt(&data->node))))return ENODEV;
	child=of_subnode_offset(tree,data->node.node,"charger");
	if(child<0)return 0;
	if(!fdt_is_enabled(tree,child))return 0;
	if(unlikely(!(charger=zalloc(sizeof(*charger)))))return ENOMEM;
	charger->pmic=data;
	charger->node=(of_node){.fdt=data->node.fdt,.node=child};
	if((r=of_read_u32(&charger->node,"rockchip,resistor-sense-micro-ohms",&sense))||(sense!=10000&&sense!=20000)){
		r=r?:EINVAL;
		goto fail;
	}
	r=of_read_u32(&charger->node,"rockchip,sleep-enter-current-microamp",&sleep_enter);
	if(r)goto fail;
	r=of_read_u32(&charger->node,"rockchip,sleep-filter-current-microamp",&sleep_filter);
	if(r)goto fail;
	charger->res_div=sense==20000?2:1;
	snprintf(charger->battery_name,sizeof(charger->battery_name),"rk817-battery-%d",data->node.node);
	snprintf(charger->input_name,sizeof(charger->input_name),"rk817-charger-%d",data->node.node);
	charger->battery_desc=(power_supply_desc){
		.name=charger->battery_name,
		.type=POWER_SUPPLY_TYPE_BATTERY,
		.properties=rk817_battery_properties,
		.num_properties=ARRAY_SIZE(rk817_battery_properties),
		.get_property=rk817_battery_get,
		.set_property=rk817_battery_set,
		.property_is_writeable=rk817_battery_writeable,
	};
	charger->input_desc=(power_supply_desc){
		.name=charger->input_name,
		.type=POWER_SUPPLY_TYPE_USB,
		.properties=rk817_input_properties,
		.num_properties=ARRAY_SIZE(rk817_input_properties),
		.usb_types=BIT(POWER_SUPPLY_USB_TYPE_DCP)|BIT(POWER_SUPPLY_USB_TYPE_UNKNOWN),
		.get_property=rk817_input_get,
		.set_property=rk817_input_set,
		.property_is_writeable=rk817_input_writeable,
	};
	config=(power_supply_config){.dev=data->dev,.of_node=&charger->node,.driver_data=charger};
	charger->battery=power_supply_register(data->dev,&charger->battery_desc,&config);
	if(!charger->battery){
		r=errno?:EIO;
		goto fail;
	}
	if((r=power_supply_get_battery_info(charger->battery,&info)))goto fail_bat;
	if(
		info->charge_full_design_uah<=0||info->voltage_min_design_uv<=0||
		info->voltage_max_design_uv<=0||info->constant_charge_voltage_max_uv<=0||
		info->constant_charge_current_max_ua<=0||info->charge_term_current_ua<=0
	){
		r=EINVAL;
		goto fail_info;
	}
	charger->design_uah=info->charge_full_design_uah;
	charger->min_uv=info->voltage_min_design_uv;
	charger->max_uv=info->voltage_max_design_uv;
	if((r=rk817_configure_charger(charger,info)))goto fail_info;
	power_supply_put_battery_info(charger->battery,info);
	info=NULL;
	charger->input=power_supply_register(data->dev,&charger->input_desc,&config);
	if(!charger->input){
		r=errno?:EIO;
		goto fail_bat;
	}
	/* Mainline derives these thresholds from the DT currents. */
	value=(uint32_t)((uint64_t)sleep_enter*charger->res_div/172);
	{
		uint8_t threshold[2]={(uint8_t)(value>>8),(uint8_t)value};
		if((r=rk8xx_bulk_write(data,RK817_GG_RELAX_THRE_H,threshold,2)))goto fail_input;
	}
	value=(uint32_t)((uint64_t)sleep_filter*charger->res_div/172);
	{
		uint8_t threshold[2]={(uint8_t)(value>>8),(uint8_t)value};
		if((r=rk8xx_bulk_write(data,RK817_GG_SLEEP_CUR_H,threshold,2)))goto fail_input;
	}
	charger->registered=true;
	data->charger=charger;
	return 0;
fail_input:
	(void)power_supply_unregister(charger->input);
	charger->input=NULL;
fail_info:
	if(info)power_supply_put_battery_info(charger->battery,info);
fail_bat:
	(void)power_supply_unregister(charger->battery);
	charger->battery=NULL;
fail:
	free(charger);
	return r;
}

int rk817_unregister_charger(rk8xx_data*data){
	rk817_charger*charger=data?data->charger:NULL;
	int r;
	if(!charger)return 0;
	if(charger->input&&(r=power_supply_unregister(charger->input)))return r;
	charger->input=NULL;
	if(charger->battery&&(r=power_supply_unregister(charger->battery)))return r;
	charger->battery=NULL;
	charger->registered=false;
	data->charger=NULL;
	charger->pmic=NULL;
	free(charger);
	return 0;
}
