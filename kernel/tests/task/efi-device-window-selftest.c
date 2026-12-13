/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../../task/task.h"
#undef TAG
#define TAG "efi-device-window-test"
#include"../../uefi/execution/arm64/cpu-state-private.h"
#include"../../uefi/execution/arm64/el1-private.h"
#include"../../uefi/execution/execution-private.h"
#include<kernel/tests/selftest.h>
#include<kernel/core/log.h>
#include<errno.h>
#include<kernel/firmware/acpi.h>
#include<kernel/mm/memory.h>
#include<kernel/time/timer.h>
#if defined(CONFIG_USB_DWC3)&&CONFIG_USB_DWC3
/* dwc3_host_debug_windows() over a Qualcomm DWC3 with these registers (dwc3-debug-yield-selftest.c). */
extern size_t dwc3_debug_test_windows(uint64_t core,uint64_t core_size,uint64_t scratch,uint64_t scratch_size,
	device_debug_mmio*windows,size_t max);
#endif

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static bool lookup(efi_domain*domain,uint64_t address,arm64_stage1_access access,uint8_t*mair){
	efi_arm64_cpu_state*state;
	if(efi_arm64_cpu_begin(domain,&state))return false;
	arm64_stage1_physical_ops operations=efi_arm64_physical_ops;
	operations.read_authorized=efi_arm64_table_read_locked;
	arm64_stage1_translation result={0};
	const arm64_stage1_context context={.level=ARM64_STAGE1_EL1};
	int error=arm64_stage1_translate(&state->translation,&operations,state,address,1,access,&context,&result);
	efi_arm64_cpu_end(state);
	if(error||result.physical!=address)return false;
	if(mair)*mair=result.mair;
	return true;
}

/* The firmware's own identity leaf for address, as a native loader walks it:
 * device registers are not Runtime memory, so the emulated translator
 * (which authorizes every data access) cannot reach them. */
static bool leaf(efi_domain*domain,uint64_t address,uint64_t*descriptor){
	efi_arm64_cpu_state*state;
	if(efi_arm64_cpu_begin(domain,&state))return false;
	bool found=false;
	uint64_t*table=efi_arm64_table_pointer(state,state->root);
	for(unsigned level=0;table&&level<=3;level++){
		unsigned shift=EFI_ARM64_TABLE_PAGE_SHIFT+9U*(3U-level);
		uint64_t entry=__atomic_load_n(table+((address>>shift)&(EFI_ARM64_TABLE_ENTRIES-1)),__ATOMIC_ACQUIRE);
		if(!(entry&EFI_ARM64_TABLE_VALID))break;
		if(level==3||!(entry&EFI_ARM64_TABLE_NEXT)){
			uint64_t mask=~((UINT64_C(1)<<shift)-1)&EFI_ARM64_TABLE_ADDRESS;
			found=(entry&mask)==(address&mask);
			*descriptor=entry;
			break;
		}
		table=efi_arm64_table_pointer(state,entry&EFI_ARM64_TABLE_ADDRESS);
	}
	efi_arm64_cpu_end(state);
	return found;
}

/* AttrIndx 1 is Device-nGnRnE in the firmware's MAIR. */
#define ATTR_INDEX(descriptor) (((descriptor)>>2)&7U)

static bool device(efi_domain*domain,uint64_t address){
	uint64_t descriptor=0;
	return leaf(domain,address,&descriptor)&&ATTR_INDEX(descriptor)==1&&
		(descriptor&EFI_ARM64_TABLE_PXN)&&(descriptor&EFI_ARM64_TABLE_UXN);
}

/* Register blocks in physical holes or MMIO, away from RAM (QEMU virt and
 * SM8750 alike); nothing here touches them. */
#define PORT_BASE UINT64_C(0x0a600000)
#define PORT_SIZE UINT64_C(0x00100000)
#define CONSOLE_BASE UINT64_C(0x0b09c000)
#define CONSOLE_SIZE UINT64_C(0x00004000)
#define SPARE_BASE UINT64_C(0x10000000)

