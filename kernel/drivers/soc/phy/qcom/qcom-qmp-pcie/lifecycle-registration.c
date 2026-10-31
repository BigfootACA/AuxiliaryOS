/* SPDX-License-Identifier: GPL-2.0 */
#define TAG "qcom-qmp-pcie-phy"
#include"qcom-qmp-pcie.h"
#include"hardware-data.h"

/* Upstream describes x1, x2, x4 and x8 PHYs; other widths are not wired. */
static bool qmp_pcie_lanes_valid(int lanes){
	return lanes==1||lanes==2||lanes==4||lanes==8;
}

int qmp_pcie_validate(qcom_qmp_pcie*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	int r;
	if(
		unlikely(
			!cfg||!cfg->offsets||!cfg->regs||!qmp_pcie_lanes_valid(cfg->lanes)||cfg->num_resets<0||
			(unsigned)cfg->num_resets>QMP_PCIE_MAX_RESETS||cfg->num_vregs<0||(unsigned)cfg->num_vregs>QMP_PCIE_MAX_VREGS||
			(cfg->num_resets&&!cfg->reset_list)||(cfg->num_vregs&&!cfg->vreg_list)||!cfg->pwrdn_ctrl||!cfg->phy_status||!qmp->pcs.base
		)
	)
		return EINVAL;
	if(
		!qmp_pcie_region_valid(&qmp->pcs,cfg->regs[QPHY_SW_RESET])||
		!qmp_pcie_region_valid(&qmp->pcs,cfg->regs[QPHY_START_CTRL])||
		!qmp_pcie_region_valid(&qmp->pcs,cfg->regs[QPHY_PCS_STATUS])||
		!qmp_pcie_region_valid(&qmp->pcs,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL])
	)return ERANGE;
	if((r=qmp_pcie_validate_tbls(qmp,&cfg->tbls))!=0)return r;
	if((r=qmp_pcie_validate_tbls(qmp,cfg->tbls_rc))!=0)return r;
	if((r=qmp_pcie_validate_tbls(qmp,cfg->tbls_ep))!=0)return r;
	if((r=qmp_pcie_validate_table(&qmp->serdes,cfg->serdes_4ln_tbl,cfg->serdes_4ln_num))!=0)return r;
	if(qmp->port_b.base&&(r=qmp_pcie_validate_port_b(qmp,&cfg->tbls))!=0)return r;
	if(qmp->port_b.base&&(r=qmp_pcie_validate_port_b(qmp,cfg->tbls_rc))!=0)return r;
	if(qmp->port_b.base&&(r=qmp_pcie_validate_port_b(qmp,cfg->tbls_ep))!=0)return r;
	return 0;
}

static int qmp_pcie_write_port_b(
	qcom_qmp_pcie*qmp,
	const struct qmp_phy_cfg_tbls*tbls
){
	const struct qmp_pcie_offsets*offs=qmp->cfg->offsets;
	qmp_pcie_region serdes,tx,rx,tx2,rx2,pcs,misc,shared;
	int r;
	if(!tbls||!qmp->port_b.base)return 0;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->serdes,&serdes))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->tx,&tx))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->rx,&rx))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->tx2,&tx2))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->rx2,&rx2))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->pcs,&pcs))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->pcs_misc,&misc))!=0)return r;
	if((r=qmp_pcie_subregion(&qmp->port_b,offs->ln_shrd,&shared))!=0)return r;
	if((r=qmp_pcie_write_table(&serdes,tbls->serdes,tbls->serdes_num,0xff))!=0)return r;
	if((r=qmp_pcie_write_table(&serdes,qmp->cfg->serdes_4ln_tbl,qmp->cfg->serdes_4ln_num,0xff))!=0)return r;
	if((r=qmp_pcie_write_table(&tx,tbls->tx,tbls->tx_num,1))!=0)return r;
	if((r=qmp_pcie_write_table(&rx,tbls->rx,tbls->rx_num,1))!=0)return r;
	if((r=qmp_pcie_write_table(&tx2,tbls->tx,tbls->tx_num,2))!=0)return r;
	if((r=qmp_pcie_write_table(&rx2,tbls->rx,tbls->rx_num,2))!=0)return r;
	if((r=qmp_pcie_write_table(&pcs,tbls->pcs,tbls->pcs_num,0xff))!=0)return r;
	if((r=qmp_pcie_write_table(&misc,tbls->pcs_misc,tbls->pcs_misc_num,0xff))!=0)return r;
	if((r=qmp_pcie_write_table(&shared,tbls->ln_shrd,tbls->ln_shrd_num,0xff))!=0)return r;
	return 0;
}

