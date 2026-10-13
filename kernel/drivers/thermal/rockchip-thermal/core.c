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

static const tsadc_point rv1108_table[]={
	{0,-40000},{374,-40000},{382,-35000},{389,-30000},{397,-25000},
	{405,-20000},{413,-15000},{421,-10000},{429,-5000},{436,0},
	{444,5000},{452,10000},{460,15000},{468,20000},{476,25000},
	{483,30000},{491,35000},{499,40000},{507,45000},{515,50000},
	{523,55000},{531,60000},{539,65000},{547,70000},{555,75000},
	{562,80000},{570,85000},{578,90000},{586,95000},{594,100000},
	{602,105000},{610,110000},{618,115000},{626,120000},{634,125000},
	{0xfff,125000},
};
static const tsadc_point rk3228_table[]={
	{0,-40000},{588,-40000},{593,-35000},{598,-30000},{603,-25000},
	{608,-20000},{613,-15000},{618,-10000},{623,-5000},{629,0},
	{634,5000},{639,10000},{644,15000},{649,20000},{654,25000},
	{660,30000},{665,35000},{670,40000},{675,45000},{681,50000},
	{686,55000},{691,60000},{696,65000},{702,70000},{707,75000},
	{712,80000},{717,85000},{723,90000},{728,95000},{733,100000},
	{738,105000},{744,110000},{749,115000},{754,120000},{760,125000},
	{0xfff,125000},
};
static const tsadc_point rk3288_table[]={
	{0xfff,-40000},{3800,-40000},{3792,-35000},{3783,-30000},
	{3774,-25000},{3765,-20000},{3756,-15000},{3747,-10000},
	{3737,-5000},{3728,0},{3718,5000},{3708,10000},{3698,15000},
	{3688,20000},{3678,25000},{3667,30000},{3656,35000},{3645,40000},
	{3634,45000},{3623,50000},{3611,55000},{3600,60000},{3588,65000},
	{3575,70000},{3563,75000},{3550,80000},{3537,85000},{3524,90000},
	{3510,95000},{3496,100000},{3482,105000},{3467,110000},
	{3452,115000},{3437,120000},{3421,125000},{0,125000},
};
static const tsadc_point rk3328_table[]={
	{0,-40000},{296,-40000},{304,-35000},{313,-30000},{322,-25000},
	{331,-20000},{340,-15000},{349,-10000},{359,-5000},{368,0},
	{378,5000},{388,10000},{398,15000},{408,20000},{418,25000},
	{429,30000},{440,35000},{451,40000},{462,45000},{473,50000},
	{485,55000},{496,60000},{508,65000},{521,70000},{533,75000},
	{546,80000},{559,85000},{572,90000},{586,95000},{600,100000},
	{614,105000},{629,110000},{644,115000},{659,120000},{675,125000},
	{0xfff,125000},
};
static const tsadc_point rk3368_table[]={
	{0,-40000},{106,-40000},{108,-35000},{110,-30000},{112,-25000},
	{114,-20000},{116,-15000},{118,-10000},{120,-5000},{122,0},
	{124,5000},{126,10000},{128,15000},{130,20000},{132,25000},
	{134,30000},{136,35000},{138,40000},{140,45000},{142,50000},
	{144,55000},{146,60000},{148,65000},{150,70000},{152,75000},
	{154,80000},{156,85000},{158,90000},{160,95000},{162,100000},
	{163,105000},{165,110000},{167,115000},{169,120000},{171,125000},
	{0x3ff,125000},
};
static const tsadc_point rk3399_table[]={
	{0,-40000},{402,-40000},{410,-35000},{419,-30000},{427,-25000},
	{436,-20000},{444,-15000},{453,-10000},{461,-5000},{470,0},
	{478,5000},{487,10000},{496,15000},{504,20000},{513,25000},
	{521,30000},{530,35000},{538,40000},{547,45000},{555,50000},
	{564,55000},{573,60000},{581,65000},{590,70000},{599,75000},
	{607,80000},{616,85000},{624,90000},{633,95000},{642,100000},
	{650,105000},{659,110000},{668,115000},{677,120000},{685,125000},
	{0x3ff,125000},
};
static const tsadc_point rk3528_table[]={
	{0,-60000},{1386,-60000},{1410,-40000},{1419,-35000},{1428,-30000},
	{1436,-25000},{1445,-20000},{1454,-15000},{1463,-10000},
	{1471,-5000},{1480,0},{1489,5000},{1498,10000},{1506,15000},
	{1515,20000},{1524,25000},{1533,30000},{1541,35000},{1550,40000},
	{1558,45000},{1567,50000},{1575,55000},{1584,60000},{1593,65000},
	{1602,70000},{1610,75000},{1619,80000},{1628,85000},{1637,90000},
	{1646,95000},{1654,100000},{1663,105000},{1672,110000},
	{1680,115000},{1689,120000},{1697,125000},{1790,180000},
	{0x7ff,180000},
};
static const tsadc_point rk3568_table[]={
	{0,-40000},{1584,-40000},{1620,-35000},{1652,-30000},{1688,-25000},
	{1720,-20000},{1756,-15000},{1788,-10000},{1824,-5000},{1856,0},
	{1892,5000},{1924,10000},{1956,15000},{1992,20000},{2024,25000},
	{2060,30000},{2092,35000},{2128,40000},{2160,45000},{2196,50000},
	{2228,55000},{2264,60000},{2300,65000},{2332,70000},{2368,75000},
	{2400,80000},{2436,85000},{2468,90000},{2500,95000},{2536,100000},
	{2572,105000},{2604,110000},{2636,115000},{2672,120000},
	{2704,125000},{0xfff,125000},
};
static const tsadc_point rk3588_table[]={
	{0,-40000},{215,-40000},{285,25000},{350,85000},{395,125000},
	{0x1ff,125000},
};

