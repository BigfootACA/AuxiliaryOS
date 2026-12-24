/* SPDX-License-Identifier: GPL-2.0-only */
#include<kernel/remoteproc/remoteproc.h>
#include<string.h>
#include<stdlib.h>
#include<kernel/core/driver.h>
#include<kernel/core/kexec.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/mm/pinned.h>
#include<kernel/tests/selftest.h>
#include<stdio.h>

static int load(remoteproc*rproc,const firmware*fw){(void)rproc;(void)fw;return 0;}
static bool test_firmware_available;
static bool test_autoboot_defer;
static const uint8_t test_firmware_data[]="x";
static unsigned test_start_count,test_stop_count;
static int test_stop_error;
static unsigned test_stop_failures;
static unsigned test_subdev_stop_count;
static int test_subdev_stop_error;
static bool test_subdev_last_crashed;

static int stop_test_subdev(remoteproc_subdev*subdevice,bool crashed){
	(void)subdevice;
	test_subdev_stop_count++;
	test_subdev_last_crashed=crashed;
	return test_subdev_stop_error;
}

static remoteproc_subdev test_subdev={.stop=stop_test_subdev};

static int request_test_firmware(remoteproc*rproc,const firmware**out,
	const char*name){
	(void)rproc;
	if(test_autoboot_defer)return EPROBE_DEFER;
	if(!test_firmware_available||
		(strcmp(name,"unused.mdt")&&strcmp(name,"corrected.mdt")))return ENOENT;
	firmware*firmware=zalloc(sizeof(*firmware));
	if(!firmware)return ENOMEM;
	firmware->data=test_firmware_data,firmware->size=sizeof(test_firmware_data)-1U;
	*out=firmware;
	return 0;
}

static int start_test_firmware(remoteproc*rproc){
	(void)rproc;
	test_start_count++;
	return 0;
}

static int stop_test_firmware(remoteproc*rproc){
	(void)rproc;
	test_stop_count++;
	if(test_stop_failures){
		test_stop_failures--;
		return EIO;
	}
	return test_stop_error;
}

static const remoteproc_ops ops={
	.request_firmware=request_test_firmware,
	.load=load,.start=start_test_firmware,.stop=stop_test_firmware,
};

typedef struct remoteproc_handoff_test_backend{
	bool devices_offline;
	unsigned commits;
}remoteproc_handoff_test_backend;

static int remoteproc_handoff_test_prepare(kexec_plan*plan,void*context){
	remoteproc_handoff_test_backend*backend=context;
	int r;
	(void)plan;
	if((r=device_handoff_take_offline())==0)backend->devices_offline=true;
	return r;
}

static int remoteproc_handoff_test_quiesce(kexec_plan*plan,void*context){
	(void)plan;(void)context;
	return 0;
}

static void remoteproc_handoff_test_rollback(kexec_plan*plan,void*context){
	remoteproc_handoff_test_backend*backend=context;
	(void)plan;
	if(backend->devices_offline)device_handoff_bring_online();
	backend->devices_offline=false;
}

static void remoteproc_handoff_test_release(kexec_plan*plan,void*context){
	remoteproc_handoff_test_backend*backend=context;
	(void)plan;
	if(backend->devices_offline)device_handoff_bring_online();
	backend->devices_offline=false;
}

static void remoteproc_handoff_test_commit(kexec_plan*plan,void*context){
	remoteproc_handoff_test_backend*backend=context;
	(void)plan;
	backend->commits++;
}

static const kexec_backend_ops remoteproc_handoff_test_ops={
	.name="remoteproc-handoff-selftest",
	.capabilities=KEXEC_BACKEND_ARM64_CONTINUATION|KEXEC_BACKEND_EL1|KEXEC_BACKEND_EL2|
		KEXEC_BACKEND_STOP_CPUS|KEXEC_BACKEND_STOP_DMA|KEXEC_BACKEND_STOP_TASKS|
		KEXEC_BACKEND_STOP_IRQS|KEXEC_BACKEND_MMU_OFF,
	.prepare=remoteproc_handoff_test_prepare,
	.quiesce=remoteproc_handoff_test_quiesce,
	.rollback=remoteproc_handoff_test_rollback,
	.release=remoteproc_handoff_test_release,
	.commit=remoteproc_handoff_test_commit,
};

static int remoteproc_handoff_test_plan(kexec_plan**out,mm_pinned_region**memory,
	remoteproc_handoff_test_backend*backend){
	kexec_target target;
	int r;
	if(!out||!memory||!backend)return EINVAL;
	*out=NULL,*memory=NULL;
	if(!(*memory=mm_pinned_alloc(1)))return errno?:ENOMEM;
	uint64_t physical=mm_pinned_phys(*memory);
	target=(kexec_target){
		.kind=KEXEC_ENTRY_ARM64_CONTINUATION,
		.level=KEXEC_LEVEL_EL1,
		.pc=physical,
		.sp=physical+2U*PAGE_SIZE,
	};
	*out=kexec_plan_create(&target);
	if(!*out){
		r=errno?:ENOMEM;
		goto fail;
	}
	r=kexec_plan_preserve(*out,*memory,0,2U*PAGE_SIZE,
		KEXEC_MEMORY_READ|KEXEC_MEMORY_WRITE|KEXEC_MEMORY_EXECUTE);
	if(r)goto fail;
	return 0;
fail:
	if(*out)(void)kexec_plan_destroy(*out);
	mm_pinned_unref(*memory);
	*out=NULL,*memory=NULL;
	return r;
}

