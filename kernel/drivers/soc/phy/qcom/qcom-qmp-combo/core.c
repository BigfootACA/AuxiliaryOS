/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm QMP USB3/DisplayPort combo PHY, adapted from Linux mainline. */

#define TAG "qcom-qmp-combo-phy"
#include"qcom-qmp-combo.h"

static bool qmp_region_valid(const qmp_region*region,unsigned offset){
	return region&&region->base&&offset<=region->length&&
		sizeof(uint32_t)<=region->length-offset;
}

static int qmp_read(const qmp_region*region,unsigned offset,uint32_t*value){
	if(unlikely(!value||!qmp_region_valid(region,offset)))return ERANGE;
	*value=mmio_read32(region->base+offset);
	return 0;
}

int qmp_write(const qmp_region*region,unsigned offset,uint32_t value){
	if(unlikely(!qmp_region_valid(region,offset)))return ERANGE;
	mmio_write32(region->base+offset,value);
	return 0;
}

int qmp_update(
	const qmp_region*region,unsigned offset,uint32_t mask,
	uint32_t value
){
	uint32_t old;
	int r;
	if((r=qmp_read(region,offset,&old))!=0)return r;
	mmio_write32(region->base+offset,(old&~mask)|(value&mask));
	(void)mmio_read32(region->base+offset);
	return 0;
}

int qmp_poll_set(const qmp_region*region,unsigned offset,uint32_t mask){
	uint32_t value;
	int r;
	for(unsigned elapsed=0;elapsed<QMP_COMBO_TIMEOUT_US;
	elapsed+=QMP_COMBO_POLL_US){
		if((r=qmp_read(region,offset,&value))!=0)return r;
		if(value&mask)return 0;
		usleep(QMP_COMBO_POLL_US);
	}
	return ETIMEDOUT;
}

int qmp_poll_clear(const qmp_region*region,unsigned offset,uint32_t mask){
	uint32_t value;
	int r;
	for(unsigned elapsed=0;elapsed<QMP_COMBO_TIMEOUT_US;
	elapsed+=200U){
		if((r=qmp_read(region,offset,&value))!=0)return r;
		if(!(value&mask))return 0;
		usleep(200U);
	}
	return ETIMEDOUT;
}

int qmp_write_table(
	const qmp_region*region,
	const struct qmp_phy_init_tbl*table,unsigned count,uint8_t lane_mask
){
	if(!table)return count?EINVAL:0;
	for(unsigned i=0;i<count;i++){
		if(!(table[i].lane_mask&lane_mask))continue;
		if(!qmp_region_valid(region,table[i].offset))return ERANGE;
		mmio_write32(region->base+table[i].offset,table[i].val);
	}
	return 0;
}

const qmp_region*qmp_combo_aon_toggle_region(const struct qmp_combo*qmp){
	if(!qmp)return NULL;
	return qmp->aon_toggle.base?&qmp->aon_toggle:&qmp->pcs_aon;
}

static int qmp_validate_table(
	const qmp_region*region,
	const struct qmp_phy_init_tbl*table,unsigned count
){
	if(!table)return count?EINVAL:0;
	for(unsigned i=0;i<count;i++)
		if(!qmp_region_valid(region,table[i].offset))return ERANGE;
	return 0;
}

int qmp_combo_validate(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	int r;
#define VALIDATE(_region,_table,_count) do{ \
	if((r=qmp_validate_table(&qmp->_region,cfg->_table, \
	(unsigned)cfg->_count))!=0)return r; \
}while(0)
	if(unlikely(!cfg||!cfg->regs))return EINVAL;
	VALIDATE(serdes,serdes_tbl,serdes_tbl_num);
	VALIDATE(tx,tx_tbl,tx_tbl_num);
	VALIDATE(tx2,tx_tbl,tx_tbl_num);
	VALIDATE(rx,rx_tbl,rx_tbl_num);
	VALIDATE(rx2,rx_tbl,rx_tbl_num);
	VALIDATE(pcs,pcs_tbl,pcs_tbl_num);
	VALIDATE(pcs_usb,pcs_usb_tbl,pcs_usb_tbl_num);
	VALIDATE(pcs_misc,pcs_misc_tbl,pcs_misc_tbl_num);
	if(qmp->dp_serdes.base){
		VALIDATE(dp_serdes,dp_serdes_tbl,dp_serdes_tbl_num);
		VALIDATE(dp_tx,dp_tx_tbl,dp_tx_tbl_num);
		VALIDATE(dp_tx2,dp_tx_tbl,dp_tx_tbl_num);
	}
