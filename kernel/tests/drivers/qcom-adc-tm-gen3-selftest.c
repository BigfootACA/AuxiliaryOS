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
#include<kernel/core/irq.h>
#include"../../drivers/thermal/qcom-spmi-adc-tm/qcom-spmi-adc-tm.h"
#include"../../drivers/thermal/core/thermal-core.h"

#define TM_HS                  0x45U
#define TM_STATUS1             0x46U
#define TM_TM_HIGH_STS         0x48U
#define TM_TM_LOW_STS          0x49U
#define TM_TM_HIGH_STS_CLR     0x4cU
#define TM_TM_LOW_STS_CLR      0x4dU
#define TM_CONV_ERR_CLR        0x4eU
#define TM_SID                 0x4fU
#define TM_TIMER_SEL           0x51U
#define TM_PERPH_CH            0x50U
#define TM_CONV_REQ            0xe5U
#define TM_CONV_REQ_REQ        BIT(0)

typedef struct tm_sim{
	uint8_t regs[2][0x100];
	uint8_t hs[2];
	uint8_t request[2];
	unsigned locks;
	unsigned depth;
	unsigned events;
	unsigned notifications;
	unsigned notified_channel;
	unsigned fail_offset;
	unsigned shared_irqs;
	unsigned expected_sdam;
	completion notified;
	mutex lock;
	bool threaded;
	bool notify_masked;
	bool notify_locked;
	struct{
		unsigned sdam,offset,length,depth;
		uint8_t bytes[2];
	}event[32];
	unsigned scaled_channel;
	int temperature;
}tm_sim;

static unsigned passed,failed;
static bool tm_line_enabled[2];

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
	if(offset==sim->fail_offset)return EIO;
	if(sim->events<ARRAY_SIZE(sim->event)){
		unsigned n=sim->events++;
		sim->event[n].sdam=sdam,sim->event[n].offset=offset;
		sim->event[n].length=(unsigned)length,sim->event[n].depth=sim->depth;
		memcpy(sim->event[n].bytes,in,MIN(length,sizeof(sim->event[n].bytes)));
	}
	memcpy(sim->regs[sdam]+offset,in,length);
	if(offset==TM_CONV_REQ&&length==1&&(in[0]&TM_CONV_REQ_REQ)){
		if(sim->regs[sdam][TM_PERPH_CH]==0){
			sim->regs[sdam][TM_TM_HIGH_STS]&=(uint8_t)~sim->regs[sdam][TM_TM_HIGH_STS_CLR];
			sim->regs[sdam][TM_TM_LOW_STS]&=(uint8_t)~sim->regs[sdam][TM_TM_LOW_STS_CLR];
			sim->regs[sdam][TM_STATUS1]&=(uint8_t)~(sim->regs[sdam][TM_CONV_ERR_CLR]<<7);
		}
		sim->request[sdam]=0;
	}
	return 0;
}

static int tm_lock(void*ctx){
	int r=mutex_lock(&((tm_sim*)ctx)->lock);
	if(r)return r;
	((tm_sim*)ctx)->locks++;
	((tm_sim*)ctx)->depth++;
	return 0;
}

