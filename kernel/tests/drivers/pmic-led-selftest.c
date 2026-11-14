/* SPDX-License-Identifier: GPL-2.0-only */
#include"../../drivers/connections/pwm/qcom-lpg/qcom-lpg.h"
#include<kernel/core/of.h>
#include"../../drivers/interaction/leds/lm3644.h"
#include"../../drivers/interaction/leds/qcom-spmi-flash/qcom-flash.h"
#include<kernel/tests/selftest.h>
#include<stdlib.h>

typedef struct led_fixture{
	fdt tree;
	uint64_t dt[1024];
	device bus,pwmdev,ledctldev,rgbdev,flashdev,spmiflashdev;
	spmi_controller spmi;
	qcom_lpg lpg,ledctl;
	uint8_t regs[0xf000],flash_regs[16];
	i2c_adapter adapter;
	i2c_client client;
	lm3644 flash;
	unsigned fault,unowned,reads,writes;
}led_fixture;

static bool led_spmi_owned(spmi_controller*c,uint8_t sid,uint16_t addr){
	led_fixture*f=c->private;
	(void)sid;
	return (addr&0xff00)!=f->unowned;
}

static int led_spmi_read(spmi_controller*c,uint8_t op,uint8_t sid,uint16_t addr,uint8_t*buf,size_t len){
	led_fixture*f=c->private;
	(void)op;(void)sid;
	f->reads++;
	if(addr+len>sizeof(f->regs))return ERANGE;
	memcpy(buf,f->regs+addr,len);
	return 0;
}

static int led_spmi_write(spmi_controller*c,uint8_t op,uint8_t sid,uint16_t addr,const uint8_t*buf,size_t len){
	led_fixture*f=c->private;
	(void)op;(void)sid;
	f->writes++;
	if(addr==f->fault)return EIO;
	if(addr+len>sizeof(f->regs))return ERANGE;
	memcpy(f->regs+addr,buf,len);
	return 0;
}

static int led_i2c_xfer(i2c_adapter*adapter,i2c_msg*msgs,int count,int*done){
	led_fixture*f=adapter->algo_data;
	*done=0;
	if(!msgs[0].len||msgs[0].buf[0]>=sizeof(f->flash_regs))return EINVAL;
	unsigned reg=msgs[0].buf[0];
	if(reg==f->fault)return EIO;
	if(count==1&&msgs[0].len==2)f->flash_regs[reg]=msgs[0].buf[1];
	else if(count==2&&msgs[1].len==1)msgs[1].buf[0]=f->flash_regs[reg];
	else return EINVAL;
	*done=count;
	return 0;
}

static uint32_t led_i2c_functions(i2c_adapter*adapter){
	(void)adapter;
	return I2C_FUNC_I2C|I2C_FUNC_SMBUS_BYTE_DATA;
}