#undef VALIDATE
	{
		const qmp_region*aon=qmp_combo_aon_toggle_region(qmp);
		unsigned usb=cfg->regs[QPHY_AON_TOGGLE_ENABLE];
		unsigned dp=cfg->regs[QPHY_DP_AON_TOGGLE_ENABLE];
		if((usb||dp)&&(!qmp_region_valid(aon,usb)||!qmp_region_valid(aon,dp)))
			return ERANGE;
	}
	if(
		!qmp_region_valid(&qmp->com,QPHY_V3_DP_COM_RESET_OVRD_CTRL)||!qmp_region_valid(&qmp->com,QPHY_V3_DP_COM_TYPEC_CTRL)||
		!qmp_region_valid(&qmp->pcs,cfg->regs[QPHY_SW_RESET])||!qmp_region_valid(&qmp->pcs,cfg->regs[QPHY_START_CTRL])||
		!qmp_region_valid(&qmp->pcs,cfg->regs[QPHY_PCS_STATUS])||
		!qmp_region_valid(&qmp->pcs,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL])
	)return ERANGE;
	return 0;
}

int qmp_combo_dp_serdes_init(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	const struct qmp_phy_init_tbl*table=NULL;
	unsigned count=0;
	int r;
	if((r=qmp_write_table(&qmp->dp_serdes,cfg->dp_serdes_tbl,(unsigned)cfg->dp_serdes_tbl_num,0xff))!=0)return r;
	switch(qmp->dp_opts.link_rate){
		case 1620:table=cfg->serdes_tbl_rbr,count=(unsigned)cfg->serdes_tbl_rbr_num;break;
		case 2700:table=cfg->serdes_tbl_hbr,count=(unsigned)cfg->serdes_tbl_hbr_num;break;
		case 5400:table=cfg->serdes_tbl_hbr2,count=(unsigned)cfg->serdes_tbl_hbr2_num;break;
		case 8100:table=cfg->serdes_tbl_hbr3,count=(unsigned)cfg->serdes_tbl_hbr3_num;break;
		default:return EINVAL;
	}
	return qmp_write_table(&qmp->dp_serdes,table,count,0xff);
}

void qmp_v3_dp_aux_init(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	(void)qmp_write(
		&qmp->dp_phy,QSERDES_DP_PHY_PD_CTL,
		DP_PHY_PD_CTL_PWRDN|DP_PHY_PD_CTL_AUX_PWRDN|
		DP_PHY_PD_CTL_PLL_PWRDN|DP_PHY_PD_CTL_DP_CLAMP_EN
	);
	(void)qmp_write(
		&qmp->dp_serdes,cfg->regs[QPHY_COM_BIAS_EN_CLKBUFLR_EN],
		QSERDES_V3_COM_BIAS_EN|QSERDES_V3_COM_BIAS_EN_MUX|
		QSERDES_V3_COM_CLKBUF_L_EN|QSERDES_V3_COM_EN_SYSCLK_TX_SEL
	);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_PD_CTL,DP_PHY_PD_CTL_PSR_PWRDN);
	(void)qmp_write(
		&qmp->dp_phy,QSERDES_DP_PHY_PD_CTL,
		DP_PHY_PD_CTL_PWRDN|DP_PHY_PD_CTL_AUX_PWRDN|
		DP_PHY_PD_CTL_LANE_0_1_PWRDN|DP_PHY_PD_CTL_LANE_2_3_PWRDN|
		DP_PHY_PD_CTL_PLL_PWRDN|DP_PHY_PD_CTL_DP_CLAMP_EN
	);
	(void)qmp_write(
		&qmp->dp_serdes,cfg->regs[QPHY_COM_BIAS_EN_CLKBUFLR_EN],
		QSERDES_V3_COM_BIAS_EN|QSERDES_V3_COM_BIAS_EN_MUX|
		QSERDES_V3_COM_CLKBUF_R_EN|QSERDES_V3_COM_CLKBUF_L_EN|
		QSERDES_V3_COM_EN_SYSCLK_TX_SEL|QSERDES_V3_COM_CLKBUF_RX_DRIVE_L
	);
	static const uint8_t aux[]={0x00,0x13,0x24,0x00,0x0a,0x26,0x0a,0x03,0xbb,0x03};
	for(unsigned i=0;i<ARRAYLEN(aux);i++)
		(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_AUX_CFG0+i*4U,aux[i]);
	qmp->dp_aux_cfg=0;
	(void)qmp_write(
		&qmp->dp_phy,QSERDES_V3_DP_PHY_AUX_INTERRUPT_MASK,
		PHY_AUX_STOP_ERR_MASK|PHY_AUX_DEC_ERR_MASK|PHY_AUX_SYNC_ERR_MASK|
		PHY_AUX_ALIGN_ERR_MASK|PHY_AUX_REQ_ERR_MASK
	);
}

