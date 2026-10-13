/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Generic clocks
 *
 */

#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>

static uint64_t fixed_rate_recalc(clk_hw*hw,uint64_t parent_rate){
	(void)parent_rate;
	return ((clk_fixed_rate*)hw)->rate;
}
static const clk_ops fixed_rate_ops={.recalc_rate=fixed_rate_recalc};

clk_hw*clk_fixed_rate_init(clk_fixed_rate*fixed,const char*name,uint64_t rate){
	if(unlikely(!fixed||!name)){
		SETERR(EINVAL);
		return NULL;
	}
	*fixed=(clk_fixed_rate){0};
	fixed->hw.name=name;
	fixed->hw.ops=&fixed_rate_ops;
	fixed->rate=rate;
	return &fixed->hw;
}

static uint64_t fixed_factor_recalc(clk_hw*hw,uint64_t parent_rate){
	clk_fixed_factor*factor=(clk_fixed_factor*)hw;
	return factor->div?parent_rate*factor->mult/factor->div:0;
}
static int64_t fixed_factor_round(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	clk_fixed_factor*factor=(clk_fixed_factor*)hw;
	if(!factor->mult||!factor->div)return -EINVAL;
	*parent_rate=rate*factor->div/factor->mult;
	return (int64_t)(*parent_rate*factor->mult/factor->div);
}
static const clk_ops fixed_factor_ops={
	.recalc_rate=fixed_factor_recalc,
	.round_rate=fixed_factor_round,
};

clk_hw*clk_fixed_factor_init(clk_fixed_factor*factor,const char*name,clk_hw*parent,uint32_t mult,uint32_t div,unsigned flags){
	if(unlikely(!factor||!name||!parent||!mult||!div)){
		SETERR(EINVAL);
		return NULL;
	}
	*factor=(clk_fixed_factor){0};
	factor->hw.name=name;
	factor->hw.ops=&fixed_factor_ops;
	factor->hw.parent_storage=parent;
	factor->hw.parents=&factor->hw.parent_storage;
	factor->hw.num_parents=1;
	factor->hw.flags=flags;
	factor->mult=mult;
	factor->div=div;
	return &factor->hw;
}

static bool gate_state(clk_gate*gate){
	bool set=(*gate->reg&BIT(gate->bit))!=0;
	return gate->hw.flags&CLK_GATE_SET_TO_DISABLE?!set:set;
}
static int gate_enable(clk_hw*hw){
	clk_gate*gate=(clk_gate*)hw;
	if(hw->flags&CLK_GATE_SET_TO_DISABLE)*gate->reg&=~BIT(gate->bit);
	else *gate->reg|=BIT(gate->bit);
	return 0;
}
static void gate_disable(clk_hw*hw){
	clk_gate*gate=(clk_gate*)hw;
	if(hw->flags&CLK_GATE_SET_TO_DISABLE)*gate->reg|=BIT(gate->bit);
	else *gate->reg&=~BIT(gate->bit);
}
static int gate_enabled(clk_hw*hw){
	return gate_state((clk_gate*)hw);
}
static uint64_t passthrough_rate(clk_hw*hw,uint64_t parent_rate){
	(void)hw;
	return parent_rate;
}
static const clk_ops gate_ops={
	.enable=gate_enable,
	.disable=gate_disable,
	.is_enabled=gate_enabled,
	.recalc_rate=passthrough_rate,
};

clk_hw*clk_gate_init(clk_gate*gate,const char*name,clk_hw*parent,volatile uint32_t*reg,uint8_t bit,unsigned flags){
	if(unlikely(!gate||!name||!parent||!reg||bit>=32)){
		SETERR(EINVAL);
		return NULL;
	}
	*gate=(clk_gate){0};
	gate->hw.name=name;
	gate->hw.ops=&gate_ops;
	gate->hw.parent_storage=parent;
	gate->hw.parents=&gate->hw.parent_storage;
	gate->hw.num_parents=1;
	gate->hw.flags=flags;
	gate->reg=reg;
	gate->bit=bit;
	return &gate->hw;
}

