// SPDX-License-Identifier: LGPL-3.0-or-later
#include<kernel/soc/qcom/pmic-adc.h>
#undef TAG
#define TAG "qcom-adc-tm-gen3-test"
#include<kernel/core/log.h>
#include<kernel/core/driver.h>
#include<kernel/tests/selftest.h>
#include<kernel/sensors/thermal.h>
#include<errno.h>
#include<limits.h>
#include<stdio.h>
#include<string.h>
#include<stdlib.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>

#define TM_HS                  0x45U
#define TM_STATUS1             0x46U
#define TM_TM_HIGH_STS         0x48U
#define TM_TM_LOW_STS          0x49U
#define TM_TM_HIGH_STS_CLR     0x4cU
#define TM_TM_LOW_STS_CLR      0x4dU
#define TM_CONV_ERR_CLR        0x4eU
#define TM_SID                 0x4fU
#define TM_TIMER_SEL           0x51U
#define TM_CONV_REQ            0xe5U
#define TM_CONV_REQ_REQ        BIT(0)

typedef struct tm_sim{
	uint8_t regs[2][0x100];
	uint8_t hs[2];
	uint8_t request[2];
	unsigned locks;
	unsigned scaled_channel;
	int temperature;
}tm_sim;

static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static void reset_checks(void){
	passed=failed=0;
}

static int tm_read(void*ctx,unsigned sdam,unsigned offset,void*data,size_t length){
	tm_sim*sim=ctx;
	uint8_t*out=data;
	if(!sim||sdam>=2U||offset+length>sizeof(sim->regs[0]))return ERANGE;
	if(offset==TM_HS&&length==1){
		out[0]=sim->hs[sdam];
		return 0;
	}
	if(offset==TM_CONV_REQ&&length==1){
		out[0]=sim->request[sdam];
		return 0;
	}
	memcpy(out,sim->regs[sdam]+offset,length);
	return 0;
}

static int tm_write(void*ctx,unsigned sdam,unsigned offset,const void*data,size_t length){
	tm_sim*sim=ctx;
	const uint8_t*in=data;
	if(!sim||sdam>=2U||offset+length>sizeof(sim->regs[0]))return ERANGE;
	memcpy(sim->regs[sdam]+offset,in,length);
	if(offset==TM_CONV_REQ&&length==1&&(in[0]&TM_CONV_REQ_REQ))
		sim->request[sdam]=0;
	return 0;
}

static int tm_lock(void*ctx){
	((tm_sim*)ctx)->locks++;
	return 0;
}

static void tm_unlock(void*ctx){
	(void)ctx;
}

static int tm_read_processed(void*ctx,unsigned virtual_channel,int*value){
	tm_sim*sim=ctx;
	sim->scaled_channel=virtual_channel;
	*value=sim->temperature;
	return 0;
}

static const qcom_pmic_adc_tm_ops tm_ops={
	.read=tm_read,.write=tm_write,.lock=tm_lock,.unlock=tm_unlock,
	.read_processed=tm_read_processed,.sdam_count=2,
};

