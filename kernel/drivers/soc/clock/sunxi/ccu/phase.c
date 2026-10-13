/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner MMC sample and output clock phase operations. */

#include "../ccu.h"

static int sunxi_ccu_phase_rates(sunxi_ccu_clock*clock,uint64_t*parent_rate,uint64_t*grandparent_rate){
	clk phase={.hw=&clock->hw};
	clk parent;
	clk grandparent;
	clk_hw*parent_hw=clk_get_parent(&phase);
	clk_hw*grandparent_hw;
	if(!parent_hw)return EINVAL;
	parent=(clk){.hw=parent_hw};
	grandparent_hw=clk_get_parent(&parent);
	if(!grandparent_hw)return EINVAL;
	grandparent=(clk){.hw=grandparent_hw};
	*parent_rate=clk_get_rate(&parent);
	*grandparent_rate=clk_get_rate(&grandparent);
	return *parent_rate&&*grandparent_rate?0:EINVAL;
}

static bool sunxi_ccu_phase_valid(const sunxi_ccu_clock_desc*desc){
	return desc&&desc->kind==SUNXI_CCU_PHASE&&desc->phase.width&&desc->phase.shift<32&&desc->phase.width<=32-desc->phase.shift;
}

int sunxi_ccu_clock_get_phase(clk_hw*hw){
	sunxi_ccu_clock*clock=hw?hw->private:NULL;
	const sunxi_ccu_clock_desc*desc;
	uint64_t parent_rate,grandparent_rate,parent_div,step;
	uint32_t value,delay;
	int r;
	if(unlikely(!clock||!(desc=clock->desc)||!sunxi_ccu_phase_valid(desc)))RET(ENOTSUP);
	value=mmio_read32((void*)(clock->data->base+desc->reg));
	delay=(value>>desc->phase.shift)&((UINT32_C(1)<<desc->phase.width)-1U);
	if(!delay)return 180;
	if((r=sunxi_ccu_phase_rates(clock,&parent_rate,&grandparent_rate))!=0)return r;
	parent_div=grandparent_rate/parent_rate;
	if(!parent_div)RET(EINVAL);
	step=(360U+parent_div/2U)/parent_div;
	if(!step)RET(ERANGE);
	return (int)(delay*step);
}

int sunxi_ccu_clock_set_phase(clk_hw*hw,int degrees){
	sunxi_ccu_clock*clock=hw?hw->private:NULL;
	const sunxi_ccu_clock_desc*desc;
	uint64_t parent_rate,grandparent_rate,parent_div,step,delay;
	uint32_t value,mask;
	int r;
	if(unlikely(!clock||!(desc=clock->desc)||!sunxi_ccu_phase_valid(desc)))RET(ENOTSUP);
	if(unlikely(degrees<0||degrees>=360))RET(EINVAL);
	if(degrees==180)delay=0;
	else{
		if((r=sunxi_ccu_phase_rates(clock,&parent_rate,&grandparent_rate))!=0)return r;
		parent_div=grandparent_rate/parent_rate;
		if(!parent_div)RET(EINVAL);
		step=(360U+parent_div/2U)/parent_div;
		if(!step)RET(ERANGE);
		delay=((unsigned)degrees+step/2U)/step;
		if(delay>=(UINT64_C(1)<<desc->phase.width))RET(ERANGE);
	}
	mask=((UINT32_C(1)<<desc->phase.width)-1U)<<desc->phase.shift;
	spinlock_lock(&clock->data->lock);
	value=mmio_read32((void*)(clock->data->base+desc->reg))&~mask;
	mmio_write32((void*)(clock->data->base+desc->reg),value|((uint32_t)delay<<desc->phase.shift));
	spinlock_unlock(&clock->data->lock);
	return 0;
}
