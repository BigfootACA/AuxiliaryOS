/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "qcom-qmp-combo-phy"
#include"qcom-qmp-combo.h"
#include<kernel/task/wait-event.h>

static void qmp_trace(struct qmp_combo *qmp, const char *fmt, ...)
{
	va_list arguments;

	if (!device_trace_probe_enabled(qmp->dev))
		return;
	va_start(arguments, fmt);
	dev_vprintf(qmp->dev, LOG_INFO, fmt, arguments);
	va_end(arguments);
}

static int qmp_v456_configure_dp_phy(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	int r;
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG_1,0x0f);
	qmp_combo_configure_dp_mode(qmp);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_AUX_CFG1,0x13);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_AUX_CFG2,0xa4);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V4_DP_PHY_TX0_TX1_LANE_CTL,0x05);
	(void)qmp_write(&qmp->dp_phy,QSERDES_V4_DP_PHY_TX2_TX3_LANE_CTL,0x05);
	if(!cfg->configure_dp_clocks)return EINVAL;
	if((r=cfg->configure_dp_clocks(qmp))!=0)return r;
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x01);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x05);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x01);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x09);
	(void)qmp_write(&qmp->dp_serdes,cfg->regs[QPHY_COM_RESETSM_CNTRL],0x20);
	if((r=qmp_poll_set(&qmp->dp_serdes,cfg->regs[QPHY_COM_C_READY_STATUS],BIT(0)))!=0)return r;
	if((r=qmp_poll_set(&qmp->dp_serdes,cfg->regs[QPHY_COM_CMN_STATUS],BIT(0)))!=0)return r;
	if((r=qmp_poll_set(&qmp->dp_serdes,cfg->regs[QPHY_COM_CMN_STATUS],BIT(1)))!=0)return r;
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x19);
	if((r=qmp_poll_set(&qmp->dp_phy,cfg->regs[QPHY_DP_PHY_STATUS],BIT(0)))!=0)return r;
	return qmp_poll_set(&qmp->dp_phy,cfg->regs[QPHY_DP_PHY_STATUS],BIT(1));
}

int qmp_v4_configure_dp_phy(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	uint32_t bias0,driver0,bias1,driver1;
	int r;
	if((r=qmp_v456_configure_dp_phy(qmp))!=0)return r;
	if(qmp->dp_opts.lanes==1){
		bias0=qmp->reverse?0x3e:0x15,bias1=qmp->reverse?0x15:0x3e;
		driver0=qmp->reverse?0x13:0x10,driver1=qmp->reverse?0x10:0x13;
	}else if(qmp->dp_opts.lanes==2){
		bias0=qmp->reverse?0x3f:0x15,bias1=qmp->reverse?0x15:0x3f;
		driver0=driver1=0x10;
	}else bias0=bias1=0x3f,driver0=driver1=0x10;
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_HIGHZ_DRVR_EN],driver0);
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TRANSCEIVER_BIAS_EN],bias0);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_HIGHZ_DRVR_EN],driver1);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TRANSCEIVER_BIAS_EN],bias1);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x18);
	usleep(2000);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x19);
	if((r=qmp_poll_set(&qmp->dp_phy,cfg->regs[QPHY_DP_PHY_STATUS],BIT(1)))!=0)return r;
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TX_POL_INV],0x0a);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TX_POL_INV],0x0a);
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TX_DRV_LVL],0x27);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TX_DRV_LVL],0x27);
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TX_EMP_POST1_LVL],0x20);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TX_EMP_POST1_LVL],0x20);
	return 0;
}

