/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "controller.h"

#define RK_CPU_TRANSITION_MAX_REGS \
	(ROCKCHIP_CPUCLK_NUM_DIVIDERS*3+ROCKCHIP_CPUCLK_MAX_CORES+1)

typedef struct rk_cpu_saved_reg{
	uint32_t offset;
	uint32_t value;
	uint32_t mask;
}rk_cpu_saved_reg;

typedef struct rk_cpu_transition{
	rk_cpu_saved_reg regs[RK_CPU_TRANSITION_MAX_REGS];
	unsigned count;
}rk_cpu_transition;

static const struct rockchip_cpuclk_rate_table*rk_cpu_find_rate(
	rk_clock*c,uint64_t rate,bool round
){
	unsigned i;
	for(i=0;i<c->cpu->rate_count;i++){
		if(c->cpu->rates[i].prate==rate)return &c->cpu->rates[i];
		if(round&&rate>=c->cpu->rates[i].prate)return &c->cpu->rates[i];
	}
	return round&&c->cpu->rate_count?
		&c->cpu->rates[c->cpu->rate_count-1]:NULL;
}

static uint64_t rk_cpu_rate(clk_hw*hw,uint64_t parent_rate){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_cpuclk_reg_data*d;
	uint32_t div;
	if(unlikely(!c||c->kind!=RK_CLOCK_CPU||(d=c->cpu->reg_data)==NULL))
		return 0;
	div=rk_field_read(c->cru,false,(uint32_t)d->core_reg[0],
		d->div_core_shift[0],
		(unsigned)__builtin_ctz(d->div_core_mask[0]+1U));
	return parent_rate/(div+1);
}

static int64_t rk_cpu_round(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_cpuclk_rate_table*entry;
	(void)parent_rate;
	if(unlikely(!c||c->kind!=RK_CLOCK_CPU||!rate))return -EINVAL;
	entry=rk_cpu_find_rate(c,rate,true);
	return entry?(int64_t)entry->prate:-EINVAL;
}

static void rk_cpu_write_table(
	rk_clock*c,const struct rockchip_cpuclk_clksel*table,bool stop_at_zero
){
	unsigned i;
	for(i=0;i<ROCKCHIP_CPUCLK_NUM_DIVIDERS;i++){
		if(!table[i].reg){
			if(stop_at_zero)break;
				continue;
			}
			if(rk_offset_valid(c->cru,(uint32_t)table[i].reg))
				mmio_write32(
					(void*)(c->cru->base+(uint32_t)table[i].reg),
					table[i].val
				);
	}
}

static void rk_cpu_select(rk_clock*c,unsigned selection){
	const struct rockchip_cpuclk_reg_data*d=c->cpu->reg_data;
	uint32_t offset=(uint32_t)(d->mux_core_reg?:d->core_reg[0]);
	if(rk_offset_valid(c->cru,offset))
		mmio_write32(
			(void*)(c->cru->base+offset),
			HIWORD_UPDATE(selection,d->mux_core_mask,d->mux_core_shift)
		);
}

static void rk_cpu_clear_core_dividers(rk_clock*c){
	const struct rockchip_cpuclk_reg_data*d=c->cpu->reg_data;
	unsigned i;
	for(i=0;i<(unsigned)d->num_cores;i++){
		uint32_t offset=(uint32_t)d->core_reg[i];
		if(rk_offset_valid(c->cru,offset))
			mmio_write32((void*)(c->cru->base+offset),HIWORD_UPDATE(0,d->div_core_mask[i],d->div_core_shift[i]));
	}
}

static int rk_cpu_save_reg(
	rk_clock*c,rk_cpu_transition*transition,uint32_t offset,uint32_t mask
){
	unsigned i;
	int r;
	if(unlikely(!mask||mask&0xffff0000U||!rk_offset_valid(c->cru,offset)))
		return ERANGE;
	for(i=0;i<transition->count;i++)if(transition->regs[i].offset==offset){
		transition->regs[i].mask|=mask;
		return 0;
	}
	if(unlikely(transition->count>=ARRAY_SIZE(transition->regs)))return EOVERFLOW;
	i=transition->count++;
	transition->regs[i].offset=offset,transition->regs[i].mask=mask;
	r=rk_read(c->cru,false,offset,&transition->regs[i].value);
	return r;
}

static int rk_cpu_save_table(
	rk_clock*c,rk_cpu_transition*transition,
	const struct rockchip_cpuclk_clksel*table,bool stop_at_zero
){
	unsigned i;
	int r;
	for(i=0;i<ROCKCHIP_CPUCLK_NUM_DIVIDERS;i++){
		uint32_t mask;
		if(!table[i].reg){
			if(stop_at_zero)break;
			continue;
		}
		if(unlikely(table[i].reg<0))return ERANGE;
		mask=table[i].val>>16;
		if((r=rk_cpu_save_reg(c,transition,(uint32_t)table[i].reg,mask))!=0)
			return r;
	}
	return 0;
}

