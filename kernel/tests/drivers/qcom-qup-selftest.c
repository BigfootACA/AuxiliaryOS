/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include<kernel/soc/qcom/qup.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/connections/i2c/qcom-qup/qup-i2c.h"
#include<kernel/task/workqueue.h>
#include<kernel/task/task-api.h>
#include<kernel/time/timer.h>
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>

typedef struct qup_fixture{
	fdt tree;
	device supplier,qup_dev,icc_dev;
	driver qup_driver;
	clk_hw clocks[2];
	clk_hw*clock_slots[2];
	bool clock_registered[2];
	clk_provider clock_provider;
	icc_provider icc_provider;
	void*icc_nodes[3];
	uint32_t icc_average[3],icc_peak[3];
	uint32_t icc_max_peak[3];
	unsigned icc_vote_calls[3];
	unsigned clock_enables,clock_disables;
	const char*fail_clock,*last_enabled,*last_disabled;
	bool fail_bandwidth;
}qup_fixture;

typedef struct qup_model{
	work_struct work;
	qup_device*qup;
	uint64_t valid_after_ms;
	volatile bool stop;
}qup_model;

static int qup_clock_enable(clk_hw*hw){
	qup_fixture*test=hw->private;
	if(test->fail_clock&&!strcmp(test->fail_clock,hw->name))return EIO;
	test->clock_enables++;
	test->last_enabled=hw->name;
	return 0;
}

static void qup_clock_disable(clk_hw*hw){
	qup_fixture*test=hw->private;
	/* The core calls this only for the last user of the clock. */
	test->clock_disables++;
	test->last_disabled=hw->name;
}

static int qup_clock_is_enabled(clk_hw*hw){
	return hw->enable_count!=0;
}

static uint64_t qup_clock_rate(clk_hw*hw,uint64_t parent){
	(void)hw;
	(void)parent;
	return 19200000;
}

static int qup_clock_set_rate(clk_hw*hw,uint64_t rate,uint64_t parent){
	(void)hw;
	(void)parent;
	return rate==19200000?0:EINVAL;
}

static const clk_ops qup_clock_ops={
	.enable=qup_clock_enable,
	.disable=qup_clock_disable,
	.is_enabled=qup_clock_is_enabled,
	.recalc_rate=qup_clock_rate,
	.set_rate=qup_clock_set_rate,
};

static int qup_icc_set(
	icc_provider*provider,const icc_path*path,const icc_endpoint*source,
	const icc_endpoint*destination,uint32_t average,uint32_t peak,bool releasing
){
	qup_fixture*test=provider->data;
	(void)path;
	(void)destination;
	if(source->args[0]<ARRAY_SIZE(test->icc_average)){
		unsigned index=source->args[0];
		test->icc_average[index]=average;
		test->icc_peak[index]=peak;
		if(!releasing&&(average||peak)){
			test->icc_vote_calls[index]++;
			if(peak>test->icc_max_peak[index])
				test->icc_max_peak[index]=peak;
			if(test->fail_bandwidth)return EIO;
		}
	}
	return 0;
}

static int qup_property(fdt tree,const char*path,const char*name,const void*value,int length){
	int node=fdt_path_offset(tree,path);
	return node<0?node:fdt_setprop(tree,node,name,value,length);
}

static int qup_property_u32(fdt tree,const char*path,const char*name,uint32_t value){
	fdt32_t encoded=cpu_to_fdt32(value);
	return qup_property(tree,path,name,&encoded,sizeof(encoded));
}

static int qup_clock_property(fdt tree,const char*path,unsigned count){
	fdt32_t clocks[4];
	static const char both[]="core\0iface";
	static const char core[]="core";
	static const char iface[]="iface";
	for(unsigned i=0;i<count;i++){
		clocks[i*2]=cpu_to_fdt32(1);
		clocks[i*2+1]=cpu_to_fdt32(count==1&&i==0&&strstr(path,"iface-only")?1U:i);
	}
	int r=qup_property(tree,path,"clocks",clocks,count*2*sizeof(*clocks));
	if(!r)r=qup_property(tree,path,"clock-names",
		count==2?both:strstr(path,"iface-only")?iface:core,
		count==2?sizeof(both):strstr(path,"iface-only")?sizeof(iface):sizeof(core));
	return r;
}