int qmp_v8_configure_dp_phy(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	uint32_t bias0,driver0,bias1,driver1;
	int r;
	if((r=qmp_v456_configure_dp_phy(qmp))!=0)return r;
	if(qmp->dp_opts.lanes==1){
		bias0=qmp->reverse?0x3e:0x15,bias1=qmp->reverse?0x15:0x3e;
		driver0=qmp->reverse?0x13:0x10,driver1=qmp->reverse?0x10:0x13;
	}else if(qmp->dp_opts.lanes==2){
		bias0=qmp->reverse?0x3f:0x15,bias1=qmp->reverse?0x15:0x3f;
		driver0=driver1=0x10;
	}else bias0=bias1=0x3f,driver0=driver1=0x34;
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_HIGHZ_DRVR_EN],driver0);
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TRANSCEIVER_BIAS_EN],bias0);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_HIGHZ_DRVR_EN],driver1);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TRANSCEIVER_BIAS_EN],bias1);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x08);
	usleep(100);
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_CFG,0x09);
	usleep(500);
	if((r=qmp_poll_set(&qmp->dp_phy,cfg->regs[QPHY_DP_PHY_STATUS],BIT(1)))!=0)return r;
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TX_DRV_LVL],0x00);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TX_DRV_LVL],0x00);
	(void)qmp_write(&qmp->dp_tx,cfg->regs[QPHY_TX_TX_EMP_POST1_LVL],0x2b);
	(void)qmp_write(&qmp->dp_tx2,cfg->regs[QPHY_TX_TX_EMP_POST1_LVL],0x2b);
	return 0;
}

int qmp_v4_calibrate_dp_phy(struct qmp_combo*qmp){
	static const uint8_t values[]={0x20,0x13,0x23,0x1d};
	qmp->dp_aux_cfg=(qmp->dp_aux_cfg+1U)%ARRAYLEN(values);
	return qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_AUX_CFG1,values[qmp->dp_aux_cfg]);
}

static void qmp_combo_disable_clocks(struct qmp_combo*qmp){
	for(unsigned i=QMP_COMBO_MAX_CLOCKS;i;i--)
		if(qmp->clks[i-1])clk_disable_unprepare(qmp->clks[i-1]);
	if(qmp->ref_clk_src)clk_disable_unprepare(qmp->ref_clk_src);
}

static int qmp_combo_enable_clocks(struct qmp_combo*qmp){
	int r;
	if(qmp->ref_clk_src){
		dev_verbose(qmp->dev,"QMP combo init: reference source clock begin");
		if((r=clk_prepare_enable(qmp->ref_clk_src))!=0)return r;
		dev_verbose(qmp->dev,"QMP combo init: reference source clock complete");
	}
	for(unsigned i=0;i<QMP_COMBO_MAX_CLOCKS;i++)if(qmp->clks[i]){
		dev_verbose(qmp->dev,"QMP combo init: clock %u begin",i);
		if((r=clk_prepare_enable(qmp->clks[i]))!=0){
			while(i--)if(qmp->clks[i])clk_disable_unprepare(qmp->clks[i]);
			if(qmp->ref_clk_src)clk_disable_unprepare(qmp->ref_clk_src);
			return r;
		}
		dev_verbose(qmp->dev,"QMP combo init: clock %u complete",i);
	}
	return 0;
}

static void qmp_combo_disable_regulators(struct qmp_combo*qmp){
	for(unsigned i=qmp->num_vregs;i;i--)
		(void)regulator_disable(qmp->vregs[i-1]);
}

static int qmp_combo_enable_regulators(struct qmp_combo*qmp){
	int r;
	for(unsigned i=0;i<qmp->num_vregs;i++){
		if((r=regulator_enable(qmp->vregs[i]))!=0){
			while(i)(void)regulator_disable(qmp->vregs[--i]);
			return r;
		}
	}
	return 0;
}

static void qmp_combo_assert_resets(struct qmp_combo*qmp){
	for(unsigned step=0;step<qmp->num_resets;step++){
		unsigned int i = step;
		(void)reset_control_assert(qmp->resets[i]);
	}
}

static int qmp_combo_set_resets(struct qmp_combo*qmp,bool asserted){
	int r;
	for(unsigned step=0;step<qmp->num_resets;step++){
		unsigned int i = asserted ? step : qmp->num_resets - 1U - step;
		dev_verbose(qmp->dev,"QMP combo init: reset %u %s begin",i,asserted?"assert":"deassert");
		qmp_trace(qmp, "QMP reset %u %s begin", i, asserted ? "assert" : "deassert");
		if(asserted)r=reset_control_assert(qmp->resets[i]);
		else r=reset_control_deassert(qmp->resets[i]);
		if(r){
			if(!asserted)qmp_combo_assert_resets(qmp);
			return r;
		}
		dev_verbose(qmp->dev,"QMP combo init: reset %u %s complete",i,asserted?"assert":"deassert");
		qmp_trace(qmp, "QMP reset %u %s complete", i, asserted ? "assert" : "deassert");
	}
	return 0;
}