/* A window that no longer lies in MMIO (the physical map changed under it)
 * is dropped by the next rebuild, without any domain memory change. */
static void stale_window(efi_domain*domain,uintn_t ram){
	efi_arm64_cpu_state*state;
	if(!check(!efi_arm64_cpu_begin(domain,&state),"open the translation to plant a stale window"))return;
	unsigned before=state->device_window_count;
	bool room=before<EFI_ARM64_DEVICE_WINDOWS;
	if(room){
		state->device_windows[state->device_window_count++]=(efi_arm64_device_window){ram,PAGE_SIZE};
		state->device_map_generation=mm_phy_map_generation()-1;
	}
	efi_arm64_cpu_end(state);
	if(!check(room,"room for a stale window"))return;
	check(!device(domain,ram),"a window over RAM is dropped once the physical map moved on");
	if(check(!efi_arm64_cpu_begin(domain,&state),"reopen the translation")){
		check(state->device_window_count==before&&state->device_map_generation==mm_phy_map_generation(),
			"the stale window left the table and the windows were revalidated");
		efi_arm64_cpu_end(state);
	}
}

/* Window mechanics, past the DBG2 entitlement efi_domain_map_device adds. */

static int map(efi_domain*domain,uint64_t base,uint64_t size){
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	int error=efi_arm64_cpu_map_device_locked(domain,base,size);
	mutex_unlock(&domain->lifecycle_lock);
	return error;
}

static int unmap(efi_domain*domain,uint64_t base,uint64_t size){
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	int error=efi_arm64_cpu_unmap_device_locked(domain,base,size);
	mutex_unlock(&domain->lifecycle_lock);
	return error;
}

/* A hole far above RAM that needs table pages of its own to map. */
#define FAR_BASE UINT64_C(0x7e00000000)

/* When the rebuild that drops a stale window fails, the next refresh must
 * still rebuild rather than trust a generation it already advanced. */
static void failed_rebuild(efi_domain*domain,uintn_t ram){
	check(!unmap(domain,SPARE_BASE,PAGE_SIZE),"free a window slot");
	efi_arm64_cpu_state*state;
	if(!check(!efi_arm64_cpu_begin(domain,&state),"open the translation to plant a failing rebuild"))return;
	unsigned before=state->device_window_count;
	bool room=before+2<=EFI_ARM64_DEVICE_WINDOWS;
	/* No spare table pages and no growth: the far window's tables fail. */
	size_t spare=state->table_available;
	if(room){
		state->device_windows[state->device_window_count++]=(efi_arm64_device_window){ram,PAGE_SIZE};
		state->device_windows[state->device_window_count++]=(efi_arm64_device_window){FAR_BASE,PAGE_SIZE};
		state->device_map_generation=mm_phy_map_generation()-1;
		state->table_available=0;
		state->sealed=true;
	}
	efi_arm64_cpu_end(state);
	if(!check(room,"room for the planted windows"))return;
	efi_arm64_cpu_state*ignored;
	int error=efi_arm64_cpu_begin(domain,&ignored);
	if(!error)efi_arm64_cpu_end(ignored);
	check(error!=0,"a rebuild that cannot grow its tables fails");
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	mutex_lock_uninterruptible(&state->lock);
	bool stale=false,far=false;
	for(unsigned i=0;i<state->device_window_count;i++){
		if(state->device_windows[i].base==ram)stale=true;
		if(state->device_windows[i].base==FAR_BASE)far=true;
	}
	check(!stale&&far&&state->mapping_generation!=__atomic_load_n(&domain->memory_generation,__ATOMIC_ACQUIRE),
		"the stale window is dropped and the failed rebuild stays pending");
	state->sealed=false;
	state->table_available=spare;
	mutex_unlock(&state->lock);
	mutex_unlock(&domain->lifecycle_lock);
	check(!device(domain,ram)&&device(domain,FAR_BASE),"the next refresh rebuilds: RAM is no Device leaf, the far window is");
	check(!unmap(domain,FAR_BASE,PAGE_SIZE),"remove the far window");
}

