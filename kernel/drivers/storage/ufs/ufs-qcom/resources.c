/* SPDX-License-Identifier: GPL-2.0 */
#include"ufs-qcom.h"

/* Peak bandwidth in kB/s, matching the Qualcomm UFS mainline table. */
const qcom_ufs_bw qcom_ufs_bw_table
	[QCOM_UFS_BW_MAX+1][QCOM_UFS_MAX_GEAR+1][QCOM_UFS_MAX_LANE+1]={
	[QCOM_UFS_BW_MIN][0][0]={0,0},
	[QCOM_UFS_BW_PWM][1][1]={922,1000},
	[QCOM_UFS_BW_PWM][2][1]={1844,1000},
	[QCOM_UFS_BW_PWM][3][1]={3688,1000},
	[QCOM_UFS_BW_PWM][4][1]={7376,1000},
	[QCOM_UFS_BW_PWM][5][1]={14752,1000},
	[QCOM_UFS_BW_PWM][1][2]={1844,1000},
	[QCOM_UFS_BW_PWM][2][2]={3688,1000},
	[QCOM_UFS_BW_PWM][3][2]={7376,1000},
	[QCOM_UFS_BW_PWM][4][2]={14752,1000},
	[QCOM_UFS_BW_PWM][5][2]={29504,1000},
	[QCOM_UFS_BW_HS_RA][1][1]={127796,1000},
	[QCOM_UFS_BW_HS_RA][2][1]={255591,1000},
	[QCOM_UFS_BW_HS_RA][3][1]={1492582,102400},
	[QCOM_UFS_BW_HS_RA][4][1]={2915200,204800},
	[QCOM_UFS_BW_HS_RA][5][1]={5836800,409600},
	[QCOM_UFS_BW_HS_RA][1][2]={255591,1000},
	[QCOM_UFS_BW_HS_RA][2][2]={511181,1000},
	[QCOM_UFS_BW_HS_RA][3][2]={1492582,204800},
	[QCOM_UFS_BW_HS_RA][4][2]={2915200,409600},
	[QCOM_UFS_BW_HS_RA][5][2]={5836800,819200},
	[QCOM_UFS_BW_HS_RB][1][1]={149422,1000},
	[QCOM_UFS_BW_HS_RB][2][1]={298189,1000},
	[QCOM_UFS_BW_HS_RB][3][1]={1492582,102400},
	[QCOM_UFS_BW_HS_RB][4][1]={2915200,204800},
	[QCOM_UFS_BW_HS_RB][5][1]={5836800,409600},
	[QCOM_UFS_BW_HS_RB][1][2]={298189,1000},
	[QCOM_UFS_BW_HS_RB][2][2]={596378,1000},
	[QCOM_UFS_BW_HS_RB][3][2]={1492582,204800},
	[QCOM_UFS_BW_HS_RB][4][2]={2915200,409600},
	[QCOM_UFS_BW_HS_RB][5][2]={5836800,819200},
	[QCOM_UFS_BW_MAX][0][0]={7643136,819200},
};

uint32_t qcom_ufs_read(qcom_ufs*q,unsigned offset){
	return mmio_read32(q->base+offset);
}

void qcom_ufs_write(qcom_ufs*q,unsigned offset,uint32_t value){
	mmio_write32(q->base+offset,value);
}

int qcom_ufs_update(qcom_ufs*q,unsigned offset,uint32_t mask,uint32_t value){
	uint32_t old;
	if(unlikely(offset>q->length||q->length-offset<sizeof(uint32_t)))
		return ERANGE;
	old=qcom_ufs_read(q,offset);
	qcom_ufs_write(q,offset,(old&~mask)|(value&mask));
	(void)qcom_ufs_read(q,offset);
	return 0;
}

int qcom_ufs_wait(qcom_ufs*q,unsigned offset,uint32_t mask,uint32_t expected,unsigned timeout_ms){
	uint64_t deadline=timer_is_initialized()?
		timer_read_milliseconds()+timeout_ms:0;
	uint64_t spins=(uint64_t)(timeout_ms?:1U)*100000U;
	while((qcom_ufs_read(q,offset)&mask)!=expected){
		if((deadline&&timer_read_milliseconds()>=deadline)||(!deadline&&!--spins))return ETIMEDOUT;
		cpu_relax();
	}
	return 0;
}

