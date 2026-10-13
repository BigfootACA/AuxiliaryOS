/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Qualcomm QPNP PMIC temperature alarm trip handling. */

#include"qcom-spmi-temp-alarm.h"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>

#define QPNP_TM_REG_SHUTDOWN_CTRL1       0x40U
#define QPNP_TM_REG_ALARM_CTRL            0x46U
#define QPNP_TM_REG_TEMP_DAC_STG1         0x47U
#define QPNP_TM_REG_LITE_TEMP_CFG1        0x50U
#define QPNP_TM_REG_LITE_TEMP_CFG2        0x51U
#define QPNP_TM_SHUTDOWN_OVERRIDE_STAGE2  BIT(6)
#define QPNP_TM_SHUTDOWN_THRESHOLD_MASK   0x03U
#define QPNP_TM_SHUTDOWN_RATE_25HZ        BIT(3)
#define QPNP_TM_ALARM_FORCE_ENABLE        BIT(7)
#define QPNP_TM_LITE_THRESHOLD_MASK       0x0cU
#define QPNP_TM_LITE_THRESHOLD_SHIFT      2U
#define QPNP_TM_THRESHOLD_COUNT           4U
#define QPNP_TM_THRESHOLD_STEP            5000
#define QPNP_TM_DAC_MIN                   80000
#define QPNP_TM_DAC_SCALE_NUM             8
#define QPNP_TM_DAC_SCALE_DEN             5000

typedef struct qpnp_tm_trip_config{
	int temperature[QPNP_TM_STAGE_COUNT];
	unsigned count;
	int critical;
	bool has_critical;
	bool overflow;
}qpnp_tm_trip_config;

static const int qpnp_tm_gen1_map[QPNP_TM_THRESHOLD_COUNT][QPNP_TM_STAGE_COUNT]={
	{105000,125000,145000},
	{110000,130000,150000},
	{115000,135000,155000},
	{120000,140000,160000},
};

static const int qpnp_tm_gen2_v1_map[QPNP_TM_THRESHOLD_COUNT][QPNP_TM_STAGE_COUNT]={
	{90000,110000,140000},
	{95000,115000,145000},
	{100000,120000,150000},
	{105000,125000,155000},
};

static const int qpnp_tm_dac_max[QPNP_TM_STAGE_COUNT]={119375,159375,159375};
static const int qpnp_tm_lite_warning_map[QPNP_TM_THRESHOLD_COUNT]={115000,125000,135000,145000};
static const int qpnp_tm_lite_shutdown_map[QPNP_TM_THRESHOLD_COUNT]={135000,145000,160000,175000};

int qpnp_tm_sync_thresholds(qpnp_tm_chip*chip){
	const int(*map)[QPNP_TM_STAGE_COUNT];
	uint8_t value;
	uint8_t threshold;
	int r;
	if(chip->kind==QPNP_TM_GEN2_V2){
		for(unsigned i=0;i<QPNP_TM_STAGE_COUNT;i++){
			if((r=qpnp_tm_read(chip,QPNP_TM_REG_TEMP_DAC_STG1+i,&value))!=0)return r;
			chip->thresholds[i]=QPNP_TM_DAC_MIN+(int)value*QPNP_TM_DAC_SCALE_DEN/QPNP_TM_DAC_SCALE_NUM;
		}
		return 0;
	}
	if(chip->kind==QPNP_TM_LITE){
		if((r=qpnp_tm_read(chip,QPNP_TM_REG_LITE_TEMP_CFG1,&value))!=0)return r;
		threshold=(value&QPNP_TM_LITE_THRESHOLD_MASK)>>QPNP_TM_LITE_THRESHOLD_SHIFT;
		chip->thresholds[0]=qpnp_tm_lite_warning_map[threshold];
		if((r=qpnp_tm_read(chip,QPNP_TM_REG_LITE_TEMP_CFG2,&value))!=0)return r;
		threshold=(value&QPNP_TM_LITE_THRESHOLD_MASK)>>QPNP_TM_LITE_THRESHOLD_SHIFT;
		chip->thresholds[2]=qpnp_tm_lite_shutdown_map[threshold];
		return 0;
	}
	if((r=qpnp_tm_read(chip,QPNP_TM_REG_SHUTDOWN_CTRL1,&value))!=0)return r;
	threshold=value&QPNP_TM_SHUTDOWN_THRESHOLD_MASK;
	map=chip->kind==QPNP_TM_GEN2_V1?qpnp_tm_gen2_v1_map:qpnp_tm_gen1_map;
	memcpy(chip->thresholds,map[threshold],sizeof(chip->thresholds));
	return 0;
}

