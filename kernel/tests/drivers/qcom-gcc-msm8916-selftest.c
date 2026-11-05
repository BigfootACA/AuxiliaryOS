/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<dt-bindings/clock/qcom,gcc-msm8916.h>
#include<dt-bindings/reset/qcom,gcc-msm8916.h>
#include<kernel/tests/selftest.h>

static const qcom_gcc_clock_desc*msm8916_clock(const qcom_gcc_profile*p,unsigned id){
	return p&&id<p->num_clocks&&p->clocks[id].name?&p->clocks[id]:NULL;
}

static unsigned int handoff_clock_state_reads;

static int count_handoff_is_enabled(clk_hw*hw){
	(void)hw;
	handoff_clock_state_reads++;
	return -EIO;
}

static const clk_ops count_handoff_ops={
	.is_enabled=count_handoff_is_enabled,
};

typedef struct gcc_handoff_fixture{
	uint8_t*base;
	uint32_t update_reg;
	unsigned reads;
}gcc_handoff_fixture;

static int gcc_handoff_fixture_read(void*context,uint32_t reg,uint32_t*value){
	gcc_handoff_fixture*fixture=context;
	if(!fixture||!value)return -EINVAL;
	fixture->reads++;
	*value=mmio_read32(fixture->base+reg);
	if(reg==fixture->update_reg&&(*value&QCOM_RCG_CMD_UPDATE)){
		*value&=~QCOM_RCG_CMD_UPDATE;
		mmio_write32(fixture->base+reg,*value);
	}
	return 0;
}

/*
 * The bootloader hands the display and the rest of the SoC over running. The
 * probe must only read that state, and every clock or domain it saw on has to
 * survive until a consumer enables or powers it.
 */
