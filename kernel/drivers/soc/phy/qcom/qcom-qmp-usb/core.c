/* SPDX-License-Identifier: GPL-2.0 */
/* Qualcomm QMP USB3 PHY, adapted from Linux mainline. */

#define TAG "qcom-qmp-usb-phy"
#include"qcom-qmp-usb.h"

static bool qmp_usb_range_valid(size_t length,unsigned offset){
	return offset<=length&&sizeof(uint32_t)<=length-offset;
}

static int qmp_usb_update(
	uint8_t*base,size_t length,unsigned offset,
	uint32_t mask,uint32_t value
){
	uint32_t old;
	if(unlikely(!base||!qmp_usb_range_valid(length,offset)))return ERANGE;
	old=mmio_read32(base+offset);
	mmio_write32(base+offset,(old&~mask)|(value&mask));
	(void)mmio_read32(base+offset);
	return 0;
}

static int qmp_usb_write_table(
	uint8_t*base,size_t length,
	const struct qmp_phy_init_tbl*table,unsigned count,uint8_t lane_mask
){
	if(!table)return count?EINVAL:0;
	for(unsigned i=0;i<count;i++){
		const struct qmp_phy_init_tbl*entry=&table[i];
		if(!(entry->lane_mask&lane_mask))continue;
		if(unlikely(!qmp_usb_range_valid(length,entry->offset)))return ERANGE;
		mmio_write32(base+entry->offset,entry->val);
	}
	return 0;
}

static int qmp_usb_validate_table(
	size_t length,
	const struct qmp_phy_init_tbl*table,unsigned count
){
	if(!table)return count?EINVAL:0;
	for(unsigned i=0;i<count;i++)
		if(!qmp_usb_range_valid(length,table[i].offset))return ERANGE;
	return 0;
}

int qmp_usb_validate_layout(qcom_qmp_usb*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	int r;
	if(unlikely(!cfg||!cfg->regs||!qmp->serdes||!qmp->tx||!qmp->rx||!qmp->pcs))return EINVAL;
	if((r=qmp_usb_validate_table(qmp->serdes_length,cfg->serdes_tbl,(unsigned)cfg->serdes_tbl_num))!=0)return r;
	if((r=qmp_usb_validate_table(qmp->tx_length,cfg->tx_tbl,(unsigned)cfg->tx_tbl_num))!=0)return r;
	if((r=qmp_usb_validate_table(qmp->rx_length,cfg->rx_tbl,(unsigned)cfg->rx_tbl_num))!=0)return r;
	if((r=qmp_usb_validate_table(qmp->pcs_length,cfg->pcs_tbl,(unsigned)cfg->pcs_tbl_num))!=0)return r;
	if((r=qmp_usb_validate_table(qmp->pcs_usb_length,cfg->pcs_usb_tbl,(unsigned)cfg->pcs_usb_tbl_num))!=0)return r;
	if(
		!qmp_usb_range_valid(qmp->pcs_length,cfg->regs[QPHY_SW_RESET])||
		!qmp_usb_range_valid(qmp->pcs_length,cfg->regs[QPHY_START_CTRL])||
		!qmp_usb_range_valid(qmp->pcs_length,cfg->regs[QPHY_PCS_STATUS])||
		!qmp_usb_range_valid(qmp->pcs_length,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL])
	)return ERANGE;
	return 0;
}

int qmp_usb_find_legacy_child(qcom_qmp_usb*qmp){
	fdt tree=of_node_get_fdt(&qmp->dev->of);
	int node;
	if(unlikely(!tree))return ENODEV;
	for(node=fdt_first_subnode(tree,qmp->dev->of.node);node>=0;
	node=fdt_next_subnode(tree,node)){
		of_node child={.fdt=qmp->dev->of.fdt,.node=node};
		if(!of_is_enabled(&child))continue;
		if(!fdt_getprop(tree,node,"#phy-cells",NULL)||!fdt_getprop(tree,node,"reg",NULL))continue;
		qmp->provider_node=child;
		qmp->legacy=true;
		return 0;
	}
	qmp->provider_node=qmp->dev->of;
	return 0;
}

