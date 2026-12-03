// SPDX-License-Identifier: LGPL-3.0-or-later
#include"../../drivers/sensors/adc/qcom-spmi-adc/qcom-spmi-adc.h"
#undef TAG
#define TAG "qcom-adc-gen3-test"
#include"qcom-pmic-fixture.h"
#include<kernel/tests/selftest.h>
#include<kernel/time/timer.h>
#include<stdio.h>

#define GEN3_TEST_BASE 0x3100U

typedef struct gen3_test_sim{
	bool active;
	bool complete_on_request;
	bool eoc_latched;
	bool drop_while_latched;
	unsigned eoc_clears;
	unsigned requests;
	uint16_t base;
	uint8_t hs;
	uint8_t request;
	uint16_t data;
	qcom_spmi_adc*adc;
}gen3_test_sim;

typedef struct gen3_read_job{
	qcom_spmi_adc*adc;
	unsigned channel;
	uint32_t value;
	int result;
	bool done;
}gen3_read_job;

static gen3_test_sim*gen3_active_sim;
static irq_type gen3_test_irq_types[2];
static unsigned gen3_test_irq_count;
static unsigned passed,failed;

static void check(bool ok,const char*what){
	if(ok)passed++;
	else failed++,log_error("FAIL: %s",what);
}

static void reset_checks(void){
	passed=failed=0;
}

static int gen3_read_code(qcom_spmi_adc*adc,unsigned channel,uint32_t*value){
	qcom_adc_channel*property;
	uint16_t result;
	int r;
	if(!value||!(property=qcom_adc_find_channel(adc,channel)))return EINVAL;
	if((r=qcom_adc_convert(adc,property,&result))!=0)return r;
	*value=result;
	return 0;
}

static int gen3_read_job_worker(void*arg){
	gen3_read_job*job=arg;
	job->result=gen3_read_code(job->adc,job->channel,&job->value);
	__atomic_store_n(&job->done,true,__ATOMIC_RELEASE);
	return 0;
}

static int gen3_sim_read(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,uint8_t*buffer,size_t length
){
	qcom_pmic_fixture*fixture=controller->private;
	gen3_test_sim*sim=gen3_active_sim;
	(void)opcode;
	if(sim&&sim->active&&address>=sim->base){
		unsigned offset=address-sim->base;
		if(offset==ADC5_GEN3_HS&&length==1){
			buffer[0]=sim->hs;
			return 0;
		}
		if(offset==ADC5_GEN3_CONV_REQ&&length==1){
			buffer[0]=sim->request;
			return 0;
		}
		if(offset==ADC5_GEN3_EOC_STS&&length==1){
			buffer[0]=sim->eoc_latched?ADC5_GEN3_EOC_CHAN_0:0;
			return 0;
		}
		if(offset==ADC5_GEN3_CH_DATA0&&length==2){
			buffer[0]=(uint8_t)sim->data;
			buffer[1]=(uint8_t)(sim->data>>8);
			return 0;
		}
	}
	return qcom_pmic_fixture_read(fixture,sid,address,buffer,length);
}

static int gen3_sim_write(
	spmi_controller*controller,uint8_t opcode,uint8_t sid,
	uint16_t address,const uint8_t*buffer,size_t length
){
	qcom_pmic_fixture*fixture=controller->private;
	gen3_test_sim*sim=gen3_active_sim;
	(void)opcode;
	if(sim&&sim->active&&address>=sim->base&&length==1){
		unsigned offset=address-sim->base;
		if(offset==ADC5_GEN3_EOC_CLR&&(buffer[0]&ADC5_GEN3_EOC_CHAN_0)){
			sim->eoc_latched=false;
			sim->eoc_clears++;
		}
		if(offset==ADC5_GEN3_CONV_REQ&&(buffer[0]&ADC5_GEN3_CONV_REQ_REQUEST)){
			sim->request=0;
			sim->requests++;
			if(sim->complete_on_request&&sim->adc&&
				!(sim->drop_while_latched&&sim->eoc_latched)){
#ifdef QCOM_ADC_GEN3_COMPLETION_GENERATION
				uint64_t generation=__atomic_load_n(
					&sim->adc->conversion_generation,__ATOMIC_ACQUIRE);
				__atomic_store_n(&sim->adc->completed_generation,
					generation,__ATOMIC_RELEASE);
#endif
				complete(&sim->adc->complete);
			}
		}
	}
	return qcom_pmic_fixture_fill(fixture,sid,address,buffer,length);
}

static const spmi_controller_ops gen3_sim_ops={
	.read=gen3_sim_read,
	.write=gen3_sim_write,
};

