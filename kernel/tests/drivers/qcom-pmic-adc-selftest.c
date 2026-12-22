// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/sensors/adc/qcom-spmi-adc/qcom-spmi-adc.h"
#undef TAG
#define TAG "qcom-pmic-adc-test"
#include"qcom-pmic-fixture.h"
#include"../../drivers/base/bus-private.h"
#include"../../drivers/thermal/core/thermal-core.h"
#include<kernel/sensors/sensor.h>
#include<kernel/tests/selftest.h>
#include<stdio.h>

#define ADC_TEST_BASE 0x3100U

typedef struct adc_test_env{
	qcom_pmic_fixture fixture;
	fdt tree;
	int controller;
	int pmic;
	int adc;
	const qcom_adc_variant*variant;
	of_match match;
}adc_test_env;

typedef struct adc_test_sim{
	uint16_t base;
	uint16_t data;
	uint8_t status;
	bool eoc;
	bool fault;
	bool active;
}adc_test_sim;

static adc_test_sim*adc_active_sim;
static unsigned passed,failed;
static void check(bool ok,const char*what);

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static void reset_checks(void){
	passed=failed=0;
}

static int adc_sim_read(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,uint8_t*buffer,size_t length
){
	qcom_pmic_fixture*fixture=controller->private;
	adc_test_sim*sim=adc_active_sim;
	(void)opcode;
	if(sim&&sim->active){
		unsigned offset=address>=sim->base?address-sim->base:UINT32_MAX;
		if(offset==ADC5_USR_STATUS1&&length==1){
			buffer[0]=sim->status;
			return 0;
		}
		if(offset==ADC5_USR_DATA0&&length==2){
			buffer[0]=(uint8_t)sim->data;
			buffer[1]=(uint8_t)(sim->data>>8);
			return 0;
		}
		if(offset==ADC5_USR_REVISION1&&length==2){
			buffer[0]=3;
			buffer[1]=5;
			return 0;
		}
	}
	return qcom_pmic_fixture_read(fixture,sid,address,buffer,length);
}

static int adc_sim_write(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,const uint8_t*buffer,size_t length
){
	qcom_pmic_fixture*fixture=controller->private;
	adc_test_sim*sim=adc_active_sim;
	(void)opcode;
	if(sim&&sim->active&&address>=sim->base){
		unsigned offset=address-sim->base;
		bool request=false;
		if(offset==ADC5_USR_DIG_PARAM){
			sim->status=0;
			if(length==6)request=buffer[5]&ADC5_CONV_REQ;
		}
		if(offset==ADC5_USR_CONV_REQ&&length==1)
			request=buffer[0]&ADC5_CONV_REQ;
		if(request){
			if(sim->fault)sim->status=ADC5_USR_STATUS1_CONV_FAULT;
			else if(sim->eoc)sim->status=ADC5_USR_STATUS1_EOC;
		}
	}
	return qcom_pmic_fixture_fill(fixture,sid,address,buffer,length);
}

static const spmi_controller_ops adc_sim_ops={
	.read=adc_sim_read,
	.write=adc_sim_write,
};

