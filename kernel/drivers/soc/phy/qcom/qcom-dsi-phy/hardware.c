/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-dsi-phy.h"

static void dsi_phy_configure_old_regulator(qcom_dsi_phy*d,bool enable){
	if(!d->reg_base)return;
	if(!enable){
		reg_write(d,0x18,0);
		return;
	}
	if(d->ldo_mode){
		phy_write(d,0x1dc,d->variant->generation==QCOM_DSI_PHY_20NM?0x1d:0x0d);
		return;
	}
	reg_write(d,0x04,3);
	reg_write(d,0x08,3);
	reg_write(d,0x0c,0);
	reg_write(d,0x10,0x20);
	reg_write(d,0x18,1);
	phy_write(d,0x1dc,0);
	reg_write(d,0x00,3);
}

static int dsi_phy_enable_28nm_8960(qcom_dsi_phy*d){
	dsi_phy_configure_old_regulator(d,true);
	phy_write(d,0x1b0,0x04);
	phy_write(d,0x180,0xff);
	phy_write(d,0x184,0);
	phy_write(d,0x188,0x06);
	phy_write(d,0x170,0x5f);
	phy_write(d,0x174,0);
	phy_write(d,0x178,0);
	phy_write(d,0x17c,0x10);
	for(unsigned lane=0;lane<4;lane++){
		unsigned o=lane*0x40;
		phy_write(d,o+0x00,0x80);
		phy_write(d,o+0x04,0x45);
		phy_write(d,o+0x08,0);
		phy_write(d,o+0x0c,0);
		phy_write(d,o+0x14,1);
		phy_write(d,o+0x18,0x66);
	}
	phy_write(d,0x100,0x40);
	phy_write(d,0x104,0x67);
	phy_write(d,0x108,0);
	phy_write(d,0x10c,0);
	phy_write(d,0x114,1);
	phy_write(d,0x118,0x88);
	phy_write(d,0x19c,0x0f);
	phy_write(d,0x190,3);
	phy_write(d,0x18c,3);
	phy_write(d,0x19c,0);
	dsi_phy_write_old_timing(d);
	return 0;
}

static int dsi_phy_enable_28nm(qcom_dsi_phy*d){
	phy_write(d,0x184,0xff);
	dsi_phy_configure_old_regulator(d,true);
	dsi_phy_write_old_timing(d);
	phy_write(d,0x174,0);
	phy_write(d,0x170,0x5f);
	phy_write(d,0x188,0x06);
	for(unsigned lane=0;lane<4;lane++){
		unsigned o=lane*0x40;
		for(unsigned reg=0;reg<=0x18;reg+=4)phy_write(d,o+reg,0);
		phy_write(d,o+0x1c,1);
		phy_write(d,o+0x20,0x97);
	}
	phy_write(d,0x110,0);
	phy_write(d,0x104,0xc0);
	phy_write(d,0x11c,1);
	phy_write(d,0x120,0xbb);
	phy_write(d,0x170,0x5f);
	phy_write(d,0x1d4,phy_read(d,0x1d4)|BIT(0));
	return 0;
}

static int dsi_phy_enable_20nm(qcom_dsi_phy*d){
	static const uint8_t cfg4[]={0x20,0x40,0x20,0x00};
	dsi_phy_configure_old_regulator(d,true);
	phy_write(d,0x184,0xff);
	phy_write(d,0x1d4,phy_read(d,0x1d4)&~BIT(0));
	for(unsigned lane=0;lane<4;lane++){
		unsigned o=lane*0x40;
		phy_write(d,o+0x0c,(lane>>1)*0x40);
		phy_write(d,o+0x1c,1);
		phy_write(d,o+0x20,0x46);
		phy_write(d,o+0x00,2);
		phy_write(d,o+0x04,0xa0);
		phy_write(d,o+0x10,cfg4[lane]);
	}
	phy_write(d,0x10c,0x80);
	phy_write(d,0x11c,1);
	phy_write(d,0x120,0x46);
	phy_write(d,0x100,0);
	phy_write(d,0x104,0xa0);
	phy_write(d,0x108,0);
	phy_write(d,0x110,0);
	dsi_phy_write_old_timing(d);
	phy_write(d,0x174,0);
	phy_write(d,0x188,6);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	phy_write(d,0x170,0x7f);
	return 0;
}

