/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Common Allwinner CCU clock/reset implementation, based on Linux sunxi-ng.
 */

#define TAG "sunxi-ccu"
#include "../ccu.h"
#include<stdlib.h>
#include<kernel/core/kernel.h>

static uint32_t ccu_mask(unsigned width,unsigned shift){
	if(!width)return 0;
	return ((UINT32_C(1)<<width)-1)<<shift;
}

static uint32_t ccu_read(sunxi_ccu_data*d,unsigned reg){
	return mmio_read32((void*)(d->base+reg));
}

static void ccu_write(sunxi_ccu_data*d,unsigned reg,uint32_t value){
	mmio_write32((void*)(d->base+reg),value);
}

static uint64_t ccu_mul_div(uint64_t value,uint64_t mult,uint64_t div){
	uint64_t quotient,remainder;
	if(!div)return 0;
	quotient=value/div,remainder=value%div;
	if(mult&&quotient>UINT64_MAX/mult)return UINT64_MAX;
	return quotient*mult+(remainder*mult)/div;
}

static unsigned ccu_field_raw(uint32_t value,const sunxi_ccu_field*field){
	if(!field->width)return 0;
	return (value>>field->shift)&((1U<<field->width)-1);
}

static unsigned ccu_factor(uint32_t value,const sunxi_ccu_field*field){
	unsigned factor;
	if(!field->width)return 1;
	factor=ccu_field_raw(value,field)+field->offset;
	return factor?:1;
}

static unsigned ccu_factor_min(const sunxi_ccu_field*field){
	return field->width?(field->min?:1):1;
}

static unsigned ccu_factor_max(const sunxi_ccu_field*field){
	if(!field->width)return 1;
	return field->max?:((1U<<field->width)-1+field->offset);
}

static unsigned ccu_parent_raw(const sunxi_ccu_clock_desc*desc,unsigned index){
	if(index>=desc->parent_count)return 0;
	return desc->mux_values[index]?:index;
}

static unsigned ccu_clock_get_parent(clk_hw*hw){
	sunxi_ccu_clock*c=hw?hw->private:NULL;
	const sunxi_ccu_clock_desc*desc;
	unsigned raw,i;
	if(!c||!(desc=c->desc)||desc->parent_count<=1||!desc->mux_width)return 0;
	raw=(ccu_read(c->data,desc->reg)>>desc->mux_shift)&
		((1U<<desc->mux_width)-1);
	for(i=0;i<desc->parent_count;i++)if(ccu_parent_raw(desc,i)==raw)return i;
	return 0;
}

static int ccu_clock_set_parent(clk_hw*hw,unsigned index){
	sunxi_ccu_clock*c=hw?hw->private:NULL;
	const sunxi_ccu_clock_desc*desc;
	uint32_t value,mask;
	if(unlikely(!c||!(desc=c->desc)||index>=desc->parent_count||!desc->mux_width))RET(EINVAL);
	mask=ccu_mask(desc->mux_width,desc->mux_shift);
	spinlock_lock(&c->data->lock);
	value=ccu_read(c->data,desc->reg)&~mask;
	value|=(ccu_parent_raw(desc,index)<<desc->mux_shift)&mask;
	ccu_write(c->data,desc->reg,value);
	spinlock_unlock(&c->data->lock);
	return 0;
}

int ccu_clock_enable(clk_hw*hw){
	sunxi_ccu_clock*c=hw?hw->private:NULL;
	const sunxi_ccu_clock_desc*desc;
	uint32_t value;
	if(unlikely(!c||!(desc=c->desc)))RET(EINVAL);
	if(!desc->gate)return 0;
	spinlock_lock(&c->data->lock);
	value=ccu_read(c->data,desc->reg);
	ccu_write(c->data,desc->reg,value|desc->gate);
	spinlock_unlock(&c->data->lock);
	return 0;
}

static void ccu_clock_disable(clk_hw*hw){
	sunxi_ccu_clock*c=hw?hw->private:NULL;
	const sunxi_ccu_clock_desc*desc;
	uint32_t value;
	if(!c||!(desc=c->desc)||!desc->gate||(desc->flags&SUNXI_CCU_CRITICAL))return;
	spinlock_lock(&c->data->lock);
	value=ccu_read(c->data,desc->reg);
	ccu_write(c->data,desc->reg,value&~desc->gate);
	spinlock_unlock(&c->data->lock);
}