static int rk_cpu_capture(
	rk_clock*c,const struct rockchip_cpuclk_rate_table*entry,
	rk_cpu_transition*transition
){
	const struct rockchip_cpuclk_reg_data*d=c->cpu->reg_data;
	unsigned i;
	int r;
	*transition=(rk_cpu_transition){0};
	if((r=rk_cpu_save_table(c,transition,entry->pre_muxs,true))!=0)return r;
	if((r=rk_cpu_save_table(c,transition,entry->divs,false))!=0)return r;
	if((r=rk_cpu_save_table(c,transition,entry->post_muxs,true))!=0)return r;
	for(i=0;i<(unsigned)d->num_cores;i++){
		uint32_t mask;
		if(unlikely(d->core_reg[i]<0||d->div_core_shift[i]>=16))return ERANGE;
		mask=d->div_core_mask[i]<<d->div_core_shift[i];
		if((r=rk_cpu_save_reg(c,transition,(uint32_t)d->core_reg[i],mask))!=0)
			return r;
	}
	if(unlikely(d->mux_core_shift>=16))return ERANGE;
	return rk_cpu_save_reg(c,transition,(uint32_t)(d->mux_core_reg?:d->core_reg[0]),d->mux_core_mask<<d->mux_core_shift);
}

static int rk_cpu_restore(rk_clock*c,const rk_cpu_transition*transition){
	unsigned i=transition->count;
	int r=0;
	while(i--){
		const rk_cpu_saved_reg*reg=&transition->regs[i];
		int wr=rk_write(c->cru,reg->offset,(reg->value&reg->mask)|(reg->mask<<16));
		if(!r)r=wr;
	}
	return r;
}

static int rk_cpu_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	rk_clock*c=hw?hw->private:NULL;
	const struct rockchip_cpuclk_rate_table*entry;
	const struct rockchip_cpuclk_reg_data*d;
	clk_hw*main_hw,*alt_hw;
	clk main={0},alt={0};
	rk_cpu_transition transition;
	uint64_t old_rate,alt_rate;
	unsigned i;
	int r,rollback;
	if(unlikely(!c||c->kind!=RK_CLOCK_CPU||!rate))return EINVAL;
	if(!(entry=rk_cpu_find_rate(c,rate,false)))return EINVAL;
	if((r=mutex_lock(&c->rate_lock))!=0)return r;
	d=c->cpu->reg_data;
	main_hw=rk_resolve_parent(c,d->mux_core_main);
	alt_hw=rk_resolve_parent(c,d->mux_core_alt);
	if(!main_hw||!alt_hw){
		r=EPROBE_DEFER;
		goto out;
	}
	main.hw=main_hw,main.consumer=c->cru->dev;
	alt.hw=alt_hw,alt.consumer=c->cru->dev;
	old_rate=rk_cpu_rate(hw,parent_rate);
	alt_rate=clk_get_rate(&alt);
	if(unlikely(!old_rate||!alt_rate)){
		r=EIO;
		goto out;
	}
	spinlock_lock(&c->cru->lock);
	if((r=rk_cpu_capture(c,entry,&transition))!=0){
		spinlock_unlock(&c->cru->lock);
		goto out;
	}
	if(alt_rate>old_rate&&old_rate){
		uint64_t div=(alt_rate+old_rate-1)/old_rate-1;
			for(i=0;i<(unsigned)d->num_cores;i++){
				if(div>d->div_core_mask[i])div=d->div_core_mask[i];
				mmio_write32(
					(void*)(c->cru->base+(uint32_t)d->core_reg[i]),
					HIWORD_UPDATE(div,d->div_core_mask[i],d->div_core_shift[i])
				);
		}
	}
	rk_cpu_write_table(c,entry->pre_muxs,true);
	rk_cpu_select(c,d->mux_core_alt);
	spinlock_unlock(&c->cru->lock);
	r=clk_set_rate(&main,rate);
	spinlock_lock(&c->cru->lock);
	if(r){
		rollback=rk_cpu_restore(c,&transition);
		if(rollback)dev_err(c->cru->dev,"failed to restore CPU clock %s after error %d: %d",c->hw.name,r,rollback);
	}else{
		if(old_rate<rate)rk_cpu_write_table(c,entry->divs,false);
		rk_cpu_select(c,d->mux_core_main);
		rk_cpu_write_table(c,entry->post_muxs,true);
		rk_cpu_clear_core_dividers(c);
		if(old_rate>rate)rk_cpu_write_table(c,entry->divs,false);
	}
	spinlock_unlock(&c->cru->lock);
out:
	mutex_unlock(&c->rate_lock);
	return r;
}

const clk_ops rk_cpu_ops={
	.recalc_rate=rk_cpu_rate,
	.round_rate=rk_cpu_round,
	.set_rate=rk_cpu_set_rate,
	.get_parent=rk_get_parent,
};
