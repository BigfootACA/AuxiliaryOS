/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#include"sun8i-hdmi-internal.h"

#define PHY_PLL_CFG1        0x002cU
#define PHY_PLL_CFG2        0x0030U
#define PLL1_CKIN_SEL       BIT(26)
#define PLL2_PREDIV_MASK    0xfU

static uint64_t sun8i_rate_error(uint64_t requested,uint64_t actual){
	return requested>actual?requested-actual:actual-requested;
}

int sun8i_phy_clock_enable(sun8i_hdmi_phy*p){
	int r;
	if(unlikely(!p||!p->variant))RET(EINVAL);
	if(!p->variant->has_phy_clock)return 0;
	if(unlikely(!p->pll[0]))RET(ENODEV);
	if((r=clk_prepare_enable(p->pll[0]))!=0)return r;
	p->active_pll=0;
	p->pll_clock_on=true;
	return 0;
}

void sun8i_phy_clock_disable(sun8i_hdmi_phy*p){
	if(!p||!p->pll_clock_on)return;
	clk_disable_unprepare(p->pll[p->active_pll]);
	p->active_pll=0;
	p->pll_clock_on=false;
}

int sun8i_phy_clock_set_rate(sun8i_hdmi_phy*p,uint64_t rate){
	uint64_t best_parent_rate=0,best_error=UINT64_MAX;
	unsigned best_divisor=0,best_parent=0,parent_count;
	int r;
	if(unlikely(!p||!p->variant||!rate))RET(EINVAL);
	if(!p->variant->has_phy_clock)return 0;
	if(unlikely(!p->pll_clock_on))RET(EPERM);
	parent_count=p->variant->has_second_pll?2U:1U;
	for(unsigned parent=0;parent<parent_count;parent++)for(unsigned divisor=1;divisor<=16;divisor++){
		uint64_t wanted=rate*divisor,actual,error;
		int64_t rounded=clk_round_rate(p->pll[parent],wanted);
		if(rounded<=0)continue;
		actual=(uint64_t)rounded/divisor;
		error=sun8i_rate_error(rate,actual);
		if(best_divisor&&error>=best_error)continue;
		best_parent_rate=(uint64_t)rounded;
		best_error=error;
		best_divisor=divisor;
		best_parent=parent;
		if(!error)break;
	}
	if(!best_divisor)RET(ERANGE);
	if((r=clk_set_rate(p->pll[best_parent],best_parent_rate))!=0)return r;
	if(best_parent!=p->active_pll){
		if((r=clk_prepare_enable(p->pll[best_parent]))!=0)return r;
		sun8i_phy_update(p,PHY_PLL_CFG1,PLL1_CKIN_SEL,best_parent?PLL1_CKIN_SEL:0);
		clk_disable_unprepare(p->pll[p->active_pll]);
		p->active_pll=best_parent;
	}else sun8i_phy_update(p,PHY_PLL_CFG1,PLL1_CKIN_SEL,best_parent?PLL1_CKIN_SEL:0);
	sun8i_phy_update(p,PHY_PLL_CFG2,PLL2_PREDIV_MASK,best_divisor-1);
	return 0;
}