static int qmp_pcie_write_registers(
	qcom_qmp_pcie*qmp,
	const struct qmp_phy_cfg_tbls*tbls
){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	int r;
	if(!tbls)return 0;
	if((r=qmp_pcie_write_table(&qmp->serdes,tbls->serdes,tbls->serdes_num,0xff))!=0)return r;
	if((r=qmp_pcie_write_table(&qmp->txz,tbls->txz,tbls->txz_num,0xff))!=0)return r;
	if((r=qmp_pcie_write_table(&qmp->rxz,tbls->rxz,tbls->rxz_num,0xff))!=0)return r;
	if((r=qmp_pcie_write_table(&qmp->tx,tbls->tx,tbls->tx_num,1))!=0)return r;
	if((r=qmp_pcie_write_table(&qmp->rx,tbls->rx,tbls->rx_num,1))!=0)return r;
	if(cfg->lanes>=2&&(r=qmp_pcie_write_table(&qmp->tx2,tbls->tx,tbls->tx_num,2))!=0)return r;
	if(cfg->lanes>=2&&(r=qmp_pcie_write_table(&qmp->rx2,tbls->rx,tbls->rx_num,2))!=0)return r;
	if((r=qmp_pcie_write_table(&qmp->pcs,tbls->pcs,tbls->pcs_num,0xff))!=0)return r;
	if((r=qmp_pcie_write_table(&qmp->pcs_misc,tbls->pcs_misc,tbls->pcs_misc_num,0xff))!=0)return r;
	if((r=qmp_pcie_write_table(&qmp->pcs_lane1,tbls->pcs_lane1,tbls->pcs_lane1_num,0xff))!=0)return r;
	if(cfg->lanes>=4&&qmp->tcsr_4ln_config){
		if((r=qmp_pcie_write_table(&qmp->serdes,cfg->serdes_4ln_tbl,cfg->serdes_4ln_num,0xff))!=0)return r;
		if((r=qmp_pcie_write_port_b(qmp,tbls))!=0)return r;
	}
	return qmp_pcie_write_table(&qmp->ln_shrd,tbls->ln_shrd,tbls->ln_shrd_num,0xff);
}

static void qmp_pcie_disable_clocks(clk**clocks,unsigned count){
	while(count--)if(clocks[count])clk_disable_unprepare(clocks[count]);
}

static int qmp_pcie_enable_clocks(clk**clocks,unsigned count){
	unsigned i;
	int r;
	for(i=0;i<count;i++)if(clocks[i]&&(r=clk_prepare_enable(clocks[i]))!=0){
		qmp_pcie_disable_clocks(clocks,i);
		return r;
	}
	return 0;
}

static void qmp_pcie_disable_vregs(qcom_qmp_pcie*qmp){
	for(unsigned i=qmp->num_vregs;i;i--)
		(void)regulator_disable(qmp->vregs[i-1]);
}

static int qmp_pcie_enable_vregs(qcom_qmp_pcie*qmp){
	unsigned i;
	int r;
	for(i=0;i<qmp->num_vregs;i++)if(
		(r=regulator_enable(qmp->vregs[i]))!=0){
		while(i)(void)regulator_disable(qmp->vregs[--i]);
		return r;
	}
	return 0;
}

static void qmp_pcie_assert_resets(qcom_qmp_pcie*qmp){
	for(unsigned i=0;i<qmp->num_resets;i++)
		(void)reset_control_assert(qmp->resets[i]);
}

static int qmp_pcie_set_resets(qcom_qmp_pcie*qmp,bool asserted){
	int r;
	for(unsigned i=0;i<qmp->num_resets;i++){
		if(asserted)r=reset_control_assert(qmp->resets[i]);
		else r=reset_control_deassert(qmp->resets[i]);
		if(r){
			if(!asserted)qmp_pcie_assert_resets(qmp);
			return r;
		}
	}
	return 0;
}