static uint32_t field_mask(unsigned width){
	return width>=32?UINT32_MAX:(uint32_t)BITMASK(width);
}
static uint32_t divider_value(clk_divider*divider){
	return (*divider->reg>>divider->shift)&field_mask(divider->width);
}
static uint64_t divider_rate(clk_hw*hw,uint64_t parent_rate){
	clk_divider*divider=(clk_divider*)hw;
	uint32_t value=divider_value(divider),div;
	if(hw->flags&CLK_DIVIDER_POWER_OF_TWO)div=(uint32_t)BIT(value);
	else if(hw->flags&CLK_DIVIDER_ONE_BASED)div=value?:1;
	else div=value+1;
	return parent_rate/div;
}
static uint64_t rate_diff(uint64_t a,uint64_t b){
	return a>b?a-b:b-a;
}
static int64_t divider_round(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	clk_divider*divider=(clk_divider*)hw;
	uint64_t max=field_mask(divider->width),best=0,d;
	if(!rate)return -EINVAL;
	for(d=1;d<=max+1;d++){
		uint64_t candidate=*parent_rate/d;
		if(!best||rate_diff(candidate,rate)<rate_diff(best,rate))best=candidate;
	}
	return (int64_t)best;
}
static int divider_set(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	clk_divider*divider=(clk_divider*)hw;
	uint64_t div,value,max=field_mask(divider->width);
	uint32_t mask=field_mask(divider->width)<<divider->shift;
	if(!rate||!parent_rate)return EINVAL;
	div=(parent_rate+rate/2)/rate;
	if(hw->flags&CLK_DIVIDER_POWER_OF_TWO){
		for(value=0;value<=max&&BIT(value)<div;value++);
	}else if(hw->flags&CLK_DIVIDER_ONE_BASED)value=div;
	else value=div-1;
	if(value>max)return ERANGE;
	*divider->reg=(*divider->reg&~mask)|((uint32_t)value<<divider->shift);
	return 0;
}
static const clk_ops divider_ops={
	.recalc_rate=divider_rate,
	.round_rate=divider_round,
	.set_rate=divider_set,
};

clk_hw*clk_divider_init(clk_divider*divider,const char*name,clk_hw*parent,volatile uint32_t*reg,uint8_t shift,uint8_t width,unsigned flags){
	if(unlikely(!divider||!name||!parent||!reg||!width||shift+width>32)){
		SETERR(EINVAL);
		return NULL;
	}
	*divider=(clk_divider){0};
	divider->hw.name=name;
	divider->hw.ops=&divider_ops;
	divider->hw.parent_storage=parent;
	divider->hw.parents=&divider->hw.parent_storage;
	divider->hw.num_parents=1;
	divider->hw.flags=flags;
	divider->reg=reg;
	divider->shift=shift;
	divider->width=width;
	return &divider->hw;
}

static unsigned mux_parent(clk_hw*hw){
	clk_mux*mux=(clk_mux*)hw;
	return (*mux->reg>>mux->shift)&field_mask(mux->width);
}
static int mux_set_parent(clk_hw*hw,unsigned index){
	clk_mux*mux=(clk_mux*)hw;
	uint32_t mask=field_mask(mux->width)<<mux->shift;
	if(index>=hw->num_parents||index>field_mask(mux->width))return EINVAL;
	*mux->reg=(*mux->reg&~mask)|(index<<mux->shift);
	return 0;
}
static const clk_ops mux_ops={
	.recalc_rate=passthrough_rate,
	.get_parent=mux_parent,
	.set_parent=mux_set_parent,
};

clk_hw*clk_mux_init(clk_mux*mux,const char*name,clk_hw**parents,unsigned num_parents,volatile uint32_t*reg,uint8_t shift,uint8_t width,unsigned flags){
	if(unlikely(!mux||!name||!parents||!num_parents||!reg||!width||shift+width>32)){
		SETERR(EINVAL);
		return NULL;
	}
	*mux=(clk_mux){0};
	mux->hw.name=name;
	mux->hw.ops=&mux_ops;
	mux->hw.parents=parents;
	mux->hw.num_parents=num_parents;
	mux->hw.flags=flags;
	mux->reg=reg;
	mux->shift=shift;
	mux->width=width;
	return &mux->hw;
}
