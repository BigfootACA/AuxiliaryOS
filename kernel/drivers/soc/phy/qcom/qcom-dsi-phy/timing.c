/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-dsi-phy.h"

int dsi_phy_calc_dphy_timing(qcom_dsi_phy*d){
	qcom_dsi_dphy_timing*t=&d->timing;
	uint64_t ui_ps,cycle_ps,lpx_ps,prepare_ps,zero_ps;
	uint64_t clk_prepare_ps,clk_zero_ps,trail_ps;
	if(!d->bit_rate||!d->config.esc_rate)return EINVAL;
	ui_ps=div_round_up_u64(1000000000000ULL,d->bit_rate);
	cycle_ps=(d->variant->generation<=QCOM_DSI_PHY_20NM?2U:8U)*ui_ps;
	lpx_ps=div_round_up_u64(1000000000000ULL,d->config.esc_rate);
	clk_prepare_ps=65000U;
	clk_zero_ps=MAX(300000U-clk_prepare_ps,cycle_ps);
	prepare_ps=62500U+5U*ui_ps;
	zero_ps=MAX(145000U+10U*ui_ps-prepare_ps,cycle_ps);
	trail_ps=MAX(60000U+4U*ui_ps,8U*ui_ps);
	memset(t,0,sizeof(*t));
	t->clk_prepare=(uint16_t)clamp_u32(div_round_up_u64(clk_prepare_ps,cycle_ps),255);
	t->clk_zero=(uint16_t)clamp_u32(div_round_up_u64(clk_zero_ps,cycle_ps),511);
	t->clk_trail=(uint16_t)clamp_u32(div_round_up_u64(80000U,cycle_ps),255);
	t->hs_prepare=(uint16_t)clamp_u32(div_round_up_u64(prepare_ps,cycle_ps),255);
	t->hs_zero=(uint16_t)clamp_u32(div_round_up_u64(zero_ps,cycle_ps),255);
	t->hs_trail=(uint16_t)clamp_u32(div_round_up_u64(trail_ps,cycle_ps),255);
	t->hs_exit=(uint16_t)clamp_u32(div_round_up_u64(100000U,cycle_ps),255);
	t->hs_rqst=(uint16_t)clamp_u32(div_round_up_u64(lpx_ps,cycle_ps),255);
	t->hs_rqst_ckln=(uint8_t)t->hs_rqst;
	t->ta_go=3;
	t->ta_sure=0;
	t->ta_get=4;
	t->timing_ctrl_9=2;
	t->timing_ctrl_10=4;
	t->timing_ctrl_11=0;
	t->shared.clk_post=(uint8_t)clamp_u32(div_round_up_u64(60000U+52U*ui_ps,8U*ui_ps),63);
	{
		uint64_t pre_ps=8U*ui_ps+clk_prepare_ps+clk_zero_ps+lpx_ps;
		uint64_t pre=div_round_up_u64(pre_ps,8U*ui_ps);
		if(pre>63){
			t->shared.clk_pre_inc_by_2=true;
			pre=div_round_up_u64(pre,2);
		}
		t->shared.clk_pre=(uint8_t)MIN(pre,63U);
	}
	t->shared.byte_intf_clk_div_2=d->variant->generation>=QCOM_DSI_PHY_10NM;
	return 0;
}

int dsi_phy_calc_cphy_timing(qcom_dsi_phy*d){
	qcom_dsi_dphy_timing*t=&d->timing;
	uint64_t ui_ps,cycle_ps;
	if(!d->bit_rate)return EINVAL;
	ui_ps=div_round_up_u64(1000000000000ULL,d->bit_rate);
	cycle_ps=7U*ui_ps;
	memset(t,0,sizeof(*t));
	t->clk_prepare=(uint16_t)clamp_u32(div_round_up_u64(65000U,cycle_ps),255);
	t->hs_exit=(uint16_t)clamp_u32(div_round_up_u64(100000U,cycle_ps),255);
	t->hs_rqst=(uint16_t)clamp_u32(div_round_up_u64(50000U,cycle_ps),255);
	t->ta_go=3;
	t->ta_get=4;
	t->timing_ctrl_9=2;
	t->timing_ctrl_10=4;
	t->timing_ctrl_11=0;
	t->shared.clk_pre=(uint8_t)MIN(div_round_up_u64(262000U,cycle_ps),64U);
	t->shared.clk_post=26;
	/* As downstream dsi_ctrl.c: a C-PHY byte_intf clock runs at the byte clock. */
	t->shared.byte_intf_clk_div_2=false;
	return 0;
}