#define TSADC_TABLE(_name,_mask,_sort) \
	{(_name),ARRAY_SIZE(_name),(_mask),(_sort)}
#define TSADC_VARIANT(_off,_num,_grf,_mode,_init,_ctl,_irq,_new,_table) \
	{(_off),(_num),(_grf),(_new),(_mode),0,95000,(_init),(_ctl),(_irq),0,_table}
#define TSADC_VARIANT_TRIM(_off,_num,_grf,_mode,_init,_ctl,_irq,_new,_slope,_table) \
	{(_off),(_num),(_grf),(_new),(_mode),0,95000,(_init),(_ctl),(_irq),(_slope),_table}

const tsadc_variant px30_data=TSADC_VARIANT(
	0,2,true,0,TSADC_INIT_V4,TSADC_CONTROL_V3,TSADC_IRQ_V3,false,
	TSADC_TABLE(rk3328_table,0xfff,TSADC_INCREMENT)
);
const tsadc_variant rv1108_data=TSADC_VARIANT(
	0,1,false,1,TSADC_INIT_V2,TSADC_CONTROL_V3,TSADC_IRQ_V3,false,
	TSADC_TABLE(rv1108_table,0xfff,TSADC_INCREMENT)
);
const tsadc_variant rk3228_data=TSADC_VARIANT(
	0,1,false,1,TSADC_INIT_V2,TSADC_CONTROL_V3,TSADC_IRQ_V3,false,
	TSADC_TABLE(rk3228_table,0x3ff,TSADC_INCREMENT)
);
const tsadc_variant rk3288_data=TSADC_VARIANT(
	1,2,false,1,TSADC_INIT_V2,TSADC_CONTROL_V2,TSADC_IRQ_V2,false,
	TSADC_TABLE(rk3288_table,0xfff,TSADC_DECREMENT)
);
const tsadc_variant rk3328_data=TSADC_VARIANT(
	0,1,false,0,TSADC_INIT_V2,TSADC_CONTROL_V3,TSADC_IRQ_V3,false,
	TSADC_TABLE(rk3328_table,0xfff,TSADC_INCREMENT)
);
const tsadc_variant rk3366_data=TSADC_VARIANT(
	0,2,true,1,TSADC_INIT_V3,TSADC_CONTROL_V3,TSADC_IRQ_V3,false,
	TSADC_TABLE(rk3228_table,0x3ff,TSADC_INCREMENT)
);
const tsadc_variant rk3368_data=TSADC_VARIANT(
	0,2,false,1,TSADC_INIT_V2,TSADC_CONTROL_V2,TSADC_IRQ_V2,false,
	TSADC_TABLE(rk3368_table,0x3ff,TSADC_INCREMENT)
);
const tsadc_variant rk3399_data=TSADC_VARIANT(
	0,2,true,1,TSADC_INIT_V3,TSADC_CONTROL_V3,TSADC_IRQ_V3,false,
	TSADC_TABLE(rk3399_table,0x3ff,TSADC_INCREMENT)
);
const tsadc_variant rk3528_data=TSADC_VARIANT(
	0,1,false,1,TSADC_INIT_V11,TSADC_CONTROL_V4,TSADC_IRQ_V4,true,
	TSADC_TABLE(rk3528_table,0xfff,TSADC_INCREMENT)
);
const tsadc_variant rk3568_data=TSADC_VARIANT(
	0,2,true,1,TSADC_INIT_V7,TSADC_CONTROL_V3,TSADC_IRQ_V3,false,
	TSADC_TABLE(rk3568_table,0xfff,TSADC_INCREMENT)
);
const tsadc_variant rk3576_data=TSADC_VARIANT_TRIM(
	0,6,false,1,TSADC_INIT_V8,TSADC_CONTROL_V4,TSADC_IRQ_V4,true,923,
	TSADC_TABLE(rk3588_table,0x1ff,TSADC_INCREMENT)
);
const tsadc_variant rk3588_data=TSADC_VARIANT(
	0,7,false,1,TSADC_INIT_V8,TSADC_CONTROL_V4,TSADC_IRQ_V4,true,
	TSADC_TABLE(rk3588_table,0x1ff,TSADC_INCREMENT)
);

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