static int qcom_adc_tm_gen3_test(void){
	fdt tree=zalloc(4096);
	tm_sim*sim=zalloc(sizeof(*sim));
	device provider={0},consumer={0};
	qcom_pmic_adc_tm_channel channels[8]={0};
	qcom_pmic_adc_tm_channel too_many[16]={0};
	qcom_pmic_adc_tm_ops ops=tm_ops;
	thermal_sensor*sensor;
	int provider_node,consumer_node,temperature;
	uint16_t code;
	void*tm=NULL;
	int r=EIO;
	reset_checks();
	check(qcom_adc_tm_temp_res_scale(25600,0xffffU)==32767U,
		"scale gen4 TM thresholds with the gen4 raw range");
	if(!tree||!sim)goto out;
	if(fdt_create_empty_tree(tree,4096)||
		(provider_node=fdt_add_subnode(tree,0,"adc"))<0||
		(consumer_node=fdt_add_subnode(tree,0,"thermal-zone"))<0)goto out;
	if(fdt_setprop_u32(tree,provider_node,"phandle",1)||
		fdt_setprop_u32(tree,provider_node,"#thermal-sensor-cells",1)||
		fdt_setprop_u32(tree,consumer_node,"thermal-sensors",1))goto out;
	if(fdt_appendprop_u32(tree,consumer_node,"thermal-sensors",0x100))goto out;
	snprintf(provider.id,sizeof(provider.id),"adc-tm-gen3-test");
	provider.of=(of_node){.fdt=&tree,.node=provider_node};
	consumer.of=(of_node){.fdt=&tree,.node=consumer_node};
	ops.ctx=sim;
	for(unsigned i=0;i<8;i++)channels[i]=(qcom_pmic_adc_tm_channel){
		.virtual_channel=0x100U+i,.sid=(uint8_t)(i/4U),
		.channel=(uint8_t)(0x44U+i),.calibration=2,
		.decimation=1,.average=3,.settle=2,
	};
	sim->hs[0]=sim->hs[1]=BIT(0);
	sim->temperature=42500;
	tm=qcom_pmic_adc_tm_register(&provider,&ops,channels,8);
	check(tm!=NULL,"register gen3 TM channels spanning two SDAMs");
	ops.sdam_count=0;
	sensor=thermal_sensor_get(&consumer,NULL);
	check(sensor&&sensor->channel==0x100U,
		"expose TM channels through the thermal provider");
	if(sensor){
		check(thermal_sensor_get_temp(sensor,&temperature)==0&&
			temperature==42500&&sim->scaled_channel==0x100U,
			"read the configured ADC channel through TM");
		thermal_sensor_put(sensor);
	}
	sim->regs[0][TM_SID+3]=0xffU;
	check(qcom_pmic_adc_tm_set_trips(tm,0x100,-5000,85000)==0,
		"program a low and high temperature trip");
	code=qcom_adc_tm5_gen2_temp_res_scale(85000);
	check(sim->regs[0][TM_SID+0]==0U&&sim->regs[0][TM_SID+1]==(BIT(7)|1U)&&
		sim->regs[0][TM_SID+2]==4U&&sim->regs[0][TM_SID+3]==0xe7U&&
		sim->regs[0][TM_SID+7]==3U&&
		sim->regs[0][TM_SID+8]==(uint8_t)code&&
		sim->regs[0][TM_SID+9]==(uint8_t)(code>>8)&&
		sim->request[0]==0U,"configure the TM slot, timer and thresholds");
	code=qcom_adc_tm5_gen2_temp_res_scale(-5000);
	check(sim->regs[0][TM_SID+10]==(uint8_t)code&&
		sim->regs[0][TM_SID+11]==(uint8_t)(code>>8),
		"encode the low temperature as the high-voltage threshold");
	sim->regs[0][TM_TM_HIGH_STS]=BIT(1);
	check(qcom_pmic_adc_tm_irq(tm,0)==1&&
		sim->regs[0][TM_TM_HIGH_STS_CLR]==BIT(1),
		"retain the caller's transport data and dispatch a temperature event");
	sim->regs[0][TM_TM_HIGH_STS]=0;
	check(qcom_pmic_adc_tm_irq(tm,0)==0,
		"ignore an interrupt without pending TM status");
	sim->regs[0][TM_TM_HIGH_STS]=BIT(2);
	check(qcom_pmic_adc_tm_irq(tm,0)==0,
		"ignore a threshold event for an unconfigured slot");
	sim->regs[0][TM_TM_HIGH_STS]=0;
	sim->regs[0][TM_STATUS1]=BIT(7);
	check(qcom_pmic_adc_tm_irq(tm,0)==1&&
		sim->regs[0][TM_CONV_ERR_CLR]==BIT(0),
		"clear a shared-SDAM conversion fault");
	sim->regs[0][TM_STATUS1]=0;
	check(qcom_pmic_adc_tm_set_trips(tm,0x107,-20000,70000)==0,
		"program the first slot on the second SDAM");
	code=qcom_adc_tm5_gen2_temp_res_scale(70000);
	check(sim->regs[1][TM_SID+1]==(BIT(7)|0U)&&
		sim->regs[1][TM_SID+8]==(uint8_t)code&&
		sim->regs[1][TM_SID+9]==(uint8_t)(code>>8),
		"write the second-SDAM slot without touching the first SDAM");
	sim->regs[1][TM_TM_LOW_STS]=BIT(0);
	check(qcom_pmic_adc_tm_irq(tm,1)==1&&
		sim->regs[1][TM_TM_LOW_STS_CLR]==BIT(0),
		"dispatch a second-SDAM threshold event");
	sim->regs[0][TM_TIMER_SEL]=0;
	sim->regs[0][TM_SID+7]=0xffU;
	check(qcom_pmic_adc_tm_set_trips(tm,0x100,INT_MAX,INT_MAX)==0&&
		sim->regs[0][TM_TIMER_SEL]!=0U&&sim->request[0]==0U&&
		(sim->regs[0][TM_SID+7]&3U)==2U&&
		sim->regs[0][TM_SID+1]==(BIT(7)|1U),
		"configure a channel when only the low bound is unset");
	code=qcom_adc_tm5_gen2_temp_res_scale(INT_MAX);
	check(sim->regs[0][TM_SID+10]==(uint8_t)code&&
		sim->regs[0][TM_SID+11]==(uint8_t)(code>>8),
		"encode the unset low bound as the high threshold");
	check(qcom_pmic_adc_tm_set_trips(tm,0x100,INT_MIN,90000)==0&&
		(sim->regs[0][TM_SID+7]&3U)==1U&&
		sim->regs[0][TM_SID+1]==(BIT(7)|1U),
		"leave the low temperature threshold disabled at INT_MIN");
	check(qcom_pmic_adc_tm_set_trips(tm,0x100,INT_MIN,INT_MAX)==0&&
		sim->regs[0][TM_TIMER_SEL]==4U&&
		(sim->regs[0][TM_SID+7]&3U)==0U&&
		sim->regs[0][TM_SID+1]==(BIT(7)|1U),
		"configure a channel with both bounds unset");
	sim->regs[0][TM_TM_HIGH_STS]=BIT(1);
	check(qcom_pmic_adc_tm_irq(tm,0)==0,
		"suppress notifications from a disabled TM slot");
	check(qcom_pmic_adc_tm_get_temp(NULL,0x100,&temperature)==ENODEV,
		"reject a missing TM provider");
	check(qcom_pmic_adc_tm_remove(tm)==0,"remove the gen3 TM provider");
	tm=NULL;
	ops.sdam_count=2;
	tm=qcom_pmic_adc_tm_register(&provider,&ops,too_many,16);
	check(tm==NULL&&errno==EINVAL,
		"reject more TM channels than the SDAM slots allow");
	for(unsigned i=0;i<16;i++){
		too_many[i].virtual_channel=0x200U+i;
		too_many[i].read_only=true;
	}
	tm=qcom_pmic_adc_tm_register(&provider,&ops,too_many,16);
	check(tm!=NULL,"IIO-only channels do not consume hardware TM slots");
	if(tm){
		unsigned locks=sim->locks;
		check(!qcom_pmic_adc_tm_set_trips(tm,0x200,INT_MIN,85000)&&
			sim->locks==locks,"IIO-only thermal trips do not program the SDAM");
		check(!qcom_pmic_adc_tm_get_temp(tm,0x200,&temperature)&&
			temperature==42500&&sim->scaled_channel==0x200,
			"IIO-only thermal reads still use the ADC channel");
	}
	r=failed?EIO:0;
out:
	if(tm)qcom_pmic_adc_tm_remove(tm);
	free(sim);
	free(tree);
	log_info("Qualcomm PMIC ADC-TM gen3: %u passed, %u failed",passed,failed);
	return r;
}

REGISTER_DRIVER_SELFTEST(
	qcom_adc_tm_gen3,"qcom-adc-tm-gen3",
	"Qualcomm PMIC ADC5 gen3 shared-SDAM thermal monitor",
	qcom_adc_tm_gen3_test,SELFTEST_DEFAULT
);