void qmp_v4_dp_aux_init(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	(void)qmp_write(
		&qmp->dp_phy,QSERDES_DP_PHY_PD_CTL,
		DP_PHY_PD_CTL_PWRDN|DP_PHY_PD_CTL_PSR_PWRDN|
		DP_PHY_PD_CTL_AUX_PWRDN|DP_PHY_PD_CTL_PLL_PWRDN|
		DP_PHY_PD_CTL_DP_CLAMP_EN
	);
	(void)qmp_write(&qmp->dp_serdes,cfg->regs[QPHY_COM_BIAS_EN_CLKBUFLR_EN],0x17);
	static const uint8_t aux[]={0x00,0x13,0xa4,0x00,0x0a,0x26,0x0a,0x03,0xb7,0x03};
	for(unsigned i=0;i<ARRAYLEN(aux);i++)
		(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_AUX_CFG0+i*4U,aux[i]);
	qmp->dp_aux_cfg=0;
	(void)qmp_write(
		&qmp->dp_phy,QSERDES_V4_DP_PHY_AUX_INTERRUPT_MASK,
		PHY_AUX_STOP_ERR_MASK|PHY_AUX_DEC_ERR_MASK|PHY_AUX_SYNC_ERR_MASK|
		PHY_AUX_ALIGN_ERR_MASK|PHY_AUX_REQ_ERR_MASK
	);
}

void qmp_v8_dp_aux_init(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	(void)qmp_write(
		&qmp->dp_phy,QSERDES_DP_PHY_PD_CTL,
		DP_PHY_PD_CTL_PWRDN|DP_PHY_PD_CTL_PSR_PWRDN|
		DP_PHY_PD_CTL_AUX_PWRDN|DP_PHY_PD_CTL_PLL_PWRDN|
		DP_PHY_PD_CTL_DP_CLAMP_EN
	);
	(void)qmp_write(&qmp->dp_serdes,cfg->regs[QPHY_COM_BIAS_EN_CLKBUFLR_EN],0x1c);
	static const uint8_t aux[]={0x00,0x13,0x06,0x00,0x0a,0x26,0x0a,0x03,0xb7,0x03};
	for(unsigned i=0;i<ARRAYLEN(aux);i++)
		(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_AUX_CFG0+i*4U,aux[i]);
	qmp->dp_aux_cfg=0;
	(void)qmp_write(
		&qmp->dp_phy,QSERDES_V4_DP_PHY_AUX_INTERRUPT_MASK,
		PHY_AUX_STOP_ERR_MASK|PHY_AUX_DEC_ERR_MASK|PHY_AUX_SYNC_ERR_MASK|
		PHY_AUX_ALIGN_ERR_MASK|PHY_AUX_REQ_ERR_MASK
	);
}

static int qmp_combo_configure_dp_swing(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	unsigned voltage=0,pre=0;
	uint8_t voltage_cfg,pre_cfg;
	int r;
	if(
		!qmp->dp_opts.lanes||qmp->dp_opts.lanes>4||!cfg->swing_hbr_rbr||!cfg->swing_hbr3_hbr2||
		!cfg->pre_emphasis_hbr_rbr||!cfg->pre_emphasis_hbr3_hbr2
	)
		return EINVAL;
	for(unsigned i=0;i<qmp->dp_opts.lanes;i++){
		if(qmp->dp_opts.voltage[i]>3||qmp->dp_opts.pre[i]>3)return EINVAL;
		if(qmp->dp_opts.voltage[i]>voltage)voltage=qmp->dp_opts.voltage[i];
		if(qmp->dp_opts.pre[i]>pre)pre=qmp->dp_opts.pre[i];
	}
	if(qmp->dp_opts.link_rate<=2700){
		voltage_cfg=(*cfg->swing_hbr_rbr)[voltage][pre];
		pre_cfg=(*cfg->pre_emphasis_hbr_rbr)[voltage][pre];
	}else{
		voltage_cfg=(*cfg->swing_hbr3_hbr2)[voltage][pre];
		pre_cfg=(*cfg->pre_emphasis_hbr3_hbr2)[voltage][pre];
	}
	if(voltage_cfg==0xff&&pre_cfg==0xff)return EINVAL;
	voltage_cfg|=DP_PHY_TXn_TX_DRV_LVL_MUX_EN;
	pre_cfg|=DP_PHY_TXn_TX_EMP_POST1_LVL_MUX_EN;
	if((r=qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TX_DRV_LVL],voltage_cfg))!=0)return r;
	if((r=qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TX_EMP_POST1_LVL],pre_cfg))!=0)return r;
	if((r=qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TX_DRV_LVL],voltage_cfg))!=0)return r;
	if((r=qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TX_EMP_POST1_LVL],pre_cfg))!=0)return r;
	return 0;
}