static int qmp_combo_common_get(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	uint32_t value=qmp->hw_portselect_active?0:SW_PORTSELECT_MUX;
	int r;
	if(qmp->common_users){
		qmp->common_users++;
		return 0;
	}
	dev_verbose(qmp->dev,"QMP combo init: regulators begin");
	if((r=qmp_combo_enable_regulators(qmp))!=0)return r;
	dev_verbose(qmp->dev,"QMP combo init: regulators complete");
	qmp_trace(qmp, "QMP regulators/GDSC enabled");
	if((r=qmp_combo_set_resets(qmp,true))!=0)goto fail_vregs;
	if((r=qmp_combo_set_resets(qmp,false))!=0)goto fail_vregs;
	dev_verbose(qmp->dev,"QMP combo init: common clocks begin");
	if((r=qmp_combo_enable_clocks(qmp))!=0)goto fail_resets;
	dev_verbose(qmp->dev,"QMP combo init: common clocks complete");
	qmp_trace(qmp, "QMP common clocks enabled");
	dev_verbose(qmp->dev,"QMP combo init: pipe clock begin");
	if((r=clk_prepare_enable(qmp->pipe_clk))!=0)goto fail_clocks;
	dev_verbose(qmp->dev,"QMP combo init: pipe clock complete");
	qmp_trace(qmp, "QMP pipe clock enabled");
	dev_verbose(qmp->dev,"QMP combo init: common registers begin");
	if((r=qmp_update(&qmp->com,QPHY_V3_DP_COM_POWER_DOWN_CTRL,SW_PWRDN,SW_PWRDN))!=0)goto fail_pipe;
	r=qmp_update(
		&qmp->com,QPHY_V3_DP_COM_RESET_OVRD_CTRL,
		SW_DPPHY_RESET_MUX|SW_DPPHY_RESET|SW_USB3PHY_RESET_MUX|SW_USB3PHY_RESET,
		SW_DPPHY_RESET_MUX|SW_DPPHY_RESET|SW_USB3PHY_RESET_MUX|SW_USB3PHY_RESET
	);
	if(r)goto fail_pipe;
	if(cfg->regs[QPHY_AON_TOGGLE_ENABLE]){
		const qmp_region*aon=qmp_combo_aon_toggle_region(qmp);
		if(aon&&aon->base){
			(void)qmp_update(aon,cfg->regs[QPHY_AON_TOGGLE_ENABLE],1,0);
			(void)qmp_update(aon,cfg->regs[QPHY_DP_AON_TOGGLE_ENABLE],1,0);
		}
	}
	if(!qmp->hw_portselect_active&&qmp->reverse)value|=SW_PORTSELECT_VAL;
	if(cfg->invert_cc_polarity)value|=INVERT_CC_POLARITY;
	if((r=qmp_write(&qmp->com,QPHY_V3_DP_COM_TYPEC_CTRL,value))!=0)
		goto fail_pipe;
	switch(qmp->qmpphy_mode){
		case QMPPHY_MODE_DP_ONLY:
			(void)qmp_write(&qmp->com,QPHY_V3_DP_COM_PHY_MODE_CTRL,DP_MODE);
			(void)qmp_update(&qmp->com,QPHY_V3_DP_COM_RESET_OVRD_CTRL,SW_DPPHY_RESET_MUX|SW_DPPHY_RESET,0);
			break;
		case QMPPHY_MODE_USB3_ONLY:
			(void)qmp_write(&qmp->com,QPHY_V3_DP_COM_PHY_MODE_CTRL,USB3_MODE);
			(void)qmp_update(&qmp->com,QPHY_V3_DP_COM_RESET_OVRD_CTRL,SW_USB3PHY_RESET_MUX|SW_USB3PHY_RESET,0);
			break;
		default:
			(void)qmp_write(&qmp->com,QPHY_V3_DP_COM_PHY_MODE_CTRL,USB3_MODE|DP_MODE);
			(void)qmp_update(
				&qmp->com,QPHY_V3_DP_COM_RESET_OVRD_CTRL,
				SW_DPPHY_RESET_MUX|SW_DPPHY_RESET|SW_USB3PHY_RESET_MUX|
				SW_USB3PHY_RESET,0
			);
			break;
	}
	(void)qmp_update(&qmp->com,QPHY_V3_DP_COM_SWI_CTRL,3,0);
	(void)qmp_update(&qmp->com,QPHY_V3_DP_COM_SW_RESET,SW_RESET,0);
	if((r=qmp_update(&qmp->pcs,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL],SW_PWRDN,SW_PWRDN))!=0)goto fail_pipe;
	qmp->common_users=1;
	dev_verbose(qmp->dev,"QMP combo init: common registers complete");
	qmp_trace(qmp, "QMP common registers ready");
	return 0;