static __attribute__((noinline)) void test_remoteproc_handoff_refs(unsigned*passed,unsigned*failed){
	device dev={0};
	remoteproc rproc={0};
	mm_pinned_region*memory=NULL;
	kexec_plan*plan=NULL;
	remoteproc_handoff_test_backend backend={0};
	unsigned stop_before;
	int error;
	#define handoff_check(c,s) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",s);}}while(0)
	test_firmware_available=true;
	test_stop_error=0;
	test_stop_failures=0;
	test_start_count=test_stop_count=0;
	error=remoteproc_init(&rproc,&dev,"remoteproc-handoff-reference",&ops,"unused.mdt",NULL,false);
	if(!error)error=remoteproc_register(&rproc);
	handoff_check(!error,"register the handoff reference processor");
	if(error)goto out;
	error=remoteproc_boot(&rproc);
	handoff_check(!error&&remoteproc_get_state(&rproc)==REMOTEPROC_RUNNING&&rproc.power==1U,
		"start the handoff reference processor");
	error=remoteproc_boot(&rproc);
	handoff_check(!error&&rproc.power==2U,"take a second running power reference");
	stop_before=test_stop_count;
	error=remoteproc_handoff_test_plan(&plan,&memory,&backend);
	if(!error)error=kexec_plan_prepare(plan,&remoteproc_handoff_test_ops,&backend);
	handoff_check(error==EBUSY&&kexec_plan_get_state(plan)==KEXEC_PLAN_BUILDING&&
		!backend.commits&&remoteproc_get_state(&rproc)==REMOTEPROC_RUNNING&&
		rproc.power==2U&&!rproc.handoff.offlined&&test_stop_count==stop_before,
		"propagate a running handoff EBUSY without committing the kexec plan");
	if(plan)(void)kexec_plan_destroy(plan),plan=NULL;
	if(memory)mm_pinned_unref(memory),memory=NULL;
	error=remoteproc_shutdown(&rproc);
	handoff_check(!error&&remoteproc_get_state(&rproc)==REMOTEPROC_RUNNING&&rproc.power==1U,
		"drop one ordinary running power reference");
	error=device_handoff_take_offline();
	handoff_check(!error&&remoteproc_get_state(&rproc)==REMOTEPROC_OFFLINE&&rproc.power==0U&&
		rproc.handoff.offlined&&test_stop_count==stop_before+1U,
		"stop a single running reference for handoff");
	device_handoff_bring_online();
	handoff_check(remoteproc_get_state(&rproc)==REMOTEPROC_RUNNING&&rproc.power==1U&&
		!rproc.handoff.offlined&&!rproc.handoff_resume,
		"resume a single running reference after rollback");
	test_stop_failures=1;
	stop_before=test_stop_count;
	error=device_handoff_take_offline();
	handoff_check(error==EIO&&remoteproc_get_state(&rproc)==REMOTEPROC_RUNNING&&
		rproc.power==1U&&!rproc.handoff.offlined&&!rproc.handoff_resume&&
		test_stop_count==stop_before+2U,
		"recover a running remote after an aborted handoff stop");
	test_stop_failures=0;
	remoteproc_report_crash(&rproc,REMOTEPROC_WATCHDOG);
	error=remoteproc_boot(&rproc);
	handoff_check(!error&&remoteproc_get_state(&rproc)==REMOTEPROC_CRASHED&&rproc.power==2U,
		"take a second reference on a crashed processor");
	stop_before=test_stop_count;
	error=device_handoff_take_offline();
	handoff_check(error==EBUSY&&remoteproc_get_state(&rproc)==REMOTEPROC_CRASHED&&
		rproc.power==2U&&!rproc.handoff.offlined&&test_stop_count==stop_before,
		"preserve crashed state when a handoff reference remains");
	error=remoteproc_shutdown(&rproc);
	handoff_check(!error&&remoteproc_get_state(&rproc)==REMOTEPROC_CRASHED&&rproc.power==1U,
		"drop one crashed power reference");
	test_stop_error=EIO;
	error=rproc.handoff.offline(&rproc.handoff);
	handoff_check(error==EIO&&remoteproc_get_state(&rproc)==REMOTEPROC_CRASHED&&
		rproc.power==1U&&!rproc.handoff_resume,
		"restore crashed state and power after a failed handoff stop");
	test_stop_error=0;
	error=rproc.handoff.offline(&rproc.handoff);
	handoff_check(!error&&remoteproc_get_state(&rproc)==REMOTEPROC_OFFLINE&&rproc.power==0U&&
		!rproc.handoff_resume,"stop a single crashed reference for handoff");
	out:
	if(rproc.registered)(void)remoteproc_unregister(&rproc);
	test_stop_error=0,test_stop_failures=0;
	#undef handoff_check
}

static unsigned handoff_stop_count;
static bool handoff_load_holds,handoff_held;

static int handoff_load(remoteproc*rproc,const firmware*fw){
	(void)rproc;(void)fw;
	handoff_held=handoff_load_holds;
	return 0;
}

static int handoff_start(remoteproc*rproc){
	(void)rproc;
	return EIO;
}

static int handoff_stop(remoteproc*rproc){
	(void)rproc;
	handoff_stop_count++;
	handoff_held=false;
	return 0;
}

static bool handoff_has_resources(remoteproc*rproc){
	(void)rproc;
	return handoff_held;
}

static const remoteproc_ops handoff_ops={
	.request_firmware=request_test_firmware,
	.load=handoff_load,.start=handoff_start,.stop=handoff_stop,
	.holds_resources=handoff_has_resources,
};

static __attribute__((noinline)) void test_remoteproc_failed_handoff(unsigned*passed,unsigned*failed){
	device held_dev={0},empty_dev={0};
	remoteproc held={0},empty={0};
	bool held_ok=false,empty_ok=false;
	unsigned stop_after_boot;
	int error;
	#define handoff_result(c,s) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",s);}}while(0)
	test_firmware_available=true;
	handoff_stop_count=0,handoff_load_holds=true,handoff_held=false;
	error=remoteproc_init(&held,&held_dev,"remoteproc-handoff-held",&handoff_ops,"unused.mdt",NULL,false);
	if(!error)error=remoteproc_register(&held);
	handoff_result(!error,"register a failed processor holding resources");
	if(!error){
		error=remoteproc_boot(&held);
		handoff_result(error==EIO&&remoteproc_get_state(&held)==REMOTEPROC_FAILED&&
			!handoff_held&&handoff_stop_count==1U,
			"a failed boot rolls back resources reported by the driver");
		handoff_result(!held.handoff.offline(&held.handoff)&&handoff_stop_count==1U,
			"handoff does not stop a failed processor after rollback");
		handoff_result(!held.handoff.offline(&held.handoff)&&handoff_stop_count==1U,
			"repeated handoff does not repeat failed boot cleanup");
		held_ok=!remoteproc_unregister(&held);
		handoff_result(held_ok,"remove the held-resource handoff processor");
	}
	if(!held_ok&&held.registered)(void)remoteproc_unregister(&held);
	handoff_stop_count=0,handoff_load_holds=false,handoff_held=true;
	error=remoteproc_init(&empty,&empty_dev,"remoteproc-handoff-empty",&handoff_ops,"unused.mdt",NULL,false);
	if(!error)error=remoteproc_register(&empty);
	handoff_result(!error,"register a failed processor holding nothing");
	if(!error){
		error=remoteproc_boot(&empty);
		handoff_result(error==EIO&&remoteproc_get_state(&empty)==REMOTEPROC_FAILED&&!handoff_held,
			"a failed boot reports no retained resources");
		stop_after_boot=handoff_stop_count;
		handoff_result(!empty.handoff.offline(&empty.handoff)&&
			handoff_stop_count==stop_after_boot,
			"handoff does not stop a failed processor holding nothing");
		empty_ok=!remoteproc_unregister(&empty);
		handoff_result(empty_ok,"remove the empty-resource handoff processor");
	}
	if(!empty_ok&&empty.registered)(void)remoteproc_unregister(&empty);
	#undef handoff_result
}

