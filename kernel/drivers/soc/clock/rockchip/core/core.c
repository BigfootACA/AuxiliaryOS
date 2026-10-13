/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Rockchip CRU clock/reset provider.
 *
 * Register programming and rate formulas follow Linux's Rockchip CCF
 * implementation while using this kernel's compact clock/reset APIs.
 */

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
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/reset.h>
#include<kernel/core/regmap.h>
#include<platform.h>
#include "../rockchip.h"

#define RK_PLL_MODE_SLOW 0U
#define RK_PLL_MODE_NORMAL 1U
#define RK_PLL_MODE_DEEP 2U
#define RK_PLL_LOCK_RETRIES 1000U

#define RK3036_PLLCON0_FBDIV_MASK 0xfffU
#define RK3036_PLLCON0_POSTDIV1_MASK 0x7U
#define RK3036_PLLCON0_POSTDIV1_SHIFT 12U
#define RK3036_PLLCON1_REFDIV_MASK 0x3fU
#define RK3036_PLLCON1_POSTDIV2_MASK 0x7U
#define RK3036_PLLCON1_POSTDIV2_SHIFT 6U
#define RK3036_PLLCON1_LOCK_STATUS BIT(10)
#define RK3036_PLLCON1_DSMPD_MASK 0x1U
#define RK3036_PLLCON1_DSMPD_SHIFT 12U
#define RK3036_PLLCON1_PWRDOWN BIT(13)
#define RK3036_PLLCON2_FRAC_MASK 0xffffffU

#define RK3399_PLLCON0_FBDIV_MASK 0xfffU
#define RK3399_PLLCON1_REFDIV_MASK 0x3fU
#define RK3399_PLLCON1_POSTDIV1_MASK 0x7U
#define RK3399_PLLCON1_POSTDIV1_SHIFT 8U
#define RK3399_PLLCON1_POSTDIV2_MASK 0x7U
#define RK3399_PLLCON1_POSTDIV2_SHIFT 12U
#define RK3399_PLLCON2_FRAC_MASK 0xffffffU
#define RK3399_PLLCON2_LOCK_STATUS BIT(31)
#define RK3399_PLLCON3_PWRDOWN BIT(0)
#define RK3399_PLLCON3_DSMPD_MASK 0x1U
#define RK3399_PLLCON3_DSMPD_SHIFT 3U

#define RK3588_PLLCON0_M_MASK 0x3ffU
#define RK3588_PLLCON1_P_MASK 0x3fU
#define RK3588_PLLCON1_S_MASK 0x7U
#define RK3588_PLLCON1_S_SHIFT 6U
#define RK3588_PLLCON1_PWRDOWN BIT(13)
#define RK3588_PLLCON2_K_MASK 0xffffU
#define RK3588_PLLCON6_LOCK_STATUS BIT(15)

#include "controller.h"

static uint32_t rk_mask(unsigned width){
	return width>=32?UINT32_MAX:(uint32_t)BITMASK(width);
}

bool rk_offset_valid(rk_cru*d,uint32_t offset){
	return d&&offset<=d->length&&sizeof(uint32_t)<=d->length-offset;
}

int rk_read(rk_cru*d,bool grf,uint32_t offset,uint32_t*value){
	if(unlikely(!d||!value))return EINVAL;
	if(grf){
		if(d->grf)return regmap_read(d->grf,offset,value);
		return EPROBE_DEFER;
	}
	if(unlikely(!rk_offset_valid(d,offset)))return ERANGE;
	*value=mmio_read32((void*)(d->base+offset));
	return 0;
}

int rk_write(rk_cru*d,uint32_t offset,uint32_t value){
	if(unlikely(!rk_offset_valid(d,offset)))return ERANGE;
	mmio_write32((void*)(d->base+offset),value);
	return 0;
}

int rk_update(
	rk_cru*d,bool grf,uint32_t offset,uint32_t mask,
	uint32_t value,bool hiword
){
	uint32_t old;
	int r=0;
	if(unlikely(!d||!mask))return EINVAL;
	if(hiword){
		if(unlikely(mask&0xffff0000U))return ERANGE;
		value=(value&mask)|(mask<<16);
		if(grf){
			if(d->grf)return regmap_write(d->grf,offset,value);
			return EPROBE_DEFER;
		}
		spinlock_lock(&d->lock);
		r=rk_write(d,offset,value);
		spinlock_unlock(&d->lock);
		return r;
	}
	if(grf){
		if(d->grf)return regmap_update_bits(d->grf,offset,mask,value);
		return EPROBE_DEFER;
	}
	spinlock_lock(&d->lock);
	if(!(r=rk_read(d,false,offset,&old)))
		r=rk_write(d,offset,(old&~mask)|(value&mask));
	spinlock_unlock(&d->lock);
	return r;
}

