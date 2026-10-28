// SPDX-License-Identifier: GPL-2.0
/* Qualcomm QMP USB-C PHY lifecycle, adapted from Linux mainline. */

#define TAG "qcom-qmp-usbc-phy"
#include"qcom-qmp-usbc.h"

static bool qmp_usbc_range_valid(size_t length,unsigned offset){
	return offset<=length&&sizeof(uint32_t)<=length-offset;
}

static int qmp_usbc_write(
	uint8_t*base,size_t length,unsigned offset,uint32_t value
){
	if(unlikely(!base||!qmp_usbc_range_valid(length,offset)))return ERANGE;
	mmio_write32(base+offset,value);
	return 0;
}

static int qmp_usbc_update(
	uint8_t*base,size_t length,unsigned offset,
	uint32_t mask,uint32_t value
){
	uint32_t old;
	if(unlikely(!base||!qmp_usbc_range_valid(length,offset)))return ERANGE;
	old=mmio_read32(base+offset);
	mmio_write32(base+offset,(old&~mask)|(value&mask));
	(void)mmio_read32(base+offset);
	return 0;
}

static int qmp_usbc_write_table(
	uint8_t*base,size_t length,
	const struct qmp_usbc_init_tbl*table,unsigned count,uint8_t lane_mask
){
	if(!table)return count?EINVAL:0;
	for(unsigned i=0;i<count;i++){
		const struct qmp_usbc_init_tbl*entry=&table[i];
		if(!(entry->lane_mask&lane_mask))continue;
		if(unlikely(!qmp_usbc_range_valid(length,entry->offset)))
			return ERANGE;
		mmio_write32(base+entry->offset,entry->val);
	}
	return 0;
}

static void qmp_usbc_disable_clocks(qcom_qmp_usbc*qmp){
	for(unsigned i=qmp->num_clks;i;i--)
		if(qmp->clks[i-1])clk_disable_unprepare(qmp->clks[i-1]);
}

static int qmp_usbc_enable_clocks(qcom_qmp_usbc*qmp){
	int r;
	for(unsigned i=0;i<qmp->num_clks;i++)if(qmp->clks[i]){
		if((r=clk_prepare_enable(qmp->clks[i]))!=0){
			while(i--)if(qmp->clks[i])
				clk_disable_unprepare(qmp->clks[i]);
			return r;
		}
	}
	return 0;
}

static void qmp_usbc_disable_regulators(qcom_qmp_usbc*qmp){
	for(unsigned i=qmp->num_vregs;i;i--)
		(void)regulator_disable(qmp->vregs[i-1]);
}

static int qmp_usbc_enable_regulators(qcom_qmp_usbc*qmp){
	int r;
	for(unsigned i=0;i<qmp->num_vregs;i++){
		if((r=regulator_enable(qmp->vregs[i]))!=0){
			while(i)(void)regulator_disable(qmp->vregs[--i]);
			return r;
		}
	}
	return 0;
}

static void qmp_usbc_assert_resets(qcom_qmp_usbc*qmp){
	for(unsigned i=0;i<qmp->num_resets;i++)
		(void)reset_control_assert(qmp->resets[i]);
}

static int qmp_usbc_set_resets(qcom_qmp_usbc*qmp,bool asserted){
	int r;
	for(unsigned i=0;i<qmp->num_resets;i++){
		if(asserted)r=reset_control_assert(qmp->resets[i]);
		else r=reset_control_deassert(qmp->resets[i]);
		if(r){
			if(!asserted)qmp_usbc_assert_resets(qmp);
			return r;
		}
	}
	return 0;
}