struct firmware_errors{
	const char*name;
	unsigned missing;
	unsigned generic;
};

typedef struct stop_fixture{
	unsigned stop_calls;
	bool stop_fail;
	bool started;
	bool unprepared;
}stop_fixture;

static int stop_request(
	remoteproc*rproc,const firmware**out,const char*name
){
	static const uint8_t data[]={0};
	firmware*image;
	(void)rproc;
	(void)name;
	if(!out)return EINVAL;
	if(!(image=zalloc(sizeof(*image))))return ENOMEM;
	image->data=data,image->size=sizeof(data);
	*out=image;
	return 0;
}

static int stop_load(remoteproc*rproc,const firmware*fw){
	(void)rproc;
	return fw&&fw->size==1U?0:EINVAL;
}

static int stop_start(remoteproc*rproc){
	stop_fixture*fixture=rproc->private;
	fixture->started=true;
	return 0;
}

static int stop_callback(remoteproc*rproc){
	stop_fixture*fixture=rproc->private;
	fixture->stop_calls++;
	if(fixture->stop_fail)return EBUSY;
	fixture->started=false;
	return 0;
}

static void stop_unprepare(remoteproc*rproc){
	stop_fixture*fixture=rproc->private;
	fixture->unprepared=true;
}

static const remoteproc_ops stop_ops={
	.request_firmware=stop_request,
	.load=stop_load,
	.start=stop_start,
	.stop=stop_callback,
	.unprepare=stop_unprepare,
};

typedef struct rollback_subdev{
	remoteproc_subdev subdev;
	bool fail_start;
	bool fail_stop;
	bool started;
	bool unprepared;
	unsigned stop_calls;
}rollback_subdev;

static rollback_subdev*rollback_from_subdev(remoteproc_subdev*subdevice){
	return container_of(subdevice,rollback_subdev,subdev);
}

static int rollback_subdev_start(remoteproc_subdev*subdevice){
	rollback_subdev*fixture=rollback_from_subdev(subdevice);
	if(fixture->fail_start)return EIO;
	fixture->started=true;
	return 0;
}

static int rollback_subdev_stop(remoteproc_subdev*subdevice,bool crashed){
	rollback_subdev*fixture=rollback_from_subdev(subdevice);
	(void)crashed;
	fixture->stop_calls++;
	if(fixture->fail_stop)return EBUSY;
	fixture->started=false;
	return 0;
}

static void rollback_subdev_unprepare(remoteproc_subdev*subdevice){
	rollback_subdev*fixture=rollback_from_subdev(subdevice);
	fixture->started=false;
	fixture->unprepared=true;
}

static void stop_check(
	bool condition,const char*message,unsigned*passed,unsigned*failed
){
	if(condition)(*passed)++;
	else (*failed)++,log_error("FAIL: %s",message);
}

static __attribute__((noinline)) void stop_failure_test(unsigned*passed,unsigned*failed){
	device dev={0};
	remoteproc rproc;
	stop_fixture fixture={0};
	int error;

	strlcpy(dev.id,"remoteproc-stop-test",sizeof(dev.id));
	error=remoteproc_init(&rproc,&dev,"remoteproc-stop-test",&stop_ops,
		"stop-test.mdt",&fixture,false);
	if(error){
		log_error("FAIL: initialize the stop failure fixture");
		return;
	}
	stop_check(!remoteproc_register(&rproc),
		"register the stop failure fixture",passed,failed);
	if(!rproc.registered)return;
	stop_check(!remoteproc_boot(&rproc)&&fixture.started&&
		remoteproc_get_state(&rproc)==REMOTEPROC_RUNNING,
		"start the stop failure fixture",passed,failed);
	fixture.stop_fail=true;
	stop_check(remoteproc_shutdown(&rproc)==EBUSY&&fixture.stop_calls==1U&&
		fixture.started&&!fixture.unprepared&&
		remoteproc_get_state(&rproc)==REMOTEPROC_STOPPING,
		"a failed stop keeps the processor stopping with resources held",
		passed,failed);
	fixture.stop_fail=false;
	stop_check(!remoteproc_shutdown(&rproc)&&fixture.stop_calls==2U&&
		!fixture.started&&fixture.unprepared&&
		remoteproc_get_state(&rproc)==REMOTEPROC_OFFLINE,
		"a retry stops hardware before unpreparing resources",passed,failed);
	stop_check(!remoteproc_unregister(&rproc),
		"remove the stop failure fixture",passed,failed);
	{
		device terminal_dev={0};
		remoteproc terminal;
		stop_fixture terminal_fixture={.stop_fail=true};
		strlcpy(terminal_dev.id,"remoteproc-terminal-stop-test",sizeof(terminal_dev.id));
		stop_check(!remoteproc_init(&terminal,&terminal_dev,"remoteproc-terminal-stop-test",
			&stop_ops,"stop-terminal.mdt",&terminal_fixture,false),
			"initialize the terminal stop fixture",passed,failed);
		stop_check(!remoteproc_register(&terminal),
			"register the terminal stop fixture",passed,failed);
		if(terminal.registered){
			stop_check(!remoteproc_boot(&terminal),
				"boot the terminal stop fixture",passed,failed);
			for(unsigned attempt=0;attempt<3U;attempt++)
				(void)remoteproc_shutdown(&terminal);
			stop_check(remoteproc_get_state(&terminal)==REMOTEPROC_FAILED&&
				terminal.registered&&terminal_fixture.started,
				"terminal stop failure publishes failed with resources retained",
				passed,failed);
			stop_check(remoteproc_boot(&terminal)==EBUSY&&
				remoteproc_get_state(&terminal)==REMOTEPROC_FAILED&&
				terminal.resources_retained&&terminal_fixture.started&&
				terminal_fixture.stop_calls==3U,
				"reject boot while stop resources remain retained",
				passed,failed);
			stop_check(terminal.handoff.offline(&terminal.handoff)==EBUSY&&
				remoteproc_get_state(&terminal)==REMOTEPROC_FAILED&&
				terminal.resources_retained&&terminal_fixture.started&&
				terminal_fixture.stop_calls==4U,
				"handoff retries a terminal stop instead of declaring offline",
				passed,failed);
			terminal_fixture.stop_fail=false;
			stop_check(!terminal.handoff.offline(&terminal.handoff)&&
				remoteproc_get_state(&terminal)==REMOTEPROC_OFFLINE&&
				!terminal.resources_retained&&!terminal.handoff_resume,
				"handoff completes the recovered stop without resuming a failed processor",
				passed,failed);
			stop_check(!remoteproc_shutdown(&terminal)&&
				!remoteproc_unregister(&terminal),
				"recover and remove after terminal stop failure",passed,failed);
		}
	}
}

