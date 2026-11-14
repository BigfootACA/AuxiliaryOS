// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/sensors/adc/qcom-spmi-vadc/qcom-spmi-vadc.h"
#include<kernel/core/of.h>
#undef TAG
#define TAG "qcom-spmi-vadc-test"
#include"qcom-pmic-fixture.h"
#include"../../drivers/thermal/core/thermal-core.h"
#include<kernel/tests/selftest.h>
#include<stdio.h>

#define VADC_TEST_BASE 0x3100U

typedef struct vadc_test_env{
	qcom_pmic_fixture fixture;
	fdt tree;
	int controller;
	int pmic;
	int adc;
}vadc_test_env;

typedef struct vadc_test_sim{
	qcom_spmi_vadc*vadc;
	uint16_t data[VADC_CHAN_MAX+1U];
	uint8_t channel;
	bool eoc;
	bool complete_on_request;
	unsigned conversions;
}vadc_test_sim;

static vadc_test_sim*vadc_active_sim;
static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static void reset_checks(void){
	passed=failed=0;
}

static int vadc_sim_read(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,uint8_t*buffer,size_t length
){
	qcom_pmic_fixture*fixture=controller->private;
	vadc_test_sim*sim=vadc_active_sim;
	(void)opcode;
	if(sim&&length==1&&address>=VADC_TEST_BASE+VADC_DATA&&
		address<=VADC_TEST_BASE+VADC_DATA+1U){
		unsigned offset=address-(VADC_TEST_BASE+VADC_DATA);
		uint16_t code=sim->data[sim->channel];
		buffer[0]=(uint8_t)(code>>(offset*8));
		return 0;
	}
	if(sim&&length==1&&address==VADC_TEST_BASE+VADC_STATUS1){
		buffer[0]=sim->eoc?VADC_STATUS1_EOC:0;
		return 0;
	}
	return qcom_pmic_fixture_read(fixture,sid,address,buffer,length);
}

static int vadc_sim_write(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,const uint8_t*buffer,size_t length
){
	qcom_pmic_fixture*fixture=controller->private;
	vadc_test_sim*sim=vadc_active_sim;
	(void)opcode;
	if(sim&&length==1){
		if(address==VADC_TEST_BASE+VADC_ADC_CH_SEL_CTL)sim->channel=buffer[0];
		if(address==VADC_TEST_BASE+VADC_CONV_REQ&&(buffer[0]&VADC_CONV_REQ_SET)){
			sim->conversions++;
			sim->eoc=true;
			if(sim->complete_on_request&&sim->vadc)complete(&sim->vadc->complete);
		}
	}
	return qcom_pmic_fixture_fill(fixture,sid,address,buffer,length);
}

static const spmi_controller_ops vadc_sim_ops={
	.read=vadc_sim_read,
	.write=vadc_sim_write,
};

static int vadc_test_env_init(vadc_test_env*env,const char*name,bool simulated,bool interrupt_parent){
	int r;
	memzero(env,sizeof(*env));
	if(!(env->tree=zalloc(8192)))return ENOMEM;
	if(fdt_create_empty_tree(env->tree,8192))goto fail;
	if(interrupt_parent&&fdt_setprop_u32(env->tree,0,"#interrupt-cells",3))goto fail;
	if((env->controller=fdt_add_subnode(env->tree,0,"spmi@0"))<0)goto fail;
	if(fdt_setprop_u32(env->tree,env->controller,"#address-cells",1)||
		fdt_setprop_u32(env->tree,env->controller,"#size-cells",0))goto fail;
	if(qcom_pmic_fixture_init(&env->fixture,env->tree,env->controller,name))goto fail;
	if(simulated)env->fixture.controller.ops=&vadc_sim_ops;
	if((r=qcom_pmic_fixture_register(&env->fixture))!=0)return r;
	if((env->pmic=fdt_add_subnode(env->tree,env->controller,"pmic@0"))<0)goto fail;
	if(fdt_setprop_u32(env->tree,env->pmic,"reg",0)||
		fdt_setprop_u32(env->tree,env->pmic,"#address-cells",1)||
		fdt_setprop_u32(env->tree,env->pmic,"#size-cells",0))goto fail;
	if((env->adc=fdt_add_subnode(env->tree,env->pmic,"adc@3100"))<0)goto fail;
	if(fdt_setprop_string(env->tree,env->adc,"compatible","qcom,spmi-vadc")||
		fdt_setprop_u32(env->tree,env->adc,"reg",VADC_TEST_BASE)||
		fdt_setprop_u32(env->tree,env->adc,"#io-channel-cells",1)||
		fdt_setprop_u32(env->tree,env->adc,"#address-cells",1)||
		fdt_setprop_u32(env->tree,env->adc,"#size-cells",0))goto fail;
	return 0;
fail:
	if(env->fixture.registered)qcom_pmic_fixture_unregister(&env->fixture);
	free(env->tree);
	env->tree=NULL;
	return EINVAL;
}

static void vadc_test_env_free(vadc_test_env*env){
	if(env->fixture.registered)qcom_pmic_fixture_unregister(&env->fixture);
	thermal_tree_release(env->tree);
	free(env->tree);
	env->tree=NULL;
}