static int qmp_usbc_common_get_locked(qcom_qmp_usbc*qmp){
	const struct qmp_usbc_cfg*cfg;
	int r;
	if(unlikely(!qmp||!(cfg=qmp->cfg)||!cfg->regs))return EINVAL;
	if(qmp->common_users){
		if(qmp->common_users==UINT_MAX)return EOVERFLOW;
		qmp->common_users++;
		return 0;
	}
	if((r=qmp_usbc_enable_regulators(qmp))!=0)return r;
	if((r=qmp_usbc_set_resets(qmp,true))!=0)goto fail_regulators;
	if((r=qmp_usbc_set_resets(qmp,false))!=0)goto fail_regulators;
	if((r=qmp_usbc_enable_clocks(qmp))!=0)goto fail_resets;
	if((r=qmp_usbc_update(
		qmp->pcs,qmp->pcs_length,
		cfg->regs[QMP_USBC_QPHY_PCS_POWER_DOWN_CONTROL],SW_PWRDN,SW_PWRDN
	))!=0)goto fail_clocks;
	qmp->common_users=1;
	return 0;
fail_clocks:
	qmp_usbc_disable_clocks(qmp);
fail_resets:
	qmp_usbc_assert_resets(qmp);
fail_regulators:
	qmp_usbc_disable_regulators(qmp);
	return r;
}

static int qmp_usbc_common_put_locked(qcom_qmp_usbc*qmp){
	if(unlikely(!qmp))return EINVAL;
	if(!qmp->common_users||--qmp->common_users)return 0;
	qmp_usbc_assert_resets(qmp);
	qmp_usbc_disable_clocks(qmp);
	qmp_usbc_disable_regulators(qmp);
	return 0;
}

int qmp_usbc_common_get(qcom_qmp_usbc*qmp){
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	r=qmp_usbc_common_get_locked(qmp);
	mutex_unlock(&qmp->lock);
	return r;
}

int qmp_usbc_common_put(qcom_qmp_usbc*qmp){
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	r=qmp_usbc_common_put_locked(qmp);
	mutex_unlock(&qmp->lock);
	return r;
}

static void qmp_usbc_hw_stop_locked(qcom_qmp_usbc*qmp){
	const struct qmp_usbc_cfg*cfg=qmp->cfg;
	if(!qmp->powered||!cfg)return;
	if(qmp->pipe_clk)clk_disable_unprepare(qmp->pipe_clk);
	(void)qmp_usbc_update(
		qmp->pcs,qmp->pcs_length,
		cfg->regs[QMP_USBC_QPHY_SW_RESET],SW_RESET,SW_RESET
	);
	(void)qmp_usbc_update(
		qmp->pcs,qmp->pcs_length,
		cfg->regs[QMP_USBC_QPHY_START_CTRL],SERDES_START|PCS_START,0
	);
	(void)qmp_usbc_update(
		qmp->pcs,qmp->pcs_length,
		cfg->regs[QMP_USBC_QPHY_PCS_POWER_DOWN_CONTROL],SW_PWRDN,0
	);
	qmp->powered=false;
}