static __attribute__((noinline)) void boot_rollback_test(unsigned*passed,unsigned*failed){
	device dev={0};
	remoteproc rproc;
	stop_fixture core={.stop_fail=true};
	rollback_subdev first={
		.subdev={
			.start=rollback_subdev_start,
			.stop=rollback_subdev_stop,
			.unprepare=rollback_subdev_unprepare,
		},
		.fail_stop=true,
	};
	rollback_subdev second={
		.subdev={
			.start=rollback_subdev_start,
			.stop=rollback_subdev_stop,
			.unprepare=rollback_subdev_unprepare,
		},
		.fail_start=true,
	};
	int error;

	strlcpy(dev.id,"remoteproc-boot-rollback-test",sizeof(dev.id));
	error=remoteproc_init(&rproc,&dev,"remoteproc-boot-rollback-test",&stop_ops,
		"boot-rollback-test.mdt",&core,false);
	stop_check(!error,"initialize the boot rollback fixture",passed,failed);
	if(error)return;
	stop_check(!remoteproc_add_subdev(&rproc,&first.subdev),
		"add the rollback stop fixture",passed,failed);
	stop_check(!remoteproc_add_subdev(&rproc,&second.subdev),
		"add the failing start fixture",passed,failed);
	stop_check(!remoteproc_register(&rproc),
		"register the boot rollback fixture",passed,failed);
	if(rproc.registered){
		stop_check(remoteproc_boot(&rproc)==EBUSY&&
			remoteproc_get_state(&rproc)==REMOTEPROC_FAILED&&
			rproc.resources_retained&&core.started&&first.started&&
			!core.unprepared&&!first.unprepared&&first.stop_calls==1U&&
			core.stop_calls==0U,
			"a failed subdevice rollback retains running resources",passed,failed);
		first.fail_stop=false;
		core.stop_fail=false;
		stop_check(!remoteproc_shutdown(&rproc)&&
			remoteproc_get_state(&rproc)==REMOTEPROC_OFFLINE&&
			!core.started&&!first.started&&core.unprepared&&first.unprepared,
			"a retry releases retained boot rollback resources",passed,failed);
		stop_check(!remoteproc_unregister(&rproc),
			"remove the boot rollback fixture",passed,failed);
	}
	{
		device processor_dev={0};
		remoteproc processor;
		stop_fixture processor_core={.stop_fail=true};
		rollback_subdev processor_first={
			.subdev={
				.start=rollback_subdev_start,
				.stop=rollback_subdev_stop,
				.unprepare=rollback_subdev_unprepare,
			},
		};
		rollback_subdev processor_second={
			.subdev={
				.start=rollback_subdev_start,
				.stop=rollback_subdev_stop,
				.unprepare=rollback_subdev_unprepare,
			},
			.fail_start=true,
		};

		strlcpy(processor_dev.id,"remoteproc-processor-rollback-test",
			sizeof(processor_dev.id));
		error=remoteproc_init(&processor,&processor_dev,
			"remoteproc-processor-rollback-test",&stop_ops,
			"processor-rollback-test.mdt",&processor_core,false);
		stop_check(!error,"initialize the processor rollback fixture",passed,failed);
		if(error)goto processor_done;
		stop_check(!remoteproc_add_subdev(&processor,&processor_first.subdev),
			"add the processor rollback stop fixture",passed,failed);
		stop_check(!remoteproc_add_subdev(&processor,&processor_second.subdev),
			"add the processor rollback start fixture",passed,failed);
		stop_check(!remoteproc_register(&processor),
			"register the processor rollback fixture",passed,failed);
		if(processor.registered){
			stop_check(remoteproc_boot(&processor)==EBUSY&&
				remoteproc_get_state(&processor)==REMOTEPROC_FAILED&&
				processor.resources_retained&&processor_core.started&&
				!processor_first.started&&!processor_core.unprepared&&
				!processor_first.unprepared&&processor_first.stop_calls==1U&&
				processor_core.stop_calls==1U,
				"a processor rollback failure retains its running resources",
				passed,failed);
			processor_core.stop_fail=false;
			stop_check(!remoteproc_shutdown(&processor)&&
				remoteproc_get_state(&processor)==REMOTEPROC_OFFLINE&&
				!processor_core.started&&processor_core.unprepared&&
				processor_first.unprepared,
				"a retry releases processor rollback resources",passed,failed);
			stop_check(!remoteproc_unregister(&processor),
				"remove the processor rollback fixture",passed,failed);
		}
	processor_done:
		;
	}
}

static int defer_request(remoteproc*rproc,const firmware**out,const char*name){
	(void)out;
	(void)name;
	return *(int*)rproc->private;
}

static int defer_noop(remoteproc*rproc){
	(void)rproc;
	return 0;
}

static const remoteproc_ops defer_ops={
	.request_firmware=defer_request,
	.load=load,
	.start=defer_noop,
	.stop=defer_noop,
};

