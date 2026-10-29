/* SPDX-License-Identifier: GPL-2.0 */
#include"../../drivers/soc/phy/qcom/qcom-qmp-ufs/qcom-qmp-ufs.h"
#include"../../drivers/soc/phy/qcom/qcom-qmp-ufs/hardware-data.h"
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>

struct ufs_tbl_expect{
	unsigned offset;
	unsigned value;
};

struct ufs_reg_fixture{
	unsigned index;
	unsigned log[8];
	unsigned*count;
	bool enabled;
	int fail;
};

static int ufs_reg_enable(regulator_dev*rdev){
	struct ufs_reg_fixture*f=regulator_get_drvdata(rdev);
	f->log[(*f->count)++]=f->index;
	if(f->fail)return f->fail;
	f->enabled=true;
	return 0;
}

static int ufs_reg_disable(regulator_dev*rdev){
	struct ufs_reg_fixture*f=regulator_get_drvdata(rdev);
	f->log[(*f->count)++]=f->index;
	f->enabled=false;
	return 0;
}

static const regulator_ops ufs_reg_ops={
	.enable=ufs_reg_enable,
	.disable=ufs_reg_disable,
};

/*
 * Golden copies of the Hawi tables. Every entry, offset and value is replayed
 * so a transcription slip cannot hide behind a matching compatible string.
 */
static const struct ufs_tbl_expect hawi_serdes_expect[] = {
	{QSERDES_V8_COM_SYSCLK_EN_SEL,0xd9},
	{QSERDES_V8_COM_CMN_CONFIG_1,0x16},
	{QSERDES_V8_COM_HSCLK_SEL_1,0x11},
	{QSERDES_V8_COM_HSCLK_HS_SWITCH_SEL_1,0x00},
	{QSERDES_V8_COM_LOCK_CMP_EN,0x01},
	{QSERDES_V8_COM_LOCK_CMP_CFG,0x60},
	{QSERDES_V8_COM_PLL_IVCO,0x1f},
	{QSERDES_V8_COM_PLL_IVCO_MODE1,0x1f},
	{QSERDES_V8_COM_CMN_IETRIM,0x07},
	{QSERDES_V8_COM_CMN_IPTRIM,0x20},
	{QSERDES_V8_COM_VCO_TUNE_MAP,0x04},
	{QSERDES_V8_COM_VCO_TUNE_CTRL,0x40},
	{QSERDES_V8_COM_ADAPTIVE_ANALOG_CONFIG,0x06},
	{QSERDES_V8_COM_DEC_START_MODE0,0x41},
	{QSERDES_V8_COM_CP_CTRL_MODE0,0x06},
	{QSERDES_V8_COM_PLL_RCTRL_MODE0,0x18},
	{QSERDES_V8_COM_PLL_CCTRL_MODE0,0x14},
	{QSERDES_V8_COM_CP_CTRL_ADAPTIVE_MODE0,0x06},
	{QSERDES_V8_COM_PLL_RCCTRL_ADAPTIVE_MODE0,0x18},
	{QSERDES_V8_COM_PLL_CCTRL_ADAPTIVE_MODE0,0x14},
	{QSERDES_V8_COM_LOCK_CMP1_MODE0,0x7f},
	{QSERDES_V8_COM_LOCK_CMP2_MODE0,0x06},
	{QSERDES_V8_COM_BIN_VCOCAL_CMP_CODE1_MODE0,0x92},
	{QSERDES_V8_COM_BIN_VCOCAL_CMP_CODE2_MODE0,0x1e},
	{QSERDES_V8_COM_DEC_START_MODE1,0x4c},
	{QSERDES_V8_COM_CP_CTRL_MODE1,0x06},
	{QSERDES_V8_COM_PLL_RCTRL_MODE1,0x18},
	{QSERDES_V8_COM_PLL_CCTRL_MODE1,0x14},
	{QSERDES_V8_COM_CP_CTRL_ADAPTIVE_MODE1,0x06},
	{QSERDES_V8_COM_PLL_RCCTRL_ADAPTIVE_MODE1,0x18},
	{QSERDES_V8_COM_PLL_CCTRL_ADAPTIVE_MODE1,0x14},
	{QSERDES_V8_COM_LOCK_CMP1_MODE1,0x99},
	{QSERDES_V8_COM_LOCK_CMP2_MODE1,0x07},
	{QSERDES_V8_COM_BIN_VCOCAL_CMP_CODE1_MODE1,0xbe},
	{QSERDES_V8_COM_BIN_VCOCAL_CMP_CODE2_MODE1,0x23},
};