static int ccu_clock_is_enabled(clk_hw*hw){
	sunxi_ccu_clock*c=hw?hw->private:NULL;
	const sunxi_ccu_clock_desc*desc;
	if(unlikely(!c||!(desc=c->desc)))RET(EINVAL);
	return !desc->gate||
		(ccu_read(c->data,desc->reg)&desc->gate)==desc->gate;
}

static uint64_t ccu_pll_rate(
	const sunxi_ccu_clock_desc*desc,uint32_t value,
	uint64_t parent_rate
){
	uint64_t n=1,k=1,m=1,p=1,rate;
	if(desc->flags&SUNXI_CCU_VIDEO_FRAC){
		if(value&BIT(24))return value&BIT(25)?297000000ULL:270000000ULL;
	}
	n=ccu_factor(value,&desc->n);
	if(desc->kind==SUNXI_CCU_PLL_NK||desc->kind==SUNXI_CCU_PLL_NKMP)
		k=ccu_factor(value,&desc->k);
	if(desc->kind==SUNXI_CCU_PLL_NM||desc->kind==SUNXI_CCU_PLL_NKMP)
		m=ccu_factor(value,&desc->m);
	if(desc->kind==SUNXI_CCU_PLL_NKMP)
		p=UINT64_C(1)<<ccu_field_raw(value,&desc->p);
	rate=ccu_mul_div(parent_rate,n*k,m*p);
	return rate/(desc->fixed_post_div?:1);
}

static unsigned ccu_divisor(const sunxi_ccu_clock_desc*desc,uint32_t value){
	unsigned raw,div=1;
	if(desc->m.width){
		raw=ccu_field_raw(value,&desc->m);
		if(desc->flags&SUNXI_CCU_DIV_THS_TABLE)
			div=raw==3?6:1U<<raw;
		else if(desc->flags&SUNXI_CCU_DIV_APB_TABLE)
			div=raw<2?2:1U<<raw;
		else if(desc->flags&SUNXI_CCU_M_POWER_OF_TWO)div=1U<<raw;
		else div=raw+(desc->m.offset?:1);
	}
	if(desc->p.width)div*=1U<<ccu_field_raw(value,&desc->p);
	return div*(desc->fixed_post_div?:1);
}

static uint64_t ccu_adjust_parent_rate(sunxi_ccu_clock*c,uint64_t rate){
	const sunxi_ccu_clock_desc*desc=c->desc;
	unsigned parent=ccu_clock_get_parent(&c->hw);
	rate/=desc->parent_divs[parent]?:1;
	if(desc->prediv.width&&parent==desc->prediv_parent)
		rate/=ccu_factor(ccu_read(c->data,desc->reg),&desc->prediv);
	else if((desc->flags&SUNXI_CCU_AHB_PREDIV)&&parent==3)
		rate/=(((ccu_read(c->data,desc->reg)>>6)&3)+1);
	return rate;
}

static uint64_t ccu_clock_rate(clk_hw*hw,uint64_t parent_rate){
	sunxi_ccu_clock*c=hw?hw->private:NULL;
	const sunxi_ccu_clock_desc*desc;
	uint32_t value;
	if(!c||!(desc=c->desc))return 0;
	if(desc->kind==SUNXI_CCU_FIXED_FACTOR)
		return ccu_mul_div(parent_rate,desc->fixed_mult?:1,desc->fixed_div?:1);
	value=ccu_read(c->data,desc->reg);
	if(desc->kind==SUNXI_CCU_PLL_NK||desc->kind==SUNXI_CCU_PLL_NM||desc->kind==SUNXI_CCU_PLL_NKMP)
		return ccu_pll_rate(desc,value,parent_rate);
	parent_rate=ccu_adjust_parent_rate(c,parent_rate);
	if(desc->kind==SUNXI_CCU_DIV||desc->kind==SUNXI_CCU_MP)
		return parent_rate/ccu_divisor(desc,value);
	return parent_rate;
}

typedef struct ccu_rate_config{
	uint64_t rate;
	unsigned n;
	unsigned k;
	unsigned m;
	unsigned p;
}ccu_rate_config;

static void ccu_rate_consider(
	ccu_rate_config*best,uint64_t wanted,uint64_t rate,
	unsigned n,unsigned k,unsigned m,unsigned p
){
	bool better;
	if(!rate)return;
	better=!best->rate||(rate<=wanted&&(best->rate>wanted||rate>best->rate))||(rate>wanted&&best->rate>wanted&&rate<best->rate);
	if(better)*best=(ccu_rate_config){rate,n,k,m,p};
}

