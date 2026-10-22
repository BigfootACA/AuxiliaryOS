/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Kernel entrypoint
 *
 */

#include<asm.h>
#include<errno.h>
#include<defines.h>
#include<kernel/task/handoff.h>
#include<assert.h>
#include<stdint.h>
#include<stdbool.h>
#include<stddef.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<kernel/core/log.h>
#include<kernel/core/boot.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/kernel.h>
#include <kernel/core/boot-trace.h>
#include<kernel/mm/memory.h>
#include <kernel/mm/inventory.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/firmware/efi-rt.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/fs/sysfs.h>
#include<kernel/tty/tty.h>
#include<kernel/task/fd.h>
#include<kernel/fs/pipe.h>
#include<kernel/fs/cpio.h>
#include<kernel/core/reboot.h>
#include<kernel/core/feature.h>
#include<kernel/task/task.h>
#include<kernel/core/irq.h>
#include<kernel/time/timer.h>
#include<kernel/task/cgroup.h>
#include<kernel/soc/cpu.h>
#include<kernel/interaction/display/display.h>
#include<kernel/video/bootlogo.h>
#include<config.h>
#include<platform.h>

volatile int kernel_running=false;

/*
 * First real kernel task. Everything that wants to block, sleep or wait for
 * another task has to run from a task context rather than from the boot
 * path, so late initialization lives here.
 */
static void list_root(void){
	int r;
	size_t i,size;
	file*root=NULL,*fo;
	char name[FILE_NAME_MAX];
	if(unlikely((r=file_open(NULL,&root,"/",FILE_READ))!=0)){
		log_error("open the root failed: %s",strerror(r));
		return;
	}
	for(i=0;;i++){
		if(file_readdir(root,i,name,sizeof(name))!=0)break;
		if(file_open(root,&fo,name,FILE_READ)!=0){
			log_verb("  %s", name);
			continue;
		}
		size=0;
		if(fo->type==FILE_FOLDER)log_verb("  %s/",name);
		else if(file_get_size(fo,&size)==0)
			log_verb("  %s (%"FMT_S" bytes)",name,size);
		else log_verb("  %s",name);
		file_unref(fo);
	}
	file_unref(root);
}