static device_mem*qmp_usb_find_resource(qcom_qmp_usb*qmp,uint64_t real){
	for(device_mem*mem=qmp->dev->res;mem;mem=mem->next)
		if(mem->real==real)return mem;
	return NULL;
}

static int qmp_usb_map_legacy_reg(
	qcom_qmp_usb*qmp,unsigned index,
	uint8_t**base,size_t*length
){
	device_mem*parent=qmp->dev->res,*mem;
	uint64_t address,size;
	if(unlikely(!base||!length||!parent))return EINVAL;
	if(!of_get_reg(&qmp->provider_node,index,&address,&size)||!size||size>SIZE_MAX||address>(uint64_t)(uintptr_t)-1)return EINVAL;
	if(address>=parent->real&&address-parent->real<parent->length&&size<=parent->length-(address-parent->real)){
		*base=(uint8_t*)(uintptr_t)parent->base+(size_t)(address-parent->real);
		*length=(size_t)size;
		return 0;
	}
	if(address<parent->length&&size<=parent->length-address){
		*base=(uint8_t*)(uintptr_t)parent->base+(size_t)address;
		*length=(size_t)size;
		return 0;
	}
	mem=qmp_usb_find_resource(qmp,address);
	if(!mem)mem=device_mem_add(qmp->dev,(uintptr_t)address,(uintn_t)size);
	if(!mem)return errno?:ENOMEM;
	if(mem->length<size)return ERANGE;
	*base=(uint8_t*)(uintptr_t)mem->base,*length=(size_t)size;
	return 0;
}

int qmp_usb_parse_legacy(qcom_qmp_usb*qmp){
	device_mem*serdes=qmp->dev->res;
	int r;
	if(unlikely(!serdes||serdes->length>SIZE_MAX))return EINVAL;
	qmp->serdes=(uint8_t*)(uintptr_t)serdes->base;
	qmp->serdes_length=(size_t)serdes->length;
	if((r=qmp_usb_map_legacy_reg(qmp,0,&qmp->tx,&qmp->tx_length))!=0)return r;
	if((r=qmp_usb_map_legacy_reg(qmp,1,&qmp->rx,&qmp->rx_length))!=0)return r;
	if((r=qmp_usb_map_legacy_reg(qmp,2,&qmp->pcs,&qmp->pcs_length))!=0)return r;
	if(qmp->cfg->pcs_usb_offset){
		if(qmp->cfg->pcs_usb_offset>=qmp->pcs_length)return ERANGE;
		qmp->pcs_usb=qmp->pcs+qmp->cfg->pcs_usb_offset;
		qmp->pcs_usb_length=qmp->pcs_length-qmp->cfg->pcs_usb_offset;
	}
	r=qmp_usb_map_legacy_reg(qmp,3,&qmp->pcs_misc,&qmp->pcs_misc_length);
	if(r==EINVAL||r==ENOENT){
		qmp->pcs_misc=NULL,qmp->pcs_misc_length=0,errno=0;
		return 0;
	}
	return r;
}

static int qmp_usb_region(
	qcom_qmp_usb*qmp,size_t offset,uint8_t**base,
	size_t*length
){
	device_mem*mem=qmp->dev->res;
	if(unlikely(!mem||mem->length>SIZE_MAX||offset>mem->length))return ERANGE;
	*base=(uint8_t*)(uintptr_t)mem->base+offset;
	*length=(size_t)mem->length-offset;
	return 0;
}

int qmp_usb_parse_consolidated(qcom_qmp_usb*qmp){
	const struct qmp_usb_offsets*offs=qmp->cfg->offsets;
	int r;
	if(unlikely(!offs))return EINVAL;
	if((r=qmp_usb_region(qmp,offs->serdes,&qmp->serdes,&qmp->serdes_length))!=0)return r;
	if((r=qmp_usb_region(qmp,offs->tx,&qmp->tx,&qmp->tx_length))!=0)return r;
	if((r=qmp_usb_region(qmp,offs->rx,&qmp->rx,&qmp->rx_length))!=0)return r;
	if((r=qmp_usb_region(qmp,offs->pcs,&qmp->pcs,&qmp->pcs_length))!=0)return r;
	if(offs->pcs_usb&&(r=qmp_usb_region(qmp,offs->pcs_usb,&qmp->pcs_usb,&qmp->pcs_usb_length))!=0)return r;
	if(offs->pcs_misc&&(r=qmp_usb_region(qmp,offs->pcs_misc,&qmp->pcs_misc,&qmp->pcs_misc_length))!=0)return r;
	return 0;
}