/* An unused hole that a reservation lands on once a window maps it. */
#define MOVED_BASE UINT64_C(0x7f00000000)

/* The physical map changes after a window was validated: the change and
 * its generation are seen together, so the next entry drops the window. */
static void reserved_after_map(efi_domain*domain){
	uint64_t generation;
	if(!check(mm_phy_range_mmio(MOVED_BASE,PAGE_SIZE,&generation)&&generation==mm_phy_map_generation(),
		"a hole is MMIO-only at the current map generation"))return;
	if(!check(!map(domain,MOVED_BASE,PAGE_SIZE)&&device(domain,MOVED_BASE),"map a window in the hole"))return;
	memory_map item={.base=MOVED_BASE,.size=PAGE_SIZE,.type=MEM_RESERVED};
	strlcpy(item.name,"efi-devwin-test",sizeof(item.name));
	if(!check(!mm_add_phy_mem(&item),"reserve the window's page in the physical map")){
		(void)unmap(domain,MOVED_BASE,PAGE_SIZE);
		return;
	}
	check(!mm_phy_range_mmio(MOVED_BASE,PAGE_SIZE,&generation)&&generation==mm_phy_map_generation()&&generation!=0,
		"the locked check sees the reservation with the generation that announced it");
	check(!device(domain,MOVED_BASE),"the next entry drops the window over the reservation");
	efi_arm64_cpu_state*state;
	if(check(!efi_arm64_cpu_begin(domain,&state),"reopen the translation")){
		bool kept=false;
		for(unsigned i=0;i<state->device_window_count;i++)kept|=state->device_windows[i].base==MOVED_BASE;
		check(!kept&&state->device_map_generation==generation,"the windows were recorded at the reservation's generation");
		efi_arm64_cpu_end(state);
	}
	check(!mm_phy_release_reserved(MOVED_BASE,PAGE_SIZE,item.name),"release the reservation");
}

/* A registration paused under the map lock between inserting its entry and
 * bumping the generation: a refresh meanwhile must wait for it. */
typedef struct publish_race{
	bool inside,beginning;
	int result;
}publish_race;

static publish_race*race_now;

static void publish_pause(void){
	publish_race*race=__atomic_load_n(&race_now,__ATOMIC_ACQUIRE);
	if(!race||__atomic_load_n(&race->inside,__ATOMIC_ACQUIRE))return;
	__atomic_store_n(&race->inside,true,__ATOMIC_RELEASE);
	/* Bounded: on one CPU the refresh cannot start meanwhile. */
	uint64_t start=timer_read_milliseconds();
	while(!__atomic_load_n(&race->beginning,__ATOMIC_ACQUIRE)&&timer_read_milliseconds()-start<200)
		__asm__ volatile("yield":::"memory");
	/* Give the refresh time to reach its physical map generation read. */
	start=timer_read_milliseconds();
	while(timer_read_milliseconds()-start<20)__asm__ volatile("yield":::"memory");
}

static int publish_worker_run(void*data){
	publish_race*race=data;
	memory_map item={.base=MOVED_BASE,.size=PAGE_SIZE,.type=MEM_RESERVED};
	strlcpy(item.name,"efi-devwin-race",sizeof(item.name));
	race->result=mm_add_phy_mem(&item);
	return 0;
}