static vadc_test_env*vadc_test_env_alloc(const char*name,bool simulated,bool interrupt_parent){
	vadc_test_env*env=zalloc(sizeof(*env));
	if(!env)return NULL;
	if(vadc_test_env_init(env,name,simulated,interrupt_parent)){
		free(env);
		return NULL;
	}
	return env;
}

static void vadc_test_env_destroy(vadc_test_env*env){
	if(!env)return;
	vadc_test_env_free(env);
	free(env);
}

static int vadc_test_add_channel(vadc_test_env*env,const char*name,uint32_t reg){
	int node;
	if((node=fdt_add_subnode(env->tree,env->adc,name))<0)return -1;
	if(fdt_setprop_u32(env->tree,node,"reg",reg))return -1;
	return node;
}

static int vadc_channel_node(vadc_test_env*env,const char*name);

static int vadc_test_set_prescale(vadc_test_env*env,const char*name,uint32_t numerator,uint32_t denominator){
	int node=vadc_channel_node(env,name);
	fdt32_t value[2]={cpu_to_fdt32(numerator),cpu_to_fdt32(denominator)};
	if(node<0)return -1;
	return fdt_setprop(env->tree,node,"qcom,pre-scaling",value,sizeof(value));
}

static int vadc_test_revision(vadc_test_env*env){
	uint8_t value[5]={VADC_REVISION2_SUPPORTED_VADC,0,0,
		VADC_PERPH_TYPE_ADC,VADC_PERPH_SUBTYPE_VADC};
	return qcom_pmic_fixture_fill(&env->fixture,0,
		(uint16_t)(VADC_TEST_BASE+VADC_REVISION2),value,sizeof(value));
}

static int vadc_test_result(vadc_test_env*env,uint16_t code){
	uint8_t status=VADC_STATUS1_EOC,data[2]={code&0xff,code>>8};
	if(qcom_pmic_fixture_fill(&env->fixture,0,
		(uint16_t)(VADC_TEST_BASE+VADC_STATUS1),&status,1))return EIO;
	return qcom_pmic_fixture_fill(&env->fixture,0,
		(uint16_t)(VADC_TEST_BASE+VADC_DATA),data,sizeof(data));
}

static int vadc_test_bind(vadc_test_env*env,qcom_spmi_vadc*adc,device*dev){
	memzero(adc,sizeof(*adc));
	memzero(dev,sizeof(*dev));
	snprintf(dev->id,sizeof(dev->id),"vadc-direct");
	dev->of=(of_node){.fdt=&env->tree,.node=env->adc};
	adc->dev=dev;
	adc->base=VADC_TEST_BASE;
	mutex_init(&adc->lock,"qcom-spmi-vadc-test");
	completion_init(&adc->complete,"qcom-spmi-vadc-test-eoc");
	if(qcom_pmic_fixture_bind(&env->fixture,&adc->spmi,dev,dev->of,0))return EINVAL;
	return 0;
}

static int vadc_event_index(qcom_pmic_fixture*fixture,qcom_pmic_fixture_event_type type,uint16_t address,unsigned start){
	for(unsigned i=start;i<fixture->event_count;i++)
		if(fixture->events[i].type==type&&fixture->events[i].address==address)return (int)i;
	return -1;
}