static int msm8916_handoff_test(const qcom_gcc_profile*profile){
	const uint32_t size=0x100000U;
	qcom_gcc_clock*clocks=NULL;
	qcom_gcc_domain gdsc;
	qcom_gcc_bank bank;
	qcom_gcc_data data;
	uint8_t*fixture=NULL,*before=NULL;
	unsigned passed=0,failed=0,held=0;
	int rcg=-1;
	#define check_handoff(c,w) do{ \
		if(c){passed++;log_debug("pass: %s",w);} \
		else{failed++;log_error("FAIL: %s",w);} \
	}while(0)
	if(!profile)return EIO;
	fixture=zalloc(size);
	before=zalloc(size);
	clocks=zalloc(sizeof(*clocks)*profile->num_clocks);
	if(!fixture||!before||!clocks){
		free(fixture);
		free(before);
		free(clocks);
		return ENOMEM;
	}
	/* Everything the firmware could have left running. */
	memset(fixture,0xff,size);
	/* RCG command registers are active low: zero means the root is on. */
	for(unsigned id=0;id<profile->num_clocks;id++){
		const qcom_gcc_clock_desc*desc=&profile->clocks[id];
		if(desc->name&&qcom_is_rcg(desc->type))
			*(volatile uint32_t*)(fixture+desc->reg)=0;
	}
	bank=(qcom_gcc_bank){.base=fixture,.size=size};
	data=(qcom_gcc_data){
		.banks=&bank,.num_banks=1,.profile=profile,.clocks=clocks,
		.match_data=&qcom_gcc_msm8916_profiles,
	};
	for(unsigned id=0;id<profile->num_clocks;id++){
		const qcom_gcc_clock_desc*desc=&profile->clocks[id];
		qcom_gcc_clock*clock=&clocks[id];
		if(!desc->name)continue;
		clock->owner=&data;
		clock->desc=desc;
		clock->hw=(clk_hw){
			.name=desc->name,.ops=qcom_clock_ops(desc->type),.private=clock,
		};
	}
	memcpy(before,fixture,size);
	/* The probe path: no init table, read-only RCG and GDSC setup here. */
	check_handoff(qcom_gcc_initialize(&data)==0&&
		!memcmp(before,fixture,size),
		"write nothing in the profile register init");
	for(unsigned id=0;id<profile->num_clocks;id++){
		if(!clocks[id].desc||!qcom_is_rcg(clocks[id].desc->type))continue;
		if(rcg<0)rcg=(int)id;
		if(qcom_rcg_initialize(&clocks[id])!=0)check_handoff(0,
			"initialize every running RCG");
	}
	check_handoff(!memcmp(before,fixture,size),
		"never re-parent a running RCG at probe");
	check_handoff(qcom_gcc_handoff_hold(&data)==0,
		"read the firmware handoff state");
	for(unsigned id=0;id<profile->num_clocks;id++)
		if(clocks[id].handoff_hold)held++;
	check_handoff(held>0,"hold the clocks the firmware left enabled");
	check_handoff(clocks[GCC_USB_HS_AHB_CLK].handoff_hold,
		"hold the running USB AHB branch");
	check_handoff(clocks[0].handoff_hold,"hold the running GPLL0");
	check_handoff(rcg>=0&&clocks[rcg].handoff_hold,
		"hold the running root clock");
	check_handoff(!memcmp(before,fixture,size),
		"write nothing while reading the handoff state");
	{
		/* The MSM8916 PLLs are no-disable, so exercise the guard on a copy. */
		qcom_gcc_clock_desc desc=profile->clocks[GPLL0];
		qcom_gcc_clock pll=clocks[0];
		desc.flags=0;
		pll.desc=&desc;
		pll.hw.private=&pll;
		pll.handoff_hold=true;
		*(volatile uint32_t*)(fixture+desc.reg)=
			QCOM_PLL_OUTCTRL|QCOM_PLL_RESET_N|QCOM_PLL_BYPASSNL;
		memcpy(before,fixture,size);
		pll.hw.ops->disable(&pll.hw);
		check_handoff(!memcmp(before,fixture,size),
			"never gate a boot PLL no consumer owns");
		pll.handoff_hold=false;
		pll.hw.ops->disable(&pll.hw);
		check_handoff(memcmp(before,fixture,size)!=0,
			"let the consumer gate its PLL after takeover");
		memcpy(before,fixture,size);
	}
	if(rcg>=0)qcom_rcg_disable(&clocks[rcg].hw);
	check_handoff(!memcmp(before,fixture,size),
		"never re-parent a boot root no consumer owns");
	qcom_branch_disable(&clocks[GCC_USB_HS_AHB_CLK].hw);
	check_handoff(!memcmp(before,fixture,size),
		"never gate a boot branch no consumer owns");
	(void)qcom_branch_enable(&clocks[GCC_USB_HS_AHB_CLK].hw);
	check_handoff(!clocks[GCC_USB_HS_AHB_CLK].handoff_hold,
		"release the hold when a consumer enables the branch");
	qcom_branch_disable(&clocks[GCC_USB_HS_AHB_CLK].hw);
	check_handoff(memcmp(before,fixture,size)!=0,
		"let the consumer gate its clock after takeover");
	memset(fixture,0xff,size);
	memcpy(before,fixture,size);
	gdsc=(qcom_gcc_domain){
		.owner=&data,.desc=&profile->gdscs[MDSS_GDSC],
		.domain=(power_domain){.private=&gdsc},
	};
	check_handoff(qcom_gdsc_initialize(&gdsc)==0&&gdsc.handoff_hold,
		"record the running display domain");
	check_handoff(!memcmp(before,fixture,size),
		"write nothing while reading the display domain");
	check_handoff(qcom_gdsc_ops.power_off(&gdsc.domain)==0&&
		!memcmp(before,fixture,size),
		"never power off the boot display domain");
	log_info("=== Qualcomm MSM8916 handoff self test: %u passed, %u failed ===",
		passed,failed);
	#undef check_handoff
	free(fixture);
	free(before);
	free(clocks);
	return failed?EIO:0;
}

