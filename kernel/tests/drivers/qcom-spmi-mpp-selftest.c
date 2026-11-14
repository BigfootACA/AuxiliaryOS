// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/connections/pinctrl/qcom/qcom-spmi-mpp/qcom-spmi-mpp.h"
#include<kernel/core/of.h>
#undef TAG
#define TAG "qcom-spmi-mpp-test"
#include"qcom-pmic-fixture.h"
#include<kernel/tests/selftest.h>

#define MPP_TEST_PINS 4U
#define MPP_TEST_BASE 0xa000U

static int mpp_test_page(qcom_pmic_fixture*fixture,uint16_t base){
	uint8_t first[16]={0},second[16]={0};
	first[4]=PMIC_MPP_TYPE;
	first[5]=PMIC_MPP_SUBTYPE_4CH_FULL_FUNC;
	second[0]=PMIC_MPP_MODE_VALUE|(PMIC_MPP_SELECTOR_PAIRED<<PMIC_MPP_MODE_FUNCTION_SHIFT);
	second[1]=2,second[2]=1,second[6]=BIT(PMIC_MPP_MASTER_EN_SHIFT);
	second[8]=5,second[10]=3,second[12]=7;
	if(qcom_pmic_fixture_fill(fixture,0,base,first,sizeof(first)))return EIO;
	return qcom_pmic_fixture_fill(fixture,0,(uint16_t)(base+0x40),second,sizeof(second));
}

static int mpp_test_populate(qcom_pmic_fixture*fixture,pmic_mpp_state*state,pmic_mpp_pad*pads){
	device consumer={.id="pmic-mpp-test"};
	of_node node={.fdt=&fixture->tree,.node=fixture->controller.node.node};
	memzero(state,sizeof(*state));
	state->npins=MPP_TEST_PINS;
	state->pads=pads;
	spinlock_init(&state->lock);
	if(qcom_pmic_fixture_bind(fixture,&state->spmi,&consumer,node,0))return EINVAL;
	for(unsigned i=0;i<MPP_TEST_PINS;i++){
		pads[i].base=(uint16_t)(MPP_TEST_BASE+i*PMIC_MPP_ADDRESS_RANGE);
		if(mpp_test_page(fixture,pads[i].base))return EIO;
		if(pmic_mpp_populate(state,&pads[i]))return EIO;
	}
	return 0;
}

static int mpp_layout_test(fdt tree,const driver*drv){
	of_match*match=NULL;
	fdt32_t reg=cpu_to_fdt32(MPP_TEST_BASE);
	uint32_t parent=0;
	int node,r;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if((node=fdt_add_subnode(tree,0,"mpp@a000"))<0)return EINVAL;
	if(fdt_setprop_string(tree,node,"compatible","qcom,pm8916-mpp")||
		fdt_setprop(tree,node,"reg",&reg,sizeof(reg)))return EINVAL;
	check(driver_find_by_node(tree,node,&match)==drv&&match);
	check(match&&(uintptr_t)match->data==MPP_TEST_PINS);
	check(!strcmp(pmic_mpp_functions[PMIC_MPP_FUNC_DIGITAL],"digital"));
	check(!strcmp(pmic_mpp_functions[PMIC_MPP_FUNC_ANALOG],"analog"));
	check(!strcmp(pmic_mpp_functions[PMIC_MPP_FUNC_SINK],"sink"));
	check(pmic_mpp_get_functions_count(NULL)==3);
	check(!strcmp(pmic_mpp_get_function_name(NULL,PMIC_MPP_FUNC_DIGITAL),"digital"));
	check(!pmic_mpp_get_function_name(NULL,3));
	check(!strcmp(pmic_mpp_groups[0],"mpp1")&&!strcmp(pmic_mpp_groups[7],"mpp8"));
	check(pmic_mpp_parent_hwirq(0,&parent)==0&&parent==0xc0);
	check(pmic_mpp_parent_hwirq(3,&parent)==0&&parent==0xc3);
	check(pmic_mpp_parent_hwirq(8,&parent)==EINVAL);
	check(pmic_mpp_parent_hwirq(0,NULL)==EINVAL);
	r=failed?EIO:0;
	#undef check
	log_info("Qualcomm PMIC MPP layout: %u passed, %u failed",passed,failed);
	return r;
}