static void refresh_during_insert(efi_domain*domain){
	if(!check(!map(domain,MOVED_BASE,PAGE_SIZE)&&device(domain,MOVED_BASE),"map a window over the hole again"))return;
	publish_race race={.result=-1};
	__atomic_store_n(&race_now,&race,__ATOMIC_RELEASE);
	mm_test_phy_map_publish_hook(publish_pause);
	task*child=task_create_kernel_ex("efi-devwin-publish",publish_worker_run,&race,TASK_PRIORITY_DEFAULT,false);
	if(child&&task_start(child)){
		task_free(child);
		child=NULL;
	}
	if(check(child!=NULL,"start a physical map registration beside the refresh")){
		selftest_wait wait=selftest_wait_begin("physical map registration pause",__FILE__,__LINE__);
		while(!__atomic_load_n(&race.inside,__ATOMIC_ACQUIRE)){
			selftest_wait_check(&wait,true,"registration not yet paused");
			task_msleep(1);
		}
		__atomic_store_n(&race.beginning,true,__ATOMIC_RELEASE);
		efi_arm64_cpu_state*state;
		if(check(!efi_arm64_cpu_begin(domain,&state),"enter while the registration is half published")){
			bool kept=false;
			for(unsigned i=0;i<state->device_window_count;i++)kept|=state->device_windows[i].base==MOVED_BASE;
			check(!kept,"the refresh waits for the registration and drops the window over it");
			efi_arm64_cpu_end(state);
		}
		int result=-1;
		check(!task_join(child,&result)&&!race.result,"the registration completes");
	}
	mm_test_phy_map_publish_hook(NULL);
	__atomic_store_n(&race_now,NULL,__ATOMIC_RELEASE);
	check(!device(domain,MOVED_BASE),"no Device leaf is left over the reservation");
	(void)unmap(domain,MOVED_BASE,PAGE_SIZE);
	if(!race.result)check(!mm_phy_release_reserved(MOVED_BASE,PAGE_SIZE,"efi-devwin-race"),"release the racing reservation");
}

typedef struct unmap_worker{
	efi_domain*domain;
	int done;
}unmap_worker;

static int unmap_worker_run(void*argument){
	unmap_worker*worker=argument;
	int error=unmap(worker->domain,PORT_BASE,PORT_SIZE);
	__atomic_store_n(&worker->done,1,__ATOMIC_RELEASE);
	return error;
}

static bool waiting_on(task*child,wait_queue*queue){
	selftest_wait wait=selftest_wait_begin("device window worker queue",__FILE__,__LINE__);
	for(;;){
		sched_lock_acquire();
		task_state state=child->state;
		wait_queue*actual=child->waiting;
		sched_lock_release();
		if(actual==queue&&state==TASK_SLEEP)return true;
		selftest_wait_check(&wait,true,"task=%s state=%u",child->name,(unsigned)state);
		task_msleep(1);
	}
}

/* Native firmware's run takes the lease that efi_el1_run exports before
 * entering CPU0; an unmap meanwhile waits until the run returns it. */
static void running_unmap(efi_domain*domain){
	efi_execution*image=zalloc(sizeof(*image));
	efi_el1_thread*thread=zalloc(sizeof(*thread));
	if(!check(image&&thread,"allocate a native firmware thread"))goto done;
	image->domain=domain;
	image->el1=thread;
	thread->native=true;
	arm64_emulated_cpu_init_level(&image->arm64_cpu,ARM64_EMULATED_LEVEL_EL1);
	if(!check(!efi_el1_export_translation(image,false)&&thread->translation_lease,
		"exporting a native run's translation leases the shared tables"))goto done;
	efi_arm64_cpu_state*state=thread->translation_lease;
	unmap_worker worker={.domain=domain};
	task*child=task_create_kernel_ex("efi-devwin-unmap",unmap_worker_run,&worker,TASK_PRIORITY_DEFAULT,false);
	if(child&&task_start(child)){
		task_free(child);
		child=NULL;
	}
	if(check(child!=NULL,"start an unmap beside the running firmware")){
		/* The worker holds the lifecycle lock meanwhile: no lookup here. */
		check(waiting_on(child,&state->translation_idle),"the unmap waits for the running native firmware");
		check(!__atomic_load_n(&worker.done,__ATOMIC_ACQUIRE),"its registers are not unmapped under the running firmware");
	}
	efi_el1_release_lease(thread);
	int result=-1;
	if(child)check(!task_join(child,&result)&&!result&&!device(domain,PORT_BASE),"the unmap completes once the run returns");
done:
	free(thread);
	free(image);
}