int qcom_ufs_check_errors(qcom_ufs*q,uint32_t status,bool line_reset_expected){
	uint32_t error[5];
	bool fatal=!!(status&(UFS_INT_FATAL_MASK|UFS_INT_UIC_LINK_LOST));
	if(status&UFS_INT_UIC_ERROR){
		for(unsigned i=0;i<ARRAY_SIZE(error);i++)
			error[i]=qcom_ufs_read(q,UFS_REG_UIC_ERROR_PHY+i*4);
		fatal|=(error[0]&UFS_UIC_ERROR_VALID)&&(error[0]&0x10U)&&!line_reset_expected;
		fatal|=(error[1]&UFS_UIC_ERROR_VALID)&&(error[1]&0x2000U);
		fatal|=(error[2]&UFS_UIC_ERROR_VALID)&&(error[2]&0x7U);
		fatal|=(error[3]&UFS_UIC_ERROR_VALID)&&(error[3]&0x7fU);
		fatal|=(error[4]&UFS_UIC_ERROR_VALID)&&(error[4]&0x1U);
		dev_debug(q->dev,"UIC status %#x: PA %#x DL %#x NL %#x TL %#x DME %#x%s",
			status,error[0],error[1],error[2],error[3],error[4],fatal?" (recovery required)":"");
	}
	if(fatal)dev_debug(q->dev,"UFS fatal interrupt status %#x",status);
	return fatal?EIO:0;
}

int qcom_ufs_icc_set_bw(qcom_ufs*q,uint32_t mem_bw,uint32_t cfg_bw){
	uint32_t old_mem,old_cfg;
	int r,rollback;
	if(unlikely(!q))return EINVAL;
	if(q->icc_legacy)return 0;
	if(unlikely(!q->icc_ddr||!q->icc_cpu))return ENODEV;
	old_mem=q->icc_mem_bw,old_cfg=q->icc_cfg_bw;
	if(old_mem==mem_bw&&old_cfg==cfg_bw)return 0;
	if((r=icc_set_bw(q->icc_ddr,0,mem_bw))!=0){
		rollback=icc_set_bw(q->icc_ddr,0,old_mem);
		if(rollback)dev_warn(q->dev,"failed to restore UFS-DDR vote: %s",strerror(rollback));
		return r;
	}
	if((r=icc_set_bw(q->icc_cpu,0,cfg_bw))!=0){
		rollback=icc_set_bw(q->icc_cpu,0,old_cfg);
		if(rollback)dev_warn(q->dev,"failed to restore CPU-UFS vote: %s",strerror(rollback));
		rollback=icc_set_bw(q->icc_ddr,0,old_mem);
		if(rollback)dev_warn(q->dev,"failed to restore UFS-DDR vote: %s",strerror(rollback));
		return r;
	}
	q->icc_mem_bw=mem_bw,q->icc_cfg_bw=cfg_bw;
	return 0;
}

int qcom_ufs_icc_update_bw(qcom_ufs*q){
	qcom_ufs_bw_mode mode;
	qcom_ufs_bw bw;
	unsigned gear,lane;
	if(unlikely(!q))return EINVAL;
	gear=MIN(MAX(q->gear,1U),QCOM_UFS_MAX_GEAR);
	lane=MIN(MAX(q->lanes,1U),QCOM_UFS_MAX_LANE);
	mode=q->hs_mode?(q->rate==2?QCOM_UFS_BW_HS_RB:QCOM_UFS_BW_HS_RA):
		QCOM_UFS_BW_PWM;
	bw=qcom_ufs_bw_table[mode][gear][lane];
	return qcom_ufs_icc_set_bw(q,bw.mem,bw.cfg);
}

