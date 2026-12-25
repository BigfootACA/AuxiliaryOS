/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip TSADC, based on Linux drivers/thermal/rockchip_thermal.c. */

#define TAG "rockchip-tsadc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/core/irq.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/regmap.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/sensors/thermal.h>
#include"rockchip-tsadc.h"


uint32_t tsadc_read(rockchip_tsadc*tsadc,unsigned offset){
	return mmio_read32(tsadc->base+offset);
}
void tsadc_write(rockchip_tsadc*tsadc,unsigned offset,uint32_t v){
	mmio_write32(tsadc->base+offset,v);
}

uint32_t tsadc_temp_to_code(const tsadc_table*table,int temperature){
	const tsadc_point*a,*b;
	uint64_t numerator;
	unsigned denominator;
	if(unlikely(!table))return 0;
	if(unlikely(table->count<3||temperature<table->points[1].temperature||temperature>table->points[table->count-2U].temperature))return table->mask;
	for(unsigned i=1;i<table->count-1U;i++){
		a=&table->points[i];
		if(temperature==a->temperature)return a->code;
		b=&table->points[i+1U];
		if(temperature>b->temperature)continue;
		numerator=(uint64_t)(a->code>b->code?a->code-b->code:b->code-a->code)*
			(unsigned)(temperature-a->temperature);
		denominator=(unsigned)(b->temperature-a->temperature);
		return table->sort==TSADC_DECREMENT?a->code-(uint32_t)(numerator/denominator):
			a->code+(uint32_t)(numerator/denominator);
	}
	return table->mask;
}

int tsadc_get_trim_code(
	const tsadc_table*table,int code,int trim_base,int trim_base_frac
){
	int temperature;
	uint32_t base_code;
	if(unlikely(!table))return 0;
	temperature=trim_base*1000+trim_base_frac*100;
	base_code=tsadc_temp_to_code(table,temperature);
	if(base_code==table->mask)return 0;
	return code-(int)base_code;
}

int tsadc_code_to_temp(const tsadc_table*table,uint32_t code,int*temperature){
	const tsadc_point*a,*b;
	uint64_t numerator;
	uint32_t denominator;
	if(unlikely(!table||!temperature||table->count<3))return EINVAL;
	code&=table->mask;
	for(unsigned i=1;i<table->count;i++){
		a=&table->points[i-1U],b=&table->points[i];
		if(table->sort==TSADC_INCREMENT){
			if(code>b->code||code<=a->code)continue;
			denominator=b->code-a->code;
		}else{
			if(code<b->code||code>=a->code)continue;
			denominator=a->code-b->code;
		}
		if(!denominator){
			*temperature=b->temperature;
			return 0;
		}
		numerator=(uint64_t)(b->temperature-a->temperature)*
			(table->sort==TSADC_INCREMENT?code-a->code:a->code-code);
		*temperature=a->temperature+(int)(numerator/denominator);
		return 0;
	}
	return EAGAIN;
}