fail_pipe:
	clk_disable_unprepare(qmp->pipe_clk);
fail_clocks:
	qmp_combo_disable_clocks(qmp);
fail_resets:
	qmp_combo_assert_resets(qmp);
fail_vregs:
	qmp_combo_disable_regulators(qmp);
	return r;
}

static void qmp_combo_common_put(struct qmp_combo*qmp){
	if(!qmp->common_users||--qmp->common_users)return;
	qmp_combo_assert_resets(qmp);
	clk_disable_unprepare(qmp->pipe_clk);
	qmp_combo_disable_clocks(qmp);
	qmp_combo_disable_regulators(qmp);
}

int qmp_combo_usb_init(phy*lane){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	r=qmp_combo_common_get(qmp);
	if(!r)qmp->usb_initialized=true;
	mutex_unlock(&qmp->lock);
	return r;
}

static void qmp_combo_usb_power_off_locked(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	if(!qmp->usb_powered)return;
	(void)qmp_update(&qmp->pcs,cfg->regs[QPHY_SW_RESET],SW_RESET,SW_RESET);
	(void)qmp_update(&qmp->pcs,cfg->regs[QPHY_START_CTRL],SERDES_START|PCS_START,0);
	(void)qmp_update(&qmp->pcs,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL],SW_PWRDN,0);
	qmp->usb_powered=false;
}

void qmp_combo_usb_exit(phy*lane){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	if(!qmp||mutex_lock(&qmp->lock)!=0)return;
	qmp_combo_usb_power_off_locked(qmp);
	qmp_combo_common_put(qmp);
	qmp->usb_initialized=false;
	mutex_unlock(&qmp->lock);
}

static int qmp_combo_usb_power_on_locked(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg;
	int r;
	if (qmp->qmpphy_mode == QMPPHY_MODE_DP_ONLY)
		return EBUSY;
	cfg=qmp->cfg;
	dev_verbose(qmp->dev,"QMP combo power on: register tables begin");
	qmp_trace(qmp, "QMP USB register tables begin");
#define WRITE_TABLE(_region,_table,_count,_mask) do{ \
	r=qmp_write_table(&qmp->_region,cfg->_table,(unsigned)cfg->_count,_mask); \
	if(r)return r; \
}while(0)
	WRITE_TABLE(serdes,serdes_tbl,serdes_tbl_num,0xff);
	WRITE_TABLE(tx,tx_tbl,tx_tbl_num,1);
	WRITE_TABLE(tx2,tx_tbl,tx_tbl_num,2);
	WRITE_TABLE(rx,rx_tbl,rx_tbl_num,1);
	WRITE_TABLE(rx2,rx_tbl,rx_tbl_num,2);
	WRITE_TABLE(pcs,pcs_tbl,pcs_tbl_num,0xff);
	WRITE_TABLE(pcs_misc,pcs_misc_tbl,pcs_misc_tbl_num,0xff);
	WRITE_TABLE(pcs_usb,pcs_usb_tbl,pcs_usb_tbl_num,0xff);