static int adc_test_env_init(
	adc_test_env*env,const char*name,const qcom_adc_variant*variant,
	bool interrupt_parent
){
	int r;
	memzero(env,sizeof(*env));
	env->variant=variant;
	env->match=(of_match){.compatible="qcom,spmi-adc5",.data=variant};
	if(!(env->tree=zalloc(8192)))return ENOMEM;
	if(fdt_create_empty_tree(env->tree,8192))goto fail;
	if(interrupt_parent&&fdt_setprop_u32(env->tree,0,"#interrupt-cells",3))goto fail;
	if((env->controller=fdt_add_subnode(env->tree,0,"spmi@0"))<0)goto fail;
	if(fdt_setprop_u32(env->tree,env->controller,"#address-cells",1)||
		fdt_setprop_u32(env->tree,env->controller,"#size-cells",0))goto fail;
	if(qcom_pmic_fixture_init(&env->fixture,env->tree,env->controller,name))goto fail;
	env->fixture.controller.ops=&adc_sim_ops;
	if((r=qcom_pmic_fixture_register(&env->fixture))!=0)return r;
	if((env->pmic=fdt_add_subnode(env->tree,env->controller,"pmic@0"))<0)goto fail;
	if(fdt_setprop_u32(env->tree,env->pmic,"reg",0)||
		fdt_setprop_u32(env->tree,env->pmic,"#address-cells",1)||
		fdt_setprop_u32(env->tree,env->pmic,"#size-cells",0))goto fail;
	if((env->adc=fdt_add_subnode(env->tree,env->pmic,"adc@3100"))<0)goto fail;
	if(fdt_setprop_string(env->tree,env->adc,"compatible","qcom,spmi-adc5")||
		fdt_setprop_u32(env->tree,env->adc,"reg",ADC_TEST_BASE)||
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

static void adc_test_env_free(adc_test_env*env){
	if(env->fixture.registered)qcom_pmic_fixture_unregister(&env->fixture);
	thermal_tree_release(env->tree);
	free(env->tree);
	env->tree=NULL;
}

static adc_test_env*adc_test_env_alloc(
	const char*name,const qcom_adc_variant*variant,bool interrupt_parent
){
	adc_test_env*env=zalloc(sizeof(*env));
	if(!env)return NULL;
	if(adc_test_env_init(env,name,variant,interrupt_parent)){
		free(env);
		return NULL;
	}
	return env;
}

static void adc_test_env_destroy(adc_test_env*env){
	if(!env)return;
	adc_test_env_free(env);
	free(env);
}

static int adc_test_add_channel(adc_test_env*env,unsigned index,uint32_t reg){
	char name[24];
	int node;
	snprintf(name,sizeof(name),"channel@%x",index);
	if((node=fdt_add_subnode(env->tree,env->adc,name))<0)return -1;
	if(fdt_setprop_u32(env->tree,node,"reg",reg))return -1;
	return node;
}

static int adc_test_set_prescale(adc_test_env*env,int node,uint32_t num,uint32_t den){
	fdt32_t value[2]={cpu_to_fdt32(num),cpu_to_fdt32(den)};
	if(node<0)return -1;
	return fdt_setprop(env->tree,node,"qcom,pre-scaling",value,sizeof(value));
}

static int adc_test_tables(void){
	reset_checks();
	check(qcom_adc_prescales[0].numerator==1U&&qcom_adc_prescales[0].denominator==1U&&
		qcom_adc_prescales[4].numerator==1U&&qcom_adc_prescales[4].denominator==20U&&
		qcom_adc_prescales[8].numerator==1U&&qcom_adc_prescales[8].denominator==16U,
		"match the Linux ADC5 prescale ratios");
	check(adc5_variant.full_scale==0x70e4U&&adc5_rev2_variant.full_scale==0x4000U&&
		adc7_variant.full_scale==0x70e4U,"match the Linux ADC5/rev2/ADC7 full scales");
	check(adc5_variant.full_scale_cur==0x2710U&&
		adc5_rev2_variant.full_scale_cur==0x1800U&&
		adc5_gen3_variant.full_scale_cur==0x2ee0U&&
		adc7_variant.raw_max==0x4000U,"match the Linux ADC5 current scales");
	check(adc5_variant.decimation[0]==250U&&adc5_variant.decimation[1]==420U&&
		adc5_variant.decimation[2]==840U&&adc5_rev2_variant.decimation[0]==256U&&
		adc5_rev2_variant.decimation[1]==512U&&adc5_rev2_variant.decimation[2]==1024U&&
		adc7_variant.decimation[0]==85U&&adc7_variant.decimation[1]==340U&&
		adc7_variant.decimation[2]==1360U,"match the Linux decimation tables");
	check(adc5_variant.settle1[0]==15U&&adc5_variant.settle1[9]==900U&&
		adc5_variant.settle2[8]==1U&&adc5_variant.settle2[15]==128U&&
		adc5_rev2_variant.settle1[0]==0U&&adc7_variant.settle2[8]==1000U&&
		adc7_variant.settle2[15]==128000U,"match the Linux settling tables");
	log_info("Qualcomm PMIC ADC tables: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

static int adc_test_parse(void){
	adc_test_env*env=NULL;
	qcom_spmi_adc adc={0};
	qcom_adc_channel*channel;
	device dev={0};
	int node1,node2,node3,node4,node5,r=EIO;
	reset_checks();
	if(!(env=adc_test_env_alloc("adc-parse5",&adc5_variant,false)))return ENOMEM;
	if((node1=adc_test_add_channel(env,0x83,0x83))<0||
		(node2=adc_test_add_channel(env,6,0x06))<0||
		(node3=adc_test_add_channel(env,0x4c,0x4c))<0||
		(node4=adc_test_add_channel(env,8,0x08))<0||
		(node5=adc_test_add_channel(env,0x99,0x99))<0)goto out;
	if(adc_test_set_prescale(env,node1,1,3))goto out;
	dev.of=(of_node){.fdt=&env->tree,.node=env->adc};
	adc.dev=&dev,adc.variant=&adc5_variant;
	r=qcom_adc_parse_channels(&adc);
	channel=qcom_adc_find_channel(&adc,0x83);
	check(r==0&&adc.channel_count==5&&channel&&channel->prescale==1U,
		"parse the PM8150 VPH_PWR pre-scaling");
	channel=qcom_adc_find_channel(&adc,0x06);
	check(channel&&channel->scale==QCOM_ADC_SCALE_DIE_TEMP,
		"parse the PM8150 die temperature channel");
	channel=qcom_adc_find_channel(&adc,0x4c);
	check(channel&&channel->scale==QCOM_ADC_SCALE_THERM_100K,
		"parse the PM8150 100k thermistor channel");
	channel=qcom_adc_find_channel(&adc,0x08);
	check(channel&&channel->prescale==8U,
		"parse the PM8150 divide-by-16 input");
	channel=qcom_adc_find_channel(&adc,0x99);
	check(channel&&channel->prescale==1U,
		"parse the PM8150 charger SBU input");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	adc_test_env_destroy(env);

	if(!(env=adc_test_env_alloc("adc-parse-rev2",&adc5_rev2_variant,false)))return ENOMEM;
	if((node1=adc_test_add_channel(env,2,0x02))<0||
		(node2=adc_test_add_channel(env,6,0x06))<0||
		(node3=adc_test_add_channel(env,0x4c,0x4c))<0)goto out;
	dev.of=(of_node){.fdt=&env->tree,.node=env->adc};
	adc.dev=&dev,adc.variant=&adc5_rev2_variant;
	r=qcom_adc_parse_channels(&adc);
	channel=qcom_adc_find_channel(&adc,0x02);
	check(r==0&&adc.channel_count==3&&channel&&
		channel->scale==QCOM_ADC_SCALE_VOLTAGE,
		"parse the PM8998 rev2 reference channel");
	channel=qcom_adc_find_channel(&adc,0x06);
	check(channel&&channel->scale==QCOM_ADC_SCALE_DIE_TEMP,
		"parse the PM8998 rev2 die temperature");
	channel=qcom_adc_find_channel(&adc,0x4c);
	check(channel&&channel->scale==QCOM_ADC_SCALE_THERM_100K,
		"parse the PM8998 rev2 thermistor");
	free(adc.channel),adc.channel=NULL,adc.channel_count=0;
	adc_test_env_destroy(env);

	if(!(env=adc_test_env_alloc("adc-parse7",&adc7_variant,false)))return ENOMEM;
	if((node1=adc_test_add_channel(env,0x503,0x503))<0||
		(node2=adc_test_add_channel(env,0x508,0x508))<0||
		(node3=adc_test_add_channel(env,0x544,0x544))<0||
		(node4=adc_test_add_channel(env,0x58e,0x58e))<0||
		(node5=adc_test_add_channel(env,0x58f,0x58f))<0)goto out;
	dev.of=(of_node){.fdt=&env->tree,.node=env->adc};
	adc.dev=&dev,adc.variant=&adc7_variant;
	r=qcom_adc_parse_channels(&adc);
	channel=qcom_adc_find_channel(&adc,0x503);
	check(r==0&&adc.channel_count==5&&channel&&channel->sid==5U&&
		channel->channel==0x03U&&channel->scale==QCOM_ADC_SCALE_DIE_TEMP_ADC7,
		"retain the PMK8350 SID on the die temperature channel");
	channel=qcom_adc_find_channel(&adc,0x508);
	check(channel&&channel->scale==QCOM_ADC_SCALE_MILLIVOLT,
		"parse the ADC7 millivolt channel");
	channel=qcom_adc_find_channel(&adc,0x544);
	check(channel&&channel->scale==QCOM_ADC_SCALE_THERM_100K_ADC7,
		"parse the ADC7 100k thermistor channel");
	channel=qcom_adc_find_channel(&adc,0x58e);
	check(channel&&channel->prescale==1U,
		"parse the ADC7 VPH_PWR divider");
	channel=qcom_adc_find_channel(&adc,0x58f);
	check(channel&&channel->prescale==3U,
		"parse the ADC7 VBAT_SNS divider");
	r=failed?EIO:0;
out:
	free(adc.channel);
	adc_test_env_destroy(env);
	log_info("Qualcomm PMIC ADC channel parsing: %u passed, %u failed",passed,failed);
	return r;
}

static int adc_test_scaling(void){
	qcom_spmi_adc adc={0};
	qcom_adc_channel*properties;
	enum sensor_type type;
	int value,r=EIO;
	unsigned count=5;
	reset_checks();
	if(!(adc.channel=properties=zalloc(sizeof(*properties)*count)))return ENOMEM;
	adc.variant=&adc5_variant;
	adc.channel_count=count;
	properties[0]=(qcom_adc_channel){
		.virtual_channel=0x83,.prescale=0,
		.raw_max=ADC7_RATIO_MAX,
		.scale=QCOM_ADC_SCALE_VOLTAGE,
	};
	properties[1]=(qcom_adc_channel){
		.virtual_channel=0x84,.prescale=1,
		.scale=QCOM_ADC_SCALE_VOLTAGE,
	};
	properties[2]=(qcom_adc_channel){
		.virtual_channel=0x06,.scale=QCOM_ADC_SCALE_DIE_TEMP,
	};
	properties[3]=(qcom_adc_channel){
		.virtual_channel=0x17,.prescale=10,
		.full_scale_cur=ADC5_GEN4_CURRENT_FULL_SCALE,
		.scale=QCOM_ADC_SCALE_CURRENT,
	};
	properties[4]=(qcom_adc_channel){
		.virtual_channel=0x08,.scale=QCOM_ADC_SCALE_MILLIVOLT,
	};
	check(qcom_adc_scale_result(&adc,&properties[0],ADC5_FULL_SCALE,&value)==0&&
		value==1875000,"scale the full-scale ADC5 reference to 1.875V");
	check(qcom_adc_scale_result(&adc,&properties[1],ADC5_FULL_SCALE,&value)==0&&
		value==5625000,"apply the 1:3 prescale to the processed voltage");
	check(qcom_adc_scale_result(&adc,&properties[2],ADC5_FULL_SCALE,&value)==0&&
		value==664350,"scale the PMIC die temperature");
	check(qcom_adc_scale_result(&adc,&properties[3],0x1000,&value)==0&&
		value==1200000,"scale the signed gen4 current to microamperes");
	check(qcom_adc_scale_result(&adc,&properties[3],0xf000,&value)==0&&
		value==-1200000,"retain the sign of a negative current sample");
	check(qcom_adc_scale_result(&adc,&properties[4],ADC5_FULL_SCALE,&value)==0&&
		value==1875000,"normalize the ADC7 millivolt channel to microvolts");
	check(qcom_adc_get_type(&adc,0x17,&type)==0&&
		type==SENSOR_TYPE_CURRENT,"report current channels as ADC current");
	check(qcom_adc_get_type(&adc,0x06,&type)==0&&
		type==SENSOR_TYPE_TEMPERATURE,"report die temperature as temperature");
	check(qcom_adc_get_type(&adc,0x08,&type)==0&&
		type==SENSOR_TYPE_VOLTAGE,"report the millivolt channel as voltage");
	adc.variant=&adc5_rev2_variant;
	check(qcom_adc_scale_result(&adc,&properties[0],ADC5_REV2_FULL_SCALE,&value)==0&&
		value==1875000,"scale the rev2 full-scale reference to 1.875V");
	adc.variant=&adc7_variant;
	properties[0].scale=QCOM_ADC_SCALE_THERM_100K_ADC7;
	check(qcom_adc_scale_result(&adc,&properties[0],ADC7_RATIO_MAX,&value)==EINVAL,
		"reject an ADC7 thermistor sample at the ratio limit");
	check(qcom_adc_scale_result(&adc,&properties[0],0x2000,&value)==0&&
		value==25600,"scale the ADC7 100k thermistor at 100k");
	properties[0].scale=QCOM_ADC_SCALE_DIE_TEMP_ADC7;
	check(qcom_adc_scale_result(&adc,&properties[0],ADC5_FULL_SCALE,&value)==0&&
		value==160000,"scale the ADC7 die temperature at full scale");
	r=failed?EIO:0;
	free(properties);
	log_info("Qualcomm PMIC ADC scaling: %u passed, %u failed",passed,failed);
	return r;
}

static int adc_test_probe(void){
	static const driver fixture_driver={.id="adc-native-fixture",.name="ADC native fixture",.type=DRIVER_GENERIC};
	adc_test_env*env=NULL;
	adc_test_sim sim={.base=ADC_TEST_BASE,.eoc=true};
	qcom_spmi_adc*adc=NULL;
	adc_test_env*defer_env=NULL;
	qcom_spmi_adc*defer_adc=NULL;
	device dev={0},defer_dev={0};
	struct sensor_channel*handle=NULL;
	bool device_registered=false;
	of_phandle_args args={.args_count=1};
	unsigned int native_index;
	int64_t micro;
	int node,r=EIO;
	reset_checks();
	if(!(env=adc_test_env_alloc("adc-probe",&adc5_variant,false)))return ENOMEM;
	if((node=adc_test_add_channel(env,0x83,0x83))<0)goto out;
	if(adc_test_set_prescale(env,node,1,3))goto out;
	if(fdt_setprop_string(env->tree,node,"label","vph-power"))goto out;
	if(adc_test_add_channel(env,0x06,0x06)<0)goto out;
	if(!(adc=zalloc(sizeof(*adc))))goto out;
	sim.active=true,adc_active_sim=&sim;
	adc->dev=&dev,dev.data=adc,dev.of=(of_node){.fdt=&env->tree,.node=env->adc};
	dev.of.match=&env->match;
	dev.driver=&fixture_driver;
	snprintf(dev.id,sizeof(dev.id),"adc-probe");
	if((r=device_register(drv_system,&dev))!=0)goto out;
	device_registered=true;
	sim.data=ADC5_FULL_SCALE;
	r=qcom_adc_probe(&dev);
	check(r==0&&adc->sensor.core&&!adc->irq_registered&&
		adc->channel_count==2,"probe a polled ADC5 provider");
	if(r)goto out;
	args.args[0]=0x83;
	r=adc->sensor.ops->of_xlate(&adc->sensor,&args,&native_index);
	check(!r&&adc->sensor.channels[native_index].type==SENSOR_TYPE_VOLTAGE&&
		adc->sensor.channels[native_index].index==0x83&&
		adc->sensor.channels[native_index].label&&
		!strcmp(adc->sensor.channels[native_index].label,"vph-power"),
		"publish the labeled voltage channel with its DT index");
	check(!r&&!adc->sensor.ops->read(&adc->sensor,native_index,&micro)&&micro==5625000,
		"publish the processed voltage in microvolts");
	args.node=dev.of;
	handle=sensor_channel_get_args(&dev,&args);
	check(handle&&sensor_channel_read(handle,&micro)==0&&micro==5625000,
		"resolve and read a sparse native channel through the consumer API");
	args.args[0]=0x06;
	r=adc->sensor.ops->of_xlate(&adc->sensor,&args,&native_index);
	check(!r&&adc->sensor.channels[native_index].type==SENSOR_TYPE_TEMPERATURE&&
		adc->sensor.channels[native_index].index==0x06,
		"publish the temperature channel with its DT index");
	sim.data=0;
	check(!r&&!adc->sensor.ops->read(&adc->sensor,native_index,&micro)&&micro==-273150000,
		"publish negative temperatures in microdegrees Celsius");
	sim.data=ADC5_FULL_SCALE;
	args.args[0]=0x70;
	check(adc->sensor.ops->of_xlate(&adc->sensor,&args,&native_index)==ENOENT,
		"reject a DT channel not configured on the provider");
	args.args[0]=0x83;
	r=adc->sensor.ops->of_xlate(&adc->sensor,&args,&native_index);
	sim.fault=true;
	check(!r&&adc->sensor.ops->read(&adc->sensor,native_index,&micro)==EIO,
		"fail a conversion that reports a hardware fault");
	sim.fault=false,sim.data=ADC5_DATA_INVALID;
	check(!r&&adc->sensor.ops->read(&adc->sensor,native_index,&micro)==EINVAL,
		"reject an invalid conversion sample");
	sim.data=ADC5_FULL_SCALE;
	check(qcom_adc_remove(&dev)==0&&!adc->sensor.core&&!adc->channel&&
		adc->channel_count==0,"remove the ADC5 provider and channels");
	check(handle&&sensor_channel_read(handle,&micro)==ENODEV,
		"revoke an acquired native ADC channel on removal");
	sensor_channel_put(handle);handle=NULL;
	if(device_registered){(void)device_unregister(&dev);device_bus_flush();device_registered=false;}
	adc_active_sim=NULL;
	adc_test_env_destroy(env);
	env=NULL;

	if(!(defer_env=adc_test_env_alloc("adc-probe-defer",&adc5_variant,true)))goto out;
	if(adc_test_add_channel(defer_env,0x83,0x83)<0)goto out;
	if(!(defer_adc=zalloc(sizeof(*defer_adc))))goto out;
	sim.active=true,sim.fault=false,sim.data=ADC5_FULL_SCALE;
	adc_active_sim=&sim;
	defer_adc->dev=&defer_dev;
	defer_dev.data=defer_adc;
	defer_dev.of=(of_node){.fdt=&defer_env->tree,.node=defer_env->adc};
	defer_dev.of.match=&defer_env->match;
	snprintf(defer_dev.id,sizeof(defer_dev.id),"adc-probe-defer");
	{
		fdt32_t interrupts[3]={cpu_to_fdt32(0),cpu_to_fdt32(0x31),
			cpu_to_fdt32(1)};
		if(fdt_setprop(defer_env->tree,defer_env->adc,"interrupts",
			interrupts,sizeof(interrupts)))goto out;
	}
	check(qcom_adc_probe(&defer_dev)==EPROBE_DEFER&&!defer_adc->sensor.core&&
		!defer_adc->channel,"defer when an EOC interrupt is not ready");
	r=failed?EIO:0;
out:
	sensor_channel_put(handle);
	adc_active_sim=NULL;
	if(adc&&adc->sensor.core)(void)qcom_adc_remove(&dev);
	else if(adc)free(adc->channel);
	if(device_registered){(void)device_unregister(&dev);device_bus_flush();}
	free(adc);
	if(defer_adc&&defer_adc->sensor.core)(void)qcom_adc_remove(&defer_dev);
	else if(defer_adc)free(defer_adc->channel);
	free(defer_adc);
	adc_test_env_destroy(env);
	adc_test_env_destroy(defer_env);
	log_info("Qualcomm PMIC ADC probe: %u passed, %u failed",passed,failed);
	return r;
}

static int qcom_pmic_adc_test(void){
	int r;
	if((r=adc_test_tables()))return r;
	if((r=adc_test_parse()))return r;
	if((r=adc_test_scaling()))return r;
	return adc_test_probe();
}

REGISTER_DRIVER_SELFTEST(
	qcom_pmic_adc,"qcom-pmic-adc",
	"Qualcomm PMIC ADC5/rev2/ADC7 channels, scaling and probe",
	qcom_pmic_adc_test,SELFTEST_DEFAULT
);