static int led_fixture_dt(led_fixture*f){
	int node,child;
	f->tree=f->dt;
	if(fdt_create_empty_tree(f->tree,sizeof(f->dt))||fdt_add_subnode(f->tree,0,"pmic")<0)return EINVAL;
	node=of_path_offset(f->tree,"/pmic");
	if(fdt_setprop_u32(f->tree,node,"reg",2)||fdt_add_subnode(f->tree,node,"pwm")<0||
		fdt_add_subnode(f->tree,node,"rgb")<0)return EINVAL;
	node=of_path_offset(f->tree,"/pmic/pwm");
	if(fdt_setprop_u32(f->tree,node,"phandle",1)||fdt_setprop_u32(f->tree,node,"#pwm-cells",2))return EINVAL;
	node=of_path_offset(f->tree,"/pmic/rgb");
	if(fdt_setprop_u32(f->tree,node,"reg",0xd000)||fdt_setprop_string(f->tree,node,"label","rgb"))return EINVAL;
	for(unsigned i=0;i<3;i++){
		node=of_path_offset(f->tree,"/pmic/rgb");
		node=fdt_add_subnode(f->tree,node,i==2?"led2":i?"led1":"led0");
		if(node<0)return EINVAL;
		fdt32_t pwm[]={cpu_to_fdt32(1),cpu_to_fdt32(i),cpu_to_fdt32(1000000)};
		const uint8_t plain[]={0,100,0},raw[]={0,128,255};
		if(fdt_setprop(f->tree,node,"pwms",pwm,sizeof(pwm))||
			fdt_setprop_u32(f->tree,node,"qcom,id",3+i)||
			fdt_setprop_u32(f->tree,node,"qcom,pwm-us",1000)||
			fdt_setprop_u32(f->tree,node,"qcom,ramp-step-ms",10)||
			fdt_setprop(f->tree,node,"qcom,duty-pcts",i==2?raw:plain,i==2?sizeof(raw):sizeof(plain))||
			fdt_setprop_string(f->tree,node,"linux,name",i==2?"pattern-test2":i?"pattern-test1":"pattern-test0"))return EINVAL;
		if(i==0&&(fdt_setprop_u32(f->tree,node,"qcom,lut-flags",0x1f)||
			fdt_setprop_u32(f->tree,node,"qcom,pause-lo",2000)||
			fdt_setprop_u32(f->tree,node,"qcom,pause-hi",1000)))return EINVAL;
		if(i==1&&fdt_setprop_u32(f->tree,node,"qcom,lut-flags",0x03))return EINVAL;
		if(i==2&&fdt_setprop_u32(f->tree,node,"qcom,lut-flags",0x43))return EINVAL;
	}
	node=fdt_add_subnode(f->tree,0,"lpg-children");
	if(node<0)return EINVAL;
	if(fdt_add_subnode(f->tree,node,"qcom,pwm")<0)return EINVAL;
	child=of_path_offset(f->tree,"/lpg-children/qcom,pwm");
	if(child<0||fdt_setprop_u32(f->tree,child,"qcom,duty",2500))return EINVAL;
	if(fdt_add_subnode(f->tree,node,"led@1")<0)return EINVAL;
	child=of_path_offset(f->tree,"/lpg-children/led@1");
	if(child<0||fdt_setprop_u32(f->tree,child,"reg",1))return EINVAL;
	if(fdt_add_subnode(f->tree,node,"qcom,pwm-bad")<0)return EINVAL;
	child=of_path_offset(f->tree,"/lpg-children/qcom,pwm-bad");
	if(child<0||fdt_setprop_u32(f->tree,child,"qcom,duty",2500))return EINVAL;
	if(fdt_add_subnode(f->tree,node,"qcom,pwm-no-duty")<0)return EINVAL;
	node=fdt_add_subnode(f->tree,of_path_offset(f->tree,"/pmic"),"flash");
	if(node<0||fdt_setprop_string(f->tree,node,"compatible","qcom,pm8350c-flash-led")||
	   fdt_setprop_u32(f->tree,node,"reg",0xee00))return EINVAL;
	for(unsigned i=0;i<8;i++){
		char name[32];
		snprintf(name,sizeof(name),"qcom,%s_%u",i<4?"flash":"torch",i%4);
		node=of_path_offset(f->tree,"/pmic/flash");
		child=fdt_add_subnode(f->tree,node,name);
		if(child<0||fdt_setprop_u32(f->tree,child,"qcom,id",i%4)||
		   fdt_setprop_u32(f->tree,child,"qcom,max-current-ma",i<4?1000:500))return EINVAL;
		if(i<4){
			snprintf(name,sizeof(name),"spmi-flash-test%u",i);
			if(fdt_setprop_string(f->tree,child,"qcom,led-name",name)||
			   fdt_setprop_u32(f->tree,child,"qcom,duration-ms",500))return EINVAL;
		}
	}
	/* A second LPG node on the same PMIC that only describes LEDs. */
	node=fdt_add_subnode(f->tree,of_path_offset(f->tree,"/pmic"),"led-controller");
	if(node<0||(child=fdt_add_subnode(f->tree,node,"led@1"))<0||
	   fdt_setprop_u32(f->tree,child,"reg",1)||
	   fdt_setprop_string(f->tree,child,"label","sibling-red"))return EINVAL;
	f->pwmdev.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/pmic/pwm")};
	f->ledctldev.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/pmic/led-controller")};
	f->rgbdev.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/pmic/rgb")};
	f->spmiflashdev.of=(of_node){.fdt=&f->tree,.node=of_path_offset(f->tree,"/pmic/flash")};
	return 0;
}