#undef WRITE_TABLE
	dev_verbose(qmp->dev,"QMP combo power on: register tables complete");
	qmp_trace(qmp, "QMP USB register tables complete");
	if(cfg->has_pwrdn_delay)usleep(15);
	if((r=qmp_update(&qmp->pcs,cfg->regs[QPHY_SW_RESET],SW_RESET,0))!=0)return r;
	qmp_trace(qmp, "QMP USB SW_RESET cleared");
	if((r=qmp_update(&qmp->pcs,cfg->regs[QPHY_START_CTRL],SERDES_START|PCS_START,SERDES_START|PCS_START))!=0)return r;
	qmp_trace(qmp, "QMP USB START_CTRL set");
	if((r=qmp_poll_clear(&qmp->pcs,cfg->regs[QPHY_PCS_STATUS],PHYSTATUS))!=0){
		uint32_t status=0;
		(void)qmp_read(&qmp->pcs,cfg->regs[QPHY_PCS_STATUS],&status);
		qmp_trace(qmp, "QMP USB PHYSTATUS timeout status=%#x", status);
		dev_err(
			qmp->dev,"QMP combo USB PHY initialization timed out: "
			"status %#x pipe clock %llu Hz",status,
			(unsigned long long)clk_get_rate(qmp->pipe_clk)
		);
		return r;
	}
	{
		u32 status = 0;
		(void)qmp_read(&qmp->pcs, cfg->regs[QPHY_PCS_STATUS], &status);
		qmp_trace(qmp, "QMP USB PHYSTATUS clear status=%#x", status);
	}
	qmp->usb_powered=true;
	dev_verbose(qmp->dev,"QMP combo power on: PHY ready");
	return 0;
}

int qmp_combo_usb_power_on(phy*lane){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	r=qmp_combo_usb_power_on_locked(qmp);
	mutex_unlock(&qmp->lock);
	return r;
}

void qmp_combo_usb_power_off(phy*lane){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	if(!qmp||mutex_lock(&qmp->lock)!=0)return;
	qmp_combo_usb_power_off_locked(qmp);
	mutex_unlock(&qmp->lock);
}

int qmp_combo_usb_set_mode(phy*lane,phy_mode mode,unsigned submode){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	bool reverse;
	int r;
	if(unlikely(!qmp))return EINVAL;
	if(mode<PHY_MODE_USB_HOST||mode>PHY_MODE_USB_OTG)return ENOTSUP;
	if(submode>PHY_USB_ORIENTATION_REVERSE)return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	if(submode==PHY_USB_ORIENTATION_UNKNOWN||qmp->requested_orientation!=TYPEC_ORIENTATION_NONE)r=0;
	else{
		reverse=submode==PHY_USB_ORIENTATION_REVERSE;
		r=qmp_combo_reconfigure_locked(qmp,reverse,qmp->qmpphy_mode);
	}
	if(!r)qmp->usb_mode=mode;
	mutex_unlock(&qmp->lock);
	return r;
}

int qmp_combo_dp_init(phy*lane){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	r=qmp_combo_common_get(qmp);
	if(!r){
		if(qmp->cfg->dp_aux_init)qmp->cfg->dp_aux_init(qmp);
		else r=ENOTSUP;
		if(r)qmp_combo_common_put(qmp);
	}
	mutex_unlock(&qmp->lock);
	return r;
}

static void qmp_combo_dp_power_off_locked(struct qmp_combo*qmp){
	if(!qmp->dp_powered)return;
	(void)qmp_write(&qmp->dp_phy,QSERDES_DP_PHY_PD_CTL,DP_PHY_PD_CTL_PSR_PWRDN);
	qmp->dp_powered=false;
}

void qmp_combo_dp_exit(phy*lane){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	if(!qmp||mutex_lock(&qmp->lock)!=0)return;
	qmp_combo_dp_power_off_locked(qmp);
	qmp_combo_common_put(qmp);
	mutex_unlock(&qmp->lock);
}

static int qmp_combo_dp_power_on_locked(struct qmp_combo*qmp){
	const struct qmp_phy_cfg*cfg;
	int r;
	if (!qmp->dp_lane_limit)
		return ENODEV;
	if (!qmp->dp_opts.lanes || qmp->dp_opts.lanes > qmp->dp_lane_limit)
		return EINVAL;
	cfg=qmp->cfg;
	if(!cfg->dp_serdes_tbl||!cfg->dp_tx_tbl||!cfg->configure_dp_tx||
		!cfg->configure_dp_phy)return ENOTSUP;
	if((r=qmp_combo_dp_serdes_init(qmp))!=0)return r;
	if((r=qmp_write_table(&qmp->dp_tx,cfg->dp_tx_tbl,(unsigned)cfg->dp_tx_tbl_num,1))!=0)return r;
	if((r=qmp_write_table(&qmp->dp_tx2,cfg->dp_tx_tbl,(unsigned)cfg->dp_tx_tbl_num,2))!=0)return r;
	cfg->configure_dp_tx(qmp);
	r=cfg->configure_dp_phy(qmp);
	if(!r)qmp->dp_powered=true;
	return r;
}

