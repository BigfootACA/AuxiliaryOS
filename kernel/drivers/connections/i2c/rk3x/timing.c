/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Rockchip RK3xxx I2C timing calculations adapted from Linux mainline.
 */

#define TAG "rk3x-i2c"
#include"rk3x-i2c.h"

static const rk_i2c_spec rk_i2c_standard={
	.min_low_ns=4700,
	.min_high_ns=4000,
	.min_setup_start_ns=4700,
	.max_data_hold_ns=3450,
	.min_data_setup_ns=250,
	.min_setup_stop_ns=4000,
};

static const rk_i2c_spec rk_i2c_fast={
	.min_low_ns=1300,
	.min_high_ns=600,
	.min_setup_start_ns=600,
	.max_data_hold_ns=900,
	.min_data_setup_ns=100,
	.min_setup_stop_ns=600,
};

static const rk_i2c_spec rk_i2c_fast_plus={
	.min_low_ns=500,
	.min_high_ns=260,
	.min_setup_start_ns=260,
	.max_data_hold_ns=400,
	.min_data_setup_ns=50,
	.min_setup_stop_ns=260,
};

static uint64_t div_round_up_u64(uint64_t value,uint64_t divisor){
	return divisor?value/divisor+!!(value%divisor):UINT64_MAX;
}

static const rk_i2c_spec*rk_i2c_get_spec(uint32_t speed){
	if(speed<=100000U)return &rk_i2c_standard;
	if(speed<=400000U)return &rk_i2c_fast;
	return &rk_i2c_fast_plus;
}

static int rk_i2c_calc_v0(uint64_t clock_hz,rk_i2c_timings*t,rk_i2c_calced*out){
	const rk_i2c_spec*spec;
	uint64_t clk_khz,scl_khz,min_low_ns,min_high_ns,max_low_ns;
	uint64_t min_total_ns,min_low_div,min_high_div,max_low_div;
	uint64_t min_total_div,min_hold_div,extra,ideal_low,extra_low;
	int result=0;
	if(t->bus_hz>400000U)t->bus_hz=400000U;
	if(t->bus_hz<1000U)t->bus_hz=1000U;
	spec=rk_i2c_get_spec(t->bus_hz);
	min_high_ns=t->scl_rise_ns+spec->min_high_ns;
	min_high_ns=MAX(
		min_high_ns,
		div_round_up_u64((uint64_t)(t->scl_rise_ns+spec->min_setup_start_ns)*1000U,875U)
	);
	min_high_ns=MAX(
		min_high_ns,
		div_round_up_u64((uint64_t)t->scl_rise_ns+spec->min_setup_start_ns+t->sda_fall_ns+spec->min_high_ns,2U)
	);
	min_low_ns=t->scl_fall_ns+spec->min_low_ns;
	max_low_ns=(uint64_t)spec->max_data_hold_ns*2U-50U;
	min_total_ns=min_low_ns+min_high_ns;
	clk_khz=div_round_up_u64(clock_hz,1000U);
	scl_khz=t->bus_hz/1000U;
	min_total_div=div_round_up_u64(clk_khz,scl_khz*8U);
	min_low_div=div_round_up_u64(clk_khz*min_low_ns,8000000U);
	min_high_div=div_round_up_u64(clk_khz*min_high_ns,8000000U);
	min_low_div=MAX(min_low_div,1U),min_high_div=MAX(min_high_div,1U);
	min_hold_div=min_low_div+min_high_div;
	max_low_div=clk_khz*max_low_ns/8000000U;
	if(min_low_div>max_low_div)max_low_div=min_low_div;
	if(min_hold_div>min_total_div){
		out->div_low=(uint32_t)min_low_div;
		out->div_high=(uint32_t)min_high_div;
	}else{
		extra=min_total_div-min_hold_div;
		ideal_low=div_round_up_u64(clk_khz*min_low_ns,scl_khz*8U*min_total_ns);
		ideal_low=MIN(ideal_low,max_low_div);
		ideal_low=MIN(ideal_low,min_low_div+extra);
		extra_low=ideal_low-min_low_div;
		out->div_low=(uint32_t)ideal_low;
		out->div_high=(uint32_t)(min_high_div+extra-extra_low);
	}
	out->div_low--,out->div_high--,out->tuning=0;
	if(out->div_low>0xffffU)out->div_low=0xffffU,result=ERANGE;
	if(out->div_high>0xffffU)out->div_high=0xffffU,result=ERANGE;
	return result;
}