static int qpnp_tm_parse_trips(qpnp_tm_chip*chip,qpnp_tm_trip_config*config){
	of_phandle_args args;
	of_node zone_node;
	fdt tree=device_get_fdt(chip->dev);
	const char*type;
	uint32_t value;
	int thermal_zones;
	int sensor_count;
	int zone;
	int trips;
	int trip;
	int len;
	int r;
	bool match;
	if(unlikely(!tree||!config))return EINVAL;
	memzero(config,sizeof(*config));
	config->critical=INT_MIN;
	thermal_zones=fdt_path_offset(tree,"/thermal-zones");
	if(thermal_zones<0)return ENOENT;
	fdt_for_each_subnode(zone,tree,thermal_zones){
		if(!fdt_is_enabled(tree,zone))continue;
		zone_node=(of_node){.fdt=chip->dev->of.fdt,.node=zone};
		sensor_count=of_count_phandle_with_args(&zone_node,"thermal-sensors","#thermal-sensor-cells");
		if(sensor_count<=0)continue;
		match=false;
		for(int i=0;i<sensor_count;i++){
			r=of_parse_phandle_with_args(&zone_node,"thermal-sensors","#thermal-sensor-cells",i,&args);
			if(!r&&of_node_get_fdt(&args.node)==tree&&args.node.node==chip->dev->of.node){
				match=true;
				break;
			}
		}
		if(!match)continue;
		trips=fdt_subnode_offset(tree,zone,"trips");
		if(trips<0)return 0;
		fdt_for_each_subnode(trip,tree,trips){
			if(!fdt_is_enabled(tree,trip))continue;
			if(fdt_getprop_u32(tree,trip,"temperature",0,&value)<0)return EINVAL;
			if(config->count<QPNP_TM_STAGE_COUNT)config->temperature[config->count++]=(int32_t)value;
			else config->overflow=true;
			type=fdt_getprop(tree,trip,"type",&len);
			if(type&&len>0&&memchr(type,0,(size_t)len)&&!strcmp(type,"critical")&&!config->has_critical){
				config->critical=(int32_t)value;
				config->has_critical=true;
			}
		}
		return 0;
	}
	return ENOENT;
}

static int qpnp_tm_update_critical_locked(qpnp_tm_chip*chip,int temperature){
	const int(*map)[QPNP_TM_STAGE_COUNT]=chip->kind==QPNP_TM_GEN2_V1?qpnp_tm_gen2_v1_map:qpnp_tm_gen1_map;
	int minimum=map[0][1];
	int maximum=map[QPNP_TM_THRESHOLD_COUNT-1U][1];
	bool disable_stage2=false;
	unsigned threshold;
	uint8_t value=QPNP_TM_SHUTDOWN_RATE_25HZ;
	if(temperature==INT_MIN||temperature<minimum)threshold=0;
	else if(temperature<=maximum){
		threshold=(QPNP_TM_THRESHOLD_COUNT-1U)-(unsigned)(maximum-temperature)/QPNP_TM_THRESHOLD_STEP;
		disable_stage2=true;
	}else{
		threshold=QPNP_TM_THRESHOLD_COUNT-1U;
		if(chip->adc)disable_stage2=true;
	}
	memcpy(chip->thresholds,map[threshold],sizeof(chip->thresholds));
	value|=(uint8_t)threshold;
	if(disable_stage2&&!chip->require_stage2_shutdown)value|=QPNP_TM_SHUTDOWN_OVERRIDE_STAGE2;
	return qpnp_tm_write(chip,QPNP_TM_REG_SHUTDOWN_CTRL1,value);
}

static int qpnp_tm_set_dac_trip_locked(qpnp_tm_chip*chip,unsigned trip,int temperature){
	uint8_t value;
	int r;
	if(trip>=QPNP_TM_STAGE_COUNT||temperature<QPNP_TM_DAC_MIN||temperature>qpnp_tm_dac_max[trip])return EINVAL;
	value=(uint8_t)((temperature-QPNP_TM_DAC_MIN)*QPNP_TM_DAC_SCALE_NUM/QPNP_TM_DAC_SCALE_DEN);
	if((r=qpnp_tm_write(chip,QPNP_TM_REG_TEMP_DAC_STG1+trip,value))!=0)return r;
	chip->thresholds[trip]=QPNP_TM_DAC_MIN+(int)value*QPNP_TM_DAC_SCALE_DEN/QPNP_TM_DAC_SCALE_NUM;
	return 0;
}