static void put16(uint8_t*at,uint16_t v){at[0]=(uint8_t)v;at[1]=(uint8_t)(v>>8);}
static void put32(uint8_t*at,uint32_t v){put16(at,(uint16_t)v);put16(at+2,(uint16_t)(v>>16));}
static void put64(uint8_t*at,uint64_t v){put32(at,(uint32_t)v);put32(at+4,(uint32_t)(v>>32));}

/* A DBG2 shaped like an SM8750 USB debug port: a 0xfffff register block and
 * its 4 KiB vendor block at the same base, plus an I/O-space register. */
static void dbg2_build(uint8_t table[128]){
	memzero(table,128);
	memcpy(table,"DBG2",4);
	put32(table+4,36+8+22+3*12+3*4);
	put32(table+36,44);
	put32(table+40,1);
	uint8_t*entry=table+44;
	put16(entry+1,22+3*12+3*4);
	entry[3]=3;
	put16(entry+18,22);
	put16(entry+20,22+3*12);
	put64(entry+22+4,PORT_BASE);
	put64(entry+22+12+4,PORT_BASE);
	entry[22+24]=1;
	put64(entry+22+24+4,UINT64_C(0x0b000000));
	put32(entry+58,0xfffff);
	put32(entry+62,0x1000);
	put32(entry+66,0x1000);
}

/* A yielded debug controller with a core block and a glue block apart from it. */
static unsigned yield_restores;

static int yield_test_yield(device_debug_yield*hook){
	(void)hook;
	return 0;
}

static void yield_test_restore(device_debug_yield*hook){
	(void)hook;
	yield_restores++;
}

static const device_debug_mmio yield_test_mine[2]={{PORT_BASE,0xd93c},{PORT_BASE+0xf8800,0x400}};

static size_t yield_test_mmio(device_debug_yield*hook,device_debug_mmio*windows,size_t max){
	size_t n=0;
	(void)hook;
	for(;n<max&&n<ARRAY_SIZE(yield_test_mine);n++)windows[n]=yield_test_mine[n];
	return n;
}

static bool yield_test_collected(efi_domain*domain){
	unsigned found=0;
	for(unsigned i=0;i<domain->debug_mmio_count;i++)
		for(unsigned w=0;w<ARRAY_SIZE(yield_test_mine);w++)
			found+=domain->debug_mmio[i].base==yield_test_mine[w].base&&domain->debug_mmio[i].size==yield_test_mine[w].size;
	return found==ARRAY_SIZE(yield_test_mine);
}

/* A kexec Runtime without boot media, as bootmgrd creates it for a BCD
 * debugger: the run's yield collects the controller's windows itself, the
 * debugger's map takes them and the end of the run gives them back. */
static void yielded_windows(void){
	device_debug_yield hook={.name="efi-devwin-yield",.yield=yield_test_yield,
		.restore=yield_test_restore,.mmio=yield_test_mmio};
	static uint8_t dbg2[128];
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0);
	yield_restores=0;
	if(!check(domain&&!domain->vm_boot_disk&&!efi_execution_tables_create(domain)&&!efi_arm64_cpu_prepare(domain),
		"a kexec Runtime without boot media"))goto done;
	if(!check(!device_debug_yield_register(&hook),"register a yielding debug controller"))goto done;
	dbg2_build(dbg2);
	efi_configuration_test_dbg2=(const void*)dbg2;
	bool began=efi_domain_debug_yield_begin(domain);
	if(!check(began&&hook.yielded,"the run yields the controller to the boot debugger")){
		if(began)efi_domain_debug_yield_end(domain);
	}else{
		check(yield_test_collected(domain),"the yield records the controller's windows without boot media");
		mutex_lock_uninterruptible(&domain->lifecycle_lock);
		int error=efi_domain_map_debug_windows_locked(domain);
		mutex_unlock(&domain->lifecycle_lock);
		check(!error&&device(domain,PORT_BASE)&&device(domain,PORT_BASE+0xd93b)&&device(domain,PORT_BASE+0xf8800),
			"the boot debugger's map takes the yielded windows");
		efi_domain_debug_yield_end(domain);
		check(!domain->debug_mmio_count&&!device(domain,PORT_BASE)&&!device(domain,PORT_BASE+0xf8800)&&
			!hook.yielded&&yield_restores==1,"the end of the run unmaps them and restores the controller");
	}
	efi_configuration_test_dbg2=NULL;
	check(!device_debug_yield_unregister(&hook),"unregister the debug controller");
