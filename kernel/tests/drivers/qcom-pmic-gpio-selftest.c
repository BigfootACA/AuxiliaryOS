// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/connections/pinctrl/qcom/qcom-spmi-gpio/qcom-spmi-gpio.h"
#include<kernel/core/of.h>
#undef TAG
#define TAG "qcom-pmic-gpio-test"
#include"qcom-pmic-fixture.h"
#include<kernel/tests/selftest.h>
#include<stdio.h>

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

typedef struct gpio_owned_fixture{
	qcom_pmic_fixture pmic;
	unsigned owned;
}gpio_owned_fixture;

static bool gpio_test_owned(spmi_controller*controller,uint8_t sid,uint16_t address){
	gpio_owned_fixture*f=controller->private;
	unsigned page=address/0x100U;
	return !sid&&page>=1&&page<=GPIO_TEST_PINS&&(f->owned&BIT(page-1));
}

static int gpio_test_irq_translate(
	irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
){
	(void)domain;
	if(!spec||!hwirq||!type||spec->param_count!=4)return EINVAL;
	*hwirq=spec->param[1]*8+spec->param[2];
	*type=(irq_type)spec->param[3];
	return *hwirq<2048?0:ERANGE;
}

static int gpio_test_dispose(pmic_gpio_state*state){
	int r;
	if(state->gpio.registered&&(r=gpiochip_remove(&state->gpio))!=0)return r;
	if(state->pctldev){
		if((r=pinctrl_unregister(state->pctldev))!=0)return r;
		state->pctldev=NULL;
	}
	if(state->domain){
		if((r=irq_domain_dispose_mappings(state->domain))!=0)return r;
		if((r=irq_domain_remove(state->domain))!=0)return r;
		state->domain=NULL;
	}
	free(state->pins),state->pins=NULL;
	free(state->pads),state->pads=NULL;
	return 0;
}

/* Pin states on the one owned pin: with a function, config only, a bad function. */
static int gpio_test_states(fdt tree,int gpio){
	static const char*const names[]={"func-state","config-state","bad-state"};
	char pin[8];
	int node;
	snprintf(pin,sizeof(pin),"gpio%u",GPIO_TEST_PINS);
	for(unsigned i=0;i<ARRAY_SIZE(names);i++){
		if((node=fdt_add_subnode(tree,gpio,names[i]))<0||fdt_setprop_string(tree,node,"pins",pin))return EINVAL;
		if(i==0&&(fdt_setprop_string(tree,node,"function","func1")||
			fdt_setprop(tree,node,"bias-pull-down",NULL,0)))return EINVAL;
		if(i==1&&fdt_setprop(tree,node,"bias-high-impedance",NULL,0))return EINVAL;
		if(i==2&&(fdt_setprop_string(tree,node,"function","nonsense")||
			fdt_setprop(tree,node,"bias-disable",NULL,0)))return EINVAL;
	}
	return 0;
}

