/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../../drivers/connections/pinctrl/qcom/qcom-msm/msm-pinctrl-private.h"
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/tests/selftest.h>
#include<limits.h>
#include<string.h>

static const char*function_name(const struct msm_pinctrl_soc_data*soc,unsigned function){
	return function<soc->nfunctions?soc->functions[function].name:NULL;
}

static unsigned find_function(const struct msm_pinctrl_soc_data*soc,const char*name){
	for(unsigned function=0;function<soc->nfunctions;function++)
		if(soc->functions[function].name&&strcmp(soc->functions[function].name,name)==0)return function;
	return UINT_MAX;
}

static bool group_in_function(const struct pinfunction*function,const char*name){
	for(unsigned i=0;i<function->ngroups;i++)
		if(strcmp(function->groups[i],name)==0)return true;
	return false;
}

static bool gpio_layout_valid(const struct msm_pinctrl_soc_data*soc,int target_bit){
	unsigned groups=0;
	for(unsigned gpio=0;gpio<soc->ngpios;gpio++){
		const struct msm_pingroup*g=&soc->groups[gpio];
		if(!g->funcs)continue;
		groups++;
		if(g->in_bit!=0||g->out_bit!=1||
			g->intr_enable_bit!=0||g->intr_status_bit!=0||
			g->intr_target_bit!=target_bit||g->intr_target_kpss_val!=3||
			g->intr_raw_status_bit!=4||g->intr_polarity_bit!=1||
			g->intr_detection_bit!=2||g->intr_detection_width!=2)return false;
	}
	return groups>0;
}

static const struct msm_gpio_wakeirq_map*wake_map(const struct msm_pinctrl_soc_data*soc,unsigned gpio){
	for(unsigned index=0;index<soc->nwakeirq_map;index++)
		if(soc->wakeirq_map[index].gpio==gpio)return &soc->wakeirq_map[index];
	return NULL;
}

