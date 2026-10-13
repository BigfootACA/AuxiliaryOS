/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "rockchip-vop"
#include"rockchip-vop.h"

int vop_pulse_reset(reset_control*reset,bool*deasserted){
	int r;
	if(unlikely(!reset||!deasserted))RET(EINVAL);
	if((r=reset_control_assert(reset))!=0)return r;
	*deasserted=false;
	usleep(15);
	if((r=reset_control_deassert(reset))!=0)return r;
	*deasserted=true;
	return 0;
}

void vop_put_resources(rockchip_vop*vop){
	if(!vop)return;
	vop_unmap_all(vop);
	if(vop->dclk_on){
		clk_disable_unprepare(vop->dclk);
		vop->dclk_on=false;
	}
	if(vop->dclk_deasserted&&vop->dclk_reset){
		(void)reset_control_assert(vop->dclk_reset);
		vop->dclk_deasserted=false;
	}
	if(vop->ahb_deasserted&&vop->ahb_reset){
		(void)reset_control_assert(vop->ahb_reset);
		vop->ahb_deasserted=false;
	}
	reset_control_put(vop->dclk_reset);
	vop->dclk_reset=NULL;
	reset_control_put(vop->ahb_reset);
	vop->ahb_reset=NULL;
	if(vop->core_clocks_on){
		clk_disable_unprepare(vop->aclk);
		clk_disable_unprepare(vop->hclk);
		vop->core_clocks_on=false;
	}
	clk_put(vop->dclk);
	vop->dclk=NULL;
	clk_put(vop->aclk);
	vop->aclk=NULL;
	clk_put(vop->hclk);
	vop->hclk=NULL;
}

int vop_get_resources(rockchip_vop*vop){
	int r;
	vop->hclk=clk_get(vop->dev,"hclk_vop");
	vop->aclk=clk_get(vop->dev,"aclk_vop");
	vop->dclk=clk_get(vop->dev,"dclk_vop");
	if(!vop->hclk||!vop->aclk||!vop->dclk)return errno?:EPROBE_DEFER;
	vop->ahb_reset=reset_control_get(vop->dev,"ahb");
	vop->dclk_reset=reset_control_get(vop->dev,"dclk");
	if(!vop->ahb_reset||!vop->dclk_reset)return errno?:EPROBE_DEFER;
	if((r=clk_prepare_enable(vop->hclk))!=0)return r;
	if((r=clk_prepare_enable(vop->aclk))!=0){
		clk_disable_unprepare(vop->hclk);
		return r;
	}
	vop->core_clocks_on=true;
	if((r=vop_pulse_reset(vop->ahb_reset,&vop->ahb_deasserted))!=0)return r;
	return 0;
}