static int qup_interconnect_property(fdt tree,const char*path,bool valid){
	fdt32_t links[4]={cpu_to_fdt32(2),cpu_to_fdt32(0),cpu_to_fdt32(2),cpu_to_fdt32(1)};
	fdt32_t broken[2]={cpu_to_fdt32(3),cpu_to_fdt32(0)};
	return qup_property(tree,path,"interconnects",valid?links:broken,
		valid?sizeof(links):sizeof(broken));
}

static device*qup_node_device(qup_fixture*test,const char*path,device*dev){
	int node=fdt_path_offset(test->tree,path);
	if(node<0)return NULL;
	dev->of=(of_node){.fdt=&test->tree,.node=node};
	strlcpy(dev->id,path+1,sizeof(dev->id));
	dev->status=DEVICE_STARTED;
	return dev;
}

static void qup_model_work(work_struct*work){
	qup_model*model=container_of_work(work,qup_model,work);
	qup_device*qup=model->qup;
	const qup_regs*regs=qup->variant->regs;
	uint64_t started=timer_read_milliseconds();
	while(!__atomic_load_n(&model->stop,__ATOMIC_ACQUIRE)){
		if(timer_read_milliseconds()-started<model->valid_after_ms){
			task_msleep(1);
			continue;
		}
		uint32_t reset=qup_read(qup,regs->sw_reset);
		uint32_t state=qup_read(qup,regs->state);
		if(reset){
			qup_write(qup,regs->sw_reset,0);
			qup_write(qup,regs->state,QUP_STATE_VALID|QUP_RESET_STATE);
		}else if(!(state&QUP_STATE_VALID))qup_write(qup,regs->state,QUP_STATE_VALID|state);
		task_msleep(1);
	}
}

static int qup_model_start(qup_model*model,qup_device*qup,uint64_t delay_ms){
	memzero(model,sizeof(*model));
	model->qup=qup;
	model->valid_after_ms=delay_ms;
	INIT_WORK(&model->work,qup_model_work);
	return queue_work(system_highpri_wq,&model->work)?0:EIO;
}

static void qup_model_stop(qup_model*model){
	__atomic_store_n(&model->stop,true,__ATOMIC_RELEASE);
	(void)flush_work(&model->work);
}

static void qup_fixture_free(qup_fixture*test){
	if(test->clock_provider.registered)(void)clk_provider_unregister(&test->clock_provider);
	if(test->icc_provider.registered)(void)icc_provider_unregister(&test->icc_provider);
	for(unsigned i=0;i<ARRAY_SIZE(test->clocks);i++)if(test->clock_registered[i])
		(void)clk_hw_unregister(&test->clocks[i]);
	free(test->tree);
}