static bool led_test_shared_sources(led_fixture*f,const driver*drv){
	const fdt32_t sources[]={cpu_to_fdt32(1),cpu_to_fdt32(2),cpu_to_fdt32(3),cpu_to_fdt32(4)};
	const fdt32_t duplicate[]={cpu_to_fdt32(1),cpu_to_fdt32(1)};
	qcom_flash_controller*flash=f->spmiflashdev.data;
	qcom_flash_led*single=NULL,*group=NULL;
	bool probed=false,valid=false;
	int node,child,result;
	if(fdt_create_empty_tree(f->tree,sizeof(f->dt)))return false;
	node=fdt_add_subnode(f->tree,0,"pmic");
	if(node<0||fdt_setprop_u32(f->tree,node,"reg",2))return false;
	node=fdt_add_subnode(f->tree,node,"flash");
	if(node<0||fdt_setprop_u32(f->tree,node,"reg",0xee00))return false;
	for(unsigned index=0;index<2;index++){
		node=fdt_path_offset(f->tree,"/pmic/flash");
		child=fdt_add_subnode(f->tree,node,index?"led-group":"led-single");
		if(child<0||fdt_setprop(f->tree,child,"led-sources",sources,index?sizeof(sources):sizeof(sources[0]))||
			fdt_setprop_string(f->tree,child,"label",index?"shared-flash-group":"shared-flash-single")||
			fdt_setprop_u32(f->tree,child,"led-max-microamp",500000)||
			fdt_setprop_u32(f->tree,child,"flash-max-microamp",2000000)||
			fdt_setprop_u32(f->tree,child,"flash-max-timeout-us",1280000))return false;
	}
	f->spmiflashdev.of.node=fdt_path_offset(f->tree,"/pmic/flash");
	if(drv->probe(&f->spmiflashdev))return false;
	probed=true;
	for(unsigned index=0;index<flash->count;index++){
		if(flash->leds[index].source_count==1)single=&flash->leds[index];
		if(flash->leds[index].source_count==4)group=&flash->leds[index];
	}
	if(!single||!group)goto out;
	valid=!led_set_brightness(&single->led,255);
	valid&=led_set_brightness(&group->led,255)==EBUSY;
	valid&=flash->enabled_channels==1&&flash->total_current_ua==500000;
	valid&=!led_set_brightness(&group->led,0)&&flash->enabled_channels==1;
	valid&=!led_set_brightness(&single->led,0);
	valid&=!led_set_brightness(&group->led,255)&&flash->enabled_channels==15;
	valid&=led_set_brightness(&single->led,255)==EBUSY;
	valid&=!led_set_brightness(&group->led,0)&&!flash->enabled_channels&&!flash->total_current_ua;
	result=drv->remove(&f->spmiflashdev);
	if(result)return false;
	probed=false;
	child=fdt_path_offset(f->tree,"/pmic/flash/led-group");
	if(child<0||fdt_setprop(f->tree,child,"led-sources",duplicate,sizeof(duplicate)))return false;
	result=drv->probe(&f->spmiflashdev);
	probed=!result;
	valid&=result==EEXIST;
out:
	if(probed&&drv->remove(&f->spmiflashdev))valid=false;
	return valid;
}

