/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner speed-bin selection for SoC-specific OPP tables. */

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<platform.h>
#include"cpufreq-dt.h"
#include<kernel/storage/eeprom.h>
#include<smccc.h>

static unsigned cpufreq_dt_sun50i_speed(cpufreq_dt_opp_variant variant,uint32_t speedbin){
	unsigned value;
	switch(variant){
		case CPUFREQ_DT_OPP_SUN50I_H6:
			value=(speedbin>>5)&7U;
			return value>=1&&value<=3?value-1:0;
		case CPUFREQ_DT_OPP_SUN50I_A100:
			value=(speedbin>>12)&15U;
			return value==4?2:value==2?1:0;
		case CPUFREQ_DT_OPP_SUN50I_H616:
			switch(speedbin&0xffffU){
				case 0x2000:
				case 0x5d00:
					return 0;
				case 0x2400:
				case 0x7400:
				case 0x2c00:
				case 0x7c00:
					return arm_smccc_get_soc_id_revision()!=SMCCC_RET_NOT_SUPPORTED&&arm_smccc_get_soc_id_revision()<=1?1:2;
				case 0x5000:
				case 0x5400:
				case 0x6000:
					return 3;
				case 0x5c00:
					return 4;
				case 0x6c00:
					return 5;
				default:
					return 0;
			}
		default:
			return 0;
	}
}

int cpufreq_dt_opp_config(cpufreq_dt_domain*domain,cpufreq_opp_parse_config*config,uint32_t*supported_hw,char*property_name,size_t property_name_size){
	cpufreq_dt_opp_variant variant=cpufreq_dt_table_variant(&domain->table);
	nvmem_cell*cell;
	uint8_t*data;
	uint32_t speedbin=0;
	unsigned speed;
	size_t length;
	if(variant==CPUFREQ_DT_OPP_GENERIC)return 0;
	errno=0;
	cell=of_nvmem_cell_get_index(&domain->table,0);
	if(!cell)return errno?:EPROBE_DEFER;
	data=nvmem_cell_read(cell,&length);
	nvmem_cell_put(cell);
	if(!data)return errno?:EIO;
	if(!length||length>sizeof(speedbin)){
		free(data);
		return EINVAL;
	}
	for(size_t i=0;i<length;i++)speedbin|=(uint32_t)data[i]<<(i*8U);
	free(data);
	speed=cpufreq_dt_sun50i_speed(variant,speedbin);
	if(speed>=32)return ERANGE;
	*supported_hw=BIT(speed);
	if(snprintf(property_name,property_name_size,"speed%u",speed)>=(int)property_name_size)return EOVERFLOW;
	*config=(cpufreq_opp_parse_config){
		.supported_hw=supported_hw,
		.supported_hw_count=1,
		.prop_name=property_name,
	};
	return 0;
}