static int gen3_test_set_type(irq_data*data,irq_type type){
	if(data->hwirq>=ARRAY_SIZE(gen3_test_irq_types))return EINVAL;
	gen3_test_irq_types[data->hwirq]=type;
	gen3_test_irq_count++;
	return 0;
}

static irq_chip gen3_test_chip={
	.name="adc-gen3-test-intc",
	.set_type=gen3_test_set_type,
};

static int gen3_test_irq_translate(
	irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type
){
	(void)domain;
	if(!spec||!hwirq||!type||spec->param_count!=2)return EINVAL;
	*hwirq=spec->param[0];
	*type=(irq_type)spec->param[1];
	return *hwirq<ARRAY_SIZE(gen3_test_irq_types)?0:ERANGE;
}

static const irq_domain_ops gen3_test_irq_ops={
	.translate=gen3_test_irq_translate,
};

static int gen3_channel(fdt tree,int parent,const char*name,uint32_t reg,bool gen4){
	int node;
	if((node=fdt_add_subnode(tree,parent,name))<0)return -1;
	if(fdt_setprop_u32(tree,node,"reg",reg))return -1;
	if(gen4&&fdt_setprop(tree,node,"qcom,adc5-gen4",NULL,0))return -1;
	return node;
}

static int gen3_test_parse(void){
	fdt tree=zalloc(8192);
	device dev={0};
	qcom_spmi_adc adc={.variant=&adc5_gen3_variant};
	qcom_adc_channel*channel;
	int node,therm,value,r=EIO;
	reset_checks();
	if(!tree)return ENOMEM;
	if(fdt_create_empty_tree(tree,8192)||(node=fdt_add_subnode(tree,0,"adc"))<0)goto out;
	if((therm=gen3_channel(tree,node,"channel@75e",0x75e,true))<0||
		fdt_setprop_u32(tree,therm,"qcom,hw-settle-time",200)||
		gen3_channel(tree,node,"channel@844",0x844,false)<0||
		gen3_channel(tree,node,"channel@702",0x702,true)<0||
		gen3_channel(tree,node,"channel@7a1",0x7a1,true)<0)goto out;
	dev.of=(of_node){.fdt=&tree,.node=node};
	adc.dev=&dev;
	r=qcom_adc_parse_channels(&adc);
	channel=qcom_adc_find_channel(&adc,0x75e);
	check(r==0&&adc.channel_count==4&&channel&&channel->sid==7U&&
		channel->channel==0x5eU&&channel->scale==QCOM_ADC_SCALE_THERM_100K_ADC7&&
		channel->raw_max==ADC5_GEN4_RATIO_MAX&&
		channel->full_scale_cur==ADC5_GEN4_CURRENT_FULL_SCALE,
		"parse the gen4 fifth GPIO thermistor with gen4 full scale");
	channel=qcom_adc_find_channel(&adc,0x844);
	check(channel&&channel->sid==8U&&channel->raw_max==ADC7_RATIO_MAX&&
		channel->full_scale_cur==ADC5_GEN3_CURRENT_FULL_SCALE,
		"retain the gen3 SID and ratio limit");
	channel=qcom_adc_find_channel(&adc,0x702);
	check(channel&&channel->scale==QCOM_ADC_SCALE_VOLTAGE,
		"parse the gen4 VREF_VADC channel");
	channel=qcom_adc_find_channel(&adc,0x7a1);
	check(channel&&channel->scale==QCOM_ADC_SCALE_CURRENT,
		"parse the gen4 current channel");
	channel=qcom_adc_find_channel(&adc,0x844);
	check(channel&&qcom_adc_scale_result(&adc,channel,0x5000,&value)==EINVAL,
		"reject a gen3 thermistor sample beyond the gen3 ratio");
	channel=qcom_adc_find_channel(&adc,0x75e);
	check(channel&&qcom_adc_scale_result(&adc,channel,0x5000,&value)==0,
		"accept the same sample on a gen4 ratio channel");
	r=failed?EIO:0;
out:
	free(adc.channel);
	free(tree);
	log_info("Qualcomm PMIC ADC gen3 channels: %u passed, %u failed",passed,failed);
	return r;
}

