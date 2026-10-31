/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "qcom-geni-clock-test"
#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<kernel/soc/qcom/geni-se.h>
#include<kernel/tests/selftest.h>

static uint64_t geni_clock_parent_rate(clk_hw*hw,uint64_t parent_rate){
	(void)parent_rate;
	return *(uint64_t*)hw->private;
}

static const clk_ops geni_clock_parent_ops={.recalc_rate=geni_clock_parent_rate};

static int geni_clock_profile_test(const qcom_gcc_profile*profile,unsigned root_id,bool dfs){
	qcom_gcc_clock_desc desc=profile->clocks[root_id];
	uint32_t registers[64]={0},before[64];
	qcom_gcc_bank bank={.base=(uint8_t*)registers,.size=sizeof(registers)};
	device consumer={0};
	qcom_gcc_data data={.profile=profile,.banks=&bank,.num_banks=1,.dev=&consumer};
	uint64_t parent_rates[3]={19200000,600000000,300000000};
	clk_hw parents[3],*parent_hws[3];
	clk*parent_handles[3]={0};
	qcom_gcc_clock root={.owner=&data,.desc=&desc,.parent_hws=parent_hws,
		.parent_handles=parent_handles,.dfs_enabled=dfs};
	clk_hw*gate_parent=&root.hw;
	clk*gate_handle=NULL;
	qcom_gcc_clock_desc gate_desc={.type=QCOM_CLK_BRANCH,.parent_count=1};
	qcom_gcc_clock gate={.owner=&data,.desc=&gate_desc,.parent_hws=&gate_parent,
		.parent_handles=&gate_handle};
	clk clock={.hw=&gate.hw,.consumer=&consumer};
	geni_se engine={.dev=&consumer,.clock=&clock};
	const uint64_t*table=NULL;
	unsigned index=UINT_MAX;
	uint64_t source=0;
	if(desc.parent_count!=ARRAY_SIZE(parents)||desc.rate_count<GENI_MAX_CLK_LEVELS)
		return EINVAL;
	desc.reg=0;
	desc.bank=0;
	spinlock_init(&data.lock);
	for(unsigned parent=0;parent<ARRAY_SIZE(parents);parent++){
		const qcom_gcc_parent_desc*mapping=&profile->parents[desc.parent_start+parent];
		unsigned rate=mapping->config==0?0:mapping->config==1?1:2;
		parents[parent]=(clk_hw){.ops=&geni_clock_parent_ops,.private=&parent_rates[rate]};
		parent_hws[parent]=&parents[parent];
	}
	root.hw=(clk_hw){.ops=qcom_clock_ops(desc.type),.private=&root,
		.parents=parent_hws,.num_parents=desc.parent_count};
	gate.hw=(clk_hw){.ops=qcom_clock_ops(QCOM_CLK_BRANCH),.private=&gate,
		.parents=&gate_parent,.num_parents=1,.flags=CLK_SET_RATE_PARENT};
	for(unsigned level=0;level<GENI_MAX_CLK_LEVELS;level++){
		const qcom_gcc_rate*rate=&profile->rates[desc.rate_start+level];
		uint32_t config=((uint32_t)rate->source<<8)|rate->hid;
		if(rate->n)config|=QCOM_RCG_CFG_MODE_DUAL_EDGE;
		registers[QCOM_RCG_DFS_CFG_OFFSET(level)/4]=config;
		registers[QCOM_RCG_DFS_M_OFFSET(level)/4]=rate->m;
		registers[QCOM_RCG_DFS_N_OFFSET(level)/4]=~(rate->n-rate->m)&qcom_mask(desc.shift);
	}
	registers[QCOM_RCG_DFS_CMD_OFFSET/4]=dfs?QCOM_RCG_DFS_ENABLE:0;
	memcpy(before,registers,sizeof(before));
	int result=geni_se_clk_tbl_get(&engine,&table);
	if(result)return result;
	if(engine.num_clk_levels!=GENI_MAX_CLK_LEVELS||
		table[0]!=profile->rates[desc.rate_start].rate)return EIO;
	for(unsigned level=1;level<engine.num_clk_levels;level++)
		if(table[level]<=table[level-1])return EIO;
	if(memcmp(before,registers,sizeof(before)))return EIO;
	if((result=geni_se_clk_freq_match(&engine,115200U*16U,&index,&source,false)))return result;
	if(index!=0||source!=table[0]||source/((source+1843199U)/1843200U)/16U!=115200U)return EIO;
	if((result=geni_se_clk_freq_match(&engine,32000000U,&index,&source,false)))return result;
	if(source!=32000000U||index!=4)return EIO;
	if(dfs){
		if((result=clk_set_rate(&clock,source)))return result;
		if(clk_get_rate(&clock)!=source||memcmp(before,registers,sizeof(before)))return EIO;
	}
	return 0;
}

static int qcom_geni_clock_selftest(void){
	const qcom_gcc_profile_group*group=&qcom_gcc_kaanapali_profiles;
	const qcom_gcc_profile*profile=qcom_gcc_find_profile(group,"qcom,kaanapali-gcc");
	unsigned passed=0,failed=0;
	if(!profile)return ENODEV;
	for(unsigned root_id=0;root_id<profile->num_clocks;root_id++){
		const qcom_gcc_clock_desc*desc=&profile->clocks[root_id];
		if(!(desc->flags&QCOM_CLK_DFS))continue;
		if(desc->type!=QCOM_CLK_RCG2){
			log_error("FAIL: %s uses clock type %u",desc->name,desc->type);
			failed++;
		}else passed++;
	}
	const unsigned roots[]={73,110,114,116,120};
	for(unsigned root=0;root<ARRAY_SIZE(roots);root++)for(unsigned dfs=0;dfs<2;dfs++){
		int result=geni_clock_profile_test(profile,roots[root],dfs!=0);
		if(result){
			log_error("FAIL: %s DFS=%u: %s",profile->clocks[roots[root]].name,dfs,strerror(result));
			failed++;
		}else passed++;
	}
	log_info("GENI clock table self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_geni_clock,"qcom-geni-clock","Qualcomm GENI clock tables",qcom_geni_clock_selftest,SELFTEST_DEFAULT);
