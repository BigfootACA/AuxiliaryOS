/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include"core.h"
#include<limits.h>
#include<kernel/task/task.h>

int ath10k_power_get(struct ath10k_core*ar){
	static const char*const supplies[]={"vdd-0.8-cx-mx","vdd-1.8-xo","vdd-1.3-rfa","vdd-3.3-ch0","vdd-3.3-ch1"};
	static const char*const clocks[]={"cxo_ref_clk_pin","qdss"};
	static const uint32_t legacy_voltage[]={800000,1800000,1304000,3312000,0};
	bool legacy=of_is_compatible(&ar->dev->of,"qcom,icnss");
	char property[48];
	for(unsigned i=0;i<ARRAY_SIZE(supplies);i++){
		strlcpy(property,supplies[i],sizeof(property));
		strlcat(property,"-supply",sizeof(property));
		if(!of_read_bool(&ar->dev->of,property))continue;
		if(!(ar->supplies[i]=regulator_get(ar->dev,supplies[i])))return errno?:EPROBE_DEFER;
		if(legacy)ar->voltage_min[i]=ar->voltage_max[i]=legacy_voltage[i];
		strlcpy(property,"qcom,",sizeof(property));
		strlcat(property,supplies[i],sizeof(property)),strlcat(property,"-config",sizeof(property));
		if(of_read_bool(&ar->dev->of,property)){
			int n=of_count_u32(&ar->dev->of,property);
			if(n<2||n>4)return EINVAL;
			of_read_u32_index(&ar->dev->of,property,0,&ar->voltage_min[i]);
			of_read_u32_index(&ar->dev->of,property,1,&ar->voltage_max[i]);
			if(n>2)of_read_u32_index(&ar->dev->of,property,2,&ar->load[i]);
			if(n>3)of_read_u32_index(&ar->dev->of,property,3,&ar->settle[i]);
		}
		if(ar->voltage_min[i]>ar->voltage_max[i]||ar->voltage_max[i]>INT_MAX||
			ar->load[i]>INT_MAX||ar->settle[i]>1000000)return ERANGE;
	}
	for(unsigned i=0;i<ARRAY_SIZE(clocks);i++){
		ar->clocks[i]=clk_get_optional(ar->dev,clocks[i]);
		if(!ar->clocks[i]&&errno&&errno!=ENOENT&&errno!=ENODEV)return errno;
	}
	return 0;
}

int ath10k_power_on(struct ath10k_core*ar){
	int r;
	if(ar->powered)return 0;
	for(unsigned i=0;i<ARRAY_SIZE(ar->supplies);i++){
		if(!ar->supplies[i]||ar->supply_on[i])continue;
		if(ar->voltage_min[i]&&!ar->voltage_set[i]){
			if((r=regulator_set_voltage(ar->supplies[i],ar->voltage_min[i],ar->voltage_max[i])))return r;
			ar->voltage_set[i]=true;
		}
		if(ar->load[i]&&!ar->load_set[i]){
			r=regulator_set_load(ar->supplies[i],ar->load[i]);
			if(r&&r!=ENOTSUP)return r;
			ar->load_set[i]=!r;
		}
		if((r=regulator_enable(ar->supplies[i])))return r;
		ar->supply_on[i]=true;
		if(ar->settle[i])task_msleep((ar->settle[i]+999)/1000);
	}
	for(unsigned i=0;i<ARRAY_SIZE(ar->clocks);i++){
		if(!ar->clocks[i]||ar->clock_on[i])continue;
		if((r=clk_prepare_enable(ar->clocks[i])))return r;
		ar->clock_on[i]=true;
	}
	ar->powered=true;
	return 0;
}

int ath10k_power_off(struct ath10k_core*ar){
	int r;
	for(unsigned i=ARRAY_SIZE(ar->clocks);i--;){
		if(!ar->clock_on[i])continue;
		clk_disable_unprepare(ar->clocks[i]);
		ar->clock_on[i]=false;
	}
	for(unsigned i=ARRAY_SIZE(ar->supplies);i--;){
		if(ar->supply_on[i]){
			if((r=regulator_disable(ar->supplies[i])))return r;
			ar->supply_on[i]=false;
		}
		if(ar->load_set[i]){
			if((r=regulator_set_load(ar->supplies[i],0)))return r;
			ar->load_set[i]=false;
		}
		if(ar->voltage_set[i]){
			if((r=regulator_set_voltage(ar->supplies[i],0,ar->voltage_max[i])))return r;
			ar->voltage_set[i]=false;
		}
	}
	ar->powered=false;
	return 0;
}

int ath10k_power_put(struct ath10k_core*ar){
	int r;
	if((r=ath10k_power_off(ar)))return r;
	for(unsigned i=0;i<ARRAY_SIZE(ar->supplies);i++)if(ar->supplies[i]){
		if((r=regulator_put_checked(ar->supplies[i])))return r;
		ar->supplies[i]=NULL;
	}
	for(unsigned i=0;i<ARRAY_SIZE(ar->clocks);i++)if(ar->clocks[i]){
		clk_put(ar->clocks[i]),ar->clocks[i]=NULL;
	}
	return 0;
}
