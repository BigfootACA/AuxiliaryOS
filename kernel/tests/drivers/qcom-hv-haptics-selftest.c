/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-hv-haptics-test"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<kernel/core/log.h>
#include<kernel/soc/spmi.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/input/qcom-hv-haptics.h"

typedef struct hv_fake{
	uint8_t regs[256];
	unsigned starts,stops;
	unsigned fail_addr;
	bool busy_sticky;
}hv_fake;

static int hv_fake_read(spmi_controller*controller,uint8_t opcode,
	uint8_t sid,uint16_t address,uint8_t*buffer,size_t length){
	hv_fake*f=controller->private;
	(void)opcode;(void)sid;
	if((unsigned)address+length>sizeof(f->regs))return ERANGE;
	if(address==f->fail_addr)return EIO;
	if(address==0x4c&&f->busy_sticky){
		buffer[0]=BIT(7);
		return 0;
	}
	memcpy(buffer,f->regs+address,length);
	return 0;
}

static int hv_fake_write(spmi_controller*controller,uint8_t opcode,
	uint8_t sid,uint16_t address,const uint8_t*buffer,size_t length){
	hv_fake*f=controller->private;
	(void)opcode;(void)sid;
	if((unsigned)address+length>sizeof(f->regs))return ERANGE;
	if(address==f->fail_addr)return EIO;
	memcpy(f->regs+address,buffer,length);
	if(address==0x4c&&(buffer[0]&BIT(7)))f->starts++;
	if(address==0x4c&&!(buffer[0]&BIT(7)))f->stops++;
	return 0;
}

static int hv_fixture_tree(void*memory,size_t size,bool downstream){
	fdt tree=memory;
	int intc;
	const fdt32_t reg_main[]={cpu_to_fdt32(0x100),cpu_to_fdt32(0x200)};
	const fdt32_t reg_down[]={cpu_to_fdt32(0x100),cpu_to_fdt32(0x200),cpu_to_fdt32(0x300)};
	const fdt32_t irq[]={cpu_to_fdt32(1)};
	static const char names[]={
		'c','f','g',0,'p','t','n',0,
	};
	static const char main_compat[]="qcom,pmih0108-haptics\0qcom,spmi-haptics\0";
	if(fdt_create_empty_tree(tree,size)||
		(intc=fdt_add_subnode(tree,0,"intc"))<0||
		fdt_setprop_u32(tree,intc,"phandle",1)||
		fdt_setprop_u32(tree,intc,"#interrupt-cells",1)||
		fdt_setprop_empty(tree,intc,"interrupt-controller")||
		fdt_setprop_u32(tree,0,"interrupt-parent",1)||
		fdt_setprop_string(tree,0,"compatible",downstream?"qcom,hv-haptics":"qcom,pmih0108-haptics")||
		(!downstream&&fdt_setprop(tree,0,"compatible",main_compat,sizeof(main_compat)))||
		fdt_setprop(tree,0,"reg",downstream?reg_down:reg_main,downstream?sizeof(reg_down):sizeof(reg_main))||
		fdt_setprop(tree,0,"interrupts",irq,sizeof(irq))||
		fdt_setprop_string(tree,0,"interrupt-names","fifo-empty"))return EINVAL;
	if(downstream){
		if(fdt_setprop_u32(tree,0,"qcom,vmax-mv",6667)||
			fdt_setprop_u32(tree,0,"qcom,drv-sig-shape",1))return EINVAL;
	}else if(fdt_setprop(tree,0,"reg-names",names,sizeof(names))||
		fdt_setprop_u32(tree,0,"qcom,vmax-microvolt",6650000))return EINVAL;
	return fdt_setprop_u32(tree,0,"qcom,lra-period-us",downstream?6667:6665);
}