static __attribute__((noinline)) void firmware_defer_test(unsigned*passed,unsigned*failed){
	static const int errors[]={ENXIO,ENODEV,EPROBE_DEFER};
	for(size_t index=0;index<ARRAY_SIZE(errors);index++){
		device dev={0};
		remoteproc rproc;
		int error=errors[index];
		strlcpy(dev.id,"remoteproc-firmware-defer-test",sizeof(dev.id));
		stop_check(!remoteproc_init(&rproc,&dev,"remoteproc-firmware-defer-test",
			&defer_ops,"defer-test.mdt",&error,false),
			"initialize the firmware defer fixture",passed,failed);
		stop_check(!remoteproc_register(&rproc),
			"register the firmware defer fixture",passed,failed);
		if(!rproc.registered)continue;
		for(unsigned attempt=1;attempt<=2U;attempt++)
			stop_check(remoteproc_boot(&rproc)==EPROBE_DEFER&&
				remoteproc_get_state(&rproc)==REMOTEPROC_OFFLINE&&
				rproc.last_error==EPROBE_DEFER,
				"defer unavailable firmware while retries remain",passed,failed);
		stop_check(remoteproc_boot(&rproc)==ENODEV&&
			remoteproc_get_state(&rproc)==REMOTEPROC_FAILED&&
			rproc.last_error==ENODEV&&rproc.registered,
			"bound firmware defers become a retained failed processor",
			passed,failed);
		stop_check(!remoteproc_unregister(&rproc),
			"remove the terminal firmware defer fixture",passed,failed);
	}
}

static bool capture_firmware_error(log_level level,const char*text,size_t len,void*data){
	struct firmware_errors*errors=data;
	static const char remoteproc_prefix[]="remoteproc ";
	static const char missing_suffix[]=" missing firmware unused.mdt:";
	static const char generic_prefix[]="failed to boot remote processor ";
	if(level==LOG_ERROR&&memmem(text,len,remoteproc_prefix,sizeof(remoteproc_prefix)-1U)&&
		memmem(text,len,errors->name,strlen(errors->name))&&
		memmem(text,len,missing_suffix,sizeof(missing_suffix)-1U))
		errors->missing++;
	if(level==LOG_ERROR&&memmem(text,len,generic_prefix,sizeof(generic_prefix)-1U)&&
		memmem(text,len,errors->name,strlen(errors->name)))
		errors->generic++;
	return true;
}

static bool sysfs_text(const char*path,const char*expected){
	file*fo=NULL;
	char buffer[64];
	size_t done=0;
	bool match;
	if(file_open(NULL,&fo,path,FILE_READ)!=0)return false;
	if(file_read(fo,buffer,sizeof(buffer)-1U,&done)!=0)done=0;
	file_unref(fo);
	buffer[done]=0;
	match=!strcmp(buffer,expected);
	if(!match)log_error("%s contains '%s' instead of '%s'",path,buffer,expected);
	return match;
}

static int sysfs_write_text(const char*path,const char*text){
	file*fo=NULL;
	size_t done=0;
	int r=file_open(NULL,&fo,path,FILE_READ|FILE_WRITE);
	if(r)return r;
	r=file_write(fo,text,strlen(text),&done);
	file_unref(fo);
	return r?:done==strlen(text)?0:EIO;
}

static bool remoteproc_sysfs_text(const remoteproc*rproc,const char*name,
	const char*expected){
	char path[128];
	if(snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/%s",
		rproc->index,name)>=(int)sizeof(path))return false;
	return sysfs_text(path,expected);
}

static bool bus_text_at(const char*path,const char*name,const char*expected){
	uint64_t value[64];
	size_t length=0;
	const char*text;
	int r;
	r=ipcbus_kproperty_get(path,name,value,sizeof(value),&length,NULL);
	if(r)return false;
	text=ipcbus_view_string(ipcbus_view_root(value,length,NULL),NULL);
	if(text&&!strcmp(text,expected))return true;
	log_error("ipcbus %s contains '%s' instead of '%s'",name,text?text:"",expected);
	return false;
}

static bool bus_text(const char*name,const char*expected){
	return bus_text_at("/kernel/remoteproc/remoteproc-reference-test",name,expected);
}

#ifdef CONFIG_FULL_SELFTEST
typedef struct remoteproc_store_race{
	completion first_entered,second_entered,first_release,second_release;
	completion first_done,second_done;
	bool first_seen,first_released,overlap;
}remoteproc_store_race;

typedef struct remoteproc_store_work{
	remoteproc*rproc;
	remoteproc_store_race*race;
	const char*name;
	const char*text;
	bool first;
	int result;
}remoteproc_store_work;

static void remoteproc_store_hook(remoteproc*rproc,
	remoteproc_sysfs_store store,void*arg){
	remoteproc_store_race*race=arg;
	(void)rproc;
	(void)store;
	if(!__atomic_exchange_n(&race->first_seen,true,__ATOMIC_ACQ_REL)){
		complete(&race->first_entered);
		(void)wait_for_completion(&race->first_release);
	}else{
		if(!__atomic_load_n(&race->first_released,__ATOMIC_ACQUIRE))
			race->overlap=true;
		complete(&race->second_entered);
		(void)wait_for_completion(&race->second_release);
	}
}

static int remoteproc_store_worker(void*arg){
	remoteproc_store_work*work=arg;
	char path[128];
	file*fo=NULL;
	size_t done=0;
	int r;
	if(snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/%s",
		work->rproc->index,work->name)>=(int)sizeof(path))
		work->result=ENAMETOOLONG;
	else if((r=file_open(NULL,&fo,path,FILE_READ|FILE_WRITE))!=0)
		work->result=r;
	else{
		work->result=file_write(fo,work->text,strlen(work->text),&done);
		if(!work->result&&done!=strlen(work->text))work->result=EIO;
		file_unref(fo);
	}
	complete(work->first?&work->race->first_done:&work->race->second_done);
	return work->result;
}