int qmp_combo_dp_power_on(phy*lane){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	r=qmp_combo_dp_power_on_locked(qmp);
	mutex_unlock(&qmp->lock);
	return r;
}

void qmp_combo_dp_power_off(phy*lane){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	if(!qmp||mutex_lock(&qmp->lock)!=0)return;
	qmp_combo_dp_power_off_locked(qmp);
	mutex_unlock(&qmp->lock);
}

int qmp_combo_dp_configure(phy*lane,const void*options){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	const phy_configure_opts_dp*opts=options;
	int r=0;
	if(unlikely(!qmp||!opts))return EINVAL;
	if(
		(opts->link_rate!=1620&&opts->link_rate!=2700&&opts->link_rate!=5400&&opts->link_rate!=8100)||
		(opts->lanes!=1&&opts->lanes!=2&&opts->lanes!=4)
	)return EINVAL;
	for(unsigned i=0;i<opts->lanes;i++)
		if(opts->voltage[i]>3||opts->pre[i]>3||opts->voltage[i]+opts->pre[i]>3)return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	if (!qmp->dp_lane_limit)
		r = ENODEV;
	else if (opts->lanes > qmp->dp_lane_limit)
		r = EINVAL;
	else if (qmp->dp_powered && (opts->lanes != qmp->dp_opts.lanes ||
				     opts->link_rate != qmp->dp_opts.link_rate))
		r = EBUSY;
	if (r) {
		mutex_unlock(&qmp->lock);
		return r;
	}
	qmp->dp_opts=*opts;
	if(qmp->dp_powered&&opts->set_voltages){
		if(qmp->cfg->configure_dp_tx)qmp->cfg->configure_dp_tx(qmp);
		else r=ENOTSUP;
	}
	qmp->dp_opts.set_voltages=false;
	mutex_unlock(&qmp->lock);
	return r;
}

static bool qmp_combo_mode_has_usb(enum qmpphy_mode mode){
	return mode==QMPPHY_MODE_USB3_ONLY||mode==QMPPHY_MODE_USB3DP;
}

static bool qmp_combo_mode_has_dp(enum qmpphy_mode mode){
	return mode==QMPPHY_MODE_DP_ONLY||mode==QMPPHY_MODE_USB3DP;
}

static void qmp_combo_force_common_off_locked(struct qmp_combo*qmp){
	if(!qmp->common_users)return;
	qmp_combo_usb_power_off_locked(qmp);
	qmp_combo_dp_power_off_locked(qmp);
	qmp->common_users=1;
	qmp_combo_common_put(qmp);
}

static int qmp_combo_restore_active_locked(
	struct qmp_combo*qmp,
	unsigned users
){
	int r;
	if(!users)return 0;
	if((r=qmp_combo_common_get(qmp))!=0)return r;
	qmp->common_users=users;
	if(qmp->dp_lane.init_count&&qmp_combo_mode_has_dp(qmp->qmpphy_mode)){
		if(!qmp->cfg->dp_aux_init){
			r=ENOTSUP;
			goto fail;
		}
		qmp->cfg->dp_aux_init(qmp);
	}
	if(qmp->usb_lane.power_count&&qmp_combo_mode_has_usb(qmp->qmpphy_mode)&&(r=qmp_combo_usb_power_on_locked(qmp))!=0)goto fail;
	if (qmp->dp_lane.power_count &&
	    qmp_combo_mode_has_dp(qmp->qmpphy_mode) && qmp->dp_opts.lanes &&
	    qmp->dp_opts.lanes <= qmp->dp_lane_limit) {
		r = qmp_combo_dp_power_on_locked(qmp);
		if (r)
			goto fail;
	}
	return 0;
fail:
	qmp_combo_force_common_off_locked(qmp);
	return r;
}

