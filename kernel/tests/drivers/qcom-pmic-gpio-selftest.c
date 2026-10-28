// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/connections/pinctrl/qcom/qcom-spmi-gpio/qcom-spmi-gpio.h"
#undef TAG
#define TAG "qcom-pmic-gpio-test"
#include"qcom-pmic-fixture.h"
#include<kernel/tests/selftest.h>

#define GPIO_TEST_PINS 4U

static int gpio_test_page(qcom_pmic_fixture*fixture,uint16_t base,uint8_t subtype){
	uint8_t first[16]={0},second[16]={0};
	first[4]=PMIC_GPIO_TYPE;
	first[5]=subtype;
	second[0]=PMIC_GPIO_MODE_VALUE;
	second[2]=PMIC_GPIO_PULL_DISABLE;
	second[6]=PMIC_GPIO_MASTER_EN;
	if(qcom_pmic_fixture_fill(fixture,0,base,first,sizeof(first)))return EIO;
	return qcom_pmic_fixture_fill(fixture,0,(uint16_t)(base+0x40),second,sizeof(second));
}

static int gpio_test_populate(qcom_pmic_fixture*fixture,pmic_gpio_state*state,pmic_gpio_pad*pads){
	device consumer={.id="pmic-gpio-test"};
	of_node node={.fdt=&fixture->tree,.node=fixture->controller.node.node};
	memzero(state,sizeof(*state));
	state->npins=GPIO_TEST_PINS;
	state->pads=pads;
	spinlock_init(&state->lock);
	if(qcom_pmic_fixture_bind(fixture,&state->spmi,&consumer,node,0))return EINVAL;
	for(unsigned i=0;i<GPIO_TEST_PINS;i++){
		pads[i].base=(uint16_t)(0x100U+i*0x100U);
		if(gpio_test_page(fixture,pads[i].base,PMIC_GPIO_SUBTYPE_GPIO_4CH))return EIO;
		if(pmic_gpio_populate(state,&pads[i]))return EIO;
	}
	return 0;
}

static int gpio_layout_test(fdt tree,const driver*drv){
	fdt32_t ranges[]={cpu_to_fdt32(1),cpu_to_fdt32(2)};
	fdt32_t disallowed=cpu_to_fdt32(1),zero=cpu_to_fdt32(0);
	fdt32_t last_plus_one=cpu_to_fdt32(GPIO_TEST_PINS+1),overlap=cpu_to_fdt32(3);
	fdt32_t reg[2]={cpu_to_fdt32(0xc000),cpu_to_fdt32(0x400)};
	of_match*match=NULL;
	device dev={0};
	unsigned npins=0;
	uint64_t reserved=0;
	int node,r;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if((node=fdt_add_subnode(tree,0,"gpio@c000"))<0)return EINVAL;
	if(fdt_setprop_string(tree,node,"compatible","qcom,pmg1110-gpio")||
		fdt_setprop(tree,node,"reg",reg,sizeof(reg)))return EINVAL;
	check(driver_find_by_node(tree,node,&match)==drv&&match);
	dev.of=(of_node){.fdt=&tree,.node=node,.match=match};
	check(pmic_gpio_parse_layout(&dev,&npins,&reserved)==0&&npins==GPIO_TEST_PINS&&!reserved);
	check(fdt_setprop(tree,node,"gpio-reserved-ranges",ranges,sizeof(ranges))==0);
	check(pmic_gpio_parse_layout(&dev,&npins,&reserved)==0&&reserved==(BIT(1)|BIT(2)));
	check(fdt_delprop(tree,node,"gpio-reserved-ranges")==0);
	check(fdt_setprop(tree,node,"qcom,gpios-disallowed",&disallowed,sizeof(disallowed))==0);
	check(pmic_gpio_parse_layout(&dev,&npins,&reserved)==0&&reserved==BIT(0));
	check(fdt_setprop(tree,node,"qcom,gpios-disallowed",&zero,sizeof(zero))==0);
	check(pmic_gpio_parse_layout(&dev,&npins,&reserved)==ERANGE);
	check(fdt_setprop(tree,node,"qcom,gpios-disallowed",&last_plus_one,sizeof(last_plus_one))==0);
	check(pmic_gpio_parse_layout(&dev,&npins,&reserved)==ERANGE);
	check(fdt_setprop(tree,node,"gpio-reserved-ranges",ranges,sizeof(ranges))==0&&
		fdt_setprop(tree,node,"qcom,gpios-disallowed",&overlap,sizeof(overlap))==0);
	check(pmic_gpio_parse_layout(&dev,&npins,&reserved)==EINVAL);
	check(fdt_delprop(tree,node,"gpio-reserved-ranges")==0&&
		fdt_delprop(tree,node,"qcom,gpios-disallowed")==0);
	check(fdt_setprop_string(tree,node,"compatible","qcom,spmi-gpio")==0);
	check(driver_find_by_node(tree,node,&match)==drv&&match);
	dev.of=(of_node){.fdt=&tree,.node=node,.match=match};
	check(pmic_gpio_parse_layout(&dev,&npins,&reserved)==0&&npins==GPIO_TEST_PINS);
	reg[1]=cpu_to_fdt32(0x3f0);
	check(fdt_setprop(tree,node,"reg",reg,sizeof(reg))==0);
	check(pmic_gpio_parse_layout(&dev,&npins,&reserved)==EINVAL);
	r=failed?EIO:0;
	#undef check
	log_info("Qualcomm PMIC GPIO layout: %u passed, %u failed",passed,failed);
	return r;
}