static int qmp_usbc_hw_start_locked(qcom_qmp_usbc*qmp){
	const struct qmp_usbc_cfg*cfg;
	uint32_t status=PHYSTATUS;
	uint32_t portselect;
	int r;
	if(unlikely(!qmp||!(cfg=qmp->cfg)||!qmp->pcs_misc||
	   !cfg->tx_lane_masks||!cfg->rx_lane_masks))return EINVAL;
	if(!qmp->common_users)return EINVAL;
	if((r=qmp_usbc_write_table(
		qmp->serdes,qmp->serdes_length,
		cfg->serdes_tbl,cfg->serdes_tbl_num,0xff
	))!=0)return r;
	if((r=clk_prepare_enable(qmp->pipe_clk))!=0)return r;
	for(unsigned lane=0;lane<QMP_USBC_LANES;lane++){
		if((r=qmp_usbc_write_table(
			qmp->tx[lane],qmp->tx_length[lane],
			cfg->tx_tbl,cfg->tx_tbl_num,cfg->tx_lane_masks[lane]
		))!=0)goto fail_pipe;
		if((r=qmp_usbc_write_table(
			qmp->rx[lane],qmp->rx_length[lane],
			cfg->rx_tbl,cfg->rx_tbl_num,cfg->rx_lane_masks[lane]
		))!=0)goto fail_pipe;
	}
	if((r=qmp_usbc_write_table(
		qmp->pcs,qmp->pcs_length,
		cfg->pcs_tbl,cfg->pcs_tbl_num,0xff
	))!=0)goto fail_pipe;
	portselect=SW_PORTSELECT_MUX;
	if(qmp->orientation==TYPEC_ORIENTATION_REVERSE)
		portselect|=SW_PORTSELECT_VAL;
	if((r=qmp_usbc_write(
		qmp->pcs_misc,qmp->pcs_misc_length,0,portselect
	))!=0)goto fail_pipe;
	if((r=qmp_usbc_update(
		qmp->pcs,qmp->pcs_length,
		cfg->regs[QMP_USBC_QPHY_SW_RESET],SW_RESET,0
	))!=0)goto fail_pipe;
	if((r=qmp_usbc_update(
		qmp->pcs,qmp->pcs_length,
		cfg->regs[QMP_USBC_QPHY_START_CTRL],
		SERDES_START|PCS_START,SERDES_START|PCS_START
	))!=0)goto fail_pipe;
	for(unsigned elapsed=0;elapsed<QMP_USBC_TIMEOUT_US;
	    elapsed+=QMP_USBC_POLL_US){
		if(!qmp_usbc_range_valid(
		   qmp->pcs_length,cfg->regs[QMP_USBC_QPHY_PCS_STATUS])){
			r=ERANGE;
			goto fail_pipe;
		}
		status=mmio_read32(
			qmp->pcs+cfg->regs[QMP_USBC_QPHY_PCS_STATUS]);
		if(!(status&PHYSTATUS)){
			qmp->powered=true;
			return 0;
		}
		usleep(QMP_USBC_POLL_US);
	}
	r=ETIMEDOUT;
	dev_err(qmp->dev,
		"QMP USB-C PHY initialization timed out (status 0x%08x)",status);
	qmp->powered=true;
fail_pipe:
	if(qmp->powered)qmp_usbc_hw_stop_locked(qmp);
	else if(qmp->pipe_clk)clk_disable_unprepare(qmp->pipe_clk);
	return r;
}

static int qmp_usbc_power_on_locked(qcom_qmp_usbc*qmp){
	int r;
	if(unlikely(!qmp||!qmp->common_users))return EINVAL;
	if(qmp->power_users==UINT_MAX)return EOVERFLOW;
	if(!qmp->power_users)
		if((r=qmp_usbc_hw_start_locked(qmp))!=0)return r;
	qmp->power_users++;
	return 0;
}

static void qmp_usbc_power_off_locked(qcom_qmp_usbc*qmp){
	if(!qmp||!qmp->power_users)return;
	if(!--qmp->power_users)qmp_usbc_hw_stop_locked(qmp);
}

int qmp_usbc_usb_init(phy*lane){
	qcom_qmp_usbc*qmp=lane?lane->private:NULL;
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	r=qmp_usbc_common_get_locked(qmp);
	mutex_unlock(&qmp->lock);
	return r;
}

void qmp_usbc_usb_exit(phy*lane){
	qcom_qmp_usbc*qmp=lane?lane->private:NULL;
	if(!qmp||mutex_lock(&qmp->lock)!=0)return;
	qmp_usbc_hw_stop_locked(qmp);
	qmp->power_users=0;
	(void)qmp_usbc_common_put_locked(qmp);
	mutex_unlock(&qmp->lock);
}

int qmp_usbc_usb_power_on(phy*lane){
	qcom_qmp_usbc*qmp=lane?lane->private:NULL;
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	r=qmp_usbc_power_on_locked(qmp);
	mutex_unlock(&qmp->lock);
	return r;
}

void qmp_usbc_usb_power_off(phy*lane){
	qcom_qmp_usbc*qmp=lane?lane->private:NULL;
	if(!qmp||mutex_lock(&qmp->lock)!=0)return;
	qmp_usbc_power_off_locked(qmp);
	mutex_unlock(&qmp->lock);
}