static int qmp_combo_route_locked(
	struct qmp_combo*qmp,bool reverse,bool hw_portselect_active,
	enum qmpphy_mode mode,unsigned limit
){
	unsigned users=qmp->common_users;
	enum qmpphy_mode old_mode=qmp->qmpphy_mode;
	unsigned int old_limit = qmp->dp_lane_limit;
	bool old_reverse=qmp->reverse;
	bool old_hw_portselect=qmp->hw_portselect_active;
	int r,restore;
	if(old_reverse==reverse&&old_hw_portselect==hw_portselect_active&&old_mode==mode&&old_limit==limit)return 0;
	if (qmp->dp_powered)
		return EBUSY;
	if(!users){
		qmp->reverse=reverse,qmp->hw_portselect_active=hw_portselect_active,qmp->qmpphy_mode=mode;
		qmp->dp_lane_limit = limit;
		return 0;
	}
	qmp_combo_force_common_off_locked(qmp);
	qmp->reverse=reverse,qmp->hw_portselect_active=hw_portselect_active,qmp->qmpphy_mode=mode;
	qmp->dp_lane_limit = limit;
	if((r=qmp_combo_restore_active_locked(qmp,users))==0)return 0;
	qmp->reverse=old_reverse,qmp->hw_portselect_active=old_hw_portselect,qmp->qmpphy_mode=old_mode;
	qmp->dp_lane_limit = old_limit;
	restore=qmp_combo_restore_active_locked(qmp,users);
	if(restore)dev_err(qmp->dev,"failed to restore QMP combo PHY after Type-C switch error: %d",restore);
	return r;
}

static int qmp_combo_reconfigure_port_locked(
	struct qmp_combo*qmp,bool reverse,bool hw_portselect_active,enum qmpphy_mode mode
){
	unsigned limit=mode==qmp->qmpphy_mode?qmp->dp_lane_limit:
		mode==QMPPHY_MODE_DP_ONLY?4U:mode==QMPPHY_MODE_USB3DP?2U:0;
	return qmp_combo_route_locked(qmp,reverse,hw_portselect_active,mode,limit);
}

int qmp_combo_reconfigure_locked(struct qmp_combo*qmp,bool reverse,enum qmpphy_mode mode){
	return qmp_combo_reconfigure_port_locked(qmp,reverse,false,mode);
}

static void qmp_combo_commit_config_locked(struct qmp_combo*qmp,unsigned generation){
	if(generation==qmp->usb_lane.usb_orientation_generation){
		qmp->orientation_pending=false;
		qmp->detach_pending=false;
	}
	__atomic_store_n(&qmp->applied_generation,generation,__ATOMIC_RELEASE);
	(void)wait_queue_wake_all(&qmp->config_wait);
}

static int qmp_combo_apply_config_locked(struct qmp_combo*qmp){
	typec_orientation orientation=qmp->requested_orientation;
	bool reverse=qmp->reverse;
	bool hw_portselect_active=qmp->hw_portselect_active;
	if(orientation!=TYPEC_ORIENTATION_NONE){
		reverse=orientation==TYPEC_ORIENTATION_REVERSE;
		hw_portselect_active=false;
	}else if(qmp->hw_portselect&&!qmp->static_orientation){
		hw_portselect_active=true;
	}
	return qmp_combo_reconfigure_port_locked(qmp,reverse,hw_portselect_active,qmp->requested_mode);
}

int qmp_combo_apply_usb_config(phy*lane,unsigned*generation,bool*retrain){
	struct qmp_combo*qmp=lane?lane->private:NULL;
	int r;
	if(!qmp||!generation||!retrain)return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	if(qmp->config_staged)r=EBUSY;
	else{
		qmp->staged_old_mode=qmp->qmpphy_mode;
		qmp->staged_old_reverse=qmp->reverse;
		qmp->staged_old_hw_portselect=qmp->hw_portselect_active;
		qmp->staged_old_limit=qmp->dp_lane_limit;
		r=qmp_combo_apply_config_locked(qmp);
		if(!r){
			qmp->config_staged=true;
			*generation=qmp->staged_generation=lane->usb_orientation_generation;
			*retrain=qmp->detach_pending||qmp->orientation_pending;
		}
	}
	mutex_unlock(&qmp->lock);
	return r;
}

