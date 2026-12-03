/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "qcom-hv-haptics-test"
#include<defines.h>
#include<errno.h>
#include<libfdt.h>
#include<sys/stat.h>
#include<stdio.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/soc/spmi.h>
#include<kernel/soc/qcom/pmic.h>
#include<kernel/time/timer.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/interaction/input/core/evdev-private.h"
#include"../../drivers/interaction/input/qcom-hv-haptics.h"

typedef struct hv_fake{
	uint8_t regs[0x120];
	unsigned starts,stops,play_enables,play_disables;
	unsigned module_enables,module_disables;
	unsigned fail_addr;
	bool busy_sticky,hpwr_stuck;
	bool fail_module_write,fail_start_write,fail_stop_write;
}hv_fake;

static int hv_fake_read(spmi_controller*controller,uint8_t opcode,
	uint8_t sid,uint16_t address,uint8_t*buffer,size_t length){
	hv_fake*f=controller->private;
	(void)opcode;(void)sid;
	if((unsigned)address+length>sizeof(f->regs))return ERANGE;
	if(address==f->fail_addr)return EIO;
	if(address==0x0b&&f->hpwr_stuck){
		buffer[0]=3;
		return 0;
	}
	if(f->busy_sticky&&(address==0x4c||address==0x0a)){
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
	if(address==0x46&&(buffer[0]&BIT(7))&&f->fail_module_write)return EIO;
	if(address==0x4c&&(buffer[0]&BIT(7))&&f->fail_start_write)return EIO;
	if(address==0x4c&&!(buffer[0]&BIT(7))&&f->fail_stop_write)return EIO;
	memcpy(f->regs+address,buffer,length);
	if(address==0x4c&&(buffer[0]&BIT(7)))f->starts++,f->play_enables++;
	if(address==0x4c&&!(buffer[0]&BIT(7)))f->stops++,f->play_disables++;
	if(address==0x46){
		if(buffer[0]&BIT(7))f->module_enables++;
		else f->module_disables++;
		f->regs[0x0b]=(buffer[0]&BIT(7))?3:0;
	}
	return 0;
}

static const spmi_controller_ops hv_fake_ops={
	.read=hv_fake_read,.write=hv_fake_write,
};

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

typedef struct hv_probe_fixture{
	uint8_t storage[16384];
	fdt tree;
	hv_fake fake;
	spmi_controller controller;
	irq_chip irq_chip;
	irq_domain*domain;
	device*pmic;
	device*hap;
	int controller_node,pmic_node,hap_node,intc_node;
}hv_probe_fixture;

static int hv_probe_make_device(hv_probe_fixture*f,int node,const char*id,
	const driver*driver,device**out){
	of_match*match=NULL;
	of_node of;
	device*dev;
	if(!f||!driver||!out)return EINVAL;
	if(!driver_find_by_node(f->tree,node,&match))return ENODEV;
	of=(of_node){.fdt=&f->tree,.node=node,.match=match};
	if(!(dev=device_create_by_driver(driver)))return ENOMEM;
	if(device_fill_of_node(dev,&of)){free(dev->data);free(dev);return errno?:EINVAL;}
	strlcpy(dev->id,id,sizeof(dev->id));
	if(device_register(drv_system,dev)){
		device_mem_free_all(dev);
		free(dev->data);
		free(dev);
		return errno?:EINVAL;
	}
	*out=dev;
	return 0;
}

static void hv_probe_drop_device(device*dev){
	if(!dev)return;
	if(dev->status==DEVICE_STARTED)(void)driver_call_remove(dev);
	if(dev->parent||dev->unregistering)(void)device_unregister(dev);
	device_mem_free_all(dev);
	free(dev->data);
	free(dev);
}

static int hv_probe_fixture_init(hv_probe_fixture*f){
	const fdt32_t hap_reg[]={cpu_to_fdt32(0x100),cpu_to_fdt32(0x200),cpu_to_fdt32(0x300)};
	const fdt32_t irq[]={cpu_to_fdt32(1)};
	const fdt32_t extended_irq[]={cpu_to_fdt32(1),cpu_to_fdt32(1)};
	uint8_t type=0x51,subtype=COMMON_SUBTYPE,revision[]={0,2,1,3};
	if(!f)return EINVAL;
	memzero(f,sizeof(*f));
	f->tree=f->storage;
	if(fdt_create_empty_tree(f->tree,sizeof(f->storage)))return EINVAL;
	f->fake.fail_addr=UINT_MAX;
	if((f->intc_node=fdt_add_subnode(f->tree,0,"intc"))<0||
		fdt_setprop_u32(f->tree,f->intc_node,"phandle",1)||
		fdt_setprop_u32(f->tree,f->intc_node,"#interrupt-cells",1)||
		fdt_setprop_empty(f->tree,f->intc_node,"interrupt-controller")||
		fdt_setprop_u32(f->tree,0,"interrupt-parent",1)||
		(f->controller_node=fdt_add_subnode(f->tree,0,"spmi@0"))<0||
		(f->pmic_node=fdt_add_subnode(f->tree,f->controller_node,"pmic@0"))<0||
		fdt_setprop_string(f->tree,f->pmic_node,"compatible","qcom,spmi-pmic")||
		fdt_setprop_u32(f->tree,f->pmic_node,"reg",0)||
		(f->hap_node=fdt_add_subnode(f->tree,f->pmic_node,"haptics@100"))<0||
		fdt_setprop_string(f->tree,f->hap_node,"compatible","qcom,hv-haptics")||
		fdt_setprop(f->tree,f->hap_node,"reg",hap_reg,sizeof(hap_reg))||
		fdt_setprop(f->tree,f->hap_node,"interrupts",irq,sizeof(irq))||
		fdt_setprop(f->tree,f->hap_node,"interrupts-extended",extended_irq,sizeof(extended_irq))||
		fdt_setprop_string(f->tree,f->hap_node,"interrupt-names","fifo-empty")||
		fdt_setprop_u32(f->tree,f->hap_node,"qcom,vmax-mv",6650)||
		fdt_setprop_u32(f->tree,f->hap_node,"qcom,lra-period-us",6667)||
		fdt_setprop_u32(f->tree,f->hap_node,"qcom,drv-sig-shape",1))return EINVAL;
	/* libfdt may relocate offsets while adding later nodes; resolve them now. */
	if((f->intc_node=fdt_path_offset(f->tree,"/intc"))<0||
		(f->controller_node=fdt_path_offset(f->tree,"/spmi@0"))<0||
		(f->pmic_node=fdt_path_offset(f->tree,"/spmi@0/pmic@0"))<0||
		(f->hap_node=fdt_path_offset(f->tree,"/spmi@0/pmic@0/haptics@100"))<0)
		return EINVAL;
	f->fake.regs[0x00]=0x50;
	f->fake.regs[0x01]=5;
	f->fake.regs[0x02]=0xff;
	f->fake.regs[0x0b]=3;
	f->fake.regs[0x101]=revision[0];
	f->fake.regs[0x102]=revision[1];
	f->fake.regs[0x103]=revision[2];
	f->fake.regs[0x104]=type;
	f->fake.regs[0x105]=subtype;
	f->controller=(spmi_controller){
		.dev=NULL,.node={.fdt=&f->tree,.node=f->controller_node},
		.ops=&hv_fake_ops,
		.private=&f->fake,.max_transfer=SPMI_DEFAULT_MAX_TRANSFER,
	};
	f->controller.dev=zalloc(sizeof(*f->controller.dev));
	if(!f->controller.dev)return ENOMEM;
	f->controller.dev->of=(of_node){.fdt=&f->tree,.node=f->controller_node};
	strlcpy(f->controller.name,"hv-probe-test",sizeof(f->controller.name));
	spinlock_init(&f->controller.lock);
	if(spmi_controller_register(&f->controller))return EIO;
	f->irq_chip=(irq_chip){.name="hv-probe-intc"};
	f->domain=irq_domain_create("hv-probe-intc",f->tree,f->intc_node,32,
		&f->irq_chip,NULL,NULL,NULL,IRQ_DOMAIN_IDENTITY);
	if(!f->domain)return errno?:ENOMEM;
	return 0;
}

static void hv_probe_fixture_destroy(hv_probe_fixture*f){
	if(!f)return;
	hv_probe_drop_device(f->hap);
	hv_probe_drop_device(f->pmic);
	if(f->domain){
		irq_domain_dispose_mappings(f->domain);
		irq_domain_remove(f->domain);
		f->domain=NULL;
	}
	if(f->controller.registered)(void)spmi_controller_unregister(&f->controller);
	free(f->controller.dev);
	f->controller.dev=NULL;
}

static __attribute__((noinline)) void hv_probe_path_checks(unsigned*passed,unsigned*failed){
	hv_probe_fixture*fixture=zalloc(sizeof(*fixture));
	const driver*pmic_driver,*hap_driver;
	qcom_hv_haptics*h;
	input_ff_effect effect={
		.type=FF_RUMBLE,.id=-1,.replay={.length=250},
		.u.rumble={.strong_magnitude=32768},
	};
	int r;
	#define probe_check(c,...) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",#__VA_ARGS__);}}while(0)
	if(!fixture||hv_probe_fixture_init(fixture)){
		(*failed)++;
		free(fixture);
		return;
	}
	pmic_driver=driver_find_by_id("qcom-spmi-pmic");
	hap_driver=driver_find_by_id("qcom-hv-haptics");
	probe_check(pmic_driver&&hap_driver,"find HAP530 and PMIC drivers for probe checks");
	if(!pmic_driver||!hap_driver)goto out;
	r=hv_probe_make_device(fixture,fixture->pmic_node,"hv-probe-pmic",pmic_driver,&fixture->pmic);
	probe_check(!r,"publish the PMIC provider for a HAP530 probe");
	if(r)goto out;
	r=driver_call_probe(fixture->pmic);
	probe_check(!r,"validate the HAP530 module revision through the PMIC parent");
	if(r)goto out;
	r=hv_probe_make_device(fixture,fixture->hap_node,"hv-probe-haptics",hap_driver,&fixture->hap);
	probe_check(!r,"publish the HAP530 device for production evdev checks");
	if(r)goto out;
	r=driver_call_probe(fixture->hap);
	if(r)log_error("HAP probe returned %s",strerror(r));
	probe_check(!r,"bind the HAP530 backend after hardware validation");
	if(r)goto out;
	h=fixture->hap->data;
	{
		evdev_device*evdev=(evdev_device*)h->input.evdev_data;
		file*node=NULL;
		char path[FILE_PATH_MAX];
		probe_check(evdev&&snprintf(path,sizeof(path),"/dev/%s",evdev->name)<(int)sizeof(path)&&
			!file_open(NULL,&node,path,FILE_PATH),
			"publish the HAP530 evdev node");
		if(node){
			probe_check((file_get_mode(node)&07777)==0600,
				"protect the HAP530 evdev node for every open");
			file_close(node);
		}
	}
	probe_check(!input_ff_upload(&h->input,&effect,fixture),
		"upload a pulse before remove quiesce");
	if(effect.id>=0)probe_check(!qcom_hv_hap_playback(&h->input,(unsigned)effect.id,1),
		"start the HAP530 actuator before a sticky stop");
	fixture->fake.busy_sticky=true;
	r=driver_call_remove(fixture->hap);
	probe_check(r==EIO,"return the stop error when remove cannot quiesce HAP530");
	probe_check(h->registered&&h->worker_started&&h->playing&&h->fault,
		"retain the registered worker and latched fault after a failed remove");
	fixture->fake.busy_sticky=false;
	r=driver_call_remove(fixture->hap);
	probe_check(!r&&!h->registered&&!h->playing,
		"retry remove after the HAP530 stop path recovers");
out:
	hv_probe_fixture_destroy(fixture);
	free(fixture);
	#undef probe_check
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
		check(!input_set_capability(&h->input,EV_FF,FF_RUMBLE));
		check(!input_ff_create(&h->input,HV_HAP_EFFECTS));
		h->input.ff->upload=qcom_hv_hap_upload;
		h->input.ff->playback=qcom_hv_hap_playback;
		check(!input_ff_upload(&h->input,&effect,h)&&effect.id==0);
		check(!qcom_hv_hap_playback(&h->input,0,1)&&h->playing&&
			fake.starts==1&&fake.module_enables==1&&h->amplitude==127&&
			fake.regs[0x46]==BIT(7)&&fake.regs[0x48]==133&&
			fake.regs[0x49]==1&&fake.regs[0x5c]==5&&
			fake.regs[0x5d]==0x35&&fake.regs[0x26]==127,
			"program and enable the HAP530 sine direct-drive path");
		check(qcom_hv_hap_step(h,timer_read_milliseconds()+20)==0&&
			!h->playing&&!fake.regs[0x4c]&&!fake.regs[0x46]&&
			!(fake.regs[0x0b]&3)&&fake.play_disables==1&&
			fake.module_disables==1,
			"stop clears PLAY, disables the module and confirms power-down");
		check(qcom_hv_hap_playback(&h->input,0,1)==EAGAIN);
		h->cooldown_until_ms=0;
		fake.fail_module_write=true;
		check(qcom_hv_hap_playback(&h->input,0,1)==EIO&&!h->playing&&
			h->fault&&fake.starts==1&&fake.module_disables==2,
			"return a module-enable failure after proving cutoff");
		fake.fail_module_write=false;
		h->fault=false;
		h->cooldown_until_ms=0;
		fake.fail_start_write=true;
		fake.fail_stop_write=true;
		check(qcom_hv_hap_playback(&h->input,0,1)==EIO&&h->playing&&h->fault,
			"retain cutoff retry state when start and cleanup both fail");
		fake.fail_stop_write=false;
		check(!qcom_hv_hap_playback(&h->input,0,0)&&!h->playing,
			"retry the cleanup cutoff after a failed start");
		fake.fail_start_write=false;
		h->fault=false;
		h->cooldown_until_ms=0;
		check(!qcom_hv_hap_playback(&h->input,0,1));
		fake.regs[0x0c]=BIT(2);
		check(qcom_hv_hap_step(h,timer_read_milliseconds())==EIO&&
			h->fault&&!h->playing,
			"HAP530 fault status stops the actuator and latches fault");
		check(qcom_hv_hap_playback(&h->input,0,1)==EIO);
		h->fault=false;
		h->playing=false;
		h->cooldown_until_ms=0;
		check(!qcom_hv_hap_playback(&h->input,0,1),
			"restart the fixture before sticky-busy stop coverage");
		fake.busy_sticky=true;
		check(qcom_hv_hap_playback(&h->input,0,0)==EIO&&h->playing&&h->fault,
			"sticky busy stop returns an error and retains the fault state");
		fake.busy_sticky=false;
		check(!qcom_hv_hap_playback(&h->input,0,0)&&!h->playing,
			"retry stop after PLAY reports quiescent");
		h->playing=false;
		h->fault=false;
		h->cooldown_until_ms=0;
		fake.regs[0x0c]=0;
		check(!qcom_hv_hap_playback(&h->input,0,1));
		fake.hpwr_stuck=true;
		check(qcom_hv_hap_playback(&h->input,0,0)==EIO&&h->playing&&h->fault,
			"retain the active latch until module power-down is confirmed");
		fake.hpwr_stuck=false;
		check(!qcom_hv_hap_playback(&h->input,0,0)&&!h->playing,
			"retry stop after module power-down recovers");
		h->fault=false;
		h->cooldown_until_ms=0;
		h->quiescing=true;
		check(qcom_hv_hap_playback(&h->input,0,1)==ENODEV,
			"quiescing HAP530 rejects a new start");
		check(h->quiescing&&!h->playing&&!h->fault,
			"quiesce retains an idle actuator and its clean state");
		input_ff_destroy(&h->input);
		check(!spmi_controller_unregister(&controller));
		free(controller_dev);
		free(h);
	backend_done:;
	}
	hv_probe_path_checks(&passed,&failed);
	log_info("HAP530 DT/backend self test done: %u passed, %u failed",passed,failed);
	free(storage);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(qcom_hv_haptics,"qcom-hv-haptics",
	"HAP530 direct binding parser",qcom_hv_haptics_selftest,SELFTEST_DEFAULT);