done:
	if(domain)(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
}

static void dbg2_parsing(void){
	uint8_t table[128];
	const struct acpi_header*header=(const void*)table;
	uint8_t*entry=table+44;
	dbg2_build(table);
	check(efi_dbg2_describes(header,PORT_BASE,PORT_SIZE)&&efi_dbg2_describes(header,PORT_BASE+0x8000,PAGE_SIZE),
		"a DBG2 register block, in whole pages, covers its own registers");
	check(!efi_dbg2_describes(header,PORT_BASE,2*PORT_SIZE)&&!efi_dbg2_describes(header,PORT_BASE+PORT_SIZE,PAGE_SIZE)&&
		!efi_dbg2_describes(header,PORT_BASE-PAGE_SIZE,2*PAGE_SIZE),"nothing past a register block is described");
	check(!efi_dbg2_describes(header,UINT64_C(0x0b000000),PAGE_SIZE),"I/O-space registers are not memory windows");
	check(!efi_dbg2_describes(NULL,PORT_BASE,PAGE_SIZE)&&!efi_dbg2_describes(header,PORT_BASE,0),"no table and empty ranges describe nothing");
	put16(entry+1,200);
	check(!efi_dbg2_describes(header,PORT_BASE,PAGE_SIZE),"an entry running past its table is malformed");
	put16(entry+1,22+3*12+3*4);
	put16(entry+20,200);
	check(!efi_dbg2_describes(header,PORT_BASE,PAGE_SIZE),"register sizes past their entry are malformed");
}

#if defined(CONFIG_USB_DWC3)&&CONFIG_USB_DWC3
/* QSCRATCH layouts around a core that ends inside a page, as the DWC3 helper
 * hands them to the debugger map: each must map, and unmap again whole. */
static void dwc3_windows(efi_domain*domain){
	static const struct{uint64_t offset,size;unsigned count;const char*what;}layouts[]={
		{0xd800,0x400,1,"a QSCRATCH running past the DWC3 core maps with it"},
		{0xdc00,0x200,1,"a QSCRATCH in the DWC3 core's last page maps with it"},
		{0xf8800,0x400,2,"a QSCRATCH pages away from the DWC3 core maps beside it"},
	};
	const uint64_t core_size=0xd93c;
	for(unsigned i=0;i<ARRAY_SIZE(layouts);i++){
		uint64_t scratch=PORT_BASE+layouts[i].offset;
		domain->debug_mmio_count=(unsigned)dwc3_debug_test_windows(PORT_BASE,core_size,scratch,layouts[i].size,
			domain->debug_mmio,DEVICE_DEBUG_MMIO_MAX);
		mutex_lock_uninterruptible(&domain->lifecycle_lock);
		int error=efi_domain_map_debug_windows_locked(domain);
		mutex_unlock(&domain->lifecycle_lock);
		check(!error&&domain->debug_mmio_count==layouts[i].count&&device(domain,PORT_BASE)&&
			device(domain,PORT_BASE+core_size-1)&&device(domain,scratch)&&device(domain,scratch+layouts[i].size-1),
			layouts[i].what);
		bool removed=true;
		for(unsigned w=0;w<domain->debug_mmio_count;w++)
			removed&=!efi_domain_unmap_device(domain,domain->debug_mmio[w].base,domain->debug_mmio[w].size);
		check(removed&&!device(domain,PORT_BASE)&&!device(domain,scratch),"and every window it took is unmapped again");
	}
	domain->debug_mmio_count=0;
}
#endif