static int pmic_led_test(void){
	static const spmi_controller_ops spmi_ops={
		.read=led_spmi_read,.write=led_spmi_write,.address_owned=led_spmi_owned,
	};
	static const i2c_algorithm i2c_ops={.master_xfer=led_i2c_xfer,.functionality=led_i2c_functions};
	static const lpg_channel_data channels[]={{.base=0xb300},{.base=0xb400},{.base=0xb500}};
	static const lpg_desc desc={
		.lut_base=0xb000,.lut_size=9,.triled_base=0xd000,.num_channels=3,.channels=channels,
	};
	static const of_match pwm_match={.compatible="qcom,pmi8998-lpg",.data=&desc};
	const driver*drv=driver_find_by_id("qcom-qpnp-rgb");
	const driver*pwm_driver=driver_find_by_id("qcom-lpg");
	led_fixture*f=zalloc(sizeof(*f));
	unsigned passed=0,failed=0,fault;
	int r=ENOMEM;
	bool probed=false,provider=false,pwm_probed=false,active;
	bool ledctl_provider=false,ledctl_probed=false;
	if(!f)return r;
	#define check(c) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!drv||!pwm_driver||(r=led_fixture_dt(f))!=0)goto out;
	check(lpg_is_pwm_child(f->tree,of_path_offset(f->tree,"/lpg-children/qcom,pwm")));
	check(!lpg_is_pwm_child(f->tree,of_path_offset(f->tree,"/lpg-children/led@1")));
	check(!lpg_is_pwm_child(f->tree,of_path_offset(f->tree,"/lpg-children/qcom,pwm-bad")));
	check(!lpg_is_pwm_child(f->tree,of_path_offset(f->tree,"/lpg-children/qcom,pwm-no-duty")));
	f->spmi=(spmi_controller){.dev=&f->bus,.node={.fdt=&f->tree,.node=0},.ops=&spmi_ops,.private=f};
	strcpy(f->spmi.name,"led-pattern-test");
	if((r=spmi_controller_register(&f->spmi))!=0)goto out;
	const driver*flash_driver=driver_find_by_id("qcom-spmi-flash-led");
	if(!flash_driver){r=ENODEV;goto out;}
	f->spmiflashdev.data=zalloc(flash_driver->data_size);
	if(!f->spmiflashdev.data){r=ENOMEM;goto out;}
	f->regs[0xee04]=QCOM_FLASH_TYPE_VALUE;
	f->regs[0xee05]=QCOM_FLASH_SUBTYPE_4CH;
	r=flash_driver->probe(&f->spmiflashdev);
	check(!r);
	if(r)goto out;
	qcom_flash_controller*spmi_flash=f->spmiflashdev.data;
	check(spmi_flash->count==4&&spmi_flash->used_channels==15);
	check(spmi_flash->leds[0].torch_max_ua==500000&&spmi_flash->leds[0].flash_max_ua==1000000);
	check(!flash_driver->remove(&f->spmiflashdev));
	check(led_test_shared_sources(f,flash_driver));
	if((r=led_fixture_dt(f))!=0)goto out;
	free(f->spmiflashdev.data);f->spmiflashdev.data=NULL;
	f->pwmdev.data=&f->lpg;
	f->pwmdev.driver=pwm_driver;
	f->pwmdev.of.match=(of_match*)&pwm_match;
	f->pwmdev.status=DEVICE_STARTED;
	strcpy(f->pwmdev.id,"led-test-pwm");
	if((r=device_register(drv_system,&f->pwmdev))!=0)goto out;
	provider=true;
	for(unsigned i=0;i<5;i++){
		f->unowned=i<3?channels[i].base:i==3?desc.lut_base:desc.triled_base;
		f->reads=f->writes=0;
		check(pwm_driver->probe(&f->pwmdev)==ENODEV&&!f->reads&&!f->writes);
	}
	f->unowned=0;
	for(unsigned i=0;i<3;i++)f->regs[channels[i].base+LPG_SUBTYPE_REG]=LPG_SUBTYPE_LPG_LITE;
	r=pwm_driver->probe(&f->pwmdev);
	check(!r);
	if(r)goto out;
	pwm_probed=true;
	f->rgbdev.data=zalloc(drv->data_size);
	if(!f->rgbdev.data){r=ENOMEM;goto out;}
	r=drv->probe(&f->rgbdev);
	check(!r);
	if(r)goto out;
	probed=true;
	led_device*led=led_find_device("pattern-test0"),*other=led_find_device("pattern-test1"),*raw_led=led_find_device("pattern-test2");
	check(led&&other&&raw_led);
	if(!led||!other||!raw_led)goto out;
	{
		/* Each LED carries its own child node, and the RGB block's limits. */
		led_pattern_limits limits={0};
		check(led->node.fdt==&f->tree&&led->node.node==fdt_path_offset(f->tree,"/pmic/rgb/led0"));
		check(raw_led->node.fdt==&f->tree&&raw_led->node.node==fdt_path_offset(f->tree,"/pmic/rgb/led2"));
		check(led->ops->pattern_limits&&!led->ops->pattern_limits(led,&limits)&&
			limits.max_steps==64&&limits.min_interval_ms==1&&limits.max_interval_ms==511&&
			limits.uniform_intervals&&limits.max_pause_intervals==255);
	}
	check(!led_set_trigger(led,LED_TRIGGER_PATTERN)&&led_get_trigger(led)==LED_TRIGGER_PATTERN);
	check(f->regs[0xb340]==0x1f&&f->regs[0xb350]==10&&f->regs[0xb352]==101&&f->regs[0xb354]==201);
	check(f->regs[0xb346]==0xa2);
	check(f->regs[0xb042]==255&&f->regs[0xb043]==1&&(f->regs[0xd046]&128));
	check(!led_set_trigger(other,LED_TRIGGER_PATTERN)&&f->lpg.channels[0].lut_lo!=f->lpg.channels[1].lut_lo);
	const led_pattern large[]={{0,10},{0,0},{64,10},{64,0},{128,10},{128,0},{255,10},{255,0}};
	check(led_set_pattern(led,large,ARRAY_SIZE(large),-1)==ENOSPC);
	check(f->lpg.channels[1].lut_count==3&&f->regs[0xb446]==0xa2);
	check(!led_set_trigger(other,LED_TRIGGER_NONE)&&!f->lpg.channels[1].lut_count);
	check(!led_set_pattern(led,large,ARRAY_SIZE(large),1)&&!(f->regs[0xb340]&8));
	check(!led_set_brightness(led,128)&&!f->lpg.channels[0].lut_count&&led_get_trigger(led)==LED_TRIGGER_NONE);
	f->fault=0xb040;
	/* A failed pattern from none clears and reapplies the set brightness. */
	check(led_set_pattern(led,large,ARRAY_SIZE(large),1)==EIO&&(f->regs[0xb346]&128)&&
		led_get_trigger(led)==LED_TRIGGER_NONE&&!f->lpg.channels[0].lut_count);
	f->fault=0;
	check(!led_set_trigger(raw_led,LED_TRIGGER_PATTERN)&&f->regs[0xb540]==0x18);
	check(f->regs[0xb040]==0&&f->regs[0xb041]==0);
	check(f->regs[0xb042]==0x80&&f->regs[0xb043]==0);
	check(f->regs[0xb044]==0xff&&f->regs[0xb045]==0);
	unsigned raw_start=f->lpg.channels[2].lut_lo;
	check(!lpg_pattern_clear(&f->lpg.channels[2]));
	memset(f->regs+0xb040+2*raw_start,0xaa,6);
	const pwm_pattern_entry no_table[]={{0,0,10},{1000000,0,10},{0,0,10}};
	pwm_state state={.period_ns=1000000,.enabled=true};
	check(!lpg_pwm_pattern(&f->lpg.chip,&f->lpg.pwms[2],&state,no_table,3,
		PWM_PATTERN_RAMP_UP|PWM_PATTERN_LOOP|PWM_PATTERN_NO_TABLE));
	check(f->regs[0xb040+2*raw_start]==0xaa&&f->regs[0xb041+2*raw_start]==0xaa);
	f->ledctldev.data=&f->ledctl;
	f->ledctldev.driver=pwm_driver;
	f->ledctldev.of.match=(of_match*)&pwm_match;
	f->ledctldev.status=DEVICE_STARTED;
	strcpy(f->ledctldev.id,"led-test-ledctl");
	if((r=device_register(drv_system,&f->ledctldev))!=0)goto out;
	ledctl_provider=true;
	r=pwm_driver->probe(&f->ledctldev);
	check(!r);
	if(!r)ledctl_probed=true;
	check(f->lpg.chip.registered&&f->ledctl.chip.registered&&
		strcmp(f->lpg.chip.name,f->ledctl.chip.name)!=0);
	check(led_find_device("sibling-red")!=NULL);
	led_device*sibling=led_find_device("sibling-red");
	if(sibling){
		/* The LPG's limits come from the LUT it found and the channel subtype. */
		led_pattern_limits limits={0};
		lpg_channel*channel=((lpg_led*)sibling->private)->channel;
		const lpg_desc*saved=f->ledctl.desc;
		lpg_desc no_lut=*saved;
		uint8_t subtype=channel->subtype;
		check(sibling->node.fdt==&f->tree&&
			sibling->node.node==fdt_path_offset(f->tree,"/pmic/led-controller/led@1"));
		check(sibling->ops->pattern_limits&&!sibling->ops->pattern_limits(sibling,&limits)&&
			limits.max_steps==desc.lut_size&&limits.min_interval_ms==1&&limits.max_interval_ms==511&&
			limits.uniform_intervals&&limits.max_pause_intervals==255);
		channel->subtype=LPG_SUBTYPE_PWM;
		limits.max_steps=1;
		check(sibling->ops->pattern_limits&&!sibling->ops->pattern_limits(sibling,&limits)&&!limits.max_steps);
		channel->subtype=subtype;
		no_lut.lut_base=0;
		f->ledctl.desc=&no_lut;
		limits.max_steps=1;
		check(sibling->ops->pattern_limits&&!sibling->ops->pattern_limits(sibling,&limits)&&!limits.max_steps);
		f->ledctl.desc=saved;
	}
	f->adapter=(i2c_adapter){.nr=-1,.algo=&i2c_ops,.algo_data=f};
	strcpy(f->adapter.name,"flash-test");
	if((r=i2c_add_adapter(&f->adapter))!=0)goto out;
	f->client=(i2c_client){.adapter=&f->adapter,.addr=0x63};
	strcpy(f->client.name,"flash-test");
	if((r=i2c_register_client(&f->client))!=0)goto out;
	f->flash.bus.client=&f->client;
	f->flash.led=(led_device){.name="flash-test",.dev=&f->flashdev,.private=&f->flash,.ops=&lm3644_ops,
		.flash_ops=&lm3644_flash_ops,.max_brightness=128,.flash_brightness_ua=100000,
		.flash_brightness_max_ua=1000000,.flash_timeout_us=10000,.flash_timeout_max_us=1600000};
	INIT_DELAYED_WORK(&f->flash.timeout,lm3644_timeout);
	if((r=led_device_register(&f->flash.led))!=0)goto out;
	led=&f->flash.led;
	check(!led_flash_set_brightness(led,1000000)&&f->flash_regs[3]==(0x80|41));
	check(led_flash_set_brightness(led,1000001)==EINVAL);
	check(!led_flash_set_timeout(led,199999)&&(f->flash_regs[8]&15)==10&&f->flash.timeout_us==150000);
	check(led_flash_set_timeout(led,9999)==ERANGE);
	check(!led_flash_strobe_set(led,true)&&f->flash_regs[1]==15&&delayed_work_pending(&f->flash.timeout));
	check(led_set_brightness(led,1)==EBUSY);
	flush_delayed_work(&f->flash.timeout);
	check(!led_flash_strobe_get(led,&active)&&!active&&f->flash_regs[1]==0&&!led->flash_strobing);
	f->flash.tt=true;
	check(!led_flash_set_timeout(led,1600000)&&(f->flash_regs[8]&15)==15);
	f->fault=8;
	check(led_flash_strobe_set(led,true)==EIO&&f->flash_regs[1]==0);
	f->fault=0;f->flash_regs[10]=0x15;
	check(!led_flash_fault_get(led,&fault)&&fault==(LED_FLASH_FAULT_TIMEOUT|LED_FLASH_FAULT_OVER_TEMPERATURE|LED_FLASH_FAULT_SHORT_CIRCUIT));
	r=0;
out:
	if(f->flash.led.registered){
		f->flash.stopping=true;
		cancel_delayed_work_sync(&f->flash.timeout);
		check(!led_device_unregister(&f->flash.led));
	}
	if(f->client.registered)check(!i2c_unregister_client(&f->client));
	if(f->adapter.registered)check(!i2c_del_adapter(&f->adapter));
	if(probed)check(!drv->remove(&f->rgbdev));
	if(ledctl_probed)check(!pwm_driver->remove(&f->ledctldev));
	if(ledctl_provider)check(!device_unregister(&f->ledctldev));
	if(pwm_probed)check(!pwm_driver->remove(&f->pwmdev));
	if(provider)check(!device_unregister(&f->pwmdev));
	if(f->spmi.registered)check(!spmi_controller_unregister(&f->spmi));
	free(f->spmiflashdev.data);free(f->rgbdev.data);free(f);
	log_info("PMIC LED self test done: %u passed, %u failed",passed,failed);
	return r?:failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(pmic_led,"pmic-led","LED LUT patterns and flash timer",pmic_led_test,SELFTEST_DEFAULT);