void tsadc_initialize(rockchip_tsadc*d){
	switch(d->variant->init){
	case TSADC_INIT_V2:
		tsadc_write(d,TSADCV2_AUTO_CON,d->tshut_polarity?TSADC_POLARITY_HIGH:0);
		tsadc_write(d,TSADCV2_AUTO_PERIOD,250);
		tsadc_write(d,TSADCV2_HIGH_INT_DEBOUNCE,4);
		tsadc_write(d,TSADCV2_AUTO_PERIOD_HT,50);
		tsadc_write(d,TSADCV2_HIGH_TSHUT_DEBOUNCE,4);
		break;
	case TSADC_INIT_V3:
		if(d->grf){
			regmap_write(d->grf,GRF_TSADC_TESTBIT_L,GRF_TSADC_VCM_EN_L);
			regmap_write(d->grf,GRF_TSADC_TESTBIT_H,GRF_TSADC_VCM_EN_H);
			usleep(15);
			regmap_write(d->grf,GRF_SARADC_TESTBIT,GRF_SARADC_TESTBIT_ON);
			regmap_write(d->grf,GRF_TSADC_TESTBIT_H,GRF_TSADC_TESTBIT_H_ON);
			usleep(100);
			tsadc_write(d,TSADCV2_AUTO_PERIOD,1875);
			tsadc_write(d,TSADCV2_AUTO_PERIOD_HT,1875);
		}else{
			tsadc_write(d,TSADCV2_USER_CON,0x340);
			tsadc_write(d,TSADCV2_AUTO_PERIOD,250);
			tsadc_write(d,TSADCV2_AUTO_PERIOD_HT,50);
		}
		tsadc_write(d,TSADCV2_HIGH_INT_DEBOUNCE,4);
		tsadc_write(d,TSADCV2_HIGH_TSHUT_DEBOUNCE,4);
		tsadc_write(d,TSADCV2_AUTO_CON,d->tshut_polarity?TSADC_POLARITY_HIGH:0);
		break;
	case TSADC_INIT_V4:
		tsadc_write(d,TSADCV2_AUTO_CON,d->tshut_polarity?TSADC_POLARITY_HIGH:0);
		tsadc_write(d,TSADCV2_AUTO_PERIOD,250);
		tsadc_write(d,TSADCV2_HIGH_INT_DEBOUNCE,4);
		tsadc_write(d,TSADCV2_AUTO_PERIOD_HT,50);
		tsadc_write(d,TSADCV2_HIGH_TSHUT_DEBOUNCE,4);
		if(d->grf)regmap_write(d->grf,PX30_GRF_SOC_CON2,GRF_CON_TSADC_CH_INV);
		break;
	case TSADC_INIT_V7:
		tsadc_write(d,TSADCV2_USER_CON,0xfc0);
		tsadc_write(d,TSADCV2_AUTO_PERIOD,1622);
		tsadc_write(d,TSADCV2_AUTO_PERIOD_HT,1622);
		tsadc_write(d,TSADCV2_HIGH_INT_DEBOUNCE,4);
		tsadc_write(d,TSADCV2_HIGH_TSHUT_DEBOUNCE,4);
		tsadc_write(d,TSADCV2_AUTO_CON,d->tshut_polarity?TSADC_POLARITY_HIGH:0);
		if(d->grf){
			regmap_write(d->grf,RK3568_GRF_TSADC_CON,RK3568_TSADC_TSEN);
			usleep(15);
			regmap_write(d->grf,RK3568_GRF_TSADC_CON,RK3568_TSADC_ANA0);
			regmap_write(d->grf,RK3568_GRF_TSADC_CON,RK3568_TSADC_ANA1);
			regmap_write(d->grf,RK3568_GRF_TSADC_CON,RK3568_TSADC_ANA2);
			usleep(100);
		}
		break;
	case TSADC_INIT_V8:
		tsadc_write(d,TSADCV3_AUTO_PERIOD,5000);
		tsadc_write(d,TSADCV3_AUTO_PERIOD_HT,5000);
		tsadc_write(d,TSADCV3_HIGH_INT_DEBOUNCE,4);
		tsadc_write(d,TSADCV3_HIGH_TSHUT_DEBOUNCE,4);
		tsadc_write(d,TSADCV2_AUTO_CON,TSADC_POLARITY_MASK|(d->tshut_polarity?TSADC_POLARITY_HIGH:0));
		break;
	case TSADC_INIT_V11:
		tsadc_write(d,TSADCV3_AUTO_PERIOD,3000);
		tsadc_write(d,TSADCV3_AUTO_PERIOD_HT,3000);
		tsadc_write(d,TSADCV3_HIGH_INT_DEBOUNCE,4);
		tsadc_write(d,TSADCV3_HIGH_TSHUT_DEBOUNCE,4);
		tsadc_write(d,TSADCV9_Q_MAX,0x7ff);
		tsadc_write(d,TSADCV2_AUTO_CON,TSADC_AUTO_Q_SEL|TSADC_AUTO_Q_SEL_MASK|TSADC_POLARITY_MASK|(d->tshut_polarity?TSADC_POLARITY_HIGH:0));
		if(d->grf){
			regmap_write(d->grf,RK3528_GRF_TSADC_CON,RK3568_TSADC_TSEN);
			usleep(15);
			regmap_write(d->grf,RK3528_GRF_TSADC_CON,RK3568_TSADC_ANA0);
			regmap_write(d->grf,RK3528_GRF_TSADC_CON,RK3568_TSADC_ANA1);
			regmap_write(d->grf,RK3528_GRF_TSADC_CON,RK3568_TSADC_ANA2);
			usleep(100);
		}
		break;
	}
}

void tsadc_set_control(rockchip_tsadc*d,bool enable){
	uint32_t value=tsadc_read(d,TSADCV2_AUTO_CON);
	switch(d->variant->control){
	case TSADC_CONTROL_V2:
		value=enable?value|TSADC_AUTO_EN:value&~TSADC_AUTO_EN;
		tsadc_write(d,TSADCV2_AUTO_CON,value);break;
	case TSADC_CONTROL_V3:
		value=enable?value|TSADC_AUTO_EN|TSADC_AUTO_Q_SEL:
			value&~TSADC_AUTO_EN;
		tsadc_write(d,TSADCV2_AUTO_CON,value);break;
	case TSADC_CONTROL_V4:
		tsadc_write(d,TSADCV2_AUTO_CON,TSADC_AUTO_EN_MASK|(enable?TSADC_AUTO_EN:0));break;
	}
}

void tsadc_irq_ack(rockchip_tsadc*d){
	uint32_t value;
	if(d->variant->irq==TSADC_IRQ_V4){
		value=tsadc_read(d,TSADCV3_INT_PD);
		tsadc_write(d,TSADCV3_INT_PD,value);
		value=tsadc_read(d,TSADCV3_HSHUT_PD);
		tsadc_write(d,TSADCV3_HSHUT_PD,value);
	}else{
		value=tsadc_read(d,TSADCV2_INT_PD);
		tsadc_write(d,TSADCV2_INT_PD,value&~BIT(
			d->variant->irq==TSADC_IRQ_V2?8:16));
	}
}

bool tsadc_irq_handler(unsigned irq,void*arg){
	rockchip_tsadc*d=arg;
	(void)irq;
	if(!d)return false;
	tsadc_irq_ack(d);
	thermal_device_update(&d->thermal);
	return true;
}

int tsadc_set_mode(rockchip_tsadc*d,unsigned channel,unsigned mode){
	uint32_t value;
	if(d->variant->new_layout){
		tsadc_write(d,TSADCV3_HSHUT_GPIO_INT_EN,TSADC_INT_SRC_MASK(channel)|(mode?TSADC_INT_SRC(channel):0));
		tsadc_write(d,TSADCV3_HSHUT_CRU_INT_EN,TSADC_INT_SRC_MASK(channel)|(!mode?TSADC_INT_SRC(channel):0));
	}else{
		value=tsadc_read(d,TSADCV2_INT_EN);
		if(mode)value=(value&~TSADC_CRU_SRC(channel))|TSADC_GPIO_SRC(channel);
		else value=(value&~TSADC_GPIO_SRC(channel))|TSADC_CRU_SRC(channel);
		tsadc_write(d,TSADCV2_INT_EN,value);
	}
	return 0;
}