void qcom_ufs_icc_release(qcom_ufs*q){
	qcom_ufs_bw minimum=qcom_ufs_bw_table[QCOM_UFS_BW_MIN][0][0];
	int r;
	if(!q)return;
	if(q->icc_ddr&&q->icc_cpu&&(q->icc_mem_bw||q->icc_cfg_bw)&&(r=qcom_ufs_icc_set_bw(q,minimum.mem,minimum.cfg))!=0)
		dev_warn(q->dev,"failed to clear UFS interconnect votes: %s",strerror(r));
	icc_put(q->icc_cpu),q->icc_cpu=NULL;
	icc_put(q->icc_ddr),q->icc_ddr=NULL;
	q->icc_mem_bw=0,q->icc_cfg_bw=0;
}

int qcom_ufs_icc_init(qcom_ufs*q){
	qcom_ufs_bw max=qcom_ufs_bw_table[QCOM_UFS_BW_MAX][0][0];
	int r;
	if(unlikely(!q||!q->dev))return EINVAL;
	/* Downstream SDM845 bindings use qcom,msm-bus vectors and do not
	 * describe Linux interconnect endpoints.  UFS remains functional when
	 * those optional bandwidth votes are unavailable. */
	if(of_count_u32(&q->dev->of,"interconnects")<=0){
		q->icc_legacy=true;
		return 0;
	}
	errno=0,q->icc_ddr=icc_get(q->dev,"ufs-ddr");
	if(!q->icc_ddr){
		r=errno?:ENODEV;
		if(r!=EPROBE_DEFER)dev_err(q->dev,"failed to acquire UFS-DDR interconnect: %s",strerror(r));
		return r;
	}
	errno=0,q->icc_cpu=icc_get(q->dev,"cpu-ufs");
	if(!q->icc_cpu){
		r=errno?:ENODEV;
		if(r!=EPROBE_DEFER)dev_err(q->dev,"failed to acquire CPU-UFS interconnect: %s",strerror(r));
		goto fail;
	}
	if((r=qcom_ufs_icc_set_bw(q,max.mem,max.cfg))!=0){
		dev_err(q->dev,"failed to set initial UFS interconnect vote: %s",strerror(r));
		goto fail;
	}
	return 0;
fail:
	qcom_ufs_icc_release(q);
	return r;
}

static int qcom_ufs_phy_reset_assert(reset_controller*controller,uint32_t id){
	qcom_ufs*q=controller?controller->private:NULL;
	if(unlikely(!q||id))return EINVAL;
	CHKRET(qcom_ufs_update(q,QCOM_UFS_CFG1,QCOM_UFS_PHY_SOFT_RESET,QCOM_UFS_PHY_SOFT_RESET));
	usleep(1000);
	return 0;
}

static int qcom_ufs_phy_reset_deassert(reset_controller*controller,uint32_t id){
	qcom_ufs*q=controller?controller->private:NULL;
	if(unlikely(!q||id))return EINVAL;
	CHKRET(qcom_ufs_update(q,QCOM_UFS_CFG1,QCOM_UFS_PHY_SOFT_RESET,0));
	usleep(1000);
	return 0;
}

static int qcom_ufs_phy_reset_status(reset_controller*controller,uint32_t id){
	qcom_ufs*q=controller?controller->private:NULL;
	if(unlikely(!q||id))return EINVAL;
	return !!(qcom_ufs_read(q,QCOM_UFS_CFG1)&QCOM_UFS_PHY_SOFT_RESET);
}

const reset_controller_ops qcom_ufs_phy_reset_ops={
	.assert_reset=qcom_ufs_phy_reset_assert,
	.deassert_reset=qcom_ufs_phy_reset_deassert,
	.status=qcom_ufs_phy_reset_status,
};

static uint64_t qcom_ufs_opp_rate(qcom_ufs*q,unsigned index){
	of_phandle_args args;
	uint64_t best=0,rate;
	uint32_t table_rate;
	unsigned position=index*2U+1U;
	int count=of_count_u32(&q->dev->of,"freq-table-hz");
	if(count>0&&(unsigned)count>position&&of_read_u32_index(&q->dev->of,"freq-table-hz",(int)position,&table_rate)==0)return table_rate;
	if(of_parse_phandle_with_fixed_args(&q->dev->of,"operating-points-v2",0,0,&args)!=0)return 0;
	fdt tree=of_node_get_fdt(&args.node);
	if(!tree)return 0;
	for(int node=fdt_first_subnode(tree,args.node.node);node>=0;node=fdt_next_subnode(tree,node)){
		of_node opp={.fdt=args.node.fdt,.node=node};
		if(!of_is_enabled(&opp))continue;
		if(of_read_u64_index(&opp,"opp-hz",(int)index,&rate)==0&&rate>best)
			best=rate;
	}
	return best;
}