static const struct ufs_tbl_expect hawi_tx_expect[] = {
	{QSERDES_UFS_V8_TX_LANE_MODE_1,0x0c},
	{QSERDES_UFS_V8_TX_RES_CODE_LANE_OFFSET_TX,0x07},
	{QSERDES_UFS_V8_TX_RES_CODE_LANE_OFFSET_RX,0x17},
};

static const struct ufs_tbl_expect hawi_rx_expect[] = {
	{QSERDES_UFS_V8_RX_UCDR_FO_GAIN_RATE2,0x0c},
	{QSERDES_UFS_V8_RX_UCDR_FO_GAIN_RATE4,0x0c},
	{QSERDES_UFS_V8_RX_UCDR_SO_GAIN_RATE4,0x04},
	{QSERDES_UFS_V8_RX_EQ_OFFSET_ADAPTOR_CNTRL1,0x14},
	{QSERDES_UFS_V8_RX_UCDR_PI_CONTROLS,0x07},
	{QSERDES_UFS_V8_RX_OFFSET_ADAPTOR_CNTRL3,0x0e},
	{QSERDES_UFS_V8_RX_UCDR_FASTLOCK_COUNT_HIGH_RATE4,0x02},
	{QSERDES_UFS_V8_RX_UCDR_FASTLOCK_FO_GAIN_RATE4,0x1c},
	{QSERDES_UFS_V8_RX_UCDR_FASTLOCK_SO_GAIN_RATE4,0x06},
	{QSERDES_UFS_V8_RX_VGA_CAL_MAN_VAL,0x8e},
	{QSERDES_UFS_V8_RX_EQU_ADAPTOR_CNTRL4,0x0f},
	{QSERDES_UFS_V8_RX_MODE_RATE_0_1_B4,0xb8},
	{QSERDES_UFS_V8_RX_MODE_RATE4_SA_B7,0x66},
	{QSERDES_UFS_V8_RX_MODE_RATE4_SA_B9,0x1f},
	{QSERDES_UFS_V8_RX_MODE_RATE4_SB_B7,0x66},
	{QSERDES_UFS_V8_RX_MODE_RATE4_SB_B9,0x1f},
	{QSERDES_UFS_V8_RX_MODE_RATE5_SA_B7,0x66},
	{QSERDES_UFS_V8_RX_MODE_RATE5_SA_B9,0x1f},
	{QSERDES_UFS_V8_RX_MODE_RATE5_SB_B7,0x66},
	{QSERDES_UFS_V8_RX_MODE_RATE5_SB_B9,0x1f},
	{QSERDES_UFS_V8_RX_UCDR_SO_SATURATION,0x1f},
	{QSERDES_UFS_V8_RX_TERM_BW_CTRL0,0xfa},
	{QSERDES_UFS_V8_RX_DLL0_FTUNE_CTRL,0x30},
	{QSERDES_UFS_V8_RX_SIGDET_CAL_TRIM,0x77},
};

static const struct ufs_tbl_expect hawi_pcs_expect[] = {
	{QPHY_V7_PCS_UFS_TX_MID_TERM_CTRL1,0x43},
	{QPHY_V7_PCS_UFS_PCS_CTRL1,0x42},
	{QPHY_V7_PCS_UFS_TX_LARGE_AMP_DRV_LVL,0x0f},
	{QPHY_V7_PCS_UFS_RX_SIGDET_CTRL2,0x68},
	{QPHY_V7_PCS_UFS_MULTI_LANE_CTRL1,0x02},
};