static int kernel_init_task(void*arg){
	int r,code=0;
	task*init;
	bool poweroff,fork_stress,network_test,network_stress_test;
	bool network_peer_server,network_peer_client,desktop_smoke,desktop_pressure;
	bool ipcbus_bench,ipcbus_stress,esysmgr_test;
	const char*init_mode="";
	char stress_seconds[16];
	static char ktest_only[128];
	char*init_argv[]={"/init",NULL,NULL,NULL};
	char*init_envp[]={"PATH=/bin:/sbin","HOME=/","TERM=linux",NULL};
	(void)arg;
	log_verb("kernel init task running");
	initdata_run_task_init();
	log_verb("root filesystem contents:");
	list_root();
	sched_dump();
	irq_dump();
	/* Focused kernel-only runs must not spend a minute in userspace ktest. */
	if(cmdline_lookup("kernel_only_test")>=0){
		log_info("kernel-only tests finished, powering off");
		kern_reboot(REBOOT_POWER_OFF);
		return 0;
	}
	/*
	 * For automated runs the machine shuts itself down once init is done,
	 * so a test harness does not have to guess how long a boot takes.
	 */
	fork_stress=cmdline_lookup("fork_stress_test")>=0;
	network_stress_test=cmdline_lookup("network_stress_test")>=0;
	network_test=cmdline_lookup("network_test")>=0;
	network_peer_server=cmdline_lookup("network_peer_server")>=0;
	network_peer_client=cmdline_lookup("network_peer_client")>=0;
	desktop_smoke=cmdline_lookup("desktop_smoke_test")>=0;
	desktop_pressure=cmdline_lookup("desktop_pressure_test")>=0;
	ipcbus_bench=cmdline_lookup("ipcbus_bench_test")>=0;
	ipcbus_stress=cmdline_lookup("ipcbus_stress_test")>=0;
	// the service manager booting as it would, then testing itself and powering off
	esysmgr_test=cmdline_lookup("esysmgr_test")>=0;
	poweroff=fork_stress||network_test||network_stress_test||
		network_peer_client||desktop_smoke||desktop_pressure||ipcbus_bench||
		ipcbus_stress||esysmgr_test||cmdline_lookup("poweroff_after_test")>=0;
	if(esysmgr_test){
		init_argv[1]="--esysmgr-test";
		init_mode=" --esysmgr-test";
	}else if(fork_stress){
		init_argv[1]="--fork-stress";
		init_mode=" --fork-stress";
	}else if(ipcbus_bench){
		init_argv[1]="--ipcbus-bench";
		init_mode=" --ipcbus-bench";
	}else if(ipcbus_stress){
		// ipcbus_stress_test=SECONDS[,SCALE] instead of the default length and size
		init_argv[1]="--ipcbus-stress";
		init_argv[2]=(char*)cmdline_get_value(stress_seconds,sizeof(stress_seconds),"ipcbus_stress_test");
		init_mode=" --ipcbus-stress";
	}else if(network_stress_test){
		init_argv[1]="--network-stress-test";
		init_mode=" --network-stress-test";
	}else if(network_test){
		init_argv[1]="--network-test";
		init_mode=" --network-test";
	}else if(network_peer_server){
		init_argv[1]="--network-peer-server";
		init_mode=" --network-peer-server";
	}else if(network_peer_client){
		init_argv[1]="--network-peer-client";
		init_mode=" --network-peer-client";
	}else if(desktop_smoke){
		init_argv[1]="--desktop-smoke";
		init_mode=" --desktop-smoke";
	}else if(desktop_pressure){
		init_argv[1]="--desktop-pressure";
		init_mode=" --desktop-pressure";
	}else if(poweroff){
		init_argv[1]="--test";
		init_mode=" --test";
		// ktest_only=GROUP[,GROUP]...: those groups of ktest alone
		if(cmdline_lookup("ktest_only")>=0)
			init_argv[2]=(char*)cmdline_get_value(ktest_only,sizeof(ktest_only),"ktest_only");
	}
	init=user_task_create_init_args(
		"init","/init",init_argv,init_envp
	);
	if(unlikely(!init))
		panic("no userspace init could be created: %s",strerr);
	log_info("init: starting /init%s",init_mode);
	if(unlikely((r=task_start(init))!=0))
		panic("start the userspace init failed: %s",strerror(r));
	/* Keep the task object until the system-wide userspace init exits. */
	if(unlikely((r=task_join_handoff(init,&code))!=0))
		panic("wait for userspace init failed: %s",strerror(r));
	log_info("userspace init exited with %d",code);
	if(!poweroff)
		panic("Attempted to kill init! exitcode=0x%08x",code);
	if(poweroff){
		size_t i;
		// let anything init forked drain before pulling the power
		for(i=0;i<100&&sched_runnable_count()>0;i++)task_msleep(10);
		task_msleep(50);
		log_info("tests finished, powering off");
		kern_reboot(REBOOT_POWER_OFF);
	}
	return 0;
}

void kernel_runner(cpu*c){
	static bool handoff_logged;
	if(!__atomic_exchange_n(&handoff_logged,true,__ATOMIC_RELAXED))
		log_verb("switching CPU %"FMT_UN" to scheduler",c->index);
	sched_idle_loop();
}