int qcom_ufs_validate_freq_table_count(int table_count,unsigned clock_count){
	if(table_count==-FDT_ERR_NOTFOUND)return 0;
	if(table_count<0)return EINVAL;
	if(clock_count>INT_MAX/2U)return EOVERFLOW;
	return (unsigned)table_count==clock_count*2U?0:EINVAL;
}

static int qcom_ufs_lane_clock(const char*name){
	static const char*const names[QCOM_UFS_MAX_LANE_CLOCKS]={
		"rx_lane0_sync_clk",
		"tx_lane0_sync_clk",
		"rx_lane1_sync_clk",
		"tx_lane1_sync_clk",
	};
	if(!name)return -1;
	for(unsigned i=0;i<ARRAY_SIZE(names);i++)if(!strcmp(name,names[i]))return (int)i;
	return -1;
}

void qcom_ufs_disable_lane_clocks(qcom_ufs*q){
	if(!q)return;
	for(unsigned slot=QCOM_UFS_MAX_LANE_CLOCKS;slot;slot--){
		unsigned encoded=q->lane_clocks[slot-1U];
		unsigned index;
		if(!encoded)continue;
		index=encoded-1U;
		if(q->enabled_clock_mask&BIT(index)){
			clk_disable_unprepare(q->clocks[index]);
			q->enabled_clock_mask&=~(uint32_t)BIT(index);
		}
	}
}

int qcom_ufs_enable_lane_clocks(qcom_ufs*q){
	uint32_t enabled=0;
	int r;
	if(unlikely(!q))return EINVAL;
	for(unsigned slot=0;slot<QCOM_UFS_MAX_LANE_CLOCKS;slot++){
		unsigned encoded=q->lane_clocks[slot];
		unsigned index;
		if(!encoded)continue;
		index=encoded-1U;
		if(q->enabled_clock_mask&BIT(index))continue;
		if((r=clk_prepare_enable(q->clocks[index]))!=0)goto fail;
		q->enabled_clock_mask|=(uint32_t)BIT(index);
		enabled|=(uint32_t)BIT(index);
	}
	return 0;
fail:
	for(unsigned slot=QCOM_UFS_MAX_LANE_CLOCKS;slot;slot--){
		unsigned encoded=q->lane_clocks[slot-1U];
		unsigned index;
		if(!encoded)continue;
		index=encoded-1U;
		if(enabled&BIT(index)){
			clk_disable_unprepare(q->clocks[index]);
			q->enabled_clock_mask&=~(uint32_t)BIT(index);
		}
	}
	return r;
}

void qcom_ufs_disable_clocks(qcom_ufs*q){
	if(!q)return;
	qcom_ufs_disable_lane_clocks(q);
	for(unsigned i=q->clock_count;i;i--)if(q->enabled_clock_mask&BIT(i-1U)){
		clk_disable_unprepare(q->clocks[i-1U]);
		q->enabled_clock_mask&=~(uint32_t)BIT(i-1U);
	}
}