static int dsi_phy_enable_14nm(qcom_dsi_phy*d){
	qcom_dsi_dphy_timing*t=&d->timing;
	phy_write(d,0x4c,0x1c);
	phy_write(d,0x18,1);
	for(unsigned lane=0;lane<DSI_PHY_LANE_COUNT;lane++){
		unsigned o=lane*0x80;
		bool clock_lane=lane==4;
		lane_write(d,o+0x64,0x1d);
		lane_write(d,o+0x38,0xff);
		lane_write(d,o+0x3c,clock_lane?0:6);
		lane_write(d,o+0x0c,clock_lane?0x8f:0x0f);
		lane_write(d,o+0x08,0x10);
		lane_write(d,o+0x10,0);
		lane_write(d,o+0x14,0x88);
		lane_write(d,o+0x18,t->hs_exit);
		lane_write(d,o+0x1c,clock_lane?t->clk_zero:t->hs_zero);
		lane_write(d,o+0x20,clock_lane?t->clk_prepare:t->hs_prepare);
		lane_write(d,o+0x24,clock_lane?t->clk_trail:t->hs_trail);
		lane_write(d,o+0x28,clock_lane?t->hs_rqst_ckln:t->hs_rqst);
		lane_write(d,o+0x00,(clock_lane?t->hs_prep_dly_ckln:t->hs_prep_dly)<<6);
		lane_write(d,o+0x04,clock_lane?t->hs_halfbyte_en_ckln:t->hs_halfbyte_en);
		lane_write(d,o+0x2c,t->ta_go|((uint32_t)t->ta_sure<<4));
		lane_write(d,o+0x30,t->ta_get);
		lane_write(d,o+0x34,0xa0);
	}
	phy_write(d,0x48,0);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	phy_write(d,0x20,0x80);
	usleep(100);
	phy_write(d,0x20,0);
	phy_write(d,0x18,phy_read(d,0x18)&~BIT(2));
	phy_write(d,0x1c,0xff);
	return 0;
}

static int dsi_phy_enable_10nm(qcom_dsi_phy*d){
	static const uint8_t tx_dctrl[]={0,0,0,4,1};
	int r=dsi_phy_wait(d->base,0xec,BIT(0),true,DSI_PHY_REFGEN_TIMEOUT_US);
	if(r)return r;
	phy_write(d,0x24,BIT(6)|BIT(5));
	phy_write(d,0x38,0);
	phy_write(d,0x1c,0);
	phy_write(d,0x18,0x10);
	phy_write(d,0x20,d->vreg_ctrl?:0x59);
	phy_write(d,0x30,0x21);
	phy_write(d,0x34,0x84);
	dsi_phy_write_modern_timing(d,0xac);
	phy_write(d,0x24,0x7f);
	phy_write(d,0x98,0x1f);
	phy_write(d,0x2c,0x40);
	phy_write(d,0x14,0);
	for(unsigned lane=0;lane<DSI_PHY_LANE_COUNT;lane++){
		unsigned o=lane*0x80;
		lane_write(d,o+0x24,0x55);
		lane_write(d,o+0x28,lane?0:3);
		lane_write(d,o+0x14,0);
		lane_write(d,o+0x18,0x88);
		lane_write(d,o+0x00,0);
		lane_write(d,o+0x04,0);
		lane_write(d,o+0x08,0);
		lane_write(d,o+0x0c,lane==4?0x80:0);
		lane_write(d,o+0x1c,d->rescode_top[lane]);
		lane_write(d,o+0x20,d->rescode_bot[lane]);
		lane_write(d,o+0x2c,(d->variant->quirks&DSI_PHY_QUIRK_10NM_OLD)&&lane==3?2:tx_dctrl[lane]);
	}
	if(!(d->variant->quirks&DSI_PHY_QUIRK_10NM_OLD)){
		lane_write(d,3*0x80+0x2c,5);
		lane_write(d,3*0x80+0x2c,4);
	}
	return 0;
}