int dsi_phy_apply_dphy_timing(qcom_dsi_phy*d,const qcom_dsi_phy_timing*timing){
	qcom_dsi_dphy_timing*t;
	const uint8_t*v;
	if(unlikely(!d||!timing||!timing->dphy_timing_valid))return EINVAL;
	if(d->variant->generation<QCOM_DSI_PHY_10NM)return ENOTSUP;
	t=&d->timing;
	v=timing->dphy_timing;
	t->hs_halfbyte_en=v[0];
	t->clk_zero=v[1];
	t->clk_prepare=v[2];
	t->clk_trail=v[3];
	t->hs_exit=v[4];
	t->hs_zero=v[5];
	t->hs_prepare=v[6];
	t->hs_trail=v[7];
	t->hs_rqst=v[8];
	t->timing_ctrl_9=v[9];
	t->timing_ctrl_10=v[10];
	t->timing_ctrl_11=v[11];
	t->hs_rqst_ckln=v[8];
	return 0;
}

void dsi_phy_write_old_timing(qcom_dsi_phy*d){
	qcom_dsi_dphy_timing*t=&d->timing;
	phy_write(d,0x140,t->clk_zero&0xff);
	phy_write(d,0x144,t->clk_trail&0xff);
	phy_write(d,0x148,t->clk_prepare&0xff);
	phy_write(d,0x14c,(t->clk_zero>>8)&1);
	phy_write(d,0x150,t->hs_exit&0xff);
	phy_write(d,0x154,t->hs_zero&0xff);
	phy_write(d,0x158,t->hs_prepare&0xff);
	phy_write(d,0x15c,t->hs_trail&0xff);
	phy_write(d,0x160,t->hs_rqst&0xff);
	phy_write(d,0x164,t->ta_go|((uint32_t)t->ta_sure<<4));
	phy_write(d,0x168,t->ta_get);
	phy_write(d,0x16c,0xa0);
}

void dsi_phy_write_modern_timing(qcom_dsi_phy*d,unsigned start){
	qcom_dsi_dphy_timing*t=&d->timing;
	if(d->cphy&&d->cphy_timing_valid){
		/* As downstream dsi_phy_hw_cphy_enable: CTRL_0, then CTRL_4 to CTRL_11. */
		phy_write(d,start,d->cphy_timing[0]);
		for(unsigned i=4;i<QCOM_DSI_DPHY_TIMING_COUNT;i++)
			phy_write(d,start+4U*i,d->cphy_timing[i]);
		return;
	}
	if(d->cphy){
		phy_write(d,start+0x00,0);
		phy_write(d,start+0x10,t->hs_exit);
		phy_write(d,start+0x14,t->shared.clk_pre);
		phy_write(d,start+0x18,t->clk_prepare);
		phy_write(d,start+0x1c,t->shared.clk_post);
		phy_write(d,start+0x20,t->hs_rqst);
	}else{
		phy_write(d,start+0x00,t->hs_halfbyte_en);
		phy_write(d,start+0x04,t->clk_zero);
		phy_write(d,start+0x08,t->clk_prepare);
		phy_write(d,start+0x0c,t->clk_trail);
		phy_write(d,start+0x10,t->hs_exit);
		phy_write(d,start+0x14,t->hs_zero);
		phy_write(d,start+0x18,t->hs_prepare);
		phy_write(d,start+0x1c,t->hs_trail);
		phy_write(d,start+0x20,t->hs_rqst);
	}
	phy_write(d,start+0x24,t->timing_ctrl_9);
	phy_write(d,start+0x28,t->timing_ctrl_10);
	phy_write(d,start+0x2c,t->timing_ctrl_11);
}