void qmp_v3_configure_dp_tx(struct qmp_combo*qmp){
	uint32_t bias,driver;
	if(qmp_combo_configure_dp_swing(qmp)!=0)return;
	if(qmp->dp_opts.lanes==1)bias=0x3e,driver=0x13;
	else bias=0x3f,driver=0x10;
	(void)qmp_write(&qmp->dp_tx,QSERDES_V3_TX_HIGHZ_DRVR_EN,driver);
	(void)qmp_write(&qmp->dp_tx,QSERDES_V3_TX_TRANSCEIVER_BIAS_EN,bias);
	(void)qmp_write(&qmp->dp_tx2,QSERDES_V3_TX_HIGHZ_DRVR_EN,driver);
	(void)qmp_write(&qmp->dp_tx2,QSERDES_V3_TX_TRANSCEIVER_BIAS_EN,bias);
}

bool qmp_combo_configure_dp_mode(struct qmp_combo*qmp){
	uint32_t value=DP_PHY_PD_CTL_PWRDN|DP_PHY_PD_CTL_AUX_PWRDN|
		DP_PHY_PD_CTL_PLL_PWRDN|DP_PHY_PD_CTL_DP_CLAMP_EN;
	if(qmp->dp_opts.lanes==4||qmp->reverse)value|=DP_PHY_PD_CTL_LANE_0_1_PWRDN;
	if(qmp->dp_opts.lanes==4||!qmp->reverse)value|=DP_PHY_PD_CTL_LANE_2_3_PWRDN;
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_PD_CTL,value);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_MODE,qmp->reverse?0x4c:0x5c);
	return qmp->reverse;
}

int qmp_v3_configure_dp_clocks(struct qmp_combo*qmp){
	uint32_t divider;
	switch(qmp->dp_opts.link_rate){
		case 1620:case 2700:divider=1;break;
		case 5400:divider=2;break;
		case 8100:divider=0;break;
		default:return EINVAL;
	}
	return qmp_write(&qmp->dp_phy,qmp->cfg->regs[QPHY_DP_PHY_VCO_DIV],divider);
}

int qmp_v3_configure_dp_phy(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	int r;
	qmp_combo_configure_dp_mode(qmp);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V3_DP_PHY_TX0_TX1_LANE_CTL,0x05);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V3_DP_PHY_TX2_TX3_LANE_CTL,0x05);
	if((r=qmp_v3_configure_dp_clocks(qmp))!=0)return r;
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_AUX_CFG2,0x04);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x01);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x05);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x01);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x09);
	(void)qmp_write(&qmp->dp_serdes,cfg->regs[QPHY_COM_RESETSM_CNTRL],0x20);
	if((r=qmp_poll_set(&qmp->dp_serdes,cfg->regs[QPHY_COM_C_READY_STATUS],BIT(0)))!=0)return r;
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x19);
	if((r=qmp_poll_set(&qmp->dp_phy,cfg->regs[QPHY_DP_PHY_STATUS],BIT(1)))!=0)
		return r;
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x18);
	usleep(2000);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x19);
	return qmp_poll_set(&qmp->dp_phy,cfg->regs[QPHY_DP_PHY_STATUS],BIT(1));
}

int qmp_v3_calibrate_dp_phy(struct qmp_combo*qmp){
	static const uint8_t values[]={0x13,0x23,0x1d};
	qmp->dp_aux_cfg=(qmp->dp_aux_cfg+1U)%ARRAYLEN(values);
	return qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_AUX_CFG1,values[qmp->dp_aux_cfg]);
}

void qmp_v4_configure_dp_tx(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TX_DRV_LVL],0x27);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TX_DRV_LVL],0x27);
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TX_EMP_POST1_LVL],0x20);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TX_EMP_POST1_LVL],0x20);
	(void)qmp_combo_configure_dp_swing(qmp);
}

int qmp_v8_configure_dp_clocks(struct qmp_combo*qmp){
	uint32_t divider;
	switch(qmp->dp_opts.link_rate){
		case 1620:case 5400:divider=4;break;
		case 2700:divider=2;break;
		case 8100:divider=3;break;
		default:return EINVAL;
	}
	if(qmp_write(&qmp->dp_phy,qmp->cfg->regs[QPHY_DP_PHY_VCO_DIV],divider))
		return ERANGE;
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x09);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V8_DP_PHY_AUXLESS_SETUP_CYC,0x04);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V8_DP_PHY_AUXLESS_SILENCE_CYC,0x08);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V8_DP_PHY_LFPS_CYC,0x08);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V8_DP_PHY_LFPS_PERIOD,0x11);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V8_DP_PHY_TSYNC_OVRD,0x3e);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V8_DP_PHY_TX2_TX3_LANE_CTL,0x05);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V8_DP_PHY_TX0_TX1_LANE_CTL,0x05);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V8_DP_PHY_AUXLESS_CFG1,0x01);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V8_DP_PHY_LN0_DRV_LVL,0x1f);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V8_DP_PHY_LN1_DRV_LVL,0x1f);
	return 0;
}