static int gen3_test_transport(void){
	fdt tree=zalloc(8192);
	qcom_pmic_fixture*fixture=NULL;
	gen3_test_sim sim={.active=true,.base=GEN3_TEST_BASE,.hs=ADC5_GEN3_HS_READY};
	device dev={0};
	spmi_device spmi;
	qcom_spmi_adc adc={0};
	qcom_adc_channel channel={
		.virtual_channel=0x75e,.channel=0x5e,.sid=7,.decimation=1,
		.calibration=2,.average=3,.settle=4,
		.scale=QCOM_ADC_SCALE_THERM_100K_ADC7,
		.raw_max=ADC5_GEN4_RATIO_MAX,
		.full_scale_cur=ADC5_GEN4_CURRENT_FULL_SCALE,
	};
	uint8_t value,config[ADC5_GEN3_CONFIG_REGS];
	qcom_adc_channel channels[2];
	uint32_t raw;
	unsigned requests;
	uint16_t result;
	uint64_t start,elapsed;
	int controller,pmic,node,r=EIO;
	reset_checks();
	if(!tree)return ENOMEM;
	if(!(fixture=zalloc(sizeof(*fixture))))goto out;
	if(fdt_create_empty_tree(tree,8192)||
		(controller=fdt_add_subnode(tree,0,"spmi@0"))<0)goto out;
	if(fdt_setprop_u32(tree,controller,"#address-cells",1)||
		fdt_setprop_u32(tree,controller,"#size-cells",0))goto out;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"adc-gen3-test"))goto out;
	fixture->controller.ops=&gen3_sim_ops;
	if(qcom_pmic_fixture_register(fixture))goto out;
	if((pmic=fdt_add_subnode(tree,controller,"pmic@0"))<0)goto out;
	if(fdt_setprop_u32(tree,pmic,"reg",0)||
		(node=fdt_add_subnode(tree,pmic,"adc@3100"))<0)goto out;
	if(fdt_setprop_u32(tree,node,"reg",GEN3_TEST_BASE))goto out;
	dev.of=(of_node){.fdt=&tree,.node=node};
	if(qcom_pmic_fixture_bind(fixture,&spmi,&dev,dev.of,1))goto out;
	adc.dev=&dev;
	adc.variant=&adc5_gen3_variant;
	adc.spmi=spmi;
	adc.base[0]=GEN3_TEST_BASE;
	adc.base_count=1;
	mutex_init(&adc.lock,"adc-gen3-test");
	completion_init(&adc.complete,"adc-gen3-test");
	sim.adc=&adc;
	gen3_active_sim=&sim;
	if(qcom_pmic_fixture_fill(fixture,1,(uint16_t)(GEN3_TEST_BASE+ADC5_GEN3_HS),
		&sim.hs,1)||
		qcom_pmic_fixture_fill(fixture,1,
		(uint16_t)(GEN3_TEST_BASE+ADC5_GEN3_CONV_REQ),&sim.request,1))goto out;
	check(qcom_adc_gen3_wait_handshake(&adc)==0,
		"complete the SDAM handshake when the request bit is clear");
	sim.hs=ADC5_GEN3_HS_READY,sim.request=ADC5_GEN3_CONV_REQ_REQUEST;
	check(qcom_adc_gen3_wait_handshake(&adc)==ETIMEDOUT,
		"time out when the SDAM request bit stays set");
	sim.request=0;
	check(qcom_adc_gen3_configure(&adc,&channel)==0,
		"configure the gen3 channel through the SDAM");
	if(qcom_adc_read(&adc,ADC5_GEN3_SID,config,sizeof(config)))goto out;
	check(config[0]==7&&config[1]==ADC5_GEN3_CHAN_CONV_REQ&&
		config[2]==ADC5_GEN3_TIME_IMMEDIATE&&
		config[3]==(uint8_t)((2U<<4)|(1U<<2))&&
		config[4]==(uint8_t)(ADC5_GEN3_FAST_AVG_ENABLE|3U)&&
		config[5]==0x5e&&config[6]==4,
		"program SID, conversion, calibration, averaging and settling");
	check(qcom_adc_gen3_status_clear(&adc,ADC5_GEN3_EOC_CLR,
		ADC5_GEN3_EOC_CHAN_0)==0&&
		qcom_adc_read(&adc,ADC5_GEN3_EOC_CLR,&value,1)==0&&
		value==ADC5_GEN3_EOC_CHAN_0,
		"clear the gen3 end-of-conversion status");
	channels[0]=channel;
	channels[1]=channel;
	channels[1].virtual_channel=0x75f;
	channels[1].channel=0x5f;
	adc.channel=channels;
	adc.channel_count=ARRAY_SIZE(channels);
	adc.irq_registered=true;
	sim.complete_on_request=true;
	sim.data=0x1234;
	check(qcom_adc_gen3_convert(&adc,&channel,&result)==0&&result==0x1234,
		"convert and read a gen3 sample through the SDAM");
	sim.data=ADC5_DATA_INVALID;
	check(qcom_adc_gen3_convert(&adc,&channel,&result)==EINVAL,
		"reject the gen3 invalid sample marker");
	sim.complete_on_request=false;
	sim.data=0x1234;
	value=ADC5_GEN3_EOC_CHAN_0;
	if(qcom_pmic_fixture_fill(fixture,1,
		(uint16_t)(GEN3_TEST_BASE+ADC5_GEN3_EOC_STS),&value,1))goto out;
	complete(&adc.complete);
	check(qcom_adc_gen3_convert(&adc,&channel,&result)==ETIMEDOUT,
		"discard a stale completion and require a new EOC interrupt");
	sim.eoc_latched=true;
	sim.complete_on_request=true;
	sim.drop_while_latched=true;
	sim.eoc_clears=0;
	sim.requests=0;
	check(gen3_read_code(&adc,channels[0].virtual_channel,&raw)==ETIMEDOUT,
		"time out once when a conversion leaves the EOC latch set");
	requests=sim.requests;
	check(sim.eoc_clears==1&&!sim.eoc_latched,
		"abort the timed-out conversion and clear its EOC latch");
	start=timer_read_milliseconds();
	check(gen3_read_code(&adc,channels[0].virtual_channel,&raw)==ETIMEDOUT,
		"keep failing while the ADC is backed off");
	elapsed=timer_read_milliseconds()-start;
	check(elapsed<100&&sim.requests==requests,
		"return a backed-off failure without starting another conversion");
	task_msleep(1500);
	check(gen3_read_code(&adc,channels[0].virtual_channel,&raw)==0&&
		raw==0x1234,
		"recover the ADC for the next conversion after the backoff");
	check(gen3_read_code(&adc,channels[1].virtual_channel,&raw)==0&&
		raw==0x1234,
		"keep serving the following channel after a timeout");
	{
		gen3_read_job job={
			.adc=&adc,.channel=channels[0].virtual_channel,
		};
		task*reader;
		int code;
		sim.complete_on_request=false;
		sim.requests=0;
		reader=task_create_kernel_ex("adc-late-eoc",gen3_read_job_worker,&job,
			TASK_PRIORITY_DEFAULT,false);
		check(reader!=NULL,"create a reader for the late-EOC check");
		if(reader){
			check(task_start(reader)==0,"start the late-EOC reader");
			selftest_wait_while_state(sim.requests==0,"requests=0")task_msleep(1);
#ifdef QCOM_ADC_GEN3_COMPLETION_GENERATION
			uint64_t generation=__atomic_load_n(&adc.conversion_generation,
				__ATOMIC_ACQUIRE);
			__atomic_store_n(&adc.completed_generation,generation-1,
				__ATOMIC_RELEASE);
#endif
			complete(&adc.complete);
			task_msleep(100);
			check(!__atomic_load_n(&job.done,__ATOMIC_ACQUIRE),
				"a late EOC does not satisfy the next conversion");
#ifdef QCOM_ADC_GEN3_COMPLETION_GENERATION
			__atomic_store_n(&adc.completed_generation,generation,
				__ATOMIC_RELEASE);
#endif
			complete(&adc.complete);
			selftest_wait_while(!__atomic_load_n(
				&job.done,__ATOMIC_ACQUIRE))task_msleep(1);
			check(selftest_task_join(reader,&code)==0&&code==0&&
				job.result==0&&job.value==0x1234,
				"the next read waits for its own EOC and returns fresh data");
		}
	}
	r=failed?EIO:0;