static int qmp_pcie_nocsr_reset(qcom_qmp_pcie*qmp,bool asserted){
	if(!qmp->nocsr_reset)return 0;
	if(asserted)
		return reset_control_assert(qmp->nocsr_reset);
	return reset_control_deassert(qmp->nocsr_reset);
}

static int qmp_pcie_init(phy*lane){
	qcom_qmp_pcie*qmp=lane?lane->private:NULL;
	const struct qmp_phy_cfg*cfg;
	bool skip_reset;
	int r;
	if(unlikely(!qmp||!(cfg=qmp->cfg)))return EINVAL;
	if((r=qmp_pcie_enable_vregs(qmp))!=0)return r;
	if((r=qmp_pcie_set_resets(qmp,false))!=0)goto fail_vregs;
	if((r=qmp_pcie_enable_clocks(qmp->clks,QMP_PCIE_MAX_CLOCKS))!=0)
		goto fail_vregs;
	/* PCS reads require supplies, configuration reset release and clocks. */
	qmp->skip_init=qmp->nocsr_reset&&qmp_pcie_check_bits(&qmp->pcs,cfg->regs[QPHY_START_CTRL],SERDES_START|PCS_START)&&
		qmp_pcie_check_bits(&qmp->pcs,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL],cfg->pwrdn_ctrl);
	skip_reset=qmp->skip_init&&!qmp_pcie_check_bits(&qmp->pcs,cfg->regs[QPHY_PCS_STATUS],cfg->phy_status);
	if(!qmp->skip_init&&!cfg->tbls.serdes_num){
		dev_err(qmp->dev,"initialization sequence is unavailable");
		r=ENODATA;
		goto fail_clocks;
	}
	if(!qmp->skip_init&&(r=qmp_pcie_set_resets(qmp,true))!=0)goto fail_resets;
	if(!skip_reset){
		if((r=qmp_pcie_nocsr_reset(qmp,true))!=0)goto fail_resets;
		usleep(200);
	}
	if(!qmp->skip_init&&(r=qmp_pcie_set_resets(qmp,false))!=0)goto fail_resets;
	qmp->initialized=true;
	return 0;
fail_resets:
	if(!qmp->skip_init)qmp_pcie_assert_resets(qmp);
fail_clocks:
	qmp_pcie_disable_clocks(qmp->clks,QMP_PCIE_MAX_CLOCKS);
fail_vregs:
	qmp_pcie_disable_vregs(qmp);
	return r;
}

static void qmp_pcie_power_off(phy*lane){
	qcom_qmp_pcie*qmp=lane?lane->private:NULL;
	const struct qmp_phy_cfg*cfg;
	if(!qmp||!qmp->powered||!(cfg=qmp->cfg))return;
	qmp_pcie_disable_clocks(qmp->pipe_clks,QMP_PCIE_MAX_PIPE_CLKS);
	if(qmp->nocsr_reset){
		if(qmp_pcie_nocsr_reset(qmp,true)==0)qmp->skip_init=true;
	}else{
		(void)qmp_pcie_update(&qmp->pcs,cfg->regs[QPHY_SW_RESET],SW_RESET,SW_RESET);
		(void)qmp_pcie_update(&qmp->pcs,cfg->regs[QPHY_START_CTRL],SERDES_START|PCS_START,0);
		(void)qmp_pcie_update(&qmp->pcs,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL],cfg->pwrdn_ctrl,0);
	}
	qmp->powered=false;
}

static void qmp_pcie_exit(phy*lane){
	qcom_qmp_pcie*qmp=lane?lane->private:NULL;
	if(!qmp||!qmp->initialized)return;
	if(qmp->powered)qmp_pcie_power_off(lane);
	if(qmp->nocsr_reset)(void)qmp_pcie_nocsr_reset(qmp,true);
	else qmp_pcie_assert_resets(qmp);
	qmp_pcie_disable_clocks(qmp->clks,QMP_PCIE_MAX_CLOCKS);
	qmp_pcie_disable_vregs(qmp);
	qmp->initialized=false;
}