static ccu_rate_config ccu_pll_find(
	const sunxi_ccu_clock_desc*desc,
	uint64_t wanted,uint64_t parent_rate
){
	ccu_rate_config best={0};
	unsigned n,k,m,p,nmax,kmax,mmax,pmax;
	uint64_t rate;
	nmax=ccu_factor_max(&desc->n),kmax=ccu_factor_max(&desc->k);
	mmax=ccu_factor_max(&desc->m),pmax=ccu_factor_max(&desc->p);
	for(n=ccu_factor_min(&desc->n);n<=nmax;n++)
		for(k=ccu_factor_min(&desc->k);k<=kmax;k++)
			for(m=ccu_factor_min(&desc->m);m<=mmax;m++)
				for(p=1;p<=pmax;p<<=1){
					rate=ccu_mul_div(parent_rate,(uint64_t)n*k,(uint64_t)m*p*(desc->fixed_post_div?:1));
					if(desc->min_rate&&rate<desc->min_rate)continue;
					if(desc->max_rate&&rate>desc->max_rate)continue;
					ccu_rate_consider(&best,wanted,rate,n,k,m,p);
				}
	return best;
}

static ccu_rate_config ccu_div_find(
	const sunxi_ccu_clock_desc*desc,
	uint64_t wanted,uint64_t parent_rate
){
	ccu_rate_config best={0};
	unsigned m,p,mmax,pmax,div;
	mmax=desc->m.width?(1U<<desc->m.width):1;
	pmax=desc->p.width?(1U<<desc->p.width):1;
	for(m=0;m<mmax;m++)for(p=0;p<pmax;p++){
		if(desc->flags&SUNXI_CCU_DIV_APB_TABLE){
			div=m<2?2:1U<<m;
		}else if(desc->flags&SUNXI_CCU_DIV_THS_TABLE){
			div=m==3?6:1U<<m;
		}else if(desc->flags&SUNXI_CCU_M_POWER_OF_TWO)div=1U<<m;
		else div=m+(desc->m.offset?:1);
		ccu_rate_consider(&best,wanted,parent_rate/div/(1U<<p)/(desc->fixed_post_div?:1),1,1,m,p);
	}
	return best;
}

static int64_t ccu_clock_round_rate(
	clk_hw*hw,uint64_t rate,
	uint64_t*parent_rate
){
	sunxi_ccu_clock*c=hw?hw->private:NULL;
	const sunxi_ccu_clock_desc*desc;
	ccu_rate_config best;
	if(unlikely(!c||!(desc=c->desc)||!parent_rate))return -EINVAL;
	if(desc->kind==SUNXI_CCU_FIXED_FACTOR){
		if(desc->flags&SUNXI_CCU_SET_RATE_PARENT){
			*parent_rate=ccu_mul_div(rate,desc->fixed_div?:1,desc->fixed_mult?:1);
			return (int64_t)rate;
		}
		return (int64_t)ccu_mul_div(*parent_rate,desc->fixed_mult?:1,desc->fixed_div?:1);
	}
	if(desc->kind==SUNXI_CCU_MUX&&(desc->flags&SUNXI_CCU_SET_RATE_PARENT)){
		unsigned parent=ccu_clock_get_parent(hw);
		*parent_rate=rate*(desc->parent_divs[parent]?:1);
		return (int64_t)rate;
	}
	if((desc->kind==SUNXI_CCU_DIV||desc->kind==SUNXI_CCU_MP)&&(desc->flags&SUNXI_CCU_SET_RATE_PARENT)){
		uint32_t value=ccu_read(c->data,desc->reg);
		unsigned parent=ccu_clock_get_parent(hw);
		uint64_t divisor=ccu_divisor(desc,value);
		divisor*=desc->parent_divs[parent]?:1;
		if(desc->prediv.width&&parent==desc->prediv_parent)
			divisor*=ccu_factor(value,&desc->prediv);
		else if((desc->flags&SUNXI_CCU_AHB_PREDIV)&&parent==3)
			divisor*=((value>>6)&3)+1;
		if(divisor&&rate<=UINT64_MAX/divisor)*parent_rate=rate*divisor;
		else return -ERANGE;
		return (int64_t)rate;
	}
	if(desc->kind==SUNXI_CCU_PLL_NK||desc->kind==SUNXI_CCU_PLL_NM||desc->kind==SUNXI_CCU_PLL_NKMP){
		if((desc->flags&SUNXI_CCU_VIDEO_FRAC)&&(rate==270000000ULL||rate==297000000ULL))return (int64_t)rate;
		best=ccu_pll_find(desc,rate,*parent_rate);
	}else if(desc->kind==SUNXI_CCU_DIV||desc->kind==SUNXI_CCU_MP)
		best=ccu_div_find(desc,rate,ccu_adjust_parent_rate(c,*parent_rate));
	else return (int64_t)ccu_clock_rate(hw,*parent_rate);
	return best.rate?(int64_t)best.rate:-ERANGE;
}