static void qmp_usb_disable_clocks(qcom_qmp_usb*qmp){
	for(unsigned i=QMP_USB_MAX_CLOCKS;i;i--)
		if(qmp->clks[i-1])clk_disable_unprepare(qmp->clks[i-1]);
}

static int qmp_usb_enable_clocks(qcom_qmp_usb*qmp){
	int r;
	for(unsigned i=0;i<QMP_USB_MAX_CLOCKS;i++)if(qmp->clks[i]){
		if((r=clk_prepare_enable(qmp->clks[i]))!=0){
			while(i--)if(qmp->clks[i])
				clk_disable_unprepare(qmp->clks[i]);
			return r;
		}
	}
	return 0;
}

static void qmp_usb_disable_regulators(qcom_qmp_usb*qmp){
	for(unsigned i=qmp->num_vregs;i;i--)
		(void)regulator_disable(qmp->vregs[i-1]);
}

static int qmp_usb_enable_regulators(qcom_qmp_usb*qmp){
	int r;
	for(unsigned i=0;i<qmp->num_vregs;i++){
		if((r=regulator_enable(qmp->vregs[i]))!=0){
			while(i)(void)regulator_disable(qmp->vregs[--i]);
			return r;
		}
	}
	return 0;
}

static void qmp_usb_assert_resets(qcom_qmp_usb*qmp){
	for(unsigned i=0;i<qmp->num_resets;i++)
		(void)reset_control_assert(qmp->resets[i]);
}

static int qmp_usb_set_resets(qcom_qmp_usb*qmp,bool asserted){
	int r;
	for(unsigned i=0;i<qmp->num_resets;i++){
		if(asserted)r=reset_control_assert(qmp->resets[i]);
		else r=reset_control_deassert(qmp->resets[i]);
		if(r){
			if(!asserted)qmp_usb_assert_resets(qmp);
			return r;
		}
	}
	return 0;
}

static int qmp_usb_init(phy*lane){
	qcom_qmp_usb*qmp=lane?lane->private:NULL;
	const struct qmp_phy_cfg*cfg;
	int r;
	if(unlikely(!qmp||!(cfg=qmp->cfg)))return EINVAL;
	if((r=qmp_usb_enable_regulators(qmp))!=0)return r;
	if((r=qmp_usb_set_resets(qmp,true))!=0)goto fail_regulators;
	if((r=qmp_usb_set_resets(qmp,false))!=0)goto fail_regulators;
	if((r=qmp_usb_enable_clocks(qmp))!=0)goto fail_resets;
	if((r=qmp_usb_update(qmp->pcs,qmp->pcs_length,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL],SW_PWRDN,SW_PWRDN))!=0)
		goto fail_clocks;
	qmp->initialized=true;
	return 0;
fail_clocks:
	qmp_usb_disable_clocks(qmp);
fail_resets:
	qmp_usb_assert_resets(qmp);
fail_regulators:
	qmp_usb_disable_regulators(qmp);
	return r;
}

static void qmp_usb_exit(phy*lane){
	qcom_qmp_usb*qmp=lane?lane->private:NULL;
	if(!qmp||!qmp->initialized)return;
	if(qmp->powered){
		clk_disable_unprepare(qmp->pipe_clk);
		qmp->powered=false;
	}
	qmp_usb_assert_resets(qmp);
	qmp_usb_disable_clocks(qmp);
	qmp_usb_disable_regulators(qmp);
	qmp->initialized=false;
}