static int qup_fixture_init(qup_fixture*test){
	static const char*nodes[]={"clocks","icc","badprovider","qup"};
	static const char*children[]={
		"both","core-only","iface-only","no-icc","bad-icc","i2c-probe"
	};
	int qup_node;
	static const char*clock_names[]={"core","iface"};
	memzero(test,sizeof(*test));
	if(!(test->tree=malloc(16384)))return ENOMEM;
	if(fdt_create_empty_tree(test->tree,16384))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(nodes);i++)
		if(fdt_add_subnode(test->tree,0,nodes[i])<0)return EINVAL;
	qup_node=fdt_path_offset(test->tree,"/qup");
	if(qup_node<0)return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(children);i++)
		if(fdt_add_subnode(test->tree,qup_node,children[i])<0)return EINVAL;
	if(qup_property_u32(test->tree,"/clocks","phandle",1)||
		qup_property_u32(test->tree,"/clocks","#clock-cells",1)||
		qup_property_u32(test->tree,"/icc","phandle",2)||
		qup_property_u32(test->tree,"/icc","#interconnect-cells",1)||
		qup_property_u32(test->tree,"/badprovider","phandle",3))return EINVAL;
	if(!qup_node_device(test,"/clocks",&test->supplier)||
		!qup_node_device(test,"/icc",&test->icc_dev)||
		!qup_node_device(test,"/qup/both",&test->qup_dev))return EINVAL;
	if(qup_clock_property(test->tree,"/qup/both",2)||
		qup_interconnect_property(test->tree,"/qup/both",true)||
		qup_clock_property(test->tree,"/qup/core-only",1)||
		qup_clock_property(test->tree,"/qup/iface-only",1)||
		qup_clock_property(test->tree,"/qup/no-icc",2)||
		qup_clock_property(test->tree,"/qup/bad-icc",2)||
		qup_clock_property(test->tree,"/qup/i2c-probe",2)||
		qup_property_u32(test->tree,"/qup/i2c-probe","clock-frequency",100000U)||
		qup_interconnect_property(test->tree,"/qup/bad-icc",false))return EINVAL;
	if(qup_interconnect_property(test->tree,"/qup/i2c-probe",true))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(test->clocks);i++){
		test->clocks[i]=(clk_hw){
			.name=clock_names[i],.ops=&qup_clock_ops,.private=test,
		};
		test->clock_slots[i]=&test->clocks[i];
		if(clk_hw_register(&test->clocks[i]))return EINVAL;
		test->clock_registered[i]=true;
	}
	test->clock_provider=(clk_provider){
		.dev=&test->supplier,.of_fdt=test->tree,
		.of_node=fdt_path_offset(test->tree,"/clocks"),
		.clocks=test->clock_slots,.num_clocks=ARRAY_SIZE(test->clock_slots),
		.clock_cells=1,.xlate=clk_provider_simple_xlate,.of_node_valid=true,
	};
	if(clk_provider_register(&test->clock_provider))return EINVAL;
	for(unsigned i=0;i<ARRAY_SIZE(test->icc_nodes);i++)
		test->icc_nodes[i]=(void*)(uintptr_t)(i+1);
	test->icc_provider=(icc_provider){
		.dev=&test->icc_dev,.of_fdt=test->tree,
		.of_node=fdt_path_offset(test->tree,"/icc"),.cells=1,
		.xlate=icc_provider_onecell_xlate,.set=qup_icc_set,
		.nodes=test->icc_nodes,.num_nodes=ARRAY_SIZE(test->icc_nodes),
		.data=test,.of_node_valid=true,
	};
	if(icc_provider_register(&test->icc_provider))return EINVAL;
	return 0;
}

