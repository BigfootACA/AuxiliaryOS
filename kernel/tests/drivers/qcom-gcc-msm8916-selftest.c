/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/soc/clock/qcom/qcom-gcc/core/qcom-gcc-private.h"
#include<dt-bindings/clock/qcom,gcc-msm8916.h>
#include<dt-bindings/reset/qcom,gcc-msm8916.h>
#include<kernel/tests/selftest.h>

static const qcom_gcc_clock_desc*msm8916_clock(const qcom_gcc_profile*p,unsigned id){
	return p&&id<p->num_clocks&&p->clocks[id].name?&p->clocks[id]:NULL;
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
done:
	free(fixture);
	log_info("=== Qualcomm MSM8916 GCC self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_gcc_msm8916,"qcom-gcc-msm8916",
	"Qualcomm MSM8916 GCC data self test",msm8916_selftest,SELFTEST_DEFAULT);