static int qmp_usb_power_on(phy*lane){
	qcom_qmp_usb*qmp=lane?lane->private:NULL;
	const struct qmp_phy_cfg*cfg;
	uint32_t status=PHYSTATUS;
	int r;
	if(unlikely(!qmp||!(cfg=qmp->cfg)||!qmp->initialized))return EINVAL;
	if((r=qmp_usb_write_table(qmp->serdes,qmp->serdes_length,cfg->serdes_tbl,(unsigned)cfg->serdes_tbl_num,0xff))!=0)return r;
	if((r=clk_prepare_enable(qmp->pipe_clk))!=0)return r;
	if((r=qmp_usb_write_table(qmp->tx,qmp->tx_length,cfg->tx_tbl,(unsigned)cfg->tx_tbl_num,1))!=0)goto fail_pipe;
	if((r=qmp_usb_write_table(qmp->rx,qmp->rx_length,cfg->rx_tbl,(unsigned)cfg->rx_tbl_num,1))!=0)goto fail_pipe;
	if((r=qmp_usb_write_table(qmp->pcs,qmp->pcs_length,cfg->pcs_tbl,(unsigned)cfg->pcs_tbl_num,0xff))!=0)goto fail_pipe;
	if((r=qmp_usb_write_table(qmp->pcs_usb,qmp->pcs_usb_length,cfg->pcs_usb_tbl,(unsigned)cfg->pcs_usb_tbl_num,0xff))!=0)goto fail_pipe;
	if(cfg->has_pwrdn_delay)usleep(15);
	if((r=qmp_usb_update(qmp->pcs,qmp->pcs_length,cfg->regs[QPHY_SW_RESET],SW_RESET,0))!=0)goto fail_pipe;
	if((r=qmp_usb_update(qmp->pcs,qmp->pcs_length,cfg->regs[QPHY_START_CTRL],SERDES_START|PCS_START,SERDES_START|PCS_START))!=0)goto fail_pipe;
	for(unsigned elapsed=0;elapsed<QMP_USB_PHY_INIT_TIMEOUT_US;
	elapsed+=QMP_USB_PHY_POLL_US){
		status=mmio_read32(qmp->pcs+cfg->regs[QPHY_PCS_STATUS]);
		if(!(status&PHYSTATUS)){
			qmp->powered=true;
			return 0;
		}
		usleep(QMP_USB_PHY_POLL_US);
	}
	dev_err(qmp->dev,"QMP USB PHY initialization timed out (status 0x%08x)",status);
	r=ETIMEDOUT;
fail_pipe:
	clk_disable_unprepare(qmp->pipe_clk);
	return r;
}

static void qmp_usb_power_off(phy*lane){
	qcom_qmp_usb*qmp=lane?lane->private:NULL;
	const struct qmp_phy_cfg*cfg;
	if(!qmp||!qmp->powered||!(cfg=qmp->cfg))return;
	clk_disable_unprepare(qmp->pipe_clk);
	(void)qmp_usb_update(qmp->pcs,qmp->pcs_length,cfg->regs[QPHY_SW_RESET],SW_RESET,SW_RESET);
	(void)qmp_usb_update(qmp->pcs,qmp->pcs_length,cfg->regs[QPHY_START_CTRL],SERDES_START|PCS_START,0);
	(void)qmp_usb_update(qmp->pcs,qmp->pcs_length,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL],SW_PWRDN,0);
	qmp->powered=false;
}

static int qmp_usb_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_qmp_usb*qmp=lane?lane->private:NULL;
	(void)submode;
	if(unlikely(!qmp))return EINVAL;
	if(mode<PHY_MODE_USB_HOST||mode>PHY_MODE_USB_OTG)return ENOTSUP;
	qmp->mode=mode;
	return 0;
}

const phy_ops qmp_usb_phy_ops={
	.init=qmp_usb_init,
	.exit=qmp_usb_exit,
	.power_on=qmp_usb_power_on,
	.power_off=qmp_usb_power_off,
	.set_mode=qmp_usb_set_mode,
};

void qmp_usb_put_resources(qcom_qmp_usb*qmp){
	for(unsigned i=0;i<qmp->num_vregs;i++){
		regulator_put(qmp->vregs[i]);
		qmp->vregs[i]=NULL;
	}
	qmp->num_vregs=0;
	for(unsigned i=0;i<qmp->num_resets;i++){
		reset_control_put(qmp->resets[i]);
		qmp->resets[i]=NULL;
	}
	qmp->num_resets=0;
	clk_put(qmp->pipe_clk),qmp->pipe_clk=NULL;
	for(unsigned i=0;i<QMP_USB_MAX_CLOCKS;i++){
		clk_put(qmp->clks[i]);
		qmp->clks[i]=NULL;
	}
}