static int qcom_qup_selftest(void){
	qup_fixture*test;
	qup_device qup={0},second={0};
	qup_fifo_geometry fifo,b;
	qup_model model;
	uint8_t*mmio=NULL,*mmio2=NULL;
	device_mem res;
	const qup_regs*regs=qup_v2.regs;
	unsigned passed=0,failed=0;
	int r=0;
	#define check(test_expr,message) do{ \
		if(test_expr)passed++; \
		else{failed++;log_error("QUP self test: %s",message);} \
	}while(0)
	if(!(test=zalloc(sizeof(*test))))return ENOMEM;
	if(qup_fixture_init(test)){
		failed++;
		log_error("QUP self test: fixture initialization failed");
		r=EIO;
		goto out;
	}
	if(!(mmio=zalloc(0x1000))||!(mmio2=zalloc(0x1000))){r=ENOMEM;goto out;}
	res=(device_mem){.base=(uintptr_t)mmio,.length=0x1000};
	test->qup_dev.res=&res;
	check(!qup_init(&qup,&test->qup_dev,&qup_v2)&&qup.size==0x1000&&
		qup.variant==&qup_v2&&!qup.resources&&!qup.clocks_on,
		"initialise a v2 device without touching its resources");
	memzero(&second,sizeof(second));
	second.dev=&test->qup_dev;
	second.base=mmio2;
	second.size=0x1000;
	second.variant=&qup_v2;
	qup_write(&qup,regs->state,QUP_STATE_VALID|QUP_RESET_STATE);
	check(!qup_wait_valid(&qup,timer_read_milliseconds()+100),
		"accept an already valid state");
	qup_write(&qup,regs->state,QUP_STATE_VALID|QUP_RUN_STATE);
	uint64_t timeout_start=timer_read_milliseconds();
	check(qup_set_state(&qup,QUP_PAUSE_STATE,timer_read_milliseconds()+20)==ETIMEDOUT&&
		timer_read_milliseconds()-timeout_start>=20U,
		"wait until the deadline when the state never migrates");
	memzero(mmio,0x1000);
	check(qup_model_start(&model,&qup,100)==0,"start a delayed state model");
	check(qup_wait_valid(&qup,timer_read_milliseconds()+10)==ETIMEDOUT&&
		!(qup_read(&qup,regs->state)&QUP_STATE_VALID),
		"time out before the delayed STATE_VALID bit appears");
	check(!qup_wait_valid(&qup,timer_read_milliseconds()+1000)&&
		(qup_read(&qup,regs->state)&QUP_STATE_VALID),
		"observe a delayed STATE_VALID transition");
	qup.clocks_on=true;
	check(!qup_reset(&qup,timer_read_milliseconds()+200)&&
		(qup_read(&qup,regs->state)&QUP_STATE_MASK)==QUP_RESET_STATE,
		"reset returns the block to the QUP_RESET state");
	qup.clocks_on=false;
	task_msleep(5);
	check(!qup_set_state(&qup,QUP_RUN_STATE,timer_read_milliseconds()+200)&&
		!qup_set_state(&qup,QUP_PAUSE_STATE,timer_read_milliseconds()+200)&&
		!qup_set_state(&qup,QUP_RUN_STATE,timer_read_milliseconds()+200)&&
		(qup_read(&qup,regs->state)&QUP_STATE_MASK)==QUP_RUN_STATE,
		"walk RESET to RUN to PAUSE and back to RUN");
	check(qup_set_state(&qup,0x8,timer_read_milliseconds()+10)==EINVAL,
		"reject a state request with reserved bits");
	qup_write(&qup,regs->io_mode,0U);
	check(!qup_fifo_decode(&qup,&fifo)&&fifo.out_block==4&&fifo.in_block==4&&
		fifo.out_fifo==8&&fifo.in_fifo==8,
		"decode the smallest block and FIFO geometry");
	qup_write(&qup,regs->io_mode,(2U<<5)|(5U<<2)|(2U<<7)|2U);
	check(!qup_fifo_decode(&qup,&fifo)&&fifo.out_block==32&&fifo.in_block==32&&
		fifo.out_fifo==32U*(2U<<5)&&fifo.in_fifo==32U*(2U<<2),
		"decode the largest block and FIFO geometry");
	qup_write(&qup,regs->io_mode,3U);
	check(qup_fifo_decode(&qup,&fifo)==EIO,
		"reject an undefined block-size encoding");
	qup_write(&second,regs->io_mode,1U|(1U<<5));
	check(!qup_fifo_decode(&second,&b)&&b.out_block==16&&b.in_block==16&&
		b.out_fifo==32&&b.in_fifo==32,
		"decode a second instance independently");
	qup_model second_model={0};
	second_model.qup=&second;
	INIT_WORK(&second_model.work,qup_model_work);
	check(queue_work(system_highpri_wq,&second_model.work),
		"queue the second instance state model");
	check(!qup_set_state(&qup,QUP_PAUSE_STATE,timer_read_milliseconds()+200)&&
		!qup_set_state(&second,QUP_RUN_STATE,timer_read_milliseconds()+200)&&
		(qup_read(&qup,regs->state)&QUP_STATE_MASK)==QUP_PAUSE_STATE&&
		(qup_read(&second,regs->state)&QUP_STATE_MASK)==QUP_RUN_STATE,
		"two instances keep separate mutable state");
	qup_model_stop(&second_model);
	qup_model_stop(&model);
	qup.size=0x004;
	check(qup_register_valid(&qup,regs->config)&&
		!qup_register_valid(&qup,regs->state)&&
		qup_wait_valid(&qup,timer_read_milliseconds()+10)==ERANGE&&
		qup_fifo_decode(&qup,&fifo)==ERANGE,
		"reject a register window shorter than the state and IO registers");
	qup.size=0x1000;
	check(qup_reset(&qup,timer_read_milliseconds()+10)==EIO,
		"refuse to reset a block whose clocks are off");
	test->qup_dev.res=&res;
	test->qup_dev.of=(of_node){.fdt=&test->tree,
		.node=fdt_path_offset(test->tree,"/qup/both")};
	check(!qup_resources_get(&qup)&&qup.resources&&qup.core_clk&&
		qup.iface_clk&&qup.icc,
		"acquire both clocks and the optional interconnect path");
	check(!qup_enable(&qup)&&qup.clocks_on&&test->clock_enables==2&&
		test->last_enabled&&!strcmp(test->last_enabled,"iface"),
		"enable the core clock before the interface clock");
	check(!qup_set_bandwidth(&qup,400000,4)&&test->icc_peak[0]==1600U,
		"vote the protocol-specific bandwidth in kB/s");
	check(qup_set_bandwidth(&qup,UINT64_MAX,4)==EOVERFLOW,
		"reject a bandwidth request that overflows");
	qup_disable(&qup);
	check(!qup.clocks_on&&test->clock_disables==2&&
		test->last_disabled&&!strcmp(test->last_disabled,"core"),
		"disable the interface clock before the core clock");
	test->fail_clock="iface";
	check(qup_enable(&qup)==EIO&&!qup.clocks_on&&
		test->clocks[0].enable_count==0&&test->clock_disables==3,
		"roll back the core clock when the interface clock fails");
	test->fail_clock="core";
	check(qup_enable(&qup)==EIO&&!qup.clocks_on&&test->clock_enables==3,
		"propagate a core clock enable failure");
	test->fail_clock=NULL;
	qup_resources_put(&qup);
	check(!qup.resources&&!qup.core_clk&&!qup.iface_clk&&!qup.icc&&
		test->clocks[0].enable_count==0&&test->clocks[1].enable_count==0,
		"release every acquired resource exactly once");
	qup_resources_put(&qup);
	check(!qup.resources,"repeated release is harmless");
	test->qup_dev.of.node=fdt_path_offset(test->tree,"/qup/core-only");
	check(qup_resources_get(&qup)==ENOENT&&!qup.resources&&!qup.core_clk&&
		!qup.iface_clk,"fail and roll back when the interface clock is missing");
	test->qup_dev.of.node=fdt_path_offset(test->tree,"/qup/iface-only");
	check(qup_resources_get(&qup)==ENOENT&&!qup.resources&&!qup.core_clk&&
		!qup.iface_clk,"fail without leaking when the core clock is missing");
	test->qup_dev.of.node=fdt_path_offset(test->tree,"/qup/no-icc");
	check(!qup_resources_get(&qup)&&qup.resources&&!qup.icc&&
		!qup_set_bandwidth(&qup,100000,4),
		"treat a missing interconnect path as optional");
	qup_resources_put(&qup);
	test->qup_dev.of.node=fdt_path_offset(test->tree,"/qup/bad-icc");
	check(qup_resources_get(&qup)==EINVAL&&!qup.resources&&!qup.core_clk&&
		!qup.iface_clk,"propagate a malformed interconnect binding");
	{
		qup_i2c controller={0};
		device probe_dev={0};
		unsigned votes_before=test->icc_vote_calls[0];
		uint32_t expected_peak=(19200000U*8U+999U)/1000U;
		if(!qup_node_device(test,"/qup/i2c-probe",&probe_dev)){
			check(false,"construct the QUP I2C probe fixture");
		}else{
			probe_dev.res=&res;
			probe_dev.data=&controller;
			qup_device probe_resources={0};
			int resource_r=qup_init(&probe_resources,&probe_dev,&qup_v2);
			if(!resource_r)resource_r=qup_resources_get(&probe_resources);
			uint32_t source_hz=probe_resources.core_clk?
				(uint32_t)clk_get_rate(probe_resources.core_clk):0;
			bool resources_ok=!resource_r&&probe_resources.icc&&
				probe_resources.core_clk&&probe_resources.iface_clk&&
				source_hz==19200000U;
			if(!resources_ok)log_error(
				"QUP I2C probe resources: result=%d core=%u iface=%u icc=%u source=%u",
				resource_r,probe_resources.core_clk!=NULL,
				probe_resources.iface_clk!=NULL,probe_resources.icc!=NULL,
				source_hz
			);
			check(resources_ok,
				"QUP I2C probe fixture resolves both clocks and its interconnect");
			if(resources_ok){
				uint32_t bus_hz=0,clock_control=0;
				int enable_r=qup_enable(&probe_resources);
				if(!enable_r)qup_disable(&probe_resources);
				check(!enable_r&&!probe_resources.clocks_on,
					"QUP I2C probe fixture enables and releases both clocks");
				int pinctrl_r=pinctrl_apply_default(&probe_dev);
				check(pinctrl_r==0||pinctrl_r==ENOENT,
					"QUP I2C probe fixture accepts its optional default pinctrl");
				controller.dev=&probe_dev;
				int bam_r=qup_i2c_bam_init(&controller);
				check(!bam_r&&!controller.dma_enabled,
					"QUP I2C probe fixture accepts an absent optional BAM binding");
				int property_r=of_read_u32(&probe_dev.of,"clock-frequency",&bus_hz);
				check(!property_r&&bus_hz==100000U,
					"QUP I2C probe fixture reads its bus frequency");
				int clock_r=qup_i2c_clock_control(source_hz,bus_hz,&clock_control);
				check(!clock_r,
					"QUP I2C probe fixture calculates its bus clock control");
				unsigned direct_votes_before=test->icc_vote_calls[0];
				test->fail_bandwidth=true;
				int bandwidth_r=qup_set_bandwidth(&probe_resources,source_hz,8U);
				test->fail_bandwidth=false;
				bool direct_vote_ok=bandwidth_r==EIO&&
					test->icc_vote_calls[0]==direct_votes_before+1&&
					test->icc_max_peak[0]==expected_peak;
				if(!direct_vote_ok)log_error(
					"QUP direct bandwidth failure: result=%d votes=%u/%u peak=%u/%u",
					bandwidth_r,test->icc_vote_calls[0],direct_votes_before+1,
					test->icc_max_peak[0],expected_peak
				);
				check(direct_vote_ok,
					"QUP I2C probe fixture injects failure at its source-clock bandwidth vote");
			}
			qup_resources_put(&probe_resources);
			votes_before=test->icc_vote_calls[0];
			test->fail_bandwidth=true;
			r=qup_i2c_probe(&probe_dev);
			test->fail_bandwidth=false;
				bool probe_vote_ok=r==EIO&&test->icc_vote_calls[0]==votes_before+1&&
				test->icc_max_peak[0]==expected_peak&&
				test->clocks[0].enable_count==0&&
					test->clocks[1].enable_count==0;
				if(!probe_vote_ok)log_error(
					"QUP I2C probe fixture: result=%d votes=%u/%u peak=%u/%u clocks=%u/%u",
					r,test->icc_vote_calls[0],votes_before+1,
					test->icc_max_peak[0],expected_peak,
					test->clocks[0].enable_count,test->clocks[1].enable_count
				);
				check(probe_vote_ok,
				"QUP I2C probe votes its source-clock bandwidth and releases resources on failure");
		}
	}
	r=failed?EIO:0;
out:
	if(test){
		qup_resources_put(&qup);
		qup_fixture_free(test);
		free(test);
	}
	free(mmio);
	free(mmio2);
	log_info("=== Qualcomm QUP self test: %u passed, %u failed ===",passed,failed);
	#undef check
	return failed?EIO:r;
}

REGISTER_DRIVER_SELFTEST(qcom_qup,"qcom-qup","Qualcomm QUP self test",
	qcom_qup_selftest,SELFTEST_DEFAULT);