static unsigned ccu_log2(unsigned value){
	unsigned result=0;
	while(value>1)value>>=1,result++;
	return result;
}

static int ccu_clock_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	sunxi_ccu_clock*c=hw?hw->private:NULL;
	const sunxi_ccu_clock_desc*desc;
	ccu_rate_config best;
	uint32_t value,mask=0;
	bool pll,ungate=false,cycle_gate=false,locked=false;
	sunxi_ccu_clock*switch_mux=NULL;
	unsigned old_parent=0,clock_id;
	int switch_ret;
	if(unlikely(!c||!(desc=c->desc)||!rate))RET(EINVAL);
	if((desc->flags&SUNXI_CCU_VIDEO_FRAC)&&(rate==270000000ULL||rate==297000000ULL)){
		spinlock_lock(&c->data->lock);
		value=ccu_read(c->data,desc->reg);
		ungate=desc->gate&&(value&desc->gate)!=desc->gate;
		value|=desc->gate|BIT(24);
		value&=~ccu_mask(desc->m.width,desc->m.shift);
		if(rate==297000000ULL)value|=BIT(25);else value&=~BIT(25);
		ccu_write(c->data,desc->reg,value);
		spinlock_unlock(&c->data->lock);
		for(unsigned i=0;i<100000;i++)
			if(ccu_read(c->data,desc->reg)&BIT(28)){
				locked=true;
				break;
			}
		if(ungate){
			spinlock_lock(&c->data->lock);
			value=ccu_read(c->data,desc->reg);
			ccu_write(c->data,desc->reg,value&~desc->gate);
			spinlock_unlock(&c->data->lock);
		}
		return locked?0:ETIMEDOUT;
	}
	if(desc->kind==SUNXI_CCU_PLL_NK||desc->kind==SUNXI_CCU_PLL_NM||desc->kind==SUNXI_CCU_PLL_NKMP)best=ccu_pll_find(desc,rate,parent_rate);
	else if(desc->kind==SUNXI_CCU_DIV||desc->kind==SUNXI_CCU_MP)
		best=ccu_div_find(desc,rate,ccu_adjust_parent_rate(c,parent_rate));
	else return ccu_clock_rate(hw,parent_rate)==rate?0:ENOTSUP;
	if(!best.rate)RET(ERANGE);
	pll=desc->kind==SUNXI_CCU_PLL_NK||desc->kind==SUNXI_CCU_PLL_NM||
		desc->kind==SUNXI_CCU_PLL_NKMP;
	clock_id=(unsigned)(c-c->data->clocks);
	for(unsigned i=0;pll&&i<c->data->soc->rate_switch_count;i++){
		const sunxi_ccu_rate_switch*sw=&c->data->soc->rate_switches[i];
		if(sw->clock_id!=clock_id||sw->mux_id>=c->data->soc->clock_count)
			continue;
		switch_mux=&c->data->clocks[sw->mux_id];
		old_parent=ccu_clock_get_parent(&switch_mux->hw);
		if(
			old_parent>=switch_mux->desc->parent_count||switch_mux->parents[old_parent]!=hw||
			sw->safe_parent>=switch_mux->desc->parent_count
		)
			switch_mux=NULL;
		else if((switch_ret=ccu_clock_set_parent(&switch_mux->hw,sw->safe_parent))!=0)return switch_ret;
		else usleep(1);
		break;
	}
	spinlock_lock(&c->data->lock);
	value=ccu_read(c->data,desc->reg);
	if(pll&&(desc->flags&SUNXI_CCU_PLL_GATE_RELOCK)&&desc->gate&&(value&desc->gate)==desc->gate){
		ccu_write(c->data,desc->reg,value&~desc->gate);
		cycle_gate=true,value&=~desc->gate;
	}
	if(pll&&desc->gate&&(value&desc->gate)!=desc->gate){
		value|=desc->gate;
		ungate=!cycle_gate;
	}
	if(desc->flags&SUNXI_CCU_VIDEO_FRAC)value&=~BIT(24);
	if(desc->kind==SUNXI_CCU_PLL_NK||desc->kind==SUNXI_CCU_PLL_NM||desc->kind==SUNXI_CCU_PLL_NKMP){
		mask|=ccu_mask(desc->n.width,desc->n.shift);
		mask|=ccu_mask(desc->k.width,desc->k.shift);
		mask|=ccu_mask(desc->m.width,desc->m.shift);
		mask|=ccu_mask(desc->p.width,desc->p.shift);
		value&=~mask;
		if(desc->n.width)value|=(best.n-desc->n.offset)<<desc->n.shift;
		if(desc->k.width)value|=(best.k-desc->k.offset)<<desc->k.shift;
		if(desc->m.width)value|=(best.m-desc->m.offset)<<desc->m.shift;
		if(desc->p.width)value|=ccu_log2(best.p)<<desc->p.shift;
	}else{
		mask=ccu_mask(desc->m.width,desc->m.shift)|
			ccu_mask(desc->p.width,desc->p.shift);
		value&=~mask;
		if(desc->m.width)value|=best.m<<desc->m.shift;
		if(desc->p.width)value|=best.p<<desc->p.shift;
	}
	ccu_write(c->data,desc->reg,value);
	if(cycle_gate){
		value|=desc->gate;
		ccu_write(c->data,desc->reg,value);
	}
	if(pll&&desc->relock){
		ccu_write(c->data,desc->reg,value&~desc->relock);
		ccu_write(c->data,desc->reg,value|desc->relock);
	}
	spinlock_unlock(&c->data->lock);
	if(pll)for(unsigned i=0;i<100000;i++)
		if(ccu_read(c->data,desc->reg)&BIT(28)){
			locked=true;
			break;
		}
	if(ungate){
		spinlock_lock(&c->data->lock);
		value=ccu_read(c->data,desc->reg);
		ccu_write(c->data,desc->reg,value&~desc->gate);
		spinlock_unlock(&c->data->lock);
	}
	if(switch_mux&&locked){
		(void)ccu_clock_set_parent(&switch_mux->hw,old_parent);
		usleep(1);
	}
	return pll&&!locked?ETIMEDOUT:0;
}