static int gpio_state_test(pmic_gpio_state*state,fdt tree){
	const unsigned pin=GPIO_TEST_PINS-1;
	unsigned passed=0,failed=0;
	pmic_gpio_pad*pad=&state->pads[pin];
	uint8_t func1=0xff,function;
	of_node node={.fdt=&tree};
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	check(!pmic_gpio_function_encode(pad,PMIC_GPIO_FUNC_FUNC1,&func1));
	node.node=fdt_path_offset(tree,"/spmi/pmic/gpio/func-state");
	check(pinctrl_apply_node(state->pctldev,&node)==0);
	check(pad->function==func1&&pad->pull==PMIC_GPIO_PULL_DOWN&&pad->enabled);
	/* Linux's pinconf: a state without a function sets its config and keeps the mux */
	function=pad->function;
	node.node=fdt_path_offset(tree,"/spmi/pmic/gpio/config-state");
	check(pinctrl_apply_node(state->pctldev,&node)==0);
	check(pad->function==function&&!pad->enabled);
	node.node=fdt_path_offset(tree,"/spmi/pmic/gpio/bad-state");
	check(pinctrl_apply_node(state->pctldev,&node)==EINVAL);
	check(pad->function==function&&!pad->enabled&&pad->pull==PMIC_GPIO_PULL_DOWN);
	#undef check
	log_info("Qualcomm PMIC GPIO pin states: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int gpio_ownership_test(const driver*drv){
	static irq_chip chip={.name="pmic-gpio-test-intc"};
	static const irq_domain_ops domain_ops={.translate=gpio_test_irq_translate};
	gpio_owned_fixture*f=zalloc(sizeof(*f));
	fdt tree=zalloc(8192);
	device*dev=NULL;
	pmic_gpio_state*state=NULL;
	irq_domain*parent=NULL;
	spmi_controller_ops ops;
	spmi_device rejected;
	of_match*match=NULL;
	unsigned passed=0,failed=0,offset,flags;
	int bus,node,pmic,r=EIO;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!f||!tree||fdt_create_empty_tree(tree,8192))goto out;
	if((bus=fdt_add_subnode(tree,0,"spmi"))<0||
		fdt_setprop_u32(tree,bus,"phandle",1)||
		fdt_setprop_u32(tree,bus,"#interrupt-cells",4)||
		fdt_setprop(tree,bus,"interrupt-controller",NULL,0)||
		fdt_setprop_u32(tree,bus,"#address-cells",1)||
		fdt_setprop_u32(tree,bus,"#size-cells",0)||
		(pmic=fdt_add_subnode(tree,bus,"pmic"))<0||fdt_setprop_u32(tree,pmic,"reg",0)||
		fdt_setprop_u32(tree,pmic,"#address-cells",1)||
		fdt_setprop_u32(tree,pmic,"#size-cells",0)||
		(node=fdt_add_subnode(tree,pmic,"gpio"))<0||
		fdt_setprop_string(tree,node,"compatible","qcom,pmg1110-gpio")||
		fdt_setprop_u32(tree,node,"reg",0x100)||
		fdt_setprop_u32(tree,node,"interrupt-parent",1)||
		gpio_test_states(tree,node))goto out;
	bus=of_path_offset(tree,"/spmi");
	if(qcom_pmic_fixture_init(&f->pmic,tree,bus,"pmic-gpio-owned"))goto out;
	ops=*f->pmic.controller.ops;
	ops.address_owned=gpio_test_owned;
	f->pmic.controller.ops=&ops;
	f->owned=BIT(GPIO_TEST_PINS-1);
	if(qcom_pmic_fixture_register(&f->pmic)||
		gpio_test_page(&f->pmic,0x400,PMIC_GPIO_SUBTYPE_GPIO_4CH))goto out;
	parent=irq_domain_create("pmic-gpio-test-intc",tree,bus,2048,&chip,&domain_ops,NULL,NULL,0);
	if(!parent)goto out;
	node=of_path_offset(tree,"/spmi/pmic/gpio");
	if(driver_find_by_node(tree,node,&match)!=drv||!match)goto out;
	if(!(dev=device_create_by_driver(drv)))goto out;
	of_node of={.fdt=&tree,.node=node,.match=match};
	if(device_fill_of_node(dev,&of))goto out;
	strcpy(dev->id,"pmic-gpio-owned");
	if(device_register(drv_system,dev))goto out;
	state=dev->data;
	qcom_pmic_fixture_clear_events(&f->pmic);
	check(spmi_device_init(dev,&rejected)==ENODEV);
	check(!f->pmic.event_count);
	r=drv->probe(dev);
	check(!r);
	if(r)goto out;
	check(state->reserved==BIT(GPIO_TEST_PINS-1)-1);
	check(state->gpio.registered&&state->pads[GPIO_TEST_PINS-1].enabled);
	size_t before=f->pmic.event_count;
	const uint32_t first[]={1,0},last[]={GPIO_TEST_PINS,0};
	check(pmic_gpio_of_xlate(&state->gpio,first,2,&offset,&flags)==EBUSY);
	check(pmic_gpio_of_xlate(&state->gpio,last,2,&offset,&flags)==0&&offset==GPIO_TEST_PINS-1);
	check(state->gpio.ops->request(&state->gpio,0)==EBUSY);
	check(state->gpio.ops->direction_output(&state->gpio,0,true)==EBUSY);
	check(state->gpio.ops->get(&state->gpio,0)==EBUSY);
	check(state->gpio.ops->set(&state->gpio,0,true)==EBUSY);
	check(f->pmic.event_count==before);
	check(state->gpio.ops->request(&state->gpio,GPIO_TEST_PINS-1)==0);
	check(state->gpio.ops->direction_output(&state->gpio,GPIO_TEST_PINS-1,true)==0);
	for(size_t i=0;i<f->pmic.event_count;i++)
		check((f->pmic.events[i].address&0xff00)==0x400);
	check(!gpio_state_test(state,tree));
	r=gpio_test_dispose(state);
	check(!r);
	if(r)goto out;
	f->owned=0;
	qcom_pmic_fixture_clear_events(&f->pmic);
	check(drv->probe(dev)==ENODEV&&!f->pmic.event_count&&!state->gpio.registered);
	r=failed?EIO:0;
out:
	if(state){
		int cleanup=gpio_test_dispose(state);
		if(cleanup)return cleanup;
	}
	if(dev){
		if(dev->parent){
			int cleanup=device_unregister(dev);
			if(cleanup)return cleanup;
		}
		device_mem_free_all(dev);
		free(dev->data);
		free(dev);
	}
	if(parent&&irq_domain_remove(parent))r=EIO;
	if(f&&f->pmic.registered)qcom_pmic_fixture_unregister(&f->pmic);
	free(f);
	free(tree);
	#undef check
	log_info("Qualcomm PMIC GPIO ownership: %u passed, %u failed",passed,failed);
	return r;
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
	if((r=gpio_populate_error_test(&state)))goto out;
	r=gpio_ownership_test(drv);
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