static int qcom_pinctrl_selftest(void){
	const struct msm_pinctrl_soc_data*sm8650=&qcom_sm8650_pinctrl;
	const struct msm_pinctrl_soc_data*sm8750=&qcom_sm8750_pinctrl;
	const struct msm_pinctrl_soc_data*mainline=&qcom_kaanapali_pinctrl;
	const struct msm_pinctrl_soc_data*downstream=&qcom_canoe_pinctrl;
	const struct msm_pingroup*group;
	const struct msm_gpio_wakeirq_map*map;
	const struct pinfunction*derived;
	msm_pinctrl*pinctrl=zalloc(sizeof(*pinctrl));
	const driver*pmic;
	of_match*pmic_match=NULL;
	unsigned passed=0,failed=0,qup2_se7;
	bool membership_consistent=true;
	#define check(c,w) do{ \
		if(c){ \
			passed++; \
			log_debug("pass: %s",w); \
		}else{ \
			failed++; \
			log_error("FAIL: %s",w); \
		} \
	}while(0)
	check(gpio_layout_valid(&qcom_sm8550_pinctrl,5),"describe SM8550 GPIO output and IRQ fields");
	check(gpio_layout_valid(&qcom_sm8550_downstream_pinctrl,5),"describe downstream SM8550 GPIO output and IRQ fields");
	check(gpio_layout_valid(&qcom_sm8550_downstream_pinctrl_v2,5),"describe v2 downstream SM8550 GPIO output and IRQ fields");
	check(gpio_layout_valid(sm8650,8),"describe SM8650 GPIO output and IRQ fields");
	check(gpio_layout_valid(&qcom_sm8650_downstream_pinctrl,8),"describe downstream SM8650 GPIO output and IRQ fields");
	check(gpio_layout_valid(sm8750,8),"describe SM8750 GPIO output and IRQ fields");
	check(gpio_layout_valid(&qcom_sm8750_downstream_pinctrl,8),"describe downstream SM8750 GPIO output and IRQ fields");
	check(sm8650->npins==214&&sm8650->ngpios==211&&sm8650->ngroups==214,"describe SM8650 TLMM pins and groups");
	check(sm8650->egpio_func==10&&sm8650->pins[210].number==210,"describe SM8650 TLMM control layout");
	check(strcmp(sm8650->pins[210].name,"UFS_RESET")==0&&strcmp(sm8650->pins[213].name,"SDC2_DATA")==0,"name SM8650 special pins");
	qup2_se7=find_function(sm8650,"qup2_se7");
	check(qup2_se7!=UINT_MAX,"resolve SM8650 QUP2 SE7 function");
	check(strcmp(function_name(sm8650,sm8650->groups[30].funcs[1]),"qup2_se7")==0,"mux GPIO30 as QUP2 SE7");
	check(strcmp(function_name(sm8650,sm8650->groups[31].funcs[1]),"qup2_se7")==0,"mux GPIO31 as QUP2 SE7");
	check(strcmp(function_name(sm8650,sm8650->groups[0].funcs[10]),"egpio")==0,"select SM8650 EGPIO at mux 10");
	if(pinctrl)pinctrl->soc=sm8650;
	check(pinctrl&&msm_build_derived_functions(pinctrl)==0&&pinctrl->derived_functions,
		"derive SM8650 function membership from the mux tables");
	if(pinctrl&&pinctrl->derived_functions)for(unsigned function=0;function<sm8650->nfunctions;function++){
		unsigned pins=0;
		if(!(sm8650->functions[function].flags&PINFUNCTION_FLAG_DERIVED))continue;
		derived=&pinctrl->derived_functions[function];
		for(unsigned gpio=0;gpio<sm8650->ngroups;gpio++){
			const struct msm_pingroup*g=&sm8650->groups[gpio];
			bool muxed=false;
			for(unsigned position=0;position<g->nfuncs;position++)
				if(g->funcs[position]==function)muxed=true;
			if(muxed)pins++;
			if(muxed!=group_in_function(derived,g->grp.name))
				membership_consistent=false;
		}
		check(derived->ngroups==pins,"derive complete SM8650 function membership");
	}
	check(membership_consistent,"match derived SM8650 membership to every pin mux");
	if(qup2_se7!=UINT_MAX&&pinctrl&&pinctrl->derived_functions)
		check(!group_in_function(&pinctrl->derived_functions[qup2_se7],"gpio0")&&
			group_in_function(&pinctrl->derived_functions[qup2_se7],"gpio30")&&
			group_in_function(&pinctrl->derived_functions[qup2_se7],"gpio31"),
			"advertise only QUP2 SE7 capable SM8650 pins");
	if(pinctrl&&pinctrl->derived_functions){
		for(unsigned function=0;function<sm8650->nfunctions;function++)
			if(pinctrl->derived_functions[function].flags&PINFUNCTION_FLAG_DERIVED)
				free((void*)pinctrl->derived_functions[function].groups);
		free(pinctrl->derived_functions);
	}
	free(pinctrl);
	map=wake_map(sm8650,31);
	check(map&&map->wakeirq==113,"map SM8650 GPIO31 wake IRQ");
	map=wake_map(sm8650,205);
	check(map&&map->wakeirq==91,"map SM8650 GPIO205 wake IRQ");
	group=&sm8650->groups[210];
	check(strcmp(group->grp.name,"ufs_reset")==0&&group->grp.pins[0]==210&&group->ctl_reg==0xde004U&&group->io_reg==0xdf000U,"describe SM8650 UFS reset pin");
	check(strcmp(sm8650->groups[211].grp.name,"sdc2_clk")==0&&sm8650->groups[211].ctl_reg==0xd6000U&&sm8650->groups[211].pull_bit==14&&sm8650->groups[211].drv_bit==6,"describe SM8650 SDC2 clock pin");
	check(strcmp(sm8650->groups[212].grp.name,"sdc2_cmd")==0&&sm8650->groups[212].pull_bit==11&&sm8650->groups[212].drv_bit==3,"describe SM8650 SDC2 command pin");
	check(strcmp(sm8650->groups[213].grp.name,"sdc2_data")==0&&sm8650->groups[213].pull_bit==9&&sm8650->groups[213].drv_bit==0,"describe SM8650 SDC2 data pin");
	for(unsigned gpio=0;gpio<sm8650->ngpios;gpio++){
		const struct msm_pingroup*g=&sm8650->groups[gpio];
		unsigned function;
		if(!g->funcs)continue;
		check(strcmp(function_name(sm8650,g->funcs[0]),"gpio")==0,"default SM8650 GPIO mux");
		for(unsigned position=0;position<g->nfuncs;position++){
			function=g->funcs[position];
			check(function<=sm8650->nfunctions,"keep SM8650 pin mux in bounds");
			if(function<sm8650->nfunctions)
				check(function_name(sm8650,function)!=NULL,"name SM8650 pin mux");
		}
	}
	check(sm8750->npins==219&&sm8750->ngpios==216&&sm8750->egpio_func==11,"preserve SM8750 TLMM data");
	check(strcmp(function_name(sm8750,sm8750->groups[0].funcs[0]),"gpio")==0,"preserve SM8750 GPIO mux");
	pmic=driver_find_by_compatible("qcom,pm8010-gpio",sizeof("qcom,pm8010-gpio")-1,&pmic_match);
	check(pmic&&pmic_match&&(uintptr_t)pmic_match->data==2,"match the two-pin PM8010 GPIO controller");
	check(mainline->npins==221&&mainline->ngpios==218,"size Kaanapali TLMM pins");
	check(mainline->nfunctions==146&&mainline->ngroups==221,"size Kaanapali TLMM functions and groups");
	check(downstream->pins==mainline->pins&&downstream->groups==mainline->groups,"share Canoe TLMM pin data");
	check(downstream->reg_base==0x100000,"offset Canoe TLMM register window");
	check(strcmp(mainline->pins[217].name,"UFS_RESET")==0,"name Kaanapali UFS reset pin");
	check(strcmp(mainline->pins[218].name,"SDC2_CLK")==0,"name Kaanapali SDC2 clock pin");
	check(mainline->groups[217].grp.pins[0]==217,"map UFS reset group");
	check(mainline->groups[220].grp.pins[0]==220,"map SDC2 data group");
	log_info("=== Qualcomm pinctrl self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_pinctrl,"qcom-pinctrl","Qualcomm TLMM data self test",qcom_pinctrl_selftest,SELFTEST_DEFAULT);