int rk_field_write(
	rk_cru*d,bool grf,uint32_t offset,unsigned shift,unsigned width,
	uint32_t value,bool hiword
){
	uint32_t mask;
	if(unlikely(!width||shift+width>32))return EINVAL;
	mask=rk_mask(width)<<shift;
	return rk_update(d,grf,offset,mask,value<<shift,hiword);
}

uint32_t rk_field_read(
	rk_cru*d,bool grf,uint32_t offset,unsigned shift,unsigned width
){
	uint32_t value=0;
	if(!width||shift+width>32||rk_read(d,grf,offset,&value))return 0;
	return (value>>shift)&rk_mask(width);
}

static const char*const*rk_parent_names(rk_clock*c,unsigned*count){
	if(count)*count=0;
	if(!c)return NULL;
	switch(c->kind){
		case RK_CLOCK_BRANCH:
			if(count)*count=c->branch->num_parents;
			return c->branch->parent_names;
		case RK_CLOCK_PLL:
			if(count)*count=c->pll->num_parents;
			return c->pll->parent_names;
		case RK_CLOCK_CPU:
			if(count)*count=c->cpu->num_parents;
			return c->cpu->parent_names;
	}
	return NULL;
}

clk_hw*rk_resolve_parent(rk_clock*c,unsigned index){
	const char*const*names;
	unsigned count;
	if(unlikely(!c||(names=rk_parent_names(c,&count))==NULL||index>=count))
		return NULL;
	if(!c->hw.parents[index])c->hw.parents[index]=clk_hw_get_by_name(names[index]);
	return c->hw.parents[index];
}

static bool rk_branch_grf(const struct rockchip_clk_branch*b){
	return b&&b->branch_type==branch_grf_mux;
}

static unsigned rk_branch_parent_index(rk_clock*c){
	const struct rockchip_clk_branch*b=c->branch;
	uint32_t raw;
	unsigned i;
	if(b->num_parents<=1||!b->mux_width)return 0;
	raw=rk_field_read(c->cru,rk_branch_grf(b),(uint32_t)b->muxdiv_offset,
		b->mux_shift,b->mux_width);
	if(!b->mux_table)return raw<b->num_parents?raw:0;
	for(i=0;i<b->num_parents;i++)if(b->mux_table[i]==raw)return i;
	return 0;
}

unsigned rk_pll_mode(rk_clock*c){
	const struct rockchip_pll_clock*p=c->pll;
	unsigned width=p->type==pll_rk3328?1:2;
	return rk_field_read(c->cru,false,(uint32_t)p->mode_offset,
		(unsigned)p->mode_shift,width);
}

unsigned rk_get_parent(clk_hw*hw){
	rk_clock*c=hw?hw->private:NULL;
	unsigned index=0;
	if(!c)return 0;
	switch(c->kind){
		case RK_CLOCK_BRANCH:index=rk_branch_parent_index(c);break;
		case RK_CLOCK_PLL:
			if(rk_pll_mode(c)==RK_PLL_MODE_DEEP&&c->pll->num_parents>1)
				index=1;
			break;
		case RK_CLOCK_CPU:index=c->cpu->reg_data->mux_core_main;break;
	}
	(void)rk_resolve_parent(c,index);
	return index;
}

static int rk_branch_set_parent(clk_hw*hw,unsigned index){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_clk_branch*b;
	uint32_t raw;
	if(unlikely(!c||c->kind!=RK_CLOCK_BRANCH||(b=c->branch)==NULL))
		return EINVAL;
	if(unlikely(index>=b->num_parents||!b->mux_width))return EINVAL;
	if(b->mux_flags&CLK_MUX_READ_ONLY)return EROFS;
	raw=b->mux_table?b->mux_table[index]:index;
	return rk_field_write(c->cru,rk_branch_grf(b),
		(uint32_t)b->muxdiv_offset,b->mux_shift,b->mux_width,raw,
		!!(b->mux_flags&CLK_MUX_HIWORD_MASK));
}

static clk_hw*rk_linked_hw(rk_clock*c){
	const struct rockchip_clk_branch*b=c->branch;
	if(!c->cru||!b||b->branch_type!=branch_linked_gate||b->linked_clk_id>=c->cru->soc->num_clocks)return NULL;
	return c->cru->hws[b->linked_clk_id];
}