static int mpp_populate_test(pmic_mpp_state*state){
	pmic_mpp_pad*pad=&state->pads[0];
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	check(pad->num_sources==4U&&pad->has_pullup&&pad->enabled);
	check(pad->input_enabled&&!pad->output_enabled&&pad->out_value);
	check(pad->function==PMIC_MPP_FUNC_DIGITAL&&pad->paired);
	check(pad->power_source==2&&pad->pullup==1&&pad->drive_strength==7);
	check(pad->amux_input==3&&pad->aout_level==5&&!pad->dtest);
	check(state->pads[3].base==MPP_TEST_BASE+3*PMIC_MPP_ADDRESS_RANGE);
	#undef check
	log_info("Qualcomm PMIC MPP populate: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int mpp_mode_test(pmic_mpp_state*state){
	qcom_pmic_fixture*fixture=state->spmi.controller->private;
	pmic_mpp_pad*pad=&state->pads[0];
	uint8_t mode=0;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	qcom_pmic_fixture_clear_events(fixture);
	check(pmic_mpp_set_mux(state,0,PMIC_MPP_FUNC_ANALOG)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_MODE_CTL,&mode)==0);
	check(mode==((PMIC_MPP_MODE_ANALOG_INPUT<<PMIC_MPP_MODE_DIR_SHIFT)|
		(PMIC_MPP_SELECTOR_PAIRED<<PMIC_MPP_MODE_FUNCTION_SHIFT)|1));
	check(pmic_mpp_configure(state,0,PIN_CONFIG_INPUT_DISABLE,0)==0);
	check(pmic_mpp_configure(state,0,PIN_CONFIG_OUTPUT_ENABLE,1)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_MODE_CTL,&mode)==0);
	check(mode==((PMIC_MPP_MODE_ANALOG_OUTPUT<<PMIC_MPP_MODE_DIR_SHIFT)|
		(PMIC_MPP_SELECTOR_PAIRED<<PMIC_MPP_MODE_FUNCTION_SHIFT)|1));
	check(pmic_mpp_set_mux(state,0,PMIC_MPP_FUNC_DIGITAL)==0);
	check(pmic_mpp_set_direction(state,0,false,true)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_MODE_CTL,&mode)==0);
	check(mode==((PMIC_MPP_MODE_DIGITAL_OUTPUT<<PMIC_MPP_MODE_DIR_SHIFT)|
		(PMIC_MPP_SELECTOR_PAIRED<<PMIC_MPP_MODE_FUNCTION_SHIFT)|1));
	check(pmic_mpp_set_direction(state,0,true,false)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_MODE_CTL,&mode)==0);
	check(mode==((PMIC_MPP_MODE_DIGITAL_INPUT<<PMIC_MPP_MODE_DIR_SHIFT)|
		(PMIC_MPP_SELECTOR_PAIRED<<PMIC_MPP_MODE_FUNCTION_SHIFT)|1));
	check(pmic_mpp_set_mux(state,0,PMIC_MPP_FUNC_SINK)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_MODE_CTL,&mode)==0);
	check(mode==((PMIC_MPP_MODE_CURRENT_SINK<<PMIC_MPP_MODE_DIR_SHIFT)|
		(PMIC_MPP_SELECTOR_PAIRED<<PMIC_MPP_MODE_FUNCTION_SHIFT)|1));
	check(pmic_mpp_set_mux(state,0,3)==EINVAL);
	#undef check
	log_debug("Qualcomm PMIC MPP modes: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int mpp_config_test(pmic_mpp_state*state){
	qcom_pmic_fixture*fixture=state->spmi.controller->private;
	pmic_mpp_pad*pad=&state->pads[0],before;
	uint8_t value=0;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	check(pmic_mpp_configure(state,0,PIN_CONFIG_BIAS_PULL_UP,600)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_DIG_PULL_CTL,&value)==0&&
		value==PMIC_MPP_PULL_UP_0P6KOHM);
	check(pmic_mpp_configure(state,0,PIN_CONFIG_BIAS_PULL_UP,10000)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_DIG_PULL_CTL,&value)==0&&
		value==PMIC_MPP_PULL_UP_10KOHM);
	check(pmic_mpp_configure(state,0,PIN_CONFIG_BIAS_PULL_UP,30000)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_DIG_PULL_CTL,&value)==0&&
		value==PMIC_MPP_PULL_UP_30KOHM);
	check(pmic_mpp_configure(state,0,PIN_CONFIG_BIAS_PULL_UP,1)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_DIG_PULL_CTL,&value)==0&&
		value==PMIC_MPP_PULL_UP_30KOHM);
	qcom_pmic_fixture_clear_events(fixture);
	before=state->pads[0];
	check(pmic_mpp_configure(state,0,PIN_CONFIG_BIAS_PULL_UP,5000)==EINVAL);
	check(pmic_mpp_configure(state,0,PIN_CONFIG_POWER_SOURCE,4)==EINVAL);
	check(pmic_mpp_configure(state,0,PIN_CONFIG_DRIVE_STRENGTH,256)==EINVAL);
	check(pmic_mpp_configure(state,0,PIN_CONFIG_BIAS_PULL_DOWN,1)==ENOTSUP);
	check(!fixture->event_count&&!memcmp(&before,&state->pads[0],sizeof(before)));
	check(pmic_mpp_configure(state,0,PIN_CONFIG_POWER_SOURCE,3)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_DIG_VIN_CTL,&value)==0&&value==3);
	check(pmic_mpp_configure(state,0,PIN_CONFIG_DRIVE_STRENGTH,255)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_SINK_CTL,&value)==0&&value==255);
	check(pmic_mpp_configure(state,0,PIN_CONFIG_BIAS_HIGH_IMPEDANCE,1)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_EN_CTL,&value)==0&&value==0);
	check(pmic_mpp_configure(state,0,PIN_CONFIG_INPUT_ENABLE,1)==0);
	check(pmic_mpp_read(state,pad,PMIC_MPP_REG_EN_CTL,&value)==0&&
		value==BIT(PMIC_MPP_MASTER_EN_SHIFT));
	#undef check
	log_info("Qualcomm PMIC MPP configuration: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int mpp_apply_test(pmic_mpp_state*state){
	qcom_pmic_fixture*fixture=state->spmi.controller->private;
	of_node node;
	char pins[]="mpp2\0mpp4";
	fdt32_t power=cpu_to_fdt32(2),amux=cpu_to_fdt32(3);
	fdt32_t aout=cpu_to_fdt32(5),dtest=cpu_to_fdt32(2);
	uint8_t mode=0;
	int child,r;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	#define PROP(name,value,length) do{\
		if(fdt_setprop(fixture->tree,child,name,value,length))return EINVAL;\
	}while(0)
	child=fdt_add_subnode(fixture->tree,fixture->controller.node.node,"mpp-state");
	if(child<0)return EINVAL;
	PROP("pins",pins,sizeof(pins));
	if(fdt_setprop_string(fixture->tree,child,"function","analog"))return EINVAL;
	PROP("bias-pull-up",&power,0);
	PROP("input-enable",&power,0);
	PROP("output-low",&power,0);
	PROP("power-source",&power,sizeof(power));
	PROP("qcom,amux-route",&amux,sizeof(amux));
	PROP("qcom,analog-level",&aout,sizeof(aout));
	PROP("qcom,dtest",&dtest,sizeof(dtest));
	PROP("qcom,paired",&power,0);
	node=(of_node){.fdt=&fixture->tree,.node=child};
	check(pmic_mpp_apply_state(state,&node)==0);
	check(state->pads[1].function==PMIC_MPP_FUNC_ANALOG&&
		state->pads[3].function==PMIC_MPP_FUNC_ANALOG);
	check(state->pads[1].input_enabled&&state->pads[1].output_enabled&&!state->pads[1].out_value);
	check(state->pads[1].pullup==PMIC_MPP_PULL_UP_30KOHM&&state->pads[1].power_source==2);
	check(state->pads[1].amux_input==3&&state->pads[1].aout_level==5&&state->pads[1].dtest==2);
	check(state->pads[1].paired);
	check(pmic_mpp_read(state,&state->pads[1],PMIC_MPP_REG_MODE_CTL,&mode)==0);
	check(mode==((PMIC_MPP_MODE_ANALOG_BIDIR<<PMIC_MPP_MODE_DIR_SHIFT)|
		((PMIC_MPP_SELECTOR_DTEST_FIRST+1)<<PMIC_MPP_MODE_FUNCTION_SHIFT)));
	child=fdt_add_subnode(fixture->tree,fixture->controller.node.node,"mpp-bad-function");
	if(child<0||fdt_setprop(fixture->tree,child,"pins",pins,sizeof(pins))||
		fdt_setprop_string(fixture->tree,child,"function","pwm"))return EINVAL;
	node=(of_node){.fdt=&fixture->tree,.node=child};
	check(pmic_mpp_apply_state(state,&node)==EINVAL);
	child=fdt_add_subnode(fixture->tree,fixture->controller.node.node,"mpp-bad-pin");
	if(child<0||fdt_setprop(fixture->tree,child,"pins","mpp5",5)||
		fdt_setprop_string(fixture->tree,child,"function","digital"))return EINVAL;
	node=(of_node){.fdt=&fixture->tree,.node=child};
	check(pmic_mpp_apply_state(state,&node)==EINVAL);
	child=fdt_add_subnode(fixture->tree,fixture->controller.node.node,"mpp-bad-power");
	power=cpu_to_fdt32(4);
	if(child<0||fdt_setprop(fixture->tree,child,"pins",pins,sizeof(pins))||
		fdt_setprop_string(fixture->tree,child,"function","digital")||
		fdt_setprop(fixture->tree,child,"power-source",&power,sizeof(power)))return EINVAL;
	node=(of_node){.fdt=&fixture->tree,.node=child};
	check(pmic_mpp_apply_state(state,&node)==EINVAL);
	r=failed?EIO:0;
	#undef PROP
	#undef check
	log_info("Qualcomm PMIC MPP DT bindings: %u passed, %u failed",passed,failed);
	return r;
}