static void test_remoteproc_store_race(remoteproc*rproc,const char*name,
	const char*first_text,const char*second_text,const char*expected,
	unsigned*passed,unsigned*failed){
	remoteproc_store_race race={0};
	remoteproc_store_work first={.rproc=rproc,.race=&race,.name=name,
		.text=first_text,.first=true,.result=EIO};
	remoteproc_store_work second={.rproc=rproc,.race=&race,.name=name,
		.text=second_text,.first=false,.result=EIO};
	task*first_task=NULL,*second_task=NULL;
	int first_code=EIO,second_code=EIO;
	char path[128];
	completion_init(&race.first_entered,"remoteproc-store-first-entered");
	completion_init(&race.second_entered,"remoteproc-store-second-entered");
	completion_init(&race.first_release,"remoteproc-store-first-release");
	completion_init(&race.second_release,"remoteproc-store-second-release");
	completion_init(&race.first_done,"remoteproc-store-first-done");
	completion_init(&race.second_done,"remoteproc-store-second-done");
	remoteproc_test_set_sysfs_store_hook(remoteproc_store_hook,&race);
	first_task=task_create_kernel_ex("remoteproc-store-first",
		remoteproc_store_worker,&first,TASK_PRIORITY_DEFAULT,false);
	if(!first_task||task_start(first_task)!=0)goto out;
	if(selftest_wait_completion(&race.first_entered)!=0)goto out;
	second_task=task_create_kernel_ex("remoteproc-store-second",
		remoteproc_store_worker,&second,TASK_PRIORITY_DEFAULT,false);
	if(!second_task||task_start(second_task)!=0)goto out;
	(void)wait_for_completion_timeout(&race.second_entered,20);
	__atomic_store_n(&race.first_released,true,__ATOMIC_RELEASE);
	complete(&race.first_release);
	if(selftest_wait_completion(&race.first_done)!=0)goto out;
	if(!race.overlap)(void)selftest_wait_completion(&race.second_entered);
	complete(&race.second_release);
	if(selftest_wait_completion(&race.second_done)!=0)goto out;
	(void)task_join(first_task,&first_code),first_task=NULL;
	(void)task_join(second_task,&second_code),second_task=NULL;
	if(!race.overlap)(*passed)++;
	else{
		(*failed)++;
		log_error("FAIL: concurrent %s stores entered the critical section together",name);
	}
	if(!first.result&&!second.result&&!first_code&&!second_code)(*passed)++;
	else{
		(*failed)++;
		log_error("FAIL: concurrent %s stores returned %s/%s",name,
			strerror(first.result?:first_code),strerror(second.result?:second_code));
	}
	if(snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/%s",
		rproc->index,name)<(int)sizeof(path)&&sysfs_text(path,expected))(*passed)++;
	else (*failed)++;
out:
	remoteproc_test_set_sysfs_store_hook(NULL,NULL);
	complete(&race.first_release);
	complete(&race.second_release);
	if(first_task){
		(void)wait_for_completion_timeout(&race.first_done,100);
		(void)task_join(first_task,NULL);
	}
	if(second_task){
		(void)wait_for_completion_timeout(&race.second_done,100);
		(void)task_join(second_task,NULL);
	}
}

typedef struct remoteproc_autoboot_race{
	completion diagnostic_entered;
	bool lock_held;
}remoteproc_autoboot_race;

static void remoteproc_autoboot_hook(remoteproc*rproc,void*arg){
	remoteproc_autoboot_race*race=arg;
	if(mutex_trylock(&rproc->operation_lock)==0){
		race->lock_held=false;
		mutex_unlock(&rproc->operation_lock);
	}else race->lock_held=true;
	complete(&race->diagnostic_entered);
}

static __attribute__((noinline)) void test_remoteproc_autoboot_lock(unsigned*passed,unsigned*failed){
	device dev={0};
	remoteproc rproc;
	remoteproc_autoboot_race race={0};
	int error;
	#define result(c,s) do{if(c)(*passed)++;else{(*failed)++;log_error("FAIL: %s",s);}}while(0)
	completion_init(&race.diagnostic_entered,"remoteproc-autoboot-entered");
	test_autoboot_defer=true;
	firmware_root_ready();
	firmware_storage_ready();
	remoteproc_test_set_autoboot_hook(remoteproc_autoboot_hook,&race);
	error=remoteproc_init(&rproc,&dev,"remoteproc-autoboot-test",&ops,
		"unused.mdt",NULL,true);
	if(!error)error=remoteproc_register(&rproc);
	result(!error,"register an autoboot processor for lock testing");
	if(error)goto out;
	result(!selftest_wait_completion(&race.diagnostic_entered),
		"autoboot reaches its locked diagnostic path");
	result(race.lock_held,
		"autoboot diagnostic keeps the operation lock while formatting firmware");
out:
	remoteproc_test_set_autoboot_hook(NULL,NULL);
	if(rproc.registered)(void)remoteproc_unregister(&rproc);
	test_autoboot_defer=false;
	#undef result
}
#endif