static int vadc_table_test(void){
	of_match*match=NULL;
	fdt tree=NULL;
	int node;
	reset_checks();
	if(!(tree=zalloc(2048)))return ENOMEM;
	if(fdt_create_empty_tree(tree,2048)||(node=fdt_add_subnode(tree,0,"adc@3100"))<0)goto out;
	if(fdt_setprop_string(tree,node,"compatible","qcom,spmi-vadc"))goto out;
	check(driver_find_by_node(tree,node,&match)==driver_find_by_id("qcom-spmi-vadc")&&match,
		"bind the qcom,spmi-vadc compatible");
	check(VADC_USBIN==0x00U&&VADC_VSYS==0x07U&&VADC_DIE_TEMP==0x08U,
		"legacy channel binding values");
	check(VADC_REF_625MV==0x09U&&VADC_REF_1250MV==0x0aU&&
		VADC_GND_REF==0x0eU&&VADC_VDD_VADC==0x0fU,
		"reference channel binding values");
	check(VADC_LR_MUX4_PU1_AMUX_THM1==0x73U&&VADC_CHAN_MAX==0xfcU,
		"pull-up channel and range binding values");
	check(qcom_vadc_channels[VADC_USBIN].prescale==4U&&
		qcom_vadc_channels[VADC_USBIN].type==SENSOR_TYPE_VOLTAGE&&
		qcom_vadc_channels[VADC_USBIN].scale==VADC_SCALE_DEFAULT,
		"USBIN voltage channel properties");
	check(qcom_vadc_channels[VADC_DIE_TEMP].type==SENSOR_TYPE_TEMPERATURE&&
		qcom_vadc_channels[VADC_DIE_TEMP].scale==VADC_SCALE_PMIC_THERM,
		"die temperature channel properties");
	check(qcom_vadc_channels[VADC_SPARE2].scale==VADC_SCALE_PMI_CHG_TEMP&&
		qcom_vadc_channels[VADC_LR_MUX4_PU1_AMUX_THM1].scale==VADC_SCALE_THERM_100K,
		"charger and thermistor scale functions");
	check(qcom_vadc_channels[VADC_VCHG_SNS].scale==VADC_SCALE_NONE&&
		qcom_vadc_channels[0x40].name==NULL,
		"raw-only and reserved channel entries");
	check(qcom_vadc_prescales[0].numerator==1U&&qcom_vadc_prescales[0].denominator==1U&&
		qcom_vadc_prescales[7].numerator==1U&&qcom_vadc_prescales[7].denominator==10U,
		"pre-scaling table");
	check(qcom_vadc_prescaling_from_dt(1,10)==7&&qcom_vadc_prescaling_from_dt(10,81)==6&&
		qcom_vadc_prescaling_from_dt(1,5)<0,
		"pre-scaling Device Tree conversion");
	check(qcom_vadc_hw_settle_from_dt(0)==0&&qcom_vadc_hw_settle_from_dt(1000)==10&&
		qcom_vadc_hw_settle_from_dt(2000)==11&&qcom_vadc_hw_settle_from_dt(10000)==15,
		"hardware settle Device Tree conversion");
	check(qcom_vadc_hw_settle_from_dt(50)<0&&qcom_vadc_hw_settle_from_dt(1200)<0&&
		qcom_vadc_hw_settle_from_dt(12000)<0,
		"reject invalid hardware settle times");
	check(qcom_vadc_avg_samples_from_dt(1)==0&&qcom_vadc_avg_samples_from_dt(512)==9&&
		qcom_vadc_avg_samples_from_dt(0)<0&&qcom_vadc_avg_samples_from_dt(3)<0&&
		qcom_vadc_avg_samples_from_dt(1024)<0,
		"average sample Device Tree conversion");
	check(qcom_vadc_decimation_from_dt(512)==0&&qcom_vadc_decimation_from_dt(1024)==1&&
		qcom_vadc_decimation_from_dt(4096)==3&&qcom_vadc_decimation_from_dt(256)<0&&
		qcom_vadc_decimation_from_dt(5000)<0,
		"decimation Device Tree conversion");
out:
	free(tree);
	log_info("Qualcomm PMIC VADC tables: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int vadc_reset_test(void){
	vadc_test_env*env=NULL;
	qcom_spmi_vadc*adc=NULL;
	device dev={0};
	uint8_t access=0,reset=0;
	int r=EIO;
	reset_checks();
	if(!(env=vadc_test_env_alloc("vadc-reset",false,false)))return ENOMEM;
	if(!(adc=zalloc(sizeof(*adc))))goto out;
	if(vadc_test_bind(env,adc,&dev))goto out;
	if(qcom_pmic_fixture_fill(&env->fixture,0,
		(uint16_t)(VADC_TEST_BASE+VADC_PERH_RESET_CTL3),(uint8_t[]){0x01},1))goto out;
	qcom_pmic_fixture_clear_events(&env->fixture);
	check(qcom_vadc_reset(adc)==0,"reset the VADC peripheral");
	check(env->fixture.event_count==4&&
		env->fixture.events[0].type==QCOM_PMIC_FIXTURE_WRITE&&
		env->fixture.events[0].address==VADC_TEST_BASE+VADC_ACCESS&&
		env->fixture.events[1].type==QCOM_PMIC_FIXTURE_READ&&
		env->fixture.events[1].address==VADC_TEST_BASE+VADC_PERH_RESET_CTL3&&
		env->fixture.events[2].type==QCOM_PMIC_FIXTURE_WRITE&&
		env->fixture.events[2].address==VADC_TEST_BASE+VADC_ACCESS&&
		env->fixture.events[3].type==QCOM_PMIC_FIXTURE_WRITE&&
		env->fixture.events[3].address==VADC_TEST_BASE+VADC_PERH_RESET_CTL3,
		"reset unlocks, reads and preserves the reset control");
	check(!qcom_pmic_fixture_read(&env->fixture,0,
		(uint16_t)(VADC_TEST_BASE+VADC_ACCESS),&access,1)&&access==VADC_ACCESS_DATA,
		"unlock the VADC access register");
	check(!qcom_pmic_fixture_read(&env->fixture,0,
		(uint16_t)(VADC_TEST_BASE+VADC_PERH_RESET_CTL3),&reset,1)&&reset==0x05,
		"preserve the warm-up bit while resetting");
	check(qcom_pmic_fixture_set_fault(&env->fixture,0,
		(uint16_t)(VADC_TEST_BASE+VADC_ACCESS),0,EIO,0)==0,
		"inject an access register write fault");
	check(qcom_vadc_reset(adc)==EIO,"propagate reset write errors");
	r=failed?EIO:0;
out:
	free(adc);
	vadc_test_env_destroy(env);
	log_info("Qualcomm PMIC VADC reset: %u passed, %u failed",passed,failed);
	return r;
}

static int vadc_conversion_poll_test(void){
	vadc_test_env*env=NULL;
	qcom_spmi_vadc*adc=NULL;
	device dev={0};
	qcom_vadc_channel channel={
		.channel=VADC_USBIN,.name="USBIN",.decimation=1,.prescale=7,
		.hw_settle_time=2,.avg_samples=3,.scale=VADC_SCALE_DEFAULT,
		.calibration=QCOM_VADC_ABSOLUTE,.type=SENSOR_TYPE_VOLTAGE,
	};
	uint8_t value=0;
	uint16_t result=0;
	int set_en,request,clear_en,r=EIO;
	reset_checks();
	if(!(env=vadc_test_env_alloc("vadc-conversion",false,false)))return ENOMEM;
	if(!(adc=zalloc(sizeof(*adc))))goto out;
	if(vadc_test_bind(env,adc,&dev))goto out;
	adc->poll_eoc=true;
	if(vadc_test_result(env,0x7000))goto out;
	qcom_pmic_fixture_clear_events(&env->fixture);
	check(qcom_vadc_convert(adc,&channel,&result)==0&&result==0x7000,
		"poll and return the conversion code");
	check(qcom_vadc_read(adc,VADC_MODE_CTL,&value)==0&&value==0x03,
		"program normal mode with trims enabled");
	check(qcom_vadc_read(adc,VADC_ADC_CH_SEL_CTL,&value)==0&&value==VADC_USBIN,
		"select the requested channel");
	check(qcom_vadc_read(adc,VADC_ADC_DIG_PARAM,&value)==0&&value==4,
		"shift the decimation ratio into the digital parameter");
	check(qcom_vadc_read(adc,VADC_HW_SETTLE_DELAY,&value)==0&&value==2,
		"program the hardware settle time");
	check(qcom_vadc_read(adc,VADC_FAST_AVG_CTL,&value)==0&&value==3,
		"program the averaging sample count");
	check(qcom_vadc_read(adc,VADC_FAST_AVG_EN,&value)==0&&value==VADC_FAST_AVG_EN_SET,
		"enable fast averaging");
	check(qcom_vadc_read(adc,VADC_EN_CTL1,&value)==0&&value==0,
		"disable the VADC after conversion");
	set_en=vadc_event_index(&env->fixture,QCOM_PMIC_FIXTURE_WRITE,
		VADC_TEST_BASE+VADC_EN_CTL1,0);
	request=vadc_event_index(&env->fixture,QCOM_PMIC_FIXTURE_WRITE,
		VADC_TEST_BASE+VADC_CONV_REQ,set_en>=0?(unsigned)set_en+1U:0);
	clear_en=vadc_event_index(&env->fixture,QCOM_PMIC_FIXTURE_WRITE,
		VADC_TEST_BASE+VADC_EN_CTL1,request>=0?(unsigned)request+1U:0);
	check(set_en>=0&&request>set_en&&clear_en>request,
		"enable, request and disable in order");
	channel.avg_samples=0;
	check(qcom_vadc_convert(adc,&channel,&result)==0&&
		qcom_vadc_read(adc,VADC_FAST_AVG_EN,&value)==0&&value==0,
		"disable fast averaging for a single sample");
	if(vadc_test_result(env,0x0000))goto out;
	check(qcom_vadc_convert(adc,&channel,&result)==0&&result==VADC_MIN_ADC_CODE,
		"clamp codes below the minimum");
	if(vadc_test_result(env,0xffff))goto out;
	check(qcom_vadc_convert(adc,&channel,&result)==0&&result==VADC_MAX_ADC_CODE,
		"clamp codes above the maximum");
	if(qcom_pmic_fixture_fill(&env->fixture,0,
		(uint16_t)(VADC_TEST_BASE+VADC_STATUS1),(uint8_t[]){0},1))goto out;
	check(qcom_vadc_convert(adc,&channel,&result)==ETIMEDOUT&&
		qcom_vadc_read(adc,VADC_EN_CTL1,&value)==0&&value==0,
		"time out polling and still disable the VADC");
	if(vadc_test_result(env,0x2222))goto out;
	check(qcom_pmic_fixture_set_fault(&env->fixture,0,
		(uint16_t)(VADC_TEST_BASE+VADC_DATA),EIO,0,0)==0,
		"inject a conversion data read fault");
	check(qcom_vadc_convert(adc,&channel,&result)==EIO&&
		qcom_vadc_read(adc,VADC_EN_CTL1,&value)==0&&value==0,
		"propagate data read errors and disable the VADC");
	r=failed?EIO:0;
out:
	free(adc);
	vadc_test_env_destroy(env);
	log_info("Qualcomm PMIC VADC conversion: %u passed, %u failed",passed,failed);
	return r;
}

static int vadc_conversion_irq_test(void){
	vadc_test_env*env=NULL;
	qcom_spmi_vadc*adc=NULL;
	vadc_test_sim sim;
	device dev={0};
	qcom_vadc_channel channel={
		.channel=VADC_USBIN,.name="USBIN",.prescale=0,
		.scale=VADC_SCALE_DEFAULT,.calibration=QCOM_VADC_ABSOLUTE,
		.type=SENSOR_TYPE_VOLTAGE,
	};
	uint16_t result=0;
	int r=EIO;
	reset_checks();
	if(!(env=vadc_test_env_alloc("vadc-irq",true,false)))return ENOMEM;
	if(!(adc=zalloc(sizeof(*adc))))goto out;
	if(vadc_test_bind(env,adc,&dev))goto out;
	memzero(&sim,sizeof(sim));
	sim.vadc=adc;
	sim.data[VADC_USBIN]=0x7000;
	sim.complete_on_request=true;
	vadc_active_sim=&sim;
	check(qcom_vadc_convert(adc,&channel,&result)==0&&result==0x7000&&
		sim.conversions==1,
		"complete the conversion from the EOC path");
	completion_reinit(&adc->complete);
	check(qcom_vadc_irq(0,adc)&&adc->complete.done&&!selftest_wait_completion(&adc->complete),
		"signal the EOC completion from the interrupt handler");
	r=failed?EIO:0;
out:
	vadc_active_sim=NULL;
	free(adc);
	vadc_test_env_destroy(env);
	log_info("Qualcomm PMIC VADC IRQ: %u passed, %u failed",passed,failed);
	return r;
}

static int vadc_scale_test(void){
	qcom_spmi_vadc adc;
	qcom_vadc_channel voltage={
		.channel=VADC_USBIN,.prescale=0,.scale=VADC_SCALE_DEFAULT,
		.calibration=QCOM_VADC_ABSOLUTE,.type=SENSOR_TYPE_VOLTAGE,
	};
	qcom_vadc_channel therm={
		.channel=VADC_LR_MUX4_PU1_AMUX_THM1,.prescale=0,
		.scale=VADC_SCALE_THERM_100K,.calibration=QCOM_VADC_ABSOLUTE,
		.type=SENSOR_TYPE_TEMPERATURE,
	};
	qcom_vadc_channel die={
		.channel=VADC_DIE_TEMP,.prescale=0,.scale=VADC_SCALE_PMIC_THERM,
		.calibration=QCOM_VADC_ABSOLUTE,.type=SENSOR_TYPE_TEMPERATURE,
	};
	qcom_vadc_channel charger={
		.channel=VADC_SPARE2,.prescale=0,.scale=VADC_SCALE_PMI_CHG_TEMP,
		.calibration=QCOM_VADC_ABSOLUTE,.type=SENSOR_TYPE_TEMPERATURE,
	};
	qcom_vadc_channel raw={
		.channel=VADC_VCHG_SNS,.prescale=3,.scale=VADC_SCALE_NONE,
		.calibration=QCOM_VADC_ABSOLUTE,.type=SENSOR_TYPE_ADC_RAW,
	};
	int value=0;
	reset_checks();
	memzero(&adc,sizeof(adc));
	adc.graph[QCOM_VADC_ABSOLUTE]=(qcom_vadc_linear_graph){
		.dy=1000,.dx=VADC_ABSOLUTE_RANGE_UV,.gnd=500,
	};
	adc.graph[QCOM_VADC_RATIOMETRIC]=(qcom_vadc_linear_graph){
		.dy=800,.dx=VADC_RATIOMETRIC_RANGE,.gnd=400,
	};
	check(qcom_vadc_scale(&adc,&voltage,1500,&value)==0&&value==1250000,
		"scale an absolute voltage using the reference graph");
	check(value!=1500,"return a processed voltage instead of the raw code");
	voltage.prescale=1;
	check(qcom_vadc_scale(&adc,&voltage,1000,&value)==0&&value==2812500,
		"apply the pre-scaling ratio");
	voltage.prescale=0;
	voltage.calibration=QCOM_VADC_RATIOMETRIC;
	check(qcom_vadc_scale(&adc,&voltage,800,&value)==0&&value==900,
		"scale a ratiometric voltage without adding the range offset");
	voltage.calibration=QCOM_VADC_ABSOLUTE;
	adc.graph[QCOM_VADC_ABSOLUTE].dy=0;
	check(qcom_vadc_scale(&adc,&voltage,1500,&value)==EINVAL,
		"reject a zero calibration slope");
	adc.graph[QCOM_VADC_ABSOLUTE].dy=1000;
	check(qcom_vadc_scale(&adc,&therm,2220,&value)==0&&value==-26608,
		"scale a negative thermistor temperature");
	check(qcom_vadc_scale(&adc,&therm,1500,&value)==0&&value==8350,
		"scale a positive thermistor temperature");
	check(qcom_vadc_scale(&adc,&die,1500,&value)==0&&value==351850,
		"scale the PMIC die temperature");
	check(qcom_vadc_scale(&adc,&charger,1500,&value)==0&&value==44525,
		"scale the charger temperature");
	check(qcom_vadc_scale(&adc,&raw,1500,&value)==ENOTSUP,
		"refuse a processed value for a raw-only channel");
	log_info("Qualcomm PMIC VADC scales: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int vadc_channel_node(vadc_test_env*env,const char*name){
	char path[128];
	snprintf(path,sizeof(path),"/spmi@0/pmic@0/adc@3100/%s",name);
	return of_path_offset(env->tree,path);
}

static int vadc_parse_test(void){
	vadc_test_env*env=NULL;
	qcom_spmi_vadc*adc=NULL;
	device dev={0};
	qcom_vadc_channel*channel;
	int node0,node9,node_therm,r=EIO;
	reset_checks();
	if(!(env=vadc_test_env_alloc("vadc-parse",false,false)))return ENOMEM;
	if(!(adc=zalloc(sizeof(*adc))))goto out;
	dev.of=(of_node){.fdt=&env->tree,.node=env->adc};
	adc->dev=&dev;
	node0=vadc_test_add_channel(env,"channel@0",VADC_USBIN);
	if(vadc_test_add_channel(env,"channel@7",VADC_VSYS)<0)goto out;
	node9=vadc_test_add_channel(env,"channel@9",VADC_REF_625MV);
	node_therm=vadc_test_add_channel(env,"channel@4d",VADC_LR_MUX4_PU1_AMUX_THM1);
	if(node0<0||node9<0||node_therm<0)goto out;
	if(vadc_test_add_channel(env,"channel@8",VADC_DIE_TEMP)<0||
		vadc_test_add_channel(env,"channel@a",VADC_REF_1250MV)<0||
		vadc_test_add_channel(env,"channel@e",VADC_GND_REF)<0||
		vadc_test_add_channel(env,"channel@f",VADC_VDD_VADC)<0)goto out;
	if(vadc_test_set_prescale(env,"channel@0",1,10)||
		vadc_test_set_prescale(env,"channel@7",1,3)||
		vadc_test_set_prescale(env,"channel@4d",1,1))goto out;
	node_therm=vadc_channel_node(env,"channel@4d");
	if(node_therm<0||
		fdt_setprop_u32(env->tree,node_therm,"qcom,hw-settle-time",2000)||
		fdt_setprop_u32(env->tree,node_therm,"qcom,avg-samples",8)||
		fdt_setprop_u32(env->tree,node_therm,"qcom,decimation",1024)||
		fdt_setprop_string(env->tree,node_therm,"label","therm1")||
		fdt_setprop(env->tree,node_therm,"qcom,ratiometric",NULL,0))goto out;
	check(qcom_vadc_parse_channels(adc)==0&&adc->channel_count==8,
		"parse the PM8916 VADC channel set");
	channel=qcom_vadc_find_channel(adc,VADC_USBIN);
	check(channel&&channel->prescale==7U&&channel->type==SENSOR_TYPE_VOLTAGE&&
		!strcmp(channel->name,"USBIN"),"parse the USBIN pre-scaling channel");
	channel=qcom_vadc_find_channel(adc,VADC_VSYS);
	check(channel&&channel->prescale==1U,"parse the VSYS 1:3 pre-scaling");
	channel=qcom_vadc_find_channel(adc,VADC_DIE_TEMP);
	check(channel&&channel->type==SENSOR_TYPE_TEMPERATURE&&
		channel->scale==VADC_SCALE_PMIC_THERM,"parse the die temperature channel");
	channel=qcom_vadc_find_channel(adc,VADC_LR_MUX4_PU1_AMUX_THM1);
	check(channel&&!strcmp(channel->name,"therm1")&&channel->prescale==0U&&
		channel->hw_settle_time==11U&&channel->avg_samples==3U&&
		channel->decimation==1U&&channel->calibration==QCOM_VADC_RATIOMETRIC&&
		channel->scale==VADC_SCALE_THERM_100K,
		"parse thermistor timing, averaging and calibration properties");
	check(qcom_vadc_find_channel(adc,VADC_REF_1250MV)&&
		qcom_vadc_find_channel(adc,VADC_GND_REF)&&
		qcom_vadc_find_channel(adc,VADC_VDD_VADC),
		"retain every mandatory calibration reference");
	free(adc->channels);
	adc->channels=NULL;
	adc->channel_count=0;
	node_therm=vadc_channel_node(env,"channel@4d");
	check(node_therm>=0&&fdt_setprop(env->tree,node_therm,"label","bad",3)==0&&
		qcom_vadc_parse_channels(adc)==EINVAL,"reject a label without a terminator");
	node_therm=vadc_channel_node(env,"channel@4d");
	if(node_therm<0||fdt_setprop_string(env->tree,node_therm,"label","therm1"))goto out;
	node0=vadc_channel_node(env,"channel@0");
	check(node0>=0&&fdt_setprop_u32(env->tree,node0,"reg",0x40)==0&&
		qcom_vadc_parse_channels(adc)==EINVAL,
		"reject a reserved channel number");
	check(node0>=0&&fdt_setprop_u32(env->tree,node0,"reg",VADC_USBIN)==0,
		"restore the USBIN channel number");
	node9=vadc_channel_node(env,"channel@9");
	check(node9>=0&&fdt_setprop_u32(env->tree,node9,"reg",VADC_CHG_TEMP)==0&&
		qcom_vadc_parse_channels(adc)==ENODEV,
		"fail explicitly without the 0.625V reference");
	check(node9>=0&&fdt_setprop_u32(env->tree,node9,"reg",VADC_REF_625MV)==0,
		"restore the 0.625V reference channel");
	check(vadc_test_set_prescale(env,"channel@7",1,5)==0&&
		qcom_vadc_parse_channels(adc)==EINVAL,
		"reject an unsupported pre-scaling ratio");
	check(vadc_test_set_prescale(env,"channel@7",1,3)==0,
		"restore the VSYS pre-scaling ratio");
	node_therm=vadc_channel_node(env,"channel@4d");
	check(node_therm>=0&&fdt_setprop_u32(env->tree,node_therm,
		"qcom,hw-settle-time",1200)==0&&qcom_vadc_parse_channels(adc)==EINVAL,
		"reject an invalid hardware settle time");
	check(node_therm>=0&&fdt_setprop_u32(env->tree,node_therm,
		"qcom,hw-settle-time",2000)==0,"restore the hardware settle time");
	check(node_therm>=0&&fdt_setprop_u32(env->tree,node_therm,
		"qcom,avg-samples",3)==0&&qcom_vadc_parse_channels(adc)==EINVAL,
		"reject a non-power-of-two average count");
	check(node_therm>=0&&fdt_setprop_u32(env->tree,node_therm,
		"qcom,avg-samples",8)==0,"restore the average count");
	check(node_therm>=0&&fdt_setprop_u32(env->tree,node_therm,
		"qcom,decimation",5000)==0&&qcom_vadc_parse_channels(adc)==EINVAL,
		"reject an unsupported decimation ratio");
	check(node_therm>=0&&fdt_setprop_u32(env->tree,node_therm,
		"qcom,decimation",1024)==0,"restore the decimation ratio");
	check(node_therm>=0&&fdt_setprop_u32(env->tree,node_therm,
		"reg",VADC_CHAN_MAX+1U)==0&&qcom_vadc_parse_channels(adc)==EINVAL,
		"reject a channel number beyond the binding range");
	r=failed?EIO:0;
out:
	if(adc)free(adc->channels);
	free(adc);
	vadc_test_env_destroy(env);
	log_info("Qualcomm PMIC VADC Device Tree: %u passed, %u failed",passed,failed);
	return r;
}

static int vadc_test_add_refs(vadc_test_env*env){
	if(vadc_test_add_channel(env,"channel@0",VADC_USBIN)<0||
		vadc_test_add_channel(env,"channel@7",VADC_VSYS)<0||
		vadc_test_add_channel(env,"channel@8",VADC_DIE_TEMP)<0||
		vadc_test_add_channel(env,"channel@9",VADC_REF_625MV)<0||
		vadc_test_add_channel(env,"channel@a",VADC_REF_1250MV)<0||
		vadc_test_add_channel(env,"channel@e",VADC_GND_REF)<0||
		vadc_test_add_channel(env,"channel@f",VADC_VDD_VADC)<0)return EINVAL;
	if(vadc_test_set_prescale(env,"channel@0",1,10)||
		vadc_test_set_prescale(env,"channel@7",1,3))
		return EINVAL;
	return 0;
}

static void vadc_test_sim_refs(vadc_test_sim*sim){
	sim->data[VADC_REF_1250MV]=VADC_MIN_ADC_CODE+2000;
	sim->data[VADC_REF_625MV]=VADC_MIN_ADC_CODE+1200;
	sim->data[VADC_VDD_VADC]=VADC_MIN_ADC_CODE+1900;
	sim->data[VADC_GND_REF]=VADC_MIN_ADC_CODE+120;
}

static int vadc_probe_test(void){
	vadc_test_env*env=NULL;
	vadc_test_sim sim;
	qcom_spmi_vadc*adc=NULL;
	device dev={0};
	of_phandle_args args={.args_count=1};
	unsigned int index;
	int64_t value;
	uint8_t type_bad=7;
	int node,r=EIO,temperature;
	reset_checks();
	if(!(env=vadc_test_env_alloc("vadc-probe",true,false)))return ENOMEM;
	if(!(adc=zalloc(sizeof(*adc))))goto out;
	if(vadc_test_add_refs(env)||vadc_test_revision(env)||
		vadc_test_add_channel(env,"channel@2",VADC_VCHG_SNS)<0)goto out;
	memzero(&sim,sizeof(sim));
	vadc_test_sim_refs(&sim);
	sim.vadc=adc;
	vadc_active_sim=&sim;
	dev.of=(of_node){.fdt=&env->tree,.node=env->adc};
	dev.data=adc;
	snprintf(dev.id,sizeof(dev.id),"vadc-probe");
	r=qcom_vadc_probe(&dev);
	check(r==0&&adc->poll_eoc&&!adc->irq_registered&&
		adc->channel_count==8&&adc->sensor.core,
		"probe the polled VADC and its reference channels");
	if(r)goto out;
	args.args[0]=VADC_DIE_TEMP;
	r=adc->sensor.ops->of_xlate(&adc->sensor,&args,&index);
	check(!r&&adc->sensor.channels[index].type==SENSOR_TYPE_TEMPERATURE&&
		adc->sensor.channels[index].index==VADC_DIE_TEMP,
		"publish the die-temperature sensor at its DT index");
	sim.data[VADC_DIE_TEMP]=VADC_MIN_ADC_CODE+1400;
	check(!r&&!qcom_vadc_scale(adc,&adc->channels[index],sim.data[VADC_DIE_TEMP],&temperature)&&
		!adc->sensor.ops->read(&adc->sensor,index,&value)&&value==(int64_t)temperature*1000,
		"preserve temperature readings in microdegrees Celsius");
	args.args[0]=VADC_VCHG_SNS;
	r=adc->sensor.ops->of_xlate(&adc->sensor,&args,&index);
	sim.data[VADC_VCHG_SNS]=VADC_MIN_ADC_CODE+100;
	check(!r&&adc->sensor.channels[index].type==SENSOR_TYPE_ADC_RAW&&
		!adc->sensor.ops->read(&adc->sensor,index,&value)&&value==VADC_MIN_ADC_CODE+100,
		"publish raw-only channels without inventing a physical scale");
	args.args[0]=0x40;
	check(adc->sensor.ops->of_xlate(&adc->sensor,&args,&index)==ENOENT,
		"reject a channel absent from the DT provider");
	check(adc->graph[QCOM_VADC_ABSOLUTE].dx==VADC_ABSOLUTE_RANGE_UV&&
		adc->graph[QCOM_VADC_ABSOLUTE].dy==800&&
		adc->graph[QCOM_VADC_ABSOLUTE].gnd==VADC_MIN_ADC_CODE+1200,
		"measure the absolute 1.25V/0.625V reference graph");
	check(adc->graph[QCOM_VADC_RATIOMETRIC].dx==VADC_RATIOMETRIC_RANGE&&
		adc->graph[QCOM_VADC_RATIOMETRIC].dy==1780&&
		adc->graph[QCOM_VADC_RATIOMETRIC].gnd==VADC_MIN_ADC_CODE+120,
		"measure the ratiometric VDD/GND reference graph");
	check(qcom_vadc_remove(&dev)==0&&!adc->sensor.core&&!adc->channels&&
		adc->channel_count==0,"remove the VADC provider and channels");
	if(qcom_pmic_fixture_fill(&env->fixture,0,
		(uint16_t)(VADC_TEST_BASE+VADC_PERPH_TYPE),&type_bad,1))goto out;
	check(qcom_vadc_probe(&dev)==ENODEV&&!adc->sensor.core&&!adc->channels,
		"reject a peripheral whose type is not an ADC");
	if(vadc_test_revision(env))goto out;
	sim.data[VADC_REF_1250MV]=sim.data[VADC_REF_625MV];
	check(qcom_vadc_probe(&dev)==EINVAL&&!adc->channels&&!adc->sensor.core,
		"reject equal 1.25V and 0.625V reference readings");
	sim.data[VADC_REF_1250MV]=VADC_MIN_ADC_CODE+2000;
	vadc_active_sim=NULL;
	vadc_test_env_free(env);
	if(vadc_test_env_init(env,"vadc-probe-defer",true,true))goto out;
	if(vadc_test_add_refs(env)||vadc_test_revision(env))goto out;
	node=of_path_offset(env->tree,"/spmi@0/pmic@0/adc@3100");
	if(node<0)goto out;
	env->adc=node;
	{
		fdt32_t interrupts[3]={cpu_to_fdt32(0),cpu_to_fdt32(0x31),
			cpu_to_fdt32(1)};
		if(fdt_setprop(env->tree,node,"interrupts",interrupts,sizeof(interrupts)))goto out;
	}
	sim.vadc=adc;
	vadc_active_sim=&sim;
	dev.of=(of_node){.fdt=&env->tree,.node=node};
	dev.data=adc;
	check(qcom_vadc_probe(&dev)==EPROBE_DEFER&&!adc->channels&&!adc->sensor.core,
		"defer when an EOC interrupt is declared but not ready");
	check(fdt_delprop(env->tree,node,"interrupts")==0&&
		qcom_vadc_probe(&dev)==0&&adc->poll_eoc&&!adc->irq_registered,
		"fall back to polling when no EOC interrupt is available");
	check(qcom_vadc_remove(&dev)==0&&!adc->sensor.core&&!adc->channels,
		"remove the polled fallback VADC provider");
	r=failed?EIO:0;
out:
	vadc_active_sim=NULL;
	if(adc&&adc->sensor.core)(void)qcom_vadc_remove(&dev);
	else if(adc)free(adc->channels);
	free(adc);
	vadc_test_env_destroy(env);
	log_info("Qualcomm PMIC VADC probe: %u passed, %u failed",passed,failed);
	return r;
}

static int qcom_spmi_vadc_test(void){
	int r;
	if((r=vadc_table_test()))return r;
	if((r=vadc_reset_test()))return r;
	if((r=vadc_conversion_poll_test()))return r;
	if((r=vadc_conversion_irq_test()))return r;
	if((r=vadc_scale_test()))return r;
	if((r=vadc_parse_test()))return r;
	return vadc_probe_test();
}

REGISTER_DRIVER_SELFTEST(
	qcom_spmi_vadc,"qcom-spmi-vadc",
	"Qualcomm SPMI PMIC legacy VADC graphs, conversion and bindings",
	qcom_spmi_vadc_test,SELFTEST_DEFAULT
);