static int sdm845_unclaimed_handoff_test(void){
	const uint32_t size=0x100000U;
	const qcom_gcc_profile*profile=qcom_gcc_find_compatible_profile(
		&qcom_gcc_sdm845_profiles,"qcom,sdm845-dispcc");
	qcom_gcc_clock*clocks=NULL;
	clk_hw**hws=NULL;
	device dev={.id="qcom-gcc-unclaimed-profile"};
	qcom_gcc_data data;
	qcom_gcc_bank bank;
	gcc_handoff_fixture trace;
	uint8_t*fixture=NULL,*before=NULL,*expected=NULL;
	clk_hw fake_parent={.name="qcom-gcc-handoff-test-parent"};
	qcom_gcc_domain gdsc;
	int rcg=-1,branch=-1,parent=-1,result=EIO;
	unsigned passed=0,failed=0;
	#define check_unclaimed(c,w) do{ \
		if(c){passed++;log_debug("pass: %s",w);} \
		else{failed++;log_error("FAIL: %s",w);} \
	}while(0)
	if(!profile||!profile->num_clocks)return EIO;
	fixture=zalloc(size);
	before=zalloc(size);
	expected=zalloc(size);
	clocks=zalloc(sizeof(*clocks)*profile->num_clocks);
	hws=zalloc(sizeof(*hws)*profile->num_clocks);
	if(!fixture||!before||!expected||!clocks||!hws){
		result=ENOMEM;
		goto out;
	}
	memset(fixture,0xff,size);
	trace=(gcc_handoff_fixture){.base=fixture,.update_reg=UINT32_MAX};
	bank=(qcom_gcc_bank){
		.base=fixture,.size=size,.read=gcc_handoff_fixture_read,.context=&trace,
	};
	data=(qcom_gcc_data){
		.dev=&dev,.profile=profile,.clocks=clocks,.hws=hws,
		.banks=&bank,.num_banks=1,
		.match_data=&qcom_gcc_sdm845_profiles,
	};
	data.reset=(reset_controller){.private=&data};
	for(unsigned id=0;id<profile->num_clocks;id++){
		const qcom_gcc_clock_desc*desc=&profile->clocks[id];
		if(!desc->name)continue;
		clocks[id].owner=&data;
		clocks[id].desc=desc;
		clocks[id].hw=(clk_hw){
			.name=desc->name,.ops=qcom_clock_ops(desc->type),
			.private=&clocks[id],
		};
		hws[id]=&clocks[id].hw;
		if(desc->parent_count){
			clocks[id].parent_hws=zalloc(sizeof(*clocks[id].parent_hws)*desc->parent_count);
			clocks[id].parent_handles=zalloc(sizeof(*clocks[id].parent_handles)*desc->parent_count);
			if(!clocks[id].parent_hws||!clocks[id].parent_handles){
				result=ENOMEM;
				goto out;
			}
			clocks[id].hw.parents=clocks[id].parent_hws;
			clocks[id].hw.num_parents=desc->parent_count;
		}
		if(rcg<0&&qcom_rcg_shared(&clocks[id]))rcg=(int)id;
		if(branch<0&&desc->type==QCOM_CLK_BRANCH&&desc->mask&&
		   !(desc->flags&QCOM_CLK_NO_DISABLE))branch=(int)id;
	}
	check_unclaimed(!profile->hold_boot_handoff,
		"the SDM845 display profile leaves boot handoff disabled");
	{
		bool unflagged=true;
		const qcom_gcc_profile_group*groups[]={
			&qcom_gcc_sdm845_profiles,&qcom_gcc_sdm845_gpu_legacy_profiles,
		};
		for(unsigned group=0;group<ARRAY_SIZE(groups);group++)
			for(unsigned id=0;id<groups[group]->count;id++)
				if(groups[group]->profiles[id]&&
				   groups[group]->profiles[id]->hold_boot_handoff)unflagged=false;
		check_unclaimed(unflagged,
			"every SDM845 controller profile leaves boot handoff disabled");
	}
	check_unclaimed(profile->num_inits>0,
		"exercise the real SDM845 profile register initialization");
	memcpy(expected,fixture,size);
	for(unsigned index=0;index<profile->num_inits;index++){
		const qcom_gcc_reg_init*init=&profile->inits[index];
		uint32_t value=mmio_read32(expected+init->reg);
		mmio_write32(expected+init->reg,
			(value&~init->mask)|(init->value&init->mask));
	}
	trace.reads=0;
	check_unclaimed(qcom_gcc_initialize(&data)==0&&trace.reads==0&&
		!memcmp(fixture,expected,size),
		"keep the pre-handoff init bytes without adding profile reads");
	memcpy(before,fixture,size);
	handoff_clock_state_reads=0;
	for(unsigned id=0;id<profile->num_clocks;id++)
		if(clocks[id].desc)clocks[id].hw.ops=&count_handoff_ops;
	check_unclaimed(qcom_gcc_handoff_hold(&data)==0&&
		handoff_clock_state_reads==0&&
		!memcmp(before,fixture,size),
		"take no clock-state reads or register changes without the profile flag");
	{
		bool no_holds=true;
		for(unsigned id=0;id<profile->num_clocks;id++)
			if(clocks[id].handoff_hold)no_holds=false;
		check_unclaimed(no_holds,
			"leave all clock votes unheld without the profile flag");
	}
	for(unsigned id=0;id<profile->num_clocks;id++)
		if(clocks[id].desc)clocks[id].hw.ops=qcom_clock_ops(clocks[id].desc->type);
	check_unclaimed(rcg>=0,
		"find a shared SDM845 root for the pre-handoff path");
	check_unclaimed(branch>=0,
		"find a gateable SDM845 branch for the pre-handoff path");
	if(rcg>=0&&branch>=0){
		qcom_gcc_clock*root=&clocks[rcg];
		const qcom_gcc_clock_desc*root_desc=root->desc;
		const qcom_gcc_clock_desc*branch_desc=clocks[branch].desc;
		for(unsigned index=0;index<root_desc->parent_count;index++){
			const qcom_gcc_parent_desc*desc=
				&profile->parents[root_desc->parent_start+index];
			if(desc->config==root_desc->safe_src){
				root->parent_hws[index]=&fake_parent;
				parent=(int)index;
				break;
			}
		}
		check_unclaimed(parent>=0,
			"resolve a fixture parent for the SDM845 root clock");
		if(parent>=0){
			uint32_t branch_value,root_command,root_cfg;
			memset(fixture,0xff,size);
			branch_value=mmio_read32(fixture+branch_desc->reg);
			mmio_write32(fixture+branch_desc->reg,
				branch_value|branch_desc->mask);
			root_command=root_desc->reg;
			root_cfg=root_desc->reg+QCOM_RCG_CFG_REG;
			trace.update_reg=root_command;
			mmio_write32(fixture+root_command,0);
			mmio_write32(fixture+root_cfg,
				((root_desc->safe_src+1U)&7U)<<8|0x5aU);
			memcpy(expected,fixture,size);
			branch_value=mmio_read32(expected+branch_desc->reg)&~branch_desc->mask;
			mmio_write32(expected+branch_desc->reg,branch_value);
			mmio_write32(expected+root_cfg,(uint32_t)root_desc->safe_src<<8);
			memcpy(before,fixture,size);
			trace.reads=0;
			qcom_branch_disable(&clocks[branch].hw);
			check_unclaimed((mmio_read32(fixture+branch_desc->reg)&branch_desc->mask)==0,
				"gate a previously enabled SDM845 branch on final release");
			qcom_rcg_disable(&root->hw);
			check_unclaimed(root->parked&&mmio_read32(fixture+root_cfg)==
				(uint32_t)root_desc->safe_src<<8&&
				!memcmp(fixture,expected,size),
				"re-parent the shared SDM845 root exactly as the pre-handoff path");
		}
	}
	{
		const qcom_gcc_gdsc_desc*desc=&profile->gdscs[0];
		gdsc=(qcom_gcc_domain){
			.owner=&data,.desc=desc,
			.domain={.name=desc->name,.private=&gdsc},
		};
		memset(fixture,0xff,size);
		memcpy(before,fixture,size);
		check_unclaimed(qcom_gdsc_initialize(&gdsc)==0&&
			gdsc.domain.powered&&!gdsc.handoff_hold&&
			!memcmp(before,fixture,size),
			"do not hold a powered SDM845 domain without the profile flag");
		memcpy(before,fixture,size);
		check_unclaimed(qcom_gdsc_ops.power_off(&gdsc.domain)==0&&
			!gdsc.handoff_hold&&memcmp(before,fixture,size)!=0,
			"keep SDM845 domain power-off behavior without the profile flag");
	}
	{
		qcom_gcc_profile reset_profile=*profile;
		qcom_gcc_reset_desc reset_desc={
			.reg=0x3100U,.bit=0U,.bank=0U,.valid=true,
		};
		qcom_gcc_gdsc_desc reset_domain_desc={
			.name="reset-domain",.gdscr=0x3000U,.bank=0U,
			.pwrsts=QCOM_GDSC_PWRSTS_ON,.parent=-1,.reset_count=1U,
		};
		uint16_t reset_id=0U;
		qcom_gcc_domain reset_gdsc;
		reset_profile.resets=&reset_desc;
		reset_profile.num_resets=1U;
		reset_profile.gdscs=&reset_domain_desc;
		reset_profile.num_gdscs=1U;
		reset_profile.gdsc_resets=&reset_id;
		reset_profile.num_gdsc_resets=1U;
		data.profile=&reset_profile;
		memset(fixture,0xff,size);
		mmio_write32(fixture+reset_domain_desc.gdscr,QCOM_GDSC_POWER_ON);
		mmio_write32(fixture+reset_desc.reg,0U);
		memcpy(before,fixture,size);
		reset_gdsc=(qcom_gcc_domain){
			.owner=&data,.desc=&reset_domain_desc,
			.domain={.name=reset_domain_desc.name,.private=&reset_gdsc},
		};
		check_unclaimed(qcom_gdsc_initialize(&reset_gdsc)==0&&
			reset_gdsc.domain.powered&&!reset_gdsc.handoff_hold&&
			!memcmp(before,fixture,size),
			"leave an unflagged powered reset domain unheld at probe");
		memcpy(before,fixture,size);
		check_unclaimed(qcom_gdsc_ops.power_off(&reset_gdsc.domain)==0&&
			mmio_read32(fixture+reset_desc.reg)==BIT(0)&&
			memcmp(before,fixture,size)!=0,
			"keep the pre-handoff reset assertion path without the profile flag");
		data.profile=profile;
	}
	log_info("=== Qualcomm SDM845 unclaimed profile self test: %u passed, %u failed ===",
		passed,failed);
	result=failed?EIO:0;