static int rk_branch_enable(clk_hw*hw){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_clk_branch*b;
	clk linked={0};
	clk_hw*linked_hw;
	uint32_t physical;
	int r;
	if(unlikely(!c||c->kind!=RK_CLOCK_BRANCH||(b=c->branch)==NULL))
		return EINVAL;
	linked_hw=rk_linked_hw(c);
	if(linked_hw){
		linked.hw=linked_hw,linked.consumer=c->cru->dev;
		if((r=clk_prepare_enable(&linked))!=0)return r;
	}
	if(b->gate_offset<0)return 0;
	physical=(b->gate_flags&CLK_GATE_SET_TO_DISABLE)?0U:1U;
	r=rk_field_write(c->cru,false,(uint32_t)b->gate_offset,
		b->gate_shift,1,physical,!!(b->gate_flags&CLK_GATE_HIWORD_MASK));
	if(r&&linked_hw)clk_disable_unprepare(&linked);
	return r;
}

static void rk_branch_disable(clk_hw*hw){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_clk_branch*b;
	clk linked={0};
	clk_hw*linked_hw;
	uint32_t physical;
	if(!c||c->kind!=RK_CLOCK_BRANCH||(b=c->branch)==NULL)return;
	if(b->gate_offset>=0){
		physical=(b->gate_flags&CLK_GATE_SET_TO_DISABLE)?1U:0U;
		(void)rk_field_write(c->cru,false,(uint32_t)b->gate_offset,
			b->gate_shift,1,physical,
			!!(b->gate_flags&CLK_GATE_HIWORD_MASK));
	}
	if((linked_hw=rk_linked_hw(c))){
		linked.hw=linked_hw,linked.consumer=c->cru->dev;
		clk_disable_unprepare(&linked);
	}
}

static int rk_branch_is_enabled(clk_hw*hw){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_clk_branch*b;
	uint32_t value;
	if(unlikely(!c||c->kind!=RK_CLOCK_BRANCH||(b=c->branch)==NULL))
		return EINVAL;
	if(b->gate_offset<0)return 1;
	value=rk_field_read(c->cru,false,(uint32_t)b->gate_offset,b->gate_shift,1);
	return (b->gate_flags&CLK_GATE_SET_TO_DISABLE)?!value:!!value;
}

static uint32_t rk_divisor(const struct rockchip_clk_branch*b,uint32_t raw){
	if(b->div_flags&CLK_DIVIDER_POWER_OF_TWO)return (uint32_t)BIT(raw);
	if(b->div_flags&CLK_DIVIDER_ONE_BASED)return raw?:1;
	return raw+1;
}

static uint64_t rk_branch_rate(clk_hw*hw,uint64_t parent_rate){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_clk_branch*b;
	uint32_t value,div;
	uint64_t rate;
	if(unlikely(!c||c->kind!=RK_CLOCK_BRANCH||(b=c->branch)==NULL))return 0;
	switch(b->branch_type){
		case branch_factor:
			return b->div_width?parent_rate*b->div_shift/b->div_width:0;
		case branch_mmc:return parent_rate/2;
		case branch_fraction_divider:
			if(rk_read(c->cru,false,(uint32_t)b->muxdiv_offset,&value))
				return 0;
			if(!(value>>16)||!(value&0xffffU))return parent_rate;
			rate=parent_rate*(value>>16);
			return rate/(value&0xffffU);
		case branch_half_divider:
			value=rk_field_read(c->cru,false,(uint32_t)b->muxdiv_offset,
				b->div_shift,b->div_width);
			div=value*2+3;
			return (parent_rate*2+div-1)/div;
		case branch_divider:
		case branch_composite:
			if(!b->div_width)return parent_rate;
			value=rk_field_read(
				c->cru,false,
				(uint32_t)(b->div_offset>=0?b->div_offset:b->muxdiv_offset),
				b->div_shift,b->div_width
			);
			div=rk_divisor(b,value);
			return div?parent_rate/div:0;
		default:return parent_rate;
	}
}

static uint64_t rk_rate_difference(uint64_t a,uint64_t b){
	return a>b?a-b:b-a;
}

static uint32_t rk_best_div_raw(
	const struct rockchip_clk_branch*b,
	uint64_t rate,uint64_t parent_rate
){
	uint32_t max=rk_mask(b->div_width),raw,best=0;
	uint64_t candidate,best_rate=0;
	if(!rate||!parent_rate)return 0;
	for(raw=0;raw<=max;raw++){
		if(b->branch_type==branch_half_divider){
			uint32_t div=raw*2+3;
			candidate=(parent_rate*2+div-1)/div;
		}else candidate=parent_rate/rk_divisor(b,raw);
		uint64_t v_candidate=rk_rate_difference(candidate,rate);
		uint64_t v_best_rate=rk_rate_difference(best_rate,rate);
		if(!best_rate||v_candidate<v_best_rate)
			best=raw,best_rate=candidate;
		if(raw==UINT32_MAX)break;
	}
	return best;
}