static const struct ufs_tbl_expect hawi_g5_pcs_expect[] = {
	{QPHY_V7_PCS_UFS_PLL_CNTL,0x3b},
	{QPHY_V7_PCS_UFS_TX_HSGEAR_CAPABILITY,0x05},
	{QPHY_V7_PCS_UFS_RX_HSGEAR_CAPABILITY,0x05},
};

static bool ufs_tbl_matches(const struct qmp_phy_init_tbl*tbl,int num,
			    const struct ufs_tbl_expect*expect,unsigned count){
	if(!tbl||num<0||(unsigned)num!=count)return false;
	for(unsigned i=0;i<count;i++){
		if(tbl[i].offset!=expect[i].offset||tbl[i].val!=expect[i].value)
			return false;
		if(tbl[i].lane_mask!=0xffU)return false;
	}
	return true;
}

static int qcom_qmp_ufs_selftest(void){
	static bool ran;
	static int result;
	static uint32_t registers[0x4000/sizeof(uint32_t)];
	struct qmp_phy_cfg cfg={
		.rx_linecfg_disable=QPHY_V3_PCS_UFS_LINECFG_DISABLE,
		.has_rx_linecfg=true,
	};
	qcom_qmp_ufs qmp={
		.cfg=&cfg,
		.pcs={.base=(uint8_t*)registers,.length=sizeof(registers)},
	};
	phy lane = {.ops = &qmp_ufs_phy_ops, .private = &qmp, .mode = PHY_MODE_UFS_HS_B};
	device owner = {.status = DEVICE_STARTED};
	phy *lanes[] = {&lane};
	phy_provider provider = {.dev = &owner, .phys = lanes, .count = 1};
	phy_configure_opts_ufs config={.set_rx_linecfg=true};
	const driver*driver;
	of_match*base_match=NULL,*pineapple_match=NULL;
	const struct qmp_phy_cfg*phy_cfg=NULL;
	static const char*const supplies[QMP_UFS_MAX_VREGS]={
		"qmp-ufs-test-vdda-phy","qmp-ufs-test-vdda-pll",
		"qmp-ufs-test-vdd-phy-gdsc","qmp-ufs-test-vdda-qref",
	};
	static regulator_desc descs[QMP_UFS_MAX_VREGS];
	static regulator_config configs[QMP_UFS_MAX_VREGS];
	static regulator_dev*rdevs[QMP_UFS_MAX_VREGS];
	static device reg_dev;
	static struct ufs_reg_fixture fixtures[QMP_UFS_MAX_VREGS];
	static qcom_qmp_ufs reg_qmp;
	unsigned passed=0,failed=0;
	unsigned log_count=0;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	if(ran)return result;
	ran=true;
	driver=driver_find_by_compatible("qcom,sm8650-qmp-ufs-phy",sizeof("qcom,sm8650-qmp-ufs-phy")-1,&base_match);
	check(driver&&driver_find_by_compatible(
		"qcom,ufs-phy-qmp-v4-pineapple",sizeof("qcom,ufs-phy-qmp-v4-pineapple")-1,
		&pineapple_match
	)==driver&&base_match&&pineapple_match&&base_match->data==pineapple_match->data,
		"bind the downstream UFS PHY alias to the SM8650 configuration");
	{
		of_match *hawi_match=NULL,*maili_match=NULL;
		const struct qmp_phy_cfg *hawi, *maili;
		check(driver&&driver_find_by_compatible(
			"qcom,hawi-qmp-ufs-phy",sizeof("qcom,hawi-qmp-ufs-phy")-1,
			&hawi_match)==driver,
			"register the Hawi QMP UFS PHY compatible");
		check(driver&&driver_find_by_compatible(
			"qcom,maili-qmp-ufs-phy",sizeof("qcom,maili-qmp-ufs-phy")-1,
			&maili_match)==driver,
			"publish the Maili QMP UFS PHY compatible");
		hawi=hawi_match?hawi_match->data:NULL;
		maili = maili_match ? maili_match->data : NULL;
		check(hawi && maili && maili != hawi && maili->unsupported &&
		      !qmp_ufs_cfg_supported(maili),
		      "Maili is rejected instead of reusing the Hawi tables");
		check(hawi && qmp_ufs_cfg_supported(hawi),
		      "Hawi keeps a complete PHY configuration");
		check(hawi&&hawi->lanes==2&&hawi->max_supported_gear==UFS_HS_G5&&
		      hawi->offsets&&hawi->offsets->pcs==qmp_ufs_offsets_v7.pcs,
		      "Hawi drives two lanes up to HS-G5 on the v7 layout");
		check(hawi&&hawi->offsets->tx==0x2000&&
		      hawi->offsets->rx==0x2000&&
		      hawi->offsets->tx2==0x3000&&
		      hawi->offsets->rx2==0x3000,
		      "Hawi shares the TX/RX and lane 2 register blocks");
		check(hawi&&hawi->num_vregs==2&&
		      hawi->vreg_list[0].init_load_uA==324000&&
		      hawi->vreg_list[1].init_load_uA==27000,
		      "program the Hawi analog rail loads");
		check(hawi&&ufs_tbl_matches(hawi->tbls.serdes,hawi->tbls.serdes_num,
			hawi_serdes_expect,ARRAY_SIZE(hawi_serdes_expect))&&
		      ufs_tbl_matches(hawi->tbls.tx,hawi->tbls.tx_num,
			hawi_tx_expect,ARRAY_SIZE(hawi_tx_expect))&&
		      ufs_tbl_matches(hawi->tbls.rx,hawi->tbls.rx_num,
			hawi_rx_expect,ARRAY_SIZE(hawi_rx_expect))&&
		      ufs_tbl_matches(hawi->tbls.pcs,hawi->tbls.pcs_num,
			hawi_pcs_expect,ARRAY_SIZE(hawi_pcs_expect)),
		      "replay every Hawi SERDES, TX, RX and PCS entry");
		check(hawi&&hawi->tbls_hs_overlay[0].max_gear==UFS_HS_G5&&
		      ufs_tbl_matches(hawi->tbls_hs_overlay[0].pcs,
			hawi->tbls_hs_overlay[0].pcs_num,
			hawi_g5_pcs_expect,ARRAY_SIZE(hawi_g5_pcs_expect)),
		      "apply the HS-G5 overlay exactly as posted");
		check(hawi&&!hawi->tbls_hs_overlay[1].max_gear,
		      "Hawi has no guessed G4 overlay table");
		check(hawi&&hawi->regs&&
		      hawi->regs[QPHY_START_CTRL]==
		      ufsphy_v7_regs_layout[QPHY_START_CTRL]&&
		      hawi->regs[QPHY_PCS_READY_STATUS]==
		      ufsphy_v7_regs_layout[QPHY_PCS_READY_STATUS]&&
		      hawi->regs[QPHY_SW_RESET]==ufsphy_v7_regs_layout[QPHY_SW_RESET],
		      "Hawi uses the v7 PCS register layout");
		qmp_ufs_block short_window={.base=(uint8_t*)registers,
					    .length=0x2000};
		qmp_ufs_block full_window={.base=(uint8_t*)registers,
					   .length=0x4000};
		check(!qmp_ufs_range_valid(&short_window,0x2000),
		      "a 0x2000 PCS window cannot hold the shared TX block");
		check(qmp_ufs_range_valid(&full_window,0x2000),
		      "a 0x4000 PCS window reaches the shared TX/RX block");
	}
	phy_cfg=base_match?base_match->data:NULL;
	check(phy_cfg&&phy_cfg->num_vregs==2&&
		strcmp(phy_cfg->vreg_list[0].supply,"vdda-phy")==0&&
		strcmp(phy_cfg->vreg_list[1].supply,"vdda-pll")==0,
		"keep the two mainline UFS PHY analog supplies");
	for(unsigned i=0;i<QMP_UFS_MAX_VREGS;i++){
		fixtures[i].index=i;
		fixtures[i].count=&log_count;
		descs[i]=(regulator_desc){.name=supplies[i],.ops=&ufs_reg_ops};
		configs[i]=(regulator_config){.dev=&reg_dev,.driver_data=&fixtures[i]};
		rdevs[i]=regulator_register(&descs[i],&configs[i]);
		reg_qmp.vregs[i]=rdevs[i]?regulator_get(NULL,supplies[i]):NULL;
	}
	check(rdevs[0]&&rdevs[1]&&rdevs[2]&&rdevs[3]&&
		reg_qmp.vregs[0]&&reg_qmp.vregs[1]&&reg_qmp.vregs[2]&&reg_qmp.vregs[3],
		"register the UFS PHY domain, QREF and analog supplies");
	fixtures[0].fail=EIO;
	check(qmp_ufs_enable_regulators(&reg_qmp)==EIO&&
		log_count==5&&fixtures[2].log[0]==2&&fixtures[3].log[1]==3&&
		fixtures[0].log[2]==0&&fixtures[3].log[3]==3&&fixtures[2].log[4]==2&&
		!fixtures[0].enabled&&!fixtures[1].enabled&&
		!fixtures[2].enabled&&!fixtures[3].enabled,
		"enable domain then QREF and unwind them when an analog rail fails");
	fixtures[0].fail=0;
	log_count=0;
	check(qmp_ufs_enable_regulators(&reg_qmp)==0,"enable all UFS PHY supplies");
	check(log_count==4&&fixtures[2].log[0]==2&&fixtures[3].log[1]==3&&
		fixtures[0].log[2]==0&&fixtures[1].log[3]==1&&
		fixtures[0].enabled&&fixtures[1].enabled&&
		fixtures[2].enabled&&fixtures[3].enabled,
		"enable the UFS PHY domain and QREF before the analog rails");
	log_count=0;
	qmp_ufs_disable_regulators(&reg_qmp);
	check(log_count==4&&fixtures[1].log[0]==1&&fixtures[0].log[1]==0&&
		fixtures[3].log[2]==3&&fixtures[2].log[3]==2&&
		!fixtures[0].enabled&&!fixtures[1].enabled&&
		!fixtures[2].enabled&&!fixtures[3].enabled,
		"disable the UFS PHY rails in reverse order");
	for(unsigned i=0;i<QMP_UFS_MAX_VREGS;i++){
		if(reg_qmp.vregs[i])regulator_put(reg_qmp.vregs[i]);
		if(rdevs[i])regulator_unregister(rdevs[i]);
	}
	result = phy_provider_register(&provider);
	if (result)
		return result;
	registers[QPHY_V3_PCS_UFS_LINECFG_DISABLE/sizeof(uint32_t)]=UINT32_MAX;
	config.rx_linecfg_enabled=true;
	check(phy_configure(&lane,&config)==0,"enable QMP v3 UFS RX LineCfg");
	check(!(registers[QPHY_V3_PCS_UFS_LINECFG_DISABLE/sizeof(uint32_t)]&QMP_UFS_RX_LINECFG_DISABLE),"clear QMP v3 RX LineCfg disable bit");
	config.rx_linecfg_enabled=false;
	check(phy_configure(&lane,&config)==0,"disable QMP v3 UFS RX LineCfg");
	check(registers[QPHY_V3_PCS_UFS_LINECFG_DISABLE/sizeof(uint32_t)]&QMP_UFS_RX_LINECFG_DISABLE,"set QMP v3 RX LineCfg disable bit");
	cfg.has_rx_linecfg=false;
	check(phy_configure(&lane,&config)==ENOTSUP,"reject RX LineCfg control on an unsupported PHY");
	check(phy_provider_unregister(&provider) == 0, "unregister QMP UFS test PHY");
	result=failed?EIO:0;
	log_info("=== Qualcomm QMP UFS self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return result;
}

REGISTER_DRIVER_SELFTEST(qcom_qmp_ufs,"qcom-qmp-ufs","Qualcomm QMP UFS self test",qcom_qmp_ufs_selftest,SELFTEST_DEFAULT);