const clk_ops ccu_clock_ops={
	.enable=ccu_clock_enable,
	.disable=ccu_clock_disable,
	.is_enabled=ccu_clock_is_enabled,
	.recalc_rate=ccu_clock_rate,
	.round_rate=ccu_clock_round_rate,
	.set_rate=ccu_clock_set_rate,
	.get_phase=sunxi_ccu_clock_get_phase,
	.set_phase=sunxi_ccu_clock_set_phase,
	.get_parent=ccu_clock_get_parent,
	.set_parent=ccu_clock_set_parent,
};

static int ccu_reset_update(reset_controller*controller,uint32_t id,bool assert){
	sunxi_ccu_data*d=controller?controller->private:NULL;
	const sunxi_ccu_reset_desc*desc;
	uint32_t value;
	if(unlikely(!d||id>=d->soc->reset_count||!(desc=&d->soc->resets[id])->valid))RET(EINVAL);
	spinlock_lock(&d->lock);
	value=ccu_read(d,desc->reg);
	if(assert)value&=~BIT(desc->bit);else value|=BIT(desc->bit);
	ccu_write(d,desc->reg,value);
	spinlock_unlock(&d->lock);
	return 0;
}

static int ccu_reset_assert(reset_controller*c,uint32_t id){
	return ccu_reset_update(c,id,true);
}

static int ccu_reset_deassert(reset_controller*c,uint32_t id){
	return ccu_reset_update(c,id,false);
}

static int ccu_reset_status(reset_controller*controller,uint32_t id){
	sunxi_ccu_data*d=controller?controller->private:NULL;
	const sunxi_ccu_reset_desc*desc;
	if(unlikely(!d||id>=d->soc->reset_count||!(desc=&d->soc->resets[id])->valid))RET(EINVAL);
	return !(ccu_read(d,desc->reg)&BIT(desc->bit));
}

const reset_controller_ops ccu_reset_ops={
	.assert_reset=ccu_reset_assert,
	.deassert_reset=ccu_reset_deassert,
	.status=ccu_reset_status,
};

clk_hw*ccu_parent(sunxi_ccu_data*d,int id){
	unsigned ext;
	if(id>=0)return (unsigned)id<d->soc->clock_count?d->hws[id]:NULL;
	ext=(unsigned)(-id-1);
	return ext<d->soc->external_count&&d->externals[ext]?
		d->externals[ext]->hw:NULL;
}