static int qcom_hv_haptics_selftest(void){
	uint8_t*storage=zalloc(4096);
	fdt tree=storage;
	of_node node;
	qcom_hv_hap_config config;
	unsigned passed=0,failed=0;
	#define check(c,...) do{if(c)passed++;else{failed++;log_error("FAIL: %s",#c);}}while(0)
	if(!storage)return ENOMEM;
	check(!hv_fixture_tree(storage,4096,false));
	node=(of_node){.fdt=&tree,.node=0};
	int r=qcom_hv_hap_parse(&node,&config);
	check(!r&&config.cfg==0x100&&
		config.ptn==0x200&&config.vmax_uv==6650000&&
		config.lra_period_us==6665);
	memzero(storage,4096);
	check(!hv_fixture_tree(storage,4096,true));
	node=(of_node){.fdt=&tree,.node=0};
	r=qcom_hv_hap_parse(&node,&config);
	check(!r&&config.has_hbst&&
		config.hbst==0x300&&config.vmax_uv==6650000&&
		config.lra_period_us==6665);
	check(fdt_setprop_u32(tree,0,"qcom,drv-sig-shape",0)==0&&
		qcom_hv_hap_parse(&node,&config)==ENOTSUP);
	check(fdt_setprop_u32(tree,0,"qcom,drv-sig-shape",1)==0);
	check(fdt_setprop_empty(tree,0,"qcom,use-erm")==0&&
		qcom_hv_hap_parse(&node,&config)==ENOTSUP,
		"reject an ERM boolean even when it has zero cells");
	check(fdt_delprop(tree,0,"qcom,use-erm")==0);
	check(fdt_setprop_empty(tree,0,"qcom,hbst-ovp-trim")==0&&
		qcom_hv_hap_parse(&node,&config)==ENOTSUP,
		"reject the unsupported HAP530 OVP trim boolean");
	check(fdt_delprop(tree,0,"qcom,hbst-ovp-trim")==0);
	{
		const fdt32_t oversized[]={cpu_to_fdt32(1),cpu_to_fdt32(1)};
		check(fdt_setprop(tree,0,"qcom,drv-sig-shape",oversized,
			sizeof(oversized))==0&&qcom_hv_hap_parse(&node,&config)==EINVAL,
			"reject an oversized downstream scalar property");
	}
	{
		static const spmi_controller_ops ops={
			.read=hv_fake_read,.write=hv_fake_write,
		};
		hv_fake fake={.fail_addr=UINT_MAX};
		spmi_controller controller;
		device*controller_dev=zalloc(sizeof(*controller_dev));
		qcom_hv_haptics*h=zalloc(sizeof(*h));
		input_ff_effect effect={
			.type=FF_RUMBLE,.id=-1,.replay={.length=20},
			.u.rumble={.strong_magnitude=32768,.weak_magnitude=0},
		};
		if(!controller_dev||!h){
			free(controller_dev);free(h);
			failed++;
			goto backend_done;
		}
		memzero(&controller,sizeof(controller));
		strcpy(controller.name,"hv-haptics-test");
		controller.dev=controller_dev;
		controller.node=(of_node){.fdt=&tree,.node=0};
		controller.ops=&ops;
		controller.private=&fake;
		check(!spmi_controller_register(&controller));
		h->cfg=(spmi_device){.controller=&controller,.sid=0};
		h->ptn=h->cfg;
		h->config.vmax_uv=6650000;
		h->config.lra_period_us=6665;
		h->hw_vmax_uv=6650000;
		mutex_init(&h->lock,"hv-haptics-test");
		completion_init(&h->wake,"hv-haptics-test");
		h->input=(input_dev){.driver_data=h};
#ifdef HV_HAP_REVIEW_API
		h->input.evdev_mode=0600;
#endif
		check(!input_set_capability(&h->input,EV_FF,FF_RUMBLE));
		check(!input_ff_create(&h->input,HV_HAP_EFFECTS));
		h->input.ff->upload=qcom_hv_hap_upload;
		h->input.ff->playback=qcom_hv_hap_playback;
#ifdef HV_HAP_REVIEW_API
		check(h->input.evdev_mode==0600,
			"protect the HAP530 evdev node from group and other access");
		fake.regs[0x01]=5;
		fake.regs[0x0b]=3;
		check(!qcom_hv_hap_validate_module(h),
			"validate HAP530 revision and HPWR status from the downstream map");
#endif
		check(!input_ff_upload(&h->input,&effect,h)&&effect.id==0);
		check(!qcom_hv_hap_playback(&h->input,0,1)&&h->playing&&
			fake.starts==1&&h->amplitude==127&&fake.regs[0x48]==133&&
			fake.regs[0x5c]==5&&fake.regs[0x5d]==0x35&&fake.regs[0x26]==127,
			"program HAP530 VMAX, LRA period and direct amplitude before play");
		check(qcom_hv_hap_step(h,timer_read_milliseconds()+20)==0&&
			!h->playing&&fake.stops==1,
			"stop clears HAP530 PLAY and observes the stopped state");
		check(qcom_hv_hap_playback(&h->input,0,1)==EAGAIN);
		h->cooldown_until_ms=0;
		check(!qcom_hv_hap_playback(&h->input,0,1));
		fake.regs[0x0c]=BIT(2);
		check(qcom_hv_hap_step(h,timer_read_milliseconds())==EIO&&
			h->fault&&!h->playing,
			"HAP530 fault status stops the actuator and latches fault");
		check(qcom_hv_hap_playback(&h->input,0,1)==EIO);
#ifdef HV_HAP_REVIEW_API
		h->fault=false;
		h->playing=false;
		h->cooldown_until_ms=0;
		check(!qcom_hv_hap_playback(&h->input,0,1),
			"restart the fixture before sticky-busy stop coverage");
		fake.busy_sticky=true;
		check(qcom_hv_hap_playback(&h->input,0,0)==EIO&&h->playing&&h->fault,
			"sticky busy stop returns an error and retains the fault state");
		fake.busy_sticky=false;
		fake.regs[0x4c]=0;
		fake.regs[0x0c]=0;
		h->playing=false;
		h->fault=false;
		h->cooldown_until_ms=0;
		check(!qcom_hv_hap_suspend(h)&&h->suspended,
			"suspend quiesces the actuator");
		check(qcom_hv_hap_playback(&h->input,0,1)==EHOSTDOWN,
			"suspended haptics rejects a new start");
		check(!qcom_hv_hap_resume(h)&&!h->suspended,
			"resume revalidates an idle HAP530 module");
		check(!qcom_hv_hap_quiesce(h)&&h->quiescing&&
			qcom_hv_hap_playback(&h->input,0,1)==ENODEV,
			"quiesce blocks starts after shutdown");
#endif
		input_ff_destroy(&h->input);
		check(!spmi_controller_unregister(&controller));
		free(controller_dev);
		free(h);
	backend_done:;
	}
	log_info("HAP530 DT/backend self test done: %u passed, %u failed",passed,failed);
	free(storage);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_hv_haptics,"qcom-hv-haptics",
	"HAP530 direct binding parser",qcom_hv_haptics_selftest,SELFTEST_DEFAULT);