static int rk_i2c_calc_v1(uint64_t clock_hz,rk_i2c_timings*t,rk_i2c_calced*out){
	const rk_i2c_spec*spec;
	uint64_t clk_khz,scl_khz,min_total_div,min_low_div,min_high_div;
	uint64_t min_hold_div,extra,extra_low,max_hold,setup_data,numerator;
	unsigned sda_cfg,sta_cfg,sto_cfg;
	int result=0;
	if(t->bus_hz>1000000U)t->bus_hz=1000000U;
	if(t->bus_hz<1000U)t->bus_hz=1000U;
	spec=rk_i2c_get_spec(t->bus_hz);
	clk_khz=div_round_up_u64(clock_hz,1000U);
	scl_khz=t->bus_hz/1000U;
	min_total_div=div_round_up_u64(clk_khz,scl_khz*8U);
	min_high_div=div_round_up_u64(clk_khz*((uint64_t)t->scl_rise_ns+spec->min_high_ns),8000000U);
	min_low_div=div_round_up_u64(clk_khz*((uint64_t)t->scl_fall_ns+spec->min_low_ns),8000000U);
	if(!min_high_div)min_high_div=2U;
	if(!min_low_div)min_low_div=2U;
	min_hold_div=min_low_div+min_high_div;
	if(min_hold_div>=min_total_div){
		out->div_low=(uint32_t)min_low_div;
		out->div_high=(uint32_t)min_high_div;
	}else{
		extra=min_total_div-min_hold_div;
		extra_low=div_round_up_u64(min_low_div*extra,min_hold_div);
		out->div_low=(uint32_t)(min_low_div+extra_low);
		out->div_high=(uint32_t)(min_high_div+extra-extra_low);
	}
	for(sda_cfg=3;sda_cfg>0;sda_cfg--){
		max_hold=div_round_up_u64(((uint64_t)sda_cfg*out->div_low+1U)*1000000U,clk_khz);
		setup_data=div_round_up_u64(((uint64_t)(8U-sda_cfg)*out->div_low+1U)*1000000U,clk_khz);
		if(max_hold<spec->max_data_hold_ns&&setup_data>spec->min_data_setup_ns)break;
	}
	if(!sda_cfg)sda_cfg=1;
	numerator=clk_khz*((uint64_t)t->scl_rise_ns+spec->min_setup_start_ns);
	sta_cfg=(unsigned)div_round_up_u64(numerator>1000000U?numerator-1000000U:0,8000000ULL*out->div_high);
	numerator=clk_khz*((uint64_t)t->scl_rise_ns+spec->min_setup_stop_ns);
	sto_cfg=(unsigned)div_round_up_u64(numerator>1000000U?numerator-1000000U:0,8000000ULL*out->div_high);
	sta_cfg=MIN(MAX(sta_cfg,1U),4U);
	sto_cfg=MIN(MAX(sto_cfg,1U),4U);
	out->tuning=RK_I2C_CON_SDA_CFG(sda_cfg-1U)|RK_I2C_CON_STA_CFG(sta_cfg-1U)|RK_I2C_CON_STO_CFG(sto_cfg-1U);
	out->div_low--,out->div_high--;
	if(out->div_low>0xffffU)out->div_low=0xffffU,result=ERANGE;
	if(out->div_high>0xffffU)out->div_high=0xffffU,result=ERANGE;
	return result;
}

void rk_i2c_parse_timings(rk_i2c*d){
	uint32_t value;
	d->timings.bus_hz=100000U;
	if(!of_read_u32(&d->dev->of,"clock-frequency",&value)&&value)d->timings.bus_hz=value;
	d->timings.scl_rise_ns=d->timings.bus_hz<=100000U?1000U:d->timings.bus_hz<=400000U?300U:120U;
	d->timings.scl_fall_ns=d->timings.bus_hz<=400000U?300U:120U;
	d->timings.sda_fall_ns=d->timings.scl_fall_ns;
	if(!of_read_u32(&d->dev->of,"i2c-scl-rising-time-ns",&value))d->timings.scl_rise_ns=value;
	if(!of_read_u32(&d->dev->of,"i2c-scl-falling-time-ns",&value))d->timings.scl_fall_ns=value;
	if(!of_read_u32(&d->dev->of,"i2c-sda-falling-time-ns",&value))d->timings.sda_fall_ns=value;
}

int rk_i2c_program_timings(rk_i2c*d){
	rk_i2c_calced calc;
	uint64_t rate=clk_get_rate(d->clock);
	uint32_t con;
	int r;
	if(!rate)return EINVAL;
	r=d->soc->timing_v1?rk_i2c_calc_v1(rate,&d->timings,&calc):rk_i2c_calc_v0(rate,&d->timings,&calc);
	if(r)dev_warn(d->dev,"requested I2C rate %u Hz was clamped",d->timings.bus_hz);
	con=rk_i2c_read(d,RK_I2C_CON)&~RK_I2C_CON_TUNING_MASK;
	rk_i2c_write(d,RK_I2C_CON,con|calc.tuning);
	rk_i2c_write(d,RK_I2C_CLKDIV,(calc.div_high<<16)|(calc.div_low&0xffffU));
	return 0;
}