int qcom_ufs_get_enable_clocks(qcom_ufs*q){
	int count=of_count_string(&q->dev->of,"clock-names"),table_count,r;
	if(count<=0)return EINVAL;
	if((unsigned)count>QCOM_UFS_MAX_CLOCKS)return E2BIG;
	table_count=of_count_u32(&q->dev->of,"freq-table-hz");
	if((r=qcom_ufs_validate_freq_table_count(table_count,(unsigned)count))!=0)return r;
	for(int i=0;i<count;i++){
		char*name=of_read_string_index(&q->dev->of,"clock-names",i,NULL);
		uint64_t rate=qcom_ufs_opp_rate(q,(unsigned)i);
		int lane=qcom_ufs_lane_clock(name);
		q->clocks[i]=clk_get_index(q->dev,(unsigned)i);
		if(!q->clocks[i])return errno?:EPROBE_DEFER;
		q->clock_count++;
		if(rate&&(r=clk_set_rate(q->clocks[i],rate))!=0){
			if(!clk_get_rate(q->clocks[i]))return r;
			dev_warn(q->dev,"keeping %s at %" FMT_U64 " Hz: %s",name?:"clock",clk_get_rate(q->clocks[i]),strerror(r));
		}
		if(lane>=0){
			if(q->lane_clocks[lane])return EEXIST;
			q->lane_clocks[lane]=(uint8_t)i+1U;
		}else{
			if((r=clk_prepare_enable(q->clocks[i]))!=0)return r;
			q->enabled_clock_mask|=(uint32_t)BIT(i);
		}
		if(name&&!strcmp(name,"core_clk"))q->core_rate=clk_get_rate(q->clocks[i]);
		if(name&&!strcmp(name,"core_clk_unipro"))
			q->unipro_rate=clk_get_rate(q->clocks[i]);
	}
	q->mmio_active=true;
	return 0;
}

int qcom_ufs_disable_supplies(qcom_ufs*q){
	int first=0;
	for(unsigned i=QCOM_UFS_MAX_SUPPLIES;i;i--){
		unsigned index=i-1U;
		uint32_t bit=(uint32_t)BIT(index);
		int r;
		if(q->enabled_supply_mask&bit){
			r=regulator_disable(q->supplies[index]);
			if(r){
				if(!first)first=r;
				continue;
			}
			q->enabled_supply_mask&=~bit;
		}
		if(!(q->configured_supply_voltage_mask&bit))continue;
		r=regulator_set_voltage(q->supplies[index],0,(int)q->supply_voltage_max[index]);
		if(r&&r!=ENOTSUP){
			if(!first)first=r;
			continue;
		}
		q->configured_supply_voltage_mask&=~bit;
		q->supply_voltage_max[index]=0;
	}
	return first;
}

static int qcom_ufs_set_supply_voltage(qcom_ufs*q,unsigned index,const char*property){
	uint32_t minimum,maximum;
	int count,r;
	if(!property)return 0;
	count=of_count_u32(&q->dev->of,property);
	if(count==-FDT_ERR_NOTFOUND)return 0;
	if(count!=2)return EINVAL;
	if(
		of_read_u32_index(&q->dev->of,property,0,&minimum)!=0||
		of_read_u32_index(&q->dev->of,property,1,&maximum)!=0||
		minimum>maximum||maximum>(uint32_t)INT_MAX
	)return EINVAL;
	r=regulator_set_voltage(q->supplies[index],(int)minimum,(int)maximum);
	/* Fixed rails cannot change voltage, but can still power UFS. */
	if(r==ENOTSUP)return 0;
	if(r)return r;
	q->supply_voltage_max[index]=maximum;
	q->configured_supply_voltage_mask|=(uint32_t)BIT(index);
	return 0;
}