static int mpp_xlate_irq_test(pmic_mpp_state*state){
	uint32_t one[]={1,GPIO_ACTIVE_HIGH},four[]={4,GPIO_ACTIVE_LOW};
	uint32_t zero[]={0,0},five[]={5,0};
	irq_fwspec spec={0};
	irq_domain domain={.host_data=state};
	uint64_t hwirq=99;
	irq_type type=IRQ_TYPE_NONE;
	unsigned offset=99,flags=0;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	state->gpio.driver_data=state;
	check(pmic_mpp_of_xlate(NULL,one,2,&offset,&flags)==EINVAL);
	check(pmic_mpp_of_xlate(&state->gpio,one,2,&offset,&flags)==0&&offset==0&&flags==GPIO_ACTIVE_HIGH);
	check(pmic_mpp_of_xlate(&state->gpio,four,2,&offset,&flags)==0&&offset==3&&flags==GPIO_ACTIVE_LOW);
	check(pmic_mpp_of_xlate(&state->gpio,zero,2,&offset,&flags)==EINVAL);
	check(pmic_mpp_of_xlate(&state->gpio,five,2,&offset,&flags)==EINVAL);
	check(pmic_mpp_of_xlate(&state->gpio,one,1,&offset,&flags)==EINVAL);
	spec.param_count=2,spec.param[0]=1,spec.param[1]=IRQ_TYPE_EDGE_RISING;
	check(pmic_mpp_irq_translate(&domain,&spec,&hwirq,&type)==0&&hwirq==0&&type==IRQ_TYPE_EDGE_RISING);
	spec.param[0]=4,spec.param[1]=IRQ_TYPE_LEVEL_HIGH;
	check(pmic_mpp_irq_translate(&domain,&spec,&hwirq,&type)==0&&hwirq==3&&type==IRQ_TYPE_LEVEL_HIGH);
	spec.param[0]=0;
	check(pmic_mpp_irq_translate(&domain,&spec,&hwirq,&type)==EINVAL);
	spec.param[0]=5;
	check(pmic_mpp_irq_translate(&domain,&spec,&hwirq,&type)==EINVAL);
	spec.param[0]=1,spec.param_count=1;
	check(pmic_mpp_irq_translate(&domain,&spec,&hwirq,&type)==EINVAL);
	check(pmic_mpp_irq_translate(NULL,&spec,&hwirq,&type)==EINVAL);
	#undef check
	log_info("Qualcomm PMIC MPP translation and IRQ: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int mpp_error_test(pmic_mpp_state*state){
	qcom_pmic_fixture*fixture=state->spmi.controller->private;
	pmic_mpp_pad pad=state->pads[3],before=pad;
	uint8_t page[16]={0};
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	page[4]=0x10,page[5]=PMIC_MPP_SUBTYPE_4CH_FULL_FUNC;
	check(!qcom_pmic_fixture_fill(fixture,0,pad.base,page,sizeof(page)));
	check(pmic_mpp_populate(state,&pad)==ENODEV);
	page[4]=PMIC_MPP_TYPE,page[5]=0x7f;
	check(!qcom_pmic_fixture_fill(fixture,0,pad.base,page,sizeof(page)));
	check(pmic_mpp_populate(state,&pad)==ENODEV);
	page[4]=PMIC_MPP_TYPE,page[5]=PMIC_MPP_SUBTYPE_4CH_FULL_FUNC;
	check(!qcom_pmic_fixture_fill(fixture,0,pad.base,page,sizeof(page)));
	page[0]=0x70;
	check(!qcom_pmic_fixture_fill(fixture,0,(uint16_t)(pad.base+0x40),page,sizeof(page)));
	check(pmic_mpp_populate(state,&pad)==ENODEV);
	check(!qcom_pmic_fixture_set_fault(fixture,0,pad.base+PMIC_MPP_REG_AOUT_CTL,0,EIO,0));
	before=state->pads[3];
	check(pmic_mpp_configure(state,3,PIN_CONFIG_DRIVE_STRENGTH,9)==EIO);
	check(!memcmp(&before,&state->pads[3],sizeof(before)));
	#undef check
	log_info("Qualcomm PMIC MPP errors: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int mpp_probe_test(void){
	qcom_pmic_fixture*fixture=NULL;
	pmic_mpp_state*state=NULL;
	irq_chip parent_chip={.name="mpp-parent"};
	irq_domain*parent_domain=NULL;
	of_match*match=NULL;
	device dev={0};
	fdt tree=NULL;
	fdt32_t cells=cpu_to_fdt32(4);
	fdt32_t pmic_reg[2]={cpu_to_fdt32(0),cpu_to_fdt32(0)};
	fdt32_t mpp_reg=cpu_to_fdt32(MPP_TEST_BASE);
	int controller,pmic,mpp,r=EIO;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!(tree=zalloc(8192))||!(fixture=zalloc(sizeof(*fixture)))||
		!(state=zalloc(sizeof(*state))))goto out;
	if(fdt_create_empty_tree(tree,8192))goto out;
	if((controller=fdt_add_subnode(tree,0,"spmi@0"))<0||
		fdt_setprop(tree,controller,"#interrupt-cells",&cells,sizeof(cells)))goto out;
	if((pmic=fdt_add_subnode(tree,controller,"pmic@0"))<0||
		fdt_setprop_string(tree,pmic,"compatible","qcom,pm8916")||
		fdt_setprop(tree,pmic,"reg",pmic_reg,sizeof(pmic_reg)))goto out;
	if((mpp=fdt_add_subnode(tree,pmic,"mpps@a000"))<0||
		fdt_setprop_string(tree,mpp,"compatible","qcom,pm8916-mpp")||
		fdt_setprop(tree,mpp,"reg",&mpp_reg,sizeof(mpp_reg)))goto out;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"pmic-mpp-probe")||
		qcom_pmic_fixture_register(fixture))goto out;
	for(unsigned i=0;i<MPP_TEST_PINS;i++)
		if(mpp_test_page(fixture,MPP_TEST_BASE+i*PMIC_MPP_ADDRESS_RANGE))goto out;
	parent_domain=irq_domain_create(
		"mpp-parent",tree,controller,256,&parent_chip,NULL,NULL,NULL,0
	);
	check(parent_domain!=NULL);
	if(!parent_domain)goto out;
	check(driver_find_by_node(tree,mpp,&match)==driver_find_by_id("qcom-spmi-mpp")&&match);
	if(!match)goto out;
	dev=(device){
		.id="mpp-probe",
		.data=state,
		.of=(of_node){.fdt=&tree,.node=mpp,.match=match},
	};
	check(pmic_mpp_probe(&dev)==0);
	check(state->gpio.registered&&state->pctldev&&state->npins==MPP_TEST_PINS);
	pmic_mpp_cleanup(state);
	check(!state->gpio.registered&&!state->pctldev&&!state->domain);
	check(!state->pads&&!state->pins);
	r=failed?EIO:0;