/* Handing a device to firmware needs this Runtime's DBG2 to name it. */
static void entitlement(void){
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0);
	if(!check(domain&&!efi_execution_tables_create(domain)&&!efi_arm64_cpu_prepare(domain),
		"publish a Runtime's ACPI tables"))goto done;
	check(efi_domain_map_device(domain,PORT_BASE,PORT_SIZE)==EACCES&&!device(domain,PORT_BASE),
		"registers no DBG2 entry describes are refused");
	check(efi_domain_unmap_device(domain,PORT_BASE,PORT_SIZE)==EACCES,"nor may they be unmapped through the public interface");
	uint64_t console=0;
	if(!efi_configuration_console(domain,&console)&&!efi_configuration_debug_port(domain,console,PAGE_SIZE)){
		check(!efi_domain_map_device(domain,console,PAGE_SIZE)&&device(domain,console),
			"a debug port the Runtime's DBG2 describes is mapped");
		check(efi_domain_map_device(domain,console,64U*1024*1024)==EACCES,"but not past its register block");
	}else log_info("no DBG2 serial port published; positive entitlement case skipped");
	/* The positive case without a firmware DBG2: the test publishes one for the debug port. */
	static uint8_t dbg2[128];
	dbg2_build(dbg2);
	efi_configuration_test_dbg2=(const void*)dbg2;
	check(!efi_domain_map_device(domain,PORT_BASE,PAGE_SIZE)&&device(domain,PORT_BASE),
		"registers the published DBG2 describes are mapped");
	check(efi_domain_map_device(domain,PORT_BASE+0x100000,PAGE_SIZE)==EACCES&&!device(domain,PORT_BASE+0x100000),
		"registers past its block still are not");
	check(!efi_domain_unmap_device(domain,PORT_BASE,PAGE_SIZE)&&!device(domain,PORT_BASE),"and leave the translation again");
	/* A yielded debug controller's windows, as a kexec image's boot debugger gets them. */
	domain->debug_mmio[0]=(device_debug_mmio){PORT_BASE,PAGE_SIZE};
	domain->debug_mmio[1]=(device_debug_mmio){PORT_BASE+0x8000,PAGE_SIZE};
	domain->debug_mmio_count=2;
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	int windows=efi_domain_map_debug_windows_locked(domain);
	mutex_unlock(&domain->lifecycle_lock);
	check(!windows&&device(domain,PORT_BASE)&&device(domain,PORT_BASE+0x8000),"both yielded windows are mapped");
	check(!efi_domain_unmap_device(domain,PORT_BASE,PAGE_SIZE)&&!efi_domain_unmap_device(domain,PORT_BASE+0x8000,PAGE_SIZE)&&
		!device(domain,PORT_BASE)&&!device(domain,PORT_BASE+0x8000),"and unmapped when the run ends");
	domain->debug_mmio[1]=(device_debug_mmio){PORT_BASE+0x100000,PAGE_SIZE};
	mutex_lock_uninterruptible(&domain->lifecycle_lock);
	windows=efi_domain_map_debug_windows_locked(domain);
	mutex_unlock(&domain->lifecycle_lock);
	check(windows==EACCES&&!device(domain,PORT_BASE+0x100000),"a window DBG2 does not describe refuses the run");
	(void)efi_domain_unmap_device(domain,PORT_BASE,PAGE_SIZE);
	domain->debug_mmio_count=0;
#if defined(CONFIG_USB_DWC3)&&CONFIG_USB_DWC3
	dwc3_windows(domain);
#endif
	efi_configuration_test_dbg2=NULL;
done:
	if(domain)(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
}

