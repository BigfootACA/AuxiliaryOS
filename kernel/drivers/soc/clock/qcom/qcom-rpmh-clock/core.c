/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Qualcomm RPMh clocks, adapted from Linux clk-rpmh.c.
 */

#define TAG "qcom-rpmh-clk"
#include"rpmh-clock.h"

#define ARC(_resource,_on,_div) { \
	.resource=(_resource),\
	.div=(_div),\
	.on_value=(_on),\
	.type=RPMH_CLOCK_ARC, \
}
#define FIXED(_parent,_div) { \
	.div=(_div),\
	.type=RPMH_CLOCK_FIXED, \
	.parent=(_parent), \
}
#define VRM(_resource,_div) { \
	.resource=(_resource),\
	.div=(_div),\
	.on_value=1,\
	.type=RPMH_CLOCK_VRM, \
}
#define BCM(_resource) { \
	.resource=(_resource),\
	.div=1,\
	.on_value=1,\
	.type=RPMH_CLOCK_BCM, \
}
#define PAIR(_id,_source) [_id]=_source,[(_id)+1]=_source

static const rpmh_clock_source profile_sar2130p[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,1)),PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),
};
static const rpmh_clock_source profile_sdm845[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("lnbclka3",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),
	PAIR(RPMH_RF_CLK2,VRM("rfclka2",1)),
	PAIR(RPMH_RF_CLK3,VRM("rfclka3",1)),
	[RPMH_IPA_CLK]=BCM("IP0"),[RPMH_CE_CLK]=BCM("CE0"),
};
static const rpmh_clock_source profile_sa8775p[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	[RPMH_LN_BB_CLK1]=VRM("lnbclka1",2),
	[RPMH_LN_BB_CLK2]=VRM("lnbclka2",2),
	[RPMH_LN_BB_CLK2_A]=VRM("lnbclka2",4),
	[RPMH_IPA_CLK]=BCM("IP0"),[RPMH_PKA_CLK]=BCM("PKA0"),
	[RPMH_HWKM_CLK]=BCM("HK0"),
};
static const rpmh_clock_source profile_sdm670[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("lnbclka3",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),
	PAIR(RPMH_RF_CLK2,VRM("rfclka2",1)),
	[RPMH_IPA_CLK]=BCM("IP0"),[RPMH_CE_CLK]=BCM("CE0"),
};
static const rpmh_clock_source profile_sdx55[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclkd1",1)),
	PAIR(RPMH_RF_CLK2,VRM("rfclkd2",1)),
	[RPMH_QPIC_CLK]=BCM("QP0"),[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sm8150[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("lnbclka3",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),
	PAIR(RPMH_RF_CLK2,VRM("rfclka2",1)),
	PAIR(RPMH_RF_CLK3,VRM("rfclka3",1)),[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sc7180[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("lnbclka3",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),
	PAIR(RPMH_RF_CLK2,VRM("rfclka2",1)),[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sc8180x[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("lnbclka3",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclkd1",1)),
	PAIR(RPMH_RF_CLK2,VRM("rfclkd2",1)),
	PAIR(RPMH_RF_CLK3,VRM("rfclkd3",1)),[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_milos[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,4)),
	PAIR(RPMH_LN_BB_CLK2,VRM("clka7",4)),
	PAIR(RPMH_RF_CLK1,VRM("clka1",1)),PAIR(RPMH_RF_CLK2,VRM("clka2",1)),
	PAIR(RPMH_RF_CLK3,VRM("clka3",1)),[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sm8250[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK1,VRM("lnbclka1",2)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("lnbclka3",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),
	PAIR(RPMH_RF_CLK3,VRM("rfclka3",1)),[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sm8350[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_DIV_CLK1,VRM("divclka1",2)),
	PAIR(RPMH_LN_BB_CLK1,VRM("lnbclka1",2)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),PAIR(RPMH_RF_CLK3,VRM("rfclka3",1)),
	PAIR(RPMH_RF_CLK4,VRM("rfclka4",1)),PAIR(RPMH_RF_CLK5,VRM("rfclka5",1)),
	[RPMH_IPA_CLK]=BCM("IP0"),[RPMH_PKA_CLK]=BCM("PKA0"),
	[RPMH_HWKM_CLK]=BCM("HK0"),
};
static const rpmh_clock_source profile_sc8280xp[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("lnbclka3",2)),
	[RPMH_IPA_CLK]=BCM("IP0"),[RPMH_PKA_CLK]=BCM("PKA0"),
	[RPMH_HWKM_CLK]=BCM("HK0"),
};
static const rpmh_clock_source profile_sm8450[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,4)),
	PAIR(RPMH_LN_BB_CLK1,VRM("lnbclka1",4)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",4)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),PAIR(RPMH_RF_CLK2,VRM("rfclka2",1)),
	PAIR(RPMH_RF_CLK3,VRM("rfclka3",1)),PAIR(RPMH_RF_CLK4,VRM("rfclka4",1)),
	[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sm8550[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK1,VRM("clka6",2)),PAIR(RPMH_LN_BB_CLK2,VRM("clka7",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("clka8",2)),PAIR(RPMH_RF_CLK1,VRM("clka1",1)),
	PAIR(RPMH_RF_CLK2,VRM("clka2",1)),PAIR(RPMH_RF_CLK3,VRM("clka3",1)),
	PAIR(RPMH_RF_CLK4,VRM("clka4",1)),[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sm8550_downstream[RPMH_CLOCK_COUNT]={
	[RPMH_CXO_CLK]=FIXED(RPMH_CXO_PAD_CLK,2),
	[RPMH_CXO_CLK_A]=FIXED(RPMH_CXO_PAD_CLK_A,2),
	PAIR(RPMH_CXO_PAD_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK1,VRM("clka6",2)),PAIR(RPMH_LN_BB_CLK2,VRM("clka7",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("clka8",2)),PAIR(RPMH_RF_CLK1,VRM("clka1",1)),
	PAIR(RPMH_RF_CLK2,VRM("clka2",1)),PAIR(RPMH_RF_CLK3,VRM("clka3",1)),
	PAIR(RPMH_RF_CLK4,VRM("clka4",1)),PAIR(RPMH_RF_CLK5,VRM("clka5",2)),
	[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sm8650[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK1,VRM("clka6",2)),PAIR(RPMH_LN_BB_CLK2,VRM("clka7",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("clka8",2)),PAIR(RPMH_RF_CLK1,VRM("clka1",1)),
	PAIR(RPMH_RF_CLK2,VRM("clka2",1)),PAIR(RPMH_RF_CLK4,VRM("clka4",2)),
	PAIR(RPMH_RF_CLK5,VRM("clka5",2)),[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sm8650_downstream[RPMH_CLOCK_COUNT]={
	[RPMH_CXO_CLK]=FIXED(RPMH_CXO_PAD_CLK,2),
	[RPMH_CXO_CLK_A]=FIXED(RPMH_CXO_PAD_CLK_A,2),
	PAIR(RPMH_LN_BB_CLK1,VRM("clka6",2)),PAIR(RPMH_LN_BB_CLK2,VRM("clka7",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("clka8",2)),PAIR(RPMH_RF_CLK1,VRM("clka1",1)),
	PAIR(RPMH_RF_CLK2,VRM("clka2",1)),PAIR(RPMH_RF_CLK4,VRM("clka4",2)),
	PAIR(RPMH_RF_CLK5,VRM("clka5",2)),[RPMH_IPA_CLK]=BCM("IP0"),
	PAIR(RPMH_CXO_PAD_CLK,ARC("xo.lvl",3,2)),
};
static const rpmh_clock_source profile_sc7280[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,4)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),PAIR(RPMH_RF_CLK3,VRM("rfclka3",1)),
	PAIR(RPMH_RF_CLK4,VRM("rfclka4",1)),[RPMH_IPA_CLK]=BCM("IP0"),
	[RPMH_PKA_CLK]=BCM("PKA0"),[RPMH_HWKM_CLK]=BCM("HK0"),
};
static const rpmh_clock_source profile_sm6350[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,4)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclkg2",4)),
	PAIR(RPMH_LN_BB_CLK3,VRM("lnbclkg3",4)),
	PAIR(RPMH_QLINK_CLK,ARC("qphy.lvl",1,4)),[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sdx65[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,4)),
	PAIR(RPMH_LN_BB_CLK1,VRM("lnbclka1",4)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),PAIR(RPMH_RF_CLK2,VRM("rfclka2",1)),
	PAIR(RPMH_RF_CLK3,VRM("rfclka3",1)),PAIR(RPMH_RF_CLK4,VRM("rfclka4",1)),
	[RPMH_IPA_CLK]=BCM("IP0"),[RPMH_QPIC_CLK]=BCM("QP0"),
};
static const rpmh_clock_source profile_qdu1000[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,1)),
};
static const rpmh_clock_source profile_sdx75[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,4)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),PAIR(RPMH_RF_CLK2,VRM("rfclka2",1)),
	PAIR(RPMH_RF_CLK3,VRM("rfclka3",1)),[RPMH_QPIC_CLK]=BCM("QP0"),
	[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_sm4450[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,4)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",4)),
	PAIR(RPMH_LN_BB_CLK3,VRM("lnbclka3",4)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),PAIR(RPMH_RF_CLK5,VRM("rfclka5",1)),
	[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_x1e80100[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK1,VRM("clka6",2)),PAIR(RPMH_LN_BB_CLK2,VRM("clka7",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("clka8",2)),PAIR(RPMH_RF_CLK3,VRM("clka3",2)),
	PAIR(RPMH_RF_CLK4,VRM("clka4",2)),PAIR(RPMH_RF_CLK5,VRM("clka5",2)),
};
static const rpmh_clock_source profile_sm8750[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK1,VRM("clka6",2)),PAIR(RPMH_LN_BB_CLK3,VRM("clka8",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),PAIR(RPMH_RF_CLK2,VRM("rfclka2",1)),
	PAIR(RPMH_RF_CLK3,VRM("rfclka3",2)),[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_glymur[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_RF_CLK3,VRM("C3A_E0",1)),PAIR(RPMH_RF_CLK4,VRM("C4A_E0",1)),
	PAIR(RPMH_RF_CLK5,VRM("C5A_E0",1)),
};
static const rpmh_clock_source profile_kaanapali[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),[RPMH_DIV_CLK1]=VRM("C11A_E0",4),
	PAIR(RPMH_LN_BB_CLK1,VRM("C6A_E0",2)),PAIR(RPMH_LN_BB_CLK2,VRM("C7A_E0",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("C8A_E0",2)),PAIR(RPMH_RF_CLK1,VRM("C1A_E0",1)),
	PAIR(RPMH_RF_CLK2,VRM("C2A_E0",1)),PAIR(RPMH_RF_CLK3,VRM("C3A_E0",2)),
	PAIR(RPMH_RF_CLK4,VRM("C4A_E0",2)),PAIR(RPMH_RF_CLK5,VRM("C5A_E0",2)),
	[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_canoe[RPMH_CLOCK_COUNT]={
	[RPMH_CXO_CLK]=FIXED(RPMH_CXO_PAD_CLK,2),
	[RPMH_CXO_CLK_A]=FIXED(RPMH_CXO_PAD_CLK_A,2),
	PAIR(RPMH_CXO_PAD_CLK,ARC("xo.lvl",3,2)),[RPMH_DIV_CLK1]=VRM("C11A_E0",4),
	PAIR(RPMH_LN_BB_CLK1,VRM("C6A_E0",2)),PAIR(RPMH_LN_BB_CLK2,VRM("C7A_E0",2)),
	PAIR(RPMH_LN_BB_CLK3,VRM("C8A_E0",2)),PAIR(RPMH_RF_CLK1,VRM("C1A_E0",1)),
	PAIR(RPMH_RF_CLK2,VRM("C2A_E0",1)),PAIR(RPMH_RF_CLK3,VRM("C3A_E0",2)),
	PAIR(RPMH_RF_CLK4,VRM("C4A_E0",2)),PAIR(RPMH_RF_CLK5,VRM("C5A_E0",2)),
	[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_eliza[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK1,VRM("clka6",2)),PAIR(RPMH_LN_BB_CLK3,VRM("clka8",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),PAIR(RPMH_RF_CLK2,VRM("rfclka2",1)),
	PAIR(RPMH_RF_CLK4,VRM("rfclka4",2)),PAIR(RPMH_RF_CLK5,VRM("rfclka5",2)),
	[RPMH_IPA_CLK]=BCM("IP0"),
};
/*
 * Downstream Kera (Eliza) trees bind the Tuna RPMh clocks: CXO divided from
 * the 38.4 MHz PAD, which the USB PHYs reference. Ask only for the resources
 * Eliza's cmd-db has; Tuna's LN_BB_CLK2 and RF_CLK3 are not among them.
 */
static const rpmh_clock_source profile_tuna_downstream[RPMH_CLOCK_COUNT]={
	[RPMH_CXO_CLK]=FIXED(RPMH_CXO_PAD_CLK,2),
	[RPMH_CXO_CLK_A]=FIXED(RPMH_CXO_PAD_CLK_A,2),
	PAIR(RPMH_CXO_PAD_CLK,ARC("xo.lvl",3,2)),
	PAIR(RPMH_LN_BB_CLK1,VRM("clka6",2)),PAIR(RPMH_LN_BB_CLK3,VRM("clka8",2)),
	PAIR(RPMH_RF_CLK1,VRM("rfclka1",1)),PAIR(RPMH_RF_CLK2,VRM("rfclka2",1)),
	PAIR(RPMH_RF_CLK4,VRM("rfclka4",2)),PAIR(RPMH_RF_CLK5,VRM("rfclka5",2)),
	[RPMH_IPA_CLK]=BCM("IP0"),
};
static const rpmh_clock_source profile_nord[RPMH_CLOCK_COUNT]={
	PAIR(RPMH_CXO_CLK,ARC("xo.lvl",3,1)),
	PAIR(RPMH_LN_BB_CLK2,VRM("lnbclka2",1)),
	PAIR(RPMH_LN_BB_CLK3,VRM("lnbclka3",1)),[RPMH_IPA_CLK]=BCM("IP0"),
};

#undef PAIR
#undef BCM
#undef FIXED
#undef VRM
#undef ARC

static const rpmh_clock_profile desc_sar2130p={profile_sar2130p,false,false,0};
static const rpmh_clock_profile desc_sdm845={profile_sdm845,false,false,0};
static const rpmh_clock_profile desc_sa8775p={profile_sa8775p,false,false,0};
static const rpmh_clock_profile desc_sdm670={profile_sdm670,false,false,0};
static const rpmh_clock_profile desc_sdx55={profile_sdx55,false,false,0};
static const rpmh_clock_profile desc_sm8150={profile_sm8150,false,false,0};
static const rpmh_clock_profile desc_sc7180={profile_sc7180,false,false,0};
static const rpmh_clock_profile desc_sc8180x={profile_sc8180x,false,false,0};
static const rpmh_clock_profile desc_milos={profile_milos,false,false,0};
static const rpmh_clock_profile desc_sm8250={profile_sm8250,false,false,0};
static const rpmh_clock_profile desc_sm8350={profile_sm8350,false,false,0};
static const rpmh_clock_profile desc_sc8280xp={profile_sc8280xp,false,false,0};
static const rpmh_clock_profile desc_sm8450={profile_sm8450,false,false,0};
static const rpmh_clock_profile desc_sm8550={profile_sm8550,true,false,0};
static const rpmh_clock_profile desc_sm8550_downstream={
	profile_sm8550_downstream,true,false,76800000ULL,
};
static const rpmh_clock_profile desc_sm8650={profile_sm8650,true,false,0};
static const rpmh_clock_profile desc_sm8650_downstream={
	profile_sm8650_downstream,true,false,76800000ULL,
};
static const rpmh_clock_profile desc_sc7280={profile_sc7280,false,false,0};
static const rpmh_clock_profile desc_sm6350={profile_sm6350,false,false,0};
static const rpmh_clock_profile desc_sdx65={profile_sdx65,false,false,0};
static const rpmh_clock_profile desc_qdu1000={profile_qdu1000,false,false,0};
static const rpmh_clock_profile desc_sdx75={profile_sdx75,false,false,0};
static const rpmh_clock_profile desc_sm4450={profile_sm4450,false,false,0};
static const rpmh_clock_profile desc_x1e80100={profile_x1e80100,false,false,0};
static const rpmh_clock_profile desc_sm8750={profile_sm8750,true,false,0};
static const rpmh_clock_profile desc_glymur={profile_glymur,false,false,0};
static const rpmh_clock_profile desc_kaanapali={profile_kaanapali,false,false,0};
static const rpmh_clock_profile desc_canoe={profile_canoe,false,true,0};
static const rpmh_clock_profile desc_eliza={profile_eliza,false,false,0};
static const rpmh_clock_profile desc_tuna_downstream={
	profile_tuna_downstream,false,false,76800000ULL,
};
static const rpmh_clock_profile desc_nord={profile_nord,false,false,0};

const char*const rpmh_clock_names[RPMH_CLOCK_COUNT]={
	"bi_tcxo","bi_tcxo_ao","ln_bb_clk2","ln_bb_clk2_ao",
	"ln_bb_clk3","ln_bb_clk3_ao","rf_clk1","rf_clk1_ao",
	"rf_clk2","rf_clk2_ao","rf_clk3","rf_clk3_ao","ipa",
	"ln_bb_clk1","ln_bb_clk1_ao","ce","qpic_clk","div_clk1",
	"div_clk1_ao","rf_clk4","rf_clk4_ao","rf_clk5","rf_clk5_ao",
	"pka","hwkm","qlink","qlink_ao",
	"cxo_pad","cxo_pad_ao",
};

int rpmh_clock_peer_id(unsigned id){
	switch(id){
		case 0:case 2:case 4:case 6:case 8:case 10:case 17:case 19:case 21:case 25:case 27:
			return (int)id+1;
		case 1:case 3:case 5:case 7:case 9:case 11:case 18:case 20:case 22:case 26:case 28:
			return (int)id-1;
		case 13:return 14;
		case 14:return 13;
		default:return -1;
	}
}

bool rpmh_clock_is_always_on(unsigned id){
	int peer=rpmh_clock_peer_id(id);
	return peer>=0&&(unsigned)peer<id;
}

uint8_t rpmh_clock_state_mask(unsigned id){
	uint8_t mask=BIT(QCOM_RPMH_WAKE_ONLY_STATE)|BIT(QCOM_RPMH_ACTIVE_ONLY_STATE);
	return rpmh_clock_is_always_on(id)?mask:mask|BIT(QCOM_RPMH_SLEEP_STATE);
}

static int rpmh_clock_send_states(rpmh_clock*clock){
	qcom_rpmh_command command={.address=clock->address};
	uint32_t aggregate=clock->state|(clock->peer?clock->peer->state:0);
	uint32_t old=clock->last_sent;
	int r;
	clock->aggregate=aggregate;
	if(clock->peer)clock->peer->aggregate=aggregate;
	for(
		unsigned state=QCOM_RPMH_SLEEP_STATE;
		state<=QCOM_RPMH_ACTIVE_ONLY_STATE;state++
	){
		if((old&BIT(state))==(aggregate&BIT(state)))continue;
		command.data=aggregate&BIT(state)?clock->source->on_value:0;
		command.wait=state==QCOM_RPMH_ACTIVE_ONLY_STATE&&aggregate!=0;
		r=qcom_rpmh_write(clock->owner->dev,(qcom_rpmh_state)state,&command,1);
		if(r)return r;
	}
	clock->last_sent=aggregate;
	if(clock->peer)clock->peer->last_sent=aggregate;
	return 0;
}

static int rpmh_clock_prepare(clk_hw*hw){
	rpmh_clock*clock=hw?hw->private:NULL;
	uint32_t old;
	int r;
	if(unlikely(!clock||!clock->owner))return EINVAL;
	spinlock_lock(&clock->owner->lock);
	old=clock->state;
	clock->state=clock->valid_state_mask;
	r=rpmh_clock_send_states(clock);
	if(r)clock->state=old;
	spinlock_unlock(&clock->owner->lock);
	return r;
}

static void rpmh_clock_unprepare(clk_hw*hw){
	rpmh_clock*clock=hw?hw->private:NULL;
	uint32_t old;
	if(unlikely(!clock||!clock->owner))return;
	spinlock_lock(&clock->owner->lock);
	old=clock->state;
	clock->state=0;
	if(rpmh_clock_send_states(clock)!=0)clock->state=old;
	spinlock_unlock(&clock->owner->lock);
}

static uint64_t rpmh_clock_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	rpmh_clock*clock=hw?hw->private:NULL;
	return clock&&clock->source->div?parent_rate/clock->source->div:0;
}

static uint64_t rpmh_fixed_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	rpmh_clock*clock=hw?hw->private:NULL;
	return clock&&clock->source->div?parent_rate/clock->source->div:0;
}

static int rpmh_bcm_vote(rpmh_clock*clock,bool enable){
	uint32_t vote=clock->aggregate?:1U;
	qcom_rpmh_command command={
		.address=clock->address,
		.data=BIT(30)|(enable?BIT(29):0)|MIN(vote,0x3fffU),
		.wait=enable,
	};
	int r;
	if(clock->last_sent==(enable?vote:0))return 0;
	r=qcom_rpmh_write(clock->owner->dev,QCOM_RPMH_ACTIVE_ONLY_STATE,&command,1);
	if(!r)clock->last_sent=enable?vote:0;
	return r;
}

static int rpmh_bcm_prepare(clk_hw*hw){
	rpmh_clock*clock=hw?hw->private:NULL;
	int r;
	if(unlikely(!clock||!clock->owner))return EINVAL;
	spinlock_lock(&clock->owner->lock);
	r=rpmh_bcm_vote(clock,true);
	spinlock_unlock(&clock->owner->lock);
	return r;
}

static void rpmh_bcm_unprepare(clk_hw*hw){
	rpmh_clock*clock=hw?hw->private:NULL;
	if(unlikely(!clock||!clock->owner))return;
	spinlock_lock(&clock->owner->lock);
	(void)rpmh_bcm_vote(clock,false);
	spinlock_unlock(&clock->owner->lock);
}

static int rpmh_bcm_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent_rate){
	rpmh_clock*clock=hw?hw->private:NULL;
	int r=0;
	(void)parent_rate;
	if(unlikely(!clock||!clock->owner||!clock->unit))return EINVAL;
	spinlock_lock(&clock->owner->lock);
	clock->aggregate=(uint32_t)MIN(rate/clock->unit,(uint64_t)UINT32_MAX);
	if(hw->prepare_count)r=rpmh_bcm_vote(clock,true);
	spinlock_unlock(&clock->owner->lock);
	return r;
}

static int64_t rpmh_bcm_round_rate(clk_hw*hw,uint64_t rate,uint64_t*parent_rate){
	rpmh_clock*clock=hw?hw->private:NULL;
	(void)parent_rate;
	if(!clock||!clock->unit)return -EINVAL;
	return (int64_t)(((rate+clock->unit-1U)/clock->unit)*clock->unit);
}

static uint64_t rpmh_bcm_recalc_rate(clk_hw*hw,uint64_t parent_rate){
	rpmh_clock*clock=hw?hw->private:NULL;
	(void)parent_rate;
	return clock?(uint64_t)clock->aggregate*clock->unit:0;
}

const clk_ops rpmh_clock_ops={
	.prepare=rpmh_clock_prepare,
	.unprepare=rpmh_clock_unprepare,
	.recalc_rate=rpmh_clock_recalc_rate,
};
const clk_ops rpmh_fixed_ops={
	.recalc_rate=rpmh_fixed_recalc_rate,
};
const clk_ops rpmh_bcm_ops={
	.prepare=rpmh_bcm_prepare,
	.unprepare=rpmh_bcm_unprepare,
	.set_rate=rpmh_bcm_set_rate,
	.round_rate=rpmh_bcm_round_rate,
	.recalc_rate=rpmh_bcm_recalc_rate,
};

const of_match rpmh_clock_of_match[]={
	{"qcom,eliza-rpmh-clk",&desc_eliza},
	{"qcom,tuna-rpmh-clk",&desc_tuna_downstream},
	{"qcom,canoe-rpmh-clk",&desc_canoe},
	{"qcom,glymur-rpmh-clk",&desc_glymur},
	{"qcom,kaanapali-rpmh-clk",&desc_kaanapali},
	{"qcom,milos-rpmh-clk",&desc_milos},
	{"qcom,nord-rpmh-clk",&desc_nord},
	{"qcom,qcs615-rpmh-clk",&desc_sc7180},
	{"qcom,qdu1000-rpmh-clk",&desc_qdu1000},
	{"qcom,sa8775p-rpmh-clk",&desc_sa8775p},
	{"qcom,sar2130p-rpmh-clk",&desc_sar2130p},
	{"qcom,sc7180-rpmh-clk",&desc_sc7180},
	{"qcom,sc7280-rpmh-clk",&desc_sc7280},
	{"qcom,sc8180x-rpmh-clk",&desc_sc8180x},
	{"qcom,sc8280xp-rpmh-clk",&desc_sc8280xp},
	{"qcom,rpmh-clk-sdm845",&desc_sdm845},
	{"qcom,rpmh-clk-sdm670",&desc_sdm670},
	{"qcom,sdm845-rpmh-clk",&desc_sdm845},
	{"qcom,sdm670-rpmh-clk",&desc_sdm670},
	{"qcom,sdx55-rpmh-clk",&desc_sdx55},
	{"qcom,sdx65-rpmh-clk",&desc_sdx65},
	{"qcom,sdx75-rpmh-clk",&desc_sdx75},
	{"qcom,sm4450-rpmh-clk",&desc_sm4450},
	{"qcom,sm6350-rpmh-clk",&desc_sm6350},
	{"qcom,sm8150-rpmh-clk",&desc_sm8150},
	{"qcom,sm8250-rpmh-clk",&desc_sm8250},
	{"qcom,sm8350-rpmh-clk",&desc_sm8350},
	{"qcom,sm8450-rpmh-clk",&desc_sm8450},
	{"qcom,sm8550-rpmh-clk",&desc_sm8550},
	{"qcom,kalama-rpmh-clk",&desc_sm8550_downstream},
	{"qcom,sm8650-rpmh-clk",&desc_sm8650},
	{"qcom,pineapple-rpmh-clk",&desc_sm8650_downstream},
	{"qcom,sm8750-rpmh-clk",&desc_sm8750},
	{"qcom,sun-rpmh-clk",&desc_sm8750},
	{"qcom,x1e80100-rpmh-clk",&desc_x1e80100},
	{NULL,NULL},
};

/* Keep the existing Sun numbering, including its CXO aliases. */
static const uint8_t sun_downstream_ids[]={
	0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,
	RPMH_CXO_CLK,RPMH_CXO_CLK_A,UINT8_MAX,UINT8_MAX,
};

/* Canoe exposes PAD before CXO, and LN_BB_CLK4 is absent from this cmd-db. */
static const uint8_t canoe_downstream_ids[]={
	0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,
	RPMH_CXO_PAD_CLK,RPMH_CXO_PAD_CLK_A,UINT8_MAX,UINT8_MAX,
};

/* Kera keeps the Tuna numbering: its USB PHYs take the PAD by number 27. */
static const uint8_t tuna_downstream_ids[]={
	0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,
	RPMH_CXO_PAD_CLK,RPMH_CXO_PAD_CLK_A,UINT8_MAX,UINT8_MAX,
};

static const uint8_t sm8650_downstream_ids[]={
	0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,
	RPMH_CXO_PAD_CLK,RPMH_CXO_PAD_CLK_A,UINT8_MAX,UINT8_MAX,
};

const rpmh_clock_binding rpmh_clock_bindings[]={
	{"qcom,sun-rpmh-clk",sun_downstream_ids,ARRAY_SIZE(sun_downstream_ids)},
	{"qcom,canoe-rpmh-clk",canoe_downstream_ids,ARRAY_SIZE(canoe_downstream_ids)},
	{"qcom,pineapple-rpmh-clk",sm8650_downstream_ids,ARRAY_SIZE(sm8650_downstream_ids)},
	{"qcom,tuna-rpmh-clk",tuna_downstream_ids,ARRAY_SIZE(tuna_downstream_ids)},
};

const unsigned rpmh_clock_binding_count=ARRAY_SIZE(rpmh_clock_bindings);