int qmp_combo_finish_usb_config(phy*lane,bool commit){
	struct qmp_combo*qmp=lane->private;
	int r;
	if((r=mutex_lock_uninterruptible(&qmp->lock))!=0)return r;
	if(!qmp->config_staged)r=EINVAL;
	else{
		if(commit)qmp_combo_commit_config_locked(qmp,qmp->staged_generation);
		else r=qmp_combo_route_locked(qmp,qmp->staged_old_reverse,
			qmp->staged_old_hw_portselect,qmp->staged_old_mode,qmp->staged_old_limit);
		qmp->config_staged=false;
	}
	mutex_unlock(&qmp->lock);
	return r;
}

int qmp_combo_typec_set_mode(struct qmp_combo*qmp,enum qmpphy_mode mode){
	unsigned generation;
	int r;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	if(!qmp->usb_initialized){
		qmp->requested_mode=mode;
		r=qmp_combo_apply_config_locked(qmp);
		if(r)qmp->requested_mode=qmp->qmpphy_mode;
		else qmp_combo_commit_config_locked(qmp,qmp->usb_lane.usb_orientation_generation);
		mutex_unlock(&qmp->lock);
		return r;
	}
	if(qmp->dp_powered&&mode!=qmp->qmpphy_mode){
		mutex_unlock(&qmp->lock);
		return EBUSY;
	}
	if(qmp->requested_mode!=mode){
		qmp->requested_mode=mode;
		__atomic_add_fetch(&qmp->usb_lane.usb_orientation_generation,1,__ATOMIC_RELEASE);
	}
	generation=qmp->usb_lane.usb_orientation_generation;
	mutex_unlock(&qmp->lock);
	/* Finish routing before altmode publishes the new DP lease. */
	r=wait_event_timeout(&qmp->config_wait,
		(int)(__atomic_load_n(&qmp->applied_generation,__ATOMIC_ACQUIRE)-generation)>=0,2000);
	if(r&&!mutex_lock_uninterruptible(&qmp->lock)){
		if(qmp->requested_mode==mode)qmp->requested_mode=qmp->qmpphy_mode;
		mutex_unlock(&qmp->lock);
	}
	return r;
}

static int qmp_combo_request_orientation(
	typec_switch_dev*sw,typec_orientation orientation,bool report_port,bool connected
){
	struct qmp_combo*qmp=typec_switch_get_drvdata(sw);
	int r;
	if(unlikely(!qmp))return EINVAL;
	if ((unsigned int)orientation > TYPEC_ORIENTATION_REVERSE)
		return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	if(report_port){
		if(qmp->typec_connected&&!connected){
			qmp->detach_pending=true;
			__atomic_add_fetch(&qmp->usb_lane.usb_orientation_generation,1,__ATOMIC_RELEASE);
		}
		qmp->typec_connected=connected;
	}
	if(!(report_port&&connected&&orientation==TYPEC_ORIENTATION_NONE)&&
	   qmp->requested_orientation!=orientation){
		qmp->requested_orientation=orientation;
		qmp->orientation_pending=orientation!=TYPEC_ORIENTATION_NONE;
		if(qmp->orientation_pending)
			__atomic_add_fetch(&qmp->usb_lane.usb_orientation_generation,1,__ATOMIC_RELEASE);
	}
	/* Once USB is initialized, only its quiesced controller may apply it. */
	r=0;
	if(!qmp->usb_initialized&&!qmp->config_staged){
		r=qmp_combo_apply_config_locked(qmp);
		if(!r)qmp_combo_commit_config_locked(qmp,qmp->usb_lane.usb_orientation_generation);
	}
	mutex_unlock(&qmp->lock);
	return r;
}

int qmp_combo_typec_switch_set(typec_switch_dev*sw,typec_orientation orientation){
	return qmp_combo_request_orientation(sw,orientation,false,false);
}

int qmp_combo_typec_switch_set_port(typec_switch_dev*sw,bool connected,typec_orientation orientation){
	return qmp_combo_request_orientation(sw,orientation,true,connected);
}