static int device_window_selftest(void){
	passed=failed=0;
	efi_domain*domain=efi_domain_create(4,EFI_EXECUTION_EL0);
	uintn_t memory=0;
	if(!check(domain!=NULL,"create a Runtime for firmware translation"))goto done;
	check(map(domain,PORT_BASE,PORT_SIZE)==ENODEV,"no window before the firmware translation exists");
	if(!check(!efi_arm64_cpu_prepare(domain),"prepare the firmware identity root"))goto done;
	if(!check(efi_domain_allocate_owned(domain,efi_loader_data,1,VM_READ|VM_WRITE,&memory)==EFI_SUCCESS,"own one RAM page"))goto done;
	check(!device(domain,CONSOLE_BASE)&&!device(domain,PORT_BASE),"registers start unmapped");
	check(!map(domain,CONSOLE_BASE+0x10,CONSOLE_SIZE-0x10),"map an unaligned console window");
	check(!map(domain,PORT_BASE,PORT_SIZE),"map a second window beside the console");
	check(
		device(domain,CONSOLE_BASE)&&device(domain,CONSOLE_BASE+CONSOLE_SIZE-1)&&
		device(domain,PORT_BASE)&&device(domain,PORT_BASE+PORT_SIZE-1),
		"both windows map their first and last bytes as non-executable Device memory"
	);
	check(!device(domain,CONSOLE_BASE+CONSOLE_SIZE)&&!device(domain,PORT_BASE+PORT_SIZE),"nothing past either window is mapped");
	uint8_t mair=0;
	check(lookup(domain,memory,ARM64_STAGE1_WRITE,&mair)&&mair==0xff,"owned RAM keeps its Normal write-back mapping");
	check(!map(domain,PORT_BASE,PORT_SIZE),"mapping the same window again succeeds");
	check(map(domain,PORT_BASE+PORT_SIZE/2,PORT_SIZE),"a partly overlapping window is refused");
	check(map(domain,PORT_BASE,0)==EINVAL&&map(domain,UINT64_MAX-0x10,0x100)==EINVAL,
		"empty and wrapping ranges are invalid");
	check(map(domain,UINT64_C(1)<<48,PAGE_SIZE)==EINVAL&&
		map(domain,(UINT64_C(1)<<48)-PAGE_SIZE,2*PAGE_SIZE)==EINVAL,
		"ranges past the 48-bit identity translation are invalid");
	check(map(domain,memory,PAGE_SIZE)==EPERM&&map(domain,memory-PAGE_SIZE,3*PAGE_SIZE)==EPERM&&
		!device(domain,memory),"a window over RAM is refused and the RAM keeps its mapping");
	int error=0;
	unsigned added=0;
	for(unsigned i=0;!error;i++)if(!(error=map(domain,SPARE_BASE+(uint64_t)i*PORT_SIZE,PAGE_SIZE)))added++;
	check(error==ENOSPC&&added==EFI_ARM64_DEVICE_WINDOWS-2,"windows are bounded and the last refusal is ENOSPC");
	check(device(domain,SPARE_BASE)&&device(domain,SPARE_BASE+(uint64_t)(added-1)*PORT_SIZE),"every accepted window is mapped");
	check(unmap(domain,PORT_BASE,PAGE_SIZE)==ENOENT,"unmapping takes the exact range that was mapped");
	check(!unmap(domain,PORT_BASE,PORT_SIZE),"unmap the debug port");
	check(!device(domain,PORT_BASE)&&!device(domain,PORT_BASE+PORT_SIZE-1),"its registers leave the firmware translation");
	check(device(domain,CONSOLE_BASE)&&device(domain,SPARE_BASE),"the other windows stay mapped");
	check(unmap(domain,PORT_BASE,PORT_SIZE)==ENOENT,"a removed window cannot be removed twice");
	check(!map(domain,PORT_BASE,PORT_SIZE)&&device(domain,PORT_BASE),"its slot can be reused");
	running_unmap(domain);
	stale_window(domain,memory);
	failed_rebuild(domain,memory);
	reserved_after_map(domain);
	refresh_during_insert(domain);
	entitlement();
	yielded_windows();
	dbg2_parsing();
done:
	if(domain){
		if(memory)(void)efi_domain_free_owned(domain,memory,1);
		check(!efi_domain_destroy(domain),"destroy the Runtime with its windows");
	}
	efi_domain_unref(domain);
	log_info("EFI device window self test done: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(efi_device_window,"efi-device-window","native firmware device windows",device_window_selftest,SELFTEST_DEFAULT);