out:
	if(clocks)
		for(unsigned id=0;profile&&id<profile->num_clocks;id++){
			free(clocks[id].parent_hws);
			free(clocks[id].parent_handles);
		}
	free(fixture);
	free(before);
	free(expected);
	free(clocks);
	free(hws);
	#undef check_unclaimed
	return result;
}

static int msm8916_selftest(void){
	const qcom_gcc_profile*profile=qcom_gcc_find_compatible_profile(
		&qcom_gcc_msm8916_profiles,"qcom,gcc-msm8916");
	const qcom_gcc_clock_desc*src,*system,*ahb,*sleep;
	uint8_t*fixture=NULL;
	qcom_gcc_bank bank;
	qcom_gcc_data data;
	qcom_gcc_clock clock;
	clk_hw hw;
	unsigned passed=0,failed=0;
	#define check(c,w) do{ \
		if(c){passed++;log_debug("pass: %s",w);} \
		else{failed++;log_error("FAIL: %s",w);} \
	}while(0)
	check(profile!=NULL,"resolve the MSM8916 GCC profile");
	if(!profile)goto done;
	check(profile->num_clocks==GCC_MSS_Q6_BIMC_AXI_CLK+1,
		"cover every clock id in the mainline binding");
	check(profile->num_resets==GCC_SMMU_CATS_BCR+1,
		"cover every reset id in the mainline binding");
	check(profile->num_gdscs==OXILI_GDSC+1,
		"cover every GDSC id in the mainline binding");
	{
		bool complete=true;
		for(unsigned id=0;id<profile->num_clocks;id++)
			if(!profile->clocks[id].name)complete=false;
		check(complete,"define every clock id in the mainline binding");
	}
	fixture=zalloc(0x100000U);
	check(fixture!=NULL,"allocate the GCC MMIO fixture");
	if(!fixture)goto done;
	bank=(qcom_gcc_bank){.base=fixture,.size=0x100000U};
	data=(qcom_gcc_data){.banks=&bank,.num_banks=1,.profile=profile};
	check(qcom_gcc_validate(&data)==0,"validate the MSM8916 clock table");
	src=msm8916_clock(profile,USB_HS_SYSTEM_CLK_SRC);
	system=msm8916_clock(profile,GCC_USB_HS_SYSTEM_CLK);
	ahb=msm8916_clock(profile,GCC_USB_HS_AHB_CLK);
	sleep=msm8916_clock(profile,GCC_USB2A_PHY_SLEEP_CLK);
	check(src&&src->type==QCOM_CLK_RCG2&&src->reg==0x41010U&&
		src->width==5U&&src->rate_count==1U&&profile->rates[src->rate_start].rate==80000000U,
		"decode the USB HS system source from the mainline binding");
	check(system&&system->type==QCOM_CLK_BRANCH&&system->reg==0x41004U&&
		system->mask==1U&&system->halt_reg==0x41004U&&
		(system->flags&QCOM_CLK_RATE_PARENT),
		"decode the USB HS system branch");
	check(ahb&&ahb->type==QCOM_CLK_BRANCH&&ahb->reg==0x41008U&&
		ahb->mask==1U&&ahb->halt_reg==0x41008U&&
		(ahb->flags&QCOM_CLK_RATE_PARENT),
		"decode the USB HS AHB branch");
	check(sleep&&sleep->type==QCOM_CLK_BRANCH&&sleep->reg==0x4102cU&&
		sleep->mask==1U&&sleep->halt_reg==0x4102cU&&
		(sleep->flags&QCOM_CLK_RATE_PARENT),
		"decode the USB PHY sleep branch");
	check(system&&system->parent_count==1U&&
		profile->parents[system->parent_start].internal==USB_HS_SYSTEM_CLK_SRC,
		"parent the USB HS system branch at its source");
	check(ahb&&ahb->parent_count==1U&&
		profile->parents[ahb->parent_start].internal==PCNOC_BFDCD_CLK_SRC,
		"parent the USB HS AHB branch at PCNOC");
	check(sleep&&sleep->parent_count==1U&&
		profile->parents[sleep->parent_start].name&&
		!strcmp(profile->parents[sleep->parent_start].name,"sleep_clk"),
		"parent the USB PHY sleep branch at the sleep clock");
	check(profile->resets[GCC_USB_HS_BCR].valid&&
		profile->resets[GCC_USB_HS_BCR].reg==0x41000U,
		"map the USB HS reset id");
	check(profile->resets[GCC_USB2A_PHY_BCR].valid&&
		profile->resets[GCC_USB2A_PHY_BCR].reg==0x41028U,
		"map the USB PHY reset id");
	check(!profile->gdscs[BIMC_GDSC].name&&
		profile->gdscs[VENUS_GDSC].gdscr==0x4c018U&&
		profile->gdscs[MDSS_GDSC].gdscr==0x4d078U&&
		profile->gdscs[JPEG_GDSC].gdscr==0x5701cU&&
		profile->gdscs[VFE_GDSC].gdscr==0x58034U&&
		profile->gdscs[OXILI_GDSC].gdscr==0x5901cU,
		"map the mainline GDSC ids");
	for(unsigned id=0;id<profile->num_resets;id++)
		check(profile->resets[id].valid,"keep every mainline reset id valid");
	for(unsigned id=0;id<profile->num_clocks;id++){
		const qcom_gcc_clock_desc*desc=&profile->clocks[id];
		if(!desc->name||!qcom_is_rcg(desc->type))continue;
		for(unsigned i=0;i<desc->rate_count;i++){
			bool mapped=false;
			for(unsigned p=0;p<desc->parent_count;p++)
				if(profile->parents[desc->parent_start+p].config==
					profile->rates[desc->rate_start+i].source)mapped=true;
			check(mapped,"map every rate selector to a named parent");
		}
	}
	clock=(qcom_gcc_clock){.owner=&data,.desc=msm8916_clock(profile,0)};
	hw=(clk_hw){.name=clock.desc->name,.ops=qcom_clock_ops(QCOM_CLK_PLL_LN),.private=&clock};
	*(volatile uint32_t*)(fixture+clock.desc->reg+0x04U)=21U;
	*(volatile uint32_t*)(fixture+clock.desc->reg+0x08U)=0U;
	*(volatile uint32_t*)(fixture+clock.desc->reg+0x0cU)=1U;
	check(hw.ops->recalc_rate(&hw,19200000U)==403200000U,
		"calculate a classic L/M/N PLL rate");
	*(volatile uint32_t*)(fixture+clock.desc->reg)=QCOM_PLL_OUTCTRL;
	check(hw.ops->is_enabled(&hw),"read the classic PLL lock state");
	check(profile->hold_boot_handoff,
		"enable boot handoff only in the MSM8916 GCC profile");
	if(msm8916_handoff_test(profile)!=0)failed++;
	if(sdm845_unclaimed_handoff_test()!=0)failed++;
done:
	free(fixture);
	log_info("=== Qualcomm MSM8916 GCC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_gcc_msm8916,"qcom-gcc-msm8916",
	"Qualcomm MSM8916 GCC data self test",msm8916_selftest,SELFTEST_DEFAULT);