static void rk_rational_best(
	uint64_t numerator,uint64_t denominator,
	uint32_t max_numerator,uint32_t max_denominator,
	uint32_t*best_numerator,uint32_t*best_denominator
){
	uint64_t n=numerator,d=denominator,n0=0,d0=1,n1=1,d1=0;
	for(;;){
		uint64_t dp,a,n2,d2,t=UINT64_MAX;
		if(!d)break;
		dp=d,a=n/d,d=n%d,n=dp;
		n2=n0+a*n1,d2=d0+a*d1;
		if(n2>max_numerator||d2>max_denominator){
			if(d1)t=(max_denominator-d0)/d1;
			if(n1){
				uint64_t nt=(max_numerator-n0)/n1;
				if(nt<t)t=nt;
			}
			if(!d1||2*t>a||(2*t==a&&d0*dp>d1*d))
				n1=n0+t*n1,d1=d0+t*d1;
			break;
		}
		n0=n1,n1=n2,d0=d1,d1=d2;
	}
	*best_numerator=(uint32_t)n1;
	*best_denominator=(uint32_t)d1;
}

static int64_t rk_branch_round(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_clk_branch*b;
	uint32_t raw,m,n;
	uint64_t result;
	if(unlikely(!c||!parent_rate||c->kind!=RK_CLOCK_BRANCH||!(b=c->branch)||!rate))return -EINVAL;
	switch(b->branch_type){
		case branch_factor:
			if(!b->div_shift||!b->div_width)return -EINVAL;
			if(hw->flags&CLK_SET_RATE_PARENT)
				*parent_rate=rate*b->div_width/b->div_shift;
			return (int64_t)(*parent_rate*b->div_shift/b->div_width);
		case branch_mmc:
			if(hw->flags&CLK_SET_RATE_PARENT)*parent_rate=rate*2;
			return (int64_t)(*parent_rate/2);
		case branch_fraction_divider:
			rk_rational_best(rate,*parent_rate,0xffff,0xffff,&m,&n);
			return n?(int64_t)(*parent_rate*m/n):-EINVAL;
		case branch_divider:
		case branch_composite:
		case branch_half_divider:
			if(!b->div_width){
				if(hw->flags&CLK_SET_RATE_PARENT)*parent_rate=rate;
				return (int64_t)*parent_rate;
			}
			raw=rk_best_div_raw(b,rate,*parent_rate);
			if(b->branch_type==branch_half_divider){
				uint32_t div=raw*2+3;
				result=(*parent_rate*2+div-1)/div;
			}else result=*parent_rate/rk_divisor(b,raw);
			return (int64_t)result;
		default:
			if(hw->flags&CLK_SET_RATE_PARENT)*parent_rate=rate;
			return (int64_t)*parent_rate;
	}
}

static int rk_branch_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_clk_branch*b;
	uint32_t raw,m,n,value;
	uint64_t current;
	if(unlikely(!c||c->kind!=RK_CLOCK_BRANCH||(b=c->branch)==NULL||!rate))
		return EINVAL;
	switch(b->branch_type){
		case branch_fraction_divider:
			if(!parent_rate)return EINVAL;
			rk_rational_best(rate,parent_rate,0xffff,0xffff,&m,&n);
			if(!m||!n)return ERANGE;
			value=(m<<16)|n;
			spinlock_lock(&c->cru->lock);
			raw=rk_write(c->cru,(uint32_t)b->muxdiv_offset,value);
			spinlock_unlock(&c->cru->lock);
			return (int)raw;
		case branch_divider:
		case branch_composite:
		case branch_half_divider:
			if(!b->div_width)break;
			current=rk_branch_rate(hw,parent_rate);
			if((b->div_flags&CLK_DIVIDER_READ_ONLY))
				return current==rate?0:EROFS;
			raw=rk_best_div_raw(b,rate,parent_rate);
			return rk_field_write(
				c->cru,false,
				(uint32_t)(b->div_offset>=0?b->div_offset:b->muxdiv_offset),
				b->div_shift,b->div_width,raw,
				!!(b->div_flags&CLK_DIVIDER_HIWORD_MASK)
			);
		default:break;
	}
	current=rk_branch_rate(hw,parent_rate);
	return current==rate?0:ENOTSUP;
}

const clk_ops rk_branch_ops={
	.enable=rk_branch_enable,
	.disable=rk_branch_disable,
	.is_enabled=rk_branch_is_enabled,
	.recalc_rate=rk_branch_rate,
	.round_rate=rk_branch_round,
	.set_rate=rk_branch_set_rate,
	.get_parent=rk_get_parent,
	.set_parent=rk_branch_set_parent,
};