cdecl_attr_used
void kernel_main(void){
	int r;
	task*runner;
	/* TPIDR_EL1/TPIDRPRW has an unknown reset value. */
	arm_write_tpidr_kernel(0);
	mm_inventory_init();
	spinlock_set_enabled(true);
	kernel_running=true;

	// init kernel heap for malloc/free
	mm_heap_init();

	// create boot cpu
	cpus_init_boot();

	// print version
	log_info(
		"Kernel version %s (%s) %s",
		CONFIG_VERSION,
		CONFIG_BUILD_FQDN,
		CONFIG_BUILD_DATE
	);

	// validate device tree
	kernel_check_fdt();

	// early cmdline
	cmdline_call_setup(INITDATA_EARLY_CMDLINE);

	// init system root device
	PANIC_IF(
		(!device_init_model()||!drv_system),
		"Initialize root device failed: %s",strerr
	);

	// init boot serial devices and flush log buffer
	boot_serial_init();
	boot_trace_dump_log();

	// probe uefi runtime
	efi_runtime_init();

	// draw the logo on the firmware's display before any console writes over it
	bootlogo_show_early();

	// initialize early consoles
	console_populate();

	// call cmdline parameters setup
	if(cmdline_get_length()>0)
		log_info("Command line: %s",cmdline_get());

	cmdline_call_setup(INITDATA_CMDLINE);

	// probe cpu features
	cpu_feature_init();

	// early setup
	arch_early_setup();

	// init system memory and mmu
	mm_init();

	// probe all secondary cpu
	cpus_probe_fdt();

	// create all devices
	driver_scan_all();

	// init platform mmu
	mm_mmu_init();

	// setup cpu
	arch_cpu_setup();

	// start all secondary cpu
	cpus_start_all();

	/*
	 * Create the first kernel task before any constructor or device probe can
	 * create a worker. PID 1 remains reserved for userspace init, so this task
	 * receives PID 2. It stays queued until sched_start(), after all boot-time
	 * services it consumes are initialized.
	 */
	runner=task_create_kernel("kernel_main",kernel_init_task,NULL);
	PANIC_IF(!runner,"create kernel_main task failed: %s",strerr);
	PANIC_IF(
		task_get_pid(runner)!=2,
		"kernel_main received pid %"FMT_32", expected 2",task_get_pid(runner)
	);
	PANIC_IF(
		(r=task_start(runner))!=0,
		"start kernel_main task failed: %s",strerror(r)
	);

	// call all kernel constructor
	initdata_run_constructor();

	// probe all devices
	device_probe_all();
	/* A chip pointer alone is not proof that a hardware INTC was enumerated. */
	PANIC_IF(!irq_is_ready(),"no interrupt controller was enumerated before userspace");

	// initialize consoles
	console_populate();

	// initialize filesystem
	filesystem_init();

	// and the console pseudo filesystem, which backs descriptors 0, 1 and 2
	console_file_init();

	// and the pipe one, which nothing mounts and only pipe2 can reach
	pipe_init();

	// mount the in kernel filesystem as the root
	if(unlikely((r=kifs_init())!=0))
		log_error("mount the kernel root filesystem failed: %s",strerror(r));

	/*
	 * If the bootloader gave us an initrd, it replaces the read only kifs
	 * root with a writable tmpfs holding the unpacked archive.
	 */
	initramfs_load();
	if(unlikely((r=procfs_init())!=0))
		log_warn("initialize procfs failed: %s",strerror(r));
	if(unlikely((r=sysfs_init())!=0))
		log_warn("initialize sysfs failed: %s",strerror(r));
	else if(unlikely((r=cgroup_init())!=0))
		log_warn("mount cgroup2 failed: %s",strerror(r));

	/* Register Linux-compatible devices, then materialize them under /dev. */
	PANIC_IF(memdev_init()!=0,"initialize memory devices failed: %s",strerr);
	PANIC_IF(tty_init()!=0,"initialize tty devices failed: %s",strerr);
	PANIC_IF(devtmpfs_init()!=0,"mount devtmpfs failed: %s",strerr);

	// retry devices that deferred on firmware only the initramfs provides
	device_probe_all();

	// create the idle task of this cpu and allow task switching
	PANIC_IF(sched_init_cpu()!=0,"Initialize scheduler failed: %s",strerr);
	sched_start();

	// run tasks
	kernel_runner(cpu_get_current());
}

void secondary_main(cpu*c){

	// initialize secondary cpu
	cpus_init_secondary(c);

	/*
	 * Boot-time device discovery and filesystem setup are deliberately
	 * single-threaded.  Per-cpu initialization requests still have to run
	 * here (the PMU probe uses this handoff), but idle-task allocation and
	 * scheduler housekeeping must wait for the boot cpu to publish
	 * sched_start().  Both work submission and sched_start() send an event,
	 * so an event arriving just before wfe is retained by the architecture.
	 */
	while(!sched_is_enabled()){
		runnable_t*todo;
		if((todo=c->todo)){
			c->todo=NULL;
			todo(c);
		}else cpu_wait();
	}

	/*
	 * Initialize the banked interrupt-controller state and start the periodic
	 * timer only once their interrupts can be consumed.  This also keeps a
	 * stale firmware timer from interrupting half-complete cpu startup.
	 */
	irq_init_cpu();
	arch_timer_irq_init();

	// run tasks
	kernel_runner(c);
}