static int qmp_pcie_power_on(phy*lane){
	qcom_qmp_pcie*qmp=lane?lane->private:NULL;
	const struct qmp_phy_cfg*cfg;
	const struct qmp_phy_cfg_tbls*mode_tbls;
	uint32_t status=0;
	int r;
	if(unlikely(!qmp||!(cfg=qmp->cfg)||!qmp->initialized))return EINVAL;
	if(qmp->powered)return 0;
	if(!qmp->skip_init){
		if((r=qmp_pcie_update(&qmp->pcs,cfg->regs[QPHY_PCS_POWER_DOWN_CONTROL],cfg->pwrdn_ctrl,cfg->pwrdn_ctrl))!=0)return r;
		mode_tbls=qmp->mode==PHY_MODE_PCIE_EP?cfg->tbls_ep:cfg->tbls_rc;
		if((r=qmp_pcie_write_registers(qmp,&cfg->tbls))!=0)return r;
		if((r=qmp_pcie_write_registers(qmp,mode_tbls))!=0)return r;
	}
	if((r=qmp_pcie_enable_clocks(qmp->pipe_clks,QMP_PCIE_MAX_PIPE_CLKS))!=0)return r;
	if((r=qmp_pcie_nocsr_reset(qmp,false))!=0)goto fail_pipe;
	if(!qmp->skip_init){
		if((r=qmp_pcie_update(&qmp->pcs,cfg->regs[QPHY_SW_RESET],SW_RESET,0))!=0)goto fail_pipe;
		if((r=qmp_pcie_update(&qmp->pcs,cfg->regs[QPHY_START_CTRL],SERDES_START|PCS_START,SERDES_START|PCS_START))!=0)goto fail_pipe;
		if(!cfg->skip_start_delay)usleep(1000);
	}
	for(unsigned elapsed=0;elapsed<=QMP_PCIE_TIMEOUT_US;
		elapsed+=QMP_PCIE_POLL_US){
		if((r=qmp_pcie_read(&qmp->pcs,cfg->regs[QPHY_PCS_STATUS],&status))!=0)goto fail_pipe;
		if(!(status&cfg->phy_status)){
			qmp->powered=true;
			return 0;
		}
		if(elapsed!=QMP_PCIE_TIMEOUT_US)usleep(QMP_PCIE_POLL_US);
	}
	dev_err(qmp->dev,"PHY initialization timed out (status 0x%08x)",status);
	r=ETIMEDOUT;
fail_pipe:
	qmp_pcie_disable_clocks(qmp->pipe_clks,QMP_PCIE_MAX_PIPE_CLKS);
	return r;
}

static int qmp_pcie_set_mode(phy*lane,phy_mode mode,unsigned submode){
	qcom_qmp_pcie*qmp=lane?lane->private:NULL;
	if(unlikely(!qmp||mode!=PHY_MODE_PCIE))return EINVAL;
	switch(submode){
	case PHY_MODE_PCIE_RC:
	case PHY_MODE_PCIE_EP:qmp->mode=submode;return 0;
	default:return EINVAL;
	}
}

static int qmp_pcie_configure(phy*lane,const void*options){
	qcom_qmp_pcie*qmp=lane?lane->private:NULL;
	const phy_configure_opts_pcie*opts=options;
	int r;
	if(unlikely(!qmp||!qmp->cfg||!opts||!opts->lanes))return EINVAL;
	if((opts->lanes!=1&&opts->lanes!=2&&opts->lanes!=4&&opts->lanes!=8)||
		opts->lanes>(unsigned)qmp->cfg->lanes)return EINVAL;
	qmp->num_lanes=opts->lanes;
	if(!qmp->tcsr_4ln_map)return 0;
	r=qmp_pcie_configure_4ln_io(qmp,opts->lanes,
		qcom_scm_is_available()?qcom_scm_io_writel:NULL);
	return r;
}

const phy_ops qmp_pcie_phy_ops={
	.init=qmp_pcie_init,
	.exit=qmp_pcie_exit,
	.power_on=qmp_pcie_power_on,
	.power_off=qmp_pcie_power_off,
	.set_mode=qmp_pcie_set_mode,
	.configure=qmp_pcie_configure,
};