int qcom_ufs_get_enable_supplies(qcom_ufs*q){
	/*
	 * Enabled in this order, disabled in reverse. A downstream tree names
	 * the rail feeding VCCQ as qcom,vccq-parent: a kernel that ran before
	 * (one AuxOS was kexec'd from) may have dropped its vote for it.
	 */
	static const char*const names[QCOM_UFS_MAX_SUPPLIES]={
		"vdd-hba","vcc","qcom,vccq-parent","vccq","vccq2","qcom,vddp-ref-clk",
	};
	static const char*const loads[QCOM_UFS_MAX_SUPPLIES]={
		NULL,"vcc-max-microamp","qcom,vccq-parent-max-microamp","vccq-max-microamp",
		"vccq2-max-microamp","qcom,vddp-ref-clk-max-microamp",
	};
	static const char*const voltages[QCOM_UFS_MAX_SUPPLIES]={
		NULL,"vcc-voltage-level",NULL,"vccq-voltage-level","vccq2-voltage-level",NULL,
	};
	int r;
	for(unsigned i=0;i<QCOM_UFS_MAX_SUPPLIES;i++){
		uint32_t load;
		errno=0,q->supplies[i]=regulator_get_optional(q->dev,names[i]);
		if(!q->supplies[i]){
			if(errno&&errno!=ENODEV&&errno!=ENOENT)return errno;
			errno=0;
			continue;
		}
		q->supply_count=i+1;
		if((r=qcom_ufs_set_supply_voltage(q,i,voltages[i]))!=0)return r;
		if(loads[i]&&of_read_u32(&q->dev->of,loads[i],&load)==0&&load){
			r=regulator_set_load(q->supplies[i],(int)MIN(load,(uint32_t)INT_MAX));
			/* Fixed rails cannot change load mode, but can still power UFS. */
			if(r&&r!=ENOTSUP)return r;
		}
	}
	for(unsigned i=0;i<QCOM_UFS_MAX_SUPPLIES;i++)if(q->supplies[i]){
		if((r=regulator_enable(q->supplies[i]))!=0){
			int rollback=qcom_ufs_disable_supplies(q);
			return rollback?:r;
		}
		q->enabled_supply_mask|=(uint32_t)BIT(i);
	}
	return 0;
}

int qcom_ufs_get_device_reset(qcom_ufs*q){
	int r;
	errno=0,q->device_reset=gpiod_get_optional(q->dev,"reset",0);
	if(!q->device_reset){
		if(errno&&errno!=ENODEV&&errno!=ENOENT)return errno;
		errno=0;
		r=pinctrl_select_state(q->dev,"dev-reset-assert");
		if(r==ENOENT)return 0;
		if(r)return r;
		q->device_reset_pinctrl=true;
		return 0;
	}
	if((r=gpiod_request(q->device_reset,"ufs-device-reset"))!=0)return r;
	return gpiod_direction_output(q->device_reset,true);
}

int qcom_ufs_device_reset(qcom_ufs*q){
	int r;
	if(q->device_reset){
		if((r=gpiod_set_value(q->device_reset,true))!=0)return r;
	}else if(q->device_reset_pinctrl){
		if((r=pinctrl_select_state(q->dev,"dev-reset-assert"))!=0)return r;
	}else return 0;
	usleep(10);
	if(q->device_reset){
		if((r=gpiod_set_value(q->device_reset,false))!=0)return r;
	}else if((r=pinctrl_select_state(q->dev,"dev-reset-deassert"))!=0)return r;
	usleep(10);
	return 0;
}

int qcom_ufs_validate_dma(qcom_ufs*q){
	dma_addr_t descriptors_end,bounce_end;
	bool overflow=!q||!q->descriptors||!q->bounce;
	if(q){
		overflow|=q->descriptors_dma>UINT64_MAX-(QCOM_UFS_DESC_SIZE-1U);
		overflow|=q->bounce_dma>UINT64_MAX-(QCOM_UFS_BOUNCE_SIZE-1U);
	}
	if(unlikely(overflow))return EOVERFLOW;
	descriptors_end=q->descriptors_dma+QCOM_UFS_DESC_SIZE-1U;
	bounce_end=q->bounce_dma+QCOM_UFS_BOUNCE_SIZE-1U;
	/* UTRLBA and UTMRLBA reserve their low ten address bits. */
	if(unlikely(q->descriptors_dma&0x3ffU))return EINVAL;
	if(!(q->capabilities&UFS_CAP_64_ADDRESSING)&&(descriptors_end>UINT32_MAX||bounce_end>UINT32_MAX))return EOVERFLOW;
	return 0;
}