static void tm_unlock(void*ctx){
	((tm_sim*)ctx)->depth--;
	mutex_unlock(&((tm_sim*)ctx)->lock);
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

static void tm_notify(void*ctx,unsigned channel){
	tm_sim*sim=ctx;
	sim->notifications++;
	sim->notified_channel=channel;
	sim->notify_locked|=sim->depth!=0;
	if(sim->threaded)
		sim->notify_masked=!__atomic_load_n(&tm_line_enabled[sim->expected_sdam],__ATOMIC_ACQUIRE);
	complete(&sim->notified);
}

static bool tm_clear_sequence(tm_sim*sim,unsigned sdam,unsigned offset,uint8_t high,uint8_t low){
	if(sim->events!=3)return false;
	for(unsigned i=0;i<3;i++)if(sim->event[i].sdam!=sdam||sim->event[i].depth!=1)return false;
	return sim->event[0].offset==offset&&
		sim->event[0].length==(offset==TM_CONV_ERR_CLR?1U:2U)&&
		sim->event[0].bytes[0]==high&&
		(offset==TM_CONV_ERR_CLR||sim->event[0].bytes[1]==low)&&
		sim->event[1].offset==TM_PERPH_CH&&sim->event[1].length==1&&
		sim->event[1].bytes[0]==0&&sim->event[2].offset==TM_CONV_REQ&&
		sim->event[2].length==1&&sim->event[2].bytes[0]==TM_CONV_REQ_REQ&&
		sim->depth==0&&!sim->notify_locked;
}

static void test_threshold_irqs(void*tm,tm_sim*sim){
	qcom_pmic_adc_tm_test_set_notify(tm,tm_notify,sim);
	check(!qcom_pmic_adc_tm_set_trips(tm,0x100,0,INT_MAX),
		"enable only the high-voltage threshold");
	sim->events=0;
	sim->regs[0][TM_TM_HIGH_STS]=BIT(1);
	check(qcom_pmic_adc_tm_irq(tm,0)==1&&sim->notifications==1&&
		sim->notified_channel==0x100&&
		tm_clear_sequence(sim,0,TM_TM_HIGH_STS_CLR,BIT(1),0),
		"HIGH status notifies the enabled high threshold after the locked clear request");
	sim->events=0;
	sim->regs[0][TM_TM_LOW_STS]=BIT(1);
	check(!qcom_pmic_adc_tm_irq(tm,0)&&sim->notifications==1&&
		tm_clear_sequence(sim,0,TM_TM_HIGH_STS_CLR,0,BIT(1)),
		"LOW status clears without notifying a disabled low threshold");
	check(!qcom_pmic_adc_tm_set_trips(tm,0x100,INT_MIN,85000),
		"enable only the low-voltage threshold");
	sim->events=0;
	sim->regs[0][TM_TM_HIGH_STS]=BIT(1);
	check(!qcom_pmic_adc_tm_irq(tm,0)&&sim->notifications==1&&
		tm_clear_sequence(sim,0,TM_TM_HIGH_STS_CLR,BIT(1),0),
		"HIGH status clears without notifying a disabled high threshold");
	sim->events=0;
	sim->regs[0][TM_TM_LOW_STS]=BIT(1);
	check(qcom_pmic_adc_tm_irq(tm,0)==1&&sim->notifications==2&&
		sim->notified_channel==0x100&&
		tm_clear_sequence(sim,0,TM_TM_HIGH_STS_CLR,0,BIT(1)),
		"LOW status notifies the enabled low threshold after the locked clear request");
	check(!qcom_pmic_adc_tm_set_trips(tm,0x107,INT_MIN,70000),
		"enable a threshold on the second SDAM");
	sim->events=0;
	sim->regs[1][TM_TM_LOW_STS]=BIT(0);
	check(qcom_pmic_adc_tm_irq(tm,1)==1&&sim->notifications==3&&
		sim->notified_channel==0x107&&
		tm_clear_sequence(sim,1,TM_TM_HIGH_STS_CLR,0,BIT(0)),
		"a second-SDAM threshold calls only its own channel and clears that SDAM");
	sim->events=0;
	sim->regs[1][TM_STATUS1]=BIT(7);
	check(qcom_pmic_adc_tm_irq(tm,1)==1&&sim->notifications==3&&
		tm_clear_sequence(sim,1,TM_CONV_ERR_CLR,BIT(0),0),
		"conversion faults complete the status-clear request without a threshold callback");
	sim->events=0;
	sim->fail_offset=TM_PERPH_CH;
	sim->regs[0][TM_TM_LOW_STS]=BIT(1);
	check(!qcom_pmic_adc_tm_irq(tm,0)&&sim->notifications==3&&
		sim->events==1&&sim->depth==0,
		"a failed peripheral-channel write stops the request and suppresses notification");
	sim->fail_offset=0;
	sim->regs[0][TM_TM_LOW_STS]=0;
}

static void tm_irq_enable(irq_data*data){
	if(data->hwirq<2)__atomic_store_n(&tm_line_enabled[data->hwirq],true,__ATOMIC_RELEASE);
}

static void tm_irq_disable(irq_data*data){
	if(data->hwirq<2)__atomic_store_n(&tm_line_enabled[data->hwirq],false,__ATOMIC_RELEASE);
}

static bool tm_shared_irq(unsigned irq,void*data){
	(void)irq;
	((tm_sim*)data)->shared_irqs++;
	return true;
}

static bool tm_raise(irq_domain*domain,unsigned line){
	uintn_t flags=irq_save();
	bool handled=irq_dispatch_domain(domain,line,0);
	irq_restore(flags);
	return handled;
}

static void test_threaded_irqs(device*provider,tm_sim*sim,qcom_pmic_adc_tm_channel*channels){
	static irq_chip chip={.name="adc-tm-test",.enable=tm_irq_enable,.disable=tm_irq_disable};
	irq_domain*domain=irq_domain_create("adc-tm-test",NULL,-1,2,&chip,NULL,NULL,NULL,0);
	qcom_pmic_adc_tm_ops ops=tm_ops;
	void*tm=NULL;
	bool shared=false;
	int r;
	check(domain!=NULL,"create a domain for the real TM threaded interrupt path");
	if(!domain)return;
	ops.ctx=sim;
	for(unsigned i=0;i<2;i++)
		if(irq_domain_create_mapping(domain,i,IRQ_TYPE_LEVEL_HIGH,&ops.irq_sdam[i]))goto out;
	if(irq_register(ops.irq_sdam[0],tm_shared_irq,sim,"adc-tm-shared"))goto out;
	shared=true;
	tm=qcom_pmic_adc_tm_register(provider,&ops,channels,8);
	check(tm!=NULL,"register TM threads alongside an existing ADC interrupt handler");
	if(!tm)goto out;
	sim->notifications=0,sim->threaded=true,sim->shared_irqs=0;
	qcom_pmic_adc_tm_test_set_notify(tm,tm_notify,sim);
	check(!qcom_pmic_adc_tm_set_trips(tm,0x100,INT_MIN,85000)&&
		!qcom_pmic_adc_tm_set_trips(tm,0x107,0,INT_MAX),
		"configure opposite voltage thresholds on the two SDAMs");
	sim->events=0,sim->expected_sdam=0;
	completion_reinit(&sim->notified);
	sim->regs[0][TM_TM_LOW_STS]=BIT(1);
	check(tm_raise(domain,0),"a shared interrupt wakes the low-threshold thread");
	r=selftest_wait_completion(&sim->notified);
	check(!r&&sim->notifications==1&&sim->notified_channel==0x100&&sim->notify_masked&&
		tm_clear_sequence(sim,0,TM_TM_HIGH_STS_CLR,0,BIT(1)),
		"the real low-threshold thread clears the request before its channel callback");
	sim->events=0,sim->expected_sdam=1;
	completion_reinit(&sim->notified);
	sim->regs[1][TM_TM_HIGH_STS]=BIT(0);
	check(tm_raise(domain,1),"a second-SDAM interrupt wakes the high-threshold thread");
	r=selftest_wait_completion(&sim->notified);
	check(!r&&sim->notifications==2&&sim->notified_channel==0x107&&sim->notify_masked&&
		tm_clear_sequence(sim,1,TM_TM_HIGH_STS_CLR,BIT(0),0),
		"the real high-threshold thread clears the request before its channel callback");
	completion_reinit(&sim->notified);
	check(tm_raise(domain,0)&&wait_for_completion_timeout(&sim->notified,20)==ETIMEDOUT&&
		sim->notifications==2&&sim->shared_irqs==2,
		"an ADC-only shared interrupt does not wake the TM thread");
out:
	if(tm)check(!qcom_pmic_adc_tm_remove(tm),"drain both TM threads on removal");
	sim->threaded=false;
	if(shared)(void)irq_unregister_handler(ops.irq_sdam[0],tm_shared_irq,sim);
	(void)irq_domain_dispose_mappings(domain);
	(void)irq_domain_remove(domain);
}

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
	mutex_init(&sim->lock,"adc-tm-test");
	completion_init(&sim->notified,"adc-tm-test");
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
	check(sensor!=NULL,"expose TM channels through the thermal provider");
	if(sensor){
		check(thermal_sensor_get_temp(sensor,&temperature)==0&&
			temperature==42500&&sim->scaled_channel==0x100U,
			"read the configured ADC channel through TM");
		thermal_sensor_put(sensor);
	}
	if(!fdt_setprop_u32(tree,consumer_node,"thermal-sensors",1)&&
		!fdt_appendprop_u32(tree,consumer_node,"thermal-sensors",0x300)){
		sensor=thermal_sensor_get(&consumer,NULL);
		check(!sensor,"the TM provider claims only the channels it monitors");
		if(sensor)thermal_sensor_put(sensor);
	}else check(false,"point the consumer at a channel the TM does not monitor");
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
	test_threshold_irqs(tm,sim);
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
	if(tm){
		check(!qcom_pmic_adc_tm_remove(tm),"remove the IIO-only provider before IRQ fixtures");
		tm=NULL;
	}
	test_threaded_irqs(&provider,sim,channels);
	r=failed?EIO:0;
out:
	if(tm)qcom_pmic_adc_tm_remove(tm);
	free(sim);
	thermal_tree_release(tree);
	free(tree);
	log_info("Qualcomm PMIC ADC-TM gen3: %u passed, %u failed",passed,failed);
	return r;
}

REGISTER_DRIVER_SELFTEST(
	qcom_adc_tm_gen3,"qcom-adc-tm-gen3",
	"Qualcomm PMIC ADC5 gen3 shared-SDAM thermal monitor",
	qcom_adc_tm_gen3_test,SELFTEST_DEFAULT
);