static void qmp_pcie_put_resources(qcom_qmp_pcie*qmp){
	for(unsigned i=0;i<qmp->num_vregs;i++){
		regulator_put(qmp->vregs[i]);qmp->vregs[i]=NULL;
	}
	qmp->num_vregs=0;
	reset_control_put(qmp->nocsr_reset),qmp->nocsr_reset=NULL;
	for(unsigned i=0;i<qmp->num_resets;i++){
		reset_control_put(qmp->resets[i]);qmp->resets[i]=NULL;
	}
	qmp->num_resets=0;
	for(unsigned i=0;i<QMP_PCIE_MAX_PIPE_CLKS;i++){
		clk_put(qmp->pipe_clks[i]);qmp->pipe_clks[i]=NULL;
	}
	for(unsigned i=0;i<QMP_PCIE_MAX_CLOCKS;i++){
		clk_put(qmp->clks[i]);qmp->clks[i]=NULL;
	}
}

static int qmp_pcie_get_resources(qcom_qmp_pcie*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	int r;
	for(unsigned i=0;i<ARRAY_SIZE(qmp_pciephy_clk_l);i++){
		qmp->clks[i]=clk_get_optional(qmp->dev,qmp_pciephy_clk_l[i]);
		if(!qmp->clks[i]&&errno)return errno;
	}
	if(qmp->legacy){
		qmp->legacy_clock_consumer.of=qmp->provider_node;
		qmp->pipe_clks[0]=clk_get_index(&qmp->legacy_clock_consumer,0);
	}else{
		qmp->pipe_clks[0]=clk_get(qmp->dev,"pipe");
		qmp->pipe_clks[1]=clk_get_optional(qmp->dev,"pipediv2");
		if(!qmp->pipe_clks[1]&&errno)return errno;
	}
	if(!qmp->pipe_clks[0])return errno?:EPROBE_DEFER;
	for(unsigned i=0;i<(unsigned)cfg->num_resets;i++){
		qmp->resets[i]=reset_control_get(qmp->dev,cfg->reset_list[i]);
		if(!qmp->resets[i])return errno?:EPROBE_DEFER;
		qmp->num_resets++;
	}
	qmp->nocsr_reset=reset_control_get_optional(qmp->dev,"phy_nocsr");
	if(!qmp->nocsr_reset&&errno)return errno;
	for(unsigned i=0;i<(unsigned)cfg->num_vregs;i++){
		qmp->vregs[i]=regulator_get(qmp->dev,cfg->vreg_list[i]);
		if(!qmp->vregs[i])return errno?:EPROBE_DEFER;
		qmp->num_vregs++;
	}
	r=0;
	return r;
}

static void qmp_pcie_unregister_clocks(qcom_qmp_pcie*qmp){
	if(qmp->clock_provider_registered){
		(void)clk_provider_unregister(&qmp->clock_provider);
		qmp->clock_provider_registered=false;
	}
	while(qmp->clock_hw_count){
		qmp->clock_hw_count--;
		(void)clk_hw_unregister(qmp->clock_hws[qmp->clock_hw_count]);
	}
}