out:
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	if(parent_domain)(void)irq_domain_remove(parent_domain);
	free(fixture);
	free(state);
	free(tree);
	#undef check
	log_info("Qualcomm PMIC MPP probe and cleanup: %u passed, %u failed",passed,failed);
	return r;
}

static int qcom_spmi_mpp_test(void){
	qcom_pmic_fixture*fixture=NULL;
	pmic_mpp_state state;
	pmic_mpp_pad*pads=NULL;
	const driver*drv;
	fdt tree=NULL;
	int controller,r=EIO;
	if(!(drv=driver_find_by_id("qcom-spmi-mpp"))||!(tree=zalloc(8192))||
		!(pads=calloc(MPP_TEST_PINS,sizeof(*pads)))||
		!(fixture=zalloc(sizeof(*fixture))))goto out;
	if(fdt_create_empty_tree(tree,8192))goto out;
	if((controller=fdt_add_subnode(tree,0,"spmi@0"))<0)goto out;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"pmic-mpp-fixture")||
		qcom_pmic_fixture_register(fixture))goto out;
	if(mpp_test_populate(fixture,&state,pads))goto out;
	if((r=mpp_layout_test(tree,drv)))goto out;
	controller=of_path_offset(tree,"/spmi@0");
	if(controller<0)goto out;
	fixture->controller.node.node=controller;
	fixture->dev.of.node=controller;
	if((r=mpp_populate_test(&state)))goto out;
	if((r=mpp_mode_test(&state)))goto out;
	if((r=mpp_config_test(&state)))goto out;
	if((r=mpp_apply_test(&state)))goto out;
	if((r=mpp_xlate_irq_test(&state)))goto out;
	if((r=mpp_error_test(&state)))goto out;
	r=mpp_probe_test();
out:
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	free(fixture);
	free(pads);
	free(tree);
	return r;
}

REGISTER_DRIVER_SELFTEST(
	qcom_spmi_mpp,"qcom-spmi-mpp",
	"Qualcomm SPMI PMIC MPP layout, modes, bindings and IRQ",
	qcom_spmi_mpp_test,SELFTEST_DEFAULT
);