static int gpio_xlate_test(pmic_gpio_state*state){
	uint32_t pin_one[]={1,GPIO_ACTIVE_HIGH},last[]={GPIO_TEST_PINS,GPIO_ACTIVE_LOW};
	uint32_t invalid[]={0,0},too_high[]={GPIO_TEST_PINS+1,0},reserved[]={3,0};
	unsigned offset=99,flags=0;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	state->npins=GPIO_TEST_PINS;
	state->reserved=BIT(2);
	state->gpio.driver_data=state;
	check(pmic_gpio_of_xlate(NULL,pin_one,2,&offset,&flags)==EINVAL);
	check(pmic_gpio_of_xlate(&state->gpio,pin_one,2,&offset,&flags)==0&&
		offset==0&&flags==GPIO_ACTIVE_HIGH);
	check(pmic_gpio_of_xlate(&state->gpio,last,2,&offset,&flags)==0&&
		offset==GPIO_TEST_PINS-1&&flags==GPIO_ACTIVE_LOW);
	check(pmic_gpio_of_xlate(&state->gpio,invalid,2,&offset,&flags)==EINVAL);
	check(pmic_gpio_of_xlate(&state->gpio,too_high,2,&offset,&flags)==EINVAL);
	check(pmic_gpio_of_xlate(&state->gpio,reserved,2,&offset,&flags)==EBUSY);
	check(pmic_gpio_of_xlate(&state->gpio,pin_one,1,&offset,&flags)==EINVAL);
	#undef check
	log_info("Qualcomm PMIC GPIO translation: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int gpio_direction_test(pmic_gpio_state*state){
	pmic_gpio_pad pad=state->pads[0];
	uint8_t mode=0;
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	check(pad.input_enabled&&pad.enabled&&pad.out_value&&pad.num_sources==4U&&pad.have_buffer);
	qcom_pmic_fixture_clear_events(state->spmi.controller->private);
	check(pmic_gpio_configure(state,0,PIN_CONFIG_INPUT_ENABLE,1)==0);
	check(state->pads[0].out_value);
	check(pmic_gpio_read(state,&state->pads[0],PMIC_GPIO_REG_MODE_CTL,&mode)==0);
	check(mode&PMIC_GPIO_MODE_VALUE);
	check(((mode>>PMIC_GPIO_MODE_DIR_SHIFT)&PMIC_GPIO_MODE_DIR_MASK)==PMIC_GPIO_MODE_DIGITAL_INPUT);
	check(pmic_gpio_set_direction(state,0,false,true)==0);
	check(state->pads[0].output_enabled&&!state->pads[0].input_enabled&&state->pads[0].out_value);
	state->pads[0].buffer_type=PMIC_GPIO_OUT_BUF_OPEN_DRAIN_NMOS;
	check(pmic_gpio_set_direction(state,0,false,false)==0);
	check(state->pads[0].output_enabled&&state->pads[0].input_enabled&&!state->pads[0].out_value);
	state->pads[0].out_value=true;
	check(pmic_gpio_set_direction(state,0,true,false)==0);
	check(state->pads[0].input_enabled&&!state->pads[0].output_enabled&&state->pads[0].out_value);
	#undef check
	log_info("Qualcomm PMIC GPIO direction: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int gpio_populate_error_test(pmic_gpio_state*state){
	pmic_gpio_pad pad=state->pads[1];
	uint8_t page[16]={0};
	unsigned passed=0,failed=0;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	page[4]=PMIC_GPIO_TYPE;
	page[5]=PMIC_GPIO_SUBTYPE_GPIO_4CH;
	check(!qcom_pmic_fixture_fill(state->spmi.controller->private,0,pad.base,page,sizeof(page)));
	page[4]=0x11;
	check(!qcom_pmic_fixture_fill(state->spmi.controller->private,0,pad.base,page,sizeof(page)));
	check(pmic_gpio_populate(state,&pad)==ENODEV);
	page[4]=PMIC_GPIO_TYPE;
	page[5]=0x7f;
	check(!qcom_pmic_fixture_fill(state->spmi.controller->private,0,pad.base,page,sizeof(page)));
	check(pmic_gpio_populate(state,&pad)==ENODEV);
	#undef check
	log_info("Qualcomm PMIC GPIO subtype errors: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int qcom_pmic_gpio_test(void){
	qcom_pmic_fixture*fixture=NULL;
	pmic_gpio_state state;
	pmic_gpio_pad*pads=NULL;
	const driver*drv;
	fdt tree=NULL;
	int controller,r=EIO;
	if(!(drv=driver_find_by_id("qcom-spmi-gpio"))||!(tree=zalloc(8192))||
		!(pads=calloc(GPIO_TEST_PINS,sizeof(*pads)))||
		!(fixture=zalloc(sizeof(*fixture))))goto out;
	if(fdt_create_empty_tree(tree,8192))goto out;
	if((controller=fdt_add_subnode(tree,0,"spmi@0"))<0)goto out;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"pmic-gpio-fixture")||
		qcom_pmic_fixture_register(fixture))goto out;
	if(gpio_test_populate(fixture,&state,pads))goto out;
	if((r=gpio_layout_test(tree,drv)))goto out;
	r=0;
	if((r=gpio_xlate_test(&state)))goto out;
	if((r=gpio_direction_test(&state)))goto out;
	r=gpio_populate_error_test(&state);
out:
	if(fixture&&fixture->registered)qcom_pmic_fixture_unregister(fixture);
	free(fixture);
	free(pads);
	free(tree);
	return r;
}

REGISTER_DRIVER_SELFTEST(
	qcom_pmic_gpio,"qcom-pmic-gpio",
	"Qualcomm PMIC GPIO layout, translation and direction",
	qcom_pmic_gpio_test,SELFTEST_DEFAULT
);