static int qpnp_tm_set_lite_trip_locked(qpnp_tm_chip*chip,unsigned trip,int temperature){
	const int*map;
	unsigned offset;
	unsigned threshold=0;
	uint8_t value;
	int configured;
	int r;
	if(trip>=QPNP_TM_STAGE_COUNT)return EINVAL;
	if(trip==1)return 0;
	if(trip==0){
		map=qpnp_tm_lite_warning_map;
		offset=QPNP_TM_REG_LITE_TEMP_CFG1;
	}else{
		map=qpnp_tm_lite_shutdown_map;
		offset=QPNP_TM_REG_LITE_TEMP_CFG2;
	}
	if(temperature<map[0]||temperature>map[QPNP_TM_THRESHOLD_COUNT-1U])return EINVAL;
	configured=map[0];
	for(int i=(int)QPNP_TM_THRESHOLD_COUNT-1;i>=0;i--)if(temperature>=map[i]){
		threshold=(unsigned)i;
		configured=map[i];
		break;
	}
	if(configured==chip->thresholds[trip])return 0;
	if((r=qpnp_tm_read(chip,offset,&value))!=0)return r;
	value=(uint8_t)((value&~QPNP_TM_LITE_THRESHOLD_MASK)|(threshold<<QPNP_TM_LITE_THRESHOLD_SHIFT));
	if((r=qpnp_tm_write(chip,offset,value))!=0)return r;
	chip->thresholds[trip]=configured;
	return 0;
}

int qpnp_tm_configure_trips(qpnp_tm_chip*chip){
	qpnp_tm_trip_config config;
	uintn_t flags;
	int r;
	r=qpnp_tm_parse_trips(chip,&config);
	if(r==ENOENT){
		memzero(&config,sizeof(config));
		config.critical=INT_MIN;
		r=0;
	}else if(r)return r;
	if(config.overflow&&(chip->kind==QPNP_TM_GEN2_V2||chip->kind==QPNP_TM_LITE))return E2BIG;
	flags=spinlock_lock_irqsave(&chip->lock);
	if(chip->kind==QPNP_TM_GEN2_V2){
		for(unsigned i=0;i<config.count;i++)if((r=qpnp_tm_set_dac_trip_locked(chip,i,config.temperature[i]))!=0)break;
		if(!r)for(unsigned i=1;i<QPNP_TM_STAGE_COUNT;i++)if(chip->thresholds[i]<=chip->thresholds[i-1U]){
			r=EINVAL;
			break;
		}
	}else if(chip->kind==QPNP_TM_LITE){
		for(unsigned i=0;i<config.count;i++)if((r=qpnp_tm_set_lite_trip_locked(chip,i,config.temperature[i]))!=0)break;
		if(!r&&chip->thresholds[2]<=chip->thresholds[0])r=EINVAL;
	}else r=qpnp_tm_update_critical_locked(chip,config.has_critical?config.critical:INT_MIN);
	if(!r)r=qpnp_tm_write(chip,QPNP_TM_REG_ALARM_CTRL,QPNP_TM_ALARM_FORCE_ENABLE);
	if(!r)chip->initialized=true;
	spinlock_unlock_irqrestore(&chip->lock,flags);
	return r;
}

static int qpnp_tm_set_high_trip(thermal_device*thermal,unsigned channel,int temperature){
	qpnp_tm_chip*chip=thermal?thermal->private:NULL;
	uintn_t flags;
	int r;
	if(unlikely(!chip||channel!=0))return EINVAL;
	if(temperature==INT_MAX)return ENOTSUP;
	flags=spinlock_lock_irqsave(&chip->lock);
	if(chip->kind==QPNP_TM_GEN2_V2){
		if(temperature>=chip->thresholds[1])r=EINVAL;
		else r=qpnp_tm_set_dac_trip_locked(chip,0,temperature);
	}else if(chip->kind==QPNP_TM_LITE){
		if(temperature>=chip->thresholds[2])r=EINVAL;
		else r=qpnp_tm_set_lite_trip_locked(chip,0,temperature);
	}else r=qpnp_tm_update_critical_locked(chip,temperature);
	spinlock_unlock_irqrestore(&chip->lock,flags);
	return r;
}

const thermal_ops qpnp_tm_ops={
	.get_temp=qpnp_tm_get_temp,
	.set_high_trip=qpnp_tm_set_high_trip,
};