out:
	gen3_active_sim=NULL;
	if(fixture){
		if(fixture->registered)qcom_pmic_fixture_unregister(fixture);
		free(fixture);
	}
	free(tree);
	log_info("Qualcomm PMIC ADC gen3 transport: %u passed, %u failed",passed,failed);
	return r;
}

static int gen3_test_probe(void){
	fdt tree=zalloc(16384);
	qcom_pmic_fixture*fixture=NULL;
	irq_domain*root=NULL;
	qcom_spmi_adc*adc=NULL;
	device dev={0};
	of_match match={
		.compatible="qcom,spmi-adc5-gen3",.data=&adc5_gen3_variant,
	};
	fdt32_t regs[2]={cpu_to_fdt32(GEN3_TEST_BASE),
		cpu_to_fdt32(GEN3_TEST_BASE+0x300)};
	fdt32_t interrupts[4]={cpu_to_fdt32(0),cpu_to_fdt32(IRQ_TYPE_EDGE_RISING),
		cpu_to_fdt32(1),cpu_to_fdt32(IRQ_TYPE_EDGE_RISING)};
	int intc,controller,pmic,node,channel,r=EIO;
	reset_checks();
	gen3_test_irq_count=0;
	memzero(gen3_test_irq_types,sizeof(gen3_test_irq_types));
	if(!tree)return ENOMEM;
	if(!(fixture=zalloc(sizeof(*fixture))))goto out;
	if(fdt_create_empty_tree(tree,16384)||
		(intc=fdt_add_subnode(tree,0,"intc"))<0)goto out;
	if(fdt_setprop_string(tree,intc,"compatible","test,intc")||
		fdt_setprop(tree,intc,"interrupt-controller",NULL,0)||
		fdt_setprop_u32(tree,intc,"#interrupt-cells",2)||
		fdt_setprop_u32(tree,intc,"phandle",1)||
		(controller=fdt_add_subnode(tree,0,"spmi@0"))<0)goto out;
	if(fdt_setprop_u32(tree,controller,"#address-cells",1)||
		fdt_setprop_u32(tree,controller,"#size-cells",0))goto out;
	if(qcom_pmic_fixture_init(fixture,tree,controller,"adc-gen3-probe"))goto out;
	if(qcom_pmic_fixture_register(fixture))goto out;
	if((pmic=fdt_add_subnode(tree,controller,"pmic@0"))<0)goto out;
	if(fdt_setprop_u32(tree,pmic,"reg",0)||
		fdt_setprop_u32(tree,pmic,"#address-cells",1)||
		fdt_setprop_u32(tree,pmic,"#size-cells",0)||
		(node=fdt_add_subnode(tree,pmic,"adc@3100"))<0)goto out;
	if(fdt_setprop_string(tree,node,"compatible","qcom,spmi-adc5-gen3")||
		fdt_setprop(tree,node,"reg",regs,sizeof(regs))||
		fdt_setprop_u32(tree,node,"interrupt-parent",1)||
		fdt_setprop(tree,node,"interrupts",interrupts,sizeof(interrupts))||
		fdt_setprop_u32(tree,node,"#io-channel-cells",1)||
		fdt_setprop_u32(tree,node,"#address-cells",1)||
		fdt_setprop_u32(tree,node,"#size-cells",0)||
		(channel=fdt_add_subnode(tree,node,"channel@0"))<0)goto out;
	if(fdt_setprop_u32(tree,channel,"reg",0))goto out;
	if((intc=fdt_path_offset(tree,"/intc"))<0)goto out;
	root=irq_domain_create("adc-gen3-probe-intc",tree,intc,128,
		&gen3_test_chip,&gen3_test_irq_ops,NULL,NULL,0);
	if(!root||!(adc=zalloc(sizeof(*adc))))goto out;
	dev.data=adc;
	dev.of=(of_node){.fdt=&tree,.node=node,.match=&match};
	snprintf(dev.id,sizeof(dev.id),"adc-gen3-probe");
	r=qcom_adc_probe(&dev);
	if(r)log_error("FAIL: probe the gen3 provider: %s",strerror(r));
	check(r==0,"probe the gen3 provider with two SDAM interrupts");
	check(adc->irq_registered&&adc->irq_sdam_registered[0]&&
		adc->irq_sdam_registered[1],
		"register both gen3 SDAM interrupts exactly once");
	check(gen3_test_irq_count==2&&
		gen3_test_irq_types[0]==IRQ_TYPE_EDGE_RISING&&
		gen3_test_irq_types[1]==IRQ_TYPE_EDGE_RISING,
		"program both gen3 SDAM interrupt triggers");
	check(qcom_adc_remove(&dev)==0&&!adc->sensor.core&&
		!adc->irq_sdam_registered[0]&&!adc->irq_sdam_registered[1],
		"remove the gen3 provider after both SDAM registrations");
	r=failed?EIO:0;
out:
	if(adc){
		if(adc->sensor.core)(void)qcom_adc_remove(&dev);
		else if(adc->channel)free(adc->channel);
		free(adc);
	}
	if(root)(void)irq_domain_remove(root);
	if(fixture){
		if(fixture->registered)qcom_pmic_fixture_unregister(fixture);
		free(fixture);
	}
	free(tree);
	log_info("Qualcomm PMIC ADC gen3 probe: %u passed, %u failed",passed,failed);
	return r;
}

static int qcom_adc_gen3_test(void){
	int r;
	if((r=gen3_test_parse()))return r;
	if((r=gen3_test_transport()))return r;
	return gen3_test_probe();
}

REGISTER_DRIVER_SELFTEST(
	qcom_adc_gen3,"qcom-adc-gen3",
	"Qualcomm PMIC ADC5 gen3 SDAM transport and gen4 channels",
	qcom_adc_gen3_test,SELFTEST_DEFAULT
);