static int remoteproc_reference_selftest(void){
	device dev={0};
	remoteproc rproc,*first=NULL,*second=NULL;
	uint64_t value[64];
	size_t length=0;
	struct firmware_errors firmware_errors={.name="remoteproc-reference-test"};
	log_backend*backend=NULL;
	unsigned passed=0,failed=0;
	int error=0;
	test_firmware_available=false;
	test_autoboot_defer=false;
	test_start_count=test_stop_count=0;
	test_stop_error=0;
	test_subdev_stop_count=0,test_subdev_stop_error=0;
	test_subdev_last_crashed=false;
	test_subdev=(remoteproc_subdev){.stop=stop_test_subdev};
	#define check(c,s) do{if(c)passed++;else{failed++;log_error("FAIL: %s",s);}}while(0)
	check(!remoteproc_get_by_device(&dev)&&errno==ENOENT,"reject an unpublished remote processor");
	error=remoteproc_init(&rproc,&dev,"remoteproc-reference-test",&ops,"unused.mdt",NULL,false);
	if(!error)error=remoteproc_add_subdev(&rproc,&test_subdev);
	if(!error)error=remoteproc_register(&rproc);
	check(!error,"register a processor without starting firmware");
	if(error)return error;
	check(remoteproc_sysfs_text(&rproc,"name","remoteproc-reference-test\n"),
	      "publish the processor name under /sys/class/remoteproc");
	check(bus_text("Name","remoteproc-reference-test"),
	      "publish the processor name on ipcbus");
	check(remoteproc_sysfs_text(&rproc,"state","offline\n"),
	      "an unstarted processor reports the offline state");
	rproc.state=REMOTEPROC_LOADING;
	check(remoteproc_sysfs_text(&rproc,"state","offline\n"),
	      "a loading processor keeps the Linux offline state view");
	rproc.state=REMOTEPROC_STOPPING;
	check(remoteproc_sysfs_text(&rproc,"state","running\n"),
	      "a stopping processor keeps the Linux running state view");
	rproc.state=REMOTEPROC_OFFLINE;
	check(remoteproc_sysfs_text(&rproc,"firmware","unused.mdt\n"),
	      "publish the selected firmware name");
	check(remoteproc_sysfs_text(&rproc,"recovery","enabled\n"),
	      "enable recovery by default");
	check(remoteproc_sysfs_text(&rproc,"coredump","disabled\n"),
	      "disable coredumps by default");
	{
		char path[128];
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/firmware",
			rproc.index);
		check(!sysfs_write_text(path,"foo/bar.mdt\n")&&
			remoteproc_sysfs_text(&rproc,"firmware","foo/bar.mdt\n"),
			"accept a Linux firmware path while offline");
		check(sysfs_write_text(path,"unused.mdt\n")==0,
			"restore the reference firmware selection");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/recovery",
			rproc.index);
		check(!sysfs_write_text(path,"disabled\n")&&
			remoteproc_sysfs_text(&rproc,"recovery","disabled\n"),
			"disable recovery through its Linux store");
		check(!sysfs_write_text(path,"enabled\n")&&
			remoteproc_sysfs_text(&rproc,"recovery","enabled\n"),
			"enable recovery through its Linux store");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/coredump",
			rproc.index);
		check(!sysfs_write_text(path,"inline\n")&&
			remoteproc_sysfs_text(&rproc,"coredump","inline\n"),
			"select inline coredumps through sysfs");
		check(!sysfs_write_text(path,"enabled\n")&&
			remoteproc_sysfs_text(&rproc,"coredump","enabled\n"),
			"enable coredumps through sysfs");
		check(sysfs_write_text(path,"bogus\n")==EINVAL,
			"reject an invalid coredump mode");
		#ifdef CONFIG_FULL_SELFTEST
		test_remoteproc_store_race(&rproc,"firmware","first.mdt\n",
			"second.mdt\n","second.mdt\n",&passed,&failed);
		check(!sysfs_write_text(path,"enabled\n"),
			"retain the coredump store after concurrent firmware writers");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/firmware",
			rproc.index);
		check(!sysfs_write_text(path,"unused.mdt\n"),
			"restore the firmware after the concurrent store test");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/recovery",
			rproc.index);
		test_remoteproc_store_race(&rproc,"recovery","disabled\n",
			"enabled\n","enabled\n",&passed,&failed);
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/coredump",
			rproc.index);
		test_remoteproc_store_race(&rproc,"coredump","inline\n",
			"enabled\n","enabled\n",&passed,&failed);
		#endif
	}
	#ifdef CONFIG_FULL_SELFTEST
	test_remoteproc_autoboot_lock(&passed,&failed);
	#endif
	check(bus_text("State","offline"),"ipcbus reports the offline state");
	backend=log_register_flush_cb_no_replay(
		"remoteproc-firmware-error",LOG_ERROR,capture_firmware_error,&firmware_errors);
	check(backend!=NULL,"capture the missing firmware diagnostic");
	error=backend?remoteproc_boot(&rproc):EIO;
	if(backend)log_unregister_flush_cb(backend),backend=NULL;
	check(error==ENOENT,"a missing firmware is not silently accepted");
	check(firmware_errors.missing==1&&firmware_errors.generic==0,
	      "report one explicit firmware failure without a generic duplicate");
	check(remoteproc_sysfs_text(&rproc,"state","offline\n"),
	      "a missing firmware keeps the Linux offline state view");
	check(bus_text("State","failed"),"ipcbus reports the failed state");
	{
		char path[128];
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/state",
			rproc.index);
		check(sysfs_write_text(path,"stop\n")==EINVAL&&
			remoteproc_sysfs_text(&rproc,"state","offline\n"),
			"stop rejects a failed processor like Linux");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/firmware",
			rproc.index);
		check(!sysfs_write_text(path,"corrected.mdt\n")&&
			remoteproc_sysfs_text(&rproc,"firmware","corrected.mdt\n"),
			"accept corrective firmware after a failed boot");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/state",
			rproc.index);
		test_firmware_available=true;
		check(!sysfs_write_text(path,"start\n")&&
			remoteproc_sysfs_text(&rproc,"state","running\n"),
			"start boots a processor after firmware is corrected");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/firmware",
			rproc.index);
		check(sysfs_write_text(path,"other.mdt\n")==EBUSY,
			"firmware changes are rejected while running");
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/state",
			rproc.index);
		check(!sysfs_write_text(path,"start\n")&&test_start_count==1,
			"starting an already running processor is idempotent");
		check(!sysfs_write_text(path,"stop\n")&&
			remoteproc_sysfs_text(&rproc,"state","running\n")&&
			test_stop_count==0,
			"stop drops one Linux power reference without shutting down");
		remoteproc_report_crash(&rproc,REMOTEPROC_WATCHDOG);
		check(remoteproc_sysfs_text(&rproc,"state","crashed\n"),
			"report a processor crash while it remains powered");
		check(!sysfs_write_text(path,"start\n")&&rproc.power==2U&&
			remoteproc_sysfs_text(&rproc,"state","crashed\n"),
			"start an already-powered crashed processor without rebooting it");
		check(!sysfs_write_text(path,"stop\n")&&rproc.power==1U&&
			remoteproc_sysfs_text(&rproc,"state","crashed\n"),
			"stop drops one crashed processor power reference");
		test_subdev_stop_error=EIO;
		check(sysfs_write_text(path,"stop\n")==EIO&&
			remoteproc_get_state(&rproc)==REMOTEPROC_STOPPING&&
			remoteproc_sysfs_text(&rproc,"state","running\n")&&
			rproc.power==1U&&rproc.started&&test_stop_count==0&&
			test_subdev_stop_count==1&&test_subdev.started&&
			test_subdev_last_crashed,
			"failed subdevice stop retains the running processor state");
		test_subdev_stop_error=0;
		check(!sysfs_write_text(path,"stop\n")&&
			remoteproc_sysfs_text(&rproc,"state","offline\n")&&
			test_stop_count==1&&test_subdev_stop_count==2&&
			!test_subdev.started&&test_subdev_last_crashed,
			"retry stops the subdevice before stopping the processor");
		check(sysfs_write_text(path,"stop\n")==EINVAL,
			"stopping an offline processor is rejected");
	}
	check(!remoteproc_remove_subdev(&rproc,&test_subdev),
		"remove the stopped subdevice before unregister");
	{
		device auto_dev={0};
		remoteproc auto_rproc;
		log_backend*auto_backend;
		int auto_error;
		test_firmware_available=false;
		firmware_errors=(struct firmware_errors){.name="remoteproc-autoboot-reference"};
		auto_backend=log_register_flush_cb_no_replay(
			"remoteproc-autoboot-firmware-error",LOG_ERROR,
			capture_firmware_error,&firmware_errors);
		auto_error=remoteproc_init(&auto_rproc,&auto_dev,
			"remoteproc-autoboot-reference",&ops,"unused.mdt",NULL,true);
		if(!auto_error)auto_error=remoteproc_register(&auto_rproc);
		check(!auto_error,"register an autoboot processor");
		if(!auto_error){
			check(!wait_for_completion(&auto_rproc.autoboot_done),
				"wait for the autoboot failure");
			if(auto_backend)log_unregister_flush_cb(auto_backend),auto_backend=NULL;
			check(remoteproc_get_state(&auto_rproc)==REMOTEPROC_FAILED,
				"autoboot keeps a missing-firmware processor failed");
			check(firmware_errors.missing==1&&firmware_errors.generic==0,
				"autoboot does not duplicate the firmware failure");
			check(!remoteproc_unregister(&auto_rproc),
				"remove the failed autoboot processor");
		}
		if(auto_backend)log_unregister_flush_cb(auto_backend);
	}
	first=remoteproc_get_by_device(&dev),second=remoteproc_get_by_device(&dev);
	check(first==&rproc&&second==&rproc&&rproc.users==2U,"hold two independent processor references");
	check(remoteproc_unregister(&rproc)==EBUSY&&rproc.registered,
		"keep a referenced processor published during attempted removal");
	remoteproc_put(first);first=NULL;
	check(remoteproc_unregister(&rproc)==EBUSY&&rproc.users==1U,"retain the second consumer reference");
	remoteproc_put(second);second=NULL;
	check(!remoteproc_unregister(&rproc)&&!rproc.registered,"remove the processor after its last reference");
	check(!remoteproc_get_by_device(&dev)&&errno==ENOENT,"lookup cannot return a removed processor");
	file*stale=NULL;
	{
		char path[128];
		snprintf(path,sizeof(path),"/sys/class/remoteproc/remoteproc%u/state",rproc.index);
		check(file_open(NULL,&stale,path,FILE_READ)==ENOENT&&!stale,
	      "unregister removes the processor's sysfs attributes");
	}
	check(ipcbus_kproperty_get("/kernel/remoteproc/remoteproc-reference-test","State",
			value,sizeof(value),&length,NULL)==ENOENT,
	      "unregister removes the processor's ipcbus view");
	check(!remoteproc_register(&rproc)&&!remoteproc_unregister(&rproc),"republish and remove the same processor cleanly");
	if(rproc.registered)(void)remoteproc_unregister(&rproc);
	error=remoteproc_init(&rproc,&dev,"qcom,remoteproc@1000",&ops,"unused.mdt",NULL,false);
	if(!error)error=remoteproc_register(&rproc);
	check(!error,"register a processor whose DT identity contains punctuation");
	if(!error){
		check(bus_text_at("/kernel/remoteproc/qcom_2cremoteproc_401000",
			"Name","qcom,remoteproc@1000"),
			"encode the bus path while retaining the processor name");
		check(bus_text_at("/kernel/remoteproc/qcom_2cremoteproc_401000",
			"State","offline"),"publish the punctuation-named processor state");
		check(!remoteproc_unregister(&rproc),
			"remove a processor with an encoded bus identity");
		check(ipcbus_kproperty_get("/kernel/remoteproc/qcom_2cremoteproc_401000","State",
			value,sizeof(value),&length,NULL)==ENOENT,
			"remove the encoded property on unregister");
	}
	if(rproc.registered)(void)remoteproc_unregister(&rproc);
	stop_failure_test(&passed,&failed);
	boot_rollback_test(&passed,&failed);
	firmware_defer_test(&passed,&failed);
	{
		remoteproc alias;
		device alias_dev={0};
		char path[128],escaped[128],literal[128];

		check(!kobject_bus_path(path,sizeof(path),"/kernel/remoteproc","a@1")&&
			!strcmp(path,"/kernel/remoteproc/a_401"),
			"encode an at sign with its exact byte value");
		check(!kobject_bus_path(escaped,sizeof(escaped),"/kernel/remoteproc","a_401")&&
			!strcmp(escaped,"/kernel/remoteproc/a_5f401")&&strcmp(path,escaped),
			"an encoded-looking literal cannot alias an encoded name");
		check(!kobject_bus_path(literal,sizeof(literal),"/kernel/remoteproc","a_2b1")&&
			!strcmp(literal,"/kernel/remoteproc/a_5f2b1")&&strcmp(path,literal),
			"retain uniqueness for a different escaped-looking alias");
		error=remoteproc_init(&rproc,&dev,"a@1",&ops,"unused.mdt",NULL,false);
		if(!error)error=remoteproc_register(&rproc);
		check(!error,"publish an at-sign processor identity");
		if(!error){
			error=remoteproc_init(&alias,&alias_dev,"a_401",&ops,
				"unused.mdt",NULL,false);
			if(!error)error=remoteproc_register(&alias);
			check(!error,"publish the escaped-looking identity simultaneously");
			check(bus_text_at(path,"Name","a@1"),"retain the exact raw at-sign Name");
			if(!error){
				check(bus_text_at(escaped,"Name","a_401"),
					"retain the literal alias Name");
				check(!remoteproc_unregister(&alias),
					"remove the literal alias independently");
			}
			check(bus_text_at(path,"Name","a@1"),
				"alias removal retains the other processor");
			check(!remoteproc_unregister(&rproc),"remove the at-sign identity");
		}
	}
	test_remoteproc_failed_handoff(&passed,&failed);
	test_remoteproc_handoff_refs(&passed,&failed);
	log_info("Remoteproc reference self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}
REGISTER_DRIVER_SELFTEST(remoteproc_reference,"remoteproc-reference","Remote processor consumer references",remoteproc_reference_selftest,SELFTEST_DEFAULT);