static int qmp_pcie_register_clocks(qcom_qmp_pcie*qmp){
	const struct qmp_phy_cfg*cfg=qmp->cfg;
	char*name;
	uint32_t cells;
	unsigned count=cfg->aux_clock_rate?2U:1U;
	int r;
	if(of_read_u32(&qmp->provider_node,"#clock-cells",&cells)<0||cells!=(cfg->aux_clock_rate?1U:0U))return EINVAL;
	name=of_read_string(&qmp->provider_node,"clock-output-names",NULL);
	if(!name)return ENOENT;
	if(strlen(name)>=sizeof(qmp->clock_names[QMP_PCIE_PIPE_CLK])){
		free(name);
		return EOVERFLOW;
	}
	strncpy(qmp->clock_names[QMP_PCIE_PIPE_CLK],name,sizeof(qmp->clock_names[QMP_PCIE_PIPE_CLK])-1);
	free(name);
	r=snprintf(
		qmp->clock_names[QMP_PCIE_PHY_AUX_CLK],
		sizeof(qmp->clock_names[QMP_PCIE_PHY_AUX_CLK]),
		"%s::phy_aux_clk",qmp->dev->id
	);
	if(r<0||(size_t)r>=sizeof(qmp->clock_names[QMP_PCIE_PHY_AUX_CLK]))
		return EOVERFLOW;
	qmp->clock_hws[QMP_PCIE_PIPE_CLK]=clk_fixed_rate_init(
		&qmp->pipe_fixed,qmp->clock_names[QMP_PCIE_PIPE_CLK],
		cfg->pipe_clock_rate?:125000000U);
	if(!qmp->clock_hws[QMP_PCIE_PIPE_CLK])return errno?:EINVAL;
	if(cfg->aux_clock_rate){
		qmp->clock_hws[QMP_PCIE_PHY_AUX_CLK]=clk_fixed_rate_init(
			&qmp->aux_fixed,qmp->clock_names[QMP_PCIE_PHY_AUX_CLK],
			cfg->aux_clock_rate);
		if(!qmp->clock_hws[QMP_PCIE_PHY_AUX_CLK])return errno?:EINVAL;
	}
	for(;qmp->clock_hw_count<count;qmp->clock_hw_count++)if(
		(r=clk_hw_register(qmp->clock_hws[qmp->clock_hw_count]))!=0)
		goto fail;
	qmp->clock_provider=(clk_provider){
		.dev=qmp->dev,
		.of_fdt=of_node_get_fdt(&qmp->provider_node),
		.of_node=qmp->provider_node.node,
		.clocks=qmp->clock_hws,
		.num_clocks=count,
		.clock_cells=cells,
		.of_node_valid=true,
	};
	if(!qmp->clock_provider.of_fdt){
		r=ENODEV;
		goto fail;
	}
	if((r=clk_provider_register(&qmp->clock_provider))!=0)goto fail;
	qmp->clock_provider_registered=true;
	return 0;
fail:
	qmp_pcie_unregister_clocks(qmp);
	return r;
}

static int qmp_pcie_register_phy(qcom_qmp_pcie*qmp){
	uint32_t cells;
	int r;
	if(of_read_u32(&qmp->provider_node,"#phy-cells",&cells)<0||cells!=0)
		return EINVAL;
	qmp->lane=(phy){
		.dev=qmp->dev,
		.ops=&qmp_pcie_phy_ops,
		.private=qmp,
	};
	if(qmp->legacy){
		qmp->lane.of_node=qmp->provider_node.node;
		qmp->lane.of_node_valid=true;
	}
	qmp->lanes[0]=&qmp->lane;
	qmp->provider=(phy_provider){
		.dev=qmp->dev,
		.phys=qmp->lanes,
		.count=1,
		.cells=0,
	};
	if((r=phy_provider_register(&qmp->provider))!=0)return r;
	return 0;
}

int qmp_pcie_probe(device*dev){
	qcom_qmp_pcie*qmp;
	int r;
	if(unlikely(!dev||!(qmp=dev->data)||!dev->of.match||!(qmp->cfg=dev->of.match->data)||!dev->res))return EINVAL;
	qmp->dev=dev,qmp->mode=PHY_MODE_PCIE_RC;
	if((r=qmp_pcie_find_legacy_child(qmp))!=0)return r;
	r=qmp->legacy?qmp_pcie_parse_legacy(qmp):qmp_pcie_parse_modern(qmp);
	if(r||(r=qmp_pcie_validate(qmp))!=0)return r;
	if((r=qmp_pcie_get_resources(qmp))!=0)goto fail_resources;
	if((r=qmp_pcie_register_clocks(qmp))!=0)goto fail_resources;
	if((r=qmp_pcie_register_phy(qmp))!=0)goto fail_clocks;
	dev_info(
		dev,
		"Qualcomm QMP PCIe PHY registered (%u lane%s)%s",
		(unsigned)qmp->cfg->lanes,qmp->cfg->lanes==1?"":"s",qmp->legacy?" (legacy DT)":""
	);
	return 0;
fail_clocks:
	qmp_pcie_unregister_clocks(qmp);
fail_resources:
	qmp_pcie_put_resources(qmp);
	return r;
}