static int dsi_phy_enable_7nm(qcom_dsi_phy*d){
	static const uint8_t tx_v40[]={0,0,0,4,1};
	static const uint8_t tx_new[]={0x40,0x40,0x40,0x46,0x41};
	const uint8_t*tx=(d->variant->quirks&DSI_PHY_QUIRK_V4_0)?tx_v40:tx_new;
	bool low=d->bit_rate<=1500000000ULL;
	uint32_t vreg0=d->cphy?0x51:(low?0x53:0x52),vreg1=d->cphy?0x55:0x5c;
	/* As Linux dsi_7nm_phy_enable(): D-PHY HS strength is 0x88 except on v4.0. */
	uint32_t strength=d->cphy?0:0x88,pemph=d->cphy?0x11:0;
	uint32_t cal=0,top=3,bot=0x3c,lane_ctrl=d->cphy?0x17:0x1f;
	int r;
	if(d->variant->quirks&(DSI_PHY_QUIRK_V4_3|DSI_PHY_QUIRK_V5_2|DSI_PHY_QUIRK_V7_2)){
		phy_write(d,0x1ac,1);
		usleep(500);
	}
	if((r=dsi_phy_wait(d->base,0x140,BIT(0),true,DSI_PHY_REFGEN_TIMEOUT_US))!=0)return r;
	if(d->variant->quirks&DSI_PHY_QUIRK_V7_2){
		vreg0=d->cphy?0x57:0x56;
		vreg1=d->cphy?0x41:0x19;
		/*
		 * Vendor downstream dsi_phy_hw_v7_2.c: a panel clk-strength at
		 * <= 1.5 Gbps selects STR_SWI_CAL 1 (7 with de-emphasis) and
		 * that strength; otherwise 0 and 0x88, as Qualcomm's own code.
		 */
		if(!d->cphy&&low&&d->config.clk_strength){
			cal=d->config.deemph?7:1;
			strength=d->config.clk_strength&0xffU;
		}
		top=d->cphy?0x3d:(low?0x3c:3);
		bot=d->cphy?0x38:(low?0x38:0x3c);
	}else if(d->variant->quirks&DSI_PHY_QUIRK_V5_2){
		vreg0=d->cphy?0x45:0x44;
		vreg1=d->cphy?0x41:0x19;
		top=d->cphy?0:(low?0x3c:3);
		bot=d->cphy?0:(low?0x38:0x3c);
	}else if(d->variant->quirks&DSI_PHY_QUIRK_V4_3){
		top=low?0x3d:1;
		bot=low?0x38:(d->cphy?0x3b:0x39);
	}else if(d->variant->quirks&DSI_PHY_QUIRK_V4_2){
		top=low?(d->cphy?0x3d:0x3c):(d->cphy?1:0);
		bot=low?0x38:(d->cphy?0x3b:0x39);
	}else if(d->variant->quirks&DSI_PHY_QUIRK_V4_1){
		if(d->cphy){
			strength=0x88;
			top=0;
			bot=0x3c;
		}else{
			top=low?0x3d:0;
			bot=low?0x39:0x3c;
		}
	}else{
		cal=d->cphy?3:(low?3:0);
		top=3;
		bot=0x3c;
		if(d->cphy||low)strength=0x66;
		else vreg0=low?0x5b:0x59;
	}
	phy_write(d,0x24,BIT(6)|BIT(5));
	phy_write(d,0x3c,0);
	phy_write(d,0x1c,0);
	if((d->variant->quirks&(DSI_PHY_QUIRK_V5_2|DSI_PHY_QUIRK_V7_2))||(phy_read(d,0)&0xf0)==0x20)phy_write(d,0x114,4);
	phy_write(d,0x34,0x21);
	phy_write(d,0x38,0x84);
	phy_write(d,0x18,d->cphy?BIT(6):0);
	phy_write(d,0x20,vreg0);
	phy_write(d,0x110,vreg1);
	phy_write(d,0x30,0);
	phy_write(d,0x10c,cal);
	phy_write(d,0xec,strength);
	phy_write(d,0x104,pemph);
	if(d->cphy)phy_write(d,0x108,1);
	phy_write(d,0xf4,top);
	phy_write(d,0xf8,bot);
	phy_write(d,0x100,0x55);
	phy_write(d,0x24,0x7f);
	phy_write(d,0xa0,lane_ctrl);
	if(!d->cphy)phy_write(d,0x2c,0x40);
	dsi_phy_write_modern_timing(d,0xb4);
	if(!d->cphy){
		phy_write(d,0xe4,d->timing.shared.clk_pre);
		phy_write(d,0xe8,d->timing.shared.clk_post);
	}
	/* A C-PHY link drives three trios: lanes 0 to 2. */
	for(unsigned lane=0;lane<(d->cphy?3U:DSI_PHY_LANE_COUNT);lane++){
		unsigned o=lane*0x80;
		lane_write(d,o+0x14,lane?0:3);
		lane_write(d,o+0x10,0);
		lane_write(d,o+0x00,0);
		lane_write(d,o+0x04,0);
		lane_write(d,o+0x08,lane==4?0x8a:0x0a);
		lane_write(d,o+0x18,tx[lane]);
	}
	/*
	 * As the boot firmware's C-PHY lane setup: lane 3 gets only TX_DCTRL 6
	 * and the clock lane is not used. Configured as a D-PHY lane and clock
	 * lane, they leave the panel black.
	 */
	if(d->cphy){
		lane_write(d,3*0x80+0x08,0);
		lane_write(d,3*0x80+0x18,0x06);
		lane_write(d,4*0x80+0x08,0);
		lane_write(d,4*0x80+0x18,0);
	}
	uint32_t clock_lane=phy_read(d,0xa4)&~(BIT(5)|BIT(6));
	if(d->config.continuous_clock)clock_lane|=BIT(5)|BIT(6);
	phy_write(d,0xa4,clock_lane);
	return 0;
}