int qcom_ufs_uic(qcom_ufs*q,uint32_t command,uint32_t arg1,uint32_t arg2,uint32_t arg3,uint32_t*out){
	uint32_t status,result;
	bool power_mode=command==UFS_UIC_DME_SET&&
		arg1==ufs_uic_mib(UFS_PA_POWER_MODE);
	int r;
	if((r=qcom_ufs_wait(q,UFS_REG_CONTROLLER_STATUS,UFS_HCS_UIC_READY,UFS_HCS_UIC_READY,500))!=0){
		dev_error(
			q->dev,"UIC command %#x not ready: HCS %#x ARG1 %#x ARG2 %#x ARG3 %#x",
			command,qcom_ufs_read(q,UFS_REG_CONTROLLER_STATUS),arg1,arg2,arg3
		);
		return r;
	}
	qcom_ufs_write(q,UFS_REG_INTERRUPT_STATUS,UINT32_MAX);
	qcom_ufs_write(q,UFS_REG_UIC_ARG1,arg1);
	qcom_ufs_write(q,UFS_REG_UIC_ARG2,arg2);
	qcom_ufs_write(q,UFS_REG_UIC_ARG3,arg3);
	mem_barrier();
	qcom_ufs_write(q,UFS_REG_UIC_COMMAND,command);
	if((r=qcom_ufs_wait(q,UFS_REG_INTERRUPT_STATUS,UFS_INT_UIC_COMMAND_COMPLETE,UFS_INT_UIC_COMMAND_COMPLETE,1000))!=0){
		dev_error(
			q->dev,"UIC command %#x timed out: IS %#x HCS %#x ARG1 %#x ARG2 %#x ARG3 %#x",
			command,qcom_ufs_read(q,UFS_REG_INTERRUPT_STATUS),qcom_ufs_read(q,UFS_REG_CONTROLLER_STATUS),
			qcom_ufs_read(q,UFS_REG_UIC_ARG1),qcom_ufs_read(q,UFS_REG_UIC_ARG2),qcom_ufs_read(q,UFS_REG_UIC_ARG3)
		);
		return r;
	}
	result=qcom_ufs_read(q,UFS_REG_UIC_ARG2)&UFS_UIC_RESULT_MASK;
	if(out)*out=qcom_ufs_read(q,UFS_REG_UIC_ARG3);
	status=qcom_ufs_read(q,UFS_REG_INTERRUPT_STATUS);
	if(result){
		qcom_ufs_write(q,UFS_REG_INTERRUPT_STATUS,status);
		/* Link startup is retried by the protocol layer, which reports the
		 * final controller state if every attempt fails. */
		if(command==UFS_UIC_DME_LINK_STARTUP)return EPROTO;
		dev_error(
			q->dev,"UIC command %#x failed: result %#x IS %#x ARG1 %#x ARG2 %#x ARG3 %#x",
			command,result,status,qcom_ufs_read(q,UFS_REG_UIC_ARG1),qcom_ufs_read(q,UFS_REG_UIC_ARG2),
			qcom_ufs_read(q,UFS_REG_UIC_ARG3)
		);
		return EPROTO;
	}
	/* PA_PWRMODE can complete both events at once; preserve its W1C bit. */
	if((r=qcom_ufs_check_uic_errors(q,status,command,arg1))!=0){
		qcom_ufs_write(q,UFS_REG_INTERRUPT_STATUS,status);
		return r;
	}
	qcom_ufs_write(q,UFS_REG_INTERRUPT_STATUS,power_mode?UFS_INT_UIC_COMMAND_COMPLETE:status);
	if(power_mode){
		if((r=qcom_ufs_wait(q,UFS_REG_INTERRUPT_STATUS,UFS_INT_UIC_POWER_MODE,UFS_INT_UIC_POWER_MODE,1000))!=0)return r;
		status=qcom_ufs_read(q,UFS_REG_INTERRUPT_STATUS);
		r=qcom_ufs_check_errors(q,status,true);
		qcom_ufs_write(q,UFS_REG_INTERRUPT_STATUS,status);
		if(r)return r;
		if(((qcom_ufs_read(q,UFS_REG_CONTROLLER_STATUS)>>8)&7U)!=UFS_HCS_PWR_LOCAL){
			dev_error(
				q->dev,"UIC power-mode command did not reach local state: IS %#x HCS %#x",
				status,qcom_ufs_read(q,UFS_REG_CONTROLLER_STATUS)
			);
			return EIO;
		}
	}
	return 0;
}