static int qmp_usbc_set_orientation_locked(
	qcom_qmp_usbc*qmp,typec_orientation orientation
){
	typec_orientation previous;
	int r,restore;
	if(unlikely(!qmp))return EINVAL;
	if(orientation<TYPEC_ORIENTATION_NONE||
	   orientation>TYPEC_ORIENTATION_REVERSE)return EINVAL;
	if(orientation==TYPEC_ORIENTATION_NONE||orientation==qmp->orientation)
		return 0;
	if(!qmp->powered){
		qmp->orientation=orientation;
		return 0;
	}
	previous=qmp->orientation;
	qmp_usbc_hw_stop_locked(qmp);
	qmp->orientation=orientation;
	if((r=qmp_usbc_hw_start_locked(qmp))==0)return 0;
	qmp->orientation=previous;
	if((restore=qmp_usbc_hw_start_locked(qmp))!=0){
		qmp->power_users=0;
		dev_err(qmp->dev,
			"failed to restore QMP USB-C PHY orientation: %d",restore);
	}
	return r;
}

int qmp_usbc_set_orientation(qcom_qmp_usbc*qmp,typec_orientation orientation){
	int r;
	if(unlikely(!qmp))return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	r=qmp_usbc_set_orientation_locked(qmp,orientation);
	mutex_unlock(&qmp->lock);
	return r;
}

int qmp_usbc_typec_switch_set(
	typec_switch_dev*sw,typec_orientation orientation
){
	return qmp_usbc_set_orientation(typec_switch_get_drvdata(sw),orientation);
}

int qmp_usbc_usb_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_qmp_usbc*qmp=lane?lane->private:NULL;
	int r=0;
	if(unlikely(!qmp))return EINVAL;
	if(mode<PHY_MODE_USB_HOST||mode>PHY_MODE_USB_OTG)return ENOTSUP;
	if(submode>PHY_USB_ORIENTATION_REVERSE)return EINVAL;
	if((r=mutex_lock(&qmp->lock))!=0)return r;
	if(submode!=PHY_USB_ORIENTATION_UNKNOWN){
		typec_orientation orientation=submode==PHY_USB_ORIENTATION_REVERSE?
			TYPEC_ORIENTATION_REVERSE:TYPEC_ORIENTATION_NORMAL;
		if((r=qmp_usbc_set_orientation_locked(qmp,orientation))!=0)
			goto out;
	}
	qmp->mode=mode;
out:
	mutex_unlock(&qmp->lock);
	return r;
}

const phy_ops qmp_usbc_phy_ops={
	.init=qmp_usbc_usb_init,
	.exit=qmp_usbc_usb_exit,
	.power_on=qmp_usbc_usb_power_on,
	.power_off=qmp_usbc_usb_power_off,
	.set_mode=qmp_usbc_usb_set_mode,
};

int qmp_usbc_register_phy_provider(qcom_qmp_usbc*qmp){
	int r;
	if(unlikely(!qmp||!qmp->dev))return EINVAL;
	qmp->lane=(phy){
		.dev=qmp->dev,
		.ops=&qmp_usbc_phy_ops,
		.private=qmp,
	};
	if(qmp->legacy){
		qmp->lane.of_node=qmp->provider_node.node;
		qmp->lane.of_node_valid=true;
	}
	qmp->phys[0]=&qmp->lane;
	qmp->phy_provider=(phy_provider){
		.dev=qmp->dev,
		.phys=qmp->phys,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&qmp->phy_provider))!=0)return r;
	qmp->phy_provider_registered=true;
	return 0;
}

int qmp_usbc_unregister_phy_provider(qcom_qmp_usbc*qmp){
	int r;
	if(!qmp)return EINVAL;
	if(!qmp->phy_provider_registered)return 0;
	if((r=phy_provider_unregister(&qmp->phy_provider))!=0)return r;
	qmp->phy_provider_registered=false;
	return 0;
}

int qmp_usbc_register_typec(qcom_qmp_usbc*qmp){
	typec_switch_desc desc={
		.name="qmp-usbc-orientation",
		.set=qmp_usbc_typec_switch_set,
		.driver_data=qmp,
	};
	if(unlikely(!qmp||!qmp->dev))return EINVAL;
	if((qmp->typec_sw=typec_switch_register(qmp->dev,&desc))==NULL)
		return errno?:EIO;
	qmp->typec_registered=true;
	return 0;
}

void qmp_usbc_unregister_typec(qcom_qmp_usbc*qmp){
	if(!qmp||!qmp->typec_registered)return;
	typec_switch_unregister(qmp->typec_sw);
	qmp->typec_sw=NULL;
	qmp->typec_registered=false;
}