int dsi_phy_program_hardware(qcom_dsi_phy*d){
	switch(d->variant->generation){
	case QCOM_DSI_PHY_28NM_8960:return dsi_phy_enable_28nm_8960(d);
	case QCOM_DSI_PHY_28NM:return dsi_phy_enable_28nm(d);
	case QCOM_DSI_PHY_20NM:return dsi_phy_enable_20nm(d);
	case QCOM_DSI_PHY_14NM:return dsi_phy_enable_14nm(d);
	case QCOM_DSI_PHY_10NM:return dsi_phy_enable_10nm(d);
	case QCOM_DSI_PHY_7NM:return dsi_phy_enable_7nm(d);
	}
	return ENOTSUP;
}

void dsi_phy_disable_hardware(qcom_dsi_phy*d){
	switch(d->variant->generation){
	case QCOM_DSI_PHY_7NM:
		lane_write(d,0x14,0);
		if(d->variant->quirks&(DSI_PHY_QUIRK_V4_3|DSI_PHY_QUIRK_V5_2|DSI_PHY_QUIRK_V7_2)){
			phy_write(d,0x1ac,0);
			usleep(2);
		}
		phy_write(d,0xa0,0);
		phy_write(d,0x24,0);
		break;
	case QCOM_DSI_PHY_10NM:
		lane_write(d,0x28,0);
		phy_write(d,0x98,0);
		phy_write(d,0x24,0);
		break;
	case QCOM_DSI_PHY_14NM:
		phy_write(d,0x18,0);
		phy_write(d,0x1c,0);
		break;
	case QCOM_DSI_PHY_28NM_8960:
	case QCOM_DSI_PHY_28NM:
	case QCOM_DSI_PHY_20NM:
		phy_write(d,0x170,0);
		dsi_phy_configure_old_regulator(d,false);
		break;
	}
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
}
